#pragma once

#include <cstdint>

namespace core::frametime_stats {

// Frame-interval statistics for pacing: answers "how even are the frames?" (p50/p99/max and spread of the
// time between frame starts) and "how precise is the limiter?" (wait overshoot). A window is logged every
// window_ms of frame time and when the label changes (e.g. a limiter mode switch), so each line belongs to
// one setting. Totals are kept per label (up to kMaxLabels). Single-threaded: one caller thread.

constexpr int kMaxLabels = 8;

void configure(double window_ms);

// The label the next frames belong to (static string). A change closes the open window.
void set_label(const char* label);

// One frame: interval_ms since the previous frame start (< 0 = first frame, not counted), overshoot_ms of
// the limiter's wait (< 0 = the limiter did not wait this frame).
void frame(double interval_ms, double overshoot_ms);

// Logs and clears the open window ("frametime: ...").
void flush();

// One "frametime totals: <label> ..." line per label seen.
void log_totals();

struct Summary {
  uint32_t frames;
  double avg_ms, p50_ms, p99_ms, max_ms, sd_ms;
  uint32_t over_20ms;   // intervals > 20 ms (a missed 60 fps frame)
  uint32_t waits;
  double overshoot_avg_ms, overshoot_max_ms;
};
// Tests only.
Summary current();
Summary totals(const char* label);
void reset();

}  // namespace core::frametime_stats
