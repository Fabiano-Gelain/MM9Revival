#pragma once
// Which convex polygons does a world point lie on (F5.3b3, D179)? A flat list of polygons, each with a tag (e.g.
// the engine's polygon flags); match() reports every polygon whose plane is within tol of the point and whose
// outline holds the point (edges widened by tol). Used to tell which polygons a client really draws: points rebuilt
// from its draws (core/reproject.h) are matched against the world's polygons. Linear search with box tests:
// ~20 k polygons x ~1 k points per frame is a few ms, fine for a census. Header-only, no Windows.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace core::poly_match {

struct Poly {
  float n[3] = {};  // unit normal (Newell, follows the vertex order)
  float d = 0;      // plane: dot(n, p) = d
  float lo[3] = {}, hi[3] = {};
  uint32_t first = 0, count = 0;  // vertices in Index::verts (xyz each)
  uint32_t tag = 0;
};

class Index {
 public:
  // Adds a convex polygon of n vertices (xyz each). False (not added) when degenerate (n < 3 or no area).
  bool add(const float* v, int n, uint32_t tag) {
    if (n < 3) return false;
    double nx = 0, ny = 0, nz = 0;
    for (int i = 0; i < n; ++i) {
      const float* a = v + 3 * i;
      const float* b = v + 3 * ((i + 1) % n);
      nx += (double(a[1]) - b[1]) * (double(a[2]) + b[2]);
      ny += (double(a[2]) - b[2]) * (double(a[0]) + b[0]);
      nz += (double(a[0]) - b[0]) * (double(a[1]) + b[1]);
    }
    const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!(len > 1e-9)) return false;
    Poly p;
    p.n[0] = float(nx / len), p.n[1] = float(ny / len), p.n[2] = float(nz / len);
    double d = 0;
    for (int k = 0; k < 3; ++k) p.lo[k] = p.hi[k] = v[k];
    for (int i = 0; i < n; ++i) {
      const float* a = v + 3 * i;
      d += double(p.n[0]) * a[0] + double(p.n[1]) * a[1] + double(p.n[2]) * a[2];
      for (int k = 0; k < 3; ++k) {
        p.lo[k] = a[k] < p.lo[k] ? a[k] : p.lo[k];
        p.hi[k] = a[k] > p.hi[k] ? a[k] : p.hi[k];
      }
    }
    p.d = float(d / n);
    p.first = static_cast<uint32_t>(verts.size() / 3);
    p.count = static_cast<uint32_t>(n);
    p.tag = tag;
    verts.insert(verts.end(), v, v + 3 * n);
    if (polys.size() % kBlock == 0) blocks_.push_back({{p.lo[0], p.lo[1], p.lo[2]}, {p.hi[0], p.hi[1], p.hi[2]}});
    Box& b = blocks_.back();
    for (int k = 0; k < 3; ++k) {
      b.lo[k] = p.lo[k] < b.lo[k] ? p.lo[k] : b.lo[k];
      b.hi[k] = p.hi[k] > b.hi[k] ? p.hi[k] : b.hi[k];
    }
    polys.push_back(p);
    return true;
  }

  // Calls fn(polygon index) for each polygon that holds point q within tol world units.
  template <typename F>
  void match(const float* q, float tol, F fn) const {
    for (size_t i = 0; i < polys.size(); ++i) {
      if (i % kBlock == 0 && outside(blocks_[i / kBlock], q, tol)) {  // none of the next kBlock polygons
        i += kBlock - 1;
        continue;
      }
      const Poly& p = polys[i];
      if (q[0] < p.lo[0] - tol || q[0] > p.hi[0] + tol || q[1] < p.lo[1] - tol || q[1] > p.hi[1] + tol ||
          q[2] < p.lo[2] - tol || q[2] > p.hi[2] + tol)
        continue;
      const float dist = p.n[0] * q[0] + p.n[1] * q[1] + p.n[2] * q[2] - p.d;
      if (std::fabs(dist) > tol) continue;
      if (inside(p, q, tol)) fn(i);
    }
  }

  std::vector<Poly> polys;  // filled by add() only
  std::vector<float> verts;

 private:
  static constexpr size_t kBlock = 32;  // neighbours in the list lie close together: one box test skips them
  struct Box {
    float lo[3], hi[3];
  };
  std::vector<Box> blocks_;
  static bool outside(const Box& b, const float* q, float tol) {
    return q[0] < b.lo[0] - tol || q[0] > b.hi[0] + tol || q[1] < b.lo[1] - tol || q[1] > b.hi[1] + tol ||
           q[2] < b.lo[2] - tol || q[2] > b.hi[2] + tol;
  }
  // Point inside the convex outline: on the inner side of every edge (cross(edge, q - a) along n), edges moved
  // outward by tol.
  bool inside(const Poly& p, const float* q, float tol) const {
    const float* v = verts.data() + 3 * size_t(p.first);
    for (uint32_t i = 0; i < p.count; ++i) {
      const float* a = v + 3 * i;
      const float* b = v + 3 * ((i + 1) % p.count);
      const double e[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
      const double w[3] = {double(q[0]) - a[0], double(q[1]) - a[1], double(q[2]) - a[2]};
      const double c[3] = {e[1] * w[2] - e[2] * w[1], e[2] * w[0] - e[0] * w[2], e[0] * w[1] - e[1] * w[0]};
      const double s = c[0] * p.n[0] + c[1] * p.n[1] + c[2] * p.n[2];  // |e| x signed distance to the edge line
      const double el = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
      if (s < -tol * el) return false;
    }
    return true;
  }
};

}  // namespace core::poly_match
