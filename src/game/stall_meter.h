#pragma once

namespace mm9r::stall {

// Stall meter (docs/research/performance.md, D25): frames >= 100 ms with the time spent in surface
// tiling (OptimizeSurface), surface creation and world loading; world load times. `detail` (test profile)
// adds one line per OptimizeSurface call and file-read time on the render thread.
void install(bool detail);

// Session totals at exit.
void finish();

}  // namespace mm9r::stall
