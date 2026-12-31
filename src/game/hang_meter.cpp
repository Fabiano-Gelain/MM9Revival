#include "game/hang_meter.h"

#include <cstdio>
#include <cstring>

#include <windows.h>
#include <tlhelp32.h>

#include "core/frame_stats.h"
#include "core/log.h"
#include "core/pe.h"
#include "core/thread_sample.h"
#include "ddraw11/ddraw11.h"
#include "game/render_attach.h"
#include "game/render_backend.h"

// Where the render thread is when a frame takes too long: a watchdog thread notices that no swap happened
// for kHangMs and samples the render thread (eip + return addresses on its stack) every kSampleMs until the
// next swap, with our renderer's counters since the hang began (busy in ddraw11 or waiting elsewhere).
// Every kOthersEvery-th sample also samples every other thread of the process with its start address (F5.5 session
// 2026-12-09: the render thread waited in ntdll under AcGenral.DLL; which thread held it was not seen).

namespace mm9r::hang {
namespace {

constexpr double kHangMs = 1000, kSampleMs = 250;
constexpr int kMaxLinesPerHang = 120, kMaxHangs = 20, kOthersEvery = 4, kMaxOthers = 40;

volatile LONG g_frame = 0;
volatile double g_last_swap = 0;
HANDLE g_render = nullptr;

void after_swap() {
  if (!g_render) {
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                          GetCurrentThreadId());
    if (h) {
      g_last_swap = core::frame_stats::now_ms();
      MemoryBarrier();
      g_render = h;
      CORE_LOG("hang: watching render thread %lu (no swap for %.0f ms -> stack samples every %.0f ms)",
               GetCurrentThreadId(), kHangMs, kSampleMs);
    }
  }
  g_last_swap = core::frame_stats::now_ms();
  InterlockedIncrement(&g_frame);
}

void log_sample(LONG frame, double since, const ddraw11::Stats& base) {
  core::thread_sample::Sample s;
  if (!core::thread_sample::take(g_render, 64 * 1024, &s)) return;
  char line[1400];
  int n = std::snprintf(line, sizeof(line), "hang: frame %ld +%.0f ms at ", frame, since);
  core::pe::where(s.eip, line + n, sizeof(line) - n);
  n = static_cast<int>(std::strlen(line));
  n += std::snprintf(line + n, sizeof(line) - n, " |");
  for (int i = 0; i < s.count && i < 10 && n < static_cast<int>(sizeof(line)) - 120; ++i) {
    line[n++] = ' ';
    core::pe::where(s.returns[i], line + n, sizeof(line) - n);
    n = static_cast<int>(std::strlen(line));
  }
  if (render_backend::ours() && n < static_cast<int>(sizeof(line)) - 200) {
    const ddraw11::Stats c = ddraw11::stats_nolock();
    std::snprintf(line + n, sizeof(line) - n,
                  " | render11 +draws %llu +uploads %llu (%llu KB) +readbacks %llu (%.0f ms) +writebacks %llu "
                  "+presents %llu",
                  static_cast<unsigned long long>(c.draws - base.draws),
                  static_cast<unsigned long long>(c.uploads - base.uploads),
                  static_cast<unsigned long long>((c.upload_bytes - base.upload_bytes) >> 10),
                  static_cast<unsigned long long>(c.readbacks - base.readbacks), c.readback_ms - base.readback_ms,
                  static_cast<unsigned long long>(c.writebacks - base.writebacks),
                  static_cast<unsigned long long>(c.presents - base.presents));
    unsigned long owner = 0;
    long rec = 0, cnt = 0;
    ddraw11::lock_state(&owner, &rec, &cnt);
    n = static_cast<int>(std::strlen(line));
    std::snprintf(line + n, sizeof(line) - n, " | lock owner %lu recursion %ld count %ld", owner, rec, cnt);
  }
  CORE_LOG("%s", line);
}

// One line per other thread: start address, where it is, return addresses.
void log_others(LONG frame, double since) {
  using QueryFn = LONG(WINAPI*)(HANDLE, int, void*, ULONG, ULONG*);
  static const QueryFn query =
      reinterpret_cast<QueryFn>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread"));
  const DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId(), render = GetThreadId(g_render);
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  THREADENTRY32 te = {};
  te.dwSize = sizeof te;
  int n_logged = 0;
  for (BOOL ok = Thread32First(snap, &te); ok && n_logged < kMaxOthers; ok = Thread32Next(snap, &te)) {
    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self || te.th32ThreadID == render) continue;
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
    if (!h) continue;
    uintptr_t start = 0;
    if (query) query(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, nullptr);
    core::thread_sample::Sample s;
    const bool got = core::thread_sample::take(h, 64 * 1024, &s);
    CloseHandle(h);
    if (!got) continue;
    char line[1200];
    int n = std::snprintf(line, sizeof(line), "hang: frame %ld +%.0f ms other thread %lu start ", frame, since,
                          te.th32ThreadID);
    core::pe::where(start, line + n, sizeof(line) - n);
    n = static_cast<int>(std::strlen(line));
    n += std::snprintf(line + n, sizeof(line) - n, " at ");
    core::pe::where(s.eip, line + n, sizeof(line) - n);
    n = static_cast<int>(std::strlen(line));
    n += std::snprintf(line + n, sizeof(line) - n, " |");
    for (int i = 0; i < s.count && i < 8 && n < static_cast<int>(sizeof(line)) - 120; ++i) {
      line[n++] = ' ';
      core::pe::where(s.returns[i], line + n, sizeof(line) - n);
      n = static_cast<int>(std::strlen(line));
    }
    CORE_LOG("%s", line);
    ++n_logged;
  }
  CloseHandle(snap);
}

DWORD WINAPI watch(void*) {
  LONG hang_frame = -1;
  int lines = 0, hangs = 0;
  double next_sample = 0;
  ddraw11::Stats base = {};
  for (;;) {
    Sleep(50);
    if (!g_render) continue;
    const LONG frame = g_frame;
    const double now = core::frame_stats::now_ms(), since = now - g_last_swap;
    if (hang_frame >= 0 && frame != hang_frame) {
      CORE_LOG("hang: frame %ld ended (swap after the hang); %d samples logged", hang_frame, lines);
      hang_frame = -1;
    }
    if (since < kHangMs || g_frame != frame) continue;
    if (hang_frame != frame) {
      if (hangs >= kMaxHangs) continue;
      ++hangs;
      hang_frame = frame;
      lines = 0;
      next_sample = now;
      base = render_backend::ours() ? ddraw11::stats_nolock() : ddraw11::Stats{};
      CORE_LOG("hang: frame %ld: no swap for %.0f ms (hang %d)", frame, since, hangs);
    }
    if (now >= next_sample && lines < kMaxLinesPerHang) {
      log_sample(frame, since, base);
      if (lines % kOthersEvery == 0) log_others(frame, since);
      ++lines;
      next_sample = now + kSampleMs;
    }
  }
}

}  // namespace

void install() {
  render_attach::on_swap(nullptr, &after_swap);
  HANDLE t = CreateThread(nullptr, 0, &watch, nullptr, 0, nullptr);
  if (t) CloseHandle(t);
}

}  // namespace mm9r::hang
