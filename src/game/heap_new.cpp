// Our DLL's operator new/delete on the real process heap through ntdll's own RtlAllocateHeap/RtlFreeHeap (export
// table, not the import slots): GOG's EmulateHeap shim (docs/research/emulate_heap.md) puts every GetProcessHeap
// user behind one emulated heap and one lock, and our C runtime got that heap before DllMain ran. With the PEB heap
// handle and the real functions none of our allocations touch the shim. Replaced from the first allocation (link
// time), so every block freed here was allocated here. Aligned forms are left to the C runtime (they pair there).

#include <windows.h>
#include <intrin.h>

#include <cstddef>
#include <cstdint>
#include <new>

#include "core/heap_shim.h"

namespace {

using AllocFn = void*(NTAPI*)(void*, ULONG, SIZE_T);
using FreeFn = BOOLEAN(NTAPI*)(void*, ULONG, void*);

struct Real {
  void* heap = nullptr;
  AllocFn alloc = nullptr;
  FreeFn free = nullptr;
};

// Resolved on first use (operator new runs during C runtime start-up, before static constructors); a race only
// writes the same values twice.
const Real& real() {
  static Real r;
  if (!r.free) {
    const auto* peb = reinterpret_cast<const uint8_t*>(__readfsdword(0x30));
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    Real t;
    t.heap = *reinterpret_cast<void* const*>(peb + 0x18);  // PEB.ProcessHeap (x86)
    t.alloc = reinterpret_cast<AllocFn>(core::heap_shim::real_export(nt, "RtlAllocateHeap"));
    t.free = reinterpret_cast<FreeFn>(core::heap_shim::real_export(nt, "RtlFreeHeap"));
    if (!t.alloc || !t.free) {  // never expected: fall back to the import slots
      t.alloc = reinterpret_cast<AllocFn>(GetProcAddress(nt, "RtlAllocateHeap"));
      t.free = reinterpret_cast<FreeFn>(GetProcAddress(nt, "RtlFreeHeap"));
    }
    r.heap = t.heap;
    r.alloc = t.alloc;
    r.free = t.free;
  }
  return r;
}

void* take(size_t n) { return real().alloc(real().heap, 0, n ? n : 1); }
void give(void* p) {
  if (p) real().free(real().heap, 0, p);
}

}  // namespace

void* operator new(size_t n) {
  if (void* p = take(n)) return p;
  throw std::bad_alloc();
}
void* operator new[](size_t n) {
  if (void* p = take(n)) return p;
  throw std::bad_alloc();
}
void* operator new(size_t n, const std::nothrow_t&) noexcept { return take(n); }
void* operator new[](size_t n, const std::nothrow_t&) noexcept { return take(n); }
void operator delete(void* p) noexcept { give(p); }
void operator delete[](void* p) noexcept { give(p); }
void operator delete(void* p, size_t) noexcept { give(p); }
void operator delete[](void* p, size_t) noexcept { give(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { give(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { give(p); }
