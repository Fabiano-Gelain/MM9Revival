#pragma once
// Smooth vertex normals for flat world geometry drawn as pre-transformed triangles (F5.6b2, D244). The renderer sees
// only screen vertices; each receiver triangle is rebuilt in world space. The grid keeps, for the whole world, one
// entry per vertex position (positions within `tol` world units are one) holding the area-weighted normals of the
// faces that touch it, summed in up to 3 groups split by the crease angle; each face is added once (a set of faces
// by their three entries). A vertex's smooth normal is its group nearest its own face: terrain gets continuous
// light, walls and cliff edges keep hard edges. World geometry is static: the grid lives until the world changes or
// it is full (then it starts again).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace core::smooth_normals {

class Grid {
 public:
  // cell: world units per cell (> 2 * tol); positions / faces: capacity before the grid refuses more.
  // Defaults sized for a 2560x1440 view walking a whole outdoor map (session 5: 21k positions in one view at once):
  // ~18 MB.
  explicit Grid(float cell = 8.0f, size_t positions = 1 << 17, size_t faces = 1 << 18)
      : cell_(cell), inv_cell_(1.0f / cell) {
    size_t b = 1;
    while (b < positions) b <<= 1;
    head_.assign(b, kNone);
    pos_.resize(positions);
    ent_.resize(positions);
    size_t f = 1;
    while (f < faces * 2) f <<= 1;
    faces_.assign(f, FaceKey{kNone, kNone, kNone});
    face_cap_ = faces;
  }

  // Positions within tol are one vertex; a face joins the vertex's group whose direction is within the crease
  // (cos_crease), else starts a new group (at most 3; more are merged into the nearest).
  void configure(float tol, float cos_crease) { tol_ = tol, cos_crease_ = cos_crease; }
  void clear() {
    std::fill(head_.begin(), head_.end(), kNone);
    std::fill(faces_.begin(), faces_.end(), FaceKey{kNone, kNone, kNone});
    n_ = 0, nf_ = 0;
  }
  size_t size() const { return n_; }
  size_t faces() const { return nf_; }
  bool full() const { return n_ >= ent_.size() || nf_ >= face_cap_; }

  // Entry of the position p (created when new); -1 when the grid is full.
  int vertex(const float p[3]) {
    const int f = find(p);
    if (f >= 0) return f;
    if (n_ >= ent_.size()) return -1;
    const uint32_t b = bucket(cell_of(p[0]), cell_of(p[1]), cell_of(p[2]));
    Pos& q = pos_[n_];
    std::memcpy(q.p, p, sizeof q.p);
    q.next = head_[b];
    ent_[n_].groups = 0;
    head_[b] = static_cast<uint32_t>(n_);
    return static_cast<int>(n_++);
  }

  // Stored position of entry id (as first seen).
  const float* position(int id) const { return pos_[id].p; }

