#pragma once

#include <cstdint>

namespace core::step_carry {

// Whole-millisecond time feeds. Old engines often advance animations by an integer count of ms per step,
// truncated from the step in seconds; with short steps (high frame rates) the lost fraction grows (5.6 ms
// steps lose up to 0.99 ms each). take() carries the fraction to the next step so the whole ms handed out
// follow real time; truncate() is the stock behavior.

struct Carry {
  double acc_ms = 0.0;  // fraction not handed out yet
};

// Stock: chop toward zero (x87 rounding mode "chop", as _ftol does); negative -> 0.
uint32_t truncate(double ms);

// Carried: whole ms of (pending fraction + ms). A step outside [0, 1000] ms (world load, clock reset) is
// handed out truncated and clears the pending fraction.
uint32_t take(Carry& c, double ms);

// A ms clock "(timeGetTime() - base) * 0.001" refined with a high-resolution counter: anchor_ms is the ms
// counter read together with the high-resolution counter, since_ms the high-resolution time since then. The
// game may move base to a later "now" (world loads), so anchor - base is signed. Seconds.
double anchored_clock_s(uint32_t anchor_ms, uint32_t base_ms, double since_ms);

// Real time fed vs whole ms handed out, per window and for the session.
struct Account {
  uint32_t steps = 0;
  double real_ms = 0.0;
  double given_ms = 0.0;
};
void add(Account& a, double real_ms, uint32_t given_ms);
// given / real (1.0 = the animations follow real time); 0 when nothing was fed.
double ratio(const Account& a);

}  // namespace core::step_carry
