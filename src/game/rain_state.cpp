#include "game/rain_state.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/frame_stats.h"
#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/meters.h"
#include "core/water_rain.h"
#include "ddraw11/ddraw11.h"
#include "game/render_backend.h"

namespace mm9r::rain_state {
namespace {

// cshell.dll LineSystemFX, the client side of the game's Rain object (effects.md "Rain (F5.7f2)", decompile):
// Update 0x100737a0 (vtable 0x100c7964 slot 8, thiscall, no stack args, returns 0/1). It returns before moving the
// lines when the rain is off (server user flag 0x2000000 clear), so the lines' lives only run down while it rains.
// First 11 bytes checked: sub esp,0xc; push esi; mov esi,ecx; mov eax,[esi+4]; test eax,eax.
constexpr uintptr_t kUpdateRva = 0x737a0;
constexpr uint8_t kUpdateHead[11] = {0x83, 0xec, 0x0c, 0x56, 0x8b, 0xf1, 0x8b, 0x46, 0x04, 0x85, 0xc0};
constexpr size_t kCenter = 0x4c, kHalf = 0x7c, kVelMin = 0x88, kVelMax = 0x94, kRate = 0xcc, kLife = 0xd0,
                 kLength = 0xd4, kView = 0xf0, kLines = 0x118, kLineCount = 0x11c, kEnd = 0x120;
constexpr size_t kLineSize = 20;  // object, life, velocity xyz
constexpr int kMaxLines = 3000;   // the client caps its line count there
constexpr double kHoldMs = 300.0; // raining while the lives moved within this time (an update with no time passed)
constexpr double kSummaryMs = 10000.0;

using UpdateFn = uint32_t(__fastcall*)(uint8_t*, void*);
UpdateFn g_orig = nullptr;
uintptr_t g_cshell = 0;
bool g_feed = false;   // [Render] WaterRain: the water draws rings while it rains
bool g_meter = false;  // `rain` meter: log lines

struct Fx {
  uint8_t* p = nullptr;
  double life_sum = -1;
  double moved_ms = -1e9;
  bool on = false;
  double summary_ms = 0;
  uint64_t updates = 0;
};
Fx g_fx[8];
uint8_t* g_feeding = nullptr;  // the rain whose state the renderer has now

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

template <class T>
T rd(const void* base, size_t off) {
  T v{};
  std::memcpy(&v, static_cast<const uint8_t*>(base) + off, sizeof v);
  return v;
}

Fx* slot(uint8_t* fx) {
  Fx* free_one = nullptr;
  for (Fx& f : g_fx) {
    if (f.p == fx) return &f;
    if (!f.p && !free_one) free_one = &f;
  }
  if (!free_one) {  // a world change leaves old entries: reuse the stalest
    free_one = &g_fx[0];
    for (Fx& f : g_fx)
      if (f.moved_ms < free_one->moved_ms) free_one = &f;
  }
  *free_one = Fx();
  free_one->p = fx;
  return free_one;
}

void sample(uint8_t* fx) {
  if (!readable(fx, kEnd)) return;
  const int n = rd<int>(fx, kLineCount);
  const uint8_t* lines = rd<const uint8_t*>(fx, kLines);
  if (n < 0 || n > kMaxLines) return;
  double sum = 0;
  int live = 0;
  if (n > 0 && readable(lines, size_t(n) * kLineSize))
    for (int i = 0; i < n; ++i) {
      const uint32_t obj = rd<uint32_t>(lines, size_t(i) * kLineSize);
      const float life = rd<float>(lines, size_t(i) * kLineSize + 4);
      if (obj && life > 0) sum += life, ++live;
    }
  const double now = core::frame_stats::now_ms();
  Fx* f = slot(fx);
  const bool first = f->updates++ == 0;
  if (!first && live > 0 && sum != f->life_sum) f->moved_ms = now;
  f->life_sum = sum;
  const bool on = now - f->moved_ms <= kHoldMs;
  const float rate = rd<float>(fx, kRate), view = rd<float>(fx, kView);
  float c[3], h[3];
  std::memcpy(c, fx + kCenter, 12), std::memcpy(h, fx + kHalf, 12);
  if (first && g_meter) {
    float vmin[3], vmax[3];
    std::memcpy(vmin, fx + kVelMin, 12), std::memcpy(vmax, fx + kVelMax, 12);
    CORE_LOG("rain: fx %p seen: rate %.0f/s life %.2f s length %.1f view %.0f, center %.0f %.0f %.0f half %.0f %.0f "
             "%.0f, velocity y %.0f..%.0f, lines %d",
             static_cast<void*>(fx), rate, rd<float>(fx, kLife), rd<float>(fx, kLength), view, c[0], c[1], c[2], h[0],
             h[1], h[2], vmin[1], vmax[1], n);
  }
  if (on != f->on) {
    f->on = on;
    if (g_meter)
      CORE_LOG("rain: fx %p %s at frame %u, live lines %d of %d, rate %.0f", static_cast<void*>(fx),
               on ? "RAINING here" : "stopped here", core::frame_stats::frames(), live, n, rate);
  }
  if (on && g_meter && now - f->summary_ms >= kSummaryMs) {
    f->summary_ms = now;
    const ddraw11::WaterStats ws = ddraw11::water_stats();
    CORE_LOG("rain: fx %p raining, live lines %d of %d, rate %.0f; water draws with drops %llu", static_cast<void*>(fx),
             live, n, rate, static_cast<unsigned long long>(ws.rain));
  }
  if (!g_feed) return;
  if (on) {
    ddraw11::RainState rs;
    rs.density = core::water_rain::density_from_rate(rate, 1.0f);
    rs.box[0] = c[0] - h[0], rs.box[1] = c[2] - h[2], rs.box[2] = c[0] + h[0], rs.box[3] = c[2] + h[2];
    rs.view_dist = view;
    ddraw11::set_rain(rs);
    g_feeding = fx;
  } else if (g_feeding == fx) {
    ddraw11::set_rain(ddraw11::RainState());
    g_feeding = nullptr;
  }
}

uint32_t __fastcall update_detour(uint8_t* fx, void* edx) {
  const uint32_t r = g_orig(fx, edx);
  sample(fx);
  return r;
}

void on_module(HMODULE m, const char* name) {
  const size_t n = std::strlen(name);
  if (n < 10 || _stricmp(name + n - 10, "cshell.dll") != 0) return;
  const uintptr_t base = reinterpret_cast<uintptr_t>(m);
  if (base == g_cshell) return;
  g_cshell = base;
  for (Fx& f : g_fx) f = Fx();
  g_feeding = nullptr;
  core::hook::install(base + kUpdateRva, kUpdateHead, reinterpret_cast<void*>(&update_detour),
                      reinterpret_cast<void**>(&g_orig), "cshell rain lines update (rain_state)");
}

}  // namespace

void install() {
  g_feed = core::ini::get_int("Render", "WaterRain", 0) != 0 && render_backend::ours();
  g_meter = core::meters::add("rain", core::meters::Class::light,
                              "where the game rains now: client rain lines moving, rate, volume, view distance");
  if (!g_feed && !g_meter) return;
  render_backend::on_module_loaded(&on_module);
}

}  // namespace mm9r::rain_state
