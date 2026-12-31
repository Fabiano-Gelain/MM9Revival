#pragma once

namespace core::fps_drop {

// Frame-rate drops while playing (F5.5ic): frames are averaged in windows of kWindowMs; a window slower than the limit
// starts a drop, the first good one ends it. The parts of the drop are compared with a slow average of the good windows
// before it. Frames of kPauseMs or more (loads, menus opening) empty the window and are not counted.
constexpr int kParts = 31;
constexpr double kWindowMs = 250.0, kPauseMs = 100.0;

struct Sums {
  int n = 0;
  double interval = 0, worst = 0;
  double part[kParts] = {};
  void add(double ms, const float* p) {
    ++n;
    interval += ms;
    if (ms > worst) worst = ms;
    for (int i = 0; i < kParts; ++i) part[i] += p[i];
  }
  void add(const Sums& o) {
    n += o.n, interval += o.interval;
    if (o.worst > worst) worst = o.worst;
    for (int i = 0; i < kParts; ++i) part[i] += o.part[i];
  }
  double ms() const { return n ? interval / n : 0; }
  double mean(int i) const { return n ? part[i] / n : 0; }
};

struct Result {
  bool window = false;    // a window closed: `last`
  bool started = false;   // it is the first slow one
  bool ended = false;     // a drop ended: `drop`
};

class Detector {
 public:
  explicit Detector(double limit_ms = 6.25) : limit_(limit_ms) {}
  Result frame(double ms, const float* p) {
    Result r;
    if (ms >= kPauseMs) {
      cur_ = {};
      r.ended = close();
      return r;
    }
    cur_.add(ms, p);
    if (cur_.interval < kWindowMs) return r;
    last = cur_;
    cur_ = {};
    r.window = true;
    if (last.ms() > limit_) {
      if (!in_drop_) drop = {}, r.started = true;
      in_drop_ = true;
      drop.add(last);
      return r;
    }
    r.ended = close();
    if (!has_base) base_ms = last.ms();
    else base_ms += 0.2 * (last.ms() - base_ms);
    for (int i = 0; i < kParts; ++i) base[i] = has_base ? base[i] + 0.2 * (last.mean(i) - base[i]) : last.mean(i);
    has_base = true;
    return r;
  }
  bool in_drop() const { return in_drop_; }
  // Ends a running drop (session end); true when there was one.
  bool close() {
    const bool was = in_drop_;
    in_drop_ = false;
    return was;
  }
  Sums last, drop;
  bool has_base = false;  // a good window was seen
  double base_ms = 0, base[kParts] = {};

 private:
  double limit_;
  bool in_drop_ = false;
  Sums cur_;
};

// The part that grew most over the good windows among [first, last]; -1 = none grew.
inline int grew_most(const Sums& s, const double* base, int first, int last) {
  int best = -1;
  double d = 0;
  for (int i = first; i <= last; ++i)
    if (s.mean(i) - base[i] > d) d = s.mean(i) - base[i], best = i;
  return best;
}

}  // namespace core::fps_drop
