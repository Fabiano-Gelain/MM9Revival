#pragma once

#include <windows.h>

namespace core::heap_shim {

// Windows AppCompat EmulateHeap (AcGenral.dll, docs/research/emulate_heap.md): every user of GetProcessHeap shares an
// emulated Win9x heap behind one critical section. route_alloc_side() takes over the 4 allocation-side hooks
// (GetProcessHeap, HeapCreate, LocalAlloc, GlobalAlloc):
// - Mode::by_caller (D219): a call from a game module goes on to the shim (its original code through a trampoline),
//   so the game keeps the tolerant emulated heaps it was shipped with; a call from Windows (folder), the driver or our
//   own module goes to the real function, off the shim's lock.
// - Mode::all_real (D212): every call goes to the real function.
// Every free/size/realloc hook stays and still routes memory by handle and pointer. Each hook is found through the
// shim's own GetProcAddress hook, must lie in AcGenral.dll and start with the expected bytes, else it is left alone.
// Call as early as possible (before the exe's CRT makes its heap).
enum class Mode { by_caller, all_real };

struct Result {
  bool shim_loaded = false;  // AcGenral.dll in the process
  int redirected = 0;        // hooks taken over
  int not_hooked = 0;        // the API is not hooked (GetProcAddress gave a non-AcGenral address)
  int refused = 0;           // hooked, but the bytes or the real target did not check out
  char detail[512] = "";     // one "name: what" item per API
};
Result route_alloc_side(Mode mode);

// Calls routed so far by Mode::by_caller: to the shim (game) and to the real function, and module ranges cached.
struct Counts {
  long shim = 0;
  long real = 0;
  long ranges = 0;
};
Counts counts();

// Mode::by_caller rule for one module file path: a game caller is any module outside the Windows folder that is not
// ours. windows_dir without a trailing slash; comparison ignores case.
bool game_module_path(const wchar_t* module_path, const wchar_t* windows_dir, bool ours);

// Test seam: takes over one hook-shaped function (hot-patch prologue at hook) the way route_alloc_side does, with
// real as the non-game target. The function at hook must be stdcall with one DWORD argument returning a pointer.
// After it, a call to hook from a game caller runs the original hook body. Returns false if refused.
bool route_test_function(void* hook, void* real);
// The verdict for a return address (cached per module range).
bool game_caller(const void* return_address);
// Test seam: -1 normal verdicts, 0 every caller real, 1 every caller game.
void force_route_for_test(int verdict);

// The real address of an export, read from the module's export table (GetProcAddress may be hooked by the shim);
// forwarders are followed through modules already loaded. Null if absent.
void* real_export(HMODULE module, const char* name);

// The exe's import slot of dll!func points into AcGenral.dll (the shim hooked it): for the log.
bool import_points_into_shim(HMODULE module, const char* func);

}  // namespace core::heap_shim
