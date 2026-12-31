#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "core/reproject.h"

namespace core::mirror_geo {

// World polygon vertices for the GPU mirror (F5.7h2a, D522; docs/research/water_gpu.md): what the client's world
// polygon draw hands to DrawPrimitive (pre-transformed: x y z rhw, diffuse, specular, u0 v0 color texture, u1 v1
// lightmap), built from the polygon's own data instead of the client's CPU transform (addresses: game/mirror_gpu.cpp).
// - position: the corner's world point through the client's VIEW/PROJECTION/viewport (core::reproject).
// - u0, v0: the corner's u, v times the u, v scale of the bound color texture.
// - u1, v1: the corner's own lightmap u, v; with lightmap axes ((A . (p - O)) / grid + add_u) * mul_u and ((B . (p - O)) / grid + add_v) * mul_v; A, B the polygon's
//   lightmap axes, O its lightmap origin, grid the world's lightmap grid.

struct Src {
  float p[3];
  float u, v;    // the corner's color texture u, v
  float lu, lv;  // the corner's own lightmap u, v (used as they are when the polygon has no lightmap axes)
};

// The client's screen mapping: its 3D fills [0, size - clip] of the viewport (the client clips there; the renderer
// stretches it back, ddraw11 edge_fill), so the camera used to rebuild its vertices has that size.
inline reproject::Camera client_camera(const float* view, const float* proj, const float* vp, double clip) {
  return reproject::make(view, proj, vp[0], vp[1], vp[2] - clip, vp[3] - clip);
}

// True when the corner lies inside the view the client clips to (screen x, y in [0, size], 0 <= z <= 1): a polygon
// with a corner outside reached the draw clipped, its corners are not the polygon's.
inline bool inside(const reproject::Camera& c, double x, double y, double z) {
  const double x0 = c.cx - c.hw, y0 = c.cy - c.hh;
  return x >= x0 && x <= x0 + 2 * c.hw && y >= y0 && y <= y0 + 2 * c.hh && z >= 0 && z <= 1;
}

struct Lm {
  float a[3], b[3], o[3];
  float grid = 1, add_u = 0.5f, add_v = 0.5f, mul_u = 1, mul_v = 1;
};

struct Tl {
  double x, y, z, rhw, u0, v0, u1, v1;
};

inline void lightmap_uv(const Lm& m, const float* p, double* u, double* v) {
  const double d[3] = {double(p[0]) - m.o[0], double(p[1]) - m.o[1], double(p[2]) - m.o[2]};
  *u = ((m.a[0] * d[0] + m.a[1] * d[1] + m.a[2] * d[2]) / m.grid + m.add_u) * m.mul_u;
  *v = ((m.b[0] * d[0] + m.b[1] * d[1] + m.b[2] * d[2]) / m.grid + m.add_v) * m.mul_v;
}

// False: the point is behind the camera (the engine clips such polygons: they never reach the comparison).
inline bool build(const reproject::Camera& cam, const Src& s, float su, float sv, const Lm* lm, Tl* out) {
  const double p[3] = {s.p[0], s.p[1], s.p[2]};
  if (!reproject::to_screen(cam, p, &out->x, &out->y, &out->z, &out->rhw)) return false;
  out->u0 = double(s.u) * su;
  out->v0 = double(s.v) * sv;
  out->u1 = s.lu, out->v1 = s.lv;
  if (lm) lightmap_uv(*lm, s.p, &out->u1, &out->v1);
  return true;
}

// Largest differences of one polygon's vertices against the engine's (10 floats per vertex, FVF 0x2c4 layout).
struct Err {
  double xy = 0;       // screen pixels
  double z = 0;        // depth
  double rhw_rel = 0;  // |ours - engine| / engine
  double uv = 0;       // color texture coordinates
  double lm = 0;       // lightmap coordinates
  void add(const Err& e) {
    xy = std::fmax(xy, e.xy), z = std::fmax(z, e.z), rhw_rel = std::fmax(rhw_rel, e.rhw_rel);
    uv = std::fmax(uv, e.uv), lm = std::fmax(lm, e.lm);
  }
};

inline Err compare(const Tl& o, const float* e) {
  Err r;
  r.xy = std::fmax(std::fabs(o.x - e[0]), std::fabs(o.y - e[1]));
  r.z = std::fabs(o.z - e[2]);
  r.rhw_rel = e[3] != 0 ? std::fabs(o.rhw - e[3]) / std::fabs(double(e[3])) : std::fabs(o.rhw);
  r.uv = std::fmax(std::fabs(o.u0 - e[6]), std::fabs(o.v0 - e[7]));
  r.lm = std::fmax(std::fabs(o.u1 - e[8]), std::fabs(o.v1 - e[9]));
  return r;
}

// Two images of the same pass (B8G8R8A8, cleared to 0): the engine's world polygon draws (a) and ours (b), F5.7h2a2.
// A pixel is covered when it is not 0. Over both: the largest channel difference per pixel, counted by thresholds.
struct ImgDiff {
  uint64_t px = 0, both = 0, a_only = 0, b_only = 0, over2 = 0, over8 = 0, over32 = 0;
  double sum = 0;  // sum of the per-pixel largest channel differences over both
  int max = 0;
  void add(const ImgDiff& d) {
    px += d.px, both += d.both, a_only += d.a_only, b_only += d.b_only;
    over2 += d.over2, over8 += d.over8, over32 += d.over32, sum += d.sum;
    max = d.max > max ? d.max : max;
  }
};

inline int channel_diff(uint32_t a, uint32_t b) {
  int m = 0;
  for (int s = 0; s < 24; s += 8) {
    const int d = int((a >> s) & 0xff) - int((b >> s) & 0xff);
    const int ad = d < 0 ? -d : d;
    m = ad > m ? ad : m;
  }
  return m;
}

inline ImgDiff diff_images(const uint32_t* a, const uint32_t* b, size_t n) {
  ImgDiff r;
  r.px = n;
  for (size_t i = 0; i < n; ++i) {
    const bool ca = a[i] != 0, cb = b[i] != 0;
    if (ca && !cb) ++r.a_only;
    if (cb && !ca) ++r.b_only;
    if (!ca || !cb) continue;
    ++r.both;
    const int d = channel_diff(a[i], b[i]);
    r.sum += d;
    r.max = d > r.max ? d : r.max;
    r.over2 += d > 2, r.over8 += d > 8, r.over32 += d > 32;
  }
  return r;
}

// Color texture bind of the client's world polygon draw (renderer 0x100683b7-0x10068527, disassembly F5.7h2a2b), for
// the GPU mirror's own draw in place of the client's (32-bit client structures). Texture record (dwords): [1], [2] u, v
// scale, [3] surface, [4] bytes, [7], [8] LRU node (next, prev; node = &[7]), [0xc] next record; words +0x14 frame
// stamp, +0x16 alpha ref, +0x42 stage, +0x44 dirty. SharedTexture: +0x0c first record, word +0x30 use stamp.
struct BindEnv {
  uint32_t* bound;             // per stage: the record bound (0x10096964)
  float* scale;                // per stage: u, v scale pair (0x10096944)
  const uint16_t* frame;       // texture frame stamp (0x10094198)
  const uint16_t* use_stamp;   // written to SharedTexture +0x30 (0x10093b60)
  const uint32_t* lru_head;    // LRU list head node (0x10096914)
  const uint32_t* stats;       // stats block (0x10094fd0): +0x48 texture bytes used this frame
  uint32_t* binds;             // texture bind count (0x10094070)
  void* ctx;
  void (*set_texture)(void* ctx, uint32_t stage, uint32_t surface);  // device SetTexture
  void (*set_alpha_ref)(void* ctx, uint32_t value);                  // device SetRenderState(0x18 ALPHAREF)
  void (*set_lod0)(void* ctx, uint32_t surface);                     // surface SetLOD(0)
};

static_assert(sizeof(void*) == 4, "client structures are 32-bit");

template <class T>
inline T& at(uint32_t addr) {
  return *reinterpret_cast<T*>(static_cast<uintptr_t>(addr));
}

// The SharedTexture's record of the stage (its low byte), or 0: the client then makes one (0x1001f700).
inline uint32_t find_record(uint32_t shared, uint32_t stage) {
  int n = 0;
  for (uint32_t r = at<uint32_t>(shared + 0x0c); r && n < 64; r = at<uint32_t>(r + 0x30), ++n)
    if (at<uint16_t>(r + 0x42) == (stage & 0xff)) return r;
  return 0;
}

// Binds record r (find_record(shared, stage)) as the client does: use stamp, LRU move once per frame, SetTexture,
// alpha ref, the stage's u, v scale, dirty LOD reset; nothing but the dirty reset when r is already bound.
inline void bind_color(const BindEnv& e, uint32_t shared, uint32_t r, uint32_t stage) {
  at<uint16_t>(shared + 0x30) = *e.use_stamp;
  auto dirty = [&] {
    if (at<uint16_t>(r + 0x44)) e.set_lod0(e.ctx, at<uint32_t>(r + 0x0c)), at<uint16_t>(r + 0x44) = 0;
  };
  if (e.bound[stage] == r) {
    dirty();
    return;
  }
  const uint32_t rs = at<uint16_t>(r + 0x42);
  e.bound[rs] = r;
  if (at<uint16_t>(r + 0x14) != *e.frame) {
    const uint32_t node = r + 0x1c;
    at<uint32_t>(at<uint32_t>(r + 0x1c) + 4) = at<uint32_t>(r + 0x20);  // unlink
    at<uint32_t>(at<uint32_t>(r + 0x20)) = at<uint32_t>(r + 0x1c);
    at<uint32_t>(r + 0x1c) = node, at<uint32_t>(r + 0x20) = node;
    const uint32_t head = *e.lru_head;  // insert before the head (list tail)
    at<uint32_t>(r + 0x1c) = head;
    const uint32_t tail = at<uint32_t>(head + 4);
    at<uint32_t>(r + 0x20) = tail;
    at<uint32_t>(tail) = node;
    at<uint32_t>(at<uint32_t>(r + 0x1c) + 4) = node;
    at<uint32_t>(*e.stats + 0x48) += at<uint32_t>(r + 0x10);
    at<uint16_t>(r + 0x14) = *e.frame;
  }
  e.set_texture(e.ctx, rs & 0xff, at<uint32_t>(r + 0x0c));
  if (const uint32_t ar = at<uint16_t>(r + 0x16)) e.set_alpha_ref(e.ctx, ar);
  ++*e.binds;
  e.scale[rs * 2] = at<float>(r + 4), e.scale[rs * 2 + 1] = at<float>(r + 8);
  dirty();
}

}  // namespace core::mirror_geo
