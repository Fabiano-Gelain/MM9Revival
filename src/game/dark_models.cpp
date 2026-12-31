#include "game/dark_models.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/fast_clock.h"
#include "core/grid_light.h"
#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "ddraw11/ddraw11.h"

namespace mm9r::dark_models {
namespace {

// lithtech.exe (fixed base): 0x421037 (stream, world, grid) walks the world file's objects at load; every light with
// LightObjects and FastLightObjects goes through 0x4214e1 (position, color, radius, grid), which adds it to the grid
// cells in its radius with no wall test. The grid holds the map's ambient color before (0x420fb5).
constexpr uintptr_t kFillAddr = 0x421037, kAddAddr = 0x4214e1;
constexpr uint8_t kFillBytes[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x00, 0x02, 0x00, 0x00, 0x53, 0x8b, 0x5d, 0x08};
constexpr uint8_t kAddBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x4c, 0xd9, 0x45, 0x10, 0x53, 0x56, 0x57};
using FillFn = void(__cdecl*)(void* stream, void* world, uint32_t** grid);
using AddFn = void(__cdecl*)(const float* pos, const float* rgb, float radius, uint32_t** grid);
FillFn g_fill_orig = nullptr;
AddFn g_add_orig = nullptr;

core::GridLight g_grid;
std::vector<float> g_through;  // positions of this world's lights with ClipLight 0, 3 floats each
uint32_t g_gen = 0;            // counts worlds

struct Entry {
  float pos[3], want[3], now[3];
  uint32_t gen, walls;
  bool cut;
  uint64_t t;
};
std::unordered_map<const void*, Entry> g_models;
int g_lines = 0;
int g_budget = 0;
uint64_t g_budget_t = 0;
constexpr float kMove = 16;        // asked again after moving this far
constexpr double kFadeMs = 400;
constexpr int kPerSlice = 24;      // evaluations per 5 ms: a room full of models at a load does not stall

// The engine's stream object: +8 read(to, bytes), +0x14 seek(position), +0x18 tell(position*).
struct Stream {
  void* s;
  void* slot(size_t off) const { return *reinterpret_cast<void**>(*reinterpret_cast<uint8_t**>(s) + off); }
  void read(void* to, uint32_t n) const { reinterpret_cast<void(__thiscall*)(void*, void*, uint32_t)>(slot(8))(s, to, n); }
  void seek(uint32_t p) const { reinterpret_cast<void(__thiscall*)(void*, uint32_t)>(slot(0x14))(s, p); }
  uint32_t tell() const {
    uint32_t p = 0;
    reinterpret_cast<void(__thiscall*)(void*, uint32_t*)>(slot(0x18))(s, &p);
    return p;
  }
};

// One object record: class name, property count, properties (name, type byte, flags dword, size word, bytes). Strings
// are a word length and text. Adds the position of a light with ClipLight 0.
void scan_object(const std::vector<uint8_t>& b) {
  size_t o = 0;
  const auto str = [&](std::string* out) {
    if (o + 2 > b.size()) return false;
    const size_t n = b[o] | b[o + 1] << 8;
    if (o + 2 + n > b.size()) return false;
    out->assign(reinterpret_cast<const char*>(&b[o + 2]), n);
    o += 2 + n;
    return true;
  };
  std::string s;
  if (!str(&s) || (s != "Light" && s != "DirLight" && s != "ObjectLight") || o + 4 > b.size()) return;
  uint32_t n;
  std::memcpy(&n, &b[o], 4), o += 4;
  float pos[3] = {};
  bool clip = true, has = false;
  for (uint32_t i = 0; i < n; ++i) {
    if (!str(&s) || o + 7 > b.size()) return;
    const size_t sz = b[o + 5] | b[o + 6] << 8;
    o += 7;
    if (o + sz > b.size()) return;
    if (s == "Pos" && sz == 12) std::memcpy(pos, &b[o], 12), has = true;
    if (s == "ClipLight" && sz >= 1) clip = b[o] != 0;
    o += sz;
  }
  if (has && !clip) g_through.insert(g_through.end(), pos, pos + 3);
}

void __cdecl fill_detour(void* stream, void* world, uint32_t** grid) {
  g_grid.lights.clear(), g_through.clear();
  ++g_gen, g_lines = 0;
  const Stream st{stream};
  const uint32_t start = st.tell();
  uint32_t count = 0;
  st.read(&count, 4);
  std::vector<uint8_t> b;
  for (uint32_t i = 0; i < count && count < 100000; ++i) {
    uint16_t sz = 0;
    st.read(&sz, 2);
    b.resize(sz);
    if (sz) st.read(b.data(), sz);
    scan_object(b);
  }
  st.seek(start);
  const uint32_t a = grid && *grid ? **grid : 0;  // every cell holds the ambient color now
  g_grid.ambient[0] = float(a >> 16 & 255), g_grid.ambient[1] = float(a >> 8 & 255), g_grid.ambient[2] = float(a & 255);
  g_fill_orig(stream, world, grid);
  CORE_LOG("dark_models: world light grid: ambient %.0f %.0f %.0f, %zu lights added to it, %zu made to shine through walls",
           g_grid.ambient[0], g_grid.ambient[1], g_grid.ambient[2], g_grid.lights.size(), g_through.size() / 3);
}

void __cdecl add_detour(const float* pos, const float* rgb, float radius, uint32_t** grid) {
  core::GridLight::Light l = {};
  std::memcpy(l.pos, pos, 12), std::memcpy(l.rgb, rgb, 12), l.radius = radius;
  for (size_t i = 0; i + 2 < g_through.size(); i += 3) l.through |= std::memcmp(&g_through[i], pos, 12) == 0;
  g_grid.lights.push_back(l);
  g_add_orig(pos, rgb, radius, grid);
}

}  // namespace

