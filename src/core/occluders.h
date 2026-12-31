#pragma once

#include <emmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

// Which things are behind the world's walls, answered on the CPU in the same frame (F5.5ib7, D573). The world's opaque
// polygons seen from the front are drawn into a small depth image (1 / view z); a sphere is hidden when every pixel it
// can touch holds a nearer wall. Never "hidden" for something that can be seen, at any image size:
//  - a free edge of a wall (nothing drawn beyond it) is pulled in until only pixels wholly inside it count;
//  - an edge shared with other drawn walls along its whole length is a seam: pixel centers decide, so no gap opens;
//  - a pixel keeps the farthest depth the wall has in it.
// No engine code here.
namespace core::occluders {

struct Poly {
  float n[3], d;            // unit normal toward the drawn side, dot(n, p) = d
  uint32_t first, count;    // corners in World::verts (xyz) and their edges (corner i -> i + 1) in World::edges
};
// Neighbours of an edge: `parts` runs in World::links, each a count followed by polygon indices; the edge is a seam when
// every run has a drawn polygon. parts 0: free edge.
struct Edge {
  uint32_t link, parts;
};

class World {
 public:
  std::vector<Poly> polys;
  std::vector<float> verts;
  std::vector<Edge> edges;
  std::vector<uint32_t> links;

  void clear() { *this = World(); }
  // Convex polygon of n corners; toward: any vector on the drawn side of it (its plane normal).
  bool add(const void* key, const float* v, int n, const float toward[3]) {
    if (n < 3 || index_.count(key)) return false;
    double c[3] = {};
    for (int i = 0; i < n; ++i) {
      const float *a = v + 3 * i, *b = v + 3 * ((i + 1) % n);
      c[0] += (double(a[1]) - b[1]) * (double(a[2]) + b[2]);
      c[1] += (double(a[2]) - b[2]) * (double(a[0]) + b[0]);
      c[2] += (double(a[0]) - b[0]) * (double(a[1]) + b[1]);
    }
    const double len = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (!(len > 1e-3)) return false;
    const bool flip = c[0] * toward[0] + c[1] * toward[1] + c[2] * toward[2] < 0;
    Poly p = {};
    double d = 0;
    for (int k = 0; k < 3; ++k) p.n[k] = float((flip ? -c[k] : c[k]) / len);
    p.first = uint32_t(verts.size() / 3), p.count = uint32_t(n);
    for (int i = 0; i < n; ++i) {
      const float* a = v + 3 * (flip ? n - 1 - i : i);
      verts.insert(verts.end(), a, a + 3);
      d += double(p.n[0]) * a[0] + double(p.n[1]) * a[1] + double(p.n[2]) * a[2];
    }
    p.d = float(d / n);
    index_.emplace(key, uint32_t(polys.size()));
    polys.push_back(p);
    return true;
  }
  // Finds the seams. Corners of other polygons in the middle of an edge (T-junctions) cut it into parts first.
  void build(float tol = 0.1f) {
    size_t slots = 64;
    while (slots < index_.size() * 4) slots *= 2;
    table_.assign(slots, {nullptr, 0u});
    for (const auto& e : index_) {
      size_t i = home(e.first);
      while (table_[i].first) i = (i + 1) & (slots - 1);
      table_[i] = {e.first, e.second};
    }
    const size_t nv = verts.size() / 3;
    std::vector<uint32_t> id(nv);
    std::vector<float> pt;
    std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
    const auto cell = [](float x) { return int32_t(std::floor(x / kCell)); };
    const auto key = [](int32_t x, int32_t y, int32_t z) {
      return uint64_t(uint32_t(x) & 0x1fffff) << 42 | uint64_t(uint32_t(y) & 0x1fffff) << 21 | (uint32_t(z) & 0x1fffff);
    };
    for (size_t i = 0; i < nv; ++i) {
      const float* p = &verts[3 * i];
      uint32_t found = ~0u;
      for (int32_t x = cell(p[0] - tol); x <= cell(p[0] + tol) && found == ~0u; ++x)
        for (int32_t y = cell(p[1] - tol); y <= cell(p[1] + tol) && found == ~0u; ++y)
          for (int32_t z = cell(p[2] - tol); z <= cell(p[2] + tol) && found == ~0u; ++z) {
            const auto it = grid.find(key(x, y, z));
            if (it == grid.end()) continue;
            for (uint32_t q : it->second)
              if (std::fabs(pt[3 * q] - p[0]) <= tol && std::fabs(pt[3 * q + 1] - p[1]) <= tol && std::fabs(pt[3 * q + 2] - p[2]) <= tol) {
                found = q;
                break;
              }
          }
      if (found == ~0u) {
        found = uint32_t(pt.size() / 3);
        pt.insert(pt.end(), p, p + 3);
        grid[key(cell(p[0]), cell(p[1]), cell(p[2]))].push_back(found);
      }
      id[i] = found;
    }
    // Every edge as a chain of points; each step a -> b remembers its polygon.
    std::vector<std::vector<uint32_t>> chain(nv);
    std::unordered_map<uint64_t, std::vector<uint32_t>> step;
    const auto dir = [](uint32_t a, uint32_t b) { return uint64_t(a) << 32 | b; };
    std::vector<std::pair<float, uint32_t>> on;
    for (uint32_t i = 0; i < polys.size(); ++i) {
      const Poly& p = polys[i];
      for (uint32_t e = 0; e < p.count; ++e) {
        const uint32_t a = id[p.first + e], b = id[p.first + (e + 1) % p.count];
        std::vector<uint32_t>& c = chain[p.first + e];
        c.push_back(a);
        if (a != b) {
          on.clear();
          points_on(&pt[3 * a], &pt[3 * b], tol, pt, grid, cell, key, &on);
          std::sort(on.begin(), on.end());
          for (const auto& o : on)
            if (o.second != a && o.second != b && c.back() != o.second) c.push_back(o.second);
          c.push_back(b);
        }
        for (size_t k = 0; k + 1 < c.size(); ++k) step[dir(c[k], c[k + 1])].push_back(i);
      }
    }
    edges.assign(nv, Edge{0, 0});
    links.clear();
    for (uint32_t i = 0; i < polys.size(); ++i)
      for (uint32_t e = 0; e < polys[i].count; ++e) {
        const uint32_t v = polys[i].first + e;
        const std::vector<uint32_t>& c = chain[v];
        const uint32_t at = uint32_t(links.size());
        uint32_t parts = 0;
        for (size_t k = 0; k + 1 < c.size(); ++k) {
          const auto it = step.find(dir(c[k + 1], c[k]));  // the other way round: on the other side of the edge
          if (it == step.end()) {
            parts = 0;
            break;
          }
          links.push_back(uint32_t(it->second.size()));
          links.insert(links.end(), it->second.begin(), it->second.end());
          ++parts;
        }
        if (!parts) links.resize(at);
        edges[v] = {at, parts};
      }
  }
  int find(const void* key) const {
    if (table_.empty()) return -1;
    for (size_t i = home(key);; i = (i + 1) & (table_.size() - 1)) {
      if (table_[i].first == key) return int(table_[i].second);
      if (!table_[i].first) return -1;
    }
  }

