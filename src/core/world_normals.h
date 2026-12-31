#pragma once
// World sun normals from the world geometry (F5.6b2e, D249; docs/research/world_sun_normals.md). The world's
// polygons are read once at world load. Then: (1) each polygon corner gets a smooth normal: corners within `tol` are
// welded, and each one gets the area-weighted face normals of the welded faces, split by the crease
// (smooth_normals::Grid). (2) An XZ grid of polygon boxes answers which polygon holds a world point (plane within
// tol, inside the outline widened by tol, normal close to the drawn face). (3) A point on a polygon takes the
// barycentric normal of the fan triangle that holds it. None of this depends on the camera: a screen vertex rebuilt
// in world space gets the same normal from any view. Header-only, no Windows.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "core/smooth_normals.h"

namespace core::world_normals {

// Polygon flag (above the game's 16 bits): rock built as an object model (sun_rule::object_rock, D606). Its corners are
// smoothed up to kRockCreaseDeg, apart from the rest of the world: such cliffs climb in steps that meet at 75-87
// degrees and turned into stripes in the sun.
constexpr uint32_t kRock = 0x10000;
constexpr float kRockCreaseDeg = 100.0f;

struct Poly {
  float n[3] = {};  // unit normal (Newell, follows the vertex order)
  float d = 0;      // plane: dot(n, p) = d
  float lo[3] = {}, hi[3] = {};
  uint32_t first = 0, count = 0;  // vertices in World::verts / corner normals in World::normals
  uint32_t tag = 0;               // caller's (model index)
  uint32_t flags = 0;             // caller's (polygon flags)
  bool smooth = false;            // joins the smooth normal sums; false = its corners keep the flat normal
};

class World {
 public:
  // Adds a convex polygon of n vertices (xyz each). False when degenerate (n < 3 or no area).
  bool add(const float* v, int n, uint32_t tag, uint32_t flags, bool smooth) {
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
    if (!(len > 1e-6)) return false;
    Poly p;
    p.n[0] = float(nx / len), p.n[1] = float(ny / len), p.n[2] = float(nz / len);
    double d = 0;
    for (int k = 0; k < 3; ++k) p.lo[k] = p.hi[k] = v[k];
    for (int i = 0; i < n; ++i) {
      const float* a = v + 3 * i;
      d += double(p.n[0]) * a[0] + double(p.n[1]) * a[1] + double(p.n[2]) * a[2];
      for (int k = 0; k < 3; ++k) p.lo[k] = (std::min)(p.lo[k], a[k]), p.hi[k] = (std::max)(p.hi[k], a[k]);
    }
    p.d = float(d / n);
    p.first = static_cast<uint32_t>(verts.size() / 3);
    p.count = static_cast<uint32_t>(n);
    p.tag = tag, p.flags = flags, p.smooth = smooth;
    verts.insert(verts.end(), v, v + 3 * n);
    polys.push_back(p);
    return true;
  }

