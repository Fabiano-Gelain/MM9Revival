// Water waves (F5.7f1, D370): the volume comes from shading only, the water geometry stays flat. A tileable slope map
// (dh/dx, dh/dz of a sum of cosine waves with whole wave numbers, so it repeats every tile) is sampled by the water
// shader in a few layers of different size, direction and speed; their summed slopes give the pixel's normal.
// Pure functions, unit-tested (core_tests); the shader (ddraw11 device_hlsl.h, wave_normal) mirrors layer_offset.
#pragma once
#include <cmath>
#include <cstdint>
#include <vector>

namespace core::water_wave {

constexpr int kSize = 256;     // slope map texels per side
constexpr int kWaves = 96;     // cosine waves summed
constexpr int kMinK = 2, kMaxK = 24;  // wave numbers (cycles per tile)
constexpr double kPi = 3.14159265358979323846;

// Layers: tile size (share of the base size), direction (degrees from world +x), speed share (deep-water dispersion:
// a wave's speed grows with the square root of its length).
struct Layer {
  double size, angle_deg, weight;
};
constexpr Layer kLayers[4] = {{1.0, 0.0, 1.0}, {0.53, 37.0, 0.8}, {0.29, -52.0, 0.6}, {0.17, 101.0, 0.45}};

// Small deterministic generator (xorshift32): the same map on every start and in the tests.
inline double rnd(uint32_t* s) {
  uint32_t x = *s;
  x ^= x << 13, x ^= x >> 17, x ^= x << 5;
  *s = x;
  return (x & 0xffffff) / double(0x1000000);
}

// Slope map, n x n texels, wrapping: sx = dh/du, sz = dh/dv (height units per tile), scaled so that the RMS slope over
// the map is 1. Waves come from directions within +-70 degrees of the wind (+u), amplitude ~ 1/k^1.5 (longer waves
// higher, slope ~ 1/sqrt(k)).
// With `height` (F5.7g): the wave height in tiles on the same scale (sx = d height / du).
inline void make_slopes(int n, uint32_t seed, std::vector<float>* sx, std::vector<float>* sz,
                        std::vector<float>* height = nullptr) {
  struct W {
    int ku, kv;
    double a, ph;
  };
  std::vector<W> ws;
  uint32_t s = seed ? seed : 1u;
  while (static_cast<int>(ws.size()) < kWaves) {
    const double k = kMinK + (kMaxK - kMinK) * rnd(&s);
    const double dir = (rnd(&s) * 2 - 1) * 70.0 * kPi / 180.0;
    const int ku = static_cast<int>(std::lround(k * std::cos(dir))), kv = static_cast<int>(std::lround(k * std::sin(dir)));
    if (ku == 0 && kv == 0) continue;
    const double kk = std::sqrt(double(ku * ku + kv * kv));
    ws.push_back({ku, kv, 1.0 / std::pow(kk, 1.5), rnd(&s) * 2 * kPi});
  }
  sx->assign(size_t(n) * n, 0.0f), sz->assign(size_t(n) * n, 0.0f);
  std::vector<double> dx(size_t(n) * n, 0.0), dz(size_t(n) * n, 0.0);
  std::vector<double> hh(height ? size_t(n) * n : 0, 0.0);
  double sum2 = 0;
  for (int y = 0; y < n; ++y)
    for (int x = 0; x < n; ++x) {
      double gx = 0, gz = 0, hs = 0;
      for (const W& w : ws) {
        const double th = 2 * kPi * (w.ku * double(x) + w.kv * double(y)) / n + w.ph;
        const double d = -w.a * std::sin(th) * 2 * kPi;
        gx += d * w.ku, gz += d * w.kv;
        hs += w.a * std::cos(th);
      }
      dx[size_t(y) * n + x] = gx, dz[size_t(y) * n + x] = gz;
      if (height) hh[size_t(y) * n + x] = hs;
      sum2 += gx * gx + gz * gz;
    }
  const double rms = std::sqrt(sum2 / (double(n) * n));
  for (size_t i = 0; i < dx.size(); ++i)
    (*sx)[i] = float(dx[i] / rms), (*sz)[i] = float(dz[i] / rms);
  if (height) {
    height->resize(hh.size());
    for (size_t i = 0; i < hh.size(); ++i) (*height)[i] = float(hh[i] / rms);
  }
}

// Next mip level (2 x 2 average, n even): far water averages its slopes, so it flattens as the waves get small.
inline void half(int n, const std::vector<float>& a, std::vector<float>* out) {
  const int h = n / 2;
  out->assign(size_t(h) * h, 0.0f);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < h; ++x)
      (*out)[size_t(y) * h + x] = 0.25f * (a[size_t(2 * y) * n + 2 * x] + a[size_t(2 * y) * n + 2 * x + 1] +
                                           a[size_t(2 * y + 1) * n + 2 * x] + a[size_t(2 * y + 1) * n + 2 * x + 1]);
}

// Signed 8-bit texel of a slope: range kRange maps to +-127.
constexpr double kRange = 3.0;
inline int8_t encode(float v) {
  double q = std::lround(v / kRange * 127.0);
  q = q < -127 ? -127 : (q > 127 ? 127 : q);
  return static_cast<int8_t>(q);
}

// 16-bit texel (F5.7g): slopes in kRange, heights (tiles) in kHeightRange.
constexpr double kHeightRange = 0.2;
inline int16_t encode16(double v, double range) {
  double q = std::lround(v / range * 32767.0);
  q = q < -32767 ? -32767 : (q > 32767 ? 32767 : q);
  return static_cast<int16_t>(q);
}

inline void offset_of(const Layer& L, double t, double size, double speed, double* u, double* v) {
  const double s = size * L.size;
  const double sp = speed * std::sqrt(L.size);
  const double d = s > 0 ? sp * t / s : 0;  // tiles moved along the layer's own +u
  *u = d - std::floor(d), *v = 0;
}

// Layer i's uv offset at time t (seconds) for base size `size` (world units) and base speed `speed` (world units per
// second), wrapped to 0..1 (kept in double on the CPU: float time loses precision after hours).
inline void layer_offset(int i, double t, double size, double speed, double* u, double* v) {
  offset_of(kLayers[i], t, size, speed, u, v);
}
// The fine layers (F5.7g), drawn over the four: small quick ripples.
constexpr Layer kFine[2] = {{0.12, 23.0, 1.0}, {0.067, -71.0, 0.8}};
inline void fine_offset(int i, double t, double size, double speed, double* u, double* v) {
  offset_of(kFine[i], t, size, speed, u, v);
}

}  // namespace core::water_wave
