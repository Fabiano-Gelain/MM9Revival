#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "core/reproject.h"
#include "core/sun_rule.h"

// Water reflection (F5.7b1, F5.5ib3d): screen-space reflection on flat water (normal +Y) with the game image and
// Z buffer copied at the first water draw of a frame. The pixel shader (ddraw11 kPsHlsl, WATER) does the same steps;
// this header is the reference the unit tests check.
namespace core::water_reflect {

// Screen z of a world draw is affine in rhw: z = P33/P34 + P43/P34 * rhw (docs/research/effects.md, F5.7b1).
inline double rhw_from_z(const reproject::Camera& c, double z) { return (z - c.p33 / c.p34) * c.p34 / c.p43; }

// Schlick Fresnel term; cos_view = cosine between the water normal (+Y) and the direction to the eye.
inline double fresnel(double cos_view, double f0) {
  const double k = 1.0 - (cos_view < 0 ? 0 : (cos_view > 1 ? 1 : cos_view));
  return f0 + (1.0 - f0) * k * k * k * k * k;
}

// Any water art (F5.7b2c): a texture under "sprites\water\" (animated .spr) or "spritetextures\water\" (.dtx
// frames). Such polygons never block the sun: ISLEOFASHES 'BlueWater0' is a hidden solid lightmapped box of
// Ocean4_00002.dtx (y -448..-64) around the whole seabed, and as a blocker it put the seabed in shade.
inline bool water_art(const char* texture) {
  std::string low;
  for (const char* p = texture; p && *p; ++p) low += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
  return low.find("sprites\\water\\") != std::string::npos || low.find("spritetextures\\water\\") != std::string::npos;
}

// A water surface to treat as water: the animated sprite, or one still frame of it (.dtx) on a translucent surface (file
// flag 0x8). A map can hold both side by side in one sea; still frames on opaque surfaces are the walls of water volumes.
inline bool water_surface(const char* texture, uint32_t flags) {
  if (!water_art(texture)) return false;
  std::string low;
  for (const char* p = texture; *p; ++p) low += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
  return low.find("spritetextures\\water\\") == std::string::npos || (flags & 0x8) != 0;
}

// Reflection strength by the water texture name (D308): an "ocean" texture gets the ocean value, any other water the
// other value.
inline float strength_for(const char* texture, float ocean, float other) {
  if (!texture) return other;
  char low[160] = {};
  for (size_t i = 0; texture[i] && i + 1 < sizeof low; ++i)
    low[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(texture[i])));
  return std::strstr(low, "ocean") ? ocean : other;
}

// See-through by the water crossed (F5.7b2a, D312, D317). The view enters the water at the surface point (view
// distance surf_dist, view-space z zs) and meets the bottom the Z buffer holds at view z zb (the water writes no Z):
// along the same ray the water crossed is surf_dist x (zb - zs) / zs. No bottom behind the surface: 0 (caller treats
// a clear Z as no bottom, path = infinity).
inline double path_through(double surf_dist, double zs, double zb) {
  if (!(zs > 0) || !(zb > zs)) return 0;
  return surf_dist * (zb - zs) / zs;
}

// Share of the bottom seen through the water: clear at no water crossed, falling (quadratic) to 0 at depth and
// beyond; the alpha the water is drawn with is 1 - this (opaque where the view crosses much water: the horizon).
inline double see_through(double path, double clear, double depth) {
  if (!(depth > 0) || !(clear > 0)) return 0;
  const double r = path / depth;
  const double u = 1.0 - (r < 0 ? 0 : (r > 1 ? 1 : r));
  return clear * u * u;
}

// Ini key of a water texture (D320): its file name without folder and extension, lower case
// ("Sprites\\Water\\Ocean4.spr" -> "ocean4"), a still frame has the key of its sprite ("Ocean4_00013.dtx" -> "ocean4");
// empty when there is none.
inline std::string texture_key(const char* texture) {
  std::string out;
  if (!texture) return out;
  const char* b = texture;
  for (const char* p = texture; *p; ++p)
    if (*p == '\\' || *p == '/') b = p + 1;
  for (const char* p = b; *p && *p != '.'; ++p) out += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
  const size_t us = out.rfind('_');
  if (us != std::string::npos && us > 0 && out.size() - us > 4 && out.find_first_not_of("0123456789", us + 1) == std::string::npos)
    out.resize(us);
  return out;
}

