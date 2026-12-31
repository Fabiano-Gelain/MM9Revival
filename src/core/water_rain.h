// Rain drops on water (F5.7f2, D372): rings that grow and fade where raindrops hit the water, shading only (like the
// waves, D370). The water plane is split into square cells in a few offset layers; each cell, in each time slot of
// one drop life, holds at most one drop (probability = density) at a random point kept far enough from the cell's
// edge that its ring never leaves the cell, so a pixel only looks at its own cell per layer. A drop gives a ring of
// slope (two crests, the inner one weaker) that grows at a fixed speed and fades out over the life.
// Pure functions, unit-tested (core_tests); the water shader (ddraw11 device_hlsl.h, rain_slope) mirrors them with the
// same integer hash.
#pragma once
#include <cmath>
#include <cstdint>

namespace core::water_rain {

constexpr int kLayers = 3;
constexpr float kMargin = 0.3f;     // drop centers lie in [kMargin, 1 - kMargin] of the cell
constexpr float kReach = 0.28f;     // largest ring radius (outer crest + its width) as a share of the cell: < kMargin
constexpr float kInner = 0.55f;     // inner crest radius share of the outer one
constexpr float kInnerAmp = 0.5f;   // inner crest strength share
constexpr float kPeak = 0.8577638f; // max |2 g exp(-g^2)| = sqrt(2) exp(-1/2): the profile below peaks at 1

struct Params {
  float cell = 48.0f;    // cell side (world units)
  float life = 0.9f;     // drop life (seconds): a ring grows and fades out in it
  float width = 2.0f;    // crest half-width (world units)
  float density = 0.5f;  // share of cells (per layer) with a drop in each life slot, 0..1
  float strength = 0.6f; // peak slope (tilt) of a new ring
};

// Outer crest speed (world units per second): the ring reaches kReach of the cell, minus its width, at the end of life.
inline float speed(const Params& p) { return (kReach * p.cell - 2.0f * p.width) / p.life; }

// Integer hash (lowbias32); HLSL uint arithmetic wraps the same way.
inline uint32_t hash(int32_t x, int32_t z, uint32_t k) {
  uint32_t h = static_cast<uint32_t>(x) * 0x8da6b343u ^ static_cast<uint32_t>(z) * 0xd8163841u ^ k * 0xcb1ab31fu;
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  h ^= h >> 16;
  return h;
}
inline float u01(uint32_t h) { return static_cast<float>(h & 0xffffffu) / 16777216.0f; }

// Layer offset of the cell grid (world units).
inline void layer_offset(int layer, const Params& p, float* ox, float* oz) {
  *ox = p.cell * (0.37f * static_cast<float>(layer));
  *oz = p.cell * (0.61f * static_cast<float>(layer));
}

struct Drop {
  bool on = false;
  float x = 0, z = 0;  // center (world units)
  float age = 0;       // seconds since it hit, 0..life
};

// The drop of cell (cx, cz) of a layer at time t (seconds).
inline Drop drop_at(int32_t cx, int32_t cz, int layer, float t, const Params& p) {
  Drop d;
  const uint32_t L = static_cast<uint32_t>(layer);
  const float ph = u01(hash(cx, cz, L * 3u + 1u)) * p.life;  // each cell's slots start at their own time
  const float s = std::floor((t + ph) / p.life);
  d.age = (t + ph) - s * p.life;
  const uint32_t slot = static_cast<uint32_t>(static_cast<int32_t>(s));
  const uint32_t h = hash(cx, cz, slot * 8u + L);
  d.on = u01(h) < p.density;
  float ox, oz;
  layer_offset(layer, p, &ox, &oz);
  const float span = 1.0f - 2.0f * kMargin;
  d.x = (static_cast<float>(cx) + kMargin + span * u01(hash(cx, cz, slot * 8u + L + 4u))) * p.cell + ox;
  d.z = (static_cast<float>(cz) + kMargin + span * u01(hash(cz, cx, slot * 8u + L + 4u))) * p.cell + oz;
  return d;
}

// Outer crest radius at an age.
inline float radius(float age, const Params& p) { return p.width + speed(p) * age; }

// Ring strength at an age: full at the hit, 0 at the end of life.
inline float fade(float age, const Params& p) {
  const float f = 1.0f - age / p.life;
  return f <= 0 ? 0.0f : f * f;
}

// Radial slope (height change per unit of distance from the center, signed: + rising outward) at distance d of a drop
// of that age: two crests, each the derivative of a Gaussian bump.
inline float radial_slope(float d, float age, const Params& p) {
  const float r = radius(age, p);
  const float g1 = (d - r) / p.width, g2 = (d - kInner * r) / p.width;
  const float s = -2.0f * g1 * std::exp(-g1 * g1) - kInnerAmp * 2.0f * g2 * std::exp(-g2 * g2);
  return p.strength * fade(age, p) * s / kPeak;
}

// Summed slope (dh/dx, dh/dz) of all layers' drops at a world point (x, z).
inline void slope_at(float x, float z, float t, const Params& p, float* sx, float* sz) {
  *sx = 0, *sz = 0;
  for (int l = 0; l < kLayers; ++l) {
    float ox, oz;
    layer_offset(l, p, &ox, &oz);
    const int32_t cx = static_cast<int32_t>(std::floor((x - ox) / p.cell));
    const int32_t cz = static_cast<int32_t>(std::floor((z - oz) / p.cell));
    const Drop d = drop_at(cx, cz, l, t, p);
    if (!d.on) continue;
    const float dx = x - d.x, dz = z - d.z;
    const float dist = std::sqrt(dx * dx + dz * dz);
    if (dist < 1e-4f) continue;
    const float s = radial_slope(dist, d.age, p);
    *sx += s * dx / dist, *sz += s * dz / dist;
  }
}

// Game rain rate (lines per second) to drop density: the one rain of the game spawns 256 lines a second (effects.md);
// that rate gives `full` (the INI share); none -> 0.
inline float density_from_rate(float rate, float full) {
  if (!(rate > 0) || !(full > 0)) return 0.0f;
  const float d = full * rate / 256.0f;
  return d > 1.0f ? 1.0f : d;
}

}  // namespace core::water_rain
