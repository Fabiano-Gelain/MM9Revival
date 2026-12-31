#pragma once

#include <windows.h>

#include <winternl.h>  // NTSTATUS
#include <hidusage.h>
#include <hidpi.h>

namespace core::hid_guard {

// Legacy DirectInput (dinput.dll, also dinput8.dll) sizes its HID axis pool by
// HIDP_CAPS.NumberInputValueCaps but writes one record per usage of every input value cap; a collection
// whose ranges hold more usages than caps overruns the heap block. The guard hooks hid.dll!HidP_GetCaps
// and reports such a collection as invalid, so DirectInput skips it instead of corrupting the heap.
// Any other collection is returned unchanged.

// Number of input value usages of `n` value caps (a range counts UsageMax - UsageMin + 1).
unsigned count_value_usages(const HIDP_VALUE_CAPS* caps, unsigned n);

// True if a collection with `value_caps` input value caps and `usages` usages overruns the pool.
inline bool overruns(unsigned value_caps, unsigned usages) { return usages > value_caps; }

// Hooks hid.dll!HidP_GetCaps (loaded from the system directory). Call outside DllMain, before the first
// DirectInput device enumeration. Safe to call more than once; returns true once installed.
bool install();

// Collections rejected so far (each is also logged as a "hid_guard:" line).
int hits();

}  // namespace core::hid_guard
