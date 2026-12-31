#pragma once

#include <cmath>
#include <cstdint>

// When a visible list built for one camera can be drawn again (F5.5ib3c, docs/research/visibility.md): the engine keeps
// one list for 100 ms; with several cameras per frame each has its own copy under the same timer.
namespace core::vis_keep {

struct Stamp {
  bool valid = false;
  uint32_t built = 0;  // ms clock at the build
  float pos[3] = {};
  float rot[4] = {};
};

constexpr float kMove = 8.0f, kTurnCos = 0.99985f;  // units; |quaternion dot| of a 2 degree turn

enum class Why { keep, none, old, moved };

inline Why check(const Stamp& s, uint32_t now, uint32_t interval, const float pos[3], const float rot[4]) {
  if (!s.valid) return Why::none;
  if (now - s.built >= interval) return Why::old;
  float move = 0, dot = 0;
  for (int k = 0; k < 3; ++k) move += (pos[k] - s.pos[k]) * (pos[k] - s.pos[k]);
  for (int k = 0; k < 4; ++k) dot += rot[k] * s.rot[k];
  if (!(move < kMove * kMove) || !(std::fabs(dot) > kTurnCos)) return Why::moved;  // NaN counts as moved
  return Why::keep;
}

}  // namespace core::vis_keep
