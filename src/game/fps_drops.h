#pragma once

#include "core/fps_drop.h"

namespace mm9r::fps_drops {

// Drop recorder (F5.5ic): while the player walks, every 250 ms one row in <mod folder>\fps_track.csv (time, world,
// camera position and yaw, fps, ms of each part of the frame, draws, effect switches) and per frame-rate drop one
// "fps_drop:" log line: where, how long, how slow and which parts grew. Limit: [Debug] DropFps (default 160).
// Read with tools/drops.py. Meter `fps_drops`.
enum Part {
  kMirror, kVisible, kLight, kOurDraws, kEngine, kSunTiles, kLamps, kFar, kStatic, kPresent, kRest,  // ms, disjoint
  kGpu,  // GPU clock from the first to the last command of a frame, idle gaps included: not a load figure, not in the sum
  kRun,  // ms the render thread really ran in the frame (its cycle count): far below the work = it was put off its core
  kProbe,  // us of a fixed calculation (cpu_state): higher = this core ran slower at that moment
  kGpuPass0,  // GPU ms by pass, ddraw11::GpuPass order (F5.5ib4)
  kClock = kGpuPass0 + 10, kMemClock, kPstate, kGpuLoad,  // gpu_clock: MHz, MHz, performance state (0 = fastest), %
  kWide,     // us of a calculation that fills the core's units: grows when the core's other half is busy, kProbe does not
  kMoves,    // 1 when the render thread changed its logical processor since the last frame
  kSibling   // % busy of the other half of the render thread's core, the last ~50 ms (cpu_core)
};
void install();
struct Switches {
  bool sun, lamps, water;
};
// One presented frame that drew a game scene.
void frame(double ms, const float part[core::fps_drop::kParts], float draws, const Switches& sw);
// kRun and kProbe of the frame that just ended (render thread, once per frame).
void cpu_state(float* run_ms, float* probe_us);
void flush(const char* why);

}  // namespace mm9r::fps_drops