  // A face by its three entries and area-weighted normal: added to each corner once (false when already there,
  // degenerate, or the face set is full).
  bool add_face(int a, int b, int c, const float n[3]) {
    if (a < 0 || b < 0 || c < 0 || a == b || b == c || a == c) return false;
    const float ln = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(ln > 0)) return false;
    if (!insert_face(a, b, c)) return false;
    const float u[3] = {n[0] / ln, n[1] / ln, n[2] / ln};
    add_to(ent_[a], n, u), add_to(ent_[b], n, u), add_to(ent_[c], n, u);
    return true;
  }

  // Smooth unit normal of entry id for a face of unit normal `face`: the group nearest `face`, if within the crease.
  // False when none (out = face).
  bool normal(int id, const float face[3], float out[3]) const {
    int best = -1;
    float bd = -2;
    if (id >= 0 && static_cast<size_t>(id) < n_) {
      const Entry& e = ent_[id];
      for (int g = 0; g < e.groups; ++g) {
        const float d = dot(e.u[g], face);
        if (d > bd) bd = d, best = g;
      }
      if (best >= 0 && bd >= cos_crease_) {
        std::memcpy(out, e.u[best], 3 * sizeof(float));
        return true;
      }
    }
    std::memcpy(out, face, 3 * sizeof(float));
    return false;
  }

  // Area-weighted normal (|n| = 2 x area) turned toward eye. False when degenerate.
  static bool face_normal(const float a[3], const float b[3], const float c[3], const float eye[3], float n[3]) {
    const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    n[0] = u[1] * v[2] - u[2] * v[1];
    n[1] = u[2] * v[0] - u[0] * v[2];
    n[2] = u[0] * v[1] - u[1] * v[0];
    const float l2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    if (!(l2 > 1e-8f)) return false;
    const float d = n[0] * (eye[0] - a[0]) + n[1] * (eye[1] - a[1]) + n[2] * (eye[2] - a[2]);
    if (d < 0) n[0] = -n[0], n[1] = -n[1], n[2] = -n[2];
    return true;
  }

 private:
  static constexpr uint32_t kNone = 0xffffffffu;
  static constexpr int kGroups = 3;
  struct Pos {  // compact (16 bytes): what a lookup walks
    float p[3];
    uint32_t next;
  };
  struct Entry {
    float g[kGroups][3];  // area-weighted normal sums
    float u[kGroups][3];  // their unit directions
    int groups;
  };
  struct FaceKey {
    uint32_t a, b, c;  // sorted entries
  };
  static float dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
  void add_to(Entry& e, const float n[3], const float u[3]) {
    int best = -1;
    float bd = -2;
    for (int g = 0; g < e.groups; ++g) {
      const float d = dot(e.u[g], u);
      if (d > bd) bd = d, best = g;
    }
    if (best < 0 || (bd < cos_crease_ && e.groups < kGroups)) {
      best = e.groups++;
      e.g[best][0] = e.g[best][1] = e.g[best][2] = 0;
    }
    float* s = e.g[best];
    for (int k = 0; k < 3; ++k) s[k] += n[k];
    const float l = std::sqrt(dot(s, s));
    for (int k = 0; k < 3; ++k) e.u[best][k] = l > 0 ? s[k] / l : 0.0f;
  }
  bool insert_face(int a, int b, int c) {
    uint32_t k[3] = {static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(c)};
    if (k[0] > k[1]) std::swap(k[0], k[1]);
    if (k[1] > k[2]) std::swap(k[1], k[2]);
    if (k[0] > k[1]) std::swap(k[0], k[1]);
    const uint32_t mask = static_cast<uint32_t>(faces_.size() - 1);
    for (uint32_t i = mix(k[0] * 0x9e3779b1u ^ k[1] * 0x85ebca6bu ^ k[2] * 0xc2b2ae35u) & mask;; i = (i + 1) & mask) {
      FaceKey& f = faces_[i];
      if (f.a == kNone) {
        if (nf_ >= face_cap_) return false;
        f = FaceKey{k[0], k[1], k[2]};
        ++nf_;
        return true;
      }
      if (f.a == k[0] && f.b == k[1] && f.c == k[2]) return false;
    }
  }
  // The stored position within tol of p (cells around p only where p is within tol of a cell border).
  int find(const float p[3]) const {
    int c[3], lo[3], hi[3];
    bool one = true;
    for (int k = 0; k < 3; ++k) {
      const float q = (p[k] + kShift) * inv_cell_;
      c[k] = ifloor(q);
      const float f = (q - static_cast<float>(c[k])) * cell_;  // distance into the cell
      lo[k] = c[k] - (f < tol_ ? 1 : 0);
      hi[k] = c[k] + (cell_ - f < tol_ ? 1 : 0);
      one = one && lo[k] == c[k] && hi[k] == c[k];
    }
    const float tol2 = tol_ * tol_;
    if (one) return find_in(c[0], c[1], c[2], p, tol2);
    for (int x = lo[0]; x <= hi[0]; ++x)
      for (int y = lo[1]; y <= hi[1]; ++y)
        for (int z = lo[2]; z <= hi[2]; ++z) {
          const int i = find_in(x, y, z, p, tol2);
          if (i >= 0) return i;
        }
    return -1;
  }
  int find_in(int x, int y, int z, const float p[3], float tol2) const {
    for (uint32_t i = head_[bucket(x, y, z)]; i != kNone; i = pos_[i].next) {
      const Pos& e = pos_[i];
      const float dx = e.p[0] - p[0], dy = e.p[1] - p[1], dz = e.p[2] - p[2];
      if (dx * dx + dy * dy + dz * dz <= tol2) return static_cast<int>(i);
    }
    return -1;
  }
  static int ifloor(float q) {
    const int i = static_cast<int>(q);
    return q < static_cast<float>(i) ? i - 1 : i;
  }
  // Cells are shifted by an odd amount so vertices on round coordinates (grid-built terrain) sit inside a cell, not on
  // its border (which would make a lookup probe 8 cells).
  static constexpr float kShift = 3.37f;
  int cell_of(float v) const { return ifloor((v + kShift) * inv_cell_); }
  static uint32_t mix(uint32_t h) {
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
  }
  uint32_t bucket(int x, int y, int z) const {
    return mix(static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^
               static_cast<uint32_t>(z) * 83492791u) &
           static_cast<uint32_t>(head_.size() - 1);
  }
  float cell_, inv_cell_;
  float tol_ = 1.0f, cos_crease_ = 0.5f;
  std::vector<uint32_t> head_;
  std::vector<Pos> pos_;
  std::vector<Entry> ent_;
  std::vector<FaceKey> faces_;
  size_t face_cap_ = 0;
  size_t n_ = 0, nf_ = 0;
};

// Unit normal -> D3DCOLOR RGB (x, y, z as R, G, B: n * 127.5 + 127.5), alpha kept from `spec` (vertex fog).
inline uint32_t pack_normal(const float n[3], uint32_t spec) {
  uint32_t c[3];
  for (int k = 0; k < 3; ++k) {
    float v = n[k] * 127.5f + 127.5f;
    v = v < 0 ? 0 : v > 255 ? 255 : v;
    c[k] = static_cast<uint32_t>(v + 0.5f) > 255 ? 255 : static_cast<uint32_t>(v + 0.5f);
  }
  return (spec & 0xff000000u) | c[0] << 16 | c[1] << 8 | c[2];
}

}  // namespace core::smooth_normals
