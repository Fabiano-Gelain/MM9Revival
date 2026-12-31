#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <emmintrin.h>

namespace core::model_light {

// Model vertex light of the renderer's per-vertex light function (docs/research/effects.md "Model lighting"), the
// light part only (the engine function also skins the vertex). Same operation order as the engine's x87 code so the stock mode gives the
// same bytes; the soft mode (F5.4, D192) changes two steps:
// - each light's attenuation (1 - d^2/r^2) becomes 1 / (1 + atten * d^2/r^2) (later LithTech, setupmodel.cpp), still
//   only inside the radius the engine picked the light by;
// - the final clip at 255 becomes a soft knee: linear up to knee, then a curve that reaches 255 only at infinity.

// One picked light (draw context +0x48 + i * 0x2c, count +0x308), model space.
struct Light {
  float pos[3];   // +0x00
  float dir[3];   // +0x0c: unit direction to the light from the model center (one per model, not per vertex)
  float r2;       // +0x18: radius squared
  float inv_r2;   // +0x1c
  float color[3]; // +0x20: R G B, 0..255
};
static_assert(sizeof(Light) == 0x2c, "engine light entry");

// Per-model values (draw context offsets).
struct Model {
  float add[3];        // +0x624: global add (SceneDesc), R G B
  float obj[3];        // +0x630: object color / 255
  float sun_color[3];  // +0x63c
  float sun_dir[3];    // +0x648: model space, toward the sun
  float sun_vis;       // +0x654: engine sun visibility 0..1
  float grid[3];       // +0x658: light grid ambient
  const Light* lights; // context +0x48
  uint32_t nlights;    // +0x308
};
// Bytes of Model copied from the context at +0x624 (add .. grid).
constexpr size_t kModelFloats = 16 * sizeof(float);
static_assert(offsetof(Model, grid) == 0x658 - 0x624 && offsetof(Model, lights) == kModelFloats, "context layout");

struct Soft {
  bool on = false;
  float knee = 192.0f;   // linear below; 255 = hard clip
  float atten = 19.0f;   // 0 = engine linear falloff
  float ambient = 1.0f;  // light grid scale (1 = engine)
  float lights = 1.0f;   // picked lights' scale (1 = engine)
};

// Linear up to knee, then knee + (255 - knee) * (1 - exp(-(v - knee) / (255 - knee))): same slope at the knee,
// below 255 everywhere. knee >= 255 gives the engine's hard clip.
inline float soft_clip(float v, float knee) {
  if (knee >= 255.0f) return v > 255.0f ? 255.0f : v;
  if (v <= knee) return v;
  const float room = 255.0f - knee;
  return knee + room * (1.0f - std::exp(-(v - knee) / room));
}

// Round as fistp with the default rounding mode (nearest, ties to even); the engine stores the float first.
inline uint8_t to_byte(float v) { return static_cast<uint8_t>(_mm_cvtss_si32(_mm_set_ss(v))); }

struct Result {
  float rgb[3];   // before the clip
  uint8_t b, g, r;
  bool clipped;   // any channel above 255 before the clip
};

// pos, n: the source vertex position (+0x08) and normal (+0x14), model space.
inline Result light(const Model& m, const float pos[3], const float n[3], const Soft& soft) {
  float c0, c1, c2;  // R G B
  float g[3] = {m.grid[0], m.grid[1], m.grid[2]};
  if (soft.on && soft.ambient != 1.0f)
    for (float& v : g) v *= soft.ambient;
  const float s = ((n[2] * m.sun_dir[2] + n[1] * m.sun_dir[1]) + n[0] * m.sun_dir[0]) * m.sun_vis;
  if (0.0f >= s) {
    c0 = g[0], c1 = g[1], c2 = g[2];
  } else {
    c0 = (m.sun_color[0] - g[0]) * s + g[0];
    c1 = (m.sun_color[1] - g[1]) * s + g[1];
    c2 = (m.sun_color[2] - g[2]) * s + g[2];
  }
  for (uint32_t i = 0; i < m.nlights; ++i) {
    const Light& l = m.lights[i];
    const float ndl = (l.dir[2] * n[2] + l.dir[1] * n[1]) + l.dir[0] * n[0];
    if (0.0f >= ndl) continue;
    const float dz = pos[2] - l.pos[2], dy = pos[1] - l.pos[1], dx = pos[0] - l.pos[0];
    const float d2 = (dz * dz + dy * dy) + dx * dx;
    if (l.r2 <= d2) continue;
    float f = soft.on && soft.atten > 0.0f ? ndl / (1.0f + soft.atten * (l.inv_r2 * d2))
                                           : (1.0f - l.inv_r2 * d2) * ndl;
    if (soft.on) f *= soft.lights;
    c0 = l.color[0] * f + c0;
    c1 = l.color[1] * f + c1;
    c2 = l.color[2] * f + c2;
  }
  Result out;
  out.rgb[2] = c2 * m.obj[2] + m.add[2];
  out.rgb[0] = c0 * m.obj[0] + m.add[0];
  out.rgb[1] = c1 * m.obj[1] + m.add[1];
  out.clipped = out.rgb[0] > 255.0f || out.rgb[1] > 255.0f || out.rgb[2] > 255.0f;
  const float knee = soft.on ? soft.knee : 255.0f;
  out.r = to_byte(soft_clip(out.rgb[0], knee));
  out.g = to_byte(soft_clip(out.rgb[1], knee));
  out.b = to_byte(soft_clip(out.rgb[2], knee));
  return out;
}

// Both colors of a vertex for sun visibility 0 and 1 (F5.5d, the model shade): the same arithmetic as two light()
// calls, bit for bit, with the point lights' terms computed once and added to each base in the same order. A vertex
// turned away from the sun (0 >= n . sun) gets one result for both. At most kPairLights lights (else false).
constexpr uint32_t kPairLights = 16;
inline bool light_pair(const Model& m, const float pos[3], const float n[3], const Soft& soft, Result& r0, Result& r1) {
  if (m.nlights > kPairLights) return false;
  float g[3] = {m.grid[0], m.grid[1], m.grid[2]};
  if (soft.on && soft.ambient != 1.0f)
    for (float& v : g) v *= soft.ambient;
  float lf[kPairLights];
  uint32_t li[kPairLights], nl = 0;
  for (uint32_t i = 0; i < m.nlights; ++i) {
    const Light& l = m.lights[i];
    const float ndl = (l.dir[2] * n[2] + l.dir[1] * n[1]) + l.dir[0] * n[0];
    if (0.0f >= ndl) continue;
    const float dz = pos[2] - l.pos[2], dy = pos[1] - l.pos[1], dx = pos[0] - l.pos[0];
    const float d2 = (dz * dz + dy * dy) + dx * dx;
    if (l.r2 <= d2) continue;
    float f = soft.on && soft.atten > 0.0f ? ndl / (1.0f + soft.atten * (l.inv_r2 * d2))
                                           : (1.0f - l.inv_r2 * d2) * ndl;
    if (soft.on) f *= soft.lights;
    lf[nl] = f, li[nl] = i, ++nl;
  }
  const float knee = soft.on ? soft.knee : 255.0f;
  auto finish = [&](float c0, float c1, float c2, Result& out) {
    for (uint32_t k = 0; k < nl; ++k) {
      const Light& l = m.lights[li[k]];
      c0 = l.color[0] * lf[k] + c0;
      c1 = l.color[1] * lf[k] + c1;
      c2 = l.color[2] * lf[k] + c2;
    }
    out.rgb[2] = c2 * m.obj[2] + m.add[2];
    out.rgb[0] = c0 * m.obj[0] + m.add[0];
    out.rgb[1] = c1 * m.obj[1] + m.add[1];
    out.clipped = out.rgb[0] > 255.0f || out.rgb[1] > 255.0f || out.rgb[2] > 255.0f;
    out.r = to_byte(soft_clip(out.rgb[0], knee));
    out.g = to_byte(soft_clip(out.rgb[1], knee));
    out.b = to_byte(soft_clip(out.rgb[2], knee));
  };
  finish(g[0], g[1], g[2], r0);
  const float s = ((n[2] * m.sun_dir[2] + n[1] * m.sun_dir[1]) + n[0] * m.sun_dir[0]) * 1.0f;
  if (0.0f >= s) {
    r1 = r0;
  } else {
    finish((m.sun_color[0] - g[0]) * s + g[0], (m.sun_color[1] - g[1]) * s + g[1], (m.sun_color[2] - g[2]) * s + g[2],
           r1);
  }
  return true;
}

}  // namespace core::model_light
