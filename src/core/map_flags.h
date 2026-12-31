#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "core/map_fog.h"

// Flags with notes on a set of maps (G2b3, D422, D426, D428, D438). Generic: knows no game. Positions are world
// units, so they stay right at any zoom; notes are one line of Windows-1252 text.
namespace core::map_flags {

constexpr int kColors = 8;
constexpr size_t kMaxNote = 40;   // letters (D441)
constexpr size_t kMaxFlags = 4096;

struct Flag {
  map_fog::Key key;  // map and floor
  float x = 0, z = 0;
  int color = 0;
  std::string note;
  bool operator==(const Flag& o) const {
    return key == o.key && x == o.x && z == o.z && color == o.color && note == o.note;
  }
};
using Flags = std::vector<Flag>;

// ---- File: a tail after the explored areas (map_fog.h), so files without it stay valid: "MAPFLAG1", u32 count, then
// per flag: u8 name length, name, u8 floor, f32 x, f32 z, u8 color, u8 note length, note ----

constexpr char kMagic[8] = {'M', 'A', 'P', 'F', 'L', 'A', 'G', '1'};

inline void append(const Flags& f, std::vector<uint8_t>* o) {
  if (f.empty()) return;
  o->insert(o->end(), kMagic, kMagic + sizeof kMagic);
  auto raw = [o](const void* p, size_t n) {
    const uint8_t* b = static_cast<const uint8_t*>(p);
    o->insert(o->end(), b, b + n);
  };
  auto text = [o, &raw](const std::string& s) {
    const size_t n = std::min<size_t>(s.size(), 255);
    o->push_back(static_cast<uint8_t>(n));
    raw(s.data(), n);
  };
  const uint32_t count = static_cast<uint32_t>(f.size());
  raw(&count, 4);
  for (const Flag& a : f) {
    text(a.key.map);
    o->push_back(static_cast<uint8_t>(a.key.floor));
    raw(&a.x, 4), raw(&a.z, 4);
    o->push_back(static_cast<uint8_t>(a.color));
    text(a.note);
  }
}

// Reads the tail that starts at `at`. No tail = no flags (true); damaged = no flags (false).
inline bool read(const std::vector<uint8_t>& d, size_t at, Flags* out) {
  out->clear();
  if (at >= d.size()) return true;
  auto take = [&d, &at](void* p, size_t n) {
    if (d.size() - at < n) return false;
    if (n) std::memcpy(p, d.data() + at, n);
    at += n;
    return true;
  };
  auto text = [&take](std::string* s) {
    uint8_t n = 0;
    if (!take(&n, 1)) return false;
    s->assign(n, ' ');
    return take(s->data(), n);
  };
  char magic[sizeof kMagic];
  uint32_t count = 0;
  if (!take(magic, sizeof magic) || std::memcmp(magic, kMagic, sizeof magic) != 0 || !take(&count, 4)) return false;
  Flags f;
  for (; count; --count) {
    Flag a;
    uint8_t floor = 0, color = 0;
    if (!text(&a.key.map) || !take(&floor, 1) || !take(&a.x, 4) || !take(&a.z, 4) || !take(&color, 1) || !text(&a.note))
      return false;
    if (color >= kColors || !std::isfinite(a.x) || !std::isfinite(a.z)) return false;
    a.key.floor = floor, a.color = color;
    f.push_back(std::move(a));
  }
  *out = std::move(f);
  return true;
}

// ---- World point <-> continuous image point (map_view.h world_to_image without its rounding) ----

inline void to_image(const int32_t box[4], int w, int h, bool flipped, float x, float z, float* px, float* py) {
  const float ax = std::fabs(static_cast<float>(box[0])), az = std::fabs(static_cast<float>(box[2]));
  const float a = (x + ax) * static_cast<float>(w) / (ax + static_cast<float>(box[1]));
  const float b = (z + az) * static_cast<float>(h) / (az + static_cast<float>(box[3]));
  *px = flipped ? static_cast<float>(w) - a : a;
  *py = flipped ? b : static_cast<float>(h) - b;
}
inline void to_world(const int32_t box[4], int w, int h, bool flipped, float px, float py, float* x, float* z) {
  const float ax = std::fabs(static_cast<float>(box[0])), az = std::fabs(static_cast<float>(box[2]));
  const float a = flipped ? static_cast<float>(w) - px : px, b = flipped ? py : static_cast<float>(h) - py;
  *x = a * (ax + static_cast<float>(box[1])) / static_cast<float>(w) - ax;
  *z = b * (az + static_cast<float>(box[3])) / static_cast<float>(h) - az;
}

// ---- The flag's picture: 20x22 pixels, its point (the pole's foot) at kFootX, kFootY ----

constexpr int kW = 20, kH = 22, kFootX = 3, kFootY = 21;

// Approved look (D428, D430): '#' outline, 'w' 'v' wood, 'a'-'c' gold, digits = cloth shade in fifths of the color.
inline const char* picture() {
  return "..##................"
         ".#ab#..............."
         ".#bc#......#####...."
         ".#wv###..##46678#..."
         ".#wv765##34556777#.."
         ".#wv76543345567776#."
         ".#wv76543344567776#."
         ".#wv66443334567776#."
         ".#wv65543334566776#."
         ".#wv65433334466766#."
         ".#wv65443234466676#."
         ".#wv65433334###666#."
         ".#wv6543323#...##6#."
         ".#wv#######......#.."
         ".#wv#..............."
         ".#wv#..............."
         ".#wv#..............."
         ".#wv#..............."
         ".#wv#..............."
         ".#wv#..............."
         ".#wv#..............."
         "..##................";
}

constexpr uint32_t kOutline = 0xff341806;

inline uint32_t pixel(int color, int x, int y) {
  static constexpr int kCloth[kColors][3] = {{176, 34, 24},  {44, 66, 150},  {188, 156, 108}, {50, 108, 44},
                                             {204, 112, 28}, {104, 52, 124}, {36, 118, 118},  {196, 104, 120}};
  static constexpr int kLight[3] = {250, 232, 190};
  const char c = picture()[y * kW + x];
  switch (c) {
    case '.': return 0;
    case '#': return kOutline;
    case 'w': return 0xff967040;
    case 'v': return 0xff603e1c;
    case 'a': return 0xfffae28c;
    case 'b': return 0xffd6a846;
    case 'c': return 0xff8c601e;
  }
  const float s = static_cast<float>(c - '0') / 5.0f;
  uint32_t out = 0xff;
  for (int i = 0; i < 3; ++i) {
    const float b = static_cast<float>(kCloth[color][i]);
    const float v = b * std::clamp(s, 0.4f, 1.0f) + (static_cast<float>(kLight[i]) - b) * std::clamp(s - 1, 0.0f, 1.0f) * 0.8f;
    out = out << 8 | static_cast<uint32_t>(v);
  }
  return out;
}

// Topmost flag whose picture is under (x, y); feet = the flags' points in the same pixels. -1 = none.
struct Point {
  float x = 0, y = 0;
};
inline int hit(const std::vector<Point>& feet, float x, float y) {
  for (size_t i = feet.size(); i-- > 0;) {
    const float l = feet[i].x - kFootX, t = feet[i].y - kFootY;
    if (x >= l && x < l + kW && y >= t && y < t + kH) return static_cast<int>(i);
  }
  return -1;
}

// Top left corner of a note of w x h beside a flag, inside a view of vw x vh: right of it, else left of it, else above
// or below it.
inline Point note_at(Point foot, float w, float h, float vw, float vh) {
  Point p{foot.x + kW, foot.y - 24};
  if (p.x + w > vw) {
    p.x = foot.x - kFootX - 2 - w;
    if (p.x < 0) {
      p.x = std::clamp(foot.x - w / 2, 0.0f, std::max(0.0f, vw - w));
      p.y = foot.y - kFootY - 2 - h >= 0 ? foot.y - kFootY - 2 - h : foot.y + 3;
    }
  }
  p.y = std::clamp(p.y, 0.0f, std::max(0.0f, vh - h));
  return p;
}

// ---- Glyph sheets: one run of used columns per letter, letters in character order ----

struct Glyph {
  int x = 0, w = 0;
};
inline std::vector<Glyph> runs(const uint32_t* px, int w, int h) {
  std::vector<Glyph> g;
  bool in = false;
  for (int x = 0; x < w; ++x) {
    bool used = false;
    for (int y = 0; y < h && !used; ++y) used = px[static_cast<size_t>(y) * w + x] >> 24;
    if (used && !in) g.push_back({x, 0});
    if (used) ++g.back().w;
    in = used;
  }
  return g;
}

// ---- One-line editor ----

struct Edit {
  std::string text;
  size_t at = 0;  // caret, before this letter
};
enum class Move { left, right, home, end, back, del };
inline void edit(Edit& e, Move m) {
  switch (m) {
    case Move::left: if (e.at) --e.at; break;
    case Move::right: if (e.at < e.text.size()) ++e.at; break;
    case Move::home: e.at = 0; break;
    case Move::end: e.at = e.text.size(); break;
    case Move::back: if (e.at) e.text.erase(--e.at, 1); break;
    case Move::del: if (e.at < e.text.size()) e.text.erase(e.at, 1); break;
  }
}
inline bool insert(Edit& e, char c) {
  if (e.text.size() >= kMaxNote) return false;
  e.text.insert(e.at++, 1, c);
  return true;
}
inline std::string trim(const std::string& s) {
  const size_t a = s.find_first_not_of(' ');
  return a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(' ') - a + 1);
}

}  // namespace core::map_flags
