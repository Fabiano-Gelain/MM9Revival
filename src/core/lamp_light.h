#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace core::lamp_light {

// Map lamps per pixel on models (F5.6d2, D391-D393; docs/research/point_lights.md): the engine's per-vertex model
// light (core/model_light.h) is split. The vertex diffuse keeps the base (light grid / sun, times the object color,
// plus the add, clamped at 255); the lights the engine picked for the model are added per pixel from the vertex's
// model-space position and normal, carried beside the draw vertex (a "side vertex", keyed by the draw vertex's
// address and checked by its x y z rhw), and from a per-frame table of light sets (one per lit model piece). The
// pixel then gets the soft knee instead of the engine's clip at 255.
//
// Modes: 0 = engine (one direction per model from its center, falloff 1 - d^2/r^2, cut at r: at a vertex this is
// the engine's own light term); 1 = soft (direction from the pixel to the light, falloff 1 / (1 + atten d^2/r^2)
// faded to 0 at r by (1 - (d^2/r^2)^2)^2, times the lights scale).

constexpr int kSetLights = 8;  // lights per set (engine MaxModelLights is 5)

// GPU layout (float4 rows, StructuredBuffer element): keep in step with the pixel shader's LampSet.
struct Light {
  float pos[3];
  float inv_r2;
  float color[3];  // 0..255
  float r2;
  float dir[3];  // unit, model center -> light (mode 0)
  float pad;     // mode 1: 0 = the set's atten, else this light's atten + 1 (party light, F5.6d3)
};
struct Set {
  float obj[3];  // object color / 255
  float count;
  float knee;    // 255 = hard clip
  float atten;
  float scale;   // lights scale (mode 1)
  float mode;
  Light l[kSetLights];
};
static_assert(sizeof(Light) == 48 && sizeof(Set) == 32 + 48 * kSetLights, "GPU layout");

// The 32 bytes added after a game draw vertex (pseudo-FVF bit, ddraw11 kFvfLamp): TEXCOORD3 = position + set,
// TEXCOORD4 = normal + weight. set < 0: no lamps for this vertex. The weight (1 with a side vertex, 0 without) is
// interpolated: a triangle mixing both (a vertex the engine rewrote) fades between the lamp and the plain light.
struct Side {
  float pos[3];
  float set;
  float n[3];
  float w;
};
static_assert(sizeof(Side) == 32, "side vertex");

// Soft clip (same curve as core::model_light::soft_clip).
inline float knee_clip(float v, float knee) {
  if (knee >= 255.0f) return v > 255.0f ? 255.0f : v;
  if (v <= knee) return v;
  const float room = 255.0f - knee;
  return knee + room * (1.0f - std::exp(-(v - knee) / room));
}

// The lamps' light at a model-space point with normal n (not normalized here), 0..255 units, before the object
// color. Mirrors the pixel shader's lamp_sum.
inline void lamp_sum(const Set& s, const float p[3], const float n[3], float out[3]) {
  out[0] = out[1] = out[2] = 0.0f;
  const int count = static_cast<int>(s.count);
  for (int i = 0; i < count && i < kSetLights; ++i) {
    const Light& l = s.l[i];
    const float dx = p[0] - l.pos[0], dy = p[1] - l.pos[1], dz = p[2] - l.pos[2];
    const float d2 = (dz * dz + dy * dy) + dx * dx;
    if (d2 >= l.r2) continue;
    float f;
    if (s.mode < 0.5f) {
      const float ndl = (l.dir[2] * n[2] + l.dir[1] * n[1]) + l.dir[0] * n[0];
      if (ndl <= 0.0f) continue;
      f = (1.0f - l.inv_r2 * d2) * ndl;
    } else {
      const float len = std::sqrt(d2);
      if (len <= 1e-6f) continue;
      const float ndl = -(dx * n[0] + dy * n[1] + dz * n[2]) / len;
      if (ndl <= 0.0f) continue;
      const float q = d2 * l.inv_r2, w = 1.0f - q * q, at = l.pad > 0.0f ? l.pad - 1.0f : s.atten;
      f = ndl / (1.0f + at * q) * (w * w) * s.scale;
    }
    out[0] += l.color[0] * f;
    out[1] += l.color[1] * f;
    out[2] += l.color[2] * f;
  }
}