// Built-in see-through share by world and texture key (texture_key of each; D324-D326): the Island ocean
// (isleofashes, ocean4) 0.85 (D343: more see-through under the planar reflection; was 0.55, D326); else the
// ocean/other defaults.
inline float clear_default(const std::string& world, const std::string& key, float ocean, float other) {
  if (world == "isleofashes" && key == "ocean4") return 0.85f;
  return key.find("ocean") != std::string::npos ? ocean : other;
}

// Built-in ocean color gain in percent (F5.7b2c, D364): oceans `ocean` percent (user chose 200), the bootcamp moat
// (bootcamp, ocean4: already "too clear", D324) and every other water 100 (as the game draws it), sewer slime 150.
inline int bright_default(const std::string& world, const std::string& key, int ocean) {
  if (world == "bootcamp") return 100;
  if (key == "slime") return 150;  // dark sewers (F5.7g, D450)
  return key.find("ocean") != std::string::npos ? ocean : 100;
}

// Adds [lo, hi] to a list of (low, high) pairs, joined with every pair it touches (opaque water heights, F5.7b2b).
inline void add_range(std::vector<float>* r, float lo, float hi) {
  for (size_t i = 0; i + 1 < r->size();) {
    if ((*r)[i] <= hi && (*r)[i + 1] >= lo) {
      lo = (std::min)(lo, (*r)[i]), hi = (std::max)(hi, (*r)[i + 1]);
      r->erase(r->begin() + static_cast<std::ptrdiff_t>(i), r->begin() + static_cast<std::ptrdiff_t>(i) + 2);
    } else {
      i += 2;
    }
  }
  r->push_back(lo), r->push_back(hi);
}

// Under-water lift (F5.7b2c, D359, D360): a bottom seen through the water (b, 0..1) is lifted only when dark: weight
// w = strength x (1 - luminance / limit), clamped 0..1; the lift adds w x (b x kLiftGain + the water's hue x kLiftTint)
// (hue = water color / its largest channel: bluish under the ocean). A bottom at or above the limit is unchanged.
constexpr double kLiftGain = 1.0, kLiftTint = 0.12;
inline void lift_bottom(const double b[3], const double water[3], double strength, double limit, double out[3]) {
  const double lum = 0.299 * b[0] + 0.587 * b[1] + 0.114 * b[2];
  double w = limit > 0 ? strength * (1.0 - lum / limit) : 0;
  w = w < 0 ? 0 : (w > 1 ? 1 : w);
  const double m = (std::max)((std::max)(water[0], water[1]), (std::max)(water[2], 1e-3));
  for (int k = 0; k < 3; ++k) {
    const double v = b[k] + w * (b[k] * kLiftGain + water[k] / m * kLiftTint);
    out[k] = v > 1 ? 1 : v;
  }
}

// Fogged bottom (user, Drangheim in fog): the game draws its water without fog (FOGENABLE 0) while the bottom seen
// through it got the stock distance fog, so shallow edges showed a whitish band. The bottom is unfogged: f = (end -
// dist) / (end - start) clamped 0..1 is the share of its own color the fog left, b = (fogged - (1 - f) x fog) / f
// clamped 0..1 (f floored at kUnfogLow). Returns how much of the see-through is kept: 0 where the bottom is nearly all
// fog (f <= kUnfogLow; the water keeps the game's alpha there), 1 from f >= kUnfogHigh, smoothstep between.
constexpr double kUnfogLow = 0.05, kUnfogHigh = 0.35;
inline double unfog_bottom(const double b[3], const double fog[3], double dist, double start, double end,
                           double out[3]) {
  double f = end > start ? (end - dist) / (end - start) : 1.0;
  f = f < 0 ? 0 : (f > 1 ? 1 : f);
  const double d = f > kUnfogLow ? f : kUnfogLow;
  for (int k = 0; k < 3; ++k) {
    const double v = (b[k] - (1.0 - f) * fog[k]) / d;
    out[k] = v < 0 ? 0 : (v > 1 ? 1 : v);
  }
  double t = (f - kUnfogLow) / (kUnfogHigh - kUnfogLow);
  t = t < 0 ? 0 : (t > 1 ? 1 : t);
  return t * t * (3 - 2 * t);
}

