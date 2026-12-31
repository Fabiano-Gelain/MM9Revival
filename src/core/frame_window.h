#pragma once

#include <algorithm>
#include <cstdint>

namespace core::frame_window {

// Rolling statistics of the last frames for an on-screen counter: frames per second, average, p99 and
// max interval over the intervals that ended within the last span_ms. Header-only, no allocation;
// one caller thread.
struct Window {
  static constexpr int kCap = 1024;
  double t[kCap] = {};  // frame times (ms), ring
  int head = 0, count = 0;
};

struct Summary {
  int frames;  // intervals in the span
  double fps, avg_ms, p99_ms, max_ms;
};

inline void add(Window& w, double now_ms) {
  w.t[w.head] = now_ms;
  w.head = (w.head + 1) % Window::kCap;
  if (w.count < Window::kCap) ++w.count;
}

inline Summary summary(const Window& w, double now_ms, double span_ms) {
  Summary s = {0, 0.0, 0.0, 0.0, 0.0};
  static double iv[Window::kCap];
  int n = 0;
  double first = 0.0, last = 0.0;
  // Walk back from the newest frame; each pair gives one interval.
  for (int i = 1; i < w.count; ++i) {
    const double b = w.t[(w.head - i + Window::kCap) % Window::kCap];
    const double a = w.t[(w.head - i - 1 + Window::kCap) % Window::kCap];
    if (now_ms - a > span_ms) break;
    if (n == 0) last = b;
    first = a;
    iv[n++] = b - a;
  }
  if (n == 0) return s;
  s.frames = n;
  s.avg_ms = (last - first) / n;
  s.fps = s.avg_ms > 0.0 ? 1000.0 / s.avg_ms : 0.0;
  std::sort(iv, iv + n);
  s.max_ms = iv[n - 1];
  const int k = static_cast<int>(0.99 * (n - 1) + 0.5);
  s.p99_ms = iv[k];
  return s;
}

}  // namespace core::frame_window
