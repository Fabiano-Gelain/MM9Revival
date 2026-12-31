#include "core/crash.h"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdio>

#include "core/dump_ipc.h"
#include "core/hook.h"
#include "core/log.h"
#include "core/pe.h"

namespace core::crash {
namespace {

Settings g_settings;

// Each distinct faulting address is logged once (up to kMaxSites), so a repeating harmless fault cannot
// hide a later fatal one (reference project: four repeats of one worker-thread fault once hid a crash).
constexpr int kMaxSites = 32;
std::atomic<uintptr_t> g_sites[kMaxSites];
std::atomic<int> g_nsites{0};
std::atomic<int> g_repeats{0};

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

bool first_time(uintptr_t eip) {
  const int n = std::min(g_nsites.load(), kMaxSites);
  for (int i = 0; i < n; ++i)
    if (g_sites[i].load() == eip) return false;
  const int slot = g_nsites.fetch_add(1);
  if (slot >= kMaxSites) return false;
  g_sites[slot] = eip;
  return true;
}

// Fail-fast codes: the process dies without running the unhandled-exception filter.
bool fail_fast(DWORD code) {
  return code == 0xC0000374 /* heap corruption */ || code == 0xC0000409 /* stack buffer overrun */ ||
         code == EXCEPTION_STACK_OVERFLOW;
}

bool logged_code(DWORD code) {
  return code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
         code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_PRIV_INSTRUCTION ||
         code == EXCEPTION_IN_PAGE_ERROR || fail_fast(code);
}

void log_fault(const EXCEPTION_POINTERS* ep) {
  const EXCEPTION_RECORD* er = ep->ExceptionRecord;
  const CONTEXT* c = ep->ContextRecord;
  char at[160];
  pe::where(c->Eip, at, sizeof(at));
  if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
    const ULONG_PTR kind = er->ExceptionInformation[0];
    CORE_LOG("fault: access violation at %s (%08lx) %s %08lx thread %lu", at, c->Eip,
             kind == 0 ? "read" : kind == 1 ? "write" : "execute",
             static_cast<unsigned long>(er->ExceptionInformation[1]), GetCurrentThreadId());
  } else {
    CORE_LOG("fault: exception %08lx at %s (%08lx) thread %lu", er->ExceptionCode, at, c->Eip, GetCurrentThreadId());
  }
  CORE_LOG("  regs eax=%08lx ebx=%08lx ecx=%08lx edx=%08lx esi=%08lx edi=%08lx ebp=%08lx esp=%08lx, %d repeats so far",
           c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp, g_repeats.load());
  char line[1024];
  int len = std::snprintf(line, sizeof(line), "  ebp chain:");
  auto* fp = reinterpret_cast<const DWORD*>(uintptr_t(c->Ebp));
  for (int i = 0; i < 12 && readable(fp, 8) && len < int(sizeof(line)) - 80; ++i) {
    char w[160];
    pe::where(fp[1], w, sizeof(w));
    len += std::snprintf(line + len, sizeof(line) - len, " %s", w);
    const auto* next = reinterpret_cast<const DWORD*>(uintptr_t(fp[0]));
    if (next <= fp) break;
    fp = next;
  }
  CORE_LOG("%s", line);
  // Frame pointers are often clobbered at the fault (ebp is a scratch register in optimized code):
  // stack values inside loaded modules' code are return-address candidates.
  len = std::snprintf(line, sizeof(line), "  stack refs:");
  const auto* sp = reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
  for (int i = 0; i < 128 && readable(sp + i, 4) && len < int(sizeof(line)) - 64; ++i) {
    const DWORD v = sp[i];
    const bool exe = v >= g_settings.code_lo && v < g_settings.code_hi;
    HMODULE m = nullptr;
    if (!exe && (v < 0x10000 || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                                    reinterpret_cast<LPCWSTR>(uintptr_t(v)), &m)))
      continue;
    char w[160];
    pe::where(v, w, sizeof(w));
    len += std::snprintf(line + len, sizeof(line) - len, " +%x:%s", i * 4, w);
  }
  CORE_LOG("%s", line);
}

struct DumpJob {  // static storage: a stack-overflow crash leaves little stack
  EXCEPTION_POINTERS* ep;  // null for an on-demand dump
  DWORD tid;
  bool full;
  wchar_t path[MAX_PATH];
};

std::atomic<bool> g_dumped{false};
std::atomic<bool> g_dump_busy{false};
LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;
using SetFilterFn = LPTOP_LEVEL_EXCEPTION_FILTER(WINAPI*)(LPTOP_LEVEL_EXCEPTION_FILTER);
SetFilterFn g_set_filter_orig = nullptr;