// Shore fade (D380): the water (color, reflection, highlight) fades out where it is shallow, so its edge blends into
// the terrain: alpha x smoothstep(0, width, depth below the surface of the bottom seen at the pixel); width <= 0 = off.
inline double shore_fade(double depth, double width) {
  if (!(width > 0)) return 1.0;
  double t = depth / width;
  t = t < 0 ? 0 : (t > 1 ? 1 : t);
  return t * t * (3 - 2 * t);
}

// Alpha the water is drawn with (D319): never more opaque than the game draws it.
inline double clear_alpha(double game_alpha, double see) {
  const double a = 1.0 - see;
  return a < game_alpha ? a : game_alpha;
}

// Screen-space reflection, second version (F5.5ib3d; the pixel shader's ssr_march does the same steps). The mirrored ray
// is a straight line on the screen and 1 / view z is linear along it, so it is walked on the screen from the water pixel
// to where it leaves the viewport: no step is wasted off the screen, and the step length does not depend on distance.
// A hit: the scene surface lies between the ray's depths at two neighbour steps, or in front of them by less than
// max(kThickMin, kThickZ x depth); then the crossing is refined.
constexpr int kSteps = 64;
constexpr double kNearShare = 0.3;  // step i ends at u x (kNearShare + (1 - kNearShare) x u), u = i / kSteps: denser near the water
constexpr double kThickMin = 24.0, kThickZ = 0.03;
constexpr double kRayLen = 200000.0, kRayNear = 4.0;  // ray length; nearest view z it may reach (world units)
constexpr int kRefine = 6;
constexpr double kEdgeFade = 24.0;  // logical pixels at the border over which a hit fades into the fallback

struct Hit {
  bool hit = false;   // the ray met the scene
  bool sky = false;   // no hit; the ray ends on the screen at a pixel of the sky (Z buffer clear)
  bool edge = false;  // the ray leaves the screen over a pixel of the scene (what it would meet is likely more of it)
  double x = 0, y = 0;    // hit or sky: screen point to sample (logical pixels)
  double ex = 0, ey = 0;  // where the ray leaves the screen (or ends)
  double conf = 0;        // share of the sampled point; the rest is the fallback (edge color, else sky image)
};

// depth(x, y) gives the Z buffer value at a logical pixel (1 = clear / sky); w, h the logical screen size.
template <typename Depth>
Hit march(const reproject::Camera& c, const double eye[3], const double p[3], Depth depth, double w, double h) {
  Hit out;
  double d[3] = {p[0] - eye[0], p[1] - eye[1], p[2] - eye[2]};
  const double len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (!(len > 0)) return out;
  for (double& k : d) k /= len;
  d[1] = -d[1];  // mirror on the plane (normal +Y)
  double x0, y0, x1, y1, z, k0, k1;
  if (!reproject::to_screen(c, p, &x0, &y0, &z, &k0)) return out;
  const double dvz = d[0] * c.view[2] + d[1] * c.view[6] + d[2] * c.view[10];
  double T = kRayLen;
  if (dvz < 0) T = (std::min)(T, (std::max)(1.0 / k0 - kRayNear, 0.0) / -dvz);
  const double q[3] = {p[0] + d[0] * T, p[1] + d[1] * T, p[2] + d[2] * T};
  if (!(T > 0) || !reproject::to_screen(c, q, &x1, &y1, &z, &k1)) return out;
  double te = 1;  // share of the line inside the screen
  const double dx = x1 - x0, dy = y1 - y0;
  if (dx > 0) te = (std::min)(te, (w - 0.5 - x0) / dx);
  if (dx < 0) te = (std::min)(te, (0.5 - x0) / dx);
  if (dy > 0) te = (std::min)(te, (h - 0.5 - y0) / dy);
  if (dy < 0) te = (std::min)(te, (0.5 - y0) / dy);
  if (!(te > 0)) return out;
  auto ray_z = [&](double t) { return 1.0 / (k0 + (k1 - k0) * t); };
  auto scene_z = [&](double t, bool* clear) {
    const double s = depth(x0 + dx * t, y0 + dy * t);
    *clear = s >= 1.0;
    return *clear ? 1e30 : 1.0 / rhw_from_z(c, s);
  };
  auto conf = [&](double x, double y) {
    const double a = (std::min)((std::min)(x, w - x), (std::min)(y, h - y)) / kEdgeFade;
    return a < 0 ? 0.0 : (a > 1 ? 1.0 : a);
  };
  bool clear = false;
  scene_z(te, &clear);
  out.edge = te < 1 && !clear;
  out.ex = x0 + dx * te, out.ey = y0 + dy * te;
  double lo = 0, pz = 1.0 / k0;
  for (int i = 1; i <= kSteps; ++i) {
    const double u = double(i) / kSteps, t = te * u * (kNearShare + (1 - kNearShare) * u);
    const double rz = ray_z(t), sz = scene_z(t, &clear);
    if (!clear && sz < rz && sz > (std::min)(pz, rz) - (std::max)(kThickMin, kThickZ * rz)) {
      double a = lo, b = t;
      for (int r = 0; r < kRefine; ++r) {
        const double m = 0.5 * (a + b);
        bool mc = false;
        const double ms = scene_z(m, &mc);
        if (!mc && ms < ray_z(m)) b = m;
        else a = m;
      }
      out.hit = true, out.x = x0 + dx * b, out.y = y0 + dy * b, out.conf = conf(out.x, out.y);
      return out;
    }
    lo = t, pz = rz;
  }
  if (te >= 1 && clear) out.sky = true, out.x = x1, out.y = y1, out.conf = conf(x1, y1);
  return out;
}