// A pixel's light: base (vertex diffuse, 0..255) + lamps x object color, then the knee. Returns 0..255.
inline void pixel(const Set& s, const float base[3], const float p[3], const float n[3], float out[3]) {
  float sum[3];
  lamp_sum(s, p, n, sum);
  for (int c = 0; c < 3; ++c) out[c] = knee_clip(base[c] + sum[c] * s.obj[c], s.knee);
}

// Side vertices of this frame by draw-vertex address (open addressing, generation stamps: no clearing per frame).
// A lookup also compares the draw vertex's x y z rhw with the ones stored, so an address the engine reused for
// another vertex (world polygon, effect) is not taken for a lamp vertex.
class Store {
 public:
  explicit Store(uint32_t bits = 16) : mask_((1u << bits) - 1), slots_(size_t(1) << bits) {}
  void new_frame() {
    if (++gen_ == 0) {
      for (Slot& s : slots_) s.gen = 0;
      gen_ = 1;
    }
    used_ = 0;
    lo_ = ~uintptr_t(0), hi_ = 0;
  }
  // Stores (or replaces) the side vertex of the draw vertex at addr (its first 16 bytes are x y z rhw).
  bool put(const void* addr, const Side& side) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    Slot* s = find(a, true);
    if (!s) {
      ++full_;
      return false;
    }
    if (s->gen != gen_) {
      s->gen = gen_, s->key = a;
      ++used_;
    }
    std::memcpy(s->xyzw, addr, sizeof s->xyzw);
    s->side = side;
    if (a < lo_) lo_ = a;
    if (a > hi_) hi_ = a;
    return true;
  }
  // The side vertex of the draw vertex at addr, or null (none, or the bytes changed since).
  const Side* get(const void* addr) const {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    if (!used_ || a < lo_ || a > hi_) return nullptr;
    const Slot* s = const_cast<Store*>(this)->find(a, false);
    if (!s || std::memcmp(s->xyzw, addr, sizeof s->xyzw) != 0) return nullptr;
    return &s->side;
  }
  // Debug (meter): 0 = address not stored, 1 = stored but its x y z rhw differ now (stored ones in xyzw), 2 = found.
  int probe(const void* addr, float xyzw[4]) const {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    if (!used_ || a < lo_ || a > hi_) return 0;
    const Slot* s = const_cast<Store*>(this)->find(a, false);
    if (!s) return 0;
    std::memcpy(xyzw, s->xyzw, sizeof s->xyzw);
    return std::memcmp(s->xyzw, addr, sizeof s->xyzw) == 0 ? 2 : 1;
  }
  bool any_in(const void* p, size_t bytes) const {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    return used_ && a <= hi_ && a + bytes > lo_;
  }
  uint32_t used() const { return used_; }
  uint64_t full() const { return full_; }

 private:
  struct Slot {
    uintptr_t key = 0;
    uint32_t gen = 0;
    float xyzw[4] = {};
    Side side = {};
  };
  Slot* find(uintptr_t a, bool insert) {
    if (insert && used_ * 4 >= (mask_ + 1) * 3) {  // 75% full: refuse new keys (a replacement is still found)
      Slot* s = find(a, false);
      return s;
    }
    uint32_t h = static_cast<uint32_t>(a >> 5) * 2654435761u;
    for (uint32_t i = 0; i <= mask_; ++i) {
      Slot& s = slots_[(h + i) & mask_];
      if (s.gen != gen_) return insert ? &s : nullptr;
      if (s.key == a) return &s;
    }
    return nullptr;
  }
  uint32_t mask_;
  std::vector<Slot> slots_;
  uint32_t gen_ = 1, used_ = 0;
  uint64_t full_ = 0;
  uintptr_t lo_ = ~uintptr_t(0), hi_ = 0;
};

