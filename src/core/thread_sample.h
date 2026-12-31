#pragma once

#include <windows.h>

#include <cstdint>

namespace core::thread_sample {

// One look at another thread: its instruction pointer and the values on its stack that look like return
// addresses into executable images (core::stack_scan::after_call), innermost first. While the thread is
// suspended only its context and a raw copy of its stack are taken (no API that could wait on a lock the
// thread holds); the analysis runs after it resumes. Heuristic, like stack_scan.
struct Sample {
  uintptr_t eip = 0;
  int count = 0;
  uintptr_t returns[16] = {};
};

// thread needs THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT. Scans at most max_bytes of stack.
bool take(HANDLE thread, uint32_t max_bytes, Sample* out);

}  // namespace core::thread_sample