// Planar reflection camera (F5.7d1, D310, D328; OpenMW mirrors its view the same way, effects.md): the mirror of the
// eye in the water plane y = h is at (x, 2h - y, z). The engine takes only proper rotations (quaternion x, y, z, w;
// local x right, y up, z forward), so the mirror camera keeps the true mirror's right and forward axes mirrored and
// its up axis turned back up: R' = M R M with M = diag(1, -1, 1), which is the quaternion (-x, y, -z, w) (same yaw,
// pitch and roll negated). Its image is the true mirror image flipped top to bottom about the projection centre: a
// water pixel at screen (sx, sy) reads the mirror image at (sx, 2 cy - sy).
inline void mirror_pos(const float p[3], float h, float out[3]) { out[0] = p[0], out[1] = 2.0f * h - p[1], out[2] = p[2]; }
inline void mirror_quat(const float q[4], float out[4]) { out[0] = -q[0], out[1] = q[1], out[2] = -q[2], out[3] = q[3]; }
// v rotated by the unit quaternion q (x, y, z, w).
inline void quat_rotate(const float q[4], const double v[3], double out[3]) {
  const double x = q[0], y = q[1], z = q[2], w = q[3];
  const double tx = 2 * (y * v[2] - z * v[1]), ty = 2 * (z * v[0] - x * v[2]), tz = 2 * (x * v[1] - y * v[0]);
  out[0] = v[0] + w * tx + (y * tz - z * ty);
  out[1] = v[1] + w * ty + (z * tx - x * tz);
  out[2] = v[2] + w * tz + (x * ty - y * tx);
}
// Screen point of world point p for a camera at c with rotation q, focal lengths fx, fy (pixels) and centre cx, cy
// (y down); false behind the camera.
inline bool cam_project(const float c[3], const float q[4], double fx, double fy, double cx, double cy, const double p[3],
                        double* sx, double* sy) {
  const float qi[4] = {-q[0], -q[1], -q[2], q[3]};
  const double d[3] = {p[0] - c[0], p[1] - c[1], p[2] - c[2]};
  double v[3];
  quat_rotate(qi, d, v);
  if (!(v[2] > 1e-9)) return false;
  *sx = cx + fx * v[0] / v[2];
  *sy = cy - fy * v[1] / v[2];
  return true;
}