 private:
  static constexpr float kCell = 64.0f;
  template <class C, class K>
  static void points_on(const float* a, const float* b, float tol, const std::vector<float>& pt,
                        const std::unordered_map<uint64_t, std::vector<uint32_t>>& grid, const C& cell, const K& key,
                        std::vector<std::pair<float, uint32_t>>* out) {
    const float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(len > tol)) return;
    const int pieces = 1 + int(len / kCell);
    for (int s = 0; s < pieces; ++s) {
      int32_t lo[3], hi[3];
      for (int k = 0; k < 3; ++k) {
        const float u = a[k] + d[k] * float(s) / float(pieces), v = a[k] + d[k] * float(s + 1) / float(pieces);
        lo[k] = cell((std::min)(u, v) - tol), hi[k] = cell((std::max)(u, v) + tol);
      }
      for (int32_t x = lo[0]; x <= hi[0]; ++x)
        for (int32_t y = lo[1]; y <= hi[1]; ++y)
          for (int32_t z = lo[2]; z <= hi[2]; ++z) {
            const auto it = grid.find(key(x, y, z));
            if (it == grid.end()) continue;
            for (uint32_t q : it->second) {
              const float w[3] = {pt[3 * q] - a[0], pt[3 * q + 1] - a[1], pt[3 * q + 2] - a[2]};
              const float t = (w[0] * d[0] + w[1] * d[1] + w[2] * d[2]) / (len * len);
              if (t * len <= tol || (1 - t) * len <= tol) continue;
              float off = 0;
              for (int k = 0; k < 3; ++k) off += (w[k] - t * d[k]) * (w[k] - t * d[k]);
              if (off <= tol * tol) out->emplace_back(t, q);
            }
          }
    }
  }
  size_t home(const void* p) const {
    return (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p) >> 2) * 2654435761u >> 8) & (table_.size() - 1);
  }
  std::unordered_map<const void*, uint32_t> index_;
  std::vector<std::pair<const void*, uint32_t>> table_;  // index_ for find(): one or two reads, valid after build()
};

