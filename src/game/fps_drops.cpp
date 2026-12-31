#include "game/fps_drops.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <string>

#include "core/fast_clock.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/meters.h"
#include "game/auto_load.h"
#include "game/cpu_core.h"
#include "game/gpu_clock.h"
#include "game/render_attach.h"

namespace mm9r::fps_drops {
namespace {

namespace fd = core::fps_drop;
const char* const kNames[fd::kParts] = {"mirror", "visible", "light", "our_draws", "engine", "sun_tiles",
                                        "lamps", "far", "static", "present", "rest", "gpu_span",
                                        "run", "probe_us",
                                        "g_sun", "g_static", "g_far", "g_lamps", "g_mirror", "g_scene", "g_water",
                                        "g_ui", "g_out", "g_idle", "clk", "mem_clk", "pstate", "gpu_load",
                                        "wide_us", "moves", "sibling"};
bool g_on = false;
fd::Detector g_det;
std::wstring g_path;
std::string g_rows;
int g_buffered = 0;
double g_t = 0, g_draws = 0, g_drop_t = 0, g_lost = 0;
int g_frames = 0;
uint32_t g_drops = 0, g_logged = 0;
struct Spot {
  std::string world;
  float pos[3], yaw;
} g_spot = {};

Spot spot() {
  const render_attach::Camera c = render_attach::last_camera();
  const float x = c.rot[0], y = c.rot[1], z = c.rot[2], w = c.rot[3];
  Spot s;
  const char* n = auto_load::world_name();
  s.world = n ? n : "";
  for (int i = 0; i < 3; ++i) s.pos[i] = c.pos[i];
  s.yaw = std::atan2(2 * (x * z + w * y), 1 - 2 * (x * x + y * y)) * 57.29578f;
  return s;
}

void write_rows() {
  if (g_rows.empty()) return;
  if (FILE* f = _wfopen(g_path.c_str(), L"ab")) {
    std::fwrite(g_rows.data(), 1, g_rows.size(), f);
    std::fclose(f);
  }
  g_rows.clear();
  g_buffered = 0;
}

void log_drop() {
  const fd::Sums& s = g_det.drop;
  if (!s.n) return;
  ++g_drops;
  g_lost += s.interval - s.n * (g_det.has_base ? g_det.base_ms : s.ms());
  if (g_logged >= 400) return;
  ++g_logged;
  std::string parts;
  char b[96];
  for (int i = 0; i < fd::kParts; ++i) {
    std::snprintf(b, sizeof b, "%s%s %.2f (%+.2f)", i ? ", " : "", kNames[i], s.mean(i), s.mean(i) - g_det.base[i]);
    parts += b;
  }
  const int g = fd::grew_most(s, g_det.base, kMirror, kStatic);
  const bool wait = s.mean(kPresent) > 0.15 * s.ms();  // Present blocks when the GPU is behind
  CORE_LOG("fps_drop: #%u %.1f s at %.0f fps (good before: %.0f), worst frame %.1f ms, world \"%s\" pos %.0f %.0f %.0f yaw "
           "%.0f; grew most: %s%s; ms (vs good): %s", g_drops, (g_t - g_drop_t) / 1000.0, 1000.0 / s.ms(),
           g_det.base_ms > 0 ? 1000.0 / g_det.base_ms : 0.0, s.worst, g_spot.world.c_str(), g_spot.pos[0], g_spot.pos[1],
           g_spot.pos[2], g_spot.yaw, g < 0 ? "none" : kNames[g], wait ? ", waits in Present (GPU behind)" : "", parts.c_str());
}

}  // namespace

void install() {
  g_on = core::meters::add("fps_drops", core::meters::Class::light,
                           "frame-rate drops in play: where, how long, which part of the frame grew; fps_track.csv");
  if (!g_on) return;
  const int fps = core::ini::get_int("Debug", "DropFps", 160);
  g_det = fd::Detector(1000.0 / (fps > 10 ? fps : 160));
  g_path = core::ini::path();
  const size_t sl = g_path.find_last_of(L"\\/");
  g_path.resize(sl == std::wstring::npos ? 0 : sl + 1);
  const std::wstring prev = g_path + L"fps_track.prev.csv";
  g_path += L"fps_track.csv";
  MoveFileExW(g_path.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
  g_rows = "t_s,world,x,y,z,yaw,fps,worst_ms,draws,sw_sun,sw_lamps,sw_water,drop";
  for (const char* n : kNames) g_rows += std::string(",") + n;
  g_rows += "\r\n";
  gpu_clock::start();
  cpu_core::start();
  CORE_LOG("fps_drop: recording, a drop = 0.25 s under %d fps", fps);
}

void frame(double ms, const float part[fd::kParts], float draws, const Switches& sw) {
  if (!g_on) return;
  g_t += ms;
  g_draws += draws, ++g_frames;
  const fd::Result r = g_det.frame(ms, part);
  if (r.ended) log_drop();
  if (r.started) g_spot = spot(), g_drop_t = g_t - g_det.last.interval;
  if (!r.window) {
    if (ms >= fd::kPauseMs) g_draws = 0, g_frames = 0;
    return;
  }
  const Spot s = spot();
  char b[256];
  std::snprintf(b, sizeof b, "%.2f,%s,%.0f,%.0f,%.0f,%.0f,%.1f,%.2f,%.0f,%d,%d,%d,%d", g_t / 1000.0, s.world.c_str(),
                s.pos[0], s.pos[1], s.pos[2], s.yaw, 1000.0 / g_det.last.ms(), g_det.last.worst, g_draws / g_frames,
                sw.sun, sw.lamps, sw.water, g_det.in_drop());
  g_rows += b;
  for (int i = 0; i < fd::kParts; ++i) std::snprintf(b, sizeof b, ",%.3f", g_det.last.mean(i)), g_rows += b;
  g_rows += "\r\n";
  g_draws = 0, g_frames = 0;
  if (++g_buffered >= 40) write_rows();
}

void cpu_state(float* run_ms, float* probe_us) {
  *run_ms = *probe_us = 0;
  if (!g_on) return;
  static ULONG64 last = 0;
  ULONG64 c = 0;
  QueryThreadCycleTime(GetCurrentThread(), &c);  // time-stamp counter ticks while the thread ran
  if (last && c > last) *run_ms = float(core::fast_clock::ms(c - last));
  last = c;
  const uint64_t t0 = core::fast_clock::now();
  static volatile uint32_t seed = 1;
  uint32_t x = seed;
  for (int i = 0; i < 2000; ++i) x = x * 1664525u + 1013904223u;  // each step waits for the one before: core speed only
  seed = x;
  *probe_us = float(core::fast_clock::ms(core::fast_clock::now() - t0) * 1000.0);
}

void flush(const char* why) {
  if (!g_on) return;
  if (g_det.close()) log_drop();
  write_rows();
  gpu_clock::log(why);
  cpu_core::log(why);
  CORE_LOG("fps_drop: %s: %u drops, %.1f s lost in them, %.0f s recorded", why, g_drops, g_lost / 1000.0, g_t / 1000.0);
}

}  // namespace mm9r::fps_drops
