#include "game/mirror_flush.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "core/fast_clock.h"
#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "game/render_attach.h"
#include "game/water_mirror.h"

namespace mm9r::mirror_flush {
namespace {

// List of textures (0x100958b8 lightmapped, 0x100958b4 one-pass): [0] SharedTexture, [1] first polygon node, [2] next.
// Polygon node: [0] polygon, [4] clip mask, [5] next. Polygon: +0x28 surface (+0x38 flags), +0x2c per-draw light list,
// +0x44 lightmap page, +0x50 corner count.
enum Step { kLightmapped, kOnePass, kTranslucent, kSteps };
constexpr const char* kNames[kSteps] = {"lightmapped lists", "one-pass lists", "translucent walk"};
// The one-pass step itself is hooked by sun_view (shadow receivers): timed from the state call before it (0x10026430) to
// the one after it (0x100264c0), both made only around it.
constexpr uintptr_t kOneBegin = 0x26430, kOneEnd = 0x264c0;
constexpr uint8_t kOneBeginBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x10, 0x8b, 0x45, 0x08};
constexpr uint8_t kOneEndBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x10, 0xa1};
constexpr uint8_t kTransBytes[] = {0x55, 0x8b, 0xec, 0x51, 0x52, 0x50, 0xb8, 0xec, 0x3b, 0x00, 0x00};
constexpr uintptr_t kRva[kSteps] = {0x6bc50, kOneBegin, 0x58140};
constexpr uintptr_t kListRva[2] = {0x958b8, 0x958b4};
constexpr uint8_t kLmBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x48, 0x89, 0x7c, 0x24, 0x08};

uintptr_t g_base = 0, g_at[kSteps] = {};
void* g_orig[kSteps] = {};
struct Stats {
  uint64_t ticks = 0, calls = 0, polys = 0, corners = 0, groups = 0, textures = 0, lit = 0, no_page = 0, flagged = 0;
} g_st[kSteps];
uint64_t g_passes = 0;
uintptr_t g_one_end_at = 0;
void* g_one_end_orig = nullptr;
uint64_t g_one_t0 = 0;
// All calls of a pass together: texture << 32 | page, once each; the time to write every polygon as triangles.
std::vector<uint64_t> g_keys[2];
uint64_t g_all_groups[2] = {}, g_all_textures[2] = {}, g_all_pages[2] = {}, g_build_ticks[2] = {};
std::vector<float> g_verts;

// Return addresses of the calls under way (the translucent walk may nest).
constexpr int kDepth = 64;
struct Frame {
  void* ret;
  uint64_t t0;
  bool timed;
} g_frames[kDepth];
int g_depth = 0;

uint32_t rd(uint32_t p, size_t off) {
  uint32_t v;
  std::memcpy(&v, reinterpret_cast<const uint8_t*>(p) + off, 4);
  return v;
}

void count_lists(int step) {
  static std::vector<uint32_t> pages;
  Stats& s = g_st[step];
  for (uint32_t t = rd(static_cast<uint32_t>(g_base), kListRva[step]); t; t = rd(t, 8)) {
    pages.clear();
    for (uint32_t n = rd(t, 4); n; n = rd(n, 0x14)) {
      const uint32_t poly = rd(n, 0);
      ++s.polys, s.corners += rd(poly, 0x50) & 0xffff;
      s.flagged += (rd(rd(poly, 0x28), 0x38) & 0x8000) != 0;
      if (rd(poly, 0x2c)) {
        ++s.lit;
        continue;
      }
      const uint32_t page = step == kLightmapped ? rd(poly, 0x44) : 0;
      if (step == kLightmapped && !page) {
        ++s.no_page;
        continue;
      }
      pages.push_back(page);
      g_keys[step].push_back(static_cast<uint64_t>(rd(t, 0)) << 32 | page);
    }
    std::sort(pages.begin(), pages.end());
    s.groups += static_cast<uint64_t>(std::unique(pages.begin(), pages.end()) - pages.begin());
    s.textures += !pages.empty();
  }
}

