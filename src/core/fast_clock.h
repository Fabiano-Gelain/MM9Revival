#pragma once

#include <windows.h>
#include <intrin.h>

#include <cstdint>

namespace core::fast_clock {

// A cheap clock for timers that run thousands of times per frame (F5.5b): the CPU time-stamp counter (invariant on
// current CPUs), ~tens of cycles per read. QueryPerformanceCounter is much dearer in this 32-bit process (render
// thread profile: ~7-10% of its running time went to the draw-path timers). Converted to milliseconds against QPC.
inline uint64_t now() { return __rdtsc(); }

// Counter ticks per millisecond, measured against QPC from the first call on (a short spin on the very first call;
// later calls refine it over the time since). Thread-safe enough for meters (benign races on doubles).
double ticks_per_ms();

inline double ms(uint64_t ticks) { return static_cast<double>(ticks) / ticks_per_ms(); }

}  // namespace core::fast_clock
