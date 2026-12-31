#include "core/step_carry.h"

#include <cmath>

namespace core::step_carry {

uint32_t truncate(double ms) {
  if (!(ms > 0.0)) return 0;
  if (ms >= 4294967295.0) return 0xffffffffu;
  return static_cast<uint32_t>(ms);
}

uint32_t take(Carry& c, double ms) {
  if (!(ms >= 0.0) || ms > 1000.0) {
    c.acc_ms = 0.0;
    return truncate(ms);
  }
  const double total = c.acc_ms + ms;
  // 1e-4 ms: a step computed in float (0.005f * 1000 = 4.9999998) still counts as its whole ms.
  const double whole = std::floor(total + 1e-4);
  c.acc_ms = total - whole;
  return static_cast<uint32_t>(whole);
}

double anchored_clock_s(uint32_t anchor_ms, uint32_t base_ms, double since_ms) {
  const int32_t whole = static_cast<int32_t>(anchor_ms - base_ms);
  return (static_cast<double>(whole) + since_ms) * 0.001;
}

void add(Account& a, double real_ms, uint32_t given_ms) {
  ++a.steps;
  a.real_ms += real_ms;
  a.given_ms += given_ms;
}

double ratio(const Account& a) { return a.real_ms > 0.0 ? a.given_ms / a.real_ms : 0.0; }

}  // namespace core::step_carry