// Store with the slots of one 4 KB page of draw vertices side by side: vertices are written and read in address order, so
// neighbours share cache lines (Store spreads them over its whole table). An address whose place is taken (vertices less
// than 32 bytes apart) or whose page found no room goes to a plain Store; answers are the same as Store's.
class PagedStore {
 public:
  explicit PagedStore(bool paged = true, uint32_t blocks = 512, uint32_t over_bits = 0)
      : over_(over_bits ? over_bits : paged ? 14 : 16), blocks_(paged ? blocks : 0),
        slots_(size_t(paged ? blocks : 0) * kPerPage), dir_(paged ? kDir : 0) {}
  void new_frame() {
    over_.new_frame();
    if (++gen_ == 0) {
      for (Slot& s : slots_) s.gen = 0;
      for (Dir& d : dir_) d.gen = 0;
      gen_ = 1;
    }
    used_ = next_ = 0;
    last_put_ = last_get_ = Dir();
    lo_ = ~uintptr_t(0), hi_ = 0;
  }
  bool put(const void* addr, const Side& side) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    Slot* s = place(a, last_put_, true);
    if (!s || (s->gen == gen_ && s->key != a)) {
      if (!over_.put(addr, side)) return false;
    } else {
      if (s->gen != gen_) s->gen = gen_, s->key = a, ++used_;
      std::memcpy(s->xyzw, addr, sizeof s->xyzw);
      s->side = side;
    }
    if (a < lo_) lo_ = a;
    if (a > hi_) hi_ = a;
    return true;
  }
  const Side* get(const void* addr) const {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    if (a < lo_ || a > hi_) return nullptr;
    const Slot* s = place(a, last_get_, false);
    if (s && s->gen == gen_ && s->key == a) return std::memcmp(s->xyzw, addr, sizeof s->xyzw) == 0 ? &s->side : nullptr;
    return over_.used() ? over_.get(addr) : nullptr;
  }
  int probe(const void* addr, float xyzw[4]) const {
    const uintptr_t a = reinterpret_cast<uintptr_t>(addr);
    if (a < lo_ || a > hi_) return 0;
    const Slot* s = place(a, last_get_, false);
    if (!s || s->gen != gen_ || s->key != a) return over_.probe(addr, xyzw);
    std::memcpy(xyzw, s->xyzw, sizeof s->xyzw);
    return std::memcmp(s->xyzw, addr, sizeof s->xyzw) == 0 ? 2 : 1;
  }
  // False: no address in the range is stored. True: one may be.
  bool any_in(const void* p, size_t bytes) const {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (!bytes || a > hi_ || a + bytes <= lo_) return false;
    if (over_.used()) return true;
    for (uintptr_t g = a >> kPageBits; g <= (a + bytes - 1) >> kPageBits; ++g)
      if (place(g << kPageBits, last_get_, false)) return true;
    return false;
  }
  uint32_t used() const { return used_ + over_.used(); }
  uint32_t over_used() const { return over_.used(); }
  uint64_t full() const { return over_.full(); }

 private:
  static constexpr uint32_t kPageBits = 12, kGrainBits = 5, kPerPage = 1u << (kPageBits - kGrainBits), kDir = 2048;
  struct Slot {
    uintptr_t key = 0;
    uint32_t gen = 0;
    float xyzw[4] = {};
    Side side = {};
  };
  struct Dir {
    uintptr_t page = 0;
    uint32_t gen = 0, block = 0;
  };
  Slot* place(uintptr_t a, Dir& last, bool insert) const {
    const uintptr_t page = a >> kPageBits;
    if (last.gen != gen_ || last.page != page) {
      if (!blocks_) return nullptr;
      uint32_t h = static_cast<uint32_t>(page) * 2654435761u >> 21;  // kDir entries, at most half used
      while (dir_[h].gen == gen_ && dir_[h].page != page) h = (h + 1) & (kDir - 1);
      if (dir_[h].gen != gen_) {
        if (!insert || next_ >= blocks_ || next_ >= kDir / 2) return nullptr;
        dir_[h].page = page, dir_[h].gen = gen_, dir_[h].block = next_++;
      }
      last = dir_[h];
    }
    return &slots_[size_t(last.block) * kPerPage + ((a >> kGrainBits) & (kPerPage - 1))];
  }
  Store over_;
  uint32_t blocks_;
  mutable std::vector<Slot> slots_;
  mutable std::vector<Dir> dir_;
  mutable uint32_t next_ = 0;
  mutable Dir last_put_, last_get_;
  uint32_t gen_ = 1, used_ = 0;
  uintptr_t lo_ = ~uintptr_t(0), hi_ = 0;
};

