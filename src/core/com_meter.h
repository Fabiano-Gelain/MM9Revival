#pragma once

#include <cstdint>

namespace core::com_meter {

// Counts every call made through the vtables of COM objects (32-bit, __stdcall methods). Each vtable seen
// is patched once: each slot points to a small thunk that counts the call with its return address and then
// jumps to a typed hook (if one is registered for that interface slot) or to the original method. Calls
// whose return address lies inside the module that owns the vtable are counted apart as internal (the
// implementation calling itself), so the external counts are what the client asked for.

struct Iface {
  const char* name;
  const char* const* methods;
  int count;
};

// Called on the first external call of each interface method (per interface, not per vtable).
using FirstSeenFn = void (*)(const Iface* iface, int slot, uintptr_t return_address);
void set_first_seen(FirstSeenFn fn);

// Registers a typed hook for iface slot, before any object of that interface is wrapped. The hook gets
// the original method from original(self, slot).
void set_typed(const Iface* iface, int slot, void* hook);

// Patches obj's vtable (once per distinct vtable) for iface. Returns false if obj is null, the table is
// full or the vtable does not point into a loaded module (nothing is changed then). Every slot must
// point into the module that implements slot 3 (the first non-IUnknown method; core::hook::swap_table).
// Logged once per vtable.
bool wrap(void* obj, const Iface* iface);

// True if the call being handled by a typed hook on this thread came from a module that implements a
// wrapped vtable (the runtime calling itself); typed hooks skip value recording then.
bool last_internal();

// Original method of a wrapped object's vtable slot (null if the vtable is not wrapped).
void* original(const void* obj, int slot);

// Iface of a wrapped object (null if its vtable is not wrapped).
const Iface* iface_of(const void* obj);

// Totals per interface method, summed over every vtable of that interface.
struct MethodTotal {
  const Iface* iface;
  int slot;
  uint64_t calls;     // external
  uint64_t internal;  // from the owner module itself
};
// Fills up to max entries (methods with at least one call), sorted by interface then slot. Returns count.
int totals(MethodTotal* out, int max);

// Number of vtables wrapped, total external calls, threads seen (first 8) and their call counts.
struct Summary {
  int vtables;
  uint64_t calls;
  int threads;
  unsigned long thread_id[8];
  uint64_t thread_calls[8];
};
Summary summary();

// Test only: forget every wrapped vtable (the patched tables are restored).
void reset_for_test();

}  // namespace core::com_meter
