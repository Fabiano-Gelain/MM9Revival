#include "core/heap_shim.h"

#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

#pragma intrinsic(_ReturnAddress)

namespace core::heap_shim {
namespace {

// ---- Mode::by_caller state -------------------------------------------------------------------------------------
// Slots: 0 GetProcessHeap, 1 HeapCreate, 2 LocalAlloc, 3 GlobalAlloc, 4 test seam.
constexpr int kSlots = 5;
void* g_tramp[kSlots] = {};  // the shim's original code: copied first instruction(s) + jmp back
void* g_real[kSlots] = {};   // the real kernel32 function
uint8_t* g_tramp_page = nullptr;
size_t g_tramp_used = 0;

// Module ranges already judged. Readers scan without a lock: an entry is complete before g_range_count grows past it.
// A module unloaded and another loaded at the same range keeps the old verdict: either way is a configuration that
// already ran (all real = D212, all shim = stock GOG).
struct Range {
  uintptr_t lo, hi;
  bool game;
};
constexpr long kMaxRanges = 256;
Range g_ranges[kMaxRanges];
volatile long g_range_count = 0;
SRWLOCK g_range_lock = SRWLOCK_INIT;
wchar_t g_windows_dir[MAX_PATH] = L"";
HMODULE g_self = nullptr;
HMODULE g_shim = nullptr;
volatile long g_count_shim = 0, g_count_real = 0;
int g_forced = -1;
thread_local int t_judging = 0;  // a lookup on this thread calls into the loader; anything it allocates goes real

bool in_module(HMODULE m, const void* p) {
  if (!m || !p) return false;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(m) + dos->e_lfanew);
  const uintptr_t lo = reinterpret_cast<uintptr_t>(m), a = reinterpret_cast<uintptr_t>(p);
  return a >= lo && a < lo + nt->OptionalHeader.SizeOfImage;
}

// The real address of an export, read from the export table (GetProcAddress is hooked by the shim); forwarders
// ("KERNELBASE.HeapCreate") are followed through modules already loaded.
void* export_of(HMODULE m, const char* name, int depth) {
  if (!m || depth > 4) return nullptr;
  const auto* base = reinterpret_cast<const uint8_t*>(m);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(m)->e_lfanew);
  const IMAGE_DATA_DIRECTORY& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  if (!dd.VirtualAddress) return nullptr;
  const auto* ed = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dd.VirtualAddress);
  const auto* names = reinterpret_cast<const DWORD*>(base + ed->AddressOfNames);
  const auto* ords = reinterpret_cast<const WORD*>(base + ed->AddressOfNameOrdinals);
  const auto* funcs = reinterpret_cast<const DWORD*>(base + ed->AddressOfFunctions);
  for (DWORD i = 0; i < ed->NumberOfNames; ++i) {
    if (std::strcmp(reinterpret_cast<const char*>(base + names[i]), name) != 0) continue;
    const DWORD rva = funcs[ords[i]];
    if (rva >= dd.VirtualAddress && rva < dd.VirtualAddress + dd.Size) {  // forwarder "DLL.Func"
      const char* fwd = reinterpret_cast<const char*>(base + rva);
      const char* dot = std::strchr(fwd, '.');
      if (!dot || dot - fwd > 120) return nullptr;
      char dll[128];
      std::memcpy(dll, fwd, dot - fwd);
      dll[dot - fwd] = 0;
      HMODULE t = GetModuleHandleA(dll);
      return t ? export_of(t, dot + 1, depth + 1) : nullptr;
    }
    return const_cast<uint8_t*>(base + rva);
  }
  return nullptr;
}

// Expected first bytes of each hook (AcGenral 10.0.26100, docs/research/emulate_heap.md): the hot-patch prologue
// mov edi,edi / push ebp / mov ebp,esp, except GetProcessHeap: cmp byte ptr [abs32], 0.
bool bytes_ok(const uint8_t* p, bool get_process_heap) {
  if (get_process_heap) return p[0] == 0x80 && p[1] == 0x3d && p[6] == 0x00;
  return p[0] == 0x8b && p[1] == 0xff && p[2] == 0x55 && p[3] == 0x8b && p[4] == 0xec;
}

bool write_jump(uint8_t* at, const void* to) {
  DWORD old = 0;
  if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) return false;
  const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(to) - reinterpret_cast<intptr_t>(at + 5));
  at[0] = 0xe9;
  std::memcpy(at + 1, &rel, 4);
  VirtualProtect(at, 5, old, &old);
  FlushInstructionCache(GetCurrentProcess(), at, 5);
  return true;
}

