#include "game/dyn_light_meter.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>

#include "core/dyn_lights.h"
#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "game/render_attach.h"
#include "game/sun_view.h"
#include "game/water_mirror.h"

namespace mm9r::dyn_light {
namespace {

// d3d.ren 0x10026b50 (cdecl, no arguments): returns at once with DynamicLight (0x100902d0) 0, else walks the light
// objects in the view (callback 0x100269d0) which append to the list unless object flags +0x88 & 0x20 (point_lights.md).
// The first 6 bytes: push ebp; mov ebp, esp; sub esp, 8 (the next instruction holds a relocated address).
constexpr uintptr_t kFillRva = 0x26b50;
constexpr uint8_t kFillBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08};
constexpr uintptr_t kCountRva = 0x94074, kListRva = 0x94078;
// Engine object fields (effects.md, sun_indoor.md): color b g r +0x94..+0x96, flags +0x88, +0x8c, id +0xb8,
// type +0xbc, position +0x16c, light radius +0x188.
constexpr size_t kColor = 0x94, kFlags = 0x88, kFlags2 = 0x8c, kId = 0xb8, kType = 0xbc, kPos = 0x16c, kRadius = 0x188;

using FillFn = void(__cdecl*)();
FillFn g_orig = nullptr;
uintptr_t g_addr = 0, g_base = 0;
core::dyn_lights::Tracker g_tr;
std::vector<uintptr_t> g_fresh;
uint32_t g_lines = 0, g_max_lines = 1500, g_every = 600;

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

template <typename T>
T rd(const uint8_t* p, size_t off) {
  T v;
  std::memcpy(&v, p + off, sizeof(T));
  return v;
}

float cam_dist(const uint8_t* o, const render_attach::Camera& c) {
  const float dx = rd<float>(o, kPos) - c.pos[0], dy = rd<float>(o, kPos + 4) - c.pos[1], dz = rd<float>(o, kPos + 8) - c.pos[2];
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void log_light(core::dyn_lights::Pass p, const uint8_t* o, const render_attach::Camera& c) {
  if (!readable(o, kRadius + 4)) {
    CORE_LOG("dyn_lights: new light %p (%s pass) not readable", static_cast<const void*>(o), core::dyn_lights::pass_name(p));
    return;
  }
  CORE_LOG("dyn_lights: new light %p (%s pass, scene %u) id %04x type %u flags %08x %08x pos %.0f %.0f %.0f radius %.0f "
           "color %u %u %u cam_dist %.0f",
           static_cast<const void*>(o), core::dyn_lights::pass_name(p), render_attach::scenes(), rd<uint16_t>(o, kId),
           rd<uint32_t>(o, kType), rd<uint32_t>(o, kFlags), rd<uint32_t>(o, kFlags2), rd<float>(o, kPos),
           rd<float>(o, kPos + 4), rd<float>(o, kPos + 8), rd<float>(o, kRadius), o[kColor + 2], o[kColor + 1], o[kColor],
           cam_dist(o, c));
}

void after_fill() {
  using namespace core::dyn_lights;
  const Pass p = sun_view::in_pass() ? sun : water_mirror::in_pass() ? mirror : game;
  uint32_t n = *reinterpret_cast<const uint32_t*>(g_base + kCountRva);
  if (n > kCap) n = kCap;
  const uintptr_t* list = reinterpret_cast<const uintptr_t*>(g_base + kListRva);
  const bool changed = g_tr.update(p, list, n, &g_fresh);
  if (g_lines >= g_max_lines) return;
  const render_attach::Camera c = render_attach::last_camera();
  for (uintptr_t o : g_fresh) {
    ++g_lines;
    log_light(p, reinterpret_cast<const uint8_t*>(o), c);
  }
  const PassStats& s = g_tr.stats(p);
  if (p != game || !(changed || s.calls % g_every == 1)) return;
  char buf[512];
  int len = 0;
  for (uint32_t i = 0; i < n && i < 16 && len < 440; ++i) {
    const uint8_t* o = reinterpret_cast<const uint8_t*>(list[i]);
    len += snprintf(buf + len, sizeof(buf) - len, " %04x@%.0f", readable(o, kRadius + 4) ? rd<uint16_t>(o, kId) : 0xffff,
                    readable(o, kRadius + 4) ? cam_dist(o, c) : -1.0f);
  }
  buf[len] = 0;
  ++g_lines;
  CORE_LOG("dyn_lights: game scene %u %s: %u lights (id@cam_dist)%s; camera %.0f %.0f %.0f", render_attach::scenes(),
           changed ? "changed" : "same", n, buf, c.pos[0], c.pos[1], c.pos[2]);
}

void __cdecl fill_detour() {
  g_orig();
  after_fill();
}

void log_totals(const char* why) {
  using namespace core::dyn_lights;
  for (int i = 0; i < passes; ++i) {
    const PassStats& s = g_tr.stats(Pass(i));
    CORE_LOG("dyn_lights: %s: %s pass: fills %llu, with lights %llu, changes %llu, at cap %llu, max %u, avg %.2f", why,
             pass_name(Pass(i)), static_cast<unsigned long long>(s.calls), static_cast<unsigned long long>(s.nonempty),
             static_cast<unsigned long long>(s.changes), static_cast<unsigned long long>(s.at_cap), s.max,
             s.calls ? double(s.sum) / double(s.calls) : 0.0);
  }
  CORE_LOG("dyn_lights: %s: distinct light objects %zu, lines %u", why, g_tr.distinct(), g_lines);
}

void on_term() {
  if (!g_addr) return;
  log_totals("Term");
  core::hook::remove(g_addr, "d3d.ren dynamic light fill (dyn_lights)");
  g_addr = 0;
  g_orig = nullptr;
  g_tr.reset();
}

void on_attach(uint8_t*) {
  if (g_addr) {  // d3d.ren went away without Term: its memory may be gone, so it is not touched
    CORE_LOG("dyn_lights: renderer attached again without Term; old hook at %08x left as is", unsigned(g_addr));
    g_addr = 0;
  }
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) {
    CORE_LOG("dyn_lights: d3d.ren not loaded at attach");
    return;
  }
  g_base = reinterpret_cast<uintptr_t>(mod);
  const uintptr_t addr = g_base + kFillRva;
  if (core::hook::install(addr, kFillBytes, reinterpret_cast<void*>(&fill_detour), reinterpret_cast<void**>(&g_orig),
                          "d3d.ren dynamic light fill (dyn_lights)"))
    g_addr = addr;
}

}  // namespace

void install() {
  g_every = static_cast<uint32_t>((std::max)(1, core::ini::get_int("Debug", "DynLightsEvery", 600)));
  g_max_lines = static_cast<uint32_t>((std::max)(0, core::ini::get_int("Debug", "DynLightsMax", 1500)));
  render_attach::on_attach(&on_attach);
  render_attach::on_term(&on_term);
  render_attach::install();
}

}  // namespace mm9r::dyn_light