// What writing the lists as triangle lists costs on the CPU (position, u/v, lightmap u/v per corner).
void time_build(int step) {
  const uint64_t t0 = core::fast_clock::now();
  g_verts.clear();
  for (uint32_t t = rd(static_cast<uint32_t>(g_base), kListRva[step]); t; t = rd(t, 8))
    for (uint32_t n = rd(t, 4); n; n = rd(n, 0x14)) {
      const uint32_t poly = rd(n, 0), corners = rd(poly, 0x50) & 0xffff;
      for (uint32_t i = 2; i < corners; ++i)
        for (const uint32_t c : {0u, i - 1, i}) {
          const float* r = reinterpret_cast<const float*>(poly + 0x54 + c * 0x18);
          const float* p = reinterpret_cast<const float*>(rd(poly + 0x54 + c * 0x18, 0));
          const float v[7] = {p[0], p[1], p[2], r[1], r[2], r[3], r[4]};
          g_verts.insert(g_verts.end(), v, v + 7);
        }
    }
  g_build_ticks[step] += core::fast_clock::now() - t0;
}

void close_pass() {
  for (int i = 0; i < 2; ++i) {
    std::vector<uint64_t>& k = g_keys[i];
    const auto distinct = [&k] {
      std::sort(k.begin(), k.end());
      return static_cast<uint64_t>(std::unique(k.begin(), k.end()) - k.begin());
    };
    const uint64_t groups = distinct();
    k.resize(static_cast<size_t>(groups));
    std::vector<uint64_t> tex = k;
    g_all_groups[i] += groups;
    for (uint64_t& v : k) v >>= 32;
    g_all_textures[i] += distinct();
    k = tex;
    for (uint64_t& v : k) v &= 0xffffffffu;
    g_all_pages[i] += distinct();
    k.clear();
  }
}

void __cdecl one_begin() {
  if (!water_mirror::in_pass()) return;
  count_lists(kOnePass);
  time_build(kOnePass);
  ++g_st[kOnePass].calls;
  g_one_t0 = core::fast_clock::now();
}

void __cdecl one_end() {
  if (g_one_t0) g_st[kOnePass].ticks += core::fast_clock::now() - g_one_t0;
  g_one_t0 = 0;
}

void __cdecl begin(int step, void* ret) {
  if (g_depth >= kDepth) {
    CORE_LOG("mirror_flush: calls nested deeper than %d", kDepth);
    FatalExit(1);
  }
  const bool pass = water_mirror::in_pass();
  if (pass && step != kTranslucent) count_lists(step), time_build(step);
  bool outer = true;
  for (int i = 0; i < g_depth; ++i) outer = outer && !g_frames[i].timed;
  Frame& f = g_frames[g_depth++];
  f.ret = ret, f.timed = pass && outer, f.t0 = core::fast_clock::now();
  if (pass) ++g_st[step].calls;
}

void* __cdecl end(int step) {
  const uint64_t t = core::fast_clock::now();
  const Frame& f = g_frames[--g_depth];
  if (f.timed) g_st[step].ticks += t - f.t0;
  return f.ret;
}

// The return address is taken off the stack so that the client's code sees its own arguments.
#define MIRROR_FLUSH_DETOUR(name, step, offset) \
  __declspec(naked) void name() {               \
    __asm pushad                                \
    __asm push dword ptr [esp + 32]             \
    __asm push step                             \
    __asm call begin                            \
    __asm add esp, 8                            \
    __asm popad                                 \
    __asm add esp, 4                            \
    __asm call dword ptr [g_orig + offset]      \
    __asm sub esp, 4                            \
    __asm pushad                                \
    __asm push step                             \
    __asm call end                              \
    __asm add esp, 4                            \
    __asm mov dword ptr [esp + 32], eax         \
    __asm popad                                 \
    __asm ret                                   \
  }
