#pragma once

#include <cstdint>

namespace core::pace_stats {

// Game pace accounting: for each simulation step, the wall-clock time since the previous step and the
// game time the step advanced. Answers "does game time run at the speed of real time?" (ratio game/wall)
// and how many steps were shorter than a threshold (an engine that clamps its step to a minimum runs
// fast above 1/threshold steps per second). Single-threaded: all calls from the thread that steps.

constexpr double kStallMs = 250.0;

void configure(double window_ms, double short_step_ms);

// One step: wall_ms since the previous step (the first step of a session passes < 0 and is not counted),
// game_s advanced by the step. Steps with game_s <= 0 (paused game) are counted as idle, and steps longer than
// kStallMs (world loads, renderer restarts: the engine clamps them to 0.2 s of game time) as stalls; both are
// kept out of the ratio and the step statistics. Logs a "pace:" window line every window_ms of wall time.
void step(double wall_ms, double game_s);

// Logs and clears the open window now (e.g. a setting changed mid-session).
void flush();

// Session summary ("pace totals: ...").
void log_totals();

struct Window {
  uint32_t steps;      // active steps (game time advanced)
  double wall_ms;      // wall time of active steps
  uint32_t idle_steps;
  double idle_ms;
  uint32_t stall_steps;
  double stall_ms;
  double game_s;
  uint32_t short_steps;
  double min_ms;
  double max_ms;
  double game_sq_ms;  // sum of squared game steps (ms^2): step spread
  // Game steps by whole ms (rounded): [0..kHistLast-1], kHistLast = that or longer. Shows a clamp (all at
  // 10) or a coarse clock (steps alternating 5/6 ms at 180 fps).
  static constexpr int kHistLast = 21;
  uint32_t hist[kHistLast + 1];
};
// Spread (standard deviation) of the game steps in ms; 0 with < 2 steps.
double game_step_sd_ms(const Window& w);
// Current (open) window and session totals; tests only.
Window current();
Window totals();
void reset();

}  // namespace core::pace_stats
