#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <vector>

namespace core {

// Is there a wall between two points? The world's triangles in runs of kRun, each run with its box: the segment is
// tested against the boxes first (F5.7g, lamps shining on water, D453).
class RayWorld {
 public:
  static constexpr size_t kRun = 32;

  // xyz: 9 floats per triangle.
  void build(const float* xyz, size_t tris) {
    xyz_.assign(xyz, xyz + tris * 9);
    box_.clear();
    for (size_t t = 0; t < tris; t += kRun) {
      Box b;
      for (int k = 0; k < 3; ++k) b.lo[k] = FLT_MAX, b.hi[k] = -FLT_MAX;
      for (size_t i = t * 3; i < (std::min)(t + kRun, tris) * 3; ++i)
        for (int k = 0; k < 3; ++k)
          b.lo[k] = (std::min)(b.lo[k], xyz_[i * 3 + k]), b.hi[k] = (std::max)(b.hi[k], xyz_[i * 3 + k]);
      box_.push_back(b);
    }
  }
  size_t triangles() const { return xyz_.size() / 9; }

  // True when a triangle (either side) crosses the segment a -> b.
  bool blocked(const float a[3], const float b[3]) const {
    const float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    for (size_t r = 0; r < box_.size(); ++r) {
      if (!in_box(box_[r], a, d)) continue;
      const size_t end = (std::min)((r + 1) * kRun, triangles());
      for (size_t t = r * kRun; t < end; ++t)
        if (hit(&xyz_[t * 9], a, d)) return true;
    }
    return false;
  }

 private:
  struct Box {
    float lo[3], hi[3];
  };
  static bool in_box(const Box& b, const float a[3], const float d[3]) {
    float t0 = 0, t1 = 1;
    for (int k = 0; k < 3; ++k) {
      if (std::fabs(d[k]) < 1e-6f) {
        if (a[k] < b.lo[k] || a[k] > b.hi[k]) return false;
        continue;
      }
      const float u = (b.lo[k] - a[k]) / d[k], v = (b.hi[k] - a[k]) / d[k];
      t0 = (std::max)(t0, (std::min)(u, v)), t1 = (std::min)(t1, (std::max)(u, v));
    }
    return t0 <= t1 + 1e-5f;
  }
  static bool hit(const float* p, const float a[3], const float d[3]) {  // Moeller-Trumbore
    const float e1[3] = {p[3] - p[0], p[4] - p[1], p[5] - p[2]}, e2[3] = {p[6] - p[0], p[7] - p[1], p[8] - p[2]};
    const float h[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
    const float det = e1[0] * h[0] + e1[1] * h[1] + e1[2] * h[2];
    if (det == 0) return false;
    const float s[3] = {a[0] - p[0], a[1] - p[1], a[2] - p[2]};
    const float u = (s[0] * h[0] + s[1] * h[1] + s[2] * h[2]) / det;
    if (!(u >= 0 && u <= 1)) return false;
    const float q[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0]};
    const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) / det;
    if (!(v >= 0 && u + v <= 1)) return false;
    const float t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) / det;
    return t > 0 && t < 1;
  }

  std::vector<float> xyz_;
  std::vector<Box> box_;
};

}  // namespace core
