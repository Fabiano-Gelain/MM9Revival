#include "core/frame_limiter.h"

#include <windows.h>

#include <cmath>

#include "core/frame_stats.h"

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace core::frame_limiter {
namespace {

// Spin for the last part of the wait: a high-resolution timer wakes within ~0.5 ms on Windows 10 1803+.
constexpr double kSpinMs = 1.0;

bool g_high_res = false;

HANDLE timer() {
  static HANDLE t = [] {
    HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    g_high_res = h != nullptr;
    if (!h) h = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);  // older Windows: coarse
    return h;
  }();
  return t;
}

}  // namespace

double plan(Pacer& p, double now_ms) {
  if (p.period_ms <= 0.0) return now_ms;
  if (p.deadline_ms < 0.0 || now_ms > p.deadline_ms + p.period_ms) p.deadline_ms = now_ms;
  const double release = p.deadline_ms > now_ms ? p.deadline_ms : now_ms;
  p.deadline_ms += p.period_ms;
  return release;
}

void reset(Pacer& p, double period_ms) {
  p.period_ms = period_ms;
  p.deadline_ms = -1.0;
}

double wait_until(double until_ms) {
  double now = frame_stats::now_ms();
  const double sleep_ms = until_ms - now - kSpinMs;
  if (sleep_ms > 0.0) {
    if (HANDLE t = timer()) {
      LARGE_INTEGER due;
      due.QuadPart = -static_cast<LONGLONG>(sleep_ms * 10000.0);  // relative, 100 ns units
      if (SetWaitableTimer(t, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(t, 1000);
    } else {
      Sleep(static_cast<DWORD>(sleep_ms));
    }
  }
  while ((now = frame_stats::now_ms()) < until_ms) YieldProcessor();
  return now - until_ms;
}

bool high_resolution_timer() {
  timer();
  return g_high_res;
}

int display_hz() {
  DEVMODEW dm{};
  dm.dmSize = sizeof dm;
  if (!EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) return 0;
  return dm.dmDisplayFrequency > 1 ? static_cast<int>(dm.dmDisplayFrequency) : 0;
}

double refresh_locked_fps(int hz, double target_fps) {
  if (hz <= 0 || target_fps <= 0.0) return target_fps;
  double n = std::round(hz / target_fps);
  if (n < 1.0) n = 1.0;
  return hz / n;
}

}  // namespace core::frame_limiter
