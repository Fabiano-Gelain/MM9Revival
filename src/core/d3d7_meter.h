#pragma once

#include <cstdint>

namespace core::d3d7_meter {

// Counts what a DirectDraw 7 / Direct3D 7 client uses: every interface method (core/com_meter), and
// for the methods that carry state, the values: render states and texture stage states with their
// distinct values, draw calls by primitive type and FVF, surfaces created by caps and pixel format,
// Lock/Blt/BltFast/Flip flags by surface kind, Clear flags, transforms, cooperative level and display
// modes. Objects created from the wrapped IDirectDraw7 are wrapped as they appear.

// Wraps an IDirectDraw7 returned by DirectDrawCreateEx.
void wrap_directdraw7(void* ddraw7);

// Writes the whole summary ("d3d7 ..." lines) to the log; `tag` starts the first line.
void report(const char* tag);

// Called on EndScene; every `period_ms` a one-line progress summary is logged (0 = never).
void set_period(uint32_t period_ms);

// Counters for tests and the periodic line.
struct Counts {
  uint64_t calls;
  uint64_t frames;  // EndScene
  uint64_t draws;
  uint64_t surfaces;
  int methods;  // distinct methods called
};
Counts counts();

void reset_for_test();

}  // namespace core::d3d7_meter
