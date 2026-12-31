#pragma once
// Mirror props data (F5.7h2b1, D536-D539, docs/research/water_gpu.md "Props in the mirror pass"): the pure part of the
// `mirror_props` meter. A prop drawn in the water mirror pass is compared with what the game view kept of it (pose,
// light-call colors): the GPU mirror can only draw it from kept data if they agree.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "core/skin_pose.h"

namespace core::mirror_props {

// A model light call's output vertex (0x20 bytes): +0x10 diffuse, +0x14 specular (BGRA dwords).
constexpr size_t kVertStride = 0x20, kDiffuse = 0x10, kSpecular = 0x14;

// Packs the two colors of n output vertices: dst[2 i] = diffuse, dst[2 i + 1] = specular.
inline void pack_colors(const uint8_t* out, uint32_t n, std::vector<uint32_t>* dst) {
  dst->resize(size_t(n) * 2);
  for (uint32_t i = 0; i < n; ++i) {
    std::memcpy(&(*dst)[size_t(i) * 2], out + size_t(i) * kVertStride + kDiffuse, 4);
    std::memcpy(&(*dst)[size_t(i) * 2 + 1], out + size_t(i) * kVertStride + kSpecular, 4);
  }
}

// Two packed color sets: vertices compared, vertices with both colors equal, largest byte difference (any channel).
// Different vertex counts compare nothing (verts 0, sizes_differ).
struct ColorDiff {
  uint32_t verts = 0, equal = 0, max = 0;
  bool sizes_differ = false;
};
inline ColorDiff compare_colors(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
  ColorDiff d;
  if (a.size() != b.size()) {
    d.sizes_differ = true;
    return d;
  }
  d.verts = static_cast<uint32_t>(a.size() / 2);
  for (uint32_t i = 0; i < d.verts; ++i) {
    bool same = true;
    for (int c = 0; c < 2; ++c) {
      const uint32_t x = a[size_t(i) * 2 + c], y = b[size_t(i) * 2 + c];
      if (x == y) continue;
      same = false;
      for (int k = 0; k < 4; ++k) {
        const int bx = int((x >> (8 * k)) & 255), by = int((y >> (8 * k)) & 255);
        const uint32_t dd = static_cast<uint32_t>(bx > by ? bx - by : by - bx);
        if (dd > d.max) d.max = dd;
      }
    }
    d.equal += same;
  }
  return d;
}

// World nodes of a pose: W x inv(B) x (B x N) per node, in double (the same steps as skin_tiles' make_world);
// matrices 16 floats, row-major, column vectors. False when B is singular.
inline bool world_nodes(const float w[16], const float b[16], const float* bn, size_t count, float* out) {
  namespace sp = core::skin_pose;
  double wd[16], bd[16], bi[16], m[16];
  sp::to_double(w, wd);
  sp::to_double(b, bd);
  if (!sp::inverse(bd, bi)) return false;
  sp::mul(wd, bi, m);
  for (size_t n = 0; n < count; ++n) {
    double nk[16], o[16];
    sp::to_double(bn + n * 16, nk);
    sp::mul(m, nk, o);
    for (int i = 0; i < 16; ++i) out[n * 16 + i] = static_cast<float>(o[i]);
  }
  return true;
}

// Largest absolute difference of two float arrays (a node set against another).
inline float max_abs_diff(const float* a, const float* b, size_t count) {
  float m = 0;
  for (size_t i = 0; i < count; ++i) {
    const float d = std::fabs(a[i] - b[i]);
    if (!(d <= m)) m = d;  // NaN counts as the largest
  }
  return m;
}

// Bins of a pose difference (world units / matrix entries): 0 exact, 1 < 0.001, 2 < 0.1, 3 < 1, 4 >= 1 (or NaN).
constexpr int kDiffBins = 5;
inline int diff_bin(float d) {
  if (d == 0.0f) return 0;
  if (d < 0.001f) return 1;
  if (d < 0.1f) return 2;
  if (d < 1.0f) return 3;
  return 4;
}

// Frames since the game view kept a pose or colors, as bins: 0 (same frame), 1, 2+, none.
constexpr int kAgeBins = 4;
inline int age_bin(bool kept, uint64_t now, uint64_t then) {
  if (!kept || then > now) return 3;
  const uint64_t a = now - then;
  return a == 0 ? 0 : a == 1 ? 1 : 2;
}

// A prop is drawn from kept data (gain estimate) when every light call of it in the mirror had a pose of age 1 with
// world nodes within `node_tol`, its piece among the pose's, and colors equal to the game view's of the frame before.
struct ObjectCheck {
  bool any_call = false, pose = true, nodes = true, pieces = true, colors = true;
  bool usable() const { return any_call && pose && nodes && pieces && colors; }
};

}  // namespace core::mirror_props
