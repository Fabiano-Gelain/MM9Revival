#include "game/frame_cap.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/frame_limiter.h"
#include "core/frame_stats.h"
#include "core/frametime_stats.h"
#include "core/hook.h"
#include "core/hotkey.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/pace_stats.h"
#include "game/step_timing.h"

namespace mm9r::frame_cap {
namespace {

// 0x40e105 frame limiter (cdecl, arg = frame duration in stopwatch ticks): if MaxFPS (float 0x49cc54) != 0,
// clamps it to [10, 200] and loops Sleep(1) on timeGetTime (1 ms steps) until the frame lasted 1/MaxFPS,
// at most 500 loops. Called once per frame from CClientMgr::Update at 0x40e6bc, after render
// (disassembly 0x40e105..0x40e1bd, 2026-12-04).
constexpr uintptr_t kLimiter = 0x40e105;
constexpr uint8_t kLimiterBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x0c, 0xd9, 0x05, 0x54, 0xcc, 0x49, 0x00};
float* const kMaxFps = reinterpret_cast<float*>(0x49cc54);

using LimiterFn = void(__cdecl*)(int);
LimiterFn g_orig = nullptr;

enum class Kind { engine, precise, off };
struct Mode {
  Kind kind;
  double fps;
  char label[40];
};
Mode g_modes[4];
std::atomic<int> g_requested{0};
int g_applied = -1;

bool g_installed = false;
bool g_meter = false;
float g_console_maxfps = 0.0f;  // MaxFPS as the game set it (autoexec.cfg), restored after engine mode
bool g_console_saved = false;
core::frame_limiter::Pacer g_pacer;
double g_prev_start = -1.0;
char g_extra[32] = "";  // set_label_extra()
char g_key[16] = "";    // key_label()

// frametime_stats keeps the pointer (and its totals per label): labels are interned in a static table.
void set_label(const char* mode) {
  static char table[16][96];
  static int used = 0;
  char l[96];
  std::snprintf(l, sizeof l, "%s%s%s", mode, g_extra[0] ? " " : "", g_extra);
  int i = 0;
  while (i < used && std::strcmp(table[i], l) != 0) ++i;
  if (i == used) {
    if (used == 16) return;  // full: the frames stay with the current label
    std::memcpy(table[used++], l, sizeof l);
  }
  core::frametime_stats::set_label(table[i]);
}

void apply(int index) {
  const Mode& m = g_modes[index];
  if (g_applied >= 0) {
    core::pace_stats::flush();
    if (g_meter) core::frametime_stats::flush();
  }
  // Leaving engine mode: give MaxFPS back its console/autoexec value.
  if (g_applied >= 0 && g_modes[g_applied].kind == Kind::engine) *kMaxFps = g_console_maxfps;
  g_applied = index;
  core::frame_limiter::reset(g_pacer, m.kind == Kind::precise ? 1000.0 / m.fps : 0.0);
  g_prev_start = -1.0;
  if (g_meter) set_label(m.label);
  CORE_LOG("limiter: mode %s", m.label);
}

}  // namespace

const char* key_label() { return g_key; }

void set_label_extra(const char* extra) {
  std::snprintf(g_extra, sizeof g_extra, "%s", extra ? extra : "");
  if (!g_meter || g_applied < 0) return;
  core::frametime_stats::flush();
  set_label(g_modes[g_applied].label);
}

namespace {

constexpr int kMaxFrameEnd = 4;
FrameEndCallback g_frame_end[kMaxFrameEnd] = {};
int g_frame_end_count = 0;

void __cdecl limiter_detour(int ticks) {
  if (!g_console_saved) {
    g_console_maxfps = *kMaxFps;
    g_console_saved = true;
  }
  const int want = g_requested.load(std::memory_order_relaxed);
  if (want != g_applied) apply(want);
  const Mode& m = g_modes[g_applied];
  double overshoot = -1.0;
  switch (m.kind) {
    case Kind::engine:
      *kMaxFps = static_cast<float>(m.fps);
      g_orig(ticks);
      break;
    case Kind::off:
      g_orig(ticks);
      break;
    case Kind::precise: {
      const double now = core::frame_stats::now_ms();
      const double release = core::frame_limiter::plan(g_pacer, now);
      if (release > now) overshoot = core::frame_limiter::wait_until(release);
      break;
    }
  }
  const double start = core::frame_stats::now_ms();
  if (g_meter) core::frametime_stats::frame(g_prev_start < 0.0 ? -1.0 : start - g_prev_start, overshoot);
  g_prev_start = start;
  for (int i = 0; i < g_frame_end_count; ++i) g_frame_end[i]();
}

void on_cycle_key() {
  const int next = (g_requested.load() + 1) % 4;
  g_requested.store(next);
  MessageBeep(MB_OK);
}

void set_mode(Mode& m, Kind kind, double fps, const char* label) {
  m.kind = kind;
  m.fps = fps;
  std::snprintf(m.label, sizeof m.label, "%s", label);
}

}  // namespace

