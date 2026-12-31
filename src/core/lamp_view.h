#pragma once
// Lamp view (F5.6j1b, D492-D498, docs/research/point_lights.md): a shadow tile drawn from a map lamp toward one
// caster. The engine draws the caster with its own perspective camera placed at the lamp (SetPosRot, fov); this
// header holds the pure parts: how strong a lamp is at a point (the census rule) and the camera that looks from
// the lamp at the caster with a frustum just holding a sphere of radius half around it.
#include <cmath>
#include <cstdint>

namespace core::lamp_view {

// The lamp's share at a point (census rule, F5.6j1): the largest color channel (0..255) times (1 - d / r); 0 at or
// past the radius.
inline float share(const float lamp[3], float r, const float color[3], const float at[3]) {
  if (!(r > 0)) return 0.0f;
  const float dx = at[0] - lamp[0], dy = at[1] - lamp[1], dz = at[2] - lamp[2];
  const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (d >= r) return 0.0f;
  float c = color[0];
  if (color[1] > c) c = color[1];
  if (color[2] > c) c = color[2];
  return c * (1.0f - d / r);
}

// The lamps a caster's tiles use (F5.6j2d, D497): of n lamps sorted by share, the first `want` of at least min_share that
// no wall hides (blocked(i)); a hidden one takes no place. Returns how many, indices in out.
template <class Blocked>
inline int pick(const float* shares, int n, float min_share, int want, Blocked&& blocked, int* out) {
  int m = 0;
  for (int i = 0; i < n && m < want && shares[i] >= min_share; ++i)
    if (!blocked(i)) out[m++] = i;
  return m;
}

// One prop's part of a lamp cube's signature (F5.6j2d): the sum over the props in reach, in any order, changes when one is
// taken, put down or moved by 4 units or more; the cube is then drawn again.
inline uint64_t prop_mark(uint64_t id, const float at[3]) {
  uint64_t h = id * 0x9e3779b97f4a7c15ull + 1;
  for (int k = 0; k < 3; ++k) {
    h ^= static_cast<uint64_t>(static_cast<int64_t>(std::floor(at[k] / 4.0f + 0.5f)));
    h *= 0xbf58476d1ce4e5b9ull;
    h ^= h >> 29;
  }
  return h;
}

// What a lamp reaches, kept between passes (F5.6j2c). The client only has the objects near the party, so a lamp ranked
// from afar finds an empty room: the list is made again when the signature of the props around the lamp (sum of
// prop_mark) differs from the one it was made with.
struct ReachState {
  uint64_t mark = 0;   // signature when the list was made
  bool stale = false;  // the props changed since; the old list stays in use until the new one
};
inline bool reach_look(ReachState& s, uint64_t now) {
  if (now != s.mark) s.stale = true;
  return s.stale;
}

// Camera at the lamp looking at target: f forward (unit, lamp -> target), r right, u up (the sun tiles' rule: up = +y,
// +z when f is nearly vertical; r = up x f, u = f x r), dist lamp -> target, fov the full angle of the cone that
// touches a sphere of radius half around target (2 asin(half / dist)).
struct Aim {
  float f[3], r[3], u[3];
  float dist, fov;
};

// False when the lamp lies inside the sphere (dist <= half * 1.05: the caster would wrap around the camera) or the
// cone would be wider than max_fov radians.
inline bool aim(const float lamp[3], const float target[3], float half, float max_fov, Aim* out) {
  const float dx = target[0] - lamp[0], dy = target[1] - lamp[1], dz = target[2] - lamp[2];
  const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (!(half > 0) || !(d > half * 1.05f)) return false;
  const float fov = 2.0f * std::asin(half / d);
  if (!(fov <= max_fov)) return false;
  Aim a;
  a.f[0] = dx / d, a.f[1] = dy / d, a.f[2] = dz / d;
  const bool vertical = std::fabs(a.f[1]) > 0.99f;
  const float up[3] = {0.0f, vertical ? 0.0f : 1.0f, vertical ? 1.0f : 0.0f};
  float r[3] = {up[1] * a.f[2] - up[2] * a.f[1], up[2] * a.f[0] - up[0] * a.f[2], up[0] * a.f[1] - up[1] * a.f[0]};
  const float rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
  for (int i = 0; i < 3; ++i) a.r[i] = r[i] / rl;
  a.u[0] = a.f[1] * a.r[2] - a.f[2] * a.r[1];
  a.u[1] = a.f[2] * a.r[0] - a.f[0] * a.r[2];
  a.u[2] = a.f[0] * a.r[1] - a.f[1] * a.r[0];
  a.dist = d, a.fov = fov;
  *out = a;
  return true;
}

// Cube faces (F5.6j2a, D503: props and world around a lamp): face f = 0 +x, 1 -x, 2 +y, 3 -y, 4 +z, 5 -z looks along that
// axis (the same up rule as aim); fov = 2 atan(margin) so the face holds |x|, |y| <= margin z (a seam margin for the
// filter: a point is looked up in the face of its largest axis, at most 1, never at the face's edge).
inline int face_of(const float d[3]) {
  const float ax = std::fabs(d[0]), ay = std::fabs(d[1]), az = std::fabs(d[2]);
  if (ax >= ay && ax >= az) return d[0] >= 0 ? 0 : 1;
  if (ay >= az) return d[1] >= 0 ? 2 : 3;
  return d[2] >= 0 ? 4 : 5;
}
inline Aim face(int f, float margin) {
  static const float dirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  const float o[3] = {0, 0, 0};
  Aim a = {};
  aim(o, dirs[f < 0 || f > 5 ? 0 : f], 0.5f, 3.0f, &a);
  a.dist = 0;
  a.fov = 2.0f * std::atan(margin);
  return a;
}

// A model-space point in the world. m: the engine's 4x4 object transform (row-major, translation in column 3:
// world = R model + t, core/party_light.h to_model is its inverse). The engine's per-model light entries are in model
// space (F5.6j1b: the Tavern lamp read as -256 63 78 is map Light1 at -576 96 320, same distance from the NPC).
inline void to_world(const float m[16], const float p[3], float out[3]) {
  for (int k = 0; k < 3; ++k) out[k] = m[4 * k] * p[0] + m[4 * k + 1] * p[1] + m[4 * k + 2] * p[2] + m[4 * k + 3];
}

// The engine's light entry of a scaled model (F5.6j2c): m = R x diag(s), and the engine takes a light into model space
// with the transpose, s R^T (p - t), where the inverse is R^T (p - t) / s: a table of scale 1.2 has its lamp 1.44 times
// too far. out: the true model-space position; returns s^2 (mean), what model-space squared distances are multiplied by
// to be world ones. Scale 1: the entry as it is.
inline float entry_to_model(const float m[16], const float p[3], float out[3]) {
  float sum = 0;
  for (int k = 0; k < 3; ++k) {
    float s2 = m[k] * m[k] + m[4 + k] * m[4 + k] + m[8 + k] * m[8 + k];
    if (!(s2 > 1e-6f) || std::fabs(s2 - 1.0f) < 1e-3f) s2 = 1.0f;
    out[k] = p[k] / s2;
    sum += s2;
  }
  return sum / 3.0f;
}
// The world position of an engine light entry.
inline void entry_to_world(const float m[16], const float p[3], float out[3]) {
  float q[3];
  entry_to_model(m, p, q);
  to_world(m, q, out);
}

// View-space coordinates of p for the camera (x right, y up, z forward), for checks: inside the frustum when z > 0 and
// |x| / z, |y| / z <= tan(fov / 2).
inline void to_view(const float lamp[3], const Aim& a, const float p[3], float v[3]) {
  const float d[3] = {p[0] - lamp[0], p[1] - lamp[1], p[2] - lamp[2]};
  v[0] = d[0] * a.r[0] + d[1] * a.r[1] + d[2] * a.r[2];
  v[1] = d[0] * a.u[0] + d[1] * a.u[1] + d[2] * a.u[2];
  v[2] = d[0] * a.f[0] + d[1] * a.f[1] + d[2] * a.f[2];
}

// The tile camera as D3D row-vector matrices (clip = (p, 1) x VIEW x PROJ), for drawing a tile ourselves (F5.6j2b2):
// VIEW from the lamp and the aim's basis; PROJ the engine's (sun_lighting.md: everything scaled by 1 / far, p34 =
// 1 / far, p43 = -near / (far - near)), square: x and y scale 1 / tan(fov / 2). near 7 (camera.md), far = engine's.
inline void matrices(const float lamp[3], const Aim& a, float near_z, float far_z, float view[16], float proj[16]) {
  for (int i = 0; i < 16; ++i) view[i] = proj[i] = 0.0f;
  for (int k = 0; k < 3; ++k) view[4 * k] = a.r[k], view[4 * k + 1] = a.u[k], view[4 * k + 2] = a.f[k];
  view[12] = -(lamp[0] * a.r[0] + lamp[1] * a.r[1] + lamp[2] * a.r[2]);
  view[13] = -(lamp[0] * a.u[0] + lamp[1] * a.u[1] + lamp[2] * a.u[2]);
  view[14] = -(lamp[0] * a.f[0] + lamp[1] * a.f[1] + lamp[2] * a.f[2]);
  view[15] = 1.0f;
  const float s = 1.0f / std::tan(a.fov * 0.5f) / far_z;
  proj[0] = proj[5] = s;
  proj[10] = 1.0f / (far_z - near_z);
  proj[11] = 1.0f / far_z;
  proj[14] = -near_z / (far_z - near_z);
}

}  // namespace core::lamp_view
