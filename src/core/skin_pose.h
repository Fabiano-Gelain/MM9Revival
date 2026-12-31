#pragma once
// Skin pose (F5.6j2b, D507, docs/research/point_lights.md "Model skinning path"): the pure math of the renderer's
// model vertex skinning (addresses in the research file): a character's pose (world-space nodes) made once per
// frame, skinned in world space and projected into any other camera (lamp and sun tiles).
// Matrices are 16 floats, row-major, column vectors (out.x = m[0] x + m[1] y + m[2] z + m[3] w), as the engine's.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace core::skin_pose {

// One weight of a source vertex: a vector already multiplied by its weight (x, y, z, w) and the node index (an
// integer: the decompile's "(int)float" is a plain dword read, run f56j2b_tavern_dump).
struct Weight {
  float v[4];
  uint32_t node;
};

// The engine's sum: clip = sum over weights of node[i] x v (homogeneous, not divided). Same order of terms as the
// decompile (x: m0 x + m1 y + m3 w + m2 z), so float results match bit for bit where the compiler kept that order.
inline void skin_clip(const float* nodes, const Weight* w, uint32_t count, float out[4]) {
  float o[4] = {0, 0, 0, 0};
  for (uint32_t i = 0; i < count; ++i) {
    const float* m = nodes + size_t(w[i].node) * 16;
    const float* p = w[i].v;
    o[0] = m[0] * p[0] + m[1] * p[1] + m[3] * p[3] + p[2] * m[2] + o[0];
    o[1] = p[1] * m[5] + p[0] * m[4] + m[7] * p[3] + m[6] * p[2] + o[1];
    o[2] = p[1] * m[9] + p[0] * m[8] + m[11] * p[3] + m[10] * p[2] + o[2];
    o[3] = p[1] * m[13] + p[0] * m[12] + m[15] * p[3] + m[14] * p[2] + o[3];
  }
  std::memcpy(out, o, sizeof o);
}

// Screen vertex from a clip vector, as the engine writes it: x y z divided by w, rhw = 1 / w.
inline void to_screen(const float clip[4], float out[4]) {
  const float r = 1.0f / clip[3];
  out[0] = clip[0] * r, out[1] = clip[1] * r, out[2] = clip[2] * r, out[3] = r;
}

inline void mul(const double a[16], const double b[16], double out[16]) {
  double o[16];
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c)
      o[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c];
  std::memcpy(out, o, sizeof o);
}

// Inverse by Gauss-Jordan with partial pivoting in double; false when singular.
inline bool inverse(const double m[16], double out[16]) {
  double a[4][8];
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 8; ++c) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
  for (int c = 0; c < 4; ++c) {
    int p = c;
    for (int r = c + 1; r < 4; ++r)
      if (std::fabs(a[r][c]) > std::fabs(a[p][c])) p = r;
    if (!(std::fabs(a[p][c]) > 1e-300)) return false;
    if (p != c)
      for (int k = 0; k < 8; ++k) {
        const double t = a[c][k];
        a[c][k] = a[p][k], a[p][k] = t;
      }
    const double d = 1.0 / a[c][c];
    for (int k = 0; k < 8; ++k) a[c][k] *= d;
    for (int r = 0; r < 4; ++r)
      if (r != c && a[r][c] != 0) {
        const double f = a[r][c];
        for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k];
      }
  }
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) out[r * 4 + c] = a[r][4 + c];
  return true;
}

inline void to_double(const float* f, double out[16]) {
  for (int i = 0; i < 16; ++i) out[i] = f[i];
}

// m x (x, y, z, w) in double.
inline void apply(const double m[16], const double p[4], double out[4]) {
  double o[4];
  for (int r = 0; r < 4; ++r) o[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3] * p[3];
  std::memcpy(out, o, sizeof o);
}

// The camera of a draw from one node (F5.6j2b): the renderer walks the node tree from the world matrix (world nodes
// Nw, affine) and then multiplies every node by its screen matrix S (projection x view), so E = S x Nw and
// S = E x inv(Nw). False when Nw is singular.
inline bool camera_from_node(const float engine_node[16], const float world_node[16], double out[16]) {
  double e[16], n[16], ni[16];
  to_double(engine_node, e);
  to_double(world_node, n);
  if (!inverse(n, ni)) return false;
  mul(e, ni, out);
  return true;
}

// World point of a source vertex from world nodes (homogeneous: w = the sum of the weights' w), in double.
inline void skin_world(const float* world_nodes, const Weight* w, uint32_t count, double out[4]) {
  double o[4] = {0, 0, 0, 0};
  for (uint32_t i = 0; i < count; ++i) {
    const float* m = world_nodes + size_t(w[i].node) * 16;
    const double p[4] = {w[i].v[0], w[i].v[1], w[i].v[2], w[i].v[3]};
    for (int r = 0; r < 4; ++r)
      o[r] += double(m[r * 4]) * p[0] + double(m[r * 4 + 1]) * p[1] + double(m[r * 4 + 2]) * p[2] +
              double(m[r * 4 + 3]) * p[3];
  }
  std::memcpy(out, o, sizeof o);
}

// Screen vertex of a kept world point in another camera (x y z / w, rhw).
inline void world_to_screen(const double cam[16], const double world[4], double out[4]) {
  double c[4];
  apply(cam, world, c);
  const double r = 1.0 / c[3];
  out[0] = c[0] * r, out[1] = c[1] * r, out[2] = c[2] * r, out[3] = r;
}

}  // namespace core::skin_pose
