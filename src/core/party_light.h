#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace core::party_light {

// Party light (F5.6d3, D395-D397; docs/research/point_lights.md "Party light state"). The client keeps each party
// member's timed effects in a list: member +0xa8, up to 8 entries of 0x20 bytes, count at +0x1ac; entry +0 type,
// +4 id, +0x10 expiry (game seconds), +0x14 amount. The client's own icon test: any member whose (6, 0x2a) entries
// sum to 1 or more; 0x2a = 42 = the spell's row in the game's spell table. Addresses: game/party_light.cpp.

constexpr size_t kEffects = 0xa8, kEffectCount = 0x1ac, kEffectSize = 0x20;
constexpr int kMaxEffects = 8;
constexpr int32_t kTorchType = 6, kTorchId = 0x2a;

struct Effect {
  int32_t type, id, f08, f0c, expiry, amount, f18, f1c;
};
static_assert(sizeof(Effect) == kEffectSize, "effect entry");

// One member's Torchlight: the sum of the amounts of its (6, 0x2a) entries (as FUN_1004b650 sums them), and the
// first such entry (for the meter). count is the member's +0x1ac; entries points at member + 0xa8.
struct Torch {
  int32_t amount = 0;
  int entries = 0;
  Effect first = {};
};
inline Torch member_torch(const uint8_t* effects, int32_t count) {
  Torch t;
  if (count < 0 || count > kMaxEffects) return t;
  for (int32_t i = 0; i < count; ++i) {
    Effect e;
    std::memcpy(&e, effects + size_t(i) * kEffectSize, sizeof e);
    if (e.type != kTorchType || e.id != kTorchId) continue;
    if (t.entries++ == 0) t.first = e;
    t.amount += e.amount;
  }
  return t;
}

// Radius by rank (the spell table's "Radius (in.)" columns: Normal, Expert, Master, Grandmaster), in world units
// before the INI scale; amount is taken as the rank (D396: both 1 in the save measured), clamped to 1..4.
constexpr float kRankRadius[4] = {92.0f, 180.0f, 240.0f, 360.0f};
inline float radius_for(int32_t amount) {
  const int r = amount < 1 ? 1 : (amount > 4 ? 4 : amount);
  return kRankRadius[r - 1];
}

// Falloff at squared distance d2 from the light of squared radius r2: the soft lamp curve of core/lamp_light.h
// (1 / (1 + atten q), window (1 - q^2)^2, q = d2 / r2), 0 at and past the radius. Mirrors the pixel shader.
inline float falloff(float d2, float r2, float atten) {
  if (r2 <= 0.0f || d2 >= r2) return 0.0f;
  const float q = d2 / r2, w = 1.0f - q * q;
  return w * w / (1.0f + atten * q);
}

// Light at a surface point: falloff times a share of the facing (|n . l|, n not normalized; nshare 0 = facing
// ignored, 1 = full), 0..1 before the color.
inline float at_point(const float p[3], const float n[3], const float light[3], float r2, float atten, float nshare) {
  const float d[3] = {p[0] - light[0], p[1] - light[1], p[2] - light[2]};
  const float d2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
  float f = falloff(d2, r2, atten);
  if (f <= 0.0f) return 0.0f;
  const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), dl = std::sqrt(d2);
  float ndl = 1.0f;
  if (nl > 1e-6f && dl > 1e-3f) ndl = std::fabs(n[0] * d[0] + n[1] * d[1] + n[2] * d[2]) / (nl * dl);
  return f * (1.0f + (ndl - 1.0f) * nshare);
}

// A world point in a model's space. m: the engine's 4x4 object transform (row-major, translation in column 3:
// world = R model + t), as the model light setup inverts it. False when R is singular.
inline bool to_model(const float m[16], const float w[3], float out[3]) {
  const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
  const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (std::fabs(det) < 1e-12) return false;
  const double x = w[0] - m[3], y = w[1] - m[7], z = w[2] - m[11], k = 1.0 / det;
  out[0] = static_cast<float>(k * ((e * i - f * h) * x + (c * h - b * i) * y + (b * f - c * e) * z));
  out[1] = static_cast<float>(k * ((f * g - d * i) * x + (a * i - c * g) * y + (c * d - a * f) * z));
  out[2] = static_cast<float>(k * ((d * h - e * g) * x + (b * g - a * h) * y + (a * e - b * d) * z));
  return true;
}

// The eye of a view matrix (row-major, translation in column 3: view = R world + t, R a rotation): -R^T t.
inline void eye_of_view(const float v[16], float out[3]) {
  for (int k = 0; k < 3; ++k) out[k] = -(v[k] * v[3] + v[4 + k] * v[7] + v[8 + k] * v[11]);
}

}  // namespace core::party_light
