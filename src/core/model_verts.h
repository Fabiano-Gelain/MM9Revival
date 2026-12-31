#pragma once

#include <emmintrin.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

// Model vertex positions as the renderer's per-vertex light function makes them (0x1003d724, plain path:
// context +0x460 == 0), without its light: our memo gives the colors, so the engine's light loop was thrown away
// (F5.5ib5b). Same order of operations as the x87 code. The x87 unit rounds every step to the precision of its control
// word, so the caller picks the arithmetic that matches it: single (24 bits) or double (53 bits); the extended mode has
// no SSE counterpart and stays with the engine.
namespace core::model_verts {

// Source vertex (0x20 bytes): +0 weights, +4 u16 weight count, +8 position, +0x14 normal. Weight (0x14 bytes): x y z
// already multiplied by the weight, the weight, node index. Node: row-major 4x4 (model node -> clip or view space).
constexpr size_t kSrcStride = 0x20, kWeightStride = 0x14, kNodeStride = 0x40, kOutStride = 0x20;

enum class Precision { single, twice };

// Rows: x = ((z + w) + y) + x, the others ((z + w) + x) + y, then + what the earlier weights gave, stored as float.
inline __m128 add_weight_single(__m128 acc, const float* m, const float* w) {
  __m128 c0 = _mm_loadu_ps(m), c1 = _mm_loadu_ps(m + 4), c2 = _mm_loadu_ps(m + 8), c3 = _mm_loadu_ps(m + 12);
  _MM_TRANSPOSE4_PS(c0, c1, c2, c3);
  const __m128 px = _mm_mul_ps(c0, _mm_set1_ps(w[0])), py = _mm_mul_ps(c1, _mm_set1_ps(w[1]));
  const __m128 zw = _mm_add_ps(_mm_mul_ps(c2, _mm_set1_ps(w[2])), _mm_mul_ps(c3, _mm_set1_ps(w[3])));
  const __m128 first = _mm_add_ps(_mm_add_ps(zw, py), px);
  const __m128 rest = _mm_add_ps(_mm_add_ps(zw, px), py);
  return _mm_add_ps(_mm_move_ss(rest, first), acc);
}

inline __m128 add_weight_double(__m128 acc, const float* m, const float* w) {
  __m128 c0 = _mm_loadu_ps(m), c1 = _mm_loadu_ps(m + 4), c2 = _mm_loadu_ps(m + 8), c3 = _mm_loadu_ps(m + 12);
  _MM_TRANSPOSE4_PS(c0, c1, c2, c3);
  const __m128d x = _mm_set1_pd(w[0]), y = _mm_set1_pd(w[1]), z = _mm_set1_pd(w[2]), q = _mm_set1_pd(w[3]);
  const auto hi = [](__m128 v) { return _mm_cvtps_pd(_mm_movehl_ps(v, v)); };
  const __m128d px = _mm_mul_pd(_mm_cvtps_pd(c0), x), py = _mm_mul_pd(_mm_cvtps_pd(c1), y);
  const __m128d zw = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(c2), z), _mm_mul_pd(_mm_cvtps_pd(c3), q));
  const __m128d first = _mm_add_pd(_mm_add_pd(zw, py), px);
  const __m128d rest = _mm_add_pd(_mm_add_pd(zw, px), py);
  const __m128d lo = _mm_add_pd(_mm_move_sd(rest, first), _mm_cvtps_pd(acc));
  const __m128d zw_hi = _mm_add_pd(_mm_mul_pd(hi(c2), z), _mm_mul_pd(hi(c3), q));
  const __m128d up = _mm_add_pd(_mm_add_pd(_mm_add_pd(zw_hi, _mm_mul_pd(hi(c0), x)), _mm_mul_pd(hi(c1), y)), hi(acc));
  return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(up));
}

// Divided by w, with 1 / w in w.
inline __m128 divide_single(__m128 v) {
  const __m128 q = _mm_div_ss(_mm_set_ss(1.0f), _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3)));
  const __m128 one_w = _mm_shuffle_ps(_mm_set_ss(1.0f), _mm_set_ss(1.0f), _MM_SHUFFLE(0, 0, 0, 0));
  const __m128 xyz1 = _mm_shuffle_ps(v, _mm_shuffle_ps(v, one_w, _MM_SHUFFLE(0, 0, 2, 2)), _MM_SHUFFLE(2, 0, 1, 0));
  return _mm_mul_ps(xyz1, _mm_shuffle_ps(q, q, _MM_SHUFFLE(0, 0, 0, 0)));
}

inline __m128 divide_double(__m128 v) {
  const __m128d hi = _mm_cvtps_pd(_mm_movehl_ps(v, v));  // z w
  const __m128d one = _mm_set1_pd(1.0);
  __m128d q = _mm_div_sd(one, _mm_unpackhi_pd(hi, hi));
  q = _mm_unpacklo_pd(q, q);
  const __m128d xy = _mm_mul_pd(_mm_cvtps_pd(v), q), z1 = _mm_mul_pd(_mm_unpacklo_pd(hi, one), q);
  return _mm_movelh_ps(_mm_cvtpd_ps(xy), _mm_cvtpd_ps(z1));
}

// n output vertices (0x20 bytes): x y z 1/w at +0, and diffuse = the object alpha with black at +0x10 (the caller
// writes the color). `each(source, output)` runs after each vertex, where the engine calls its u/v function.
template <Precision P, class Each>
inline void positions(const uint8_t* src, uint32_t n, const uint8_t* nodes, uint8_t alpha, uint8_t* out, Each&& each) {
  const uint32_t diffuse = uint32_t(alpha) << 24;
  for (; n; --n, src += kSrcStride, out += kOutStride) {
    const uint8_t* w;
    uint16_t count;
    std::memcpy(&w, src, sizeof w);
    std::memcpy(&count, src + 4, sizeof count);
    __m128 v = _mm_setzero_ps();
    for (; count; --count, w += kWeightStride) {
      int32_t node;
      std::memcpy(&node, w + 0x10, sizeof node);
      const auto* m = reinterpret_cast<const float*>(nodes + ptrdiff_t(node) * ptrdiff_t(kNodeStride));
      const auto* f = reinterpret_cast<const float*>(w);
      v = P == Precision::single ? add_weight_single(v, m, f) : add_weight_double(v, m, f);
    }
    v = P == Precision::single ? divide_single(v) : divide_double(v);
    _mm_storeu_ps(reinterpret_cast<float*>(out), v);
    std::memcpy(out + 0x10, &diffuse, sizeof diffuse);
    each(src, out);
  }
}

}  // namespace core::model_verts
