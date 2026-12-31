#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace core {

// The ambient light grid models are lit by (F5.6i, D457): the engine fills it with the map's ambient color plus every
// light in reach, walls or not, so a sky light outside brightens what stands in a closed cave. at() gives the share of
// the grid's light that is left when the lights behind walls are taken out, only in closed places (walls all around
// and above): in the open nothing changes.
class GridLight {
 public:
  struct Light {
    float pos[3], radius, rgb[3];  // rgb 0..255, falls off linearly to 0 at the radius
    bool through;                  // made to shine through walls: always counts
  };
  float ambient[3] = {0, 0, 0};
  std::vector<Light> lights;

  // Share of directions closed by walls: straight up first (open = 0 at once), then 4 steep and 4 low ones.
  template <class Blocked>
  static float closed(const float p[3], Blocked&& blocked) {
    constexpr float kFar = 30000;
    const auto hit = [&](float x, float y, float z) {
      const float e[3] = {p[0] + x * kFar, p[1] + y * kFar, p[2] + z * kFar};
      return blocked(p, e);
    };
    if (!hit(0.01f, 1, 0.013f)) return 0;
    int n = 1;
    for (int i = 0; i < 8; ++i) {
      const float a = 0.3f + 1.5708f * float(i % 4), up = i < 4 ? 0.8f : 0.25f, side = i < 4 ? 0.6f : 0.97f;
      n += hit(std::cos(a) * side, up, std::sin(a) * side);
    }
    return float(n) / 9;
  }

  // Share of the grid light that stays, per channel (1 = as the engine). Returns false when nothing changes.
  template <class Blocked>
  bool at(const float p[3], Blocked&& blocked, float share[3]) const {
    share[0] = share[1] = share[2] = 1;
    float c = closed(p, blocked);
    c = std::clamp((c - 0.7f) / 0.3f, 0.0f, 1.0f);  // a cave's mouth or a few windows: in between
    if (c <= 0) return false;
    float all[3] = {ambient[0], ambient[1], ambient[2]}, seen[3] = {ambient[0], ambient[1], ambient[2]};
    bool cut = false;
    for (const Light& l : lights) {
      const float d[3] = {l.pos[0] - p[0], l.pos[1] - p[1], l.pos[2] - p[2]};
      const float q = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
      if (!(q < l.radius * l.radius)) continue;
      const float f = 1 - std::sqrt(q) / l.radius;
      // To 12 units before the light: it may sit in its bracket or wall.
      const float len = std::sqrt(q), r = len > 24 ? (len - 12) / len : 0.5f;
      const float e[3] = {p[0] + d[0] * r, p[1] + d[1] * r, p[2] + d[2] * r};
      const bool dark = !l.through && blocked(p, e);
      cut |= dark;
      for (int k = 0; k < 3; ++k) all[k] += f * l.rgb[k], seen[k] += dark ? 0 : f * l.rgb[k];
    }
    if (!cut) return false;
    for (int k = 0; k < 3; ++k) {
      const float a = (std::min)(all[k], 255.0f), s = (std::min)(seen[k], 255.0f);  // the engine's clip
      share[k] = a > 0 ? 1 + (s / a - 1) * c : 1;
    }
    return true;
  }
};

}  // namespace core