// The camera, from the six view planes (a b c d each, inside a x + b y + c z >= d) and the eye. Left and right may be
// swapped: it does not matter here.
struct Camera {
  float eye[3], x[3], y[3], z[3];  // unit axes, z forward
  float tx, ty;                    // half size of the view at distance 1
  float near_z;
};
inline float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline bool make_camera(const float* planes, const float* eye, Camera* c) {
  // The near and the far plane face each other; the eye is behind the near one (dist < 0) and inside the far one.
  int near_i = -1, far_i = -1;
  float worst = -0.99f;
  for (int i = 0; i < 6; ++i)
    for (int j = i + 1; j < 6; ++j) {
      const float s = dot3(planes + 4 * i, planes + 4 * j);
      if (s >= worst) continue;
      worst = s, near_i = i, far_i = j;
    }
  if (near_i < 0) return false;
  const auto dist = [&](int i) { return dot3(planes + 4 * i, eye) - planes[4 * i + 3]; };
  if (dist(near_i) > dist(far_i)) std::swap(near_i, far_i);
  std::memcpy(c->eye, eye, 12);
  std::memcpy(c->z, planes + 4 * near_i, 12);
  c->near_z = -dist(near_i);
  if (!(c->near_z > 0) || !(dist(far_i) > 0)) return false;
  c->tx = c->ty = 0;
  for (int i = 0; i < 6; ++i) {
    if (i == near_i || i == far_i) continue;
    const float* p = planes + 4 * i;
    if (std::fabs(dist(i)) > 0.5f) return false;  // a side plane goes through the eye
    const float f = dot3(p, c->z);
    float side[3];
    for (int k = 0; k < 3; ++k) side[k] = p[k] - f * c->z[k];
    const float len = std::sqrt(dot3(side, side));
    if (!(len > 1e-3f) || !(f > 0)) return false;
    for (float& s : side) s /= len;
    if (c->tx == 0) std::memcpy(c->x, side, 12);
    const float along = std::fabs(dot3(side, c->x));
    if (along > 0.99f) {
      c->tx = (std::max)(c->tx, f / len);
    } else if (along < 0.01f) {
      if (c->ty == 0) std::memcpy(c->y, side, 12);
      c->ty = (std::max)(c->ty, f / len);
    } else {
      return false;
    }
  }
  return c->tx > 0 && c->ty > 0;
}

class View {
 public:
  static constexpr int kW = 256, kH = 144;
  uint32_t drawn = 0;  // walls put in since begin()

