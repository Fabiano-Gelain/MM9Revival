#pragma once

#include <cmath>

namespace core::projection {

// For a renderer that builds its projection from separate horizontal/vertical field-of-view angles
// (tan(fov/2) per axis) and maps it to a viewport of w x h pixels: pixels per unit of view-plane
// distance on each axis.
inline double pixels_per_unit_x(double fov_x_rad, double w) { return (w * 0.5) / std::tan(fov_x_rad * 0.5); }
inline double pixels_per_unit_y(double fov_y_rad, double h) { return (h * 0.5) / std::tan(fov_y_rad * 0.5); }

// Vertical stretch of the image: 1 = square pixels in world space, > 1 = objects look taller than they are.
inline double vertical_stretch(double fov_x_rad, double fov_y_rad, double w, double h) {
  return pixels_per_unit_y(fov_y_rad, h) / pixels_per_unit_x(fov_x_rad, w);
}

// Horizontal FOV that keeps a vertical FOV with square pixels at aspect w/h ("Hor+").
inline double hor_plus_fov_x(double fov_y_rad, double w, double h) {
  return 2.0 * std::atan(std::tan(fov_y_rad * 0.5) * (w / h));
}

// Width of a logical screen of height h with a monitor's aspect (rounded); never below base_w (a 4:3 or
// taller monitor keeps base_w).
inline int wide_width(int mon_w, int mon_h, int h, int base_w) {
  if (mon_w <= 0 || mon_h <= 0 || h <= 0) return base_w;
  const int w = static_cast<int>(std::lround(static_cast<double>(h) * mon_w / mon_h));
  return w > base_w ? w : base_w;
}

// A game that sets fovY = fovX * h / w (linear in degrees, not tan-based) and animates a wobble d as
// (fovX + d, fovY - d), whose bound shrinks as 1/w, run on a screen of w x h. Returns the pair it would
// have shown on its stock screen (aspect stock_aspect = w/h, e.g. 4/3), re-projected Hor+ on w x h with square
// pixels: vertical = the stock vertical (tan scaled by `scale`), horizontal from it, the wobble's relative
// change of each axis (tan ratio) kept, its amplitude restored to stock. ok = false when the input does not
// fit that rule (left as is).
struct FovPair {
  double x, y;
  bool ok;
};
inline FovPair hor_plus_from_linear(double fx, double fy, double w, double h, double stock_aspect, double scale) {
  FovPair out = {fx, fy, false};
  if (w <= 0 || h <= 0 || stock_aspect <= 0 || scale <= 0) return out;
  const double r = h / w;
  const double fx0 = (fx + fy) / (1.0 + r);  // base horizontal FOV
  const double d = fx - fx0;                 // wobble
  if (fx0 < 0.1 || fx0 > 3.0 || std::fabs(d) > 0.25) return out;
  const double rs = 1.0 / stock_aspect;
  const double ds = d * (w / h) / stock_aspect;  // stock amplitude
  const double fx_s = fx0 + ds, fy_b = fx0 * rs, fy_s = fy_b - ds;
  if (fy_b <= 0.01 || fy_s <= 0.01 || fx_s >= 3.1) return out;
  const double kx = std::tan(fx_s * 0.5) / std::tan(fx0 * 0.5);
  const double ky = std::tan(fy_s * 0.5) / std::tan(fy_b * 0.5);
  const double ty = std::tan(fy_b * 0.5) * scale;
  out.y = 2.0 * std::atan(ty * ky);
  out.x = 2.0 * std::atan(ty * (w / h) * kx);
  out.ok = out.x > 0.01 && out.x < 3.1 && out.y > 0.01 && out.y < 3.1;
  if (!out.ok) out.x = fx, out.y = fy;
  return out;
}

// A camera rect l,t,r,b on a screen_w x screen_h screen that spans the whole width (full screen or a letterbox
// band with bars above/below): the aspect the same band had on the stock stock_w-wide screen (stock_w / height),
// for hor_plus_from_linear. 0 for any other rect (part of the screen: left as the game set it).
inline double band_stock_aspect(int l, int t, int r, int b, int screen_w, int screen_h, int stock_w) {
  if (l != 0 || r != screen_w || t < 0 || b > screen_h || b - t <= 0 || stock_w <= 0) return 0.0;
  return static_cast<double>(stock_w) / (b - t);
}

// A rect {x, y, w, h} the game keeps for its stock stock_w-wide screen: one that spans that whole width (x 0,
// w stock_w) is widened to wide_w. False (untouched) for any other rect.
inline bool widen_full_width_rect(int* xywh, int stock_w, int wide_w) {
  if (!xywh || xywh[0] != 0 || xywh[2] != stock_w || wide_w <= stock_w) return false;
  xywh[2] = wide_w;
  return true;
}

constexpr double kPi = 3.14159265358979323846;
inline double deg(double rad) { return rad * 180.0 / kPi; }
inline double rad(double deg) { return deg * kPi / 180.0; }

}  // namespace core::projection