// A screen-clipped polygon's new vertex (x, y) from the input polygon (fan, screen positions + rhw + side): the fan
// triangle holding it (largest smallest weight, as core::sun_rule::clipped_share), perspective-correct weights
// (each screen weight x its rhw), normal renormalized. False when no input has a side vertex.
struct ClipIn {
  float x, y, rhw;
  const Side* side;  // null: none
};
inline bool clip_side(const ClipIn* in, int n, float x, float y, float rhw, Side& out) {
  int with = -1;
  for (int i = 0; i < n; ++i)
    if (in[i].side) {
      if (with < 0) with = i;
      if (in[i].x == x && in[i].y == y) {
        out = *in[i].side;
        return true;
      }
    }
  if (with < 0) return false;
  double best = -1e30, w[3] = {1, 0, 0};
  int bi = -1;
  for (int i = 1; i + 1 < n; ++i) {
    const ClipIn &a = in[0], &b = in[i], &c = in[i + 1];
    const double d = double(b.x - a.x) * (c.y - a.y) - double(c.x - a.x) * (b.y - a.y);
    if (std::fabs(d) < 1e-9) continue;
    const double wb = (double(x - a.x) * (c.y - a.y) - double(c.x - a.x) * (y - a.y)) / d;
    const double wc = (double(b.x - a.x) * (y - a.y) - double(x - a.x) * (b.y - a.y)) / d;
    const double wa = 1 - wb - wc;
    const double lo = std::fmin(wa, std::fmin(wb, wc));
    if (lo > best) best = lo, bi = i, w[0] = wa, w[1] = wb, w[2] = wc;
  }
  out = *in[with].side;
  if (bi < 0) return true;
  const ClipIn* t[3] = {&in[0], &in[bi], &in[bi + 1]};
  double pw[3], sum = 0;
  for (int k = 0; k < 3; ++k) {
    if (!t[k]->side) return true;  // mixed polygon: keep the first side vertex as is
    pw[k] = std::fmax(0.0, std::fmin(1.0, w[k])) * (t[k]->rhw > 0 ? t[k]->rhw : 1.0f);
    sum += pw[k];
  }
  if (!(sum > 0)) return true;
  (void)rhw;
  float nl = 0;
  for (int c = 0; c < 3; ++c) {
    double p = 0, nn = 0;
    for (int k = 0; k < 3; ++k) p += pw[k] * t[k]->side->pos[c], nn += pw[k] * t[k]->side->n[c];
    out.pos[c] = static_cast<float>(p / sum);
    out.n[c] = static_cast<float>(nn / sum);
    nl += out.n[c] * out.n[c];
  }
  nl = std::sqrt(nl);
  if (nl > 1e-6f)
    for (float& v : out.n) v /= nl;
  return true;
}

}  // namespace core::lamp_light