  // min_y: nothing below this height is drawn in the view (a water mirror cut at the surface).
  void begin(const World* w, const Camera& c, float min_y = -1e30f) {
    world_ = w, cam_ = c, min_y_ = min_y, drawn = 0;
    std::fill(z_, z_ + kW * kH, 0.0f);
    if (mark_.size() != w->polys.size()) mark_.assign(w->polys.size(), 0), stamp_ = 0;
    if (++stamp_ == 0) std::fill(mark_.begin(), mark_.end(), 0u), stamp_ = 1;
    list_.clear();
  }
  // A wall that is drawn in this view. All of them first, then finish(): the seams depend on what is drawn.
  void add(int poly) {
    const Poly& p = world_->polys[size_t(poly)];
    if (!(dot3(p.n, cam_.eye) - p.d > 0.01f)) return;
    if (mark_[size_t(poly)] == stamp_) return;
    mark_[size_t(poly)] = stamp_;
    list_.push_back(uint32_t(poly));
  }
  void finish() {
    for (uint32_t p : list_) draw(p);
  }
  // Nothing of the sphere can be seen. False when it reaches the near plane or leaves no pixel (the engine's own test drops it).
  bool hidden(const float* center, float r) const {
    const float d[3] = {center[0] - cam_.eye[0], center[1] - cam_.eye[1], center[2] - cam_.eye[2]};
    const float vx = dot3(d, cam_.x), vy = dot3(d, cam_.y), vz = dot3(d, cam_.z);
    const float front = vz - r;
    if (!(front > cam_.near_z)) return false;
    float x0, x1, y0, y1;
    if (!extent(vx, vz, r, &x0, &x1) || !extent(vy, vz, r, &y0, &y1)) return false;
    const int px0 = clamp((x0 / cam_.tx * 0.5f + 0.5f) * kW, kW), px1 = clamp((x1 / cam_.tx * 0.5f + 0.5f) * kW, kW);
    const int py0 = clamp((y0 / cam_.ty * 0.5f + 0.5f) * kH, kH), py1 = clamp((y1 / cam_.ty * 0.5f + 0.5f) * kH, kH);
    const float need = 1.0f / front * 1.001f;
    const __m128 n4 = _mm_set1_ps(need);
    for (int y = py0; y <= py1; ++y) {
      const float* row = z_ + y * kW;
      int x = px0;
      for (; x + 3 <= px1; x += 4)
        if (_mm_movemask_ps(_mm_cmple_ps(_mm_loadu_ps(row + x), n4))) return false;
      for (; x <= px1; ++x)
        if (row[x] <= need) return false;
    }
    return true;
  }
  const float* image() const { return z_; }  // 1 / view z, 0 = no wall