// A trampoline running the shim's original code: its first n bytes (whole, position-independent instructions:
// mov edi,edi / push ebp / mov ebp,esp, or cmp byte ptr [abs32],0) then a jump to hook + n.
void* make_trampoline(const uint8_t* hook, size_t n) {
  if (!g_tramp_page) {
    g_tramp_page = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!g_tramp_page) return nullptr;
  }
  if (g_tramp_used + n + 5 > 4096) return nullptr;
  uint8_t* t = g_tramp_page + g_tramp_used;
  std::memcpy(t, hook, n);
  const int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(hook + n) - reinterpret_cast<intptr_t>(t + n + 5));
  t[n] = 0xe9;
  std::memcpy(t + n + 1, &rel, 4);
  g_tramp_used += (n + 5 + 15) & ~size_t(15);
  FlushInstructionCache(GetCurrentProcess(), t, n + 5);
  return t;
}

void init_by_caller();

bool judge(uintptr_t a) {
  init_by_caller();
  HMODULE m = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(a), &m) || !m)
    return false;  // not in a module (generated code): real
  bool game;
  if (m == g_shim) {
    game = true;  // the shim calling itself keeps its own behavior
  } else {
    wchar_t path[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(m, path, MAX_PATH * 2);
    game = n > 0 && n < MAX_PATH * 2 && game_module_path(path, g_windows_dir, m == g_self);
  }
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(m) +
                                                             reinterpret_cast<const IMAGE_DOS_HEADER*>(m)->e_lfanew);
  const uintptr_t lo = reinterpret_cast<uintptr_t>(m), hi = lo + nt->OptionalHeader.SizeOfImage;
  AcquireSRWLockExclusive(&g_range_lock);
  const long c = g_range_count;
  bool known = false;
  for (long i = 0; i < c; ++i) known = known || (a >= g_ranges[i].lo && a < g_ranges[i].hi);
  if (!known && c < kMaxRanges) {
    g_ranges[c] = Range{lo, hi, game};
    InterlockedExchange(&g_range_count, c + 1);
  }
  ReleaseSRWLockExclusive(&g_range_lock);
  return game;
}

bool route_game(const void* ret) {
  const bool game = game_caller(ret);
  InterlockedIncrement(game ? &g_count_shim : &g_count_real);
  return game;
}

using GetProcessHeapFn = HANDLE(WINAPI*)();
using HeapCreateFn = HANDLE(WINAPI*)(DWORD, SIZE_T, SIZE_T);
using LocalAllocFn = HLOCAL(WINAPI*)(UINT, SIZE_T);
using GlobalAllocFn = HGLOBAL(WINAPI*)(UINT, SIZE_T);
using TestFn = void*(WINAPI*)(DWORD);

HANDLE WINAPI d_GetProcessHeap() {
  return reinterpret_cast<GetProcessHeapFn>(g_tramp[0] && route_game(_ReturnAddress()) ? g_tramp[0] : g_real[0])();
}
HANDLE WINAPI d_HeapCreate(DWORD flags, SIZE_T initial, SIZE_T maximum) {
  return reinterpret_cast<HeapCreateFn>(g_tramp[1] && route_game(_ReturnAddress()) ? g_tramp[1] : g_real[1])(
      flags, initial, maximum);
}
HLOCAL WINAPI d_LocalAlloc(UINT flags, SIZE_T bytes) {
  return reinterpret_cast<LocalAllocFn>(g_tramp[2] && route_game(_ReturnAddress()) ? g_tramp[2] : g_real[2])(flags,
                                                                                                             bytes);
}
HGLOBAL WINAPI d_GlobalAlloc(UINT flags, SIZE_T bytes) {
  return reinterpret_cast<GlobalAllocFn>(g_tramp[3] && route_game(_ReturnAddress()) ? g_tramp[3] : g_real[3])(flags,
                                                                                                              bytes);
}
void* WINAPI d_Test(DWORD v) {
  return reinterpret_cast<TestFn>(g_tramp[4] && route_game(_ReturnAddress()) ? g_tramp[4] : g_real[4])(v);
}
void* const kDispatch[kSlots] = {reinterpret_cast<void*>(&d_GetProcessHeap), reinterpret_cast<void*>(&d_HeapCreate),
                                 reinterpret_cast<void*>(&d_LocalAlloc), reinterpret_cast<void*>(&d_GlobalAlloc),
                                 reinterpret_cast<void*>(&d_Test)};

void init_by_caller() {
  if (!g_self)
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&init_by_caller), &g_self);
  if (!g_windows_dir[0]) {
    const UINT n = GetSystemWindowsDirectoryW(g_windows_dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) g_windows_dir[0] = 0;
    else if (g_windows_dir[n - 1] == L'\\') g_windows_dir[n - 1] = 0;
  }
}