const char* mode_label() {
  if (!g_installed) return "stock";
  const int i = g_applied >= 0 ? g_applied : g_requested.load(std::memory_order_relaxed);
  return g_modes[i].label;
}

void install(bool frametime_meter, bool cycle_key) {
  g_meter = frametime_meter;
  const std::string limiter = core::ini::get_str("Timing", "Limiter", "precise");
  const std::string max_fps = core::ini::get_str("Timing", "MaxFps", "auto");
  const int hz = core::frame_limiter::display_hz();
  const bool is_auto = _stricmp(max_fps.c_str(), "auto") == 0;
  double fps = is_auto ? 60.0 : std::atof(max_fps.c_str());
  // auto: the display rate once the server step clamp is lowered (D76), else the refresh divisor near 60
  // (above 100 fps the stock 10 ms clamp runs game time fast).
  const bool high = step_timing::high_fps_allowed();
  const double auto_fps = core::frame_limiter::refresh_locked_fps(hz, high && hz > 0 ? static_cast<double>(hz) : 60.0);
  if (!is_auto && fps <= 0.0) fps = 0.0;
  if (fps > 0.0 && fps < 10.0) fps = 10.0;  // the engine's own lower clamp
  const double fixed = fps > 0.0 ? fps : 60.0;
  const double engine_fps = is_auto ? auto_fps : fixed;

  char label[40];
  std::snprintf(label, sizeof label, "engine %.2f", engine_fps > 200.0 ? 200.0 : engine_fps);
  set_mode(g_modes[0], Kind::engine, engine_fps > 200.0 ? 200.0 : engine_fps, label);
  std::snprintf(label, sizeof label, "precise %.2f", fixed);
  set_mode(g_modes[1], Kind::precise, fixed, label);
  std::snprintf(label, sizeof label, "precise auto %.2f", auto_fps);
  set_mode(g_modes[2], Kind::precise, auto_fps, label);
  set_mode(g_modes[3], Kind::off, 0.0, "off");

  int start = 1;
  if (_stricmp(limiter.c_str(), "off") == 0 || (!is_auto && fps == 0.0)) start = 3;
  else if (_stricmp(limiter.c_str(), "engine") == 0) start = 0;
  else if (is_auto) start = 2;
  g_requested.store(start);

  if (g_meter) core::frametime_stats::configure(60000.0);
  g_installed = core::hook::install(kLimiter, kLimiterBytes, reinterpret_cast<void*>(&limiter_detour),
                                    reinterpret_cast<void**>(&g_orig), "frame_limiter (frame cap)");
  CORE_LOG("limiter: [Timing] Limiter=%s MaxFps=%s -> start %s; display %d Hz; %s timer%s", limiter.c_str(),
           max_fps.c_str(), g_modes[start].label, hz,
           core::frame_limiter::high_resolution_timer() ? "high-resolution" : "COARSE",
           g_installed ? "" : "; hook skipped: stock limiter");
  if (g_installed && cycle_key) {
    const std::string key = core::ini::get_str("Debug", "LimiterKey", "Num2");
    if (core::watch_hotkey(core::parse_hotkey(key.c_str()), &on_cycle_key)) {
      const size_t plus = key.rfind('+');
      std::snprintf(g_key, sizeof g_key, "%s", key.substr(plus == std::string::npos ? 0 : plus + 1).c_str());
      CORE_LOG("limiter: %s cycles engine -> precise -> precise auto -> off", key.c_str());
    }
  }
}

void on_frame_end(FrameEndCallback cb) {
  if (cb && g_frame_end_count < kMaxFrameEnd) g_frame_end[g_frame_end_count++] = cb;
}

void finish() {
  if (g_installed && g_meter) {
    core::frametime_stats::flush();
    core::frametime_stats::log_totals();
  }
}

}  // namespace mm9r::frame_cap