// Planar reflection on the water (F5.7d2, D328, D329): the mirror image covers the game scene rect (x0, y0, x1, y1,
// logical pixels) flipped top to bottom (mirror_quat): a water pixel at (sx, sy) reads it at
// u = (sx - x0) / (x1 - x0), v = 1 - (sy - y0) / (y1 - y0).
inline void mirror_uv(double sx, double sy, const double box[4], double* u, double* v) {
  *u = (sx - box[0]) / (box[2] - box[0]);
  *v = 1.0 - (sy - box[1]) / (box[3] - box[1]);
}

// Mix of the reflection into a blended water draw: the water (color c, alpha a: the see-through) is drawn over the
// bottom with src-alpha blending; the screen must become f x refl + (1 - f) x (a x c + (1 - a) x bottom), with
// f = strength x Fresnel. So the water is drawn with alpha a' = 1 - (1 - a)(1 - f) and color
// (f x refl + (1 - f) x a x c) / a' (a' = 0: c, nothing shows of it).
inline void planar_mix(const double c[3], double a, const double refl[3], double f, double out[3], double* out_a) {
  f = f < 0 ? 0 : (f > 1 ? 1 : f);
  const double a2 = 1.0 - (1.0 - a) * (1.0 - f);
  *out_a = a2;
  for (int i = 0; i < 3; ++i) out[i] = a2 > 1e-6 ? (f * refl[i] + (1.0 - f) * a * c[i]) / a2 : c[i];
}

// Mirror image fits a water draw (D337, D342): drawn this frame, for a plane within kMirrorPlaneTol of the draw's
// plane (sloped water, e.g. the BEETHOVEN sewer, 40..96, uses the nearest mirror: a small shift at grazing view), at
// the draw's viewport size. Planes closer than kPlaneMerge count as one when the mirror plane is chosen.
constexpr double kMirrorPlaneTol = 32.0;
constexpr double kPlaneMerge = 8.0;
inline bool mirror_fits(double mirror_plane, double water_plane, int mlw, int mlh, int vw, int vh) {
  const double d = mirror_plane - water_plane;
  return mlw == vw && mlh == vh && d <= kMirrorPlaneTol && d >= -kMirrorPlaneTol;
}

// Screen area of one triangle (pre-transformed x, y in viewport pixels), for the mirror plane weight (F5.7e).
inline double tri_area(double ax, double ay, double bx, double by, double cx, double cy) {
  const double a = 0.5 * ((bx - ax) * (cy - ay) - (cx - ax) * (by - ay));
  return a < 0 ? -a : a;
}

// Mirror plane of a frame (D337, D342, D365): of the water planes seen (y, screen pixels of their water draws), the
// one with the most pixels among those under the eye (y < eye_y - 1: a mirror above the eye shows nothing); false
// when none is. Pixels, not triangles: one big 2-triangle surface in front must win over a small far fountain of
// many triangles (save Water, F5.7e).
inline bool choose_plane(const float* y, const unsigned long long* tris, int n, float eye_y, float* out) {
  int best = -1;
  for (int i = 0; i < n; ++i)
    if (y[i] < eye_y - 1.0f && (best < 0 || tris[i] > tris[best])) best = i;
  if (best < 0) return false;
  *out = y[best];
  return true;
}

// Is the mirror pass worth drawing (F5.5g)? The GPU counts the water pixels that pass the Z test; the count arrives a
// few frames late. Off only after kMirrorIdle frames in a row with a fresh count under min_px (water behind hills);
// back on at the first count that reaches it. No fresh count = draw: a missing answer never drops a reflection.
constexpr int kMirrorIdle = 30;
constexpr unsigned long long kVisFresh = 8;  // frames a count stays valid
struct MirrorGate {
  int idle = 0;
  bool step(bool known, double px, double min_px) {
    if (!known || px >= min_px) idle = 0;
    else if (idle < kMirrorIdle) ++idle;
    return idle < kMirrorIdle;
  }
};

// Characters in the mirror (F5.7d2b, D331, D344): the renderer's per-model draw is skipped only inside the mirror pass,
// only with the characters switched off, and only for a character model (sun_rule class: nodes >= 20, animations >= 8).
inline bool skip_in_mirror(bool in_pass, bool chars_on, uint32_t nodes, uint32_t anims) {
  return in_pass && !chars_on && sun_rule::is_character(nodes, anims);
}

}  // namespace core::water_reflect