// Takes over one hook: by_caller -> trampoline + jump to our dispatcher; all_real -> jump to the real function.
bool take_over(int slot, uint8_t* hook, void* real, size_t first_len, Mode mode) {
  if (mode == Mode::all_real) return write_jump(hook, real);
  init_by_caller();
  g_real[slot] = real;
  void* t = make_trampoline(hook, first_len);
  if (!t) return false;
  g_tramp[slot] = t;
  if (write_jump(hook, kDispatch[slot])) return true;
  g_tramp[slot] = nullptr;
  return false;
}

}  // namespace

bool game_module_path(const wchar_t* module_path, const wchar_t* windows_dir, bool ours) {
  if (ours || !module_path || !module_path[0]) return false;
  const size_t n = windows_dir ? std::wcslen(windows_dir) : 0;
  if (n == 0) return true;
  return !(_wcsnicmp(module_path, windows_dir, n) == 0 && module_path[n] == L'\\');
}

bool game_caller(const void* return_address) {
  if (g_forced >= 0) return g_forced == 1;
  const uintptr_t a = reinterpret_cast<uintptr_t>(return_address);
  const long c = g_range_count;
  for (long i = 0; i < c; ++i)
    if (a >= g_ranges[i].lo && a < g_ranges[i].hi) return g_ranges[i].game;
  if (t_judging) return false;
  ++t_judging;
  const bool game = judge(a);
  --t_judging;
  return game;
}

void force_route_for_test(int verdict) { g_forced = verdict; }

Counts counts() { return Counts{g_count_shim, g_count_real, g_range_count}; }

bool route_test_function(void* hook, void* real) {
  auto* h = static_cast<uint8_t*>(hook);
  return bytes_ok(h, false) && take_over(4, h, real, 5, Mode::by_caller);
}

void* real_export(HMODULE module, const char* name) { return export_of(module, name, 0); }

bool import_points_into_shim(HMODULE module, const char* func) {
  HMODULE ac = GetModuleHandleW(L"AcGenral.dll");
  if (!ac || !module) return false;
  const auto* base = reinterpret_cast<const uint8_t*>(module);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(module)->e_lfanew);
  const IMAGE_DATA_DIRECTORY& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (!dd.VirtualAddress) return false;
  for (const auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dd.VirtualAddress); d->Name; ++d) {
    if (!d->OriginalFirstThunk) continue;
    const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
    const auto* slots = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + d->FirstThunk);
    for (; names->u1.AddressOfData; ++names, ++slots) {
      if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
      const auto* ibn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
      if (std::strcmp(reinterpret_cast<const char*>(ibn->Name), func) == 0)
        return in_module(ac, reinterpret_cast<const void*>(slots->u1.Function));
    }
  }
  return false;
}

Result route_alloc_side(Mode mode) {
  Result r;
  HMODULE ac = GetModuleHandleW(L"AcGenral.dll");
  r.shim_loaded = ac != nullptr;
  if (!ac) return r;
  g_shim = ac;
  int slot = 0;
  HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  static const char* const kFuncs[] = {"GetProcessHeap", "HeapCreate", "LocalAlloc", "GlobalAlloc"};
  size_t at = 0;
  for (const char* f : kFuncs) {
    const char* what;
    const bool gph = std::strcmp(f, "GetProcessHeap") == 0;
    // The shim's GetProcAddress hook answers with its own hook for a hooked API.
    auto* hook = reinterpret_cast<uint8_t*>(GetProcAddress(k32, f));
    void* real = real_export(k32, f);
    if (!in_module(ac, hook)) {
      ++r.not_hooked;
      what = "not hooked";
    } else if (!real || in_module(ac, real)) {
      ++r.refused;
      what = "REFUSED (no real export)";
    } else if (!bytes_ok(hook, gph)) {
      ++r.refused;
      what = "REFUSED (unexpected bytes)";
    } else if (!take_over(slot, hook, real, gph ? 7 : 5, mode)) {
      ++r.refused;
      what = "REFUSED (VirtualProtect or trampoline)";
    } else {
      ++r.redirected;
      what = mode == Mode::all_real ? "real" : "by caller";
    }
    ++slot;
    const int n = std::snprintf(r.detail + at, sizeof(r.detail) - at, "%s%s: %s", at ? ", " : "", f, what);
    if (n > 0 && at + n < sizeof(r.detail)) at += n;
  }
  return r;
}

}  // namespace core::heap_shim
