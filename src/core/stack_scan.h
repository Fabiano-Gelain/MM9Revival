#pragma once

#include <cstdint>

namespace core::stack_scan {

// True when the code bytes before `a` form a call (E8 rel32, or FF /2 call r/m32 in its 2-, 3- and 6-byte
// forms); `lo` is the lowest readable code address (the module base).
bool after_call(uintptr_t a, uintptr_t lo);

// Scans the current thread's raw stack from `from` upward (at most max_bytes, never past the stack base) for
// values inside [lo, hi) that look like return addresses (after_call) and are not rejected by `skip`
// (may be null). Writes up to `max` distinct addresses in stack order; returns how many. For code built
// without frame pointers, where a frame-pointer walk stops early. Results are heuristic.
int find_returns(const void* from, uint32_t max_bytes, uintptr_t lo, uintptr_t hi, bool (*skip)(uintptr_t),
                 uintptr_t* out, int max);

}  // namespace core::stack_scan