  // Corner normals and the lookup grid. tol: weld distance (world units); cos_crease: smooth_normals::Grid crease;
  // cell: XZ grid cell (grown so the grid stays within kMaxCells per axis).
  void build(float tol, float cos_crease, float cell = 64.0f) {
    const size_t nv = verts.size() / 3;
    size_t nt = 0;
    for (const Poly& p : polys) nt += p.count - 2;
    normals.assign(verts.size(), 0.0f);
    welded_ = 0;
    size_t rock_verts = 0, rock_tris = 0;
    for (const Poly& p : polys)
      if (p.flags & kRock) rock_verts += p.count, rock_tris += p.count - 2;
    for (int rock = 0; rock < (rock_verts ? 2 : 1); ++rock) {
      smooth_normals::Grid g((std::max)(8.0f, 2.5f * tol), (rock ? rock_verts : nv) + 1, (rock ? rock_tris : nt) + 1);
      g.configure(tol, rock ? std::cos(kRockCreaseDeg * 3.14159265f / 180.0f) : cos_crease);
      auto other = [rock](const Poly& p) { return ((p.flags & kRock) != 0) != (rock != 0); };
      std::vector<int> id(nv, -1);
      for (const Poly& p : polys) {
        if (!p.smooth || other(p)) continue;
        for (uint32_t i = 0; i < p.count; ++i) id[p.first + i] = g.vertex(&verts[3 * size_t(p.first + i)]);
        for (uint32_t k = 1; k + 1 < p.count; ++k) {
          const float* a = &verts[3 * size_t(p.first)];
          const float* b = &verts[3 * size_t(p.first + k)];
          const float* c = &verts[3 * size_t(p.first + k + 1)];
          const float eye[3] = {a[0] + p.n[0], a[1] + p.n[1], a[2] + p.n[2]};  // keeps the polygon's side
          float fn[3];
          if (smooth_normals::Grid::face_normal(a, b, c, eye, fn)) g.add_face(id[p.first], id[p.first + k], id[p.first + k + 1], fn);
        }
      }
      welded_ += g.size();
      for (const Poly& p : polys) {
        if (other(p)) continue;
        for (uint32_t i = 0; i < p.count; ++i) {
          float* o = &normals[3 * size_t(p.first + i)];
          if (!p.smooth || !g.normal(id[p.first + i], p.n, o)) std::memcpy(o, p.n, sizeof p.n);
        }
      }
    }
    // Edge planes (F5.5d): inside() tests dot(q, m) - c >= -tol per edge, m = n x e / |e| (in the polygon's plane,
    // pointing inward), c = dot(a, m): the same test as the old double cross product, without a square root per call.
    edges_.assign(4 * (verts.size() / 3), 0.0f);
    for (const Poly& p : polys)
      for (uint32_t i = 0; i < p.count; ++i) {
        const float* a = &verts[3 * size_t(p.first + i)];
        const float* b = &verts[3 * size_t(p.first + (i + 1) % p.count)];
        const double e[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
        double m[3] = {p.n[1] * e[2] - p.n[2] * e[1], p.n[2] * e[0] - p.n[0] * e[2], p.n[0] * e[1] - p.n[1] * e[0]};
        const double el = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        float* o = &edges_[4 * size_t(p.first + i)];
        if (el > 0) {
          for (double& x : m) x /= el;
          o[0] = float(m[0]), o[1] = float(m[1]), o[2] = float(m[2]);
          o[3] = float(m[0] * a[0] + m[1] * a[1] + m[2] * a[2]);
        } else {
          o[0] = o[1] = o[2] = 0, o[3] = -1e30f;  // zero-length edge: never outside
        }
      }
    // Fan weights (F5.5d): per fan triangle (a0, ak, ak+1) the barycentric weights of bary() as linear functions of
    // q - a0 (along n): w0 = tri(q, b, c) / all = dot(q - a0, n x (c - b)) / all + tri(a0, b, c) / all (= 1 at a0),
    // w1 = tri(a0, q, c) / all = dot(q - a0, (c - a0) x n) / all; w2 = 1 - w0 - w1. Degenerate: w0 = 1.
    fan_.assign(8 * (verts.size() / 3), 0.0f);
    for (const Poly& p : polys)
      for (uint32_t k = 1; k + 1 < p.count; ++k) {
        const float* a = &verts[3 * size_t(p.first)];
        const float* b = &verts[3 * size_t(p.first + k)];
        const float* c = &verts[3 * size_t(p.first + k + 1)];
        const double n[3] = {p.n[0], p.n[1], p.n[2]};
        const double ab[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
        const double ac[3] = {double(c[0]) - a[0], double(c[1]) - a[1], double(c[2]) - a[2]};
        const double all = (ab[1] * ac[2] - ab[2] * ac[1]) * n[0] + (ab[2] * ac[0] - ab[0] * ac[2]) * n[1] +
                           (ab[0] * ac[1] - ab[1] * ac[0]) * n[2];
        float* f = &fan_[8 * size_t(p.first + k - 1)];
        if (!(std::fabs(all) > 1e-12)) {
          f[3] = 1;  // w0 = 1, w1 = 0
          continue;
        }
        const double cb[3] = {ac[0] - ab[0], ac[1] - ab[1], ac[2] - ab[2]};
        const double g0[3] = {n[1] * cb[2] - n[2] * cb[1], n[2] * cb[0] - n[0] * cb[2], n[0] * cb[1] - n[1] * cb[0]};
        const double g1[3] = {ac[1] * n[2] - ac[2] * n[1], ac[2] * n[0] - ac[0] * n[2], ac[0] * n[1] - ac[1] * n[0]};
        for (int i = 0; i < 3; ++i) f[i] = float(g0[i] / all), f[4 + i] = float(g1[i] / all);
        f[3] = 1.0f, f[7] = 0.0f;
      }
    // XZ grid of polygon boxes (y is up).
    if (polys.empty()) {
      gx_ = gz_ = 0;
      return;
    }
    float lo[2] = {polys[0].lo[0], polys[0].lo[2]}, hi[2] = {polys[0].hi[0], polys[0].hi[2]};
    for (const Poly& p : polys)
      lo[0] = (std::min)(lo[0], p.lo[0]), lo[1] = (std::min)(lo[1], p.lo[2]), hi[0] = (std::max)(hi[0], p.hi[0]),
      hi[1] = (std::max)(hi[1], p.hi[2]);
    cell_ = cell;
    while ((hi[0] - lo[0]) / cell_ > kMaxCells || (hi[1] - lo[1]) / cell_ > kMaxCells) cell_ *= 2;
    ox_ = lo[0] - pad_, oz_ = lo[1] - pad_;
    gx_ = static_cast<int>((hi[0] + pad_ - ox_) / cell_) + 1;
    gz_ = static_cast<int>((hi[1] + pad_ - oz_) / cell_) + 1;
    start_.assign(size_t(gx_) * gz_ + 1, 0);
    auto range = [&](const Poly& p, int r[4]) {
      r[0] = cx(p.lo[0] - pad_), r[1] = cz(p.lo[2] - pad_), r[2] = cx(p.hi[0] + pad_), r[3] = cz(p.hi[2] + pad_);
    };
    for (const Poly& p : polys) {
      int r[4];
      range(p, r);
      for (int z = r[1]; z <= r[3]; ++z)
        for (int x = r[0]; x <= r[2]; ++x) ++start_[size_t(z) * gx_ + x + 1];
    }
    for (size_t i = 1; i < start_.size(); ++i) start_[i] += start_[i - 1];
    items_.assign(start_.back(), 0);
    std::vector<uint32_t> fill(start_.begin(), start_.end() - 1);
    for (uint32_t i = 0; i < polys.size(); ++i) {
      int r[4];
      range(polys[i], r);
      for (int z = r[1]; z <= r[3]; ++z)
        for (int x = r[0]; x <= r[2]; ++x) items_[fill[size_t(z) * gx_ + x]++] = i;
    }
  }

  // The polygon holding point q: plane within tol, inside the outline widened by tol, |dot(n, u)| >= cos_max (u: the
  // drawn face's unit normal; any side). The nearest plane wins. -1 when none.
  int locate(const float q[3], const float u[3], float tol, float cos_max) const {
    if (!gx_) return -1;
    if (q[0] < ox_ || q[2] < oz_ || q[0] >= ox_ + gx_ * cell_ || q[2] >= oz_ + gz_ * cell_) return -1;
    const int x = cx(q[0]), z = cz(q[2]);
    const size_t c = size_t(z) * gx_ + x;
    int best = -1;
    float bd = tol;
    scanned += start_[c + 1] - start_[c];
    ++lookups;
    for (uint32_t k = start_[c]; k < start_[c + 1]; ++k) {
      const Poly& p = polys[items_[k]];
      if (q[1] < p.lo[1] - tol || q[1] > p.hi[1] + tol || q[0] < p.lo[0] - tol || q[0] > p.hi[0] + tol ||
          q[2] < p.lo[2] - tol || q[2] > p.hi[2] + tol)
        continue;
      if (std::fabs(p.n[0] * u[0] + p.n[1] * u[1] + p.n[2] * u[2]) < cos_max) continue;
      const float dist = std::fabs(p.n[0] * q[0] + p.n[1] * q[1] + p.n[2] * q[2] - p.d);
      if (dist > bd || (best >= 0 && dist == bd)) continue;
      if (!inside(p, q, tol)) continue;
      best = static_cast<int>(items_[k]), bd = dist;
    }
    return best;
  }

  // Polygon i holds q by the same tests as locate (for trying the last hit first). Not "the nearest": coplanar
  // duplicates give the same normal.
  bool holds(int i, const float q[3], const float u[3], float tol, float cos_max) const {
    if (i < 0 || static_cast<size_t>(i) >= polys.size()) return false;
    const Poly& p = polys[size_t(i)];
    if (q[1] < p.lo[1] - tol || q[1] > p.hi[1] + tol || q[0] < p.lo[0] - tol || q[0] > p.hi[0] + tol ||
        q[2] < p.lo[2] - tol || q[2] > p.hi[2] + tol)
      return false;
    if (std::fabs(p.n[0] * u[0] + p.n[1] * u[1] + p.n[2] * u[2]) < cos_max) return false;
    if (std::fabs(p.n[0] * q[0] + p.n[1] * q[1] + p.n[2] * q[2] - p.d) > tol) return false;
    return inside(p, q, tol);
  }

  // Normal at point q on polygon i: the fan triangle that holds q (the one q is least outside of), barycentric
  // weights clamped to the triangle, corner normals blended and normalized.
  void normal_at(int i, const float q[3], float out[3]) const {
    ++normal_calls;
    const Poly& p = polys[size_t(i)];
    if (!fan_.empty()) {
      // Precomputed fan weights (F5.5d): w0 = dot(q - a0, g0) + h0, w1 = dot(q - a0, g1) + h1, w2 = 1 - w0 - w1
      // (a0 = the fan's first corner), the same barycentric weights as bary() below.
      const float* a0 = &verts[3 * size_t(p.first)];
      const float d[3] = {q[0] - a0[0], q[1] - a0[1], q[2] - a0[2]};
      float bw[3] = {1, 0, 0}, bmin = -1e30f;
      uint32_t bk = 1;
      for (uint32_t k = 1; k + 1 < p.count; ++k) {
        const float* f = &fan_[8 * size_t(p.first + k - 1)];
        const float w0 = d[0] * f[0] + d[1] * f[1] + d[2] * f[2] + f[3];
        const float w1 = d[0] * f[4] + d[1] * f[5] + d[2] * f[6] + f[7];
        const float w2 = 1.0f - w0 - w1;
        const float m = (std::min)(w0, (std::min)(w1, w2));
        if (m > bmin) bmin = m, bk = k, bw[0] = w0, bw[1] = w1, bw[2] = w2;
        if (m >= 0) break;
      }
      blend(p, bk, bw, out);
      return;
    }
    const float* a = &verts[3 * size_t(p.first)];
    float bw[3] = {1, 0, 0};
    uint32_t bk = 1;
    float bmin = -1e30f;
    for (uint32_t k = 1; k + 1 < p.count; ++k) {
      float w[3];
      bary(p.n, a, &verts[3 * size_t(p.first + k)], &verts[3 * size_t(p.first + k + 1)], q, w);
      const float m = (std::min)(w[0], (std::min)(w[1], w[2]));
      if (m > bmin) bmin = m, bk = k, std::memcpy(bw, w, sizeof w);
      if (m >= 0) break;
    }
    blend(p, bk, bw, out);
  }

  // Corner normals of fan triangle bk blended by weights bw (clamped to the triangle), normalized.
  void blend(const Poly& p, uint32_t bk, float bw[3], float out[3]) const {
    float s = 0;
    for (int k = 0; k < 3; ++k) bw[k] = bw[k] < 0 ? 0 : bw[k], s += bw[k];
    if (!(s > 0)) bw[0] = 1, bw[1] = bw[2] = 0, s = 1;
    const float* n0 = &normals[3 * size_t(p.first)];
    const float* n1 = &normals[3 * size_t(p.first + bk)];
    const float* n2 = &normals[3 * size_t(p.first + bk + 1)];
    float l = 0;
    for (int k = 0; k < 3; ++k) out[k] = (bw[0] * n0[k] + bw[1] * n1[k] + bw[2] * n2[k]) / s, l += out[k] * out[k];
    l = std::sqrt(l);
    if (l > 1e-6f)
      for (int k = 0; k < 3; ++k) out[k] /= l;
    else
      std::memcpy(out, p.n, sizeof p.n);
  }

  size_t welded() const { return welded_; }
  mutable uint64_t scanned = 0, lookups = 0;  // meter: polygons tested by locate, locate calls
  mutable uint64_t normal_calls = 0;  // meter: normal_at calls
  size_t grid_items() const { return items_.size(); }
  float cell() const { return cell_; }
  // Build output for a GPU copy of the lookup (F5.5d): edge planes, fan weights, XZ grid (origin, cell, size).
  const std::vector<float>& edges() const { return edges_; }
  const std::vector<float>& fan() const { return fan_; }
  const std::vector<uint32_t>& grid_start() const { return start_; }
  const std::vector<uint32_t>& grid_items_list() const { return items_; }
  float grid_ox() const { return ox_; }
  float grid_oz() const { return oz_; }
  int grid_gx() const { return gx_; }
  int grid_gz() const { return gz_; }

  std::vector<Poly> polys;
  std::vector<float> verts;    // xyz per polygon vertex
  std::vector<float> normals;  // xyz per polygon vertex (corner normals, after build)

 private:
  static constexpr float kMaxCells = 2048.0f;
  static constexpr float pad_ = 4.0f;  // world units around each box (covers the lookup tol)
  int cx(float x) const { return (std::max)(0, (std::min)(gx_ - 1, static_cast<int>(std::floor((x - ox_) / cell_)))); }
  int cz(float z) const { return (std::max)(0, (std::min)(gz_ - 1, static_cast<int>(std::floor((z - oz_) / cell_)))); }
  // Barycentric weights of q (projected along n) in triangle a b c.
  static void bary(const float n[3], const float* a, const float* b, const float* c, const float* q, float w[3]) {
    auto tri = [&](const float* p0, const float* p1, const float* p2) {
      const double u[3] = {double(p1[0]) - p0[0], double(p1[1]) - p0[1], double(p1[2]) - p0[2]};
      const double v[3] = {double(p2[0]) - p0[0], double(p2[1]) - p0[1], double(p2[2]) - p0[2]};
      return (u[1] * v[2] - u[2] * v[1]) * n[0] + (u[2] * v[0] - u[0] * v[2]) * n[1] + (u[0] * v[1] - u[1] * v[0]) * n[2];
    };
    const double all = tri(a, b, c);
    if (!(std::fabs(all) > 1e-12)) {
      w[0] = 1, w[1] = w[2] = 0;
      return;
    }
    w[0] = float(tri(q, b, c) / all), w[1] = float(tri(a, q, c) / all), w[2] = float(tri(a, b, q) / all);
  }
  bool inside(const Poly& p, const float* q, float tol) const {
    if (!edges_.empty()) {
      const float* m = edges_.data() + 4 * size_t(p.first);
      for (uint32_t i = 0; i < p.count; ++i, m += 4)
        if (m[0] * q[0] + m[1] * q[1] + m[2] * q[2] - m[3] < -tol) return false;
      return true;
    }
    const float* v = verts.data() + 3 * size_t(p.first);
    for (uint32_t i = 0; i < p.count; ++i) {
      const float* a = v + 3 * i;
      const float* b = v + 3 * ((i + 1) % p.count);
      const double e[3] = {double(b[0]) - a[0], double(b[1]) - a[1], double(b[2]) - a[2]};
      const double w[3] = {double(q[0]) - a[0], double(q[1]) - a[1], double(q[2]) - a[2]};
      const double c[3] = {e[1] * w[2] - e[2] * w[1], e[2] * w[0] - e[0] * w[2], e[0] * w[1] - e[1] * w[0]};
      const double s = c[0] * p.n[0] + c[1] * p.n[1] + c[2] * p.n[2];
      const double el = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
      if (s < -tol * el) return false;
    }
    return true;
  }
  std::vector<float> edges_;  // per polygon vertex: inward edge plane m.xyz, c (build)
  std::vector<float> fan_;    // per fan triangle (polygon vertex index - 1): g0.xyz, h0, g1.xyz, h1 (build)
  size_t welded_ = 0;
  float cell_ = 256.0f, ox_ = 0, oz_ = 0;
  int gx_ = 0, gz_ = 0;
  std::vector<uint32_t> start_, items_;
};

// Triangle -> polygon answers kept across frames (F5.5d). The world is static: a drawn triangle rebuilt in world space
// lands on the same polygon every frame, but World::locate tests every polygon box of its XZ cell (40 per lookup on
// STURMFORD's cliffs). The key is the point quantized to kCell units plus the dominant axis of the drawn face; a
// direct-mapped slot keeps the last answer for its key, accepted only when World::holds passes for this point (the
// same plane, outline and normal tests as locate), else locate runs and the slot takes its answer.
class PolyCache {
 public:
  static constexpr float kCell = 4.0f;
  explicit PolyCache(int bits = 16) : shift_(64 - bits), slots_(size_t(1) << bits) {}
  void clear() {
    for (Slot& s : slots_) s = Slot{};
  }
  int find(const World& w, const float q[3], const float u[3], float tol, float cos_max) {
    const uint64_t key = make_key(q, u);
    Slot& s = slots_[size_t((key * 0x9e3779b97f4a7c15ull) >> shift_)];
    if (s.key == key && s.poly >= 0 && w.holds(s.poly, q, u, tol, cos_max)) {
      ++hits;
      return s.poly;
    }
    ++misses;
    s.key = key;
    s.poly = w.locate(q, u, tol, cos_max);
    return s.poly;
  }
  static uint64_t make_key(const float q[3], const float u[3]) {
    uint64_t key = 0;
    for (int k = 0; k < 3; ++k)
      key = key << 20 | (static_cast<uint64_t>(static_cast<int64_t>(std::floor(q[k] / kCell)) + (1 << 19)) & 0xfffff);
    const float ax = std::fabs(u[0]), ay = std::fabs(u[1]), az = std::fabs(u[2]);
    const uint64_t axis = ay >= ax && ay >= az ? 1 : az >= ax ? 2 : 0;
    return key << 2 | axis;
  }
  uint64_t hits = 0, misses = 0;

 private:
  struct Slot {
    uint64_t key = ~0ull;
    int poly = -1;
  };
  int shift_;
  std::vector<Slot> slots_;
};

}  // namespace core::world_normals