bool share(const void* obj, const float pos[3], float out[3]) {
  if (!g_add_orig || g_grid.lights.empty()) return false;
  const uint32_t walls = ddraw11::world_walls();
  if (!walls) return false;
  const uint64_t t = core::fast_clock::now();
  if (g_models.size() > 4096) g_models.clear();
  auto [it, fresh] = g_models.try_emplace(obj);
  Entry& e = it->second;
  const bool other = fresh || e.gen != g_gen;
  const float d[3] = {pos[0] - e.pos[0], pos[1] - e.pos[1], pos[2] - e.pos[2]};
  const float far2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
  if (other || e.walls != walls || far2 > kMove * kMove) {
    if (core::fast_clock::ms(t - g_budget_t) > 5) g_budget_t = t, g_budget = kPerSlice;
    if (g_budget <= 0 && other) {
      if (fresh) g_models.erase(it);
      return false;
    }
    if (g_budget > 0) {
      --g_budget;
      e.cut = g_grid.at(pos, [](const float* a, const float* b) { return ddraw11::world_blocked(a, b); }, e.want);
      // A new object, a new world or a jump: no fade.
      if (other || e.walls != walls || far2 > 400 * 400) std::memcpy(e.now, e.want, sizeof e.now);
      std::memcpy(e.pos, pos, 12);
      e.gen = g_gen, e.walls = walls;
      if (e.cut && other && g_lines < 40) {
        ++g_lines;
        CORE_LOG("dark_models: obj %p at %.0f %.0f %.0f keeps %.2f %.2f %.2f of the grid light", obj, pos[0], pos[1],
                 pos[2], e.want[0], e.want[1], e.want[2]);
      }
    }
  }
  const float step = float((std::min)(core::fast_clock::ms(t - e.t), 100.0) / kFadeMs);
  e.t = t;
  bool any = false;
  for (int k = 0; k < 3; ++k) {
    e.now[k] += std::clamp(e.want[k] - e.now[k], -step, step);
    out[k] = e.now[k];
    any |= out[k] != 1;
  }
  return any;
}

void install() {
  if (core::ini::get_int("Render", "DarkModels", 1) == 0) {
    CORE_LOG("dark_models: off ([Render] DarkModels=0)");
    return;
  }
  if (core::hook::install(kFillAddr, kFillBytes, reinterpret_cast<void*>(&fill_detour), reinterpret_cast<void**>(&g_fill_orig),
                          "lithtech.exe light grid fill (dark_models)"))
    core::hook::install(kAddAddr, kAddBytes, reinterpret_cast<void*>(&add_detour), reinterpret_cast<void**>(&g_add_orig),
                        "lithtech.exe light grid add (dark_models)");
}

}  // namespace mm9r::dark_models
