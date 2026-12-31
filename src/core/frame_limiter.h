#pragma once

namespace core::frame_limiter {

// Frame-rate cap with absolute deadlines: frame k is released at start + k * period, so a short sleep
// overshoot on one frame does not delay the next ones (no drift). A frame that ends more than one period
// late resynchronizes to "now" instead of rushing several frames to catch up.

struct Pacer {
  double period_ms = 0.0;    // 0 = no cap
  double deadline_ms = -1.0; // release time of the next frame; < 0 = not started
};

// Pure planning step (tests use a fake clock): returns the time the current frame should be released at
// (>= now_ms) and advances the deadline by one period.
double plan(Pacer& p, double now_ms);

// Forget the cadence (period change, mode switch, long pause).
void reset(Pacer& p, double period_ms);

// Blocks until the high-resolution clock (frame_stats::now_ms) reaches until_ms: a high-resolution
// waitable timer for the bulk, then a short spin for the last fraction of a millisecond. Returns the
// overshoot in ms (time past until_ms when it returned; >= 0).
double wait_until(double until_ms);

// True when wait_until uses a high-resolution waitable timer (Windows 10 1803+); false = coarse timer.
bool high_resolution_timer();

// Current refresh rate of the primary display in Hz (0 when unknown).
int display_hz();

// Frame rate for "auto": the refresh rate divided by the whole number that brings it closest to target_fps,
// so each frame lasts a whole number of refreshes (179 Hz, 60 -> 59.67). Returns target_fps when hz <= 0.
double refresh_locked_fps(int hz, double target_fps);

}  // namespace core::frame_limiter
