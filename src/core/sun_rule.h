#pragma once

#include <cmath>
#include <cstdint>

namespace core::sun_rule {

// World layer membership (D179, D247): a world polygon blocks the sun when the game draws it as a lit surface (its
// polygon flag bit 0) or when it belongs to a terrain model (BSP info flags 0x8: the outdoor terrain, drawn by the
// object renderer with polygon flags 0). Hulls and translucent surfaces (flags 0 in other models) stay out.
constexpr uint32_t kModelTerrain = 0x8;
inline bool world_blocker(uint16_t poly_flags, uint32_t model_flags, bool terrain_on) {
  return (poly_flags & 1) != 0 || (terrain_on && (model_flags & kModelTerrain) != 0);
}
// Rock built as an object model (F5.6k, D606): a visible polygon with a texture of a map's terrain folder in an object
// brush (model info flag 0x2). It has no lightmap (polygon flags 0), so world_blocker leaves it out, yet the game draws
// it as a lit surface: it joins the sun's smooth normals.
inline bool object_rock(uint16_t poly_flags, uint32_t model_flags, uint32_t surf_flags, bool terrain_texture) {
  return !(poly_flags & 1) && (model_flags & 0x2u) != 0 && !(model_flags & kModelTerrain) && !(surf_flags & 0x4u) &&
         terrain_texture;
}
// See-through panes (F5.6j2d): polygons with a lightmap that must not stop light all the same: invisible (surface flag
// 0x4) or a translucent (0x8) sky texture, the two sides of the arena's force field. Translucent fences, bars and
// windows stay blockers as before.
inline bool see_through_pane(uint32_t surf_flags, bool sky_texture) {
  return (surf_flags & 0x4u) != 0 || (sky_texture && (surf_flags & 0x8u) != 0);
}
// Vertex-lit walls (F5.6g, D345): polygon flag bit 0 means "has a lightmap". Maps lit per vertex (DRANGHEIMCITY: 6389
// PhysicsBSP polygons, 187 with bit 0) have solid drawn walls without it: surface flags 0x1 solid, 0x100 vertex lit
// and 0x1000, none of invisible 0x4, translucent 0x8, sky 0x10, full bright 0x20. The 0x101 "rail" brushes (AI
// tracks) lack 0x1000; VisBSP (model flag 0x20) is a copy used for visibility, never drawn.
constexpr uint32_t kModelVis = 0x20;
inline bool vertex_lit_wall(uint32_t surf_flags, uint32_t model_flags) {
  return (model_flags & kModelVis) == 0 && (surf_flags & 0x1101u) == 0x1101u && (surf_flags & 0x3eu) == 0;
}
// Prop shadow through the world (F5.6g, D346). p: nearest prop, b: nearest world surface behind that prop (toward the
// receiver; with no prop: the nearest one), r: the receiver, all in world units from the light. A world surface
// between the prop and the receiver stops the shadow: a tree outside makes none in the room, furniture none in the
// street; furniture under the same roof still shades its own floor.
inline bool prop_shadow(float p, float b, float r, float bias) { return p < r - bias && b >= r - bias; }
// Narrow eave (F5.5d): the stop is ignored where the sky is free 32 units to a side, but only when the surface in
// between is far above the receiver: a wall just in front of it (indoor floor along a sunlit wall) still stops.
constexpr float kEaveGap = 64.0f;
inline bool prop_stopped(bool roofed, float b, float r, float bias) {
  return roofed || (b < r - bias && r - b < kEaveGap);
}

// Two-layer light map (F5.3b, D156-D158): for one map texel, c = nearest caster (character) depth, w = nearest
// world depth (both as the light's projection gives them, 1 = nothing), r = the receiver's own depth in the same
// map. A receiver is in a caster's shadow when a caster lies between it and the light (c < r - bias) and no world
// surface does (w >= r - bias: the receiver is the first world surface the light reaches). A floor under a counter
// has the counter nearer (w < r): no caster shadow there; the counter top itself is shadowed.
inline bool caster_shadow(float c, float w, float r, float bias) { return c < r - bias && w >= r - bias; }
// Roofed casters (F5.6j1, D496): a caster texel counts only where the sun reaches the caster itself, that is no world
// surface of the uncut layer u (roofs and ceilings included, same map) lies nearer the light than it. Indoor characters
// and furniture then cast no sun shadow on their floor (D156 and D346 had kept roofs out of the test on purpose).
inline bool caster_sunlit(float c, float u, float bias) { return u >= c - bias; }
inline bool roofed_caster_shadow(float c, float w, float u, float r, float bias) {
  return caster_shadow(c, w, r, bias) && caster_sunlit(c, u, bias);
}

// What one texel of the map shows, for the map image and its checks.
enum class Texel { empty, world, caster_lit, caster_hidden };
inline Texel classify(float c, float w) {
  if (c < 1.0f) return c <= w ? Texel::caster_lit : Texel::caster_hidden;
  return w < 1.0f ? Texel::world : Texel::empty;
}

// Shadow strength by the game clock (D162), as cshell 0x100a7240 blends the light scale: 24-hour hour (clock raw
// +0x38) 6..16 day, before 5 or after 17 night, during 5 night -> day and during 17 day -> night by minutes.
inline float shadow_strength(int hour, int minute, float day, float night) {
  const float t = (minute < 0 ? 0 : minute > 59 ? 59 : minute) / 60.0f;
  if (hour == 5) return night + (day - night) * t;
  if (hour == 17) return day + (night - day) * t;
  return hour >= 6 && hour <= 16 ? day : night;
}

// Stable light frame (D166): the sun camera's center (a point on the light axis) moved within the plane across the
// light so that its coordinates along the light's right and up axes are whole multiples of one map texel. While the
// player moves, the map then slides by whole texels: a still world point keeps its place inside a texel and its
// shadow does not shimmer. r, u: unit right/up axes of the light; texel: world units per map texel (> 0).
inline void snap_center(const float c[3], const float r[3], const float u[3], float texel, float out[3]) {
  const double a = double(c[0]) * r[0] + double(c[1]) * r[1] + double(c[2]) * r[2];
  const double b = double(c[0]) * u[0] + double(c[1]) * u[1] + double(c[2]) * u[2];
  const double da = a - std::floor(a / texel + 0.5) * texel, db = b - std::floor(b / texel + 0.5) * texel;
  for (int i = 0; i < 3; ++i) out[i] = static_cast<float>(c[i] - da * r[i] - db * u[i]);
}

// World shadows on characters (F5.3c2, D184): the engine lights a model vertex once with sun visibility 0 (d0, the
// shade color) and once with 1 (d1), both D3DCOLOR (ARGB). The sun's share per channel (d1 - d0, never below 0: the
// sun only adds light; the engine clips each channel at 255) goes into the vertex specular RGB, whose alpha (vertex
// fog) is kept. Draws whose specular RGB is 0 are left as they are.
inline uint32_t sun_share(uint32_t d0, uint32_t d1, uint32_t spec) {
  uint32_t out = spec & 0xff000000u;
  for (int sh = 0; sh < 24; sh += 8) {
    const int a = static_cast<int>((d0 >> sh) & 0xff), b = static_cast<int>((d1 >> sh) & 0xff);
    out |= static_cast<uint32_t>(b > a ? b - a : 0) << sh;
  }
  return out;
}

// The share as written on a receiver's vertex (F5.5 flicker, D211): never RGB 0, so every vertex of a shaded model
// is marked (the pixel shader gives marked pixels the ground factor, D208; the engine batches translucent polygons of
// several models in one draw and splits them differently each frame, so the mark must be per vertex).
inline uint32_t receiver_share(uint32_t d0, uint32_t d1, uint32_t spec) {
  const uint32_t s = sun_share(d0, d1, spec);
  return (s & 0x00ffffffu) ? s : s | 1u;
}

// The share of a vertex made by the engine's screen clipper (F5.5c; the hook is in game/char_light.cpp): it interpolates position,
// diffuse and fog alpha but never writes the specular RGB, so a new vertex keeps what an earlier clip left in the
// buffer (another model's share: dark wedges on unshaded models at the screen edge). The share is rebuilt from the
// clipper's input polygon (screen x, y and specular of each vertex): a copied input vertex keeps its own; a new one
// takes the input share interpolated in screen space over the fan triangle that holds it (the clipper interpolates
// linearly on screen too). Inputs without a share give none; inputs that all carry one keep the mark (>= 1, D211).
// `spec` is the output vertex's current specular: its alpha (vertex fog) is kept.
struct ClipVert {
  float x, y;
  uint32_t spec;
};
inline uint32_t clipped_share(const ClipVert* in, int n, float x, float y, uint32_t spec) {
  const uint32_t alpha = spec & 0xff000000u;
  bool all = n > 0, any = false;
  for (int i = 0; i < n; ++i) {
    const bool s = (in[i].spec & 0x00ffffffu) != 0;
    all = all && s, any = any || s;
    if (in[i].x == x && in[i].y == y) return alpha | (in[i].spec & 0x00ffffffu);
  }
  if (!any) return alpha;
  // Fan triangle (0, i, i + 1) whose smallest barycentric weight is largest: the one holding the point, or the
  // nearest when rounding puts it just outside every triangle.
  double best = -1e30, w[3] = {1, 0, 0};
  int bi = -1;
  for (int i = 1; i + 1 < n; ++i) {
    const ClipVert &a = in[0], &b = in[i], &c = in[i + 1];
    const double d = double(b.x - a.x) * (c.y - a.y) - double(c.x - a.x) * (b.y - a.y);
    if (std::fabs(d) < 1e-9) continue;
    const double wb = (double(x - a.x) * (c.y - a.y) - double(c.x - a.x) * (y - a.y)) / d;
    const double wc = (double(b.x - a.x) * (y - a.y) - double(x - a.x) * (b.y - a.y)) / d;
    const double wa = 1 - wb - wc;
    const double lb = wb < wc ? wb : wc, lo = wa < lb ? wa : lb;
    if (lo > best) best = lo, bi = i, w[0] = wa, w[1] = wb, w[2] = wc;
  }
  uint32_t out = 0;
  if (bi < 0) {  // degenerate polygon: the nearest input vertex
    double dm = 1e30;
    for (int i = 0; i < n; ++i) {
      const double dx = in[i].x - x, dy = in[i].y - y, dd = dx * dx + dy * dy;
      if (dd < dm) dm = dd, out = in[i].spec & 0x00ffffffu;
    }
  } else {
    const uint32_t s[3] = {in[0].spec, in[bi].spec, in[bi + 1].spec};
    for (double& x1 : w) x1 = x1 < 0.0 ? 0.0 : x1 > 1.0 ? 1.0 : x1;
    const double sum = w[0] + w[1] + w[2];
    for (int sh = 0; sh < 24; sh += 8) {
      double v = 0;
      for (int k = 0; k < 3; ++k) v += w[k] * double((s[k] >> sh) & 0xff);
      const double q = sum > 0 ? v / sum : 0;  // 0..255: rounded half up, as lround
      const int f = static_cast<int>(q), c = f + (q - f >= 0.5);
      out |= static_cast<uint32_t>(c < 0 ? 0 : c > 255 ? 255 : c) << sh;
    }
  }
  if (all && !out) out = 1;
  return alpha | out;
}

// The pixel's diffuse channel (0..1) from the lit vertex color (d1), the sun share and the light factor (1 = the
// sun reaches the pixel, 0 = a world surface blocks it): lit gives d1, shade gives d0, between blends linearly (the
// engine's own formula is linear in the visibility below the clip).
inline float char_shade(float diffuse, float share, float lit) {
  const float l = lit < 0 ? 0 : lit > 1 ? 1 : lit;
  const float v = diffuse - share * (1 - l);
  return v < 0 ? 0 : v;
}

// Characters vs props (sun_lighting.md "Characters vs props"): a model with a skeleton of 20 nodes or more and 8
// animations or more is a character; any other model is a prop (chests, dummies, racks carry 2-5 animations).
inline bool is_character(uint32_t nodes, uint32_t anims) { return nodes >= 20 && anims >= 8; }

// Static layer (F5.5, D203): one cascade's state when it was last drawn, and the rule that redraws it: never drawn
// (or dropped), the player more than a quarter of the cascade's half width away from its center across the ground
// (x, z), the light turned by more than half a degree, or the set of props over it changed (hash, made the same way
// around the same center).
struct StaticState {
  bool valid = false;
  float center[3] = {};
  float light[3] = {};
  uint32_t set_hash = 0;
};
enum class Redraw { none, first, moved, light, props };
inline Redraw static_redraw(const StaticState& s, const float player[3], const float light[3], uint32_t set_hash,
                            float half) {
  if (!s.valid) return Redraw::first;
  const float dx = player[0] - s.center[0], dz = player[2] - s.center[2];
  if (dx * dx + dz * dz > (half * 0.25f) * (half * 0.25f)) return Redraw::moved;
  const float d = light[0] * s.light[0] + light[1] * s.light[1] + light[2] * s.light[2];
  if (d < 0.99996192f) return Redraw::light;  // cos(0.5 deg)
  if (set_hash != s.set_hash) return Redraw::props;
  return Redraw::none;
}
// Redraw cross-fade (F5.5e, D294-D295): a redrawn cascade 1 or 2 (cascade 0 switches at once: its redraws show no
// pop, ratio ~1.0) is read together with a copy of its old layer, the old one weighted 1 -> 0 over kStaticFadeMs
// (smoothstep in time); weight 0 = the fade is over. A redraw during a fade replaces the copy (that fade ends at once).
constexpr double kStaticFadeMs = 2000.0;
// Baked-sun maps (F5.5f, D300; shader bfl): a shadow brings the baked light lm down to the map's lightmap floor (its
// ambient, the tone of the baked shade): light x lerp(1, min(1, floor / lm), shadow). Used only when the floor is
// clearly a shade (every channel <= kBakedFloorMax); else the fixed-strength rule stays.
constexpr float kBakedFloorMax = 0.6f;
inline bool baked_floor_usable(const float floor[3]) {
  return floor[0] > 0 && floor[0] <= kBakedFloorMax && floor[1] <= kBakedFloorMax && floor[2] <= kBakedFloorMax;
}
inline float baked_floor_factor(float lm, float floor, float shadow) {
  const float f = lm > 1.0f / 255.0f ? (floor / lm > 1.0f ? 1.0f : floor / lm) : 1.0f;
  const float s = shadow < 0 ? 0 : shadow > 1 ? 1 : shadow;
  return 1.0f + (f - 1.0f) * s;
}
inline bool static_fades(int cascade) { return cascade >= 1; }
inline float static_old_weight(double elapsed_ms) {
  if (!(elapsed_ms > 0)) return 1.0f;
  if (elapsed_ms >= kStaticFadeMs) return 0.0f;
  const double t = elapsed_ms / kStaticFadeMs;
  return static_cast<float>(1.0 - t * t * (3.0 - 2.0 * t));
}
// Order-independent hash of a set of 32-bit keys (object address with its visible bit).
inline uint32_t set_hash_add(uint32_t h, uint32_t key) {
  uint32_t x = key * 0x9e3779b1u;
  x ^= x >> 15;
  x *= 0x85ebca77u;
  x ^= x >> 13;
  return h + x;
}
// Orthographic light matrix (row vectors, p * m): x = (p - c).r / half, y = (p - c).u / half, z = ((p - c).f +
// depth_half) / (2 depth_half), w = 1. r, u, f: unit right, up and travel direction of the light.
inline void ortho_light(const float c[3], const float r[3], const float u[3], const float f[3], float half,
                        float depth_half, float m[16]) {
  for (int i = 0; i < 16; ++i) m[i] = 0;
  const float cr = c[0] * r[0] + c[1] * r[1] + c[2] * r[2], cu = c[0] * u[0] + c[1] * u[1] + c[2] * u[2],
              cf = c[0] * f[0] + c[1] * f[1] + c[2] * f[2];
  for (int i = 0; i < 3; ++i) {
    m[i * 4 + 0] = r[i] / half;
    m[i * 4 + 1] = u[i] / half;
    m[i * 4 + 2] = f[i] / (2 * depth_half);
  }
  m[12] = -cr / half;
  m[13] = -cu / half;
  m[14] = (depth_half - cf) / (2 * depth_half);
  m[15] = 1;
}

// Far characters (F5.6e, D280): the static cascades a character without its own tile is drawn into (bit c). a[c],
// b[c]: its origin across the light relative to cascade c's center (world units); half[c]: the cascade's half width;
// n: usable cascades (finest first); size: cascade texels. A cascade whose square grown by `margin` (the reach of the
// character's shadow) holds the origin gets it; the walk stops at the first cascade that holds it with the margin and
// the shader's 16-texel hand-over band to spare: receivers around it never pick a coarser cascade.
inline uint32_t far_cascades(const float a[], const float b[], const float half[], int n, float margin, int size) {
  uint32_t mask = 0;
  for (int c = 0; c < n; ++c) {
    const float m = std::fabs(a[c]) > std::fabs(b[c]) ? std::fabs(a[c]) : std::fabs(b[c]);
    if (m > half[c] + margin) continue;
    mask |= 1u << c;
    if (m <= half[c] - margin - 16.0f * (2.0f * half[c] / static_cast<float>(size))) break;
  }
  return mask;
}

// Sun by the game clock (F5.6b1, D228, D229, D235) on maps with day and night but no baked sun. The sun rises at
// +X at rise_h, sets at -X at set_h (hours, 24-hour clock) along an arc tilted so it is max_elev_deg high at the
// middle, never overhead; tilt_z (+1 or -1) is the side of Z the arc leans to. World Y is up.
struct SunPath {
  float rise_h = 5.0f, set_h = 18.0f, max_elev_deg = 65.0f, tilt_z = 1.0f;
  // Lowest height used (D238): near the horizon the shadow map stretches into streaks (session 2, 5:21 am).
  float min_elev_deg = 20.0f;
};
// Position along the arc in degrees: 0 at rise, 180 at set; below 0 or above 180 the sun is down.
inline float arc_deg(const SunPath& p, int hour, int minute, int second) {
  const float h = hour + minute / 60.0f + second / 3600.0f;
  const float span = p.set_h - p.rise_h;
  return span > 0 ? (h - p.rise_h) / span * 180.0f : -1.0f;
}
// Step of the arc: the sun moves in steps of step_deg (D229, 0.25 deg by D237), so the prop shadow layer is
// redrawn only when a step changes.
inline float arc_step(float arc, float step_deg = 0.25f) {
  return step_deg > 0 ? std::floor(arc / step_deg) * step_deg : arc;
}
// Unit vector toward the sun at an arc angle (clamped to the horizon: 0..180).
inline void sun_toward(const SunPath& p, float arc, float out[3]) {
  const float a = (arc < 0 ? 0 : arc > 180 ? 180 : arc) * 3.14159265f / 180.0f;
  const float e = p.max_elev_deg * 3.14159265f / 180.0f;
  out[0] = std::cos(a);
  out[1] = std::sin(a) * std::sin(e);
  out[2] = std::sin(a) * std::cos(e) * (p.tilt_z < 0 ? -1.0f : 1.0f);
  // Raise to min_elev_deg keeping the horizontal heading.
  const float lo = std::sin(p.min_elev_deg * 3.14159265f / 180.0f);
  if (out[1] < lo) {
    const float h = std::sqrt(out[0] * out[0] + out[2] * out[2]);
    const float k = h > 0 ? std::sqrt(1 - lo * lo) / h : 0;
    out[0] *= k, out[2] *= k, out[1] = lo;
  }
}
// The engine's sun direction is the light's travel direction (BOOTCAMP straight down = (0, -1, 0)): minus toward.
inline void engine_dir(const float toward[3], float out[3]) {
  out[0] = -toward[0], out[1] = -toward[1], out[2] = -toward[2];
}
// Day weight 0..1 by the game's own day/night blend (cshell 0x100a7240): 1 from 6 to 16 h, 0 before 5 and after
// 18 h, linear by minutes during 5 and 17 h. The sun's color is scaled by it (night = 0, D235).
inline float day_weight(int hour, int minute) { return shadow_strength(hour, minute, 1.0f, 0.0f); }

// Moon (F5.6b2b, D251, D256): the sun's arc 12 hours later (high at midnight), in only while the sun is fully down,
// so the light never has two directions: 0 until 18 h, rising by minutes during 18 h, 1 from 19 to 3 h, falling by
// minutes during 4 h, 0 from 5 h (the sun's own fade, day_weight, is during 5 and 17 h).
inline float moon_weight(int hour, int minute) {
  const float t = (minute < 0 ? 0 : minute > 59 ? 59 : minute) / 60.0f;
  if (hour == 18) return t;
  if (hour == 4) return 1.0f - t;
  return hour >= 19 || hour <= 3 ? 1.0f : 0.0f;
}
// Moon arc position (degrees, as arc_deg): the clock moved by 12 hours.
inline float moon_arc_deg(const SunPath& p, int hour, int minute, int second) {
  return arc_deg(p, (hour + 12) % 24, minute, second);
}

// Fixed sun (F5.6z, D272, D276-D278) on maps with day and night but no baked sun. az_deg: heading from +Z (the
// skybox "N" face) toward +X ("E"); elev_deg: height above the horizon, clamped to lo..hi (D278: short shadows).
// out = unit vector toward the sun (world Y up).
inline void fixed_toward(float az_deg, float elev_deg, float lo, float hi, float out[3]) {
  const float e = (elev_deg < lo ? lo : elev_deg > hi ? hi : elev_deg) * 3.14159265f / 180.0f;
  const float a = az_deg * 3.14159265f / 180.0f;
  out[0] = std::cos(e) * std::sin(a);
  out[1] = std::sin(e);
  out[2] = std::cos(e) * std::cos(a);
}
// Light weight of the fixed sun (D276): 1 by day, `night` (0.75) at night, blended as the game blends its light
// scale (during 5 and 17 h). The sun color and its shadows are scaled by it; the direction never changes.
inline float fixed_weight(int hour, int minute, float night) { return shadow_strength(hour, minute, 1.0f, night); }
// One world's fixed sun: the world file name without folder or extension (case ignored), heading and height.
struct FixedSun {
  const char* world;
  float az_deg, elev_deg;
};
// The entry for a world path as the game names it ("worlds\Isleofashes", any case; a ".dat" end is ignored), else
// `fallback`.
inline FixedSun find_fixed(const FixedSun* table, int n, const char* path, FixedSun fallback) {
  if (!path) return fallback;
  const char* base = path;
  for (const char* p = path; *p; ++p)
    if (*p == '\\' || *p == '/') base = p + 1;
  size_t len = 0;
  while (base[len] && base[len] != '.') ++len;
  for (int i = 0; i < n; ++i) {
    const char* w = table[i].world;
    size_t k = 0;
    while (k < len && w[k]) {
      char a = base[k], b = w[k];
      if (a >= 'a' && a <= 'z') a = static_cast<char>(a - 32);
      if (b >= 'a' && b <= 'z') b = static_cast<char>(b - 32);
      if (a != b) break;
      ++k;
    }
    if (k == len && !w[k]) return table[i];
  }
  return fallback;
}

// Sun visibility of a world pixel by its flat (geometric) normal (D248): a face turned away from the sun gets none,
// whatever its smooth normal says (the shader's shadow_eval sets the world-blocking term to 1 there). Faces within
// kFacingBand of edge-on fade in (D292: a wall under a vertical sun has N.L ~0 and its screen-derivative normal flips
// sign pixel by pixel, a lit/shade speckle).
constexpr float kFacingBand = 0.05f;
inline float facing_vis(float flat_ndl, float vis) {
  if (flat_ndl <= 0.0f) return 0.0f;
  const float f = flat_ndl / kFacingBand;
  return f >= 1.0f ? vis : vis * f;
}

// Per-pixel sun on world surfaces of clock-sun maps (F5.6b2, D230, D241, D242). By day the baked light (and the
// characters' light grid ambient) is scaled by day_ambient: 1 at night, k_day at full day, linear in the day weight.
inline float day_ambient(float day_w, float k_day) { return 1.0f - (1.0f - k_day) * day_w; }
// One channel (0..1) of a world surface's light: baked light x ambient scale + sun color x N.L x visibility (1 = the
// sun reaches the pixel; 0 = a character, prop or world surface blocks it); faces turned away get no sun; clipped at
// white (D242). The shader (ddraw11 device_hlsl.h, world_sun) does the same per pixel.
inline float world_light(float baked, float sun, float ndl, float vis, float amb) {
  const float v = baked * amb + sun * (ndl > 0 ? ndl : 0.0f) * vis;
  return v > 1.0f ? 1.0f : v;
}
// Day/night blend of the receiver (F5.6b2): by day the sun term (world_light), at night the F5.6b1 multiply by the
// shadow strength (moon later, D240); linear in the day weight so dawn and dusk have no jump.
inline float world_pixel(float baked, float sun, float ndl, float vis, float amb, float day_w, float night_strength,
                         float shadow) {
  const float night = baked * (1.0f - night_strength * shadow);
  return night + (world_light(baked, sun, ndl, vis, amb) - night) * day_w;
}

// World sun form of a receiver draw (F5.5d): only a lightmap bound in stage 0 is the light pass (the sun adds to the
// light, the texture multiplies it in a later pass). A textured draw with its lightmap in stage 1 (STURMFORD world,
// census f55d_ad_census: DXT1 x A1R5G5B5 64x64, one pass) takes the sun under its stage-0 texture: as a light pass
// the sun was added over texture x lightmap and washed the lit hills to the sun color.
inline bool sun_light_pass(bool stage0_soft, bool stage1_soft) {
  (void)stage1_soft;
  return stage0_soft;
}
// One-pass receiver: texture t times (baked light x ambient + sun); equal to the light pass followed by the texture.
inline float one_pass_lit(float t, float light, float sun, float amb) { return t * light * amb + t * sun; }

// Smooth move from one step's direction to the next (D229): over blend_ms of real time after the step changed.
struct SunStepper {
  float from[3] = {0, -1, 0}, to[3] = {0, -1, 0};
  double start_ms = -1e30;
  bool have = false;
};
// Feeds the current step's direction (unit) at now_ms; out = the direction to use (unit).
inline void stepper_update(SunStepper& s, const float target[3], double now_ms, double blend_ms, float out[3]) {
  if (!s.have) {
    for (int i = 0; i < 3; ++i) s.from[i] = s.to[i] = target[i];
    s.have = true;
  } else if (target[0] != s.to[0] || target[1] != s.to[1] || target[2] != s.to[2]) {
    float cur[3];
    stepper_update(s, s.to, now_ms, blend_ms, cur);  // where the last blend stands now
    for (int i = 0; i < 3; ++i) s.from[i] = cur[i], s.to[i] = target[i];
    s.start_ms = now_ms;
  }
  const double t = blend_ms > 0 ? (now_ms - s.start_ms) / blend_ms : 1.0;
  const float k = static_cast<float>(t < 0 ? 0 : t > 1 ? 1 : t);
  float v[3], n2 = 0;
  for (int i = 0; i < 3; ++i) v[i] = s.from[i] + (s.to[i] - s.from[i]) * k, n2 += v[i] * v[i];
  const float n = n2 > 0 ? std::sqrt(n2) : 1.0f;
  for (int i = 0; i < 3; ++i) out[i] = v[i] / n;
}

}  // namespace core::sun_rule
