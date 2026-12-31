#pragma once

#include <emmintrin.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

// Two loops the renderer runs in x87 code for every scene (F5.5ib3a), with the same results bit for bit:
//  - the visible polygon list walk (0x1007f27d, end of 0x1007f0c0): back faces and polygons outside a view plane are
//    dropped, the others go to one of four draw functions with a mask of the planes they cross;
//  - the distance fog of a vertex (0x10009220).
// The x87 unit rounds every step to the precision of its control word, so P is the matching arithmetic (float for 24
// bits, double for 53); any other mode stays with the engine.
namespace core::world_cull {

// World polygon: +0x18 center x y z, +0x24 radius, +0x28 surface (+0x30 texture, +0x34 plane a b c d, +0x38 flags).
constexpr size_t kPolyCenter = 0x18, kPolySurface = 0x28, kSurfTexture = 0x30, kSurfPlane = 0x34, kSurfFlags = 0x38;

template <class T>
inline T rd(const void* p, size_t off = 0) {
  T v;
  std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
  return v;
}

// The engine stops at the first plane the polygon is outside of, with the bits of the planes before it already cleared.
inline bool result(uint32_t out, uint32_t in, uint32_t* mask) {
  const uint32_t before = out ? (out & (0u - out)) - 1u : 0x3fu;
  *mask = 0x3f & ~(in & before);
  return out == 0;
}

// The six view planes (a b c d each) turned to one register per component.
struct PlanesF {
  __m128 a[2], b[2], c[2], d[2];
  void load(const float* p) {
    __m128 r0 = _mm_loadu_ps(p), r1 = _mm_loadu_ps(p + 4), r2 = _mm_loadu_ps(p + 8), r3 = _mm_loadu_ps(p + 12);
    _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
    a[0] = r0, b[0] = r1, c[0] = r2, d[0] = r3;
    const __m128 s0 = _mm_loadu_ps(p + 16), s1 = _mm_loadu_ps(p + 20);
    const __m128 lo = _mm_unpacklo_ps(s0, s1), hi = _mm_unpackhi_ps(s0, s1);
    a[1] = _mm_movelh_ps(lo, lo), b[1] = _mm_movehl_ps(lo, lo), c[1] = _mm_movelh_ps(hi, hi), d[1] = _mm_movehl_ps(hi, hi);
  }
  // false: outside a plane. mask: bit k set = plane k is crossed (the polygon needs clipping there).
  bool test(const float* s, uint32_t* mask) const {
    const __m128 x = _mm_set1_ps(s[0]), y = _mm_set1_ps(s[1]), z = _mm_set1_ps(s[2]), r = _mm_set1_ps(s[3]);
    const __m128 nr = _mm_xor_ps(r, _mm_set1_ps(-0.0f));
    uint32_t out = 0, in = 0;
    for (int k = 0; k < 2; ++k) {
      const __m128 v = _mm_sub_ps(
          _mm_add_ps(_mm_add_ps(_mm_mul_ps(c[k], z), _mm_mul_ps(b[k], y)), _mm_mul_ps(a[k], x)), d[k]);
      out |= uint32_t(_mm_movemask_ps(_mm_cmpgt_ps(nr, v))) << (4 * k);
      in |= uint32_t(_mm_movemask_ps(_mm_cmpnge_ps(r, v))) << (4 * k);
    }
    return result(out & 0x3f, in, mask);
  }
};

struct PlanesD {
  __m128d a[3], b[3], c[3], d[3];
  void load(const float* p) {
    for (int k = 0; k < 3; ++k, p += 8) {
      const __m128 lo = _mm_unpacklo_ps(_mm_loadu_ps(p), _mm_loadu_ps(p + 4));
      const __m128 hi = _mm_unpackhi_ps(_mm_loadu_ps(p), _mm_loadu_ps(p + 4));
      a[k] = _mm_cvtps_pd(lo), b[k] = _mm_cvtps_pd(_mm_movehl_ps(lo, lo));
      c[k] = _mm_cvtps_pd(hi), d[k] = _mm_cvtps_pd(_mm_movehl_ps(hi, hi));
    }
  }
  bool test(const float* s, uint32_t* mask) const {
    const __m128d x = _mm_set1_pd(s[0]), y = _mm_set1_pd(s[1]), z = _mm_set1_pd(s[2]), r = _mm_set1_pd(s[3]);
    const __m128d nr = _mm_xor_pd(r, _mm_set1_pd(-0.0));
    uint32_t out = 0, in = 0;
    for (int k = 0; k < 3; ++k) {
      const __m128d v = _mm_sub_pd(
          _mm_add_pd(_mm_add_pd(_mm_mul_pd(c[k], z), _mm_mul_pd(b[k], y)), _mm_mul_pd(a[k], x)), d[k]);
      out |= uint32_t(_mm_movemask_pd(_mm_cmpgt_pd(nr, v))) << (2 * k);
      in |= uint32_t(_mm_movemask_pd(_mm_cmpnge_pd(r, v))) << (2 * k);
    }
    return result(out, in, mask);
  }
};

// The engine's variables the walk reads and writes (addresses in the loaded module).
struct WalkVars {
  const float* eye;                 // 0x10094024
  const float* planes;              // 0x10093f40
  const float* back_eps;            // 0x100b51b0
  uint32_t* clip_mask;              // 0x10093b64
  uint32_t* drawn;                  // 0x10094148
  void(__cdecl* const* draw)(void*);  // 0x10095288: textured, 0x1009528c no texture, 0x10095290 flag 0x80, 0x10095294 flag 0x8000
};

// seen(poly): each polygon drawn with a texture.
struct Nobody {
  void operator()(void*) const {}
};
template <class P, class F = Nobody>
inline void walk(void* const* list, uint32_t n, const WalkVars& v, F&& seen = F()) {
  using Planes = std::conditional_t<sizeof(P) == 4, PlanesF, PlanesD>;
  Planes pl;
  pl.load(v.planes);
  constexpr uint32_t kAhead = 6;
  for (uint32_t i = 0; i < n; ++i) {
    // The list, the polygons and their surfaces lie apart in memory: most of the walk's time is waiting for them.
    if (i + 2 * kAhead < n) _mm_prefetch(static_cast<const char*>(list[i + 2 * kAhead]) + kPolyCenter, _MM_HINT_T0);
    if (i + kAhead < n) _mm_prefetch(rd<const char*>(list[i + kAhead], kPolySurface) + kSurfTexture, _MM_HINT_T0);
    void* const poly = list[i];
    const uint8_t* const surf = rd<const uint8_t*>(poly, kPolySurface);
    const float* const q = rd<const float*>(surf, kSurfPlane);
    const P side = P(P(P(P(q[2]) * P(v.eye[2])) + P(P(q[1]) * P(v.eye[1]))) + P(P(q[0]) * P(v.eye[0]))) - P(q[3]);
    if (!(side > P(*v.back_eps))) continue;
    if (!pl.test(reinterpret_cast<const float*>(static_cast<const uint8_t*>(poly) + kPolyCenter), v.clip_mask)) continue;
    ++*v.drawn;
    const uint32_t flags = rd<uint32_t>(surf, kSurfFlags);
    if (flags & 4) continue;
    const int kind = !rd<uint32_t>(surf, kSurfTexture) ? 1 : flags & 0x80 ? 2 : flags & 0x8000 ? 3 : 0;
    if (kind != 1) seen(poly);
    v.draw[kind](poly);
    pl.load(v.planes);  // a draw function may have changed the view
  }
}

// Engine variables of the fog: eye 0x10094054, start 0x10094f0c, end 0x100902b8, 255 / (end - start) 0x10094ef0.
struct FogVars {
  const float *eye, *start, *end, *scale;
};

// Specular of a vertex at world position p: alpha 255 (all bits set) before the start, 0 after the end, else only the
// alpha byte is written.
template <class P>
inline void fog(const float* p, uint8_t* specular, const FogVars& v) {
  const P z = P(p[2]) - P(v.eye[2]), y = P(p[1]) - P(v.eye[1]), x = P(p[0]) - P(v.eye[0]);
  const P sum = P(P(z * z) + P(y * y)) + P(x * x);
  P d;
  if constexpr (sizeof(P) == 4) d = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(sum)));
  else d = _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(sum)));
  uint32_t whole;
  if (P(*v.start) > d) {
    whole = 0xffffffffu;
  } else if (!(P(*v.end) >= d)) {
    whole = 0;
  } else {
    const float a = float(P(d - P(*v.start)) * P(*v.scale));
    specular[3] = uint8_t(255 - _mm_cvtss_si32(_mm_set_ss(a)));
    return;
  }
  std::memcpy(specular, &whole, sizeof whole);
}

}  // namespace core::world_cull
