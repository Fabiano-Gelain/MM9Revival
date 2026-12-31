#pragma once
// Point lights of a world .DAT (world version 66; the object property records tools/wprops.py reads): class "Light"
// with Pos, LightRadius, LightColor, BrightScale. F5.6j2a (D505): the bake took color x BrightScale (world_light.md),
// while the engine's model lights carry LightColor alone, so the lamp share taken from a lightmap needs this file.
// Record: word name length, name, then dword property count, each: word length + name, byte type, dword flags, word
// data size, data (1 vector, 2 color: 3 floats; 3 real: 1 float).
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace core::world_lights {

struct MapLight {
  float pos[3], radius, color[3], bright;
};

namespace detail {
inline bool u16(const uint8_t* d, size_t n, size_t i, uint32_t* v) {
  if (i + 2 > n) return false;
  *v = d[i] | d[i + 1] << 8;
  return true;
}
inline bool u32(const uint8_t* d, size_t n, size_t i, uint32_t* v) {
  if (i + 4 > n) return false;
  std::memcpy(v, d + i, 4);
  return true;
}
// One property list at i; false when it does not read as one (a match of the class name elsewhere).
inline bool props(const uint8_t* d, size_t n, size_t i, MapLight* out) {
  uint32_t count;
  if (!u32(d, n, i, &count) || count == 0 || count > 200) return false;
  i += 4;
  bool name = false, pos = false, radius = false, color = false;
  MapLight l = {};
  l.bright = 1.0f;
  for (uint32_t k = 0; k < count; ++k) {
    uint32_t ln, sz;
    if (!u16(d, n, i, &ln) || ln == 0 || ln > 64 || i + 2 + ln + 5 > n) return false;
    const char* nm = reinterpret_cast<const char*>(d + i + 2);
    i += 2 + ln;
    const uint8_t type = d[i];
    i += 5;
    if (!u16(d, n, i, &sz) || i + 2 + sz > n) return false;
    i += 2;
    const uint8_t* v = d + i;
    auto is = [&](const char* s) { return std::strlen(s) == ln && std::memcmp(nm, s, ln) == 0; };
    if (is("Name")) name = true;
    else if (is("Pos") && type == 1 && sz == 12) std::memcpy(l.pos, v, 12), pos = true;
    else if (is("LightRadius") && type == 3 && sz == 4) std::memcpy(&l.radius, v, 4), radius = true;
    else if (is("LightColor") && (type == 1 || type == 2) && sz == 12) std::memcpy(l.color, v, 12), color = true;
    else if (is("BrightScale") && type == 3 && sz == 4) std::memcpy(&l.bright, v, 4);
    i += sz;
  }
  if (!(name && pos && radius && color)) return false;
  *out = l;
  return true;
}
}  // namespace detail

// Every "Light" object of the file, in file order.
inline std::vector<MapLight> read(const uint8_t* d, size_t n) {
  std::vector<MapLight> out;
  static const uint8_t key[] = {5, 0, 'L', 'i', 'g', 'h', 't'};
  if (!d || n < sizeof key) return out;
  for (size_t i = 0; i + sizeof key <= n; ++i) {
    if (d[i] != 5 || std::memcmp(d + i, key, sizeof key) != 0) continue;
    MapLight l;
    if (detail::props(d, n, i + sizeof key, &l)) out.push_back(l);
  }
  return out;
}

// The map light at pos with that radius (within tol units, radius within 0.5), or null.
inline const MapLight* find(const std::vector<MapLight>& v, const float pos[3], float radius, float tol) {
  const MapLight* best = nullptr;
  float bd = tol;
  for (const MapLight& l : v) {
    if (std::fabs(l.radius - radius) > 0.5f) continue;
    const float d = std::fabs(l.pos[0] - pos[0]) + std::fabs(l.pos[1] - pos[1]) + std::fabs(l.pos[2] - pos[2]);
    if (d <= bd) bd = d, best = &l;
  }
  return best;
}

}  // namespace core::world_lights