 private:
  struct V {
    double x, y, z, wy;  // view space, world height
    int src;             // source edge of the edge that starts here, -1: a cut
  };
  // Keeps m >= at.
  static int clip(const V* in, int count, V* out, double V::*m, double at) {
    int n = 0;
    for (int i = 0; i < count; ++i) {
      const V &a = in[i], &b = in[(i + 1) % count];
      const bool ia = a.*m >= at, ib = b.*m >= at;
      if (ia) out[n++] = a;
      if (ia == ib) continue;
      const double t = (at - a.*m) / (b.*m - a.*m);
      out[n++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.wy + (b.wy - a.wy) * t, ib ? a.src : -1};
    }
    return n;
  }
  static int clamp(float v, int n) { return v < 0 ? 0 : v >= float(n) ? n - 1 : int(v); }
  // Range of x / z over a circle of radius r around (x, z), z > r.
  static bool extent(float x, float z, float r, float* lo, float* hi) {
    const float l = std::sqrt(x * x + z * z - r * r);
    const float a = z * l + r * x, b = z * l - r * x;
    if (!(a > 0) || !(b > 0)) return false;
    *lo = (x * l - r * z) / a, *hi = (x * l + r * z) / b;
    return true;
  }
  bool seam(const Edge& e) const {
    if (!e.parts) return false;
    const uint32_t* p = &world_->links[e.link];
    for (uint32_t i = 0; i < e.parts; ++i) {
      const uint32_t n = *p++;
      bool ok = false;
      for (uint32_t k = 0; k < n; ++k) ok = ok || mark_[p[k]] == stamp_;
      if (!ok) return false;
      p += n;
    }
    return true;
  }
  void draw(uint32_t index) {
    const Poly& p = world_->polys[index];
    if (p.count > 60) return;
    V in[64], v[72], cut[72];
    double zmax = -1;
    float top = -1e30f, low = 1e30f;
    for (uint32_t i = 0; i < p.count; ++i) {
      const float* q = &world_->verts[3 * size_t(p.first + i)];
      const float d[3] = {q[0] - cam_.eye[0], q[1] - cam_.eye[1], q[2] - cam_.eye[2]};
      in[i] = {dot3(d, cam_.x), dot3(d, cam_.y), dot3(d, cam_.z), q[1], int(i)};
      zmax = (std::max)(zmax, in[i].z);
      top = (std::max)(top, q[1]), low = (std::min)(low, q[1]);
    }
    const double zn = cam_.near_z;
    if (zmax <= zn || top <= min_y_) return;
    // Cut at the near plane and at the lowest height drawn. A cut is a free edge.
    int n = clip(in, int(p.count), v, &V::z, zn);
    if (low < min_y_) {
      n = clip(v, n, cut, &V::wy, min_y_);
      std::copy(cut, cut + n, v);
    }
    if (n < 3) return;
    double minx = 1e30, maxx = -1e30, miny = 1e30, maxy = -1e30;
    for (int i = 0; i < n; ++i) {
      v[i].x = (v[i].x / v[i].z / cam_.tx * 0.5 + 0.5) * kW;
      v[i].y = (v[i].y / v[i].z / cam_.ty * 0.5 + 0.5) * kH;
      minx = (std::min)(minx, v[i].x), maxx = (std::max)(maxx, v[i].x);
      miny = (std::min)(miny, v[i].y), maxy = (std::max)(maxy, v[i].y);
    }
    if (maxx <= 0 || maxy <= 0 || minx >= kW || miny >= kH) return;
    double area = 0;
    for (int i = 0; i < n; ++i) {
      const V &a = v[i], &b = v[(i + 1) % n];
      area += (a.x - v[0].x) * (b.y - v[0].y) - (b.x - v[0].x) * (a.y - v[0].y);
    }
    if (std::fabs(area) < 1e-3) return;
    const double s = area > 0 ? 1 : -1;
    // Edge i: A x + B y >= C inside; pulled in by half a pixel's reach when free.
    double A[72], B[72], C[72];
    for (int i = 0; i < n; ++i) {
      const V &a = v[i], &b = v[(i + 1) % n];
      A[i] = -s * (b.y - a.y), B[i] = s * (b.x - a.x);
      C[i] = A[i] * a.x + B[i] * a.y;
      const double reach = std::fabs(A[i]) + std::fabs(B[i]);
      C[i] += a.src >= 0 && seam(world_->edges[p.first + uint32_t(a.src)]) ? -1e-4 * reach : 0.5 * reach;
    }
    // 1 / view z is linear on the screen: dot(n, ray) / D.
    const double D = double(p.d) - dot3(p.n, cam_.eye);  // < 0
    const double nx = dot3(p.n, cam_.x) / D, ny = dot3(p.n, cam_.y) / D, nz = dot3(p.n, cam_.z) / D;
    const double gx = nx * cam_.tx * 2 / kW, gy = ny * cam_.ty * 2 / kH;
    const double g0 = nz - nx * cam_.tx - ny * cam_.ty - 0.5 * (std::fabs(gx) + std::fabs(gy));
    const int y0 = (std::max)(0, int(std::ceil(miny - 0.5))), y1 = (std::min)(kH - 1, int(std::floor(maxy - 0.5)));
    bool any = false;
    for (int y = y0; y <= y1; ++y) {
      const double yc = y + 0.5;
      double lo = 0.5, hi = kW - 0.5;
      bool out = false;
      for (int i = 0; i < n && !out; ++i) {
        const double c = C[i] - B[i] * yc;
        if (A[i] > 1e-9) lo = (std::max)(lo, c / A[i]);
        else if (A[i] < -1e-9) hi = (std::min)(hi, c / A[i]);
        else out = c > 0;
      }
      if (out || lo > hi) continue;
      const int x0 = int(std::ceil(lo - 0.5)), x1 = int(std::floor(hi - 0.5));
      if (x0 > x1) continue;
      any = true;
      float* row = z_ + y * kW;
      const float base = float(g0 + gy * yc + gx * 0.5), step = float(gx);
      int x = x0;
      __m128 val = _mm_add_ps(_mm_set1_ps(base), _mm_mul_ps(_mm_set1_ps(step), _mm_set_ps(float(x + 3), float(x + 2), float(x + 1), float(x))));
      const __m128 inc = _mm_set1_ps(4 * step);
      for (; x + 3 <= x1; x += 4) {
        _mm_storeu_ps(row + x, _mm_max_ps(_mm_loadu_ps(row + x), val));
        val = _mm_add_ps(val, inc);
      }
      for (; x <= x1; ++x) row[x] = (std::max)(row[x], base + step * float(x));
    }
    drawn += any;
  }

  const World* world_ = nullptr;
  Camera cam_ = {};
  float min_y_ = -1e30f;
  std::vector<uint32_t> mark_, list_;
  uint32_t stamp_ = 0;
  float z_[kW * kH];
};

}  // namespace core::occluders