MIRROR_FLUSH_DETOUR(lightmapped_detour, 0, 0)
MIRROR_FLUSH_DETOUR(translucent_detour, 2, 8)
#undef MIRROR_FLUSH_DETOUR

__declspec(naked) void one_begin_detour() {
  __asm {
    pushad
    call one_begin
    popad
    jmp dword ptr [g_orig + 4]
  }
}
__declspec(naked) void one_end_detour() {
  __asm {
    pushad
    call one_end
    popad
    jmp dword ptr [g_one_end_orig]
  }
}

void on_attach(uint8_t*) {
  std::memset(g_at, 0, sizeof g_at);
  g_depth = 0, g_one_end_at = 0, g_one_t0 = 0;
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) return;
  g_base = reinterpret_cast<uintptr_t>(mod);
  const auto put = [&](int s, const uint8_t* bytes, size_t n, void* fn) {
    if (core::hook::install(g_base + kRva[s], bytes, n, fn, &g_orig[s], "d3d.ren world draw step (mirror_flush)"))
      g_at[s] = g_base + kRva[s];
  };
  put(kLightmapped, kLmBytes, sizeof kLmBytes, reinterpret_cast<void*>(&lightmapped_detour));
  if (core::hook::install(g_base + kOneEnd, kOneEndBytes, reinterpret_cast<void*>(&one_end_detour), &g_one_end_orig,
                          "d3d.ren one-pass step end (mirror_flush)")) {
    g_one_end_at = g_base + kOneEnd;
    put(kOnePass, kOneBeginBytes, sizeof kOneBeginBytes, reinterpret_cast<void*>(&one_begin_detour));
  }
  put(kTranslucent, kTransBytes, sizeof kTransBytes, reinterpret_cast<void*>(&translucent_detour));
}

void on_term() {
  const double n = g_passes ? static_cast<double>(g_passes) : 1.0;
  if (g_one_end_at) core::hook::remove(g_one_end_at, "d3d.ren one-pass step end (mirror_flush)");
  g_one_end_at = 0;
  for (int i = 0; i < 2; ++i)
    CORE_LOG("mirror_flush: %s, all calls of a pass together: groups %.1f, textures %.1f, lightmap pages %.1f; writing every "
             "polygon as triangles %.4f ms",
             kNames[i], g_all_groups[i] / n, g_all_textures[i] / n, g_all_pages[i] / n,
             core::fast_clock::ms(g_build_ticks[i]) / n);
  for (int i = 0; i < kSteps; ++i) {
    if (g_at[i]) core::hook::remove(g_at[i], "d3d.ren world draw step (mirror_flush)");
    g_at[i] = 0;
    const Stats& s = g_st[i];
    CORE_LOG("mirror_flush: %s: per pass %.4f ms, calls %.2f, polygons %.1f, corners %.1f, textures %.1f, groups %.1f; "
             "left to the client: lit per draw %.1f, no lightmap page %.1f; surface flag 0x8000 %.1f (%llu passes)",
             kNames[i], core::fast_clock::ms(s.ticks) / n, s.calls / n, s.polys / n, s.corners / n, s.textures / n,
             s.groups / n, s.lit / n, s.no_page / n, s.flagged / n, static_cast<unsigned long long>(g_passes));
  }
}

void on_swap() {
  static uint64_t seen = 0;
  uint64_t calls = 0;
  for (const Stats& s : g_st) calls += s.calls;
  if (calls != seen) ++g_passes, seen = calls, close_pass();
}

}  // namespace

void install(bool on) {
  if (!on) return;
  if (core::ini::get_int("Render", "WaterMirror", 0) == 0) return CORE_LOG("mirror_flush: skipped ([Render] WaterMirror=0)");
  render_attach::on_attach(&on_attach);
  render_attach::on_swap(&on_swap, nullptr);
  render_attach::on_term(&on_term);
}

}  // namespace mm9r::mirror_flush
