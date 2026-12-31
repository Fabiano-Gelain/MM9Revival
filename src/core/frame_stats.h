#pragma once

#include <cstdint>

namespace core::frame_stats {

// Per-frame cost accounting for the stall meter. Callers measure work with now_ms() and add() it to a
// named counter; frame_end() closes the frame and logs it when it lasted at least the threshold, with
// every counter that had work in it. Single-threaded by design: all calls from the thread that presents.

constexpr int kMaxCounters = 16;

void configure(double threshold_ms);
double now_ms();

// Registers a counter (same name -> same id). Returns -1 when the table is full.
int counter(const char* name);
void add(int id, double ms, uint64_t amount = 0);

// Closes the frame that started at the previous frame_end (the first call only sets the start).
// Returns true when the frame was logged as a stall ("stall: frame ...").
bool frame_end(double now);

// Frames closed so far; safe to read from any thread (mark key, other meters).
uint32_t frames();

// Session summary: frames, stalls, worst frame, totals per counter ("stall totals: ...").
void log_totals();

// Tests only: forget counters and frames.
void reset();

}  // namespace core::frame_stats