// Dump helper process (see dump_ipc.h). Started from a thread, never from DllMain, so CreateProcess
// does not run under the loader lock.
struct Helper {
  HANDLE map = nullptr, request = nullptr, done = nullptr, process = nullptr;
  dump_ipc::Block* block = nullptr;
  std::atomic<bool> ready{false};
} g_helper;

HANDLE inheritable(HANDLE h) {
  if (h) SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  return h;
}

DWORD WINAPI start_helper(void*) {
  Helper& h = g_helper;
  h.map = inheritable(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(dump_ipc::Block), nullptr));
  h.request = inheritable(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  h.done = inheritable(CreateEventW(nullptr, FALSE, FALSE, nullptr));
  HANDLE self = nullptr;
  DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self,
                  PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE | SYNCHRONIZE, TRUE, 0);
  h.block = h.map ? static_cast<dump_ipc::Block*>(MapViewOfFile(h.map, FILE_MAP_ALL_ACCESS, 0, 0, 0)) : nullptr;
  if (!h.block || !h.request || !h.done || !self) {
    CORE_LOG("crash: dump helper not started (setup error %lu): dumps in-process", GetLastError());
    return 1;
  }
  // Only these four handles are inherited, whatever the host process marked inheritable.
  HANDLE list[4] = {h.map, h.request, h.done, self};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  static uint8_t attr_buf[256];
  auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  wchar_t cmd[MAX_PATH + 64];
  swprintf_s(cmd, L"\"%s\" %x %x %x %x", g_settings.helper_exe.c_str(), unsigned(uintptr_t(h.map)),
             unsigned(uintptr_t(h.request)), unsigned(uintptr_t(h.done)), unsigned(uintptr_t(self)));
  const bool ok = size <= sizeof(attr_buf) && InitializeProcThreadAttributeList(attrs, 1, 0, &size) &&
                  UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, sizeof(list), nullptr,
                                            nullptr);
  si.lpAttributeList = attrs;
  if (!ok || !CreateProcessW(g_settings.helper_exe.c_str(), cmd, nullptr, nullptr, TRUE,
                             EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr, &si.StartupInfo, &pi)) {
    CORE_LOG("crash: dump helper not started (error %lu): dumps in-process", GetLastError());
    if (ok) DeleteProcThreadAttributeList(attrs);
    return 1;
  }
  DeleteProcThreadAttributeList(attrs);
  CloseHandle(pi.hThread);
  h.process = pi.hProcess;
  CloseHandle(self);
  h.ready = true;
  CORE_LOG("crash: dump helper started (pid %lu)", pi.dwProcessId);
  return 0;
}

