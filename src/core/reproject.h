#pragma once

#include <cmath>

namespace core::reproject {

// Screen <-> world for pre-transformed (XYZRHW) vertices made by a CPU transform that uses the same row-vector
// VIEW and PROJECTION matrices the client hands to SetTransform (D3D convention: clip = world * VIEW * PROJ,
// screen = viewport center + ndc * half size, y down; rhw = 1 / view z, as some clients write it whose PROJ is
// scaled by 1 / far, not 1 / clip w; docs/research/effects.md). PROJ must be a perspective whose w is a multiple of view z (P14 = P24 = P44 = 0, P34 != 0); its x/y may be off-center (P31, P32).
// Matrices are 16 values in row order (_11, _12, ..., _44).
struct Camera {
  double inv_view[16];  // view space -> world
  double view[16];
  double p11, p22, p31, p32, p33, p34, p43;  // projection terms used
  double cx, cy, hw, hh;                     // viewport center and half size (pixels)
  bool ok;
};

inline bool invert_affine(const double* m, double* out) {
  // Rows 0-2 hold the 3x3 part (column 3 = 0), row 3 the translation.
  const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
  const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
  const double det = a * A + b * B + c * C;
  if (std::fabs(det) < 1e-12 || m[3] != 0 || m[7] != 0 || m[11] != 0 || m[15] != 1) return false;
  const double r = 1.0 / det;
  double n[9] = {A * r, -(b * i - c * h) * r, (b * f - c * e) * r,
                 B * r, (a * i - c * g) * r,  -(a * f - c * d) * r,
                 C * r, -(a * h - b * g) * r, (a * e - b * d) * r};
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) out[row * 4 + col] = n[row * 3 + col];
    out[row * 4 + 3] = 0;
  }
  // translation' = -t * M^-1
  for (int col = 0; col < 3; ++col)
    out[12 + col] = -(m[12] * n[col] + m[13] * n[3 + col] + m[14] * n[6 + col]);
  out[15] = 1;
  return true;
}

template <typename F>
inline Camera make(const F* view, const F* proj, double vp_x, double vp_y, double vp_w, double vp_h) {
  Camera c = {};
  for (int k = 0; k < 16; ++k) c.view[k] = static_cast<double>(view[k]);
  c.p11 = proj[0], c.p22 = proj[5], c.p31 = proj[8], c.p32 = proj[9], c.p33 = proj[10], c.p34 = proj[11],
  c.p43 = proj[14];
  c.cx = vp_x + vp_w * 0.5, c.cy = vp_y + vp_h * 0.5, c.hw = vp_w * 0.5, c.hh = vp_h * 0.5;
  const bool persp = proj[3] == 0 && proj[7] == 0 && proj[15] == 0 && c.p34 != 0 && c.p11 != 0 && c.p22 != 0;
  c.ok = persp && vp_w > 0 && vp_h > 0 && invert_affine(c.view, c.inv_view);
  return c;
}

// View-space position of a screen point (pixels, viewport space as the vertex gives it) with its rhw.
inline void to_view(const Camera& c, double x, double y, double rhw, double* v) {
  const double zv = 1.0 / rhw;
  const double w = zv * c.p34;  // clip w
  const double nx = (x - c.cx) / c.hw, ny = -(y - c.cy) / c.hh;
  v[2] = zv;
  v[0] = (nx * w - zv * c.p31) / c.p11;
  v[1] = (ny * w - zv * c.p32) / c.p22;
}

inline void to_world(const Camera& c, double x, double y, double rhw, double* out) {
  double v[3];
  to_view(c, x, y, rhw, v);
  const double* m = c.inv_view;
  for (int k = 0; k < 3; ++k) out[k] = v[0] * m[k] + v[1] * m[4 + k] + v[2] * m[8 + k] + m[12 + k];
}

// World -> screen x, y, z (depth as PROJ gives it) and rhw. False behind the camera.
inline bool to_screen(const Camera& c, const double* p, double* x, double* y, double* z, double* rhw) {
  const double* m = c.view;
  double v[3];
  for (int k = 0; k < 3; ++k) v[k] = p[0] * m[k] + p[1] * m[4 + k] + p[2] * m[8 + k] + m[12 + k];
  const double w = v[2] * c.p34;
  if (!(w > 0)) return false;
  const double cx = v[0] * c.p11 + v[2] * c.p31, cy = v[1] * c.p22 + v[2] * c.p32, cz = v[2] * c.p33 + c.p43;
  *x = c.cx + cx / w * c.hw;
  *y = c.cy - cy / w * c.hh;
  *z = cz / w;
  *rhw = 1.0 / v[2];
  return true;
}

// Terms for a shader that rebuilds view space from ndc and view z = 1 / rhw:
// view x = zv * (ndc x * P34 - P31) / P11, view y = zv * (ndc y * P34 - P32) / P22.
inline double kx(const Camera& c) { return c.p34 / c.p11; }
inline double ky(const Camera& c) { return c.p34 / c.p22; }

}  // namespace core::reproject
