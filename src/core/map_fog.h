#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Explored parts of a set of maps (G2b2, D421, D423, D425). Generic: knows no game. The record holds where the party
// has been (grid cells in world units, per map and floor); the visible area is computed from it when a map is shown,
// so its radius and edge can change without touching the records.
namespace core::map_fog {

constexpr float kCell = 64.0f;  // world units; well under any reveal radius, so the circles join smoothly

struct Key {
  std::string map;  // lower case
  int floor = 0;    // 0 = the map has one floor, else 'A', 'B', ...
  bool operator<(const Key& o) const { return map != o.map ? map < o.map : floor < o.floor; }
  bool operator==(const Key& o) const { return map == o.map && floor == o.floor; }
};
using Cell = std::pair<int16_t, int16_t>;
using Record = std::map<Key, std::set<Cell>>;

inline Key key(const char* map, int floor) {
  Key k;
  k.map = map;
  for (char& c : k.map)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
  k.floor = floor;
  return k;
}

inline int16_t cell_of(float v) {
  return static_cast<int16_t>(std::clamp(std::floor(v / kCell), -32768.0f, 32767.0f));
}
inline float cell_center(int16_t c) { return (static_cast<float>(c) + 0.5f) * kCell; }

// True when the cell is new. Positions that are not numbers are refused.
inline bool visit(Record& r, const Key& k, float x, float z) {
  if (!std::isfinite(x) || !std::isfinite(z)) return false;
  return r[k].insert({cell_of(x), cell_of(z)}).second;
}

// Floor of height y for a map whose limits (descending) and letters (one more than limits, top first) are given.
inline int floor_at(const float* limits, int n, const char* letters, float y) {
  for (int i = 0; i < n; ++i)
    if (y > limits[i]) return letters[i];
  return letters[n];
}

// ---- File: "MAPSEEN1", u32 maps, then per map: u8 name length, name, u8 floor, u32 cells, cells (i16 x, i16 z) ----

constexpr char kMagic[8] = {'M', 'A', 'P', 'S', 'E', 'E', 'N', '1'};

inline std::vector<uint8_t> write(const Record& r) {
  std::vector<uint8_t> o(kMagic, kMagic + sizeof kMagic);
  auto num = [&o](uint32_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  num(static_cast<uint32_t>(r.size()), 4);
  for (const auto& [k, cells] : r) {
    const size_t len = std::min<size_t>(k.map.size(), 255);
    num(static_cast<uint32_t>(len), 1);
    o.insert(o.end(), k.map.begin(), k.map.begin() + static_cast<ptrdiff_t>(len));
    num(static_cast<uint32_t>(k.floor), 1);
    num(static_cast<uint32_t>(cells.size()), 4);
    for (const Cell& c : cells) num(static_cast<uint16_t>(c.first), 2), num(static_cast<uint16_t>(c.second), 2);
  }
  return o;
}

// False (and an empty record) when the data is not ours or is cut. end (optional) = first byte after the record.
inline bool read(const std::vector<uint8_t>& d, Record* out, size_t* end = nullptr) {
  out->clear();
  size_t at = sizeof kMagic;
  if (d.size() < at + 4 || std::memcmp(d.data(), kMagic, at) != 0) return false;
  auto num = [&d, &at](int bytes) {
    uint32_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= static_cast<uint32_t>(d[at++]) << (8 * i);
    return v;
  };
  Record r;
  for (uint32_t maps = num(4); maps; --maps) {
    if (d.size() - at < 1) return false;
    const size_t len = num(1);
    if (d.size() - at < len + 5) return false;
    Key k;
    k.map.assign(reinterpret_cast<const char*>(d.data()) + at, len);
    at += len;
    k.floor = static_cast<int>(num(1));
    const uint32_t n = num(4);
    if ((d.size() - at) / 4 < n) return false;
    std::set<Cell>& cells = r[k];
    for (uint32_t i = 0; i < n; ++i) {
      const int16_t x = static_cast<int16_t>(num(2));
      cells.insert({x, static_cast<int16_t>(num(2))});
    }
  }
  *out = std::move(r);
  if (end) *end = at;
  return true;
}

// ---- Visible area ----

// Reveal radius in image pixels: `pixels`, but never less than `units` of the world (maps drawn at a large scale).
inline float radius(float units_per_pixel, float pixels, float units) {
  return units_per_pixel > 0 ? std::max(pixels, units / units_per_pixel) : pixels;
}

// Distance in pixels from every pixel to the nearest point (exact; Felzenszwalb-Huttenlocher), 1e9 without points.
inline std::vector<float> distance(int w, int h, const std::vector<std::pair<int, int>>& points) {
  constexpr float kFar = 1e18f;
  std::vector<float> f(static_cast<size_t>(w) * h, kFar);
  bool any = false;
  for (const auto& [x, y] : points)
    if (x >= 0 && y >= 0 && x < w && y < h) f[static_cast<size_t>(y) * w + x] = 0, any = true;
  if (!any) {
    std::fill(f.begin(), f.end(), 1e9f);
    return f;
  }
  const int m = std::max(w, h);
  std::vector<double> in(m), z(static_cast<size_t>(m) + 1);
  std::vector<int> v(m);
  auto pass = [&](float* p, int n, int step) {
    int k = -1;
    for (int q = 0; q < n; ++q) {
      in[q] = p[static_cast<ptrdiff_t>(q) * step];
      if (in[q] >= kFar) continue;  // no parabola here
      double s = -1e30;
      while (k >= 0) {
        const int r = v[k];
        s = ((in[q] + static_cast<double>(q) * q) - (in[r] + static_cast<double>(r) * r)) / (2.0 * (q - r));
        if (s > z[k]) break;
        --k;
      }
      v[++k] = q;
      z[k] = k ? s : -1e30;
    }
    if (k < 0) return;
    for (int q = 0, j = 0; q < n; ++q) {
      while (j < k && z[j + 1] < q) ++j;
      p[static_cast<ptrdiff_t>(q) * step] = static_cast<float>(static_cast<double>(q - v[j]) * (q - v[j]) + in[v[j]]);
    }
  };
  for (int x = 0; x < w; ++x) pass(&f[x], h, w);
  for (int y = 0; y < h; ++y) pass(&f[static_cast<size_t>(y) * w], w, 1);
  for (float& d : f) d = std::sqrt(d);
  return f;
}

constexpr float kSoft = 7.0f;   // width of the edge, pixels
constexpr float kRough = 4.0f;  // how far the edge wanders from the circle, pixels

// Alpha per pixel: 255 near the points, 0 beyond `radius`, with a soft uneven edge inside it. The unevenness belongs
// to the image position, so the edge stays the same from one opening to the next.
inline std::vector<uint8_t> reveal(int w, int h, const std::vector<std::pair<int, int>>& points, float radius) {
  constexpr int kGrid = 20;
  const std::vector<float> d = distance(w, h, points);
  auto hash = [](int x, int y) {
    uint32_t n = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return static_cast<float>((n ^ (n >> 16)) & 0xffff) / 65535.0f;
  };
  std::vector<uint8_t> a(d.size());
  for (int y = 0; y < h; ++y) {
    float v = static_cast<float>(y % kGrid) / kGrid;
    v = v * v * (3 - 2 * v);
    for (int x = 0; x < w; ++x) {
      const size_t i = static_cast<size_t>(y) * w + x;
      if (d[i] >= radius) continue;
      if (d[i] <= radius - kSoft - kRough) {
        a[i] = 255;
        continue;
      }
      float u = static_cast<float>(x % kGrid) / kGrid;
      u = u * u * (3 - 2 * u);
      const int gx = x / kGrid, gy = y / kGrid;
      const float n = (hash(gx, gy) * (1 - u) + hash(gx + 1, gy) * u) * (1 - v) +
                      (hash(gx, gy + 1) * (1 - u) + hash(gx + 1, gy + 1) * u) * v;
      const float t = std::clamp((radius - n * kRough - d[i]) / kSoft, 0.0f, 1.0f);
      a[i] = static_cast<uint8_t>(t * t * (3 - 2 * t) * 255 + 0.5f);
    }
  }
  return a;
}

}  // namespace core::map_fog
