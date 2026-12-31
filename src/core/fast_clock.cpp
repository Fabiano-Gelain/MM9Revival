#include "core/fast_clock.h"

namespace core::fast_clock {
namespace {

int64_t g_q0 = 0;
uint64_t g_t0 = 0;
double g_rate = 0;  // last measured ticks per ms
int64_t g_freq = 0;

int64_t qpc() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

}  // namespace

double ticks_per_ms() {
  if (!g_freq) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_q0 = qpc();
    g_t0 = now();
    g_freq = f.QuadPart;
    // First rate from a 5 ms spin, refined by every later call over the whole time since.
    while ((qpc() - g_q0) * 1000 < g_freq * 5) {
    }
  }
  const int64_t dq = qpc() - g_q0;
  const uint64_t dt = now() - g_t0;
  if (dq > 0) g_rate = static_cast<double>(dt) * static_cast<double>(g_freq) / (static_cast<double>(dq) * 1000.0);
  return g_rate > 0 ? g_rate : 1.0;
}

}  // namespace core::fast_clock