// Fallback when the helper is missing: dbghelp in this process, from a separate thread. Can hang when
// the faulting thread holds the heap or loader lock (LESSONS.md), hence the short wait.
DWORD WINAPI dump_thread(void* arg) {
  const DumpJob& job = *static_cast<const DumpJob*>(arg);
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  wcscat_s(sys, L"\\dbghelp.dll");
  HMODULE dbghelp = LoadLibraryW(sys);
  auto fn = dbghelp ? reinterpret_cast<dump_ipc::MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"))
                    : nullptr;
  if (!fn) return 1;
  HANDLE f = CreateFileW(job.path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return 2;
  dump_ipc::ExceptionParam ex{job.tid, job.ep, FALSE};
  const BOOL ok = fn(GetCurrentProcess(), GetCurrentProcessId(), f, dump_ipc::dump_type(job.full), job.ep ? &ex : nullptr,
                     nullptr, nullptr);
  CloseHandle(f);
  return ok ? 0 : 3;
}

void run_dump(EXCEPTION_POINTERS* ep, bool full, const wchar_t* tag) {
  if (g_dump_busy.exchange(true)) {
    CORE_LOG("minidump skipped: another dump is being written");
    return;
  }
  static DumpJob job;
  job.ep = ep;
  job.tid = GetCurrentThreadId();
  job.full = full;
  SYSTEMTIME t;
  GetLocalTime(&t);
  swprintf_s(job.path, L"%s\\%s%s%04u%02u%02u_%02u%02u%02u.dmp", g_settings.dump_dir.c_str(),
             g_settings.dump_prefix.c_str(), tag, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
  const DWORD t0 = GetTickCount();
  DWORD rc = 4;
  const char* by = "helper";
  Helper& h = g_helper;
  if (h.ready) {
    // Only an event and a wait on this side: no heap, no loader lock.
    h.block->exception_pointers = uint32_t(uintptr_t(ep));
    h.block->thread_id = job.tid;
    h.block->full = full ? 1 : 0;
    h.block->result = 4;
    h.block->report = ep && !full ? static_cast<uint32_t>(g_settings.report) : 0;
    wcscpy_s(h.block->path, job.path);
    ResetEvent(h.done);
    SetEvent(h.request);
    HANDLE waits[2] = {h.done, h.process};
    const DWORD w = WaitForMultipleObjects(2, waits, FALSE, full ? 300000 : 60000);
    rc = w == WAIT_OBJECT_0 ? DWORD(h.block->result) : w == WAIT_OBJECT_0 + 1 ? 5 : 6;
  } else {
    by = "in-process";
    if (HANDLE th = CreateThread(nullptr, 0, dump_thread, &job, 0, nullptr)) {
      if (WaitForSingleObject(th, 15000) == WAIT_OBJECT_0) GetExitCodeThread(th, &rc);
      else rc = 6;
      CloseHandle(th);
    }
  }
  char path[MAX_PATH];
  WideCharToMultiByte(CP_UTF8, 0, job.path, -1, path, MAX_PATH, nullptr, nullptr);
  if (rc == 0) CORE_LOG("minidump written (%s) in %lu ms: %s", by, GetTickCount() - t0, path);
  else CORE_LOG("minidump failed (%s, step %lu%s): %s", by, static_cast<unsigned long>(rc), rc == 6 ? " timeout" : "", path);
  g_dump_busy = false;
}

void fatal_dump(EXCEPTION_POINTERS* ep, const char* how) {
  if (g_settings.dump_mode <= 0 || g_dumped.exchange(true)) return;
  char at[160];
  pe::where(reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress), at, sizeof(at));
  CORE_LOG("fatal: %s exception %08lx at %s thread %lu: writing minidump", how, ep->ExceptionRecord->ExceptionCode, at,
           GetCurrentThreadId());
  run_dump(ep, g_settings.dump_mode >= 2, L"");
}

LONG CALLBACK vectored(EXCEPTION_POINTERS* ep) {
  const DWORD code = ep->ExceptionRecord->ExceptionCode;
  if (!logged_code(code)) return EXCEPTION_CONTINUE_SEARCH;
  if (first_time(ep->ContextRecord->Eip)) log_fault(ep);
  else g_repeats.fetch_add(1);
  if (fail_fast(code)) fatal_dump(ep, "fail-fast");
  return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI unhandled(EXCEPTION_POINTERS* ep) {
  fatal_dump(ep, "unhandled");
  return g_previous ? g_previous(ep) : EXCEPTION_CONTINUE_SEARCH;
}

// The game's modules each set their own filter (CRT and engine DLLs); ours stays on top and chains to
// the latest one, which is what the caller would have been chained to anyway.
LPTOP_LEVEL_EXCEPTION_FILTER WINAPI set_filter_detour(LPTOP_LEVEL_EXCEPTION_FILTER f) {
  if (f == unhandled) return g_set_filter_orig(f);
  char by[160];
  pe::where(reinterpret_cast<uintptr_t>(_ReturnAddress()), by, sizeof(by));
  CORE_LOG("crash: unhandled-exception filter set by %s, chained below ours", by);
  LPTOP_LEVEL_EXCEPTION_FILTER prev = g_previous;
  g_previous = f;
  return prev;
}

std::atomic<bool> g_snap_running{false};

void on_snapshot_key() {
  CORE_LOG("snapshot key: writing full-memory snapshot");
  run_dump(nullptr, true, L"snap_");
  MessageBeep(MB_OK);
}

}  // namespace

void install(const Settings& s) {
  g_settings = s;
  AddVectoredExceptionHandler(1, vectored);
  g_previous = SetUnhandledExceptionFilter(unhandled);
  // kernelbase holds the implementation; kernel32's export forwards there, so one detour covers both.
  HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
  void* target = kb ? reinterpret_cast<void*>(GetProcAddress(kb, "SetUnhandledExceptionFilter")) : nullptr;
  if (!target) target = reinterpret_cast<void*>(&SetUnhandledExceptionFilter);
  hook::install_api(target, reinterpret_cast<void*>(&set_filter_detour), reinterpret_cast<void**>(&g_set_filter_orig),
                    "SetUnhandledExceptionFilter");
  CORE_LOG("crash: handler installed, dumps %s", s.dump_mode <= 0 ? "off" : s.dump_mode == 1 ? "small" : "full");
  if (!s.helper_exe.empty()) {
    if (GetFileAttributesW(s.helper_exe.c_str()) == INVALID_FILE_ATTRIBUTES) CORE_LOG("crash: dump helper missing: dumps in-process");
    else if (HANDLE th = CreateThread(nullptr, 0, start_helper, nullptr, 0, nullptr)) CloseHandle(th);
  }
}

void write_dump(const wchar_t* tag, bool full) { run_dump(nullptr, full, tag); }

void start_snapshot_key(const Hotkey& key) {
  if (!key.vk || g_snap_running.exchange(true)) return;
  watch_hotkey(key, on_snapshot_key);
}

}  // namespace core::crash
