// Fixed triangles for clipped polygons lit per vertex (F5.6g, D349). A client that clips a polygon against the view
// on the CPU and draws the result as a fan spreads the corner colors over other triangles each time the clip changes
// the first vertex: the tone of the surface changes as the camera moves. refan() cuts the clipped polygon along the
// diagonals the whole polygon's own fan has (corner 0 to corner k) and gives every vertex the color of that fan, so
// a point of the surface keeps its color in every view. Positions, depth, u/v: the same surface, perspective-correct.
#pragma once
#include <cmath>
#include <cstdint>
#include <vector>

namespace core::poly_fan {

struct Vert {
  double w[3];             // world position
  double x, y, z, rhw;     // screen position, 1 / view depth
  double u, v;
  uint32_t diffuse, spec;  // alpha of both kept (spec alpha = fog)
};

enum class Result { same, cut, refused };

inline double dot(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline void sub(const double* a, const double* b, double* o) {
  for (int k = 0; k < 3; ++k) o[k] = a[k] - b[k];
}
inline void cross(const double* a, const double* b, double* o) {
  o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0];
}
inline uint32_t mix_byte(uint32_t a, uint32_t b, double t, int s) {
  const double va = (a >> s) & 255, vb = (b >> s) & 255;
  return static_cast<uint32_t>(va + (vb - va) * t + 0.5) << s;
}

// New vertex on the edge a-b at t (linear in the world; screen values follow through the depth).
inline Vert between(const Vert& a, const Vert& b, double t) {
  Vert o;
  for (int k = 0; k < 3; ++k) o.w[k] = a.w[k] + (b.w[k] - a.w[k]) * t;
  const double za = 1 / a.rhw, zb = 1 / b.rhw, z = za + (zb - za) * t, ka = za * (1 - t) / z, kb = zb * t / z;
  o.rhw = 1 / z;
  o.x = a.x * ka + b.x * kb, o.y = a.y * ka + b.y * kb, o.z = a.z * ka + b.z * kb;
  o.u = a.u + (b.u - a.u) * t, o.v = a.v + (b.v - a.v) * t;
  o.diffuse = a.diffuse;
  o.spec = (a.spec & 0x00ffffffu) | mix_byte(a.spec, b.spec, t, 24);
  return o;
}

// Colors (rgb) of the drawn vertices against the polygon's outline: they do not depend on the triangles, so a draw
// whose colors are not the corners' (a light added, a constant color, another polygon) is refused. A corner of the
// view inside the polygon (a big floor under the camera) lies on no edge and its color comes from the client's own
// clip: it only has to be in the polygon's plane (unit normal nrm) and between the darkest and brightest corner.
inline bool inside_ok(const float (*p)[3], const uint32_t* c, int n, const double* nrm, const Vert& q, double tol) {
  const double r[3] = {q.w[0] - p[0][0], q.w[1] - p[0][1], q.w[2] - p[0][2]};
  if (std::fabs(dot(r, nrm)) > tol + 1) return false;
  for (int i = 0; i < n; ++i) {
    const float *a = p[i], *b = p[(i + 1) % n];
    const double ab[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
    const double aq[3] = {q.w[0] - a[0], q.w[1] - a[1], q.w[2] - a[2]};
    double s[3];
    cross(nrm, ab, s);
    if (dot(s, aq) < -(tol + 1) * std::sqrt(dot(s, s))) return false;
  }
  for (int s = 0; s < 24; s += 8) {
    int lo = 255, hi = 0;
    for (int i = 0; i < n; ++i) {
      const int v = (c[i] >> s) & 255;
      lo = v < lo ? v : lo, hi = v > hi ? v : hi;
    }
    const int have = (q.diffuse >> s) & 255;
    if (have < lo - 4 || have > hi + 4) return false;
  }
  return true;
}
enum class Edge { match, differs, off };
inline Edge on_outline(const float (*p)[3], const uint32_t* c, int n, const Vert& q, double tol) {
  double best = 1e30, t_best = 0;
  int at = -1;
  for (int i = 0; i < n; ++i) {
    const float *a = p[i], *b = p[(i + 1) % n];
    const double ab[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
    const double aq[3] = {q.w[0] - a[0], q.w[1] - a[1], q.w[2] - a[2]};
    const double l2 = dot(ab, ab);
    double t = l2 > 0 ? dot(aq, ab) / l2 : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    const double d[3] = {aq[0] - ab[0] * t, aq[1] - ab[1] * t, aq[2] - ab[2] * t};
    const double d2 = dot(d, d);
    if (d2 < best) best = d2, at = i, t_best = t;
  }
  if (at < 0 || best > tol * tol) return Edge::off;
  for (int s = 0; s < 24; s += 8) {
    const int want = static_cast<int>(mix_byte(c[at], c[(at + 1) % n], t_best, s) >> s);
    const int have = static_cast<int>((q.diffuse >> s) & 255);
    if (have - want > 4 || want - have > 4) return Edge::differs;
  }
  return Edge::match;
}

// p, c: the whole polygon's corners and colors (convex, n >= 3); in: the drawn fan; out: a triangle list.
inline Result refan(const float (*p)[3], const uint32_t* c, int n, const Vert* in, int m, std::vector<Vert>* out) {
  out->clear();
  if (n < 4 || m < 3) return Result::same;
  if (m == n) {  // every corner in its place: not clipped, the client's fan is the polygon's own
    bool all = true;
    for (int i = 0; i < n && all; ++i) {
      const double d[3] = {in[i].w[0] - p[i][0], in[i].w[1] - p[i][1], in[i].w[2] - p[i][2]};
      all = dot(d, d) < 0.25;
    }
    if (all) return Result::same;
  }
  const double p0[3] = {p[0][0], p[0][1], p[0][2]};
  double nrm[3] = {};
  auto rel = [&](int k, double* o) {
    for (int a = 0; a < 3; ++a) o[a] = double(p[k][a]) - p0[a];
  };
  for (int k = 1; k + 1 < n; ++k) {
    double a[3], b[3], x[3];
    rel(k, a), rel(k + 1, b), cross(a, b, x);
    for (int i = 0; i < 3; ++i) nrm[i] += x[i];
  }
  const double nl = std::sqrt(dot(nrm, nrm));
  if (!(nl > 1e-6)) return Result::refused;
  for (double& x : nrm) x /= nl;
  for (int i = 0; i < m; ++i) {
    if (!(in[i].rhw > 0)) return Result::refused;
    const double tol = 0.25 + 0.0005 / in[i].rhw;
    const Edge e = on_outline(p, c, n, in[i], tol);
    if (e == Edge::differs || (e == Edge::off && !inside_ok(p, c, n, nrm, in[i], tol))) return Result::refused;
  }

  static thread_local std::vector<Vert> rest, piece, next;  // kept: no allocation per polygon
  rest.assign(in, in + m);
  // Triangle (corner 0, corner k, corner k + 1) takes the part of `rest` before the diagonal 0 -> k + 1.
  for (int k = 1; k + 1 < n; ++k) {
    double a[3], b[3], side[3];
    rel(k, a), rel(k + 1, b);
    piece.clear(), next.clear();
    if (k + 2 == n) {
      piece = rest;
    } else {
      cross(nrm, b, side);
      const double sl = std::sqrt(dot(side, side));
      if (!(sl > 1e-9)) continue;
      auto dist = [&](const Vert& q) {
        double r[3];
        sub(q.w, p0, r);
        const double s = dot(side, r) / sl;
        return std::fabs(s) < 0.01 ? 0.0 : s;
      };
      for (size_t i = 0; i < rest.size(); ++i) {
        const Vert &q = rest[i], &r = rest[(i + 1) % rest.size()];
        const double s = dist(q), t = dist(r);
        if (s <= 0) piece.push_back(q);
        if (s >= 0) next.push_back(q);
        if (s * t < 0) {
          const Vert x = between(q, r, s / (s - t));
          piece.push_back(x), next.push_back(x);
        }
      }
      rest.swap(next);
    }
    double x[3];
    cross(a, b, x);
    const double area = dot(x, nrm);
    if (piece.size() >= 3 && area > 1e-6) {
      for (Vert& q : piece) {
        double r[3], y[3];
        sub(q.w, p0, r);
        cross(r, b, y);
        double wa = dot(y, nrm) / area;
        cross(a, r, y);
        double wb = dot(y, nrm) / area;
        wa = wa < 0 ? 0 : wa > 1 ? 1 : wa;
        wb = wb < 0 ? 0 : wb > 1 - wa ? 1 - wa : wb;
        uint32_t d = q.diffuse & 0xff000000u;
        for (int s = 0; s < 24; s += 8) {
          const double v = ((c[0] >> s) & 255) * (1 - wa - wb) + ((c[k] >> s) & 255) * wa + ((c[k + 1] >> s) & 255) * wb;
          d |= static_cast<uint32_t>(v + 0.5) << s;
        }
        q.diffuse = d;
      }
      for (size_t i = 1; i + 1 < piece.size(); ++i)
        out->push_back(piece[0]), out->push_back(piece[i]), out->push_back(piece[i + 1]);
    }
    if (k + 2 < n && rest.size() < 3) break;
  }
  return out->empty() ? Result::refused : Result::cut;
}

}  // namespace core::poly_fan
