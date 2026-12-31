// In-memory tests of the generic core. Exit code 0 = all passed. Writes scratch files under the
// directory given as argv[1].
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <intrin.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

#include "core/com_meter.h"
#include "core/d3d7_meter.h"
#include "core/first_seen.h"
#include "core/frame_limiter.h"
#include "core/frame_stats.h"
#include "core/byte_marks.h"
#include "core/fps_drop.h"
#include "core/frametime_stats.h"
#include "core/pace_stats.h"
#include "core/step_carry.h"
#include "core/hid_guard.h"
#include "core/hook.h"
#include "core/hotkey.h"
#include "core/input_memo.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/mark.h"
#include "core/memory_log.h"
#include "core/meters.h"
#include "core/pe.h"
#include "core/color_carry.h"
#include "core/mouse_config.h"
#include "core/projection.h"
#include "core/reproject.h"
#include "core/poly_fan.h"
#include "core/poly_match.h"
#include "core/portal_box.h"
#include "core/vis_keep.h"
#include "core/occl_items.h"
#include "core/occluders.h"
#include "core/wall_skip.h"
#include "core/seamless_strip.h"
#include "core/map_flags.h"
#include "core/map_fog.h"
#include "core/map_view.h"
#include "core/mirror_geo.h"
#include "core/mirror_props.h"
#include "core/save_list.h"
#include "core/smooth_normals.h"
#include "core/world_normals.h"
#include "core/sun_rule.h"
#include "core/water_reflect.h"
#include "core/grid_light.h"
#include "core/ray_world.h"
#include "core/water_wave.h"
#include "core/water_rain.h"
#include "core/sound_track.h"
#include "core/model_light.h"
#include "core/lamp_light.h"
#include "core/party_light.h"
#include "core/day_fog.h"
#include "core/loot_fade.h"
#include "core/rez.h"
#include "core/frame_window.h"
#include "core/fit_map.h"
#include "core/hud_edges.h"
#include "core/thread_sample.h"
#include "core/stack_scan.h"
#include "core/fast_clock.h"
#include "core/heap_shim.h"
#include "core/dyn_lights.h"
#include "core/write_ranges.h"
#include "core/lamp_view.h"
#include "core/skin_pose.h"
#include "core/world_lights.h"

namespace {
int g_failed = 0;

#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

std::wstring g_dir;

std::string read_file(const std::wstring& path) {
  std::string s;
  if (FILE* f = _wfopen(path.c_str(), L"rb")) {
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
    std::fclose(f);
  }
  return s;
}

void write_file(const std::wstring& path, const char* text) {
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) {
    std::printf("FAIL cannot write %ls\n", path.c_str());
    std::exit(1);
  }
  std::fputs(text, f);
  std::fclose(f);
}

// Hook targets: big enough for a 5-byte jump, never inlined, distinct bodies.
__declspec(noinline) int __cdecl target_a(int x) {
  volatile int v = x;
  return v * 3 + 1;
}
__declspec(noinline) int __cdecl target_b(int x) {
  volatile int v = x;
  return v * 7 + 2;
}
using Fn = int(__cdecl*)(int);
Fn g_orig_a = nullptr;
Fn g_orig_b = nullptr;
int __cdecl detour_a(int x) { return g_orig_a(x) + 1000; }
int __cdecl detour_b(int x) { return g_orig_b(x) + 2000; }

void test_log() {
  const std::wstring path = g_dir + L"\\core.log";
  write_file(path, "old session\n");
  core::log::init(path.c_str());
  CORE_LOG("hello %d", 42);
  for (int i = 0; i < 5; ++i) CORE_LOG_RATE(60000, "limited %d", i);
  core::log::shutdown();
  const std::string log = read_file(path);
  CHECK(log.find("] hello 42\r\n") != std::string::npos);
  CHECK(log.find("limited 0") != std::string::npos);
  CHECK(log.find("limited 1") == std::string::npos);
  CHECK(read_file(g_dir + L"\\core.prev.log") == "old session\n");
  core::log::init(path.c_str());  // the rest of the tests log here
}

void test_hooks() {
  uint8_t bytes_a[8];
  std::memcpy(bytes_a, reinterpret_cast<void*>(&target_a), sizeof(bytes_a));
  uint8_t wrong_b[8];
  std::memcpy(wrong_b, reinterpret_cast<void*>(&target_b), sizeof(wrong_b));
  wrong_b[0] ^= 0xff;

  CHECK(core::hook::install(reinterpret_cast<uintptr_t>(&target_a), bytes_a, reinterpret_cast<void*>(&detour_a),
                            reinterpret_cast<void**>(&g_orig_a), "target_a"));
  CHECK(!core::hook::install(reinterpret_cast<uintptr_t>(&target_b), wrong_b, reinterpret_cast<void*>(&detour_b),
                             reinterpret_cast<void**>(&g_orig_b), "target_b"));
  CHECK(!core::hook::install(0x10, bytes_a, reinterpret_cast<void*>(&detour_b), reinterpret_cast<void**>(&g_orig_b),
                             "unmapped"));
  Fn a = &target_a, b = &target_b;  // through pointers: no constant folding
  CHECK(a(2) == 1007);
  CHECK(b(2) == 16);
  const uint8_t nop[1] = {0x90};
  CHECK(!core::hook::patch(reinterpret_cast<uintptr_t>(&target_b), wrong_b, 4, nop, 1, "patch_b"));
  CHECK(b(2) == 16);
  // remove: original code back, and the same address can be hooked again (module reload, F5.0).
  CHECK(core::hook::remove(reinterpret_cast<uintptr_t>(&target_a), "target_a"));
  CHECK(std::memcmp(reinterpret_cast<void*>(&target_a), bytes_a, sizeof(bytes_a)) == 0);
  CHECK(a(2) == 7);
  CHECK(core::hook::install(reinterpret_cast<uintptr_t>(&target_a), bytes_a, reinterpret_cast<void*>(&detour_a),
                            reinterpret_cast<void**>(&g_orig_a), "target_a again"));
  CHECK(a(2) == 1007);
  CHECK(core::hook::stats().installed == 2);
  CHECK(core::hook::stats().skipped == 3);
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\core.log");
  CHECK(log.find("hook: target_a at") != std::string::npos && log.find("installed") != std::string::npos);
  CHECK(log.find("target_b at") != std::string::npos && log.find("skipped: unexpected code") != std::string::npos);
  CHECK(log.find("unmapped at 00000010 skipped: address not mapped") != std::string::npos);
  CHECK(log.find("patch: patch_b") != std::string::npos);
  core::log::init((g_dir + L"\\core2.log").c_str());
}

void test_ini_and_meters() {
  const std::wstring path = g_dir + L"\\test.ini";
  write_file(path,
             "[Debug]\r\nTestProfile=1 ; comment\r\nCrashDump = 2\r\nSnapshotKey=Ctrl+Shift+F11\r\n"
             "[Meters]\r\nforced_off=0\r\nforced_on=1\r\n");
  core::ini::set_path(path.c_str());
  CHECK(core::ini::get_int("Debug", "CrashDump", 1) == 2);
  CHECK(core::ini::get_int("Debug", "Missing", 7) == 7);
  CHECK(core::ini::get_bool("Debug", "TestProfile", false));
  CHECK(core::ini::get_str("Debug", "SnapshotKey", "") == "Ctrl+Shift+F11");
  CHECK(core::ini::get_str("Nope", "Nope", "dflt") == "dflt");

  // Override file (automatic A/B runs): its keys win, other keys still come from the main file.
  const std::wstring ov = g_dir + L"\\override.ini";
  write_file(ov, "[Debug]\r\nCrashDump=0\r\nAutoLoad=Start\r\n");
  core::ini::set_override_env(L"TEST_INI_OVERRIDE");
  SetEnvironmentVariableW(L"TEST_INI_OVERRIDE", ov.c_str());
  CHECK(core::ini::get_int("Debug", "CrashDump", 1) == 0);
  CHECK(core::ini::get_str("Debug", "AutoLoad", "") == "Start");
  CHECK(core::ini::get_str("Debug", "SnapshotKey", "") == "Ctrl+Shift+F11");
  SetEnvironmentVariableW(L"TEST_INI_OVERRIDE", nullptr);
  CHECK(core::ini::get_int("Debug", "CrashDump", 1) == 2);

  core::meters::configure("Debug", "TestProfile");
  CHECK(core::meters::test_profile());
  CHECK(core::meters::add("light_one", core::meters::Class::light, "q1"));
  CHECK(core::meters::add("heavy_one", core::meters::Class::heavy, "q2"));
  CHECK(!core::meters::add("forced_off", core::meters::Class::light, "q3"));

  write_file(path, "[Meters]\r\nforced_on=1\r\n");
  core::meters::configure("Debug", "TestProfile");
  CHECK(!core::meters::test_profile());
  CHECK(!core::meters::add("heavy_two", core::meters::Class::heavy, "q4"));
  CHECK(core::meters::add("forced_on", core::meters::Class::heavy, "q5"));
  core::meters::log_all();
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\core2.log");
  CHECK(log.find("meter: heavy_two        heavy off | q4") != std::string::npos);
  CHECK(log.find("meter: forced_on        heavy on  (ini override) | q5") != std::string::npos);
  core::log::init((g_dir + L"\\core3.log").c_str());
}

void test_hotkey() {
  const core::Hotkey k = core::parse_hotkey("Ctrl+Shift+F11");
  CHECK(k.vk == VK_F11 && k.ctrl && k.shift && !k.alt);
  const core::Hotkey p = core::parse_hotkey("alt+p");
  CHECK(p.vk == 'P' && p.alt && !p.ctrl);
  const core::Hotkey n = core::parse_hotkey("Ctrl+Num0");
  CHECK(n.vk == VK_NUMPAD0 && n.ctrl && !n.shift && !n.alt);
  CHECK(core::parse_hotkey("ctrl+num9").vk == VK_NUMPAD9);
  const core::Hotkey d = core::parse_hotkey("Num/");
  CHECK(d.vk == VK_DIVIDE && !d.ctrl && !d.shift && !d.alt);
  CHECK(core::parse_hotkey("Num.").vk == VK_DECIMAL);
  CHECK(core::parse_hotkey("Num?").vk == 0);
  CHECK(core::parse_hotkey("Ctrl+Num10").vk == 0);
  CHECK(core::parse_hotkey("Ctrl+F25").vk == 0);
  CHECK(core::parse_hotkey("Ctrl+").vk == 0);
  CHECK(core::parse_hotkey("Hyper+F1").vk == 0);
  // One event per press, none while held, a new one after release.
  core::HotkeyEdge e;
  CHECK(!e.pressed(false));
  CHECK(e.pressed(true));
  CHECK(!e.pressed(true));
  CHECK(!e.pressed(false));
  CHECK(e.pressed(true));
  CHECK(!core::watch_hotkey(core::parse_hotkey("Ctrl+"), +[] {}));
}

void test_mark() {
  core::log::shutdown();
  core::log::init((g_dir + L"\\mark.log").c_str());
  core::frame_stats::reset();
  core::frame_stats::frame_end(0.0);
  core::frame_stats::frame_end(10.0);
  core::frame_stats::frame_end(20.0);
  CHECK(core::frame_stats::frames() == 2);
  CHECK(core::mark::record() == 1);
  CHECK(core::mark::record() == 2);
  CHECK(!core::mark::start("Hyper+F1"));
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\mark.log");
  CHECK(log.find("mark 1: frame 2; private=") != std::string::npos);
  CHECK(log.find("mark 2: frame 2;") != std::string::npos && log.find("largest_free=") != std::string::npos);
  CHECK(log.find("mark: key 'Hyper+F1' not understood, mark key off") != std::string::npos);
  core::frame_stats::reset();
  core::log::init((g_dir + L"\\core4.log").c_str());
}

void test_pe_and_memory() {
  char at[160];
  core::pe::where(reinterpret_cast<uintptr_t>(&target_a), at, sizeof(at));
  CHECK(std::strncmp(at, "core_tests.exe+", 15) == 0);
  CHECK(core::pe::timestamp(GetModuleHandleW(nullptr)) != 0);
  const core::memory_log::Sample s = core::memory_log::sample();
  CHECK(s.virtual_used_mb > 0 && s.virtual_used_mb < 4096);
  CHECK(s.largest_free_mb > 0);
}
}  // namespace

// The G533 dongle collection read by tools/hidscan.py (docs/research/crashes_guards.md): 11 input value
// caps, three of them ranges (000A:0001-000A, 0001-003B, 0001-003E), 139 usages in all.
void test_hid_guard() {
  HIDP_VALUE_CAPS vc[11] = {};
  for (auto& c : vc) c.NotRange.Usage = 0x3b;
  const USHORT range_max[3] = {0x0a, 0x3b, 0x3e};
  const int range_at[3] = {4, 8, 10};
  for (int i = 0; i < 3; ++i) {
    vc[range_at[i]].IsRange = TRUE;
    vc[range_at[i]].Range.UsageMin = 1;
    vc[range_at[i]].Range.UsageMax = range_max[i];
  }
  CHECK(core::hid_guard::count_value_usages(vc, 11) == 139);
  CHECK(core::hid_guard::overruns(11, 139));
  CHECK(core::hid_guard::count_value_usages(&vc[4], 1) == 10);
  // 8BitDo "Ultimate 2" vendor collection: one range 0001-0002.
  HIDP_VALUE_CAPS pad = {};
  pad.IsRange = TRUE;
  pad.Range.UsageMin = 1;
  pad.Range.UsageMax = 2;
  CHECK(core::hid_guard::count_value_usages(&pad, 1) == 2 && core::hid_guard::overruns(1, 2));
  // Ordinary devices: one usage per cap (or a one-usage range) are left alone.
  HIDP_VALUE_CAPS axes[4] = {};
  axes[3].IsRange = TRUE;
  axes[3].Range.UsageMin = axes[3].Range.UsageMax = 0x30;
  CHECK(core::hid_guard::count_value_usages(axes, 4) == 4 && !core::hid_guard::overruns(4, 4));
  CHECK(core::hid_guard::count_value_usages(nullptr, 0) == 0 && !core::hid_guard::overruns(0, 0));
}

// Stall meter accounting: frames under the threshold stay silent, a stall line lists the counters that
// had work in that frame and the uncounted rest; totals cover every frame.
// Pace accounting: 160 steps/s with the step clamped to 10 ms -> game time x1.6; paused steps are idle and
// stay out of the ratio; a window line every 1 s of wall time; the first step (no previous) is ignored.
void test_pace_stats() {
  core::log::shutdown();
  core::log::init((g_dir + L"\\pace.log").c_str());
  namespace ps = core::pace_stats;
  ps::reset();
  ps::configure(1000.0, 10.0);
  ps::step(-1.0, 0.01);
  for (int i = 0; i < 160; ++i) ps::step(6.25, 0.01);  // exactly 1000 ms -> window closes
  CHECK(ps::current().steps == 0);
  for (int i = 0; i < 10; ++i) ps::step(50.0, 0.0);  // paused: 500 ms idle
  for (int i = 0; i < 10; ++i) ps::step(20.0, 0.02);  // 200 ms at real speed
  const ps::Window t = ps::totals();
  CHECK(t.steps == 170 && t.idle_steps == 10 && t.short_steps == 160);
  CHECK(t.game_s > 1.799 && t.game_s < 1.801);
  CHECK(t.min_ms == 6.25 && t.max_ms == 20.0);
  ps::log_totals();
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\pace.log");
  CHECK(log.find("pace: 1.0 s wall + 0.0 s idle, 160 steps (160.0/s), game time 1.60 s (x1.600), steps < 10 ms "
                 "100.0%, step min 6.25 avg 6.25") != std::string::npos);
  CHECK(log.find("pace totals: 1.2 s wall + 0.5 s idle, 170 steps") != std::string::npos);
  CHECK(log.find("(x1.500)") != std::string::npos);
  ps::reset();
  for (int i = 0; i < 10; ++i) ps::step(16.0, 0.016);
  ps::flush();  // mode switch mid-window: window closed, totals kept
  CHECK(ps::current().steps == 0 && ps::totals().steps == 10);
  ps::reset();
  // Step histogram and spread: a 1 ms clock at 180 fps gives steps alternating 5/6 ms.
  core::log::shutdown();
  core::log::init((g_dir + L"\\pace2.log").c_str());
  for (int i = 0; i < 100; ++i) ps::step(5.5, (i & 1) ? 0.006 : 0.005);
  ps::step(100.0, 0.05);  // one long step: >= 21 ms bucket
  const ps::Window h = ps::totals();
  CHECK(h.hist[5] == 50 && h.hist[6] == 50 && h.hist[ps::Window::kHistLast] == 1);
  // A load stall (engine clamps it to 0.2 s of game time) stays out of the ratio.
  ps::step(3000.0, 0.2);
  const ps::Window st = ps::totals();
  CHECK(st.steps == 101 && st.stall_steps == 1 && st.stall_ms == 3000.0 && st.game_s < 0.7);
  ps::log_totals();
  ps::reset();
  for (int i = 0; i < 100; ++i) ps::step(5.5, (i & 1) ? 0.006 : 0.005);
  CHECK(std::fabs(ps::game_step_sd_ms(ps::totals()) - 0.5) < 1e-6);
  ps::log_totals();
  core::log::shutdown();
  const std::string log2 = read_file(g_dir + L"\\pace2.log");
  CHECK(log2.find("pace totals steps: game step avg 5.500 sd 0.500 ms; 5 ms 50.0% 6 ms 50.0%") != std::string::npos);
  CHECK(log2.find("pace totals stalls: 1 steps > 250 ms, 3.0 s wall left out of the ratio") != std::string::npos);
  ps::reset();
}

void test_step_carry() {
  namespace sc = core::step_carry;
  CHECK(sc::truncate(5.9999) == 5 && sc::truncate(-1.0) == 0 && sc::truncate(16.0) == 16);
  // 5.555 ms steps (180 fps): stock gives 5 each (x0.90); carried, 1000 steps give 5555 ms in total.
  sc::Carry c;
  sc::Account stock, ours;
  for (int i = 0; i < 1000; ++i) {
    sc::add(stock, 5.555, sc::truncate(5.555));
    sc::add(ours, 5.555, sc::take(c, 5.555));
  }
  CHECK(stock.given_ms == 5000.0 && std::fabs(sc::ratio(stock) - 5000.0 / 5555.0) < 1e-9);
  CHECK(ours.given_ms == 5555.0 && std::fabs(sc::ratio(ours) - 1.0) < 1e-6);
  // A float step just under its whole ms (0.005f * 1000) counts as 5, not 4.
  sc::Carry f;
  CHECK(sc::take(f, static_cast<double>(0.005f) * 1000.0) == 5);
  // A world-load jump is truncated and clears the pending fraction.
  sc::Carry j;
  CHECK(sc::take(j, 0.6) == 0 && sc::take(j, 5000.7) == 5000 && j.acc_ms == 0.0);
  CHECK(sc::take(j, -3.0) == 0 && sc::ratio(sc::Account{}) == 0.0);
  // Anchored clock: base before the anchor, base moved after it (world load), timeGetTime wrap.
  CHECK(std::fabs(sc::anchored_clock_s(5000, 1000, 2.5) - 4.0025) < 1e-12);
  CHECK(std::fabs(sc::anchored_clock_s(5000, 9000, 4100.25) - 0.10025) < 1e-12);
  CHECK(std::fabs(sc::anchored_clock_s(10, 0xfffffff0u, 0.5) - 0.0265) < 1e-12);
}

void test_frame_limiter() {
  namespace fl = core::frame_limiter;
  // Planning with a fake clock: absolute deadlines, no drift from a late wake.
  fl::Pacer p;
  fl::reset(p, 16.0);
  CHECK(fl::plan(p, 100.0) == 100.0);   // first frame: released at once, cadence starts
  CHECK(fl::plan(p, 105.0) == 116.0);   // early: wait for the deadline
  CHECK(fl::plan(p, 116.5) == 132.0);   // previous wake 0.5 ms late: next deadline unchanged
  CHECK(fl::plan(p, 140.0) == 148.0);
  CHECK(fl::plan(p, 172.0) == 172.0);   // late by 8 ms (< 1 period): no wait, cadence kept
  CHECK(p.deadline_ms == 180.0);
  CHECK(fl::plan(p, 220.0) == 220.0);   // more than one period late: resync, no burst of short frames
  CHECK(p.deadline_ms == 236.0);
  fl::reset(p, 0.0);
  CHECK(fl::plan(p, 5.0) == 5.0);       // no cap
  // Refresh-locked rate.
  CHECK(std::fabs(fl::refresh_locked_fps(179, 60.0) - 179.0 / 3.0) < 1e-9);
  CHECK(fl::refresh_locked_fps(60, 60.0) == 60.0);
  CHECK(fl::refresh_locked_fps(144, 60.0) == 72.0);
  CHECK(fl::refresh_locked_fps(0, 60.0) == 60.0);
  CHECK(fl::refresh_locked_fps(30, 60.0) == 30.0);
  // Real clock: 120 frames at 60 fps with a variable fake workload (0-6 ms). The OS takes the CPU away
  // from a running thread for 2-10 ms now and then (even a pure spin, measured 2026-12-04), so single
  // frames can be late: the check is on the average, the median overshoot and the share of even frames.
  fl::reset(p, 1000.0 / 60.0);
  double prev = -1.0, sum = 0.0, worst = 0.0, worst_over = 0.0, overs[128];
  int n = 0, n_over = 0, even = 0;
  for (int i = 0; i < 121; ++i) {
    const double work_end = core::frame_stats::now_ms() + (i % 7);
    while (core::frame_stats::now_ms() < work_end) YieldProcessor();
    const double now = core::frame_stats::now_ms();
    const double release = fl::plan(p, now);
    if (release > now) {
      const double over = fl::wait_until(release);
      overs[n_over++] = over;
      if (over > worst_over) worst_over = over;
    }
    const double start = core::frame_stats::now_ms();
    if (prev >= 0.0) {
      const double d = start - prev;
      sum += d;
      ++n;
      if (d > worst) worst = d;
      if (d > 15.667 && d < 17.667) ++even;
    }
    prev = start;
  }
  const double avg = sum / n;
  std::sort(overs, overs + n_over);
  std::printf("frame_limiter: overshoot p50 %.3f p90 %.3f p99 %.3f ms over %d waits\n", overs[n_over / 2],
              overs[n_over * 9 / 10], overs[n_over * 99 / 100], n_over);
  std::printf("frame_limiter: high-res timer %d, avg %.3f ms, worst %.3f ms, overshoot max %.3f ms, within 1 ms %d/%d\n",
              fl::high_resolution_timer() ? 1 : 0, avg, worst, worst_over, even, n);
  CHECK(fl::high_resolution_timer());
  CHECK(avg > 16.47 && avg < 16.87);
  CHECK(overs[n_over / 2] < 0.1);
  CHECK(even >= n * 8 / 10);
}

// Fixed triangles (F5.6g, D349): a wall with a bright fifth corner on its top edge (DRANGHEIMCITY, polygon 3211), cut
// by a side of the view and drawn from other first corners: every point keeps the color of the whole polygon's fan.
void test_poly_fan() {
  namespace pf = core::poly_fan;
  const float p[5][3] = {{0, 0, 0}, {0, 352, 0}, {0, 352, 300}, {0, 352, 680}, {0, 0, 680}};
  const uint32_t g[5] = {95, 116, 201, 153, 138};
  uint32_t c[5];
  for (int i = 0; i < 5; ++i) c[i] = g[i] * 0x010101u;
  // View: eye at (-400, 200, 100) looking +x; screen x = z / depth, y = y / depth (any projection will do).
  auto vert = [&](double y, double z, uint32_t gray) {
    pf::Vert q = {};
    q.w[0] = 0, q.w[1] = y, q.w[2] = z;
    const double depth = 400 + 0.5 * z;  // turned view: the depth changes along the wall
    q.rhw = 1 / depth, q.x = 500 * (z - 100) / depth, q.y = 500 * (200 - y) / depth, q.z = 1 - 10 / depth;
    q.u = z / 64, q.v = y / 64, q.diffuse = 0xff000000u | gray * 0x010101u, q.spec = 0x80000000u;
    return q;
  };
  // Color of the whole polygon's fan at (y, z).
  auto want = [&](double y, double z) {
    for (int k = 1; k < 4; ++k) {
      const double ay = p[k][1], az = p[k][2], by = p[k + 1][1], bz = p[k + 1][2], d = ay * bz - az * by;
      const double wa = (y * bz - z * by) / d, wb = (ay * z - az * y) / d;
      if (wa >= -1e-9 && wb >= -1e-9 && wa + wb <= 1 + 1e-9) return g[0] * (1 - wa - wb) + g[k] * wa + g[k + 1] * wb;
    }
    return -1.0;
  };
  std::vector<pf::Vert> out;
  std::vector<pf::Vert> whole;
  for (int i = 0; i < 5; ++i) whole.push_back(vert(p[i][1], p[i][2], g[i]));
  CHECK(pf::refan(p, c, 5, whole.data(), 5, &out) == pf::Result::same);
  // Cut at z >= 80: two new corners, colors interpolated along the edges.
  std::vector<pf::Vert> cut = {vert(352, 80, uint32_t(116 + 85 * 80 / 300.0 + 0.5)), whole[2], whole[3], whole[4],
                               vert(0, 80, uint32_t(95 + 43 * 80 / 680.0 + 0.5))};
  double worst = 0, worst_stock = 0, area = 0;
  for (int root = 0; root < 5; ++root) {
    std::vector<pf::Vert> in;
    for (int i = 0; i < 5; ++i) in.push_back(cut[(i + root) % 5]);
    CHECK(pf::refan(p, c, 5, in.data(), 5, &out) == pf::Result::cut);
    CHECK(out.size() >= 9 && out.size() % 3 == 0);
    auto center = [&](const pf::Vert* t) {
      const double y = (t[0].w[1] + t[1].w[1] + t[2].w[1]) / 3, z = (t[0].w[2] + t[1].w[2] + t[2].w[2]) / 3;
      const double have = ((t[0].diffuse & 255) + (t[1].diffuse & 255) + (t[2].diffuse & 255)) / 3.0;
      return std::fabs(have - want(y, z));
    };
    area = 0;
    for (size_t i = 0; i < out.size(); i += 3) {
      worst = (std::max)(worst, center(&out[i]));
      const double ay = out[i + 1].w[1] - out[i].w[1], az = out[i + 1].w[2] - out[i].w[2];
      const double by = out[i + 2].w[1] - out[i].w[1], bz = out[i + 2].w[2] - out[i].w[2];
      area += std::fabs(ay * bz - az * by) / 2;
      for (int k = 0; k < 3; ++k) {  // screen values and u/v belong to the world point
        const pf::Vert q = vert(out[i + k].w[1], out[i + k].w[2], 0);
        CHECK(std::fabs(q.x - out[i + k].x) < 1e-6 && std::fabs(q.y - out[i + k].y) < 1e-6 && std::fabs(q.u - out[i + k].u) < 1e-6);
      }
    }
    CHECK(std::fabs(area - 352.0 * 600.0) < 1.0);  // nothing lost, nothing twice
    for (int i = 1; i + 1 < 5; ++i) {
      const pf::Vert t[3] = {in[0], in[i], in[i + 1]};
      worst_stock = (std::max)(worst_stock, center(t));
    }
  }
  std::printf("poly_fan: worst tone error %.2f (the client's fans %.1f)\n", worst, worst_stock);
  CHECK(worst < 1.0 && worst_stock > 8.0);
  // Two corners cut away and two new ones in their place: same count, same first corners, still cut again.
  std::vector<pf::Vert> far_cut = {whole[0], whole[1], whole[2], vert(352, 500, uint32_t(201 - 48 * 200 / 380.0 + 0.5)),
                                   vert(0, 500, uint32_t(95 + 43 * 500 / 680.0 + 0.5))};
  CHECK(pf::refan(p, c, 5, far_cut.data(), 5, &out) == pf::Result::cut);
  // Corner of the view inside the polygon (floor under the camera): still cut again; outside its tones: refused.
  std::vector<pf::Vert> inner = {vert(352, 80, 139), whole[2], vert(352, 500, 176), vert(150, 500, 140), vert(150, 80, 120)};
  CHECK(pf::refan(p, c, 5, inner.data(), 5, &out) == pf::Result::cut);
  double inner_worst = 0, inner_area = 0;
  for (size_t i = 0; i < out.size(); i += 3) {
    const double y = (out[i].w[1] + out[i + 1].w[1] + out[i + 2].w[1]) / 3, z = (out[i].w[2] + out[i + 1].w[2] + out[i + 2].w[2]) / 3;
    const double have = ((out[i].diffuse & 255) + (out[i + 1].diffuse & 255) + (out[i + 2].diffuse & 255)) / 3.0;
    inner_worst = (std::max)(inner_worst, std::fabs(have - want(y, z)));
    inner_area += std::fabs((out[i + 1].w[1] - out[i].w[1]) * (out[i + 2].w[2] - out[i].w[2]) -
                            (out[i + 1].w[2] - out[i].w[2]) * (out[i + 2].w[1] - out[i].w[1])) / 2;
  }
  CHECK(inner_worst < 1.0 && std::fabs(inner_area - 202.0 * 420.0) < 1.0);
  inner[3].diffuse = 0xffffffffu;
  CHECK(pf::refan(p, c, 5, inner.data(), 5, &out) == pf::Result::refused);
  cut[1].diffuse = 0xffffffffu;  // a light added to a corner: left alone
  CHECK(pf::refan(p, c, 5, cut.data(), 5, &out) == pf::Result::refused);
}

// F5.5ic: good windows make the baseline, a slow window starts a drop, a good one ends it; a load is no drop.
void test_fps_drop() {
  namespace fd = core::fps_drop;
  fd::Detector d(6.25);
  float good[fd::kParts] = {1.0f, 0.5f}, bad[fd::kParts] = {1.2f, 3.0f};
  int windows = 0, started = 0, ended = 0;
  auto run = [&](double ms, const float* p, int n) {
    for (int i = 0; i < n; ++i) {
      const fd::Result r = d.frame(ms, p);
      windows += r.window, started += r.started, ended += r.ended;
    }
  };
  run(5.0, good, 100);  // 2 windows
  CHECK(windows == 2 && started == 0 && d.has_base && std::fabs(d.base_ms - 5.0) < 1e-9);
  run(8.0, bad, 64);  // 32 frames of 8 ms = 256 ms: 2 slow windows, one drop
  CHECK(windows == 4 && started == 1 && ended == 0 && d.in_drop());
  run(5.0, good, 50);
  CHECK(ended == 1 && !d.in_drop() && d.drop.n == 64 && std::fabs(d.drop.ms() - 8.0) < 1e-9);
  CHECK(std::fabs(d.base[1] - 0.5) < 1e-6 && fd::grew_most(d.drop, d.base, 0, fd::kParts - 1) == 1);
  run(3000.0, bad, 1);  // a load
  run(5.0, good, 50);
  CHECK(started == 1 && ended == 1);
  run(8.0, bad, 32);
  CHECK(started == 2 && d.close() && !d.close());
}

void test_frametime_stats() {
  core::log::shutdown();
  core::log::init((g_dir + L"\\frametime.log").c_str());
  namespace ft = core::frametime_stats;
  ft::reset();
  ft::configure(1000.0);
  ft::set_label("precise 60.00");
  ft::frame(-1.0, -1.0);  // first frame: not counted
  for (int i = 0; i < 59; ++i) ft::frame(16.0, 0.1);
  ft::frame(25.0, -1.0);  // one late frame: 59*16 + 25 = 969 ms, window still open
  ft::Summary c = ft::current();
  CHECK(c.frames == 60 && c.over_20ms == 1 && c.waits == 59 && c.max_ms == 25.0);
  CHECK(std::fabs(c.p50_ms - 16.025) < 1e-9);
  CHECK(std::fabs(c.p99_ms - 25.025) < 1e-9);
  CHECK(std::fabs(c.overshoot_avg_ms - 0.1) < 1e-9);
  ft::frame(40.0, -1.0);  // 1009 ms -> window logged and cleared
  CHECK(ft::current().frames == 0);
  ft::set_label("engine 60.00");  // label switch closes the (empty) window
  ft::frame(17.0, -1.0);
  ft::set_label("off");
  CHECK(ft::current().frames == 0);  // switch flushed the engine frame
  ft::frame(6.0, -1.0);
  ft::flush();
  CHECK(ft::totals("precise 60.00").frames == 61);
  CHECK(ft::totals("engine 60.00").frames == 1 && ft::totals("off").frames == 1);
  ft::log_totals();
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\frametime.log");
  CHECK(log.find("frametime: precise 60.00: 61 frames in 1.0 s") != std::string::npos);
  CHECK(log.find("frametime: engine 60.00: 1 frames") != std::string::npos);
  CHECK(log.find("frametime totals: off: 1 frames") != std::string::npos);
  CHECK(log.find("> 20 ms 2; limiter waits 59, overshoot avg 0.100 max 0.100 ms") != std::string::npos);
  ft::reset();
  core::log::init((g_dir + L"\\slot.log").c_str());  // test_swap_slot reads it
}

void test_frame_stats() {
  core::log::shutdown();
  core::log::init((g_dir + L"\\stall.log").c_str());
  namespace fs = core::frame_stats;
  fs::reset();
  fs::configure(100.0);
  const int opt = fs::counter("optimize_retile");
  const int rd = fs::counter("read_file");
  CHECK(fs::counter("optimize_retile") == opt);
  CHECK(!fs::frame_end(1000.0));  // first call only starts the frame
  fs::add(opt, 5.0, 480000);
  CHECK(!fs::frame_end(1016.0));  // 16 ms: no line
  fs::add(opt, 30.0, 480000);
  fs::add(opt, 40.0, 480000);
  fs::add(rd, 10.0, 4096);
  CHECK(fs::frame_end(1166.0));  // 150 ms
  CHECK(!fs::frame_end(1182.0));  // counters were reset
  fs::log_totals();
  for (int i = 0; i < 40; ++i) fs::counter(("c" + std::to_string(i)).c_str());
  CHECK(fs::counter("overflow") == -1);
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\stall.log");
  CHECK(log.find("stall: frame 2 took 150 ms; optimize_retile 2 calls 70.0 ms (960000); read_file 1 calls 10.0 ms (4096); other 70.0 ms") != std::string::npos);
  CHECK(log.find("frame 1 took") == std::string::npos);
  CHECK(log.find("stall totals: 3 frames, 1 stalls (150 ms in stalls), worst frame 150 ms") != std::string::npos);
  CHECK(log.find("stall totals: optimize_retile 3 calls 75.0 ms (1440000)") != std::string::npos);
  fs::reset();
  core::log::init((g_dir + L"\\slot.log").c_str());
}

// Table slot swap: only when the slot points into the named module; a second swap keeps the original.
int __cdecl slot_target(int x) { return x + 1; }
int __cdecl slot_wrap(int x) { return x + 100; }
void test_swap_slot() {
  using Fn = int(__cdecl*)(int);
  void* table[2] = {reinterpret_cast<void*>(&slot_target),
                    reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTickCount"))};
  void* orig = nullptr;
  const int before = core::hook::stats().installed;
  CHECK(core::hook::swap_slot(&table[0], reinterpret_cast<void*>(&slot_wrap), &orig, "CORE_TESTS.EXE", "slot0"));
  CHECK(orig == reinterpret_cast<void*>(&slot_target));
  CHECK(reinterpret_cast<Fn>(table[0])(1) == 101);
  CHECK(core::hook::swap_slot(&table[0], reinterpret_cast<void*>(&slot_wrap), &orig, "core_tests.exe", "slot0 again"));
  CHECK(orig == reinterpret_cast<void*>(&slot_target));
  CHECK(core::hook::stats().installed == before + 1);
  void* orig1 = nullptr;
  CHECK(!core::hook::swap_slot(&table[1], reinterpret_cast<void*>(&slot_wrap), &orig1, "core_tests.exe", "slot1"));
  CHECK(orig1 == nullptr);
  CHECK(!core::hook::swap_slot(reinterpret_cast<void**>(0x10), reinterpret_cast<void*>(&slot_wrap), &orig1,
                               "core_tests.exe", "slot unmapped"));
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\slot.log");
  CHECK(log.find("hook: slot0 slot at") != std::string::npos);
  CHECK(log.find("slot0 again") == std::string::npos);
  CHECK(log.find("slot1 at") != std::string::npos && log.find("skipped: slot points into another module") != std::string::npos);
  CHECK(log.find("skipped: slot not mapped") != std::string::npos);
  core::log::init((g_dir + L"\\after.log").c_str());
}

void test_first_seen() {
  core::FirstSeen s(16);  // 16 slots, room for 8 keys
  CHECK(s.insert(42));
  CHECK(!s.insert(42));
  CHECK(s.contains(42) && !s.contains(43) && !s.contains(0));
  CHECK(s.insert(0));
  CHECK(s.contains(0));
  CHECK(!s.insert(0));
  for (uint64_t k = 100; k < 106; ++k) CHECK(s.insert(k));
  CHECK(s.size() == 8);
  CHECK(!s.insert(999));  // full: dropped, not stored
  CHECK(s.dropped() == 1);
  CHECK(!s.insert(105));  // still known
  s.clear();
  CHECK(s.size() == 0 && s.insert(42));
  const int32_t a[] = {1, 2, 3}, b[] = {1, 2, 4};
  CHECK(core::hash_words(a, 3) == core::hash_words(a, 3));
  CHECK(core::hash_words(a, 3) != core::hash_words(b, 3));
}

void test_mouse_config() {
  using core::mouse_config::soften_factory;
  auto file = [](const char* slider, const char* x, const char* y) {
    std::string s = "\"MaxFPS\" \"0\"\r\n";
    if (slider) s += std::string("\"MouseSensitivity\" \"") + slider + "\"\r\n";
    return s + "scale \"##mouse\" \"##y-axis\" " + y + "\r\nscale \"##mouse\" \"##x-axis\" " + x +
           "\r\nrangebind \"##mouse\" \"##Button 0\" 0.000000 0.000000 \"Attack\" \r\n";
  };
  auto run = [](std::string s, double* speed) {
    *speed = soften_factory(&s, 0.011991, 0.004625, 0.00383);
    return s;
  };
  double v = 0;
  const char* const f = "0.011991";
  CHECK(run(file("0.004625", f, f), &v) == file("0.003830", "0.003830", "0.003830") && v == 0.00383);
  CHECK(run(file(nullptr, f, f), &v) == "\"MouseSensitivity\" \"0.003830\"\r\n" + file(nullptr, "0.003830", "0.003830"));
  // Keys restored to their defaults in the options: the slider's own value comes back.
  CHECK(run(file("0.007000", f, f), &v) == file("0.007000", "0.007000", "0.007000") && v == 0.007);
  // Chosen by the player: slider and mouse agree (y negative = inverted), left alone.
  for (const std::string& s : {file("0.003830", "0.003830", "0.003830"), file(f, f, f), file("0.004625", "0.004625", "-0.004625"),
                               file("0.009000", "0.009000", "0.009000"), std::string(), std::string("scale \"##mouse\" \"##x-axis\"")})
    CHECK(run(s, &v) == s && v == 0);
}

void test_projection() {
  namespace pj = core::projection;
  auto close = [](double x, double y) { return std::fabs(x - y) < 1e-3; };
  // Square pixels: 90 x 73.74 deg on 4:3 (tan 1 vs tan 0.75).
  CHECK(close(pj::vertical_stretch(pj::rad(90), 2 * std::atan(0.75), 800, 600), 1.0));
  // The stock MM9 pair 90 x 67.5 deg on 800x600: tan(33.75 deg) = 0.6682 -> 0.75 / 0.6682.
  CHECK(close(pj::vertical_stretch(pj::rad(90), pj::rad(67.5), 800, 600), 0.75 / std::tan(pj::rad(33.75))));
  // Hor+: vertical 73.74 deg at 16:9 -> horizontal 106.26 deg.
  CHECK(close(pj::deg(pj::hor_plus_fov_x(2 * std::atan(0.75), 16, 9)), 106.260));
  CHECK(close(pj::deg(pj::rad(57.0)), 57.0));
  // Logical width for 600 lines: 16:9 -> 1067, 21:9 -> 1400, 16:10 -> 960, 4:3 and 5:4 keep 800.
  CHECK(pj::wide_width(2560, 1440, 600, 800) == 1067);
  CHECK(pj::wide_width(3440, 1440, 600, 800) == 1433);
  CHECK(pj::wide_width(2520, 1080, 600, 800) == 1400);
  CHECK(pj::wide_width(1920, 1200, 600, 800) == 960);
  CHECK(pj::wide_width(1600, 1200, 600, 800) == 800 && pj::wide_width(1280, 1024, 600, 800) == 800);
  // D79: the game's pair at 1067x600 (90, 90*600/1067) -> stock vertical 67.5 deg, square pixels, ~99.8 deg wide.
  const double w = 1067, h = 600;
  pj::FovPair p = pj::hor_plus_from_linear(pj::rad(90), pj::rad(90 * h / w), w, h, 4.0 / 3.0, 1.0);
  CHECK(p.ok && close(pj::deg(p.y), 67.5) && close(p.x, pj::hor_plus_fov_x(pj::rad(67.5), w, h)));
  CHECK(close(pj::vertical_stretch(p.x, p.y, w, h), 1.0) && std::fabs(pj::deg(p.x) - 99.8) < 0.1);
  // 21:9 (1400x600): ~114.6 deg; 4:3 (800x600): stretch removed, 83.4 deg wide.
  p = pj::hor_plus_from_linear(pj::rad(90), pj::rad(90 * 600 / 1400.0), 1400, 600, 4.0 / 3.0, 1.0);
  CHECK(p.ok && close(pj::deg(p.y), 67.5) && std::fabs(pj::deg(p.x) - 114.6) < 0.2);
  p = pj::hor_plus_from_linear(pj::rad(90), pj::rad(67.5), 800, 600, 4.0 / 3.0, 1.0);
  CHECK(p.ok && close(pj::deg(p.y), 67.5) && std::fabs(pj::deg(p.x) - 83.4) < 0.1);
  // Wizard Eye 105 deg: vertical 78.75 deg.
  p = pj::hor_plus_from_linear(pj::rad(105), pj::rad(105 * h / w), w, h, 4.0 / 3.0, 1.0);
  CHECK(p.ok && close(pj::deg(p.y), 78.75));
  // Wobble: the stock 4:3 output for (fx0 + d, 0.75 fx0 - d) and the wide output for the same phase (its d
  // shrunk by 800/1067) change each axis by the same tan ratio.
  const double fx0 = pj::rad(90), ds = pj::rad(2.5), dw = ds * 800.0 / w;
  const pj::FovPair s = pj::hor_plus_from_linear(fx0 + ds, 0.75 * fx0 - ds, 800, 600, 4.0 / 3.0, 1.0);
  const pj::FovPair n = pj::hor_plus_from_linear(fx0 + dw, fx0 * h / w - dw, w, h, 4.0 / 3.0, 1.0);
  const pj::FovPair s0 = pj::hor_plus_from_linear(fx0, 0.75 * fx0, 800, 600, 4.0 / 3.0, 1.0);
  const pj::FovPair n0 = pj::hor_plus_from_linear(fx0, fx0 * h / w, w, h, 4.0 / 3.0, 1.0);
  CHECK(s.ok && n.ok && close(pj::deg(s.y), pj::deg(n.y)) && pj::deg(n.y) < 67.5 - 1.0);
  CHECK(close(std::tan(s.x / 2) / std::tan(s0.x / 2), std::tan(n.x / 2) / std::tan(n0.x / 2)));
  // FovScale 1.1: vertical tan x 1.1; a pair that is not the game's rule is left alone.
  p = pj::hor_plus_from_linear(pj::rad(90), pj::rad(90 * h / w), w, h, 4.0 / 3.0, 1.1);
  CHECK(p.ok && close(std::tan(p.y / 2), 1.1 * std::tan(pj::rad(33.75))));
  p = pj::hor_plus_from_linear(pj::rad(90), pj::rad(10), w, h, 4.0 / 3.0, 1.0);
  CHECK(!p.ok && close(pj::deg(p.x), 90) && close(pj::deg(p.y), 10));
  // F4.4 letterbox band: stock {0,100,800,400} widened to 1067 -> rect (0,100,1067,500); the game's pair there
  // (90, 90*400/1067) -> stock vertical 45 deg (90 x 45 on 800x400), square pixels.
  int box[4] = {0, 100, 800, 400}, full[4] = {0, 0, 800, 600}, part[4] = {10, 100, 300, 200};
  CHECK(pj::widen_full_width_rect(box, 800, 1067) && box[0] == 0 && box[1] == 100 && box[2] == 1067 && box[3] == 400);
  CHECK(pj::widen_full_width_rect(full, 800, 1400) && full[2] == 1400 && full[3] == 600);
  CHECK(!pj::widen_full_width_rect(part, 800, 1067) && part[2] == 300);
  CHECK(!pj::widen_full_width_rect(box, 800, 1067) && box[2] == 1067);  // already wide: left
  const double sa = pj::band_stock_aspect(0, 100, 1067, 500, 1067, 600, 800);
  CHECK(close(sa, 2.0) && close(pj::band_stock_aspect(0, 0, 1067, 600, 1067, 600, 800), 4.0 / 3.0));
  CHECK(pj::band_stock_aspect(0, 100, 800, 500, 1067, 600, 800) == 0.0);  // the stock 800 band on a wide screen
  CHECK(pj::band_stock_aspect(0, 0, 1067, 700, 1067, 600, 800) == 0.0);
  p = pj::hor_plus_from_linear(pj::rad(90), pj::rad(90 * 400 / 1067.0), 1067, 400, sa, 1.0);
  CHECK(p.ok && close(pj::deg(p.y), 45.0) && close(pj::vertical_stretch(p.x, p.y, 1067, 400), 1.0));
  // Bars animation step (rect 0,40,1067,560: h 520): stock vertical 90 * 520 / 800.
  p = pj::hor_plus_from_linear(pj::rad(90), pj::rad(90 * 520 / 1067.0), 1067, 520,
                               pj::band_stock_aspect(0, 40, 1067, 560, 1067, 600, 800), 1.0);
  CHECK(p.ok && close(pj::deg(p.y), 90 * 520 / 800.0));
}

// Fitted image + mouse mapping, against the reference wrapper's measured mapping (hud_ui.md, F0.4):
// cursor (590,710) on 2560x1440 -> the game sees (112,295).
// LithTech-style camera for the reprojection tests: yaw/pitch view at pos, perspective fovX/fovY, near 7, far
// 8000, the whole PROJ scaled by 1/far (as d3d.ren's, docs/research/effects.md).
void lt_camera(double yaw, double pitch, const double* pos, double fx, double fy, float* view, float* proj) {
  const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
  // Camera axes in world (rows of the rotation): right, up, forward (left-handed, y up).
  const double r[3] = {cy, 0, -sy}, f[3] = {sy * cp, -sp, cy * cp};
  const double u[3] = {f[1] * r[2] - f[2] * r[1], f[2] * r[0] - f[0] * r[2], f[0] * r[1] - f[1] * r[0]};
  for (int k = 0; k < 16; ++k) view[k] = proj[k] = 0;
  for (int k = 0; k < 3; ++k) view[k * 4 + 0] = float(r[k]), view[k * 4 + 1] = float(u[k]), view[k * 4 + 2] = float(f[k]);
  for (int c = 0; c < 3; ++c) {
    const double* ax = c == 0 ? r : c == 1 ? u : f;
    view[12 + c] = float(-(pos[0] * ax[0] + pos[1] * ax[1] + pos[2] * ax[2]));
  }
  view[15] = 1;
  const double n = 7, fr = 8000, q = fr / (fr - n), s = 1.0 / fr;
  proj[0] = float(s / std::tan(fx / 2)), proj[5] = float(s / std::tan(fy / 2));
  proj[10] = float(q * s), proj[11] = float(s), proj[14] = float(-n * q * s);
}

void test_model_light_pair() {
  // F5.5d: light_pair == light() at visibility 0 and 1, bit for bit, over random models, lights and soft settings.
  namespace ml = core::model_light;
  uint32_t seed = 12345;
  auto rnd = [&](float lo, float hi) {
    seed = seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * float(seed >> 8) / float(1u << 24);
  };
  int bad = 0;
  for (int it = 0; it < 4000; ++it) {
    ml::Light ls[5];
    ml::Model m{};
    for (int i = 0; i < 3; ++i)
      m.grid[i] = rnd(0, 255), m.add[i] = rnd(0, 60), m.obj[i] = rnd(0.2f, 1.5f), m.sun_color[i] = rnd(0, 255);
    float sd[3] = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
    const float sl = std::sqrt(sd[0] * sd[0] + sd[1] * sd[1] + sd[2] * sd[2]) + 1e-6f;
    for (int i = 0; i < 3; ++i) m.sun_dir[i] = sd[i] / sl;
    m.nlights = static_cast<uint32_t>(it % 6);
    for (uint32_t i = 0; i < m.nlights && i < 5; ++i) {
      ml::Light& l = ls[i];
      l = {};
      for (int k = 0; k < 3; ++k) l.pos[k] = rnd(-300, 300), l.dir[k] = rnd(-1, 1), l.color[k] = rnd(0, 255);
      l.r2 = rnd(100, 600) * rnd(100, 600), l.inv_r2 = 1.0f / l.r2;
    }
    if (m.nlights > 5) m.nlights = 5;
    m.lights = ls;
    ml::Soft soft{};
    if (it & 1) soft.on = true, soft.knee = 192, soft.atten = 19, soft.ambient = rnd(0.5f, 1.2f), soft.lights = rnd(0.5f, 1.2f);
    const float pos[3] = {rnd(-200, 200), rnd(-200, 200), rnd(-200, 200)};
    float n[3] = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
    ml::Result a0, a1;
    CHECK(ml::light_pair(m, pos, n, soft, a0, a1));
    m.sun_vis = 0;
    const ml::Result b0 = ml::light(m, pos, n, soft);
    m.sun_vis = 1;
    const ml::Result b1 = ml::light(m, pos, n, soft);
    if (a0.r != b0.r || a0.g != b0.g || a0.b != b0.b || a1.r != b1.r || a1.g != b1.g || a1.b != b1.b ||
        std::memcmp(a0.rgb, b0.rgb, sizeof a0.rgb) != 0 || std::memcmp(a1.rgb, b1.rgb, sizeof a1.rgb) != 0)
      ++bad;
  }
  CHECK(bad == 0);
}

void test_twilight_fog() {
  namespace df = core::day_fog;
  CHECK(df::day_weight(4, 59, 59) == 0 && df::day_weight(5, 0, 0) == 0 && df::day_weight(5, 30, 0) == 0.5f);
  CHECK(df::day_weight(6, 0, 0) == 1 && df::day_weight(12, 0, 0) == 1 && df::day_weight(17, 0, 0) == 1);
  CHECK(df::day_weight(17, 45, 0) == 0.25f && df::day_weight(18, 0, 0) == 0 && df::day_weight(0, 30, 0) == 0);
  const df::Fog day{25, 4000, 0, 25, {127, 127, 127}}, night{25, 4500, 100000, 100000, {0, 0, 0}};
  // Cover of the sky at any depth, as d3d.ren 0x100092b0 works it out.
  const auto cover = [](const df::Fog& f, float z) { return (z - f.sky_start) / (f.sky_end - f.sky_start); };
  float last_end = 4500, last_cover = 0, last_rgb = 0;
  for (int i = 0; i <= 600; ++i) {
    const float w = i / 600.0f;
    const df::Fog f = df::blend(night, day, w, &df::kDusk);
    CHECK(std::fabs(cover(f, 10) - w) < 0.01f && std::fabs(cover(f, 5000) - w) < 0.01f);
    CHECK(std::fabs(f.end - last_end) < 2 && std::fabs(cover(f, 10) - last_cover) < 0.02f);
    CHECK(std::fabs(f.rgb[0] - last_rgb) < 2);  // no jump of the color
    CHECK(f.rgb[0] >= 0 && f.rgb[0] <= 255 && f.rgb[0] >= f.rgb[2]);
    last_end = f.end, last_cover = cover(f, 10), last_rgb = f.rgb[0];
  }
  // Close to the night the far land is nearly dark again.
  CHECK(df::blend(night, day, 1.0f / 6, &df::kDusk).rgb[0] < 45);
  // Both ends are the map's own fogs.
  CHECK(df::blend(night, day, 0, &df::kDawn).rgb[0] == 0 && df::blend(night, day, 1, &df::kDawn).rgb[0] == 127);
  CHECK(df::blend(night, day, 0, nullptr).end == 4500 && df::blend(night, day, 1, nullptr).end == 4000);
}

void test_loot_fade() {
  // The engine's countdown and the game's own step * 0.5 around ours: half a second at any frame rate.
  namespace lf = core::loot_fade;
  for (float fps : {30.0f, 60.0f, 100.0f, 144.0f, 180.0f, 240.0f, 500.0f, 1000.0f}) {
    const float step = 1.0f / fps;
    float alpha = 0, wait = 0.01f, time = 0;
    while (alpha < 1.0f && time < 10.0f) {
      time += step;
      wait -= step;
      if (wait > 1e-5f) continue;
      const float before = lf::before_update(alpha, step);
      CHECK(before >= alpha && before <= 1.0f);
      alpha = before + step * 0.5f;
      wait = 0.01f;
    }
    CHECK(time > 0.45f && time < 0.56f);
  }
  CHECK(lf::before_update(0.3f, 0.0f) == 0.3f);  // paused
}

void test_day_fog() {
  // Day fog from 5:00 to 16:59; the game took 12:xx for night and 0:xx for day.
  namespace df = core::day_fog;
  for (int h = 0; h < 24; ++h) {
    const bool night = h < 5 || h > 16;
    CHECK(df::is_night(h) == night);
    CHECK(df::decide(true, true, false, h) == (night ? df::Switch::off : df::Switch::none));
    CHECK(df::decide(false, true, false, h) == (night ? df::Switch::none : df::Switch::on));
    CHECK(df::decide(true, false, true, h) == (night ? df::Switch::none : df::Switch::off));
    CHECK(df::decide(false, false, true, h) == (night ? df::Switch::on : df::Switch::none));
    CHECK(df::decide(true, false, false, h) == df::Switch::none);
    CHECK(df::decide(false, false, false, h) == df::Switch::none);
  }
  CHECK(df::decide(true, true, false, -1) == df::Switch::none);
  CHECK(df::far_z(4500, true, 4000, 0, 20000) == 4500);        // day fog hides the cut
  CHECK(df::far_z(7500, true, 8000, 48, 20000) == 8000);       // cut before the fog ends
  CHECK(df::far_z(6000, true, 4500, 100000, 20000) == 20000);  // night fog, clear sky
  CHECK(df::far_z(6000, true, 15000, 1000, 20000) == 20000);   // clear weather
  CHECK(df::far_z(1e6f, false, 5000, 0, 20000) == 1e6f);       // never nearer than the game
  CHECK(df::far_z(6000, true, 4500, 100000, 0) == 6000);       // off
}

void test_party_light_state() {
  // F5.6d3: a member's effect list in the client layout (+0xa8, 0x20-byte entries, count +0x1ac): Torchlight
  // (6, 0x2a) amounts are summed as FUN_1004b650 does; other effects and entries past the count are ignored; a count
  // out of range reads nothing.
  namespace pl = core::party_light;
  uint8_t mem[0x1b0] = {};
  auto put = [&](int k, int32_t type, int32_t id, int32_t expiry, int32_t amount) {
    pl::Effect e = {type, id, 6, 0, expiry, amount, 0, 0};
    std::memcpy(mem + pl::kEffects + k * pl::kEffectSize, &e, sizeof e);
  };
  put(0, 6, 0x15, 900, 150);  // temple blessing (6, 0x15)
  put(1, 6, 0x2a, 3600, 2);
  put(2, 13, 0x2a, 3600, 7);  // other type, same id
  put(3, 6, 0x2a, 7200, 3);   // past the count below
  CHECK(pl::member_torch(mem + pl::kEffects, 3).amount == 2);
  CHECK(pl::member_torch(mem + pl::kEffects, 3).entries == 1);
  CHECK(pl::member_torch(mem + pl::kEffects, 3).first.expiry == 3600);
  CHECK(pl::member_torch(mem + pl::kEffects, 4).amount == 5);
  CHECK(pl::member_torch(mem + pl::kEffects, 1).amount == 0);
  CHECK(pl::member_torch(mem + pl::kEffects, 9).entries == 0);
  CHECK(pl::member_torch(mem + pl::kEffects, -1).entries == 0);
  // The layout constants match the decompiled offsets: last entry ends at the read cursor +0x1a8.
  static_assert(pl::kEffects + pl::kMaxEffects * pl::kEffectSize == 0x1a8, "layout");
}

void test_skin_pose() {
  // F5.6j2b (D507): the renderer's nodes are E = S x Nw (S = projection x view, Nw = world node). The camera taken
  // back from one node (S = E x inv(Nw)) projects the world-skinned point onto the engine's own screen vertex
  // (< 0.01 px); a second camera's S applied to the same world point equals that camera's own skinning.
  namespace sp = core::skin_pose;
  auto rot = [](double ax, double ay, double s, const double t[3], double m[16]) {
    const double cx = std::cos(ax), sx = std::sin(ax), cy = std::cos(ay), sy = std::sin(ay);
    const double r[16] = {cy * s, sx * sy * s, cx * sy * s, t[0], 0, cx * s, -sx * s, t[1],
                          -sy * s, sx * cy * s, cx * cy * s, t[2], 0, 0, 0, 1};
    std::memcpy(m, r, sizeof r);
  };
  // Screen: perspective with an 800x600 viewport after a view transform (eye at e, turned by ay); w = view z.
  auto screen = [&](const double e[3], double ay, double m[16]) {
    double v[16], vi[16], view[16];
    const double z[3] = {0, 0, 0};
    rot(0.1, ay, 1.0, z, v);
    CHECK(sp::inverse(v, vi));
    const double tr[16] = {1, 0, 0, -e[0], 0, 1, 0, -e[1], 0, 0, 1, -e[2], 0, 0, 0, 1};
    sp::mul(vi, tr, view);
    const double f = 400.0, n = 1.0, fa = 5000.0;
    const double p[16] = {f, 0, 400, 0, 0, -f, 300, 0, 0, 0, fa / (fa - n), -fa * n / (fa - n), 0, 0, 1, 0};
    sp::mul(p, view, m);
  };
  const double wt[3] = {120, -30, 800};
  double wd[16];
  rot(0.0, 0.7, 1.3, wt, wd);
  double nd[3][16];
  const double t0[3] = {0, 0, 0}, t1[3] = {0, 40, 5}, t2[3] = {10, 70, -3};
  rot(0, 0, 1, t0, nd[0]);
  rot(0.4, 0.2, 1, t1, nd[1]);
  rot(-0.3, 1.1, 1, t2, nd[2]);
  float nw[48];  // world nodes W x N
  for (int k = 0; k < 3; ++k) {
    double m[16];
    sp::mul(wd, nd[k], m);
    for (int i = 0; i < 16; ++i) nw[k * 16 + i] = static_cast<float>(m[i]);
  }
  const sp::Weight wv[3] = {{{10 * 0.6f, 5 * 0.6f, 2 * 0.6f, 0.6f}, 1},
                            {{-4 * 0.4f, 8 * 0.4f, 1 * 0.4f, 0.4f}, 2},
                            {{3, 30, -6, 1}, 0}};
  auto engine_nodes = [&](const double s[16], float out[48]) {
    for (int k = 0; k < 3; ++k) {
      double nk[16], m[16];
      sp::to_double(nw + k * 16, nk);
      sp::mul(s, nk, m);
      for (int i = 0; i < 16; ++i) out[k * 16 + i] = static_cast<float>(m[i]);
    }
  };
  const double e1[3] = {0, 50, 0}, e2[3] = {400, 300, 600};
  double s1[16], s2[16];
  screen(e1, 0.05, s1);
  screen(e2, -1.2, s2);
  float n1[48], n2[48];
  engine_nodes(s1, n1);
  engine_nodes(s2, n2);
  double c1[16], c1b[16], c2[16];
  CHECK(sp::camera_from_node(n1, nw, c1));
  CHECK(sp::camera_from_node(n1 + 16, nw + 16, c1b));  // any node gives the same camera
  CHECK(sp::camera_from_node(n2 + 32, nw + 32, c2));
  for (int i = 0; i < 16; ++i) CHECK(std::fabs(c1[i] - c1b[i]) < 1e-3 * (1 + std::fabs(c1[i])));
  double worst = 0;
  const struct { int first, count; } verts[2] = {{0, 2}, {2, 1}};
  for (const auto& v : verts) {
    double pw[4];
    sp::skin_world(nw, wv + v.first, v.count, pw);
    const float* en[2] = {n1, n2};
    const double* cs[2] = {c1, c2};
    for (int c = 0; c < 2; ++c) {
      float clip[4], scr[4];
      sp::skin_clip(en[c], wv + v.first, v.count, clip);
      sp::to_screen(clip, scr);
      double got[4];
      sp::world_to_screen(cs[c], pw, got);
      worst = (std::max)(worst, (std::max)(std::fabs(got[0] - scr[0]), std::fabs(got[1] - scr[1])));
      CHECK(std::fabs(got[3] - scr[3]) < 1e-5 * std::fabs(scr[3]));
    }
  }
  CHECK(worst < 0.01);  // pixels
  double id[16], inv[16], m[16];
  CHECK(sp::inverse(s1, inv));
  sp::mul(s1, inv, id);
  for (int i = 0; i < 16; ++i) m[i] = (i % 5 == 0) ? 1.0 : 0.0;
  for (int i = 0; i < 16; ++i) CHECK(std::fabs(id[i] - m[i]) < 1e-9);
  const double sing[16] = {1, 2, 3, 4, 2, 4, 6, 8, 0, 0, 1, 0, 0, 0, 0, 1};
  CHECK(!sp::inverse(sing, inv));
}

void test_lamp_view() {
  // F5.6j1b: lamp share (census rule), the camera from a lamp at a caster: basis unit and orthogonal, the target on
  // the axis, a sphere of radius half around it inside the cone and touching it, refusals (inside, too wide), and a
  // lamp straight above (chandelier) still gives a basis.
  namespace lv = core::lamp_view;
  const float lamp[3] = {100, 200, 300}, col[3] = {200, 120, 80};
  const float at0[3] = {100, 200, 300}, at1[3] = {100, 100, 300}, at2[3] = {100, 0, 300}, at3[3] = {100, -50, 300};
  CHECK(std::fabs(lv::share(lamp, 200, col, at0) - 200.0f) < 1e-3f);
  CHECK(std::fabs(lv::share(lamp, 200, col, at1) - 100.0f) < 1e-3f);
  CHECK(lv::share(lamp, 200, col, at2) == 0.0f && lv::share(lamp, 200, col, at3) == 0.0f);
  CHECK(lv::share(lamp, 0, col, at1) == 0.0f);
  // F5.6j2d: a lamp behind a wall takes none of the 2 places; weak ones end the search; no wall: the 2 strongest.
  const float sh[5] = {121, 116, 91, 45, 22};
  int got[2] = {-1, -1};
  CHECK(lv::pick(sh, 5, 40, 2, [](int) { return false; }, got) == 2 && got[0] == 0 && got[1] == 1);
  CHECK(lv::pick(sh, 5, 40, 2, [](int i) { return i == 0 || i == 2; }, got) == 2 && got[0] == 1 && got[1] == 3);
  CHECK(lv::pick(sh, 5, 40, 2, [](int i) { return i < 3; }, got) == 1 && got[0] == 3);
  CHECK(lv::pick(sh, 5, 40, 2, [](int) { return true; }, got) == 0);
  // Cube signature: order free, the same for noise under a unit, new for an item taken, put down or moved.
  const float pa[3] = {100, 20, -300}, pb[3] = {104.2f, 20, -300}, pn[3] = {100.3f, 20, -300};
  const uint64_t ma = lv::prop_mark(0x4470344, pa), mb = lv::prop_mark(0x446f39c, pb);
  CHECK(ma + mb == mb + ma && lv::prop_mark(0x4470344, pn) == ma);
  CHECK(ma + mb != ma && ma != mb && lv::prop_mark(0x4470344, pb) != ma);
  // A lamp ranked before its room was loaded (F5.6j2c): asked again when the props come, not while they stay, and the
  // request lasts until the list is made anew, also when the props leave meanwhile.
  lv::ReachState rs;
  CHECK(!lv::reach_look(rs, 0) && lv::reach_look(rs, ma) && lv::reach_look(rs, 0));
  rs = {ma + mb, false};
  CHECK(!lv::reach_look(rs, mb + ma) && lv::reach_look(rs, ma));
  const float tgt[3] = {340, 150, 120};
  lv::Aim a;
  CHECK(lv::aim(lamp, tgt, 64, 2.6f, &a));
  auto dot = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
  CHECK(std::fabs(dot(a.f, a.f) - 1) < 1e-5f && std::fabs(dot(a.r, a.r) - 1) < 1e-5f && std::fabs(dot(a.u, a.u) - 1) < 1e-5f);
  CHECK(std::fabs(dot(a.f, a.r)) < 1e-5f && std::fabs(dot(a.f, a.u)) < 1e-5f && std::fabs(dot(a.r, a.u)) < 1e-5f);
  CHECK(a.u[1] > 0);  // up stays up
  float v[3];
  lv::to_view(lamp, a, tgt, v);
  CHECK(std::fabs(v[0]) < 1e-3f && std::fabs(v[1]) < 1e-3f && std::fabs(v[2] - a.dist) < 1e-2f);
  const float t = std::tan(a.fov * 0.5f);
  float worst = 0;
  bool inside = true;
  for (int i = 0; i < 64; ++i)
    for (int j = 0; j < 32; ++j) {
      const float th = 6.2831853f * i / 64, ph = 3.1415927f * (j + 0.5f) / 32;
      const float p[3] = {tgt[0] + 64 * std::sin(ph) * std::cos(th), tgt[1] + 64 * std::cos(ph),
                          tgt[2] + 64 * std::sin(ph) * std::sin(th)};
      lv::to_view(lamp, a, p, v);
      const float m = (std::max)(std::fabs(v[0]), std::fabs(v[1])) / v[2];
      inside = inside && v[2] > 0 && m <= t * 1.0001f;
      worst = (std::max)(worst, std::sqrt(v[0] * v[0] + v[1] * v[1]) / v[2]);
    }
  CHECK(inside);
  CHECK(worst > t * 0.98f);  // the cone just holds the sphere (not much wider)
  const float near_t[3] = {130, 200, 300};
  CHECK(!lv::aim(lamp, near_t, 64, 2.6f, &a));  // lamp inside the sphere
  const float mid_t[3] = {170, 200, 300};
  CHECK(!lv::aim(lamp, mid_t, 64, 1.0f, &a));   // cone too wide
  const float below[3] = {100, -100, 300};
  CHECK(lv::aim(lamp, below, 64, 2.6f, &a));
  CHECK(std::fabs(dot(a.r, a.r) - 1) < 1e-5f && std::fabs(dot(a.f, a.r)) < 1e-5f && a.f[1] < -0.99f);
  // Cube faces: every direction lands inside the face of its largest axis (|x|, |y| <= z), well inside the margin.
  bool faces_ok = true;
  const float o3[3] = {0, 0, 0};
  for (int i = 0; i < 2000; ++i) {
    const float th = 6.2831853f * (i * 0.618034f - std::floor(i * 0.618034f)), zc = 1.0f - 2.0f * (i + 0.5f) / 2000;
    const float rr = std::sqrt(1 - zc * zc), dd[3] = {rr * std::cos(th), zc, rr * std::sin(th)};
    const lv::Aim fa = lv::face(lv::face_of(dd), 1.1f);
    lv::to_view(o3, fa, dd, v);
    faces_ok = faces_ok && v[2] > 0 && std::fabs(v[0]) <= v[2] * 1.0001f && std::fabs(v[1]) <= v[2] * 1.0001f;
  }
  CHECK(faces_ok);
  CHECK(std::fabs(lv::face(0, 1.1f).fov - 2 * std::atan(1.1f)) < 1e-6f && lv::face(2, 1.1f).f[1] == 1.0f);
  // Tile matrices (F5.6j2b2): a point on the cone's edge lands at ndc x or y = +-1, the target at the center, depth 0 at
  // the near plane and 1 at the far one.
  {
    CHECK(lv::aim(lamp, tgt, 64, 2.6f, &a));
    float view[16], proj[16];
    lv::matrices(lamp, a, 7.0f, 100000.0f, view, proj);
    auto ndc = [&](const float p[3], float o[3]) {
      float vv[4], c[4];
      for (int k = 0; k < 4; ++k) vv[k] = p[0] * view[k] + p[1] * view[4 + k] + p[2] * view[8 + k] + view[12 + k];
      for (int k = 0; k < 4; ++k) c[k] = vv[0] * proj[k] + vv[1] * proj[4 + k] + vv[2] * proj[8 + k] + vv[3] * proj[12 + k];
      for (int k = 0; k < 3; ++k) o[k] = c[k] / c[3];
    };
    float o[3];
    ndc(tgt, o);
    CHECK(std::fabs(o[0]) < 1e-4f && std::fabs(o[1]) < 1e-4f);
    const float t2 = std::tan(a.fov * 0.5f) * a.dist;  // right edge at the target's distance
    const float edge[3] = {tgt[0] + a.r[0] * t2, tgt[1] + a.r[1] * t2, tgt[2] + a.r[2] * t2};
    ndc(edge, o);
    CHECK(std::fabs(o[0] - 1) < 1e-4f && std::fabs(o[1]) < 1e-4f);
    const float up_e[3] = {tgt[0] + a.u[0] * t2, tgt[1] + a.u[1] * t2, tgt[2] + a.u[2] * t2};
    ndc(up_e, o);
    CHECK(std::fabs(o[1] - 1) < 1e-4f);
    const float at_near[3] = {lamp[0] + a.f[0] * 7, lamp[1] + a.f[1] * 7, lamp[2] + a.f[2] * 7};
    ndc(at_near, o);
    CHECK(std::fabs(o[2]) < 1e-4f);
  }
  // Model space -> world and back (party_light::to_model is the inverse): yaw 90 deg, moved.
  const float m[16] = {0, 0, 1, -496, 0, 1, 0, 34, -1, 0, 0, 64, 0, 0, 0, 1};
  const float mp[3] = {-256, 63, 78};
  float wp[3], back[3];
  lv::to_world(m, mp, wp);
  CHECK(std::fabs(wp[0] - (-418)) < 1e-3f && std::fabs(wp[1] - 97) < 1e-3f && std::fabs(wp[2] - 320) < 1e-3f);
  CHECK(core::party_light::to_model(m, wp, back));
  CHECK(std::fabs(back[0] - mp[0]) < 1e-3f && std::fabs(back[1] - mp[1]) < 1e-3f && std::fabs(back[2] - mp[2]) < 1e-3f);
  // F5.6j2c: a scaled model (m = R x s) gets its light entries by the transpose, s^2 off: table at 2960 17 -1008, scale
  // 1.2, yaw 90 deg, lamp 2944 64 -992 (read as 2937 85 -985 before). An unscaled model's entry is kept as it is.
  for (const float s : {1.2f, 1.0f, 0.5f}) {
    const float sm[16] = {0, 0, s, 2960, 0, s, 0, 17, -s, 0, 0, -1008, 0, 0, 0, 1}, sl[3] = {2944, 64, -992};
    const float d[3] = {sl[0] - sm[3], sl[1] - sm[7], sl[2] - sm[11]};
    float e[3], q[3], w[3];
    for (int k = 0; k < 3; ++k) e[k] = sm[k] * d[0] + sm[4 + k] * d[1] + sm[8 + k] * d[2];  // the engine: transpose
    lv::entry_to_world(sm, e, w);
    CHECK(std::fabs(w[0] - sl[0]) + std::fabs(w[1] - sl[1]) + std::fabs(w[2] - sl[2]) < 0.01f);
    CHECK(std::fabs(lv::entry_to_model(sm, e, q) - s * s) < 1e-4f);
    CHECK(core::party_light::to_model(sm, sl, back) &&
          std::fabs(q[0] - back[0]) + std::fabs(q[1] - back[1]) + std::fabs(q[2] - back[2]) < 0.01f);
    if (s == 1.0f) CHECK(q[0] == e[0] && q[1] == e[1] && q[2] == e[2]);
  }
}

void test_world_lights() {
  // F5.6j2a (D505): Light records of a world .DAT: two lights (one without BrightScale = 1), a DirLight and a stray
  // "Light" string that is no record are told apart; find by position and radius.
  namespace wl = core::world_lights;
  std::vector<uint8_t> d = {1, 2, 3};
  auto word = [&](uint32_t v) { d.push_back(uint8_t(v)), d.push_back(uint8_t(v >> 8)); };
  auto str = [&](const char* s) { word(uint32_t(std::strlen(s))); d.insert(d.end(), s, s + std::strlen(s)); };
  auto prop = [&](const char* name, uint8_t type, const void* data, uint32_t size) {
    str(name);
    d.push_back(type);
    for (int k = 0; k < 4; ++k) d.push_back(0);
    word(size);
    const uint8_t* b = static_cast<const uint8_t*>(data);
    d.insert(d.end(), b, b + size);
  };
  auto light = [&](const char* cls, const float pos[3], float r, const float col[3], float bright, bool with_bright) {
    str(cls);
    const uint32_t n = with_bright ? 5 : 4;
    for (int k = 0; k < 4; ++k) d.push_back(uint8_t(n >> (8 * k)));
    prop("Name", 0, "\x03\x00L1", 4);
    prop("Pos", 1, pos, 12);
    prop("LightRadius", 3, &r, 4);
    prop("LightColor", 2, col, 12);
    if (with_bright) prop("BrightScale", 3, &bright, 4);
  };
  const float p1[3] = {-384, 96, 0}, c1[3] = {255, 172, 47}, p2[3] = {10, 20, 30}, c2[3] = {255, 255, 159};
  light("Light", p1, 100, c1, 0.8f, true);
  str("Light");  // a stray name: no property list after it
  word(0xffff);
  light("DirLight", p2, 400, c2, 0.5f, true);
  light("Light", p2, 300, c2, 0, false);
  const std::vector<wl::MapLight> v = wl::read(d.data(), d.size());
  CHECK(v.size() == 2);
  if (v.size() == 2) {
    CHECK(v[0].radius == 100 && v[0].bright == 0.8f && v[0].color[2] == 47 && v[0].pos[0] == -384);
    CHECK(v[1].radius == 300 && v[1].bright == 1.0f && v[1].pos[2] == 30);
    const float q[3] = {-384.4f, 96, 0.3f};
    CHECK(wl::find(v, q, 100, 1.0f) == &v[0]);
    CHECK(wl::find(v, q, 300, 1.0f) == nullptr);
    CHECK(wl::find(v, p2, 300, 1.0f) == &v[1]);
  }
  CHECK(wl::read(d.data(), 5).empty());  // cut short: nothing read past the end
}

void test_party_light_math() {
  // F5.6d3: rank radius, the soft falloff (1 at the light, 0 at the radius, falling), the facing share, a world point
  // moved into a model's space (rotated, scaled, moved: back again with the transform) and the eye of a view matrix.
  namespace pl = core::party_light;
  CHECK(pl::radius_for(0) == 92.0f && pl::radius_for(1) == 92.0f && pl::radius_for(2) == 180.0f);
  CHECK(pl::radius_for(4) == 360.0f && pl::radius_for(9) == 360.0f);
  CHECK(pl::falloff(0, 100, 2) == 1.0f);
  CHECK(pl::falloff(100, 100, 2) == 0.0f && pl::falloff(150, 100, 2) == 0.0f);
  float last = 2.0f;
  bool falling = true;
  for (int i = 0; i < 100; ++i) {
    const float f = pl::falloff(float(i), 100.0f, 2.0f);
    falling = falling && f < last;
    last = f;
  }
  CHECK(falling);
  const float light[3] = {0, 0, 0}, p[3] = {0, -50, 0}, up[3] = {0, 1, 0}, side[3] = {1, 0, 0};
  const float f0 = pl::falloff(2500, 10000, 2);
  CHECK(std::fabs(pl::at_point(p, up, light, 10000, 2, 1) - f0) < 1e-6f);    // facing the light
  CHECK(std::fabs(pl::at_point(p, side, light, 10000, 2, 1)) < 1e-6f);       // edge-on, full facing share
  CHECK(std::fabs(pl::at_point(p, side, light, 10000, 2, 0.5f) - f0 * 0.5f) < 1e-6f);
  CHECK(std::fabs(pl::at_point(p, side, light, 10000, 2, 0) - f0) < 1e-6f);  // facing ignored
  // Transform: yaw 30 deg, scale 2, move (100, 20, -50), row-major, translation in column 3.
  const float c = std::cos(0.5236f), sn = std::sin(0.5236f);
  const float m[16] = {2 * c, 0, 2 * sn, 100, 0, 2, 0, 20, -2 * sn, 0, 2 * c, -50, 0, 0, 0, 1};
  const float mp[3] = {3, -7, 11};
  const float w[3] = {m[0] * mp[0] + m[1] * mp[1] + m[2] * mp[2] + m[3], m[4] * mp[0] + m[5] * mp[1] + m[6] * mp[2] + m[7],
                      m[8] * mp[0] + m[9] * mp[1] + m[10] * mp[2] + m[11]};
  float back[3];
  CHECK(pl::to_model(m, w, back));
  CHECK(std::fabs(back[0] - 3) < 1e-3f && std::fabs(back[1] + 7) < 1e-3f && std::fabs(back[2] - 11) < 1e-3f);
  const float zero[16] = {};
  CHECK(!pl::to_model(zero, w, back));
  // View = R (world - eye) with R the same yaw: eye_of_view gives the eye back.
  const float eye[3] = {500, 64, -1200};
  float v[16] = {c, 0, sn, 0, 0, 1, 0, 0, -sn, 0, c, 0, 0, 0, 0, 1};
  for (int r = 0; r < 3; ++r) v[r * 4 + 3] = -(v[r * 4] * eye[0] + v[r * 4 + 1] * eye[1] + v[r * 4 + 2] * eye[2]);
  float e[3];
  pl::eye_of_view(v, e);
  CHECK(std::fabs(e[0] - 500) < 1e-2f && std::fabs(e[1] - 64) < 1e-2f && std::fabs(e[2] + 1200) < 1e-2f);
  // A lamp set light with its own falloff (pad = atten + 1) in soft mode: the party falloff, not the set's.
  namespace ll = core::lamp_light;
  ll::Set set = {};
  set.count = 1, set.mode = 1, set.atten = 19, set.scale = 1, set.knee = 255;
  set.l[0].r2 = 10000, set.l[0].inv_r2 = 1e-4f, set.l[0].color[0] = 100, set.l[0].pad = 3;
  const float vp[3] = {0, -50, 0}, vn[3] = {0, 1, 0};
  float out[3];
  ll::lamp_sum(set, vp, vn, out);
  CHECK(std::fabs(out[0] - 100 * pl::falloff(2500, 10000, 2)) < 1e-3f);
  set.l[0].pad = 0;
  ll::lamp_sum(set, vp, vn, out);
  CHECK(std::fabs(out[0] - 100 * pl::falloff(2500, 10000, 19)) < 1e-3f);
}

void test_lamp_light() {
  // F5.6d2: the per-pixel lamp light in engine mode (0) evaluated at a vertex = the engine's own model light: base
  // (no lights) + lamps x object color = light() with the lights, over random models (before the clip, and the bytes
  // after a hard clip within 1).
  namespace ml = core::model_light;
  namespace ll = core::lamp_light;
  uint32_t seed = 777;
  auto rnd = [&](float lo, float hi) {
    seed = seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * float(seed >> 8) / float(1u << 24);
  };
  int bad_rgb = 0, bad_byte = 0, lit = 0;
  for (int it = 0; it < 4000; ++it) {
    ml::Light ls[5];
    ml::Model m{};
    for (int i = 0; i < 3; ++i)
      m.grid[i] = rnd(0, 200), m.add[i] = rnd(0, 40), m.obj[i] = rnd(0.2f, 1.2f), m.sun_color[i] = rnd(0, 255);
    float sd[3] = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
    const float sl = std::sqrt(sd[0] * sd[0] + sd[1] * sd[1] + sd[2] * sd[2]) + 1e-6f;
    for (int i = 0; i < 3; ++i) m.sun_dir[i] = sd[i] / sl;
    m.sun_vis = rnd(0, 1);
    m.nlights = 1 + static_cast<uint32_t>(it % 5);
    ll::Set set{};
    for (uint32_t i = 0; i < m.nlights; ++i) {
      ml::Light& l = ls[i];
      l = {};
      float d[3] = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
      const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-6f;
      for (int k = 0; k < 3; ++k) l.pos[k] = rnd(-300, 300), l.dir[k] = d[k] / dl, l.color[k] = rnd(0, 255);
      l.r2 = rnd(100, 600) * rnd(100, 600), l.inv_r2 = 1.0f / l.r2;
      ll::Light& o = set.l[i];
      std::memcpy(o.pos, l.pos, sizeof o.pos), std::memcpy(o.color, l.color, sizeof o.color);
      std::memcpy(o.dir, l.dir, sizeof o.dir);
      o.inv_r2 = l.inv_r2, o.r2 = l.r2;
    }
    m.lights = ls;
    std::memcpy(set.obj, m.obj, sizeof set.obj);
    set.count = float(m.nlights), set.knee = 255, set.mode = 0;
    const float pos[3] = {rnd(-200, 200), rnd(-200, 200), rnd(-200, 200)};
    float n[3] = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
    const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) + 1e-6f;
    for (float& v : n) v /= nl;
    const ml::Result full = ml::light(m, pos, n, ml::Soft{});
    ml::Model mb = m;
    mb.nlights = 0;
    const ml::Result base = ml::light(mb, pos, n, ml::Soft{});
    float px[3], sum[3];
    ll::lamp_sum(set, pos, n, sum);
    for (int c = 0; c < 3; ++c) px[c] = base.rgb[c] + sum[c] * set.obj[c];  // pixel() before its knee
    bool any = false;
    for (int c = 0; c < 3; ++c) {
      if (std::fabs(px[c] - full.rgb[c]) > 0.01f + 1e-4f * std::fabs(full.rgb[c])) ++bad_rgb;
      any = any || px[c] > base.rgb[c] + 0.5f;
      const int hb = int(std::lround(ll::knee_clip(px[c], 255.0f)));
      const int eb = c == 0 ? full.r : c == 1 ? full.g : full.b;
      if (std::abs(hb - eb) > 1) ++bad_byte;
    }
    lit += any;
  }
  CHECK(bad_rgb == 0);
  CHECK(bad_byte == 0);
  CHECK(lit > 500);  // the lights reached many of the vertices
  // Soft mode (1): zero at the radius, continuous inside, light from the pixel's own direction (a normal facing the
  // light gets more than one facing away gets: none).
  ll::Set s{};
  s.count = 1, s.mode = 1, s.atten = 19, s.scale = 1, s.knee = 192;
  s.obj[0] = s.obj[1] = s.obj[2] = 1;
  s.l[0].pos[0] = 0, s.l[0].pos[1] = 0, s.l[0].pos[2] = 0;
  s.l[0].r2 = 400 * 400.0f, s.l[0].inv_r2 = 1.0f / s.l[0].r2;
  s.l[0].color[0] = s.l[0].color[1] = s.l[0].color[2] = 255;
  s.l[0].dir[1] = 1;  // unused in mode 1
  const float toward[3] = {-1, 0, 0}, away[3] = {1, 0, 0};
  float o[3];
  const float p_in[3] = {100, 0, 0}, p_edge[3] = {399.9f, 0, 0}, p_out[3] = {401, 0, 0};
  ll::lamp_sum(s, p_in, toward, o);
  const float near_v = o[0];
  CHECK(near_v > 10 && near_v < 255);
  ll::lamp_sum(s, p_in, away, o);
  CHECK(o[0] == 0);
  ll::lamp_sum(s, p_edge, toward, o);
  CHECK(o[0] >= 0 && o[0] < 0.01f);
  ll::lamp_sum(s, p_out, toward, o);
  CHECK(o[0] == 0);
  float prev = 1e9f;
  bool mono = true;
  for (float x = 1; x < 400; x += 7) {
    const float pp[3] = {x, 0, 0};
    ll::lamp_sum(s, pp, toward, o);
    mono = mono && o[0] <= prev + 1e-4f;
    prev = o[0];
  }
  CHECK(mono);  // falls off with distance, no step
  const float base[3] = {150, 150, 150};
  float px[3];
  ll::pixel(s, base, p_in, toward, px);
  CHECK(px[0] < 255 && px[0] > 192);  // above the knee, bent below 255 (no clip)
}

void test_lamp_store() {
  // F5.6d2: side vertices by draw-vertex address, checked by x y z rhw; a new frame forgets them.
  namespace ll = core::lamp_light;
  ll::Store st(6);  // 64 slots: 48 keys before it refuses
  float verts[80][8] = {};
  for (int i = 0; i < 80; ++i) verts[i][0] = float(i), verts[i][3] = 1;
  ll::Side sd{};
  int stored = 0;
  for (int i = 0; i < 80; ++i) {
    sd.set = float(i);
    stored += st.put(verts[i], sd);
  }
  CHECK(stored == 48 && st.full() == 32 && st.used() == 48);
  const ll::Side* g = st.get(verts[5]);
  CHECK(g && g->set == 5);
  sd.set = 99;
  CHECK(st.put(verts[5], sd));  // replacement while full
  CHECK(st.get(verts[5]) && st.get(verts[5])->set == 99);
  CHECK(!st.get(verts[70]));
  verts[7][1] = 3;  // the engine wrote another vertex there
  CHECK(!st.get(verts[7]));
  CHECK(st.any_in(verts[0], sizeof verts) && !st.any_in(verts + 80, 32));
  st.new_frame();
  CHECK(!st.get(verts[5]) && st.used() == 0);
  sd.set = 1;
  CHECK(st.put(verts[9], sd) && st.get(verts[9]) && st.get(verts[9])->set == 1);
  // Clipped vertex: at an input = that side; on an edge between two equal-rhw vertices = the average; a far vertex
  // (small rhw) pulls the weight toward the near one (perspective).
  ll::Side a{{0, 0, 0}, 2, {1, 0, 0}, 1}, b{{10, 0, 0}, 2, {0, 1, 0}, 1}, c{{0, 10, 0}, 2, {1, 0, 0}, 1};
  ll::ClipIn in[3] = {{0, 0, 1, &a}, {100, 0, 1, &b}, {0, 100, 1, &c}};
  ll::Side out;
  CHECK(ll::clip_side(in, 3, 100, 0, 1, out) && out.pos[0] == 10);
  CHECK(ll::clip_side(in, 3, 50, 0, 1, out) && std::fabs(out.pos[0] - 5) < 1e-4f && out.set == 2);
  CHECK(std::fabs(out.n[0] - 0.70710678f) < 1e-4f && std::fabs(out.n[1] - 0.70710678f) < 1e-4f);
  in[1].rhw = 0.25f;  // b four times farther
  CHECK(ll::clip_side(in, 3, 50, 0, 1, out) && std::fabs(out.pos[0] - 2) < 1e-4f);
  ll::ClipIn none[3] = {{0, 0, 1, nullptr}, {100, 0, 1, nullptr}, {0, 100, 1, nullptr}};
  CHECK(!ll::clip_side(none, 3, 50, 0, 1, out));
}

void test_lamp_pages() {
  // F5.5ib5a: the paged table answers as the plain one, for aligned and odd addresses, with too few pages, over frames.
  namespace ll = core::lamp_light;
  std::vector<float> mem(64 * 1024);  // 256 KB = 64 pages
  uint32_t seed = 7;
  auto rnd = [&seed](uint32_t m) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % m;
  };
  for (uint32_t blocks : {512u, 20u, 0u}) {
    ll::Store plain(16);
    ll::PagedStore paged(blocks != 0, blocks, 16);
    int bad = 0, found = 0;
    uint32_t over = 0;
    for (int frame = 0; frame < 6; ++frame) {
      plain.new_frame(), paged.new_frame();
      for (int i = 0; i < 30000; ++i) {
        // runs of vertices: 32 bytes apart from an aligned or a shifted start, some 16 apart
        const uint32_t step = rnd(8) ? 8 : 4, at = rnd(uint32_t(mem.size()) - 200) / 8 * 8 + (rnd(4) ? 0 : rnd(8));
        const bool put = rnd(3) == 0;
        for (uint32_t k = 0; k < 6; ++k) {
          float* v = &mem[at + k * step];
          if (put) {
            v[0] = float(rnd(1000));
            ll::Side sd{};
            sd.set = float(rnd(5000));
            bad += plain.put(v, sd) != paged.put(v, sd);
          } else {
            const ll::Side *a = plain.get(v), *b = paged.get(v);
            bad += !a != !b || (a && a->set != b->set);
            found += a != nullptr;
            float x[4], y[4];
            bad += plain.probe(v, x) != paged.probe(v, y);
            bad += a && !paged.any_in(v, 32);
          }
        }
      }
      over += paged.over_used();
      bad += plain.used() != paged.used();
    }
    CHECK(bad == 0 && found > 10000 && over > 0);
  }
  ll::PagedStore far_apart;
  ll::Side sd{};
  CHECK(far_apart.put(&mem[0], sd) && far_apart.put(&mem[32 * 1024], sd));
  CHECK(!far_apart.any_in(&mem[8 * 1024], 320) && far_apart.any_in(&mem[0], 32) && !far_apart.get(&mem[8 * 1024]));
}

void test_input_memo() {
  // F5.5d: a hit only for the same id and the same key bytes; outputs kept; any changed byte is a miss.
  core::InputMemo memo(3);
  uint8_t a[40], b[12];
  for (int i = 0; i < 40; ++i) a[i] = uint8_t(i * 7);
  for (int i = 0; i < 12; ++i) b[i] = uint8_t(i + 100);
  const core::InputMemo::Span key[] = {{a, sizeof a}, {b, sizeof b}, {nullptr, 0}};
  bool hit = true;
  uint32_t* o = memo.get(1, key, 3, 4, hit);
  CHECK(!hit && o);
  for (int i = 0; i < 4; ++i) o[i] = 0x1000u + i;
  o = memo.get(1, key, 3, 4, hit);
  CHECK(hit && o[0] == 0x1000u && o[3] == 0x1003u);
  b[11] ^= 1;  // last byte of the last span
  o = memo.get(1, key, 3, 4, hit);
  CHECK(!hit);
  for (int i = 0; i < 4; ++i) o[i] = 0x2000u + i;
  CHECK(memo.get(1, key, 3, 4, hit) && hit);
  CHECK(memo.get(1, key, 3, 5, hit) && !hit);  // other output size
  const core::InputMemo::Span shorter[] = {{a, sizeof a - 1}, {b, sizeof b}};
  CHECK(memo.get(1, shorter, 2, 5, hit) && !hit);  // other key length
  CHECK(memo.get(2, key, 3, 4, hit) && !hit);       // other id
  CHECK(memo.get(3, key, 3, 4, hit) && !hit);
  CHECK(memo.size() == 3 && memo.resets == 0);
  CHECK(memo.get(4, key, 3, 4, hit) && !hit);  // full: everything dropped, then stored
  CHECK(memo.resets == 1 && memo.size() == 1);
  CHECK(memo.get(1, key, 3, 4, hit) && !hit);
  CHECK(memo.hits == 2);
}

// Two-layer light map rule (F5.3b, D156): light from above, depths 0 (light) .. 1 (nothing). A character's head at
// 0.20 stands on the floor (0.60) beside a counter whose top is at 0.40; the map texel says what the light reaches
// first in the world (w) and in the characters (c).
void test_model_light() {
  namespace ml = core::model_light;
  // Old man (effects.md, run f50_start2): grid 251 255 255, add 30, sun vis 0, object color 1, a white light above.
  ml::Light l{};
  l.pos[0] = 0, l.pos[1] = 100, l.pos[2] = 0;
  l.dir[0] = 0, l.dir[1] = 1, l.dir[2] = 0;
  l.r2 = 700.0f * 700.0f, l.inv_r2 = 1.0f / l.r2;
  l.color[0] = l.color[1] = l.color[2] = 255;
  ml::Model m{};
  for (int i = 0; i < 3; ++i) m.add[i] = 30, m.obj[i] = 1, m.sun_color[i] = 255, m.grid[i] = 100;
  m.sun_dir[1] = 1, m.sun_vis = 0, m.lights = &l, m.nlights = 1;
  const float pos[3] = {0, 0, 0}, up[3] = {0, 1, 0}, side[3] = {1, 0, 0}, down[3] = {0, -1, 0};
  const ml::Soft stock{};
  // Engine formula: 100 + 255 * (1 - 100^2/700^2) * 1 + 30, clipped; side and down get the grid + add only.
  ml::Result r = ml::light(m, pos, up, stock);
  CHECK(r.clipped && r.r == 255 && r.g == 255 && r.b == 255);
  r = ml::light(m, pos, side, stock);
  CHECK(!r.clipped && r.r == 130 && r.g == 130 && r.b == 130);
  r = ml::light(m, pos, down, stock);
  CHECK(r.r == 130);
  // Sun: lerp(grid, sun, N.L * vis); vis 0.5 facing the sun: 100 + 155 * 0.5 + 30 = 207.5 -> 208 (ties to even).
  m.nlights = 0, m.sun_vis = 0.5f;
  r = ml::light(m, pos, up, stock);
  CHECK(std::fabs(r.rgb[0] - 207.5f) < 1e-4f && r.r == 208);
  m.sun_vis = 0;
  // Outside the radius: no light.
  const float far_pos[3] = {0, -700, 0};
  m.nlights = 1;
  r = ml::light(m, far_pos, up, stock);
  CHECK(r.r == 130);
  // Rounding like fistp: 0.5 -> 0, 1.5 -> 2, 2.5 -> 2.
  CHECK(ml::to_byte(0.5f) == 0 && ml::to_byte(1.5f) == 2 && ml::to_byte(2.5f) == 2 && ml::to_byte(254.6f) == 255);
  // Soft knee: identity below, continuous at the knee, monotonic, never 255 for a finite value, keeps order.
  CHECK(ml::soft_clip(100.0f, 192.0f) == 100.0f && ml::soft_clip(192.0f, 192.0f) == 192.0f);
  CHECK(std::fabs(ml::soft_clip(192.01f, 192.0f) - 192.01f) < 1e-3f);
  float prev = 0;
  for (float v = 0; v < 1000.0f; v += 0.5f) {
    const float o = ml::soft_clip(v, 192.0f);
    CHECK(o >= prev && o < 255.0f);
    prev = o;
  }
  CHECK(ml::soft_clip(300.0f, 255.0f) == 255.0f && ml::soft_clip(254.0f, 255.0f) == 254.0f);
  // Soft mode on the clipped case: lit side brighter than the side, both below 255, so shading shows.
  ml::Soft soft;
  soft.on = true;
  const ml::Result su = ml::light(m, pos, up, soft), ss = ml::light(m, pos, side, soft);
  CHECK(su.r < 255 && su.r > ss.r && ss.r == 130);
  // Jupiter attenuation at d = r/2: 1 / (1 + 19/4); engine linear: 0.75.
  l.pos[1] = 350.0f;
  m.add[0] = m.add[1] = m.add[2] = 0, m.grid[0] = m.grid[1] = m.grid[2] = 0;
  soft.knee = 255.0f;
  r = ml::light(m, pos, up, soft);
  CHECK(std::fabs(r.rgb[0] - 255.0f / (1.0f + 19.0f / 4.0f)) < 1e-3f);
  r = ml::light(m, pos, up, stock);
  CHECK(std::fabs(r.rgb[0] - 255.0f * 0.75f) < 1e-3f);
  soft.atten = 0;  // 0 = engine falloff even in soft mode
  r = ml::light(m, pos, up, soft);
  CHECK(std::fabs(r.rgb[0] - 255.0f * 0.75f) < 1e-3f);
  // Ambient scale: the grid (and the sun lerp's base) scaled; 1 = engine.
  m.nlights = 0, m.grid[0] = m.grid[1] = m.grid[2] = 200;
  soft.ambient = 0.5f;
  r = ml::light(m, pos, side, soft);
  CHECK(std::fabs(r.rgb[0] - 100.0f) < 1e-4f);
  r = ml::light(m, pos, side, stock);  // stock ignores it
  CHECK(std::fabs(r.rgb[0] - 200.0f) < 1e-4f);
  // Lights scale: the light at d = r/2 (engine falloff 0.75) at 40%.
  m.nlights = 1, m.grid[0] = m.grid[1] = m.grid[2] = 0;
  soft.ambient = 1.0f, soft.lights = 0.4f;
  r = ml::light(m, pos, up, soft);
  CHECK(std::fabs(r.rgb[0] - 255.0f * 0.75f * 0.4f) < 1e-3f);
}

// World sun normals from the world geometry (F5.6b2e, D249): no camera involved, so any view gets the same normal.
void test_world_normals() {
  namespace wn = core::world_normals;
  const float t = std::tan(20.0f * 3.14159265f / 180.0f), h = 100 * t;
  // A: floor x -100..0 (normal +Y). B: slope x 0..100 rising toward +X by 20 deg. They share the edge x = 0.
  const float qa[12] = {-100, 0, 0, -100, 0, 100, 0, 0, 100, 0, 0, 0};
  const float qb[12] = {0, 0, 0, 0, 0, 100, 100, h, 100, 100, h, 0};
  const float qc[9] = {500, 0, 0, 500, 0, 100, 600, 50, 100};  // apart, not smoothed
  wn::World w;
  CHECK(w.add(qa, 4, 1, 0x80, true) && w.add(qb, 4, 2, 0x80, true) && w.add(qc, 3, 3, 0, false));
  const float degenerate[9] = {0, 0, 0, 1, 0, 0, 2, 0, 0};
  CHECK(!w.add(degenerate, 3, 4, 0, true));
  w.build(1.0f, std::cos(45.0f * 3.14159265f / 180.0f));
  CHECK(w.polys.size() == 3 && w.welded() == 6);
  const auto n3 = [&](int poly, int corner) { return &w.normals[3 * size_t(w.polys[poly].first + corner)]; };
  const float* na = w.polys[0].n;
  const float* nb = w.polys[1].n;
  CHECK(std::fabs(na[1] - 1) < 1e-6f && nb[0] < 0 && nb[1] > 0.9f);
  // Far corners keep their own face; shared corners are the same welded normal on both polygons, between the faces.
  CHECK(std::fabs(n3(0, 0)[1] - 1) < 1e-6f && std::fabs(n3(1, 2)[0] - nb[0]) < 1e-6f);
  CHECK(std::memcmp(n3(0, 3), n3(1, 0), 12) == 0 && std::memcmp(n3(0, 2), n3(1, 1), 12) == 0);
  CHECK(n3(0, 3)[0] < 0 && n3(0, 3)[0] > nb[0] && n3(0, 3)[1] > nb[1]);
  // Not smoothed: flat corners.
  CHECK(std::memcmp(n3(2, 0), w.polys[2].n, 12) == 0 && std::memcmp(n3(2, 2), w.polys[2].n, 12) == 0);
  // Lookup: plane within tol, inside, normal close to the drawn face (either side).
  const float up[3] = {0, 1, 0}, down[3] = {0, -1, 0}, side[3] = {1, 0, 0};
  const float pa[3] = {-50, 0.3f, 50}, pb[3] = {50, 50 * t, 50}, off[3] = {-50, 5, 50}, out[3] = {-150, 0, 50};
  CHECK(w.locate(pa, up, 1.0f, 0.95f) == 0 && w.locate(pa, down, 1.0f, 0.95f) == 0);
  CHECK(w.locate(pb, nb, 1.0f, 0.95f) == 1 && w.locate(pb, up, 1.0f, 0.9f) == 1);  // cos 20 deg = 0.94
  CHECK(w.locate(pb, up, 1.0f, 0.95f) == -1);
  CHECK(w.locate(off, up, 1.0f, 0.95f) == -1 && w.locate(out, up, 1.0f, 0.95f) == -1 && w.locate(pa, side, 1.0f, 0.5f) == -1);
  // A vertex gets its corner normal; the seam is continuous (the same point on A or on B gets the same normal).
  float o[3], o2[3];
  w.normal_at(0, &qa[9], o);
  CHECK(std::fabs(o[0] - n3(0, 3)[0]) < 1e-6f && std::fabs(o[1] - n3(0, 3)[1]) < 1e-6f);
  const float seam[3] = {0, 0, 50};
  w.normal_at(0, seam, o), w.normal_at(1, seam, o2);
  CHECK(std::fabs(o[0] - o2[0]) < 1e-5f && std::fabs(o[1] - o2[1]) < 1e-5f && std::fabs(o[2] - o2[2]) < 1e-5f);
  // A clip point (screen edge) inside A is a blend of A's corners: between +Y and the seam normal, unit length.
  const float clip[3] = {-30, 0, 40};
  w.normal_at(0, clip, o);
  CHECK(std::fabs(o[0] * o[0] + o[1] * o[1] + o[2] * o[2] - 1) < 1e-5f && o[0] < 0 && o[0] > n3(0, 3)[0]);
  // Points just outside the polygon (reprojection error) clamp to its edge.
  const float past[3] = {0.5f, 0, 50};
  w.normal_at(0, past, o2);
  w.normal_at(0, seam, o);
  CHECK(std::fabs(o[0] - o2[0]) < 2e-3f && std::fabs(o[1] - o2[1]) < 2e-3f);
  // Cross-frame cache (F5.5d): the same answers as locate; a repeat (or reprojection noise in the same cell) hits.
  wn::PolyCache pc(8);
  const float* pts[] = {pa, pb, off, out};
  const float* dirs[] = {up, nb, up, up};
  for (int pass = 0; pass < 2; ++pass)
    for (int i = 0; i < 4; ++i) CHECK(pc.find(w, pts[i], dirs[i], 1.0f, 0.9f) == w.locate(pts[i], dirs[i], 1.0f, 0.9f));
  CHECK(pc.hits == 2 && pc.misses == 6);  // pa and pb hit in pass 2; off and out (no polygon) always locate
  const float pa_noise[3] = {pa[0] + 0.01f, pa[1], pa[2] - 0.01f};
  CHECK(pc.find(w, pa_noise, up, 1.0f, 0.9f) == 0 && pc.hits == 3);
  // A cached polygon that does not hold the new point (same cell and axis) gives way to locate.
  const float pa_edge[3] = {-1.0f, 0, 50}, pb_edge[3] = {1.0f, 1.0f * t, 50};  // cells -1 and 0 differ: use same x cell
  CHECK(wn::PolyCache::make_key(pa_edge, up) != wn::PolyCache::make_key(pb_edge, up));
  const float p1[3] = {0.5f, 0.5f * t, 50}, p2[3] = {3.5f, 3.5f * t, 50};  // both on B, one cell
  CHECK(wn::PolyCache::make_key(p1, nb) == wn::PolyCache::make_key(p2, nb));
  CHECK(pc.find(w, p1, nb, 1.0f, 0.9f) == w.locate(p1, nb, 1.0f, 0.9f) && pc.find(w, p2, nb, 1.0f, 0.9f) == 1);
  pc.clear();
  const uint64_t m0 = pc.misses;
  CHECK(pc.find(w, pa, up, 1.0f, 0.9f) == 0 && pc.misses == m0 + 1);
}

// Rock steps (F5.6k): two walls that meet at 87 degrees. As rock the shared corners get one normal between the two;
// the same walls without the flag keep their hard edge, also when a rock touches them.
void test_rock_normals() {
  namespace wn = core::world_normals;
  const float c = std::cos(87 * 3.14159265f / 180), s = std::sin(87 * 3.14159265f / 180);
  const float a[12] = {0, 0, 0, 0, 100, 0, 50, 100, 0, 50, 0, 0};
  const float b[12] = {0, 0, 0, 50 * c, 0, 50 * s, 50 * c, 100, 50 * s, 0, 100, 0};
  auto corner = [](const wn::World& w, size_t poly, size_t i) { return &w.normals[3 * (size_t(w.polys[poly].first) + i)]; };
  auto dot = [](const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
  for (int rock = 0; rock < 2; ++rock) {
    wn::World w;
    CHECK(w.add(a, 4, 0, rock ? wn::kRock : 0, true) && w.add(b, 4, 0, rock ? wn::kRock : 0, true));
    w.build(1.0f, 0.5f);
    const float turn = std::fabs(dot(w.polys[0].n, w.polys[1].n));
    CHECK(turn < 0.1f);
    const float same = dot(corner(w, 0, 0), corner(w, 1, 0)), flat = dot(corner(w, 0, 0), w.polys[0].n);
    if (rock) {
      CHECK(same > 0.999f && flat > 0.6f && flat < 0.8f);
    } else {
      CHECK(same < 0.1f && flat > 0.999f);
    }
    CHECK(dot(corner(w, 0, 2), w.polys[0].n) > 0.999f);  // far corners keep their face
  }
  wn::World m;
  CHECK(m.add(a, 4, 0, wn::kRock, true) && m.add(b, 4, 0, 0, true));
  m.build(1.0f, 0.5f);
  CHECK(dot(corner(m, 0, 0), m.polys[0].n) > 0.999f && dot(corner(m, 1, 0), m.polys[1].n) > 0.999f);
}

void test_smooth_normals() {
  namespace sn = core::smooth_normals;
  const float eye[3] = {0, 1000, 0};
  const auto close3 = [](const float* a, float x, float y, float z) {
    return std::fabs(a[0] - x) < 1e-3f && std::fabs(a[1] - y) < 1e-3f && std::fabs(a[2] - z) < 1e-3f;
  };
  const float up[3] = {0, 1, 0};
  float out[3], fa[3], fb[3];
  // Two triangles sharing the edge x = 0 (z 0..100): A flat (normal +Y), B tilted up 20 deg toward +X.
  const float t = std::tan(20.0f * 3.14159265f / 180.0f);
  const float a0[3] = {-100, 0, 0}, a1[3] = {0, 0, 0}, a2[3] = {0, 0, 100};
  const float b1[3] = {100, 100 * t, 0};
  sn::Grid g(8.0f, 64, 64);
  g.configure(0.5f, 0.5f);
  g.clear();
  const int ia0 = g.vertex(a0), ia1 = g.vertex(a1), ia2 = g.vertex(a2), ib1 = g.vertex(b1);
  const float a1n[3] = {0.2f, 0.1f, -0.1f};  // the same position seen again (reprojection noise)
  CHECK(g.vertex(a1n) == ia1 && g.size() == 4);
  CHECK(sn::Grid::face_normal(a0, a1, a2, eye, fa) && sn::Grid::face_normal(a1, b1, a2, eye, fb));
  CHECK(fa[1] > 0 && fb[1] > 0);  // turned toward the eye, whatever the winding
  CHECK(g.add_face(ia0, ia1, ia2, fa) && g.add_face(ia1, ib1, ia2, fb));
  CHECK(!g.add_face(ia2, ia0, ia1, fa) && g.faces() == 2);  // the same face (any order) is added once
  // Shared vertex: both faces (area-weighted), unit length, tilted a little toward -X.
  CHECK(g.normal(ia1, up, out));
  CHECK(std::fabs(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] - 1) < 1e-4f && out[0] < -0.05f && out[0] > -0.3f);
  CHECK(g.normal(ia0, up, out) && close3(out, 0, 1, 0));  // corner only A has
  CHECK(!g.normal(-1, up, out) && close3(out, 0, 1, 0));  // no entry: the face itself
  // Crease: a wall (x = 0 plane, toward the eye at -X) meeting A at 90 deg keeps its own group.
  sn::Grid w(8.0f, 64, 64);
  w.configure(0.5f, 0.5f);
  w.clear();
  const float c1[3] = {0, 100, 0}, eye2[3] = {-500, 500, 0};
  float fw[3];
  const int j0 = w.vertex(a0), j1 = w.vertex(a1), j2 = w.vertex(a2), j3 = w.vertex(c1);
  CHECK(sn::Grid::face_normal(a0, a1, a2, eye2, fa) && sn::Grid::face_normal(a1, c1, a2, eye2, fw));
  CHECK(w.add_face(j0, j1, j2, fa) && w.add_face(j1, j3, j2, fw));
  CHECK(w.normal(j1, up, out) && close3(out, 0, 1, 0));
  const float mx[3] = {-1, 0, 0};
  CHECK(w.normal(j1, mx, out) && close3(out, -1, 0, 0));
  // Cell borders: positions on round coordinates and just across a border are one vertex.
  sn::Grid e(8.0f, 64, 64);
  e.configure(0.5f, 0.5f);
  e.clear();
  const float q[3] = {4.63f, 0, 0}, q2[3] = {4.6f, 0, 0}, q3[3] = {64, 0, 64}, q4[3] = {63.99f, 0.01f, 64};
  CHECK(e.vertex(q) == e.vertex(q2) && e.vertex(q3) == e.vertex(q4) && e.size() == 2);
  // Capacity: a full grid refuses new positions; degenerate or repeated corners are refused.
  sn::Grid s(8.0f, 2, 4);
  s.configure(0.5f, 0.5f);
  s.clear();
  const float r1[3] = {20, 0, 0}, r2[3] = {40, 0, 0};
  CHECK(s.vertex(q) == 0 && s.vertex(r1) == 1 && s.vertex(r2) == -1 && s.full());
  CHECK(!s.add_face(0, 0, 1, up) && !s.add_face(0, 1, -1, up));
  // More than 3 crease groups at one point: the extra ones join the nearest.
  sn::Grid m(8.0f, 16, 16);
  m.configure(0.5f, 0.9f);
  m.clear();
  const float pts[6][3] = {{100, 0, 0}, {200, 0, 0}, {300, 0, 0}, {400, 0, 0}, {500, 0, 0}, {600, 0, 0}};
  const int o = m.vertex(q);
  int ids[6];
  for (int k = 0; k < 6; ++k) ids[k] = m.vertex(pts[k]);
  const float dirs[5][3] = {{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0.1f, -1}};
  for (int k = 0; k < 5; ++k) CHECK(m.add_face(o, ids[k], ids[k + 1], dirs[k]));
  const float back[3] = {0, 0, -1};
  CHECK(!m.normal(o, back, out));
  // Packing: +Y -> 80 ff 80, alpha kept; -X -> 00 80 80.
  CHECK(sn::pack_normal(up, 0xab000000u) == 0xab80ff80u && sn::pack_normal(mx, 0) == 0x00008080u);
}

void test_water_reflect() {
  namespace wr = core::water_reflect;
  namespace rp = core::reproject;
  {
    // Characters in the mirror (F5.7d2b): skipped only in the pass, only when off, only for a character model.
    CHECK(wr::skip_in_mirror(true, false, 40, 30));
    CHECK(!wr::skip_in_mirror(true, true, 40, 30));    // characters on: drawn
    CHECK(!wr::skip_in_mirror(false, false, 40, 30));  // game view: drawn
    CHECK(!wr::skip_in_mirror(true, false, 1, 1));     // prop (barrel): drawn
    CHECK(!wr::skip_in_mirror(true, false, 40, 7));    // many nodes, few animations: drawn
    CHECK(wr::skip_in_mirror(true, false, 20, 8));     // class edge
  }
  {
    // Planar mirror camera (F5.7d1): a point above the water seen by the mirror camera lands where the main camera
    // sees its reflection (the point mirrored in the plane), flipped top to bottom about the centre.
    const float h = -64.0f;
    const float cams[3][3] = {{100, 200, -50}, {-3000, 40, 900}, {10, -60, 10}};
    const float yaw_pitch_roll[3][3] = {{0.3f, -0.4f, 0}, {2.0f, -0.05f, 0.1f}, {-1.2f, -1.2f, 0}};
    int checked = 0, bad = 0;
    for (int k = 0; k < 3; ++k) {
      const float yw = yaw_pitch_roll[k][0], pt = yaw_pitch_roll[k][1], rl = yaw_pitch_roll[k][2];
      // q = yaw (about y) * pitch (about x) * roll (about z)
      const float qy[4] = {0, std::sin(yw / 2), 0, std::cos(yw / 2)};
      const float qx[4] = {std::sin(pt / 2), 0, 0, std::cos(pt / 2)};
      const float qz[4] = {0, 0, std::sin(rl / 2), std::cos(rl / 2)};
      auto mul = [](const float a[4], const float b[4], float o[4]) {
        o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
        o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
        o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
        o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
      };
      float t[4], q[4], mq[4], mc[3];
      mul(qy, qx, t);
      mul(t, qz, q);
      wr::mirror_quat(q, mq);
      wr::mirror_pos(cams[k], h, mc);
      for (int i = 0; i < 40; ++i) {
        const double p[3] = {cams[k][0] + (i % 7 - 3) * 300.0, h + 5.0 + (i % 5) * 120.0, cams[k][2] + (i / 7 - 3) * 350.0};
        const double pm[3] = {p[0], 2.0 * h - p[1], p[2]};
        double ax, ay, bx, by;
        const bool a = wr::cam_project(cams[k], q, 500, 500, 533, 300, pm, &ax, &ay);
        const bool b = wr::cam_project(mc, mq, 500, 500, 533, 300, p, &bx, &by);
        if (a != b) { ++bad; continue; }
        if (!a) continue;
        ++checked;
        if (std::fabs(ax - bx) > 1e-3 || std::fabs(ay - (600.0 - by)) > 1e-3) ++bad;
      }
    }
    CHECK(checked >= 30 && bad == 0);  // 38 of 120 in front of the cameras
    const float q1[4] = {0.1f, 0.2f, 0.3f, 0.927362f}, p1[3] = {1, 2, 3};
    float o[4], op[3];
    wr::mirror_quat(q1, o);
    wr::mirror_pos(p1, 10.0f, op);
    CHECK(o[0] == -0.1f && o[1] == 0.2f && o[2] == -0.3f && o[3] == q1[3] && op[1] == 18.0f && op[0] == 1 && op[2] == 3);
  }
  // Planar mix (F5.7d2): drawn with alpha a' over the bottom, the screen equals f x refl + (1 - f) x (water over
  // bottom); f 0 = the see-through alone, f 1 = the reflection alone; the mirror lookup flips top to bottom.
  {
    const double c[3] = {0.5, 0.5, 0.5}, refl[3] = {1, 1, 0}, bot[3] = {0, 0, 1};
    for (double a : {0.0, 0.437, 0.8, 1.0})
      for (double f : {0.0, 0.25, 0.5, 1.0}) {
        double o[3], oa;
        wr::planar_mix(c, a, refl, f, o, &oa);
        for (int i = 0; i < 3; ++i) {
          const double screen = o[i] * oa + bot[i] * (1 - oa);
          const double want = f * refl[i] + (1 - f) * (a * c[i] + (1 - a) * bot[i]);
          CHECK(std::fabs(screen - want) < 1e-9);
        }
      }
    double o[3], oa;
    wr::planar_mix(c, 0.0, refl, 0.0, o, &oa);
    CHECK(oa == 0 && o[0] == 0.5);
    const double box[4] = {0, 0, 800, 600};
    double u, v;
    wr::mirror_uv(400, 410, box, &u, &v);
    CHECK(std::fabs(u - 0.5) < 1e-12 && std::fabs(v - (1 - 410.0 / 600)) < 1e-12);
    CHECK(wr::mirror_fits(466.0, 464.0, 800, 600, 800, 600));
    CHECK(!wr::mirror_fits(500.0, 464.0, 800, 600, 800, 600));
    CHECK(wr::mirror_fits(440.0, 464.0, 800, 600, 800, 600));  // sloped water within 32 (D342)
    // Plane choice: most triangles under the eye; a higher plane with more triangles is skipped.
    const float ys[3] = {40.0f, 70.0f, 55.0f};
    const unsigned long long tr[3] = {100, 500, 80};
    float ch = 0;
    CHECK(wr::choose_plane(ys, tr, 3, 67.0f, &ch) && ch == 40.0f);
    CHECK(wr::choose_plane(ys, tr, 3, 90.0f, &ch) && ch == 70.0f);
    CHECK(!wr::choose_plane(ys, tr, 3, 30.0f, &ch));
    wr::MirrorGate mg;  // F5.5g: off only after kMirrorIdle fresh low counts in a row, on at once
    for (int i = 0; i < wr::kMirrorIdle - 1; ++i) CHECK(mg.step(true, 10, 64));
    CHECK(!mg.step(true, 10, 64) && !mg.step(true, 0, 64));
    CHECK(mg.step(true, 64, 64));
    for (int i = 0; i < 100; ++i) CHECK(mg.step(false, 0, 64));
    // F5.7e save Water (D365): weights are screen pixels: the 2-triangle stream at 464 covering a quarter of the
    // screen wins over the far fountain at 497 (5 triangles, few pixels); triangles alone picked 497.
    CHECK(std::fabs(wr::tri_area(0, 0, 10, 0, 0, 10) - 50.0) < 1e-12);
    CHECK(std::fabs(wr::tri_area(0, 0, 0, 10, 10, 0) - 50.0) < 1e-12);  // either winding
    const float ys2[4] = {497.1f, 617.4f, 626.2f, 464.1f};
    const unsigned long long px2[4] = {
        static_cast<unsigned long long>(5 * wr::tri_area(0, 0, 12, 0, 0, 12)), 90000, 70000,
        static_cast<unsigned long long>(2 * wr::tri_area(0, 300, 1067, 300, 0, 600))};
    CHECK(wr::choose_plane(ys2, px2, 4, 556.4f, &ch) && ch == 464.1f);
    CHECK(!wr::mirror_fits(466.0, 464.0, 800, 600, 800, 500));
  }
  {  // Under-water lift (F5.7b2c): dark bottoms lifted toward the water's hue, bright ones unchanged, 0 = off.
    const double water[3] = {0.07, 0.14, 0.28}, dark[3] = {0.17, 0.15, 0.13}, bright[3] = {0.6, 0.55, 0.5};
    double o[3];
    wr::lift_bottom(dark, water, 1.0, 0.4, o);
    const double lum = 0.299 * 0.17 + 0.587 * 0.15 + 0.114 * 0.13, w = 1.0 - lum / 0.4;
    CHECK(std::fabs(o[0] - (0.17 + w * (0.17 + 0.25 * 0.12))) < 1e-9);
    CHECK(std::fabs(o[2] - (0.13 + w * (0.13 + 1.0 * 0.12))) < 1e-9);
    CHECK(o[2] - dark[2] > o[0] - dark[0]);  // bluish: blue gains most
    wr::lift_bottom(bright, water, 1.0, 0.4, o);
    CHECK(o[0] == bright[0] && o[1] == bright[1] && o[2] == bright[2]);
    wr::lift_bottom(dark, water, 0.0, 0.4, o);
    CHECK(o[0] == dark[0] && o[1] == dark[1] && o[2] == dark[2]);
  }
  {  // Fogged bottom (Drangheim in fog): the fog the game put on the bottom is taken off; deep in fog, no see-through.
    const double fog[3] = {0.5, 0.5, 0.52}, wood[3] = {0.2, 0.12, 0.08};
    double fogged[3], o[3];
    const double f = (1000.0 - 400.0) / (1000.0 - 100.0);
    for (int k = 0; k < 3; ++k) fogged[k] = wood[k] * f + fog[k] * (1 - f);
    const double keep = wr::unfog_bottom(fogged, fog, 400.0, 100.0, 1000.0, o);
    for (int k = 0; k < 3; ++k) CHECK(std::fabs(o[k] - wood[k]) < 1e-9);
    CHECK(keep == 1.0);
    CHECK(wr::unfog_bottom(fog, fog, 990.0, 100.0, 1000.0, o) == 0.0);  // f 0.011: all fog, game alpha
    CHECK(std::fabs(o[0] - (0.5 - (1 - 10.0 / 900.0) * 0.5) / 0.05) < 1e-9);  // f floored at kUnfogLow
    CHECK(wr::unfog_bottom(wood, fog, 50.0, 100.0, 1000.0, o) == 1.0 && o[1] == wood[1]);  // before the fog start
    const double mid = wr::unfog_bottom(wood, fog, 820.0, 100.0, 1000.0, o);  // f 0.2
    CHECK(mid > 0.0 && mid < 1.0);
  }
  {  // Walls between two points (F5.7g, D453): 100 walls of 2 triangles at x = 10, 20 ...; only the crossed one blocks.
    std::vector<float> t;
    for (int i = 1; i <= 100; ++i) {
      const float x = 10.0f * i;
      const float q[18] = {x, 0, 0, x, 10, 0, x, 10, 10, x, 0, 0, x, 10, 10, x, 0, 10};
      t.insert(t.end(), q, q + 18);
    }
    core::RayWorld w;
    const float a[3] = {1, 5, 5}, b[3] = {9, 5, 5}, d[3] = {1001, 5, 5}, e[3] = {1001, 5, 12}, a2[3] = {1, 5, 12};
    CHECK(!w.blocked(a, d));
    w.build(t.data(), t.size() / 9);
    CHECK(w.triangles() == 200 && !w.blocked(a, b) && w.blocked(a, d) && w.blocked(d, a) && !w.blocked(a2, e));
    const float c1[3] = {995, 5, 5}, c2[3] = {1005, 5, 5};  // the last run
    CHECK(w.blocked(c1, c2));
  }
  {  // Light grid behind walls (F5.6i, D457): a stool in a closed cave, a sky light of radius 5500 outside at 2813 (the
     // measured case: 60 + 124 = 184). Closed: only the ambient stays. Roof or a wall alone: nothing changes.
    const auto box = [](std::vector<float>* t, int faces) {  // a cube +-200; faces bit 0 = roof, 1..4 walls
      const float s = 200, c[5][4][3] = {{{-s, s, -s}, {s, s, -s}, {s, s, s}, {-s, s, s}},
                                         {{s, -s, -s}, {s, s, -s}, {s, s, s}, {s, -s, s}},
                                         {{-s, -s, -s}, {-s, s, -s}, {-s, s, s}, {-s, -s, s}},
                                         {{-s, -s, s}, {s, -s, s}, {s, s, s}, {-s, s, s}},
                                         {{-s, -s, -s}, {s, -s, -s}, {s, s, -s}, {-s, s, -s}}};
      for (int f = 0; f < 5; ++f)
        if (faces >> f & 1)
          for (int i : {0, 1, 2, 0, 2, 3}) t->insert(t->end(), c[f][i], c[f][i] + 3);
    };
    core::GridLight g;
    g.ambient[0] = g.ambient[1] = g.ambient[2] = 60;
    g.lights.push_back({{0, 2813, 0}, 5500, {255, 255, 255}, false});
    const float p[3] = {0, 0, 0};
    float sh[3];
    const auto run = [&](int faces) {
      std::vector<float> t;
      box(&t, faces);
      core::RayWorld w;
      w.build(t.data(), t.size() / 9);
      return g.at(p, [&](const float* a, const float* b) { return w.blocked(a, b); }, sh);
    };
    CHECK(run(31) && std::fabs(184.6f * sh[0] - 60) < 1);
    CHECK(!run(1) && sh[0] == 1);      // a roof on posts
    CHECK(!run(30) && sh[0] == 1);     // four walls, open sky
    g.lights.push_back({{100, 50, 0}, 300, {200, 100, 0}, false});  // a lamp inside keeps its light
    CHECK(run(31) && sh[0] > 0.6f && sh[2] < 0.4f);
    g.lights.pop_back(), g.lights[0].through = true;  // made to shine through walls
    CHECK(!run(31) && sh[0] == 1);
  }
  {  // Waves (F5.7f1): a tileable slope map, RMS 1, mean 0, the same on every start; mips keep the mean; layers wrap.
    namespace ww = core::water_wave;
    const int n = 64;
    std::vector<float> sx, sz, sx2, sz2;
    ww::make_slopes(n, 7, &sx, &sz);
    ww::make_slopes(n, 7, &sx2, &sz2);
    CHECK(sx == sx2 && sz == sz2);
    {  // F5.7g: the height belongs to the slopes (central difference over a tile of n texels), and fits its range.
      std::vector<float> a, b, hh;
      ww::make_slopes(256, 0x5eed, &a, &b, &hh);
      double err = 0, hmax = 0, h2 = 0;
      for (int y = 0; y < 256; ++y)
        for (int x = 0; x < 256; ++x) {
          const size_t i = size_t(y) * 256;
          const double d = (double(hh[i + (x + 1) % 256]) - hh[i + (x + 255) % 256]) * 128;
          err += (d - a[i + x]) * (d - a[i + x]);
          hmax = (std::max)(hmax, std::fabs(double(hh[i + x]))), h2 += double(hh[i + x]) * hh[i + x];
        }
      CHECK(std::sqrt(err / 65536) < 0.1);
      CHECK(hmax < ww::kHeightRange);
      const double sig = std::sqrt(h2 / 65536);
      std::printf("  wave height: sigma %.4f max %.4f tiles\n", sig, hmax);
      CHECK(ww::encode16(0.1, 0.2) == 16384 && ww::encode16(9, 3) == 32767 && ww::encode16(-9, 3) == -32767);
      for (int i = 0; i < 2; ++i) {  // The fine layers: wrapped, still at speed 0, moving otherwise.
        double u = 9, v = 9, u2 = 9;
        ww::fine_offset(i, 100000.3, 600, 0, &u, &v);
        CHECK(u == 0 && v == 0);
        ww::fine_offset(i, 100000.3, 600, 40, &u, &v), ww::fine_offset(i, 100000.4, 600, 40, &u2, &v);
        CHECK(u >= 0 && u < 1 && u2 >= 0 && u2 < 1 && u != u2);
      }
    }
    double m = 0, r2 = 0, step = 0, wrap = 0;
    for (int y = 0; y < n; ++y)
      for (int x = 0; x < n; ++x) {
        const size_t i = size_t(y) * n + x;
        m += sx[i], r2 += double(sx[i]) * sx[i] + double(sz[i]) * sz[i];
        if (x > 0) step += std::fabs(sx[i] - sx[i - 1]);
        else wrap += std::fabs(sx[i] - sx[i + n - 1]);
      }
    CHECK(std::fabs(m / (n * n)) < 0.02);
    CHECK(std::fabs(r2 / (n * n) - 1.0) < 1e-6);
    // Across the tile seam the map changes no more than between any two neighbors: it repeats without a seam.
    CHECK(wrap / n < 1.5 * step / (n * (n - 1)));
    std::vector<float> h;
    ww::half(n, sx, &h);
    double mh = 0;
    for (float v : h) mh += v;
    CHECK(std::fabs(mh / h.size() - m / (n * n)) < 1e-6);
    CHECK(ww::encode(0) == 0 && ww::encode(100.0f) == 127 && ww::encode(-100.0f) == -127);
    CHECK(ww::encode(1.5f) == 64);
    double u = 0, v = 0;
    ww::layer_offset(0, 10.0, 400.0, 20.0, &u, &v);  // 200 units in 10 s over a 400-unit tile: half a tile
    CHECK(std::fabs(u - 0.5) < 1e-9 && v == 0);
    ww::layer_offset(0, 30.0, 400.0, 20.0, &u, &v);  // 1.5 tiles: wraps to 0.5
    CHECK(std::fabs(u - 0.5) < 1e-9);
    ww::layer_offset(2, 0.0, 400.0, 20.0, &u, &v);
    CHECK(u == 0);
  }
  {  // Rain drops (F5.7f2): ring speed and decay, rings stay inside their cell, density, determinism.
    namespace rn = core::water_rain;
    rn::Params p;
    // The ring grows at a fixed speed: radius linear in age.
    const float r0 = rn::radius(0, p), r1 = rn::radius(0.3f, p), r2 = rn::radius(0.6f, p);
    CHECK(r1 > r0 && std::fabs((r2 - r1) - (r1 - r0)) < 1e-4f);
    CHECK(std::fabs(rn::speed(p) * p.life - (rn::kReach * p.cell - 2 * p.width)) < 1e-4f);
    // Decay: full at the hit, falls every step, 0 at the end of life.
    CHECK(rn::fade(0, p) == 1.0f && rn::fade(p.life, p) == 0.0f);
    float prev = 2;
    bool falls = true;
    for (int i = 0; i <= 20; ++i) {
      const float f = rn::fade(p.life * i / 20.0f, p);
      falls = falls && f < prev;
      prev = f;
    }
    CHECK(falls);
    // Once the two crests are apart (half the life) the ring peaks at strength x fade.
    float peak = 0;
    const float a_half = 0.5f * p.life;
    for (int i = 0; i < 400; ++i) peak = (std::max)(peak, std::fabs(rn::radial_slope(i * 0.05f, a_half, p)));
    CHECK(peak > 0.9f * p.strength * rn::fade(a_half, p) && peak < 1.1f * p.strength * rn::fade(a_half, p));
    // At the cell border margin (the nearest a pixel of a neighbor cell gets) every age leaves < 3% of the strength:
    // a pixel only needs its own cell.
    float edge = 0;
    for (int i = 0; i <= 100; ++i)
      edge = (std::max)(edge, std::fabs(rn::radial_slope(rn::kMargin * p.cell, p.life * i / 100.0f, p)));
    CHECK(edge < 0.03f * p.strength);
    // Density: share of cells with a drop follows it; 0 = none; same answer every call; centers inside the margin.
    for (float want : {0.0f, 0.25f, 0.75f}) {
      rn::Params q = p;
      q.density = want;
      int on = 0, inside = 0;
      const int N = 4000;
      for (int k = 0; k < N; ++k) {
        const rn::Drop d = rn::drop_at(k % 63 - 31, k / 63 - 31, k % 3, 12.3f, q);
        const rn::Drop d2 = rn::drop_at(k % 63 - 31, k / 63 - 31, k % 3, 12.3f, q);
        CHECK(d.on == d2.on && d.x == d2.x && d.z == d2.z && d.age == d2.age);
        on += d.on;
        float ox, oz;
        rn::layer_offset(k % 3, q, &ox, &oz);
        const float fx = (d.x - ox) / q.cell - float(k % 63 - 31), fz = (d.z - oz) / q.cell - float(k / 63 - 31);
        inside += fx >= rn::kMargin - 1e-4f && fx <= 1 - rn::kMargin + 1e-4f && fz >= rn::kMargin - 1e-4f &&
                  fz <= 1 - rn::kMargin + 1e-4f && d.age >= 0 && d.age < q.life;
      }
      CHECK(std::fabs(on / double(N) - want) < 0.03);
      CHECK(inside == N);
    }
    // No drops, no slope; with drops, some slope somewhere; the slope field is the same on every call.
    rn::Params none = p;
    none.density = 0;
    float sx = 1, sz = 1, sum = 0;
    rn::slope_at(10.5f, -7.25f, 3.0f, none, &sx, &sz);
    CHECK(sx == 0 && sz == 0);
    for (int i = 0; i < 2000; ++i) {
      rn::slope_at(i * 0.73f, i * -0.41f, 3.0f, p, &sx, &sz);
      float sx2, sz2;
      rn::slope_at(i * 0.73f, i * -0.41f, 3.0f, p, &sx2, &sz2);
      CHECK(sx == sx2 && sz == sz2);
      sum += std::fabs(sx) + std::fabs(sz);
    }
    CHECK(sum > 1.0f);
    // Rate to density: the game's 256 lines/s gives the INI share; none and negative give 0; capped at 1.
    CHECK(rn::density_from_rate(256, 0.5f) == 0.5f && rn::density_from_rate(0, 0.5f) == 0);
    CHECK(rn::density_from_rate(-5, 0.5f) == 0 && rn::density_from_rate(1024, 0.5f) == 1.0f);
    CHECK(rn::density_from_rate(128, 0.5f) == 0.25f);
    // Hash: known value, so the shader copy can be checked against it.
    CHECK(rn::hash(0, 0, 0) == 0u && rn::hash(1, 0, 0) != rn::hash(0, 1, 0));
  }
  CHECK(wr::shore_fade(0, 24) == 0 && wr::shore_fade(24, 24) == 1 && wr::shore_fade(100, 24) == 1);
  CHECK(wr::shore_fade(12, 24) == 0.5 && wr::shore_fade(-5, 24) == 0 && wr::shore_fade(0, 0) == 1);
  CHECK(wr::bright_default("isleofashes", "ocean4", 200) == 200);
  CHECK(wr::bright_default("bootcamp", "ocean4", 200) == 100);
  CHECK(wr::bright_default("beethoven", "slime", 200) == 150);
  // Water art never blocks the sun (F5.7b2c): .spr waters and .dtx frames; terrain and floors do.
  CHECK(wr::water_art("Sprites\\Water\\Ocean4.spr"));
  CHECK(wr::water_art("SpriteTextures\\Water\\Ocean\\Ocean4_00002.dtx"));
  CHECK(!wr::water_art("TEXTURES\\A1IsleofAshes\\terrain\\ashcliff.dtx"));
  CHECK(!wr::water_art("TEXTURES\\A1IsleofAshes\\ashfloorsea.dtx"));
  CHECK(!wr::water_art(nullptr));
  // The bootcamp sea: four animated triangles and one still frame, all translucent (surface flags of the world file).
  CHECK(wr::water_surface("Sprites\\Water\\Ocean4.spr", 0x15108));
  CHECK(wr::water_surface("Sprites\\Water\\Ocean4.spr", 0x5081));  // the opaque fountain
  CHECK(wr::water_surface("SpriteTextures\\Water\\Ocean\\Ocean4_00013.dtx", 0x11108));
  CHECK(!wr::water_surface("SpriteTextures\\Water\\Ocean\\Ocean4_00002.dtx", 0x1081));  // a water volume's wall
  CHECK(!wr::water_surface("TEXTURES\\A1IsleofAshes\\ashfloorsea.dtx", 0x8));
  CHECK(wr::texture_key("SpriteTextures\\Water\\Ocean\\Ocean4_00013.dtx") == "ocean4");
  CHECK(wr::texture_key("SpriteTextures\\Water\\Water115\\water115_0017.dtx") == "water115");
  CHECK(wr::texture_key("Sprites\\Water\\Ocean4.spr") == "ocean4");
  CHECK(wr::texture_key("worlds\\map_01") == "map_01");
  CHECK(wr::strength_for("Sprites\\Water\\Ocean4.spr", 0.3f, 0.2f) == 0.3f);
  CHECK(wr::strength_for("sprites\\water\\OCEAN.spr", 0.3f, 0.2f) == 0.3f);
  CHECK(wr::strength_for("Sprites\\Water\\water123.spr", 0.3f, 0.2f) == 0.2f);
  CHECK(wr::strength_for(nullptr, 0.3f, 0.2f) == 0.2f);
  CHECK(std::fabs(wr::fresnel(1.0, 0.02) - 0.02) < 1e-9 && std::fabs(wr::fresnel(0.0, 0.02) - 1.0) < 1e-9);
  CHECK(wr::fresnel(0.2, 0.02) > wr::fresnel(0.5, 0.02));
  // See-through (F5.7b2a, D312, D317): view axis level, eye 100 above the water, ray 45 deg down: surface at view z
  // 100 (distance 100 x sqrt 2); the bottom 50 under the surface is met 50 x sqrt 2 further along the ray (view z 150).
  {
    const double zs = 100.0, dist = 100.0 * std::sqrt(2.0);
    CHECK(std::fabs(wr::path_through(dist, zs, 150.0) - 50.0 * std::sqrt(2.0)) < 1e-9);
    CHECK(wr::path_through(dist, zs, zs) == 0 && wr::path_through(dist, zs, 50) == 0);
    CHECK(wr::path_through(dist, 0, 9) == 0);
    CHECK(std::fabs(wr::see_through(0, 0.85, 300) - 0.85) < 1e-12);
    CHECK(std::fabs(wr::see_through(150, 0.85, 300) - 0.85 * 0.25) < 1e-12);
    CHECK(wr::see_through(300, 0.85, 300) == 0 && wr::see_through(1e30, 0.85, 300) == 0);
    CHECK(wr::see_through(10, 0.85, 300) > wr::see_through(20, 0.85, 300));
    CHECK(wr::see_through(10, 0.85, 0) == 0 && wr::see_through(10, 0, 300) == 0);
    CHECK(std::fabs(wr::clear_alpha(0.8, 0.85) - 0.15) < 1e-12 && wr::clear_alpha(0.8, 0.0) == 0.8);
    CHECK(wr::texture_key("Sprites\\Water\\Ocean4.spr") == "ocean4" && wr::texture_key("sprites/water/slime.spr") == "slime");
    {
      std::vector<float> r;  // opaque water heights (F5.7b2b)
      wr::add_range(&r, 495, 499), wr::add_range(&r, 17, 21), wr::add_range(&r, 498, 502);
      CHECK(r == (std::vector<float>{17, 21, 495, 502}));
      wr::add_range(&r, 20, 496);
      CHECK(r == (std::vector<float>{17, 502}));
    }
    CHECK(wr::texture_key("Water123") == "water123" && wr::texture_key(nullptr).empty());
    CHECK(wr::clear_default("isleofashes", "ocean4", 0.8f, 0.55f) == 0.85f);
    CHECK(wr::clear_default("bootcamp", "ocean4", 0.8f, 0.85f) == 0.8f);
    CHECK(wr::clear_default("bootcamp", "water123", 0.8f, 0.85f) == 0.85f);
    CHECK(wr::texture_key("worlds\\isleofashes") == "isleofashes");
  }
  // Eye at (0, 100, 0) looking +Z; water y 0; seabed y -50; wall z 1000 from y -50 to 300. Projection as the game
  // builds it (scaled by 1 / far, z affine in rhw). Three screens: 4:3, 16:9, 21:9 (Hor+: same vertical view).
  const int sizes[3][2] = {{800, 600}, {1280, 720}, {2560, 1080}};
  for (const auto& sz : sizes) {
    const double W = sz[0], H = sz[1], n = 10, f = 20000, q = f / (f - n), sc = 1.0 / f;
    const double p22 = 1.0 / std::tan(0.5 * 1.0), p11 = p22 * H / W;  // vertical view 1 rad
    float V[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -100, 0, 1};
    float P[16] = {float(p11 * sc), 0, 0, 0, 0, float(p22 * sc), 0, 0, 0, 0, float(q * sc), float(sc), 0, 0,
                   float(-n * q * sc), 0};
    const rp::Camera c = rp::make(V, P, 0, 0, W, H);
    CHECK(c.ok);
    const double eye[3] = {0, 100, 0};
    // Z buffer without the water (it writes no Z): wall, else seabed, else clear.
    auto depth = [&](double x, double y) {
      double a[3];
      rp::to_world(c, x, y, 1.0, a);
      const double d[3] = {a[0] - eye[0], a[1] - eye[1], a[2] - eye[2]};
      double best = 1e30, hp[3];
      if (d[2] > 0) {
        const double t = (1000 - eye[2]) / d[2];
        const double yy = eye[1] + d[1] * t;
        if (yy >= -50 && yy <= 300) best = t;
      }
      if (d[1] < 0) best = (std::min)(best, (-50 - eye[1]) / d[1]);
      if (best >= 1e30) return 1.0;
      for (int k = 0; k < 3; ++k) hp[k] = eye[k] + d[k] * best;
      double sx, sy, sz2, rhw;
      rp::to_screen(c, hp, &sx, &sy, &sz2, &rhw);
      return float(sz2) * 1.0;  // stored as a float, like the Z copy
    };
    // rhw from z round trip.
    {
      const double wp[3] = {30, 40, 700};
      double sx, sy, z, rhw;
      rp::to_screen(c, wp, &sx, &sy, &z, &rhw);
      CHECK(std::fabs(wr::rhw_from_z(c, z) - rhw) < 1e-9);
    }
    auto expect = [&](const double wp[3], double* ex, double* ey) {
      double z, rhw;
      rp::to_screen(c, wp, ex, ey, &z, &rhw);
    };
    // Water at z 500 mirrors the wall at (0, 100, 1000); at z 900 the wall at y 100/9; at x 150, z 600: (250, 66.7).
    const double pts[3][3] = {{0, 0, 500}, {0, 0, 900}, {150, 0, 600}};
    const double walls[3][3] = {{0, 100, 1000}, {0, 11.1111111, 1000}, {250, 66.6666667, 1000}};
    for (int i = 0; i < 3; ++i) {
      const wr::Hit h = wr::march(c, eye, pts[i], depth, W, H);
      double ex, ey;
      expect(walls[i], &ex, &ey);
      CHECK(h.hit && !h.sky);
      CHECK(std::fabs(h.x - ex) < 1.5 && std::fabs(h.y - ey) < 1.5);
    }
    // Water at z 200: the mirrored ray passes over the wall top (y 400 at z 1000): sky at the reflected direction.
    {
      const double p[3] = {0, 0, 200};
      const wr::Hit h = wr::march(c, eye, p, depth, W, H);
      CHECK(!h.hit && h.sky);
      const double far_pt[3] = {0, 100 + 1e6 * 0.4472136, 1e6 * 0.8944272};
      double ex, ey;
      expect(far_pt, &ex, &ey);
      CHECK(std::fabs(h.x - W / 2) < 0.5 && std::fabs(h.y - ey) < 2.0);
    }
    // No scene: a point near the eye (z 60) reflects steeply up: off the top of the screen, neither.
    {
      const double p[3] = {0, 0, 60};
      const wr::Hit h = wr::march(c, eye, p, [](double, double) { return 1.0; }, W, H);
      CHECK(!h.hit && !h.sky && !h.edge && h.conf == 0);
    }
    // A wall higher than the screen (z 1000): water at z 100 mirrors it at y 900, over the top of the screen: no hit,
    // the ray leaves over a pixel of the wall.
    {
      auto tall = [&](double x, double y) {
        double a[3], sx, sy, z, rhw;
        rp::to_world(c, x, y, 1.0, a);
        const double t = 1000 / a[2], wp[3] = {a[0] * t, 100 + (a[1] - 100) * t, 1000};
        rp::to_screen(c, wp, &sx, &sy, &z, &rhw);
        return wp[1] < -50 ? 1.0 : z;
      };
      const double p[3] = {0, 0, 100};
      const wr::Hit h = wr::march(c, eye, p, tall, W, H);
      CHECK(!h.hit && !h.sky && h.edge && h.ey < 1.0 && h.conf == 0);
    }
    // A post in front of the mirrored ray's way (z 600, 8 px wide, thin): the ray passes behind it by 200+ units, so it is not
    // taken for a hit; the wall behind is.
    {
      auto post = [&](double x, double y) {
        double sx, sy, z, rhw;
        const double wp[3] = {0, 0, 300};
        rp::to_screen(c, wp, &sx, &sy, &z, &rhw);
        return std::fabs(x - W / 2) < 4 && y < H * 0.62 ? z : depth(x, y);
      };
      const double p[3] = {0, 0, 700};
      const wr::Hit h = wr::march(c, eye, p, post, W, H);
      CHECK(!h.hit || h.y < H * 0.62);
    }
  }
}

// F5.6j1 lamp fix: the latest writer of an output address names its vertices (core/write_ranges.h).
void test_write_ranges() {
  namespace wr = core::write_ranges;
  static const uint8_t src[4096] = {};
  const uint8_t* s0 = src;
  std::vector<wr::Range> v;
  wr::add(v, {0x1000, 0x1000 + 10 * 0x20, s0, 3.0f}, 0x20, 0x20);   // lamp call: 10 vertices, set 3
  CHECK(wr::find(v, 0x1000 + 5 * 0x20) >= 0 && v[wr::find(v, 0x1000 + 5 * 0x20)].set == 3.0f);
  wr::add(v, {0x1000, 0x1000 + 4 * 0x20, s0 + 0x800, -1.0f}, 0x20, 0x20);  // a model without lamps over its front
  int k = wr::find(v, 0x1000 + 1 * 0x20);
  CHECK(k >= 0 && v[k].set < 0);                                     // the NPC case: no lamps any more
  k = wr::find(v, 0x1000 + 6 * 0x20);
  CHECK(k >= 0 && v[k].set == 3.0f && v[k].lo == 0x1000 + 4 * 0x20); // the rest still the lamp call's
  CHECK(v[k].src == s0 + 4 * 0x20);                                  // its source moved along
  wr::add(v, {0x1000 + 6 * 0x20, 0x1000 + 7 * 0x20, s0, 5.0f}, 0x20, 0x20);  // inside: split
  k = wr::find(v, 0x1000 + 8 * 0x20);
  CHECK(k >= 0 && v[k].set == 3.0f && v[k].lo == 0x1000 + 7 * 0x20 && v[k].src == s0 + 7 * 0x20);  // right part from vertex 7
  k = wr::find(v, 0x1000 + 6 * 0x20);
  CHECK(k >= 0 && v[k].set == 5.0f);
  k = wr::find(v, 0x1000 + 5 * 0x20);
  CHECK(k >= 0 && v[k].set == 3.0f && v[k].hi == 0x1000 + 6 * 0x20);
  wr::add(v, {0x0f00, 0x2000, nullptr, -1.0f}, 0x20, 0x20);          // covers all: every older one gone
  int live = 0;
  for (const wr::Range& r : v) live += r.hi > r.lo;
  CHECK(live == 1 && v[wr::find(v, 0x1100)].set < 0);
  // At most one range holds any address after every add.
  std::vector<wr::Range> w;
  uint32_t seed = 7;
  bool one = true;
  for (int i = 0; i < 400; ++i) {
    seed = seed * 1103515245u + 12345u;
    const uintptr_t lo = 0x10000 + ((seed >> 8) % 64) * 0x20, hi = lo + (1 + (seed >> 20) % 16) * 0x20;
    wr::add(w, {lo, hi, s0, float(i)}, 0x20, 0x20);
    for (uintptr_t a = 0x10000; a < 0x10000 + 80 * 0x20; a += 0x20) {
      int c = 0;
      for (const wr::Range& r : w) c += a >= r.lo && a < r.hi;
      one = one && c <= 1;
    }
    one = one && w[wr::find(w, lo)].set == float(i);
  }
  CHECK(one);
}

// F5.5ib2: the page bitmap answers as the list of ranges it replaced.
void test_byte_marks() {
  core::ByteMarks m;
  std::vector<std::pair<uintptr_t, uintptr_t>> list;
  auto ptr = [](uintptr_t a) { return reinterpret_cast<const void*>(a); };
  uint32_t seed = 11;
  auto rnd = [&](uint32_t n) { return (seed = seed * 1103515245u + 12345u) >> 8 & 0x7fffffu ? (seed >> 8) % n : 0u; };
  int wrong = 0, yes = 0, no = 0;
  for (int frame = 0; frame < 20; ++frame) {
    m.clear(), list.clear();
    CHECK(!m.any(ptr(0x10000), 0x10000));
    for (int i = 0; i < 400; ++i) {
      const uintptr_t lo = 0x7fff0000u + uintptr_t(rnd(0x20000)) * 4;  // across 128 pages
      const size_t n = 4 + size_t(rnd(i % 10 ? 40 : 3000)) * 4;
      if (i & 1) {
        m.add(ptr(lo), n), list.push_back({lo, lo + n});
        continue;
      }
      bool want = false;
      for (const auto& r : list) want = want || (r.first < lo + n && lo < r.second);
      wrong += m.any(ptr(lo), n) != want, ++(want ? yes : no);
    }
  }
  CHECK(wrong == 0 && yes > 300 && no > 300);
  m.clear();
  for (uintptr_t p = 0; p < 4000; ++p) m.add(ptr(0x1000000 + p * 0x1000), 32);  // more pages than the table takes
  bool all = true;
  for (uintptr_t p = 0; p < 4000; ++p)
    all = all && m.any(ptr(0x1000000 + p * 0x1000 + 28), 4) && !m.any(ptr(0x1000000 + p * 0x1000 + 32), 4);
  CHECK(all);
}

void test_sun_rule() {
  namespace sr = core::sun_rule;
  const float bias = 0.002f;
  CHECK(sr::caster_shadow(0.20f, 0.60f, 0.60f, bias));     // floor below the character: shadowed
  CHECK(!sr::caster_shadow(0.20f, 0.40f, 0.60f, bias));    // floor under the counter: the counter blocks first
  CHECK(sr::caster_shadow(0.20f, 0.40f, 0.40f, bias));     // counter top below the character's arm: shadowed
  CHECK(!sr::caster_shadow(1.00f, 0.60f, 0.60f, bias));    // no character over this texel
  CHECK(!sr::caster_shadow(0.70f, 0.60f, 0.60f, bias));    // character below the floor (other storey): no
  // Roofed casters (F5.6j1, D496): u = uncut world (roof) depth.
  CHECK(sr::roofed_caster_shadow(0.20f, 0.60f, 1.00f, 0.60f, bias));   // open sky above: shadow as before
  CHECK(!sr::roofed_caster_shadow(0.20f, 0.60f, 0.10f, 0.60f, bias));  // roof nearer the sun than the caster: none
  CHECK(sr::roofed_caster_shadow(0.20f, 0.60f, 0.20f, 0.60f, bias));   // roof at the caster's own depth (bias): kept
  CHECK(!sr::roofed_caster_shadow(0.20f, 0.40f, 1.00f, 0.60f, bias));  // counter between still blocks
  CHECK(sr::caster_sunlit(0.50f, 0.60f, bias) && !sr::caster_sunlit(0.50f, 0.30f, bias));
  CHECK(sr::caster_shadow(0.20f, 0.5995f, 0.6005f, bias)); // depth precision within the bias: still the floor
  CHECK(!sr::caster_shadow(0.5995f, 0.60f, 0.6005f, bias)); // caster within the bias of the receiver (self/feet)
  // Back faces get no sun (D248), even when the smooth normal would light them.
  CHECK(sr::facing_vis(-0.01f, 1.0f) == 0.0f && sr::facing_vis(0.0f, 1.0f) == 0.0f && sr::facing_vis(0.3f, 0.7f) == 0.7f);
  CHECK(std::fabs(sr::facing_vis(0.025f, 1.0f) - 0.5f) < 1e-6f && sr::facing_vis(0.0005f, 1.0f) < 0.02f &&
        sr::facing_vis(0.05f, 0.6f) == 0.6f);
  // World layer membership (D247): bit 0 always; flags-0 polygons only in terrain models, only when on.
  CHECK(sr::world_blocker(0x0001, 0x14, true) && sr::world_blocker(0x0001, 0x2, false));
  CHECK(sr::world_blocker(0x0000, 0x8, true) && !sr::world_blocker(0x0000, 0x8, false));
  CHECK(!sr::world_blocker(0x0000, 0x14, true) && !sr::world_blocker(0x0000, 0x2, true));  // hulls, object brushes
  CHECK(!sr::world_blocker(0x0000, 0x20, true));  // VisBSP
  // Rock in object models (F5.6k): only visible, not lightmapped, terrain texture, model flag 0x2.
  CHECK(sr::object_rock(0x0000, 0x2, 0x1101, true));
  CHECK(!sr::object_rock(0x0000, 0x2, 0x1101, false) && !sr::object_rock(0x0000, 0x2, 0x1105, true));
  CHECK(!sr::object_rock(0x0001, 0x2, 0x1081, true) && !sr::object_rock(0x0000, 0x8, 0x1101, true));
  CHECK(!sr::object_rock(0x0000, 0x14, 0x1101, true));
  // See-through panes (F5.6j2d): the arena's force field (invisible side, sky side); fences, walls and sky stay.
  CHECK(sr::see_through_pane(0x108d, false) && sr::see_through_pane(0x1089, true));
  CHECK(!sr::see_through_pane(0x1089, false) && !sr::see_through_pane(0x1081, false) && !sr::see_through_pane(0x1081, true));
  // Vertex-lit walls (F5.6g, D345): DRANGHEIMCITY surface flags from the world file.
  CHECK(sr::vertex_lit_wall(0x1101, 0x14) && sr::vertex_lit_wall(0x1101, 0x2) && sr::vertex_lit_wall(0x401101, 0x8));
  CHECK(!sr::vertex_lit_wall(0x1101, 0x20));                                          // VisBSP copy
  CHECK(!sr::vertex_lit_wall(0x101, 0x2) && !sr::vertex_lit_wall(0x100, 0x2));        // rail brushes
  CHECK(!sr::vertex_lit_wall(0x1105, 0x2) && !sr::vertex_lit_wall(0x110d, 0x2));      // invisible
  CHECK(!sr::vertex_lit_wall(0x1109, 0x14) && !sr::vertex_lit_wall(0x111, 0x14));     // translucent, sky
  // Prop shadows stop at the first world surface behind the prop (D346); units from the light.
  CHECK(sr::prop_shadow(150, 300, 300, 2));    // chair under a roof (roof nearer than the chair: not in b): its floor
  CHECK(!sr::prop_shadow(50, 100, 300, 2));    // tree over a roof: not the room's floor
  CHECK(!sr::prop_shadow(150, 300, 420, 2));   // furniture upstairs or indoors: not the street below
  CHECK(sr::prop_stopped(true, 100, 300, 2) && !sr::prop_stopped(false, 100, 300, 2));  // roof, high eave
  CHECK(sr::prop_stopped(false, 260, 300, 2) && !sr::prop_stopped(false, 300, 300, 2));  // wall just in front; own floor
  CHECK(sr::classify(1.0f, 1.0f) == sr::Texel::empty);
  CHECK(sr::classify(1.0f, 0.6f) == sr::Texel::world);
  CHECK(sr::classify(0.2f, 0.6f) == sr::Texel::caster_lit);
  CHECK(sr::classify(0.5f, 0.4f) == sr::Texel::caster_hidden);  // character under the counter, seen by no light
  // Strength by the clock (D162: 0.6 day, 0.2 night).
  CHECK(sr::shadow_strength(11, 11, 0.6f, 0.2f) == 0.6f);
  CHECK(sr::shadow_strength(6, 0, 0.6f, 0.2f) == 0.6f && sr::shadow_strength(16, 59, 0.6f, 0.2f) == 0.6f);
  CHECK(sr::shadow_strength(0, 0, 0.6f, 0.2f) == 0.2f && sr::shadow_strength(4, 59, 0.6f, 0.2f) == 0.2f);
  CHECK(sr::shadow_strength(18, 0, 0.6f, 0.2f) == 0.2f && sr::shadow_strength(23, 30, 0.6f, 0.2f) == 0.2f);
  CHECK(std::fabs(sr::shadow_strength(5, 30, 0.6f, 0.2f) - 0.4f) < 1e-6f);   // dawn halfway
  CHECK(std::fabs(sr::shadow_strength(17, 30, 0.6f, 0.2f) - 0.4f) < 1e-6f);  // dusk halfway
  CHECK(sr::shadow_strength(5, 0, 0.6f, 0.2f) == 0.2f && sr::shadow_strength(17, 0, 0.6f, 0.2f) == 0.6f);
  // D178 defaults: night = day, so the strength is the same at every hour.
  for (int h = 0; h < 24; ++h) CHECK(sr::shadow_strength(h, 30, 0.6f, 0.6f) == 0.6f);
  // Sun by the clock (F5.6b1, D228/D229/D235): rises at +X at 5 h, sets at -X at 18 h, 65 deg high at 11:30.
  {
    const sr::SunPath p;
    float v[3], d[3];
    CHECK(std::fabs(sr::arc_deg(p, 5, 0, 0)) < 1e-4f && std::fabs(sr::arc_deg(p, 18, 0, 0) - 180) < 1e-3f);
    CHECK(std::fabs(sr::arc_deg(p, 11, 30, 0) - 90) < 1e-3f && sr::arc_deg(p, 2, 0, 0) < 0);
    sr::SunPath raw = p;
    raw.min_elev_deg = -90;  // the arc itself
    sr::sun_toward(raw, 0, v);
    CHECK(v[0] > 0.999f && std::fabs(v[1]) < 1e-4f);  // rise: +X on the horizon
    sr::sun_toward(raw, 180, v);
    CHECK(v[0] < -0.999f && std::fabs(v[1]) < 1e-3f);  // set: -X
    sr::sun_toward(p, 0, v);  // D238: never below 20 deg, heading kept, unit
    CHECK(std::fabs(std::asin(v[1]) * 180 / 3.14159265f - 20) < 1e-3f && v[0] > 0.9f && std::fabs(v[2]) < 1e-4f &&
          std::fabs(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] - 1) < 1e-5f);
    sr::sun_toward(p, 90, v);
    CHECK(std::fabs(std::asin(v[1]) * 180 / 3.14159265f - 65) < 1e-3f && v[2] > 0);  // noon: 65 deg, leans +Z
    sr::engine_dir(v, d);
    CHECK(d[1] < 0 && std::fabs(d[0] + v[0]) < 1e-6f);  // the engine sun points down, away from the sun
    // One degree of arc = 13 h * 60 / 180 = 4.33 game minutes (D229 "about 4"); default step 0.25 deg (D237).
    CHECK(sr::arc_step(sr::arc_deg(p, 8, 0, 0), 1.0f) == 41.0f && sr::arc_step(sr::arc_deg(p, 8, 1, 0), 1.0f) == 41.0f &&
          sr::arc_step(sr::arc_deg(p, 8, 3, 0), 1.0f) == 42.0f);
    CHECK(sr::arc_step(41.6f) == 41.5f && sr::arc_step(41.74f) == 41.5f && sr::arc_step(41.76f) == 41.75f);
    CHECK(sr::arc_step(41.6f, 0) == 41.6f);  // 0 = continuous
    CHECK(sr::day_weight(12, 0) == 1.0f && sr::day_weight(0, 0) == 0.0f && sr::day_weight(18, 30) == 0.0f);
    CHECK(std::fabs(sr::day_weight(5, 30) - 0.5f) < 1e-6f && std::fabs(sr::day_weight(17, 15) - 0.75f) < 1e-6f);
    // Moon (F5.6b2b): never at the same time as the sun; arc = the sun's 12 h later.
    CHECK(sr::moon_weight(0, 0) == 1.0f && sr::moon_weight(12, 0) == 0.0f && sr::moon_weight(17, 30) == 0.0f &&
          sr::moon_weight(5, 0) == 0.0f && sr::moon_weight(3, 59) == 1.0f);
    CHECK(std::fabs(sr::moon_weight(18, 30) - 0.5f) < 1e-6f && std::fabs(sr::moon_weight(4, 15) - 0.75f) < 1e-6f);
    for (int h = 0; h < 24; ++h)
      for (int m = 0; m < 60; m += 5) CHECK(sr::moon_weight(h, m) == 0.0f || sr::day_weight(h, m) == 0.0f);
    // Fixed sun (F5.6z): west at 45 deg; a low glare raised to 30 (D278); an overhead one lowered to 65.
    float t[3];
    sr::fixed_toward(-90, 45, 30, 65, t);
    CHECK(std::fabs(t[0] + 0.70711f) < 1e-4f && std::fabs(t[1] - 0.70711f) < 1e-4f && std::fabs(t[2]) < 1e-4f);
    sr::fixed_toward(-58.5f, 22.3f, 30, 65, t);
    CHECK(std::fabs(t[1] - 0.5f) < 1e-4f && t[0] < 0 && t[2] > 0);
    CHECK(std::fabs(t[0] * t[0] + t[1] * t[1] + t[2] * t[2] - 1) < 1e-5f);
    sr::fixed_toward(0, 89, 30, 65, t);
    CHECK(std::fabs(t[1] - std::sin(65 * 3.14159265f / 180)) < 1e-4f);
    // Weight (D276): 1 by day, 0.75 at night, the game's blend during 5 and 17 h; same direction at every hour.
    CHECK(sr::fixed_weight(12, 0, 0.75f) == 1.0f && sr::fixed_weight(0, 0, 0.75f) == 0.75f &&
          sr::fixed_weight(20, 0, 0.75f) == 0.75f);
    CHECK(std::fabs(sr::fixed_weight(5, 30, 0.75f) - 0.875f) < 1e-6f &&
          std::fabs(sr::fixed_weight(17, 30, 0.75f) - 0.875f) < 1e-6f);
    // Table lookup by the game's world path, any case, folder and extension ignored.
    const sr::FixedSun tab[] = {{"STURMFORD", -49.2f, 13.8f}, {"AFTERWORLD", 16.7f, 4.1f}};
    const sr::FixedSun dflt = {"", -90, 45};
    CHECK(sr::find_fixed(tab, 2, "worlds\\Sturmford", dflt).az_deg == -49.2f);
    CHECK(sr::find_fixed(tab, 2, "WORLDS/AFTERWORLD.DAT", dflt).az_deg == 16.7f);
    CHECK(sr::find_fixed(tab, 2, "worlds\\Sturmfordcity", dflt).az_deg == -90);  // a longer name is another world
    CHECK(sr::find_fixed(tab, 2, "worlds\\Sturm", dflt).az_deg == -90);
    CHECK(sr::find_fixed(tab, 2, "", dflt).az_deg == -90 && sr::find_fixed(tab, 2, nullptr, dflt).az_deg == -90);
    CHECK(std::fabs(sr::moon_arc_deg(p, 23, 30, 0) - 90) < 1e-3f && std::fabs(sr::moon_arc_deg(p, 18, 0, 0)) > 0);
    // Per-pixel world sun (F5.6b2): Island baked 12/31; day ambient 0.6 by day, 1 at night, 0.8 halfway.
    const auto close = [](float x, float y) { return std::fabs(x - y) < 1e-5f; };
    CHECK(sr::day_ambient(1, 0.6f) == 0.6f && sr::day_ambient(0, 0.6f) == 1.0f && close(sr::day_ambient(0.5f, 0.6f), 0.8f));
    const float lm = 12.0f / 31.0f;
    CHECK(close(sr::world_light(lm, 0.6f, 1, 1, 0.6f), lm * 0.6f + 0.6f));  // lit, facing the sun
    CHECK(close(sr::world_light(lm, 0.6f, 1, 0, 0.6f), lm * 0.6f));         // blocked (char, prop or world)
    CHECK(close(sr::world_light(lm, 0.6f, -0.3f, 1, 0.6f), lm * 0.6f));     // facing away: shade (D239)
    CHECK(close(sr::world_light(lm, 0.6f, 0.5f, 0.5f, 0.6f), lm * 0.6f + 0.15f));  // soft edge, grazing
    CHECK(sr::world_light(0.9f, 0.6f, 1, 1, 0.6f) == 1.0f);                // clip at white (D242)
    // Day/night blend: full day = world_light; night = F5.6b1 multiply; dawn halfway between.
    CHECK(close(sr::world_pixel(lm, 0.6f, 1, 0, 0.6f, 1, 0.6f, 1), lm * 0.6f));
    CHECK(close(sr::world_pixel(lm, 0, 1, 0, 1, 0, 0.6f, 1), lm * 0.4f));
    CHECK(close(sr::world_pixel(lm, 0, 1, 1, 1, 0, 0.6f, 0), lm));
    // F5.5d: a lightmap in stage 1 under a texture is one pass (sun under the texture), stage 0 is the light pass.
    CHECK(sr::sun_light_pass(true, false));
    CHECK(!sr::sun_light_pass(false, true));
    CHECK(close(sr::one_pass_lit(0.5f, lm, 0.3f, 0.6f), 0.5f * sr::world_light(lm, 0.3f, 1, 1, 0.6f)));
    CHECK(close(sr::world_pixel(lm, 0.6f, 1, 1, 0.8f, 0.5f, 0.6f, 0), 0.5f * lm + 0.5f * (lm * 0.8f + 0.6f)));
    // Stepper: first value at once; a new step blends over blend_ms; a step mid-blend starts from where it stands.
    sr::SunStepper st;
    const float a[3] = {1, 0, 0}, b[3] = {0, 1, 0}, c2[3] = {0, 0, 1};
    float o[3];
    sr::stepper_update(st, a, 0, 1000, o);
    CHECK(o[0] == 1 && o[1] == 0);
    sr::stepper_update(st, b, 100, 1000, o);
    CHECK(o[0] == 1 && o[1] == 0);  // blend starts at the step
    sr::stepper_update(st, b, 600, 1000, o);
    CHECK(std::fabs(o[0] - o[1]) < 1e-5f && std::fabs(o[0] * o[0] + o[1] * o[1] - 1) < 1e-5f);  // halfway, unit
    sr::stepper_update(st, b, 1100, 1000, o);
    CHECK(o[1] == 1 && o[0] == 0);  // done
    sr::stepper_update(st, c2, 2000, 0, o);
    CHECK(o[2] == 1);  // blend 0 = instant
  }
  // World shadows on characters (F5.3c2): share = lit - shade per channel, alpha of the specular kept; the pixel
  // blend gives the lit color at 1, the shade color at 0, the middle at 0.5; clipped channels never go negative.
  CHECK(sr::sun_share(0xff203040u, 0xff8090a0u, 0x7f000000u) == 0x7f606060u);
  CHECK(sr::sun_share(0xff505050u, 0xff505050u, 0x12000000u) == 0x12000000u);   // facing away: no share
  CHECK(sr::sun_share(0xff10ff20u, 0xff30f040u, 0x00000000u) == 0x00200020u);   // a darker channel: 0, not wrapped
  CHECK(sr::sun_share(0x80000000u, 0x80ffffffu, 0xffabcdefu) == 0xffffffffu);
  CHECK(sr::receiver_share(0xff505050u, 0xff505050u, 0x12000000u) == 0x12000001u);  // facing away: marked
  CHECK(sr::receiver_share(0xff203040u, 0xff8090a0u, 0x7f000000u) == 0x7f606060u);  // a share: unchanged
  // Screen clipper vertices (F5.5c, church podium): a new vertex's stale specular RGB is replaced by the share
  // interpolated from the input polygon; fog alpha kept; unshaded inputs give 0 whatever the buffer held.
  {
    const sr::ClipVert none[3] = {{0, 0, 0xfb000000u}, {100, 0, 0xfb000000u}, {0, 100, 0xfb000000u}};
    CHECK(sr::clipped_share(none, 3, 50, 0, 0xfb5dfe27u) == 0xfb000000u);   // the podium wedge case
    CHECK(sr::clipped_share(none, 3, 0, 0, 0x80000001u) == 0x80000000u);    // a copied vertex, alpha kept
    const sr::ClipVert lit[3] = {{0, 0, 0xff000000u | 0x00646464u}, {100, 0, 0xff000000u | 0x00c8c8c8u},
                                 {0, 100, 0xff000000u | 0x00646464u}};
    CHECK(sr::clipped_share(lit, 3, 50, 0, 0x7f9698a6u) == 0x7f969696u);    // midway on an edge: 0x96
    CHECK(sr::clipped_share(lit, 3, 100, 0, 0x7f000000u) == 0x7fc8c8c8u);   // copy of input 1
    CHECK(sr::clipped_share(lit, 3, 25, 25, 0x00000000u) == 0x007d7d7du);   // inside: 0.5*100 + 0.25*200 + 0.25*100
    const sr::ClipVert mark[3] = {{0, 0, 1u}, {100, 0, 1u}, {0, 100, 1u}};
    CHECK(sr::clipped_share(mark, 3, 50, 50, 0xfb000000u) == 0xfb000001u);  // marked inputs stay marked (D211)
    const sr::ClipVert quad[4] = {{0, 0, 0x000000ffu}, {100, 0, 0x000000ffu}, {100, 100, 0u}, {0, 100, 0u}};
    CHECK(sr::clipped_share(quad, 4, 100, 50, 0u) == 0x00000080u);          // fan triangle (0, 1, 2) of a quad
    CHECK(sr::clipped_share(quad, 4, 0, 50, 0u) == 0x00000080u);            // fan triangle (0, 2, 3)
    const uint32_t out_by_rounding = sr::clipped_share(quad, 4, -0.0001f, 50, 0u);  // just outside: nearest triangle
    CHECK(out_by_rounding == 0x0000007fu || out_by_rounding == 0x00000080u);
    const sr::ClipVert line[3] = {{0, 0, 0x10u}, {10, 0, 0x20u}, {20, 0, 0x30u}};
    CHECK(sr::clipped_share(line, 3, 19, 0, 0u) == 0x30u);                   // degenerate: nearest vertex
  }
  {
    const float d1 = 0x90 / 255.0f, d0 = 0x30 / 255.0f, share = d1 - d0;
    CHECK(std::fabs(sr::char_shade(d1, share, 1.0f) - d1) < 1e-6f);
    CHECK(std::fabs(sr::char_shade(d1, share, 0.0f) - d0) < 1e-6f);
    CHECK(std::fabs(sr::char_shade(d1, share, 0.5f) - (d0 + d1) * 0.5f) < 1e-6f);
    CHECK(sr::char_shade(d1, 0.0f, 0.0f) == d1);                 // no share (other draws): unchanged
    CHECK(sr::char_shade(0.1f, 0.3f, 0.0f) == 0.0f);             // never below 0
    CHECK(sr::char_shade(d1, share, 2.0f) == d1 && std::fabs(sr::char_shade(d1, share, -1.0f) - d0) < 1e-6f);
  }
  // Characters vs props: peasants, cow, cat are characters; chests, dummies, scroll are props.
  CHECK(sr::is_character(45, 62) && sr::is_character(38, 15) && sr::is_character(40, 11));
  CHECK(!sr::is_character(4, 3) && !sr::is_character(10, 5) && !sr::is_character(45, 1) && !sr::is_character(2, 8));
  // Static layer redraw rule (F5.5, D203): first, moved past a quarter of the half width, light turned, props changed.
  {
    sr::StaticState st;
    const float light[3] = {0, -1, 0}, p0[3] = {100, 50, 200};
    CHECK(sr::static_redraw(st, p0, light, 7, 1024) == sr::Redraw::first);
    st.valid = true;
    std::memcpy(st.center, p0, sizeof p0);
    std::memcpy(st.light, light, sizeof light);
    st.set_hash = 7;
    CHECK(sr::static_redraw(st, p0, light, 7, 1024) == sr::Redraw::none);
    const float p1[3] = {100 + 250, 900, 200};  // 250 across (under 256), far up: not moved
    CHECK(sr::static_redraw(st, p1, light, 7, 1024) == sr::Redraw::none);
    const float p2[3] = {100 + 200, 50, 200 + 200};  // 283 across
    CHECK(sr::static_redraw(st, p2, light, 7, 1024) == sr::Redraw::moved);
    CHECK(sr::static_redraw(st, p2, light, 7, 4096) == sr::Redraw::none);  // the far cascade stays
    const float a = 0.6f * 3.14159265f / 180, b = 0.4f * 3.14159265f / 180;
    const float l1[3] = {std::sin(a), -std::cos(a), 0}, l2[3] = {std::sin(b), -std::cos(b), 0};
    CHECK(sr::static_redraw(st, p0, l1, 7, 1024) == sr::Redraw::light);
    CHECK(sr::static_redraw(st, p0, l2, 7, 1024) == sr::Redraw::none);
    CHECK(sr::static_redraw(st, p0, light, 8, 1024) == sr::Redraw::props);
    // Set hash: order does not matter, a member more or less does.
    const uint32_t h1 = sr::set_hash_add(sr::set_hash_add(0, 0x1000), 0x2001);
    const uint32_t h2 = sr::set_hash_add(sr::set_hash_add(0, 0x2001), 0x1000);
    CHECK(h1 == h2 && h1 != sr::set_hash_add(0, 0x1000) && h1 != sr::set_hash_add(h1, 0x3000));
    CHECK(sr::set_hash_add(0, 0x2001) != sr::set_hash_add(0, 0x2000));  // visible bit counts
  }
  // Redraw cross-fade (F5.5e, D295): cascades 1 and 2 only; old weight 1 -> 0 over 2 s, smooth, monotonic.
  {
    CHECK(!sr::static_fades(0) && sr::static_fades(1) && sr::static_fades(2));
    CHECK(sr::static_old_weight(0) == 1.0f && sr::static_old_weight(-5) == 1.0f);
    CHECK(std::fabs(sr::static_old_weight(1000) - 0.5f) < 1e-6f);
    CHECK(sr::static_old_weight(2000) == 0.0f && sr::static_old_weight(1e9) == 0.0f);
    CHECK(sr::static_old_weight(100) > 0.99f && sr::static_old_weight(1900) < 0.01f);  // gentle at both ends
    bool down = true;
    for (int ms = 0; ms < 2000; ms += 16) down = down && sr::static_old_weight(ms + 16) <= sr::static_old_weight(ms);
    CHECK(down);
    // Largest step between two frames at 60 fps: under 2% of the change (a pop is the whole change in one frame).
    float step = 0;
    for (int ms = 0; ms < 2000; ms += 16) step = (std::max)(step, sr::static_old_weight(ms) - sr::static_old_weight(ms + 16));
    CHECK(step < 0.02f);
    // Baked floor (D300): STURMFORDCITY floor 8/31; sun-lit texel 31/31 -> full shadow = floor; baked shade stays.
    const float fl[3] = {8 / 31.0f, 8 / 31.0f, 8 / 31.0f}, white[3] = {1, 1, 1}, none[3] = {0, 0, 0};
    CHECK(sr::baked_floor_usable(fl) && !sr::baked_floor_usable(white) && !sr::baked_floor_usable(none));
    CHECK(std::fabs(1.0f * sr::baked_floor_factor(1.0f, fl[0], 1.0f) - fl[0]) < 1e-6f);    // lit -> floor
    CHECK(sr::baked_floor_factor(fl[0], fl[0], 1.0f) == 1.0f);                             // baked shade: unchanged
    CHECK(std::fabs(sr::baked_floor_factor(1.0f, fl[0], 0.5f) - (1 + fl[0]) / 2) < 1e-6f); // half shadow
    CHECK(sr::baked_floor_factor(0.2f, fl[0], 1.0f) == 1.0f);                              // never brighter
    CHECK(sr::baked_floor_factor(1.0f, fl[0], 0.0f) == 1.0f);
  }
  // Far characters (F5.6e, D280): cascades 1024 / 4096 / 16384, margin 600, 2048 texels.
  {
    const float h[3] = {1024, 4096, 16384};
    auto m = [&](float x, float y, int n) {
      const float a[3] = {x, x, x}, b[3] = {y, y, y};
      return sr::far_cascades(a, b, h, n, 600, 2048);
    };
    CHECK(m(0, 0, 3) == 1u);         // deep inside the near cascade: only there
    CHECK(m(800, 0, 3) == 3u);       // near the near cascade's border: the next one too
    CHECK(m(0, -800, 3) == 3u);      // across the other axis the same
    CHECK(m(3000, 0, 3) == 2u);      // beyond the near cascade's reach
    CHECK(m(3800, 100, 3) == 6u);    // near the middle cascade's border: the hills cascade too
    CHECK(m(12000, 0, 3) == 4u);
    CHECK(m(20000, 0, 3) == 0u);     // beyond every cascade
    CHECK(m(3800, 0, 2) == 2u);      // hills cascade not usable
  }
  // Orthographic light (F5.5): the center maps to (0, 0, 0.5); one half width along r to x 1; depth_half along f to
  // z 1; for a tilted light too.
  {
    const float k = 0.70710678f;
    const float r[3] = {k, 0, -k}, f[3] = {-0.5f, -k, -0.5f}, u[3] = {-0.5f, k, -0.5f};
    const float c[3] = {1000, 200, -500};
    float m[16];
    sr::ortho_light(c, r, u, f, 1024, 6000, m);
    auto xf = [&](const float p[3], float o[3]) {
      for (int j = 0; j < 3; ++j) o[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
    };
    float o[3];
    xf(c, o);
    CHECK(std::fabs(o[0]) < 1e-5f && std::fabs(o[1]) < 1e-5f && std::fabs(o[2] - 0.5f) < 1e-6f);
    const float pr[3] = {c[0] + 1024 * r[0], c[1] + 1024 * r[1], c[2] + 1024 * r[2]};
    xf(pr, o);
    CHECK(std::fabs(o[0] - 1) < 1e-5f && std::fabs(o[1]) < 1e-5f && std::fabs(o[2] - 0.5f) < 1e-5f);
    const float pu[3] = {c[0] - 512 * u[0], c[1] - 512 * u[1], c[2] - 512 * u[2]};
    xf(pu, o);
    CHECK(std::fabs(o[1] + 0.5f) < 1e-5f);
    const float pf[3] = {c[0] + 6000 * f[0], c[1] + 6000 * f[1], c[2] + 6000 * f[2]};
    xf(pf, o);
    CHECK(std::fabs(o[2] - 1) < 1e-5f && std::fabs(o[0]) < 1e-5f);
  }
  // Stable light frame (D166): a tilted light, a center moving in small steps; the snapped center's right/up
  // coordinates are whole texels and a fixed world point keeps its fraction of a texel.
  {
    const float k = 0.70710678f;
    const float r[3] = {k, 0, -k}, u[3] = {-0.5f, k, -0.5f}, texel = 3.3203125f;
    const float p[3] = {3011.7f, 40.2f, -1207.9f};
    auto frac = [&](const float* c, const float* ax) {
      const double d = (double(p[0]) - c[0]) * ax[0] + (double(p[1]) - c[1]) * ax[1] + (double(p[2]) - c[2]) * ax[2];
      return d / texel - std::floor(d / texel);
    };
    double fr0 = -1, fu0 = -1;
    bool whole = true, same = true;
    for (int i = 0; i < 200; ++i) {
      const float c[3] = {2900.0f + i * 0.73f, 60.0f + i * 0.11f, -1100.0f - i * 1.37f};
      float o[3];
      sr::snap_center(c, r, u, texel, o);
      const double a = (double(o[0]) * r[0] + double(o[1]) * r[1] + double(o[2]) * r[2]) / texel;
      const double b = (double(o[0]) * u[0] + double(o[1]) * u[1] + double(o[2]) * u[2]) / texel;
      whole = whole && std::fabs(a - std::floor(a + 0.5)) < 1e-3 && std::fabs(b - std::floor(b + 0.5)) < 1e-3;
      const double fr = frac(o, r), fu = frac(o, u);
      if (i == 0) fr0 = fr, fu0 = fu;
      auto near_frac = [](double x, double y) { const double d = std::fabs(x - y); return d < 2e-3 || d > 1 - 2e-3; };
      same = same && near_frac(fr, fr0) && near_frac(fu, fu0);
      // The snap moves the center by at most half a texel on each axis.
      const double dx = o[0] - c[0], dy = o[1] - c[1], dz = o[2] - c[2];
      same = same && std::sqrt(dx * dx + dy * dy + dz * dz) <= texel * 0.7072;
    }
    CHECK(whole);
    CHECK(same);
  }
}

void test_poly_match() {
  namespace pm = core::poly_match;
  pm::Index ix;
  // Floor square at y 0 (x/z 0..100), wound one way; a wall at x 50 wound the other way; a coplanar hull square
  // overlapping the floor (x 80..120) with another tag; a degenerate (collinear) polygon is refused.
  const float floor_q[12] = {0, 0, 0, 100, 0, 0, 100, 0, 100, 0, 0, 100};
  const float wall[12] = {50, 0, 0, 50, 0, 100, 50, 100, 100, 50, 100, 0};
  const float hull[12] = {80, 0, 0, 80, 0, 100, 120, 0, 100, 120, 0, 0};
  const float line[9] = {0, 0, 0, 1, 1, 1, 2, 2, 2};
  CHECK(ix.add(floor_q, 4, 1));
  CHECK(ix.add(wall, 4, 1));
  CHECK(ix.add(hull, 4, 0));
  CHECK(!ix.add(line, 3, 0));
  CHECK(ix.polys.size() == 3);
  CHECK(std::fabs(std::fabs(ix.polys[0].n[1]) - 1.0f) < 1e-6f && std::fabs(ix.polys[0].d) < 1e-4f);
  auto hits = [&](float x, float y, float z, float tol) {
    const float q[3] = {x, y, z};
    unsigned m = 0;
    ix.match(q, tol, [&](size_t i) { m |= 1u << i; });
    return m;
  };
  {  // block boxes: 1000 scattered squares, every match equal to the plain search
    pm::Index big;
    std::vector<pm::Index> one(1000);  // a list of one polygon is the plain search
    unsigned seed = 7;
    auto rnd = [&](float range) { return seed = seed * 1103515245u + 12345u, float((seed >> 16) & 0x7fff) / 32767.0f * range; };
    for (int i = 0; i < 1000; ++i) {
      const float x = rnd(900), y = float(int(rnd(4))), z = rnd(900);
      const float sq[12] = {x, y, z, x + 60, y, z, x + 60, y, z + 60, x, y, z + 60};
      CHECK(big.add(sq, 4, unsigned(i)) && one[i].add(sq, 4, 0));
    }
    size_t found = 0, wrong = 0;
    for (int i = 0; i < 2000; ++i) {
      const float q[3] = {rnd(1000), rnd(4), rnd(1000)};
      std::vector<size_t> got, want;
      big.match(q, 0.25f, [&](size_t k) { got.push_back(k); });
      for (size_t k = 0; k < one.size(); ++k) one[k].match(q, 0.25f, [&](size_t) { want.push_back(k); });
      found += want.size(), wrong += got != want;
    }
    std::printf("  poly_match blocks: %zu hits, %zu points differ from the plain search\n", found, wrong);
    CHECK(found > 500 && wrong == 0);
  }
  CHECK(hits(20, 0.5f, 30, 1) == 1u);        // floor only
  CHECK(hits(20, 1.5f, 30, 1) == 0u);        // above the plane tolerance
  CHECK(hits(50, 40, 70, 1) == 2u);          // wall only (other winding)
  CHECK(hits(90, 0, 50, 1) == 5u);           // floor and hull overlap
  CHECK(hits(110, 0, 50, 1) == 4u);          // hull only
  CHECK(hits(100.5f, 0, 50, 1) == 5u);       // floor edge widened by tol
  CHECK(hits(102, 0, 50, 1) == 4u);          // beyond the floor edge + tol
  CHECK(hits(-0.5f, 0, -0.5f, 1) == 1u);     // corner within tol
  CHECK(hits(50, 0, 50, 1) == 3u);           // floor/wall seam: both
  CHECK(hits(200, 0, 50, 5) == 0u);          // outside every box
}

void test_reproject() {
  namespace rp = core::reproject;
  namespace pj = core::projection;
  // Real frame (run f52_census, save Start at the old man, 800x600): census matrices and 3 model vertices;
  // model_light gives the old man at 10144 538 -2752.
  const float view[16] = {-0.975395f, -0.0115824f, -0.220158f, 0, 7.91624e-09f, 0.998619f, -0.0525366f, 0,
                          0.220463f,  -0.051244f,  -0.974048f, 0, 10502.9f,    -587.097f, -291.806f,   1};
  const float proj[16] = {0.000125f, 0, 0, 0, 0, 0.000187076f, 0, 0, 0, 0, 0.000125109f, 0.000125f,
                          0,         0, -0.000875766f, 0};
  rp::Camera c = rp::make(view, proj, 0, 0, 800, 600);
  CHECK(c.ok);
  const double vtx[3][4] = {{410.522, 371.275, 0.945635, 0.007884657},
                            {409.189, 373.709, 0.945550, 0.0078967903},
                            {409.158, 371.367, 0.945588, 0.0078913821}};
  const double man[3] = {10144, 538, -2752};
  for (const auto& v : vtx) {
    double w[3], x, y, z, rhw;
    rp::to_world(c, v[0], v[1], v[3], w);
    const double d = std::sqrt((w[0] - man[0]) * (w[0] - man[0]) + (w[1] - man[1]) * (w[1] - man[1]) +
                               (w[2] - man[2]) * (w[2] - man[2]));
    CHECK(d < 7.0);  // on the old man's body, next to his origin
    CHECK(rp::to_screen(c, w, &x, &y, &z, &rhw));
    CHECK(std::fabs(x - v[0]) < 1e-3 && std::fabs(y - v[1]) < 1e-3);
    CHECK(std::fabs(z - v[2]) < 1e-4);  // the game's screen z is PROJ's: same matrices on the CPU
    CHECK(std::fabs(rhw - v[3]) < 1e-9);
  }
  // Camera position = inverse view translation (SceneDesc / auto_load: 10173.43 570.96 -2629.82).
  CHECK(std::fabs(c.inv_view[12] - 10173.43) < 0.1 && std::fabs(c.inv_view[13] - 570.96) < 0.1 &&
        std::fabs(c.inv_view[14] + 2629.82) < 0.1);
  // Synthetic cameras: 4:3 stock (90 x 67.5), 16:9 and 21:9 Hor+ (D79), scaled viewports (2.4x) and an offset
  // viewport; world -> screen -> world and screen -> world -> screen within 1e-3 (px and world units).
  struct Case { double w, h, x0, y0, fx, fy; };
  const Case cases[] = {{800, 600, 0, 0, pj::rad(90), pj::rad(67.5)},
                        {1067, 600, 0, 0, pj::hor_plus_fov_x(pj::rad(67.5), 1067, 600), pj::rad(67.5)},
                        {1400, 600, 0, 0, pj::hor_plus_fov_x(pj::rad(67.5), 1400, 600), pj::rad(67.5)},
                        {2560, 1440, 0, 0, pj::hor_plus_fov_x(pj::rad(67.5), 2560, 1440), pj::rad(67.5)},
                        {400, 300, 133, 50, pj::rad(105), pj::rad(80)}};
  double worst_px = 0, worst_w = 0;
  int n = 0;
  for (const Case& k : cases) {
    for (int a = 0; a < 6; ++a) {
      const double pos[3] = {1000.0 * a - 2500, 200.0 + 50 * a, -3000.0 + 700 * a};
      float v[16], p[16];
      lt_camera(0.9 * a - 2.0, 0.15 * (a - 3), pos, k.fx, k.fy, v, p);
      rp::Camera cam = rp::make(v, p, k.x0, k.y0, k.w, k.h);
      CHECK(cam.ok);
      for (int i = 0; i < 25; ++i) {
        const double sx = k.x0 + k.w * (0.02 + 0.96 * (i % 5) / 4.0), sy = k.y0 + k.h * (0.02 + 0.96 * (i / 5) / 4.0);
        const double rhw = 1.0 / (10.0 + 300.0 * i);
        double w[3], x, y, z, r;
        rp::to_world(cam, sx, sy, rhw, w);
        CHECK(rp::to_screen(cam, w, &x, &y, &z, &r));
        worst_px = (std::max)(worst_px, (std::max)(std::fabs(x - sx), std::fabs(y - sy)));
        double w2[3];
        rp::to_world(cam, x, y, r, w2);
        for (int m = 0; m < 3; ++m) worst_w = (std::max)(worst_w, std::fabs(w2[m] - w[m]));
        ++n;
      }
    }
  }
  CHECK(n == 750 && worst_px < 1e-3 && worst_w < 1e-3);
  // A non-perspective PROJ (w not from z) or a singular VIEW is refused.
  float ortho[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  CHECK(!rp::make(view, ortho, 0, 0, 800, 600).ok);
  float flat[16] = {};
  flat[15] = 1;
  CHECK(!rp::make(flat, proj, 0, 0, 800, 600).ok);
}

// Byte-stored object color with a step fade (F5.2b): the engine stores chop(v * 255) and reads byte * (1/255
// as a float); a pickup fades in by alpha += dt * 0.5 per update until >= 1.0 (docs/research/main_loop_timing.md).
void test_color_carry() {
  namespace cc = core::color_carry;
  CHECK(cc::to_byte(1.0f) == 255 && cc::to_byte(0.0f) == 0 && cc::to_byte(0.5f) == 127 && cc::to_byte(38 / 255.0f) == 38);
  const float inv255 = 1.0f / 255.0f;
  // Returns the updates the fade-in needed (0 = never finished in 3000 updates).
  auto fade = [&](float dt, bool carry, uint8_t start) {
    cc::Table t;
    uint8_t b[4] = {255, 255, 255, start};
    for (int u = 1; u <= 3000; ++u) {
      float c[4];
      for (int k = 0; k < 4; ++k) c[k] = static_cast<float>(b[k]) * inv255;
      if (carry) t.on_get(0x1234, b, c);
      c[3] = c[3] + dt * 0.5f;
      const bool done = c[3] >= 1.0f;
      if (done) c[3] = 1.0f;
      for (int k = 0; k < 4; ++k) b[k] = cc::to_byte(c[k]);
      if (carry) t.on_set(0x1234, c, b);
      if (done) return u;
    }
    return 0;
  };
  // Stock steps (>= 10 ms): done; 180 fps (5.56 ms) and 1 ms steps: stuck without the carry.
  CHECK(fade(0.0167f, false, 4) > 0 && fade(0.01f, false, 4) > 0);
  CHECK(fade(0.00556f, false, 39) == 0 && fade(0.001f, false, 39) == 0);
  // With the carry: the same game time as exact math (2 s of fade from 0): 0.00556 s -> ~353 updates.
  const int u180 = fade(0.00556f, true, 0), u1 = fade(0.001f, true, 0);
  CHECK(u180 >= 352 && u180 <= 362 && u1 >= 1995 && u1 <= 2005);
  // A whole-byte write erases the entry; another writer's byte change drops the carried fraction.
  cc::Table t;
  const float half[4] = {1, 1, 1, 0.1003f};
  uint8_t stored[4] = {255, 255, 255, cc::to_byte(0.1003f)};
  t.on_set(7, half, stored);
  CHECK(t.size() == 1);
  float out[4] = {1, 1, 1, stored[3] * inv255};
  CHECK(t.on_get(7, stored, out) == 4 && out[3] == 0.1003f);
  uint8_t other[4] = {255, 255, 255, 200};
  float out2[4] = {1, 1, 1, 200 * inv255};
  CHECK(t.on_get(7, other, out2) == 3 && out2[3] == 200 * inv255);
  const float whole[4] = {1, 1, 1, 0};
  const uint8_t wb[4] = {255, 255, 255, 0};
  t.on_set(7, whole, wb);
  CHECK(t.size() == 0 && t.on_get(7, wb, out) == 0);
  // Size cap: the table starts over instead of growing.
  cc::Table capped(2);
  capped.on_set(1, half, stored), capped.on_set(2, half, stored), capped.on_set(3, half, stored);
  CHECK(capped.size() == 1);
}

void test_fit_map() {
  namespace fm = core::fit_map;
  // 2.4f is 2.4000001: 800 * 2.4f = 1920.00008, so the reference offset truncates to 319, not 320.
  const fm::Fit w = fm::fit(2560, 1440, 800, 600);
  CHECK(w.sx == 2.4f && w.sy == 2.4f && w.ox == 319 && w.oy == 0);
  const LPARAM g = fm::map_lparam(w, MAKELPARAM(590, 710));
  CHECK(LOWORD(g) == 112 && HIWORD(g) == 295);
  CHECK(fm::map_lparam(w, MAKELPARAM(319, 0)) == MAKELPARAM(0, 0));
  const LPARAM br = fm::map_lparam(w, MAKELPARAM(2238, 1439));
  CHECK(LOWORD(br) == 799 && HIWORD(br) == 599);
  const RECT c = fm::clip_rect(w);
  CHECK(c.left == 319 && c.top == 0 && c.right == 2239 && c.bottom == 1440);
  // Left of the image: the unsigned difference gives a huge x (reference quirk; the clip keeps it away).
  CHECK(fm::to_game(100, 319, 2.4f) == static_cast<int32_t>(static_cast<uint32_t>((4294967296.0 - 219) / 2.4f)));
  // SetCursorPos keeps the reference's division (not the inverse): (1280 - 319) / 2.4f, 720 / 2.4f.
  const POINT s = fm::set_cursor_target(w, POINT{1280, 720}, POINT{0, 0});
  CHECK(s.x == 400 && s.y == 299);
  // The parked cursor of mouse look (screen center) as the stock 4:3 game sees it: the first party frame (F4.2).
  const POINT pk = fm::stock_parked_point(2560, 1440, 800, 600, POINT{1280, 720}, POINT{0, 0});
  CHECK(pk.x == 33 && pk.y == 124);  // 720 / 2.4f = 299.99 -> 299 -> 124
  // Taller output (5:4): bars top and bottom, 1.6f -> offset 31.
  const fm::Fit t = fm::fit(1280, 1024, 800, 600);
  CHECK(t.sx == 1.6f && t.sy == 1.6f && t.ox == 0 && t.oy == 31);
  CHECK(fm::map_lparam(t, MAKELPARAM(640, 512)) == MAKELPARAM(399, 300));
  const RECT tc = fm::clip_rect(t);
  CHECK(tc.left == 0 && tc.top == 31 && tc.right == 1280 && tc.bottom == 991);
  // Same aspect: no offset; 1:1 is the identity.
  const fm::Fit e = fm::fit(1600, 1200, 800, 600);
  CHECK(e.sx == 2.0f && e.sy == 2.0f && e.ox == 0 && e.oy == 0);
  const fm::Fit one = fm::fit(800, 600, 800, 600);
  CHECK(fm::map_lparam(one, MAKELPARAM(123, 456)) == MAKELPARAM(123, 456));
  // 16:10 and 1366x768.
  const fm::Fit x = fm::fit(1920, 1200, 800, 600);
  CHECK(x.sx == 2.0f && x.ox == 160 && x.oy == 0);
  const fm::Fit h = fm::fit(1366, 768, 800, 600);
  CHECK(h.sx == 1.28f && h.ox == 171 && h.oy == 0 && fm::clip_rect(h).right == 1195);
}

// HUD edge groups (F4.2, D88): stock rects of the HUD (hud_ui.md) and the 16:9 / 21:9 offsets.
void test_hud_edges() {
  namespace he = core::hud_edges;
  using G = he::Group;
  CHECK(he::classify(9, 126) == G::left);     // party frame
  // Nested controls (F4.2b): the Wizard Eye radar panel has no rect, its frame (662,8 134x149) decides by itself.
  CHECK(!he::placed(0, 0) && he::placed(134, 149) && !he::placed(10, 0));
  CHECK(he::child_decides(0) && !he::child_decides(1));
  CHECK(he::classify(662, 134) == G::right);  // Wizard Eye frame (CompassRadarBG)
  CHECK(he::classify(700, 5) == G::right);    // a radar dot
  CHECK(he::classify(47, 60) == G::left);     // portrait
  CHECK(he::classify(56, 110) == G::left);    // gold text
  CHECK(he::classify(662, 134) == G::right);  // compass / Wizard Eye
  CHECK(he::classify(700, 48) == G::right);   // turn icons (combat light)
  CHECK(he::classify(703, 60) == G::right);   // NPC portrait
  CHECK(he::classify(384, 32) == G::center);  // crosshair
  CHECK(he::classify(706, 450) == G::right);  // compass direction strip (clipped)
  CHECK(he::classify(0, 800) == G::center);   // a panel over the whole canvas
  CHECK(he::classify(5, 0) == G::center);
  // 16:9 at 600 lines: 1067 wide, dx 133. Portrait shown at screen 47 (left), compass at 662 + 266.
  const int dx = 133;
  CHECK(47 + dx + he::blit_extra(G::left, dx) == 47);
  CHECK(662 + dx + he::blit_extra(G::right, dx) == 928 && 928 + 134 == 1067 - 5);
  CHECK(he::blit_extra(G::center, dx) == 0);
  // Mouse at screen x 50 (canvas -83): the left group sees 50 (inside its portrait 47..107).
  CHECK(he::point_for(G::left, 50 - dx, dx) == 50);
  // Mouse in the left column's old place (screen 200, canvas 67): the left group sees 200 (no hit: column ends 135).
  CHECK(he::point_for(G::left, 200 - dx, dx) == 200);
  // Mouse on the compass shown at screen 1000 (canvas 867): the right group sees 734 (stock 662..796).
  CHECK(he::point_for(G::right, 1000 - dx, dx) == 734);
  CHECK(he::point_for(G::center, 400, dx) == 400);
  // 21:9 (2560x1080 -> 1422x600): dx 311; right edge kept: 796 + 622 = 1418 = 1422 - 4.
  CHECK(796 + 311 + he::blit_extra(G::right, 311) == 1418);
}

// thread_sample: a thread blocked in a known function shows a return address inside it.
HANDLE g_block_event = nullptr;
__declspec(noinline) DWORD WINAPI sample_blocker(void*) {
  WaitForSingleObject(g_block_event, INFINITE);
  return 7;
}
void test_thread_sample() {
  g_block_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE t = CreateThread(nullptr, 0, &sample_blocker, nullptr, 0, nullptr);
  Sleep(100);
  core::thread_sample::Sample s;
  const bool ok = core::thread_sample::take(t, 64 * 1024, &s);
  const uintptr_t lo = reinterpret_cast<uintptr_t>(&sample_blocker);
  bool found = false;
  for (int i = 0; i < s.count; ++i) found |= s.returns[i] > lo && s.returns[i] < lo + 0x40;
  CHECK(ok && s.eip != 0);
  CHECK(found);
  SetEvent(g_block_event);
  WaitForSingleObject(t, 5000);
  DWORD code = 0;
  GetExitCodeThread(t, &code);
  CHECK(code == 7);  // resumed and finished normally
  CloseHandle(t);
  CloseHandle(g_block_event);
}

// Frame-pointer-free chain: outer -> middle (call) -> scan; the scan must find the return addresses into
// middle and outer inside this image.
uintptr_t g_scan_found[4];
int g_scan_n = 0;
__declspec(noinline) void scan_here() {
  HMODULE self = GetModuleHandleW(nullptr);
  const uintptr_t lo = reinterpret_cast<uintptr_t>(self), hi = lo + core::pe::image_size(self);
  g_scan_n = core::stack_scan::find_returns(_AddressOfReturnAddress(), 4096, lo, hi, nullptr, g_scan_found, 4);
}
__declspec(noinline) int scan_middle(int x) {
  scan_here();
  return x + 1;
}

void test_stack_scan() {
  const uint8_t call_rel[] = {0x90, 0xe8, 1, 2, 3, 4, 0x90};
  const uint8_t call_ind[] = {0x90, 0xff, 0x50, 0x0c, 0x90};
  const uint8_t not_call[] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
  const uintptr_t r = reinterpret_cast<uintptr_t>(call_rel), i = reinterpret_cast<uintptr_t>(call_ind);
  CHECK(core::stack_scan::after_call(r + 6, r));
  CHECK(core::stack_scan::after_call(i + 4, i));
  CHECK(!core::stack_scan::after_call(reinterpret_cast<uintptr_t>(not_call) + 6, reinterpret_cast<uintptr_t>(not_call)));
  CHECK(scan_middle(1) == 2);
  CHECK(g_scan_n >= 2);  // return into scan_middle (after the call to scan_here) and into this function
  bool into_middle = false;
  for (int k = 0; k < g_scan_n; ++k) {
    const uintptr_t a = g_scan_found[k];
    into_middle |= a > reinterpret_cast<uintptr_t>(&scan_middle) && a < reinterpret_cast<uintptr_t>(&scan_middle) + 64;
  }
  CHECK(into_middle);
}

// d3d7 meter on the system DirectDraw with the software RGB device (no GPU, no window): every call made
// here must be counted with its values, and the wrapped methods must still return their results.
void test_d3d7_meter() {
  core::log::shutdown();
  core::log::init((g_dir + L"\\d3d7.log").c_str());
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  HMODULE ddraw = LoadLibraryW((std::wstring(sys) + L"\\ddraw.dll").c_str());
  CHECK(ddraw != nullptr);
  if (!ddraw) return;
  using CreateEx = HRESULT(WINAPI*)(GUID*, LPVOID*, REFIID, IUnknown*);
  auto create = reinterpret_cast<CreateEx>(GetProcAddress(ddraw, "DirectDrawCreateEx"));
  IDirectDraw7* dd = nullptr;
  CHECK(create && SUCCEEDED(create(nullptr, reinterpret_cast<void**>(&dd), IID_IDirectDraw7, nullptr)));
  if (!dd) return;
  core::d3d7_meter::wrap_directdraw7(dd);
  CHECK(core::com_meter::iface_of(dd) != nullptr);
  CHECK(SUCCEEDED(dd->SetCooperativeLevel(nullptr, DDSCL_NORMAL)));

  DDSURFACEDESC2 sd{};
  sd.dwSize = sizeof(sd);
  sd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  sd.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY | DDSCAPS_3DDEVICE;
  sd.dwWidth = 64;
  sd.dwHeight = 32;
  sd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
  sd.ddpfPixelFormat.dwFlags = DDPF_RGB;
  sd.ddpfPixelFormat.dwRGBBitCount = 16;
  sd.ddpfPixelFormat.dwRBitMask = 0xf800;
  sd.ddpfPixelFormat.dwGBitMask = 0x07e0;
  sd.ddpfPixelFormat.dwBBitMask = 0x001f;
  IDirectDrawSurface7* rt = nullptr;
  CHECK(SUCCEEDED(dd->CreateSurface(&sd, &rt, nullptr)) && rt);
  if (!rt) return;
  DDSURFACEDESC2 ld{};
  ld.dwSize = sizeof(ld);
  CHECK(SUCCEEDED(rt->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr)) && ld.lpSurface && ld.dwWidth == 64);
  CHECK(SUCCEEDED(rt->Unlock(nullptr)));

  IDirect3D7* d3d = nullptr;
  CHECK(SUCCEEDED(dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d))) && d3d);
  IDirect3DDevice7* dev = nullptr;
  if (d3d) CHECK(SUCCEEDED(d3d->CreateDevice(IID_IDirect3DRGBDevice, rt, &dev)) && dev);
  if (dev) {
    CHECK(SUCCEEDED(dev->SetRenderState(D3DRENDERSTATE_ZENABLE, 0)));
    CHECK(SUCCEEDED(dev->SetRenderState(D3DRENDERSTATE_ZENABLE, 0)));
    CHECK(SUCCEEDED(dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, 1)));
    CHECK(SUCCEEDED(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE)));
    DWORD v = 0;
    CHECK(SUCCEEDED(dev->GetRenderState(D3DRENDERSTATE_FOGENABLE, &v)) && v == 1);
    struct V { float x, y, z, rhw; DWORD c; } tri[3] = {{0, 0, 0, 1, 0xffffffff}, {60, 0, 0, 1, 0xffffffff},
                                                          {0, 30, 0, 1, 0xffffffff}};
    CHECK(SUCCEEDED(dev->BeginScene()));
    CHECK(SUCCEEDED(dev->DrawPrimitive(D3DPT_TRIANGLELIST, D3DFVF_XYZRHW | D3DFVF_DIFFUSE, tri, 3, 0)));
    CHECK(SUCCEEDED(dev->EndScene()));
    const core::d3d7_meter::Counts c = core::d3d7_meter::counts();
    CHECK(c.frames == 1 && c.draws == 1 && c.surfaces == 1);
    CHECK(c.methods >= 10);
    dev->Release();
  }
  if (d3d) d3d->Release();
  core::d3d7_meter::report("d3d7 test totals");
  rt->Release();
  dd->Release();
  core::log::shutdown();
  const std::string log = read_file(g_dir + L"\\d3d7.log");
  auto has = [&](const char* t) {
    const bool ok = log.find(t) != std::string::npos;
    if (!ok) std::printf("  missing in d3d7.log: %s\n", t);
    return ok;
  };
  CHECK(has("com_meter IDirectDraw7 table at"));
  CHECK(has("d3d7 SetCooperativeLevel(hwnd 00000000, flags 00000008) -> 00000000"));
  CHECK(has("d3d7 first call IDirectDraw7::CreateSurface from core_tests.exe"));
  CHECK(has("d3d7 surface kind 1: caps "));
  CHECK(has("d3d7 first call IDirectDrawSurface7::Lock from core_tests.exe"));
  CHECK(has("d3d7 lock kind 1 flags 00000021 rect 0: 1"));
  CHECK(has("d3d7 CreateDevice(guid "));
  CHECK(has("d3d7 first call IDirect3DDevice7::DrawPrimitive from core_tests.exe"));
  CHECK(has("d3d7 method IDirect3DDevice7::SetRenderState: 3 calls"));
  CHECK(has("d3d7 method IDirect3DDevice7::GetRenderState: 1 calls"));
  CHECK(has("d3d7 renderstate 7: 2 calls, values 0\r\n"));
  CHECK(has("d3d7 renderstate 28: 1 calls, values 1\r\n"));
  CHECK(has("d3d7 stagestate 0/1: 1 calls, values 4\r\n"));
  CHECK(has("d3d7 draw slot 25 type 4 fvf 00000044: 1 (sum 3)"));
  CHECK(has("d3d7 qi from 1 iid f5049e77-4861-11d2: 1"));
  CHECK(has("d3d7 test totals: "));
  core::com_meter::reset_for_test();
  core::d3d7_meter::reset_for_test();
  core::log::init((g_dir + L"\\after_d3d7.log").c_str());
}

void test_frame_window() {
  namespace fw = core::frame_window;
  static fw::Window w;
  CHECK(fw::summary(w, 0.0, 1000.0).frames == 0);
  // 2 s of even 60 fps frames, then one 50 ms hitch: the 1 s window sees ~60 intervals and the hitch.
  double t = 0.0;
  for (int i = 0; i < 120; ++i) fw::add(w, t += 1000.0 / 60.0);
  fw::Summary s = fw::summary(w, t, 1000.0);
  CHECK(s.frames == 59 || s.frames == 60);
  CHECK(s.fps > 59.9 && s.fps < 60.1 && s.max_ms < 16.7 && s.p99_ms < 16.7);
  fw::add(w, t += 50.0);
  s = fw::summary(w, t, 1000.0);
  CHECK(s.max_ms > 49.9 && s.max_ms < 50.1);
  CHECK(s.p99_ms > 16.6);
  // More frames than the ring holds: the oldest are dropped, the summary still works.
  for (int i = 0; i < 3000; ++i) fw::add(w, t += 5.0);
  s = fw::summary(w, t, 100000.0);
  CHECK(s.frames == fw::Window::kCap - 1 && s.fps > 199.9 && s.fps < 200.1);
}

// REZ archive + PCX (F4.3 side art source): a small archive written here in the RezMgr v1 layout (tools/rez.py
// write_rez), two folders deep, plus a 1-plane RLE PCX with palette and a 3-plane raw PCX.
std::vector<uint8_t> make_pcx(int w, int h, int planes, bool rle) {
  std::vector<uint8_t> d(128, 0);
  d[0] = 0x0a, d[1] = 5, d[2] = rle ? 1 : 0, d[3] = 8;
  const uint16_t x1 = static_cast<uint16_t>(w - 1), y1 = static_cast<uint16_t>(h - 1), bpl = static_cast<uint16_t>(w + (w & 1));
  std::memcpy(&d[8], &x1, 2);
  std::memcpy(&d[10], &y1, 2);
  d[65] = static_cast<uint8_t>(planes);
  std::memcpy(&d[66], &bpl, 2);
  for (int y = 0; y < h; ++y)
    for (int p = 0; p < planes; ++p)
      for (int x = 0; x < bpl; ++x) {
        const uint8_t v = static_cast<uint8_t>(planes == 1 ? (x < w ? (x + y) & 3 : 0) : (x * 10 + y + p * 100));
        if (rle && (v >= 0xc0 || x == 0)) {  // a run of 1 (and a run for values that need one)
          d.push_back(0xc1);
        }
        d.push_back(v);
      }
  if (planes == 1) {
    d.push_back(0x0c);
    for (int i = 0; i < 256; ++i) d.push_back(static_cast<uint8_t>(i * 40)), d.push_back(7), d.push_back(static_cast<uint8_t>(255 - i));
  }
  return d;
}

// EmulateHeap switch (docs/research/emulate_heap.md): without the shim (this process) nothing is touched; the export
// reader finds what GetProcAddress finds, forwarders included (kernel32 -> kernelbase / ntdll).
void test_heap_shim() {
  HMODULE k32 = GetModuleHandleW(L"kernel32.dll"), nt = GetModuleHandleW(L"ntdll.dll");
  for (const char* f : {"GetProcessHeap", "HeapCreate", "LocalAlloc", "GlobalAlloc", "HeapFree"})
    CHECK(core::heap_shim::real_export(k32, f) == reinterpret_cast<void*>(GetProcAddress(k32, f)));
  CHECK(core::heap_shim::real_export(nt, "RtlAllocateHeap") == reinterpret_cast<void*>(GetProcAddress(nt, "RtlAllocateHeap")));
  CHECK(core::heap_shim::real_export(k32, "NoSuchExport") == nullptr);
  for (auto mode : {core::heap_shim::Mode::by_caller, core::heap_shim::Mode::all_real}) {
    const core::heap_shim::Result r = core::heap_shim::route_alloc_side(mode);
    CHECK(!r.shim_loaded && r.redirected == 0 && r.refused == 0);
  }
  CHECK(!core::heap_shim::import_points_into_shim(GetModuleHandleW(nullptr), "GetProcessHeap"));

  // D219 rule: outside the Windows folder and not ours = game.
  using core::heap_shim::game_module_path;
  CHECK(game_module_path(L"C:\\Games\\MM9\\data\\cshell.dll", L"C:\\Windows", false));
  CHECK(!game_module_path(L"c:\\windows\\SysWOW64\\d3d11.dll", L"C:\\Windows", false));
  CHECK(!game_module_path(L"C:\\Windows\\System32\\DriverStore\\nv\\nvwgf2um.dll", L"C:\\Windows", false));
  CHECK(game_module_path(L"C:\\WindowsGames\\x.dll", L"C:\\Windows", false));  // prefix only at a folder boundary
  CHECK(!game_module_path(L"C:\\Games\\MM9\\dinput.dll", L"C:\\Windows", true));
  // Verdicts by return address: kernel32 real; this test exe is "ours" (heap_shim lives in it) -> real.
  CHECK(!core::heap_shim::game_caller(reinterpret_cast<const void*>(GetProcAddress(k32, "Sleep"))));
  CHECK(!core::heap_shim::game_caller(reinterpret_cast<const void*>(&test_heap_shim)));
  CHECK(core::heap_shim::counts().ranges >= 2);

  // Take over a hook-shaped function: hot-patch prologue, returns arg + 1 ("shim"); real returns arg + 100.
  static const uint8_t kHook[] = {0x8b, 0xff,              // mov edi,edi
                                  0x55, 0x8b, 0xec,        // push ebp; mov ebp,esp
                                  0x8b, 0x45, 0x08,        // mov eax,[ebp+8]
                                  0x40,                    // inc eax
                                  0x5d, 0xc2, 0x04, 0x00}; // pop ebp; ret 4
  static const uint8_t kReal[] = {0x8b, 0x44, 0x24, 0x04,  // mov eax,[esp+4]
                                  0x83, 0xc0, 0x64,        // add eax,100
                                  0xc2, 0x04, 0x00};       // ret 4
  auto* code = static_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  CHECK(code != nullptr);
  if (!code) return;
  std::memcpy(code, kHook, sizeof kHook);
  std::memcpy(code + 64, kReal, sizeof kReal);
  using HookFn = void*(WINAPI*)(DWORD);
  auto hook = reinterpret_cast<HookFn>(code);
  CHECK(reinterpret_cast<uintptr_t>(hook(5)) == 6);
  CHECK(core::heap_shim::route_test_function(code, code + 64));
  CHECK(code[0] == 0xe9);
  CHECK(reinterpret_cast<uintptr_t>(hook(5)) == 105);  // caller = this exe (ours): real
  core::heap_shim::force_route_for_test(1);
  CHECK(reinterpret_cast<uintptr_t>(hook(5)) == 6);  // game caller: the original body through the trampoline
  core::heap_shim::force_route_for_test(0);
  CHECK(reinterpret_cast<uintptr_t>(hook(7)) == 107);
  core::heap_shim::force_route_for_test(-1);
  const uint8_t bad[] = {0x55, 0x8b, 0xec, 0x90, 0x90};
  std::memcpy(code + 128, bad, sizeof bad);
  CHECK(!core::heap_shim::route_test_function(code + 128, code + 64));
  VirtualFree(code, 0, MEM_RELEASE);
}

// fast_clock (F5.5b): counter ticks converted against QPC; a 30 ms sleep reads as 30 ms (sleep may overshoot).
void test_fast_clock() {
  const double rate = core::fast_clock::ticks_per_ms();
  CHECK(rate > 100000.0);  // any current CPU counts well over 100 MHz
  const uint64_t a = core::fast_clock::now();
  LARGE_INTEGER q0, q1, f;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&q0);
  Sleep(30);
  const uint64_t b = core::fast_clock::now();
  QueryPerformanceCounter(&q1);
  const double ms = core::fast_clock::ms(b - a), qms = double(q1.QuadPart - q0.QuadPart) * 1000.0 / double(f.QuadPart);
  CHECK(ms > 25.0 && ms < 200.0);
  CHECK(ms > qms * 0.95 && ms < qms * 1.05);
  CHECK(b > a);
}

void test_rez() {
  auto put = [](std::vector<uint8_t>& o, uint32_t v) { o.insert(o.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); };
  auto str = [](std::vector<uint8_t>& o, const char* s) { o.insert(o.end(), s, s + std::strlen(s) + 1); };
  const std::vector<uint8_t> img = make_pcx(5, 3, 1, true), rgb = make_pcx(4, 2, 3, false);
  std::vector<uint8_t> out(2 + 60 + 2 + 60 + 2 + 1 + 41, 0);
  auto res = [&](std::vector<uint8_t>& blk, const char* name, const char* ext_rev, const std::vector<uint8_t>& data) {
    const uint32_t pos = static_cast<uint32_t>(out.size());
    out.insert(out.end(), data.begin(), data.end());
    put(blk, 0), put(blk, pos), put(blk, static_cast<uint32_t>(data.size())), put(blk, 0);
    put(blk, 7);
    blk.insert(blk.end(), ext_rev, ext_rev + 4);
    put(blk, 1);  // one key
    str(blk, name), str(blk, "");
    put(blk, 99);
  };
  std::vector<uint8_t> inner;  // ART/SCREENS/: NOTE.PCX, RGB.PCX
  res(inner, "NOTE", "XCP\0", img);
  res(inner, "RGB", "XCP\0", rgb);
  const uint32_t inner_pos = static_cast<uint32_t>(out.size());
  out.insert(out.end(), inner.begin(), inner.end());
  std::vector<uint8_t> art;  // ART/: OTHER.TXT, SCREENS/
  res(art, "OTHER", "TXT\0", std::vector<uint8_t>{'h', 'i'});
  put(art, 1), put(art, inner_pos), put(art, static_cast<uint32_t>(inner.size())), put(art, 0), str(art, "SCREENS");
  const uint32_t art_pos = static_cast<uint32_t>(out.size());
  out.insert(out.end(), art.begin(), art.end());
  std::vector<uint8_t> root;
  put(root, 1), put(root, art_pos), put(root, static_cast<uint32_t>(art.size())), put(root, 0), str(root, "ART");
  const uint32_t root_pos = static_cast<uint32_t>(out.size());
  out.insert(out.end(), root.begin(), root.end());
  const char* t0 = "RezMgr Version 1 Copyright (C) 1995 MONOLITH INC.";
  out[0] = '\r', out[1] = '\n';
  std::memset(&out[2], ' ', 60);
  std::memcpy(&out[2], t0, std::strlen(t0));
  out[62] = '\r', out[63] = '\n', out[126] = 0x1a;
  const uint32_t hv[3] = {1, root_pos, static_cast<uint32_t>(root.size())};
  std::memcpy(&out[127], hv, sizeof(hv));
  const std::wstring path = g_dir + L"\\test.rez";
  FILE* f = _wfopen(path.c_str(), L"wb");
  CHECK(f != nullptr);
  if (!f) return;
  std::fwrite(out.data(), 1, out.size(), f);
  std::fclose(f);

  std::vector<uint8_t> got;
  std::string err;
  CHECK(core::rez::read(path.c_str(), "art\\screens\\note.pcx", &got, &err) && got == img);
  CHECK(core::rez::read(path.c_str(), "ART/OTHER.TXT", &got) && got.size() == 2 && got[0] == 'h');
  CHECK(!core::rez::read(path.c_str(), "ART/SCREENS/MISSING.PCX", &got, &err) && err == "resource not found");
  const std::wstring junk = g_dir + L"\\junk.rez";
  if (FILE* j = _wfopen(junk.c_str(), L"wb")) {
    const std::string x(300, 'x');
    std::fwrite(x.data(), 1, x.size(), j);
    std::fclose(j);
  }
  CHECK(!core::rez::read(junk.c_str(), "X", &got, &err) && err == "not a RezMgr archive");
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  CHECK(core::rez::read(path.c_str(), "ART/SCREENS/NOTE.PCX", &got) &&
        core::rez::decode_pcx(got.data(), got.size(), &px, &w, &h) && w == 5 && h == 3);
  // pixel (x, y) = palette index (x + y) & 3 -> (i * 40, 7, 255 - i)
  CHECK(px.size() == 15 && px[0] == 0xff0007ffu && px[1 * 5 + 2] == 0xff7807fcu);
  CHECK(core::rez::decode_pcx(rgb.data(), rgb.size(), &px, &w, &h) && w == 4 && h == 2);
  // planes R, G, B = x * 10 + y + p * 100
  CHECK(px[1 * 4 + 3] == (0xff000000u | (31u << 16) | (131u << 8) | 231u));
  CHECK(!core::rez::decode_pcx(img.data(), 100, &px, &w, &h));
  std::vector<uint8_t> cut(img.begin(), img.end() - 800);  // palette gone
  CHECK(!core::rez::decode_pcx(cut.data(), cut.size(), &px, &w, &h));
}

void test_sound_track() {
  core::sound_track::Tracker t(10000.0, 2000.0, 3);
  std::vector<core::sound_track::Gone> gone, longs;
  CHECK(t.start(1, "hit.wav", false, 0.0, 0x10) == 0);
  CHECK(t.start(2, "loop.wav", true, 0.0, 0x20) == 0);
  CHECK(t.start(3, "hit.wav", false, 500.0, 0x10) == 0);
  CHECK(t.start(4, "hit.wav", false, 900.0, 0x10) == 3);   // third start inside 2 s: burst
  CHECK(t.start(5, "hit.wav", false, 1000.0, 0x10) == 0);  // reported once per window
  CHECK(t.start(6, "hit.wav", false, 9000.0, 0x10) == 0);  // window moved on
  // instance 1 ended by itself (missing from the game's list), 2 still alive but not long yet
  t.scan({2, 3, 4, 5, 6}, 5000.0, &gone, &longs);
  CHECK(gone.size() == 1 && gone[0].live.id == 1 && gone[0].age_ms == 5000.0);
  CHECK(longs.empty());
  gone.clear();
  t.scan({2, 3, 4, 5, 6}, 10000.0, &gone, &longs);
  CHECK(longs.size() == 1 && longs[0].live.name == "loop.wav" && longs[0].live.caller == 0x20);
  longs.clear();
  t.scan({2, 3, 4, 5, 6}, 20000.0, &gone, &longs);
  CHECK(longs.empty());  // a long loop is reported once
  core::sound_track::Gone g;
  CHECK(t.stop(2, 21000.0, true, &g) && g.age_ms == 21000.0 && g.live.loop);
  CHECK(!t.stop(2, 21000.0, true, &g));
  CHECK(t.stop(3, 21000.0, false, nullptr) && t.live().count(3) == 1);  // end of loop keeps it until gone
  const auto& tot = t.totals();
  CHECK(tot.at("hit.wav").starts == 5 && tot.at("hit.wav").bursts == 1 && tot.at("hit.wav").stops == 1);
  CHECK(tot.at("loop.wav").loops == 1 && tot.at("loop.wav").long_loops == 1 && tot.at("loop.wav").stops == 1);
}

// F5.8: the doorway of save BugDoor (BOOTCAMP, portal TavernDoorPortal), camera looking along +x or -x.
static void test_seamless_strip() {
  // A horizontal ramp (2 per column) in every channel: tile copies side by side must not jump at the wrap.
  const int w = 200, h = 3, strip = 136, ov = 40;
  std::vector<uint32_t> img(static_cast<size_t>(w) * h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const uint32_t v = static_cast<uint32_t>(x < 128 ? x * 2 : 255);
      img[static_cast<size_t>(y) * w + x] = v | (v << 8) | (v << 16);
    }
  std::vector<uint32_t> t;
  int tw = 0;
  CHECK(core::seamless_strip::build(img.data(), w, h, strip, ov, 1.0f, &t, &tw));
  CHECK(tw == strip - ov && t.size() == static_cast<size_t>(tw) * h);
  int worst = 0;  // largest step between neighbor columns, the wrap (last -> first) included
  for (int x = 0; x < tw; ++x) {
    const int a = static_cast<int>(t[x] & 255), b = static_cast<int>(t[(x + 1) % tw] & 255);
    worst = std::max(worst, std::abs(a - b));
  }
  CHECK(worst <= 6);                                  // the ramp itself steps 2; an unblended wrap would jump ~190
  CHECK((t[tw - 1] & 255) == 190 && (t[tw - 1] >> 24) == 255);  // past the overlap: the strip itself, opaque
  std::vector<uint32_t> d;
  CHECK(core::seamless_strip::build(img.data(), w, h, strip, ov, 0.8f, &d, &tw));
  CHECK((d[tw - 1] & 255) == 152 && ((d[tw - 1] >> 16) & 255) == 152);  // 190 x 0.8
  CHECK(!core::seamless_strip::build(img.data(), w, h, 300, ov, 1.0f, &d, &tw));  // strip wider than the image
  CHECK(!core::seamless_strip::build(img.data(), w, h, 60, ov, 1.0f, &d, &tw));   // overlap too wide
}

// F5.6d1: dynamic light list tracker (changes per pass, new lights once, cap count).
static void test_dyn_lights() {
  core::dyn_lights::Tracker t;
  std::vector<uintptr_t> fresh;
  const uintptr_t a[] = {0x100, 0x200};
  CHECK(t.update(core::dyn_lights::game, a, 2, &fresh));  // first list differs from the empty one
  CHECK(fresh.size() == 2);
  CHECK(!t.update(core::dyn_lights::game, a, 2, &fresh));  // same list: no change, nothing new
  CHECK(fresh.empty());
  const uintptr_t b[] = {0x200, 0x100};
  CHECK(t.update(core::dyn_lights::game, b, 2, &fresh));  // order matters
  CHECK(fresh.empty());
  CHECK(t.update(core::dyn_lights::sun, a, 2, &fresh));  // passes kept apart
  CHECK(fresh.empty());                                   // seen once in any pass
  std::vector<uintptr_t> big(40);
  for (uint32_t i = 0; i < 40; ++i) big[i] = 0x1000 + i;
  t.update(core::dyn_lights::game, big.data(), 40, &fresh);
  CHECK(fresh.size() == 40);
  CHECK(t.update(core::dyn_lights::game, nullptr, 0, nullptr));
  const auto& g = t.stats(core::dyn_lights::game);
  CHECK(g.calls == 5 && g.nonempty == 4 && g.changes == 4 && g.at_cap == 1 && g.max == 40 && g.sum == 46);
  CHECK(t.distinct() == 42);
  t.reset();
  CHECK(t.distinct() == 0 && t.stats(core::dyn_lights::game).calls == 0);
}

// F5.7h2a2b: the client's color texture bind replicated (core/mirror_geo.h bind_color, d3d.ren 0x100683b7): first
// bind of a frame moves the record to the LRU tail and counts its bytes; SetTexture, alpha ref, scale, dirty reset;
// a record already bound only resets its dirty LOD.
struct BindLog {
  int tex = 0, aref = 0, lod = 0;
  uint32_t stage = 99, surf = 0, aref_v = 0, lod_surf = 0;
};
static void bl_tex(void* c, uint32_t st, uint32_t sf) { auto* l = static_cast<BindLog*>(c); ++l->tex, l->stage = st, l->surf = sf; }
static void bl_aref(void* c, uint32_t v) { auto* l = static_cast<BindLog*>(c); ++l->aref, l->aref_v = v; }
static void bl_lod(void* c, uint32_t sf) { auto* l = static_cast<BindLog*>(c); ++l->lod, l->lod_surf = sf; }

static void test_mirror_bind() {
  namespace mg = core::mirror_geo;
  auto A = [](const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); };
  alignas(4) uint8_t rec[2][0x48] = {}, shared[0x34] = {}, head[8] = {}, stats[0x50] = {};
  uint32_t bound[8] = {}, binds = 5;
  float scale[16] = {};
  uint16_t frame = 7, use = 0x1234;
  // LRU ring: head <-> rec0 <-> rec1 <-> head.
  auto node = [&](int i) { return A(rec[i] + 0x1c); };
  auto w32 = [](void* p, size_t off, uint32_t v) { std::memcpy(static_cast<uint8_t*>(p) + off, &v, 4); };
  auto r32 = [](const void* p, size_t off) { uint32_t v; std::memcpy(&v, static_cast<const uint8_t*>(p) + off, 4); return v; };
  auto w16 = [](void* p, size_t off, uint16_t v) { std::memcpy(static_cast<uint8_t*>(p) + off, &v, 2); };
  auto r16 = [](const void* p, size_t off) { uint16_t v; std::memcpy(&v, static_cast<const uint8_t*>(p) + off, 2); return v; };
  w32(head, 0, node(0)), w32(head, 4, node(1));
  w32(rec[0], 0x1c, node(1)), w32(rec[0], 0x20, A(head));
  w32(rec[1], 0x1c, A(head)), w32(rec[1], 0x20, node(0));
  const float su = 0.5f, sv = 0.25f;
  for (int i = 0; i < 2; ++i) {
    std::memcpy(rec[i] + 4, &su, 4), std::memcpy(rec[i] + 8, &sv, 4);
    w32(rec[i], 0x0c, 0x1000 + i), w32(rec[i], 0x10, 300 + i), w16(rec[i], 0x14, 6), w16(rec[i], 0x42, uint16_t(i));
  }
  w32(rec[0], 0x30, A(rec[1]));
  w16(rec[1], 0x16, 0x40), w16(rec[1], 0x44, 1);
  w32(shared, 0x0c, A(rec[0]));
  const uint32_t statp = A(stats), headp = A(head);
  BindLog log;
  mg::BindEnv e{bound, scale, &frame, &use, &headp, &statp, &binds, &log, &bl_tex, &bl_aref, &bl_lod};
  CHECK(mg::find_record(A(shared), 1) == A(rec[1]));
  CHECK(mg::find_record(A(shared), 0x101) == A(rec[1]));  // low byte of the stage
  CHECK(mg::find_record(A(shared), 2) == 0);
  // rec0 first bind of frame 7 on stage 0: moves to the tail (head <-> rec1 <-> rec0 <-> head).
  mg::bind_color(e, A(shared), A(rec[0]), 0);
  CHECK(r16(shared, 0x30) == 0x1234);
  CHECK(bound[0] == A(rec[0]) && binds == 6 && r16(rec[0], 0x14) == 7 && r32(stats, 0x48) == 300);
  CHECK(log.tex == 1 && log.stage == 0 && log.surf == 0x1000 && log.aref == 0 && log.lod == 0);
  CHECK(scale[0] == su && scale[1] == sv);
  CHECK(r32(head, 0) == node(1) && r32(head, 4) == node(0));
  CHECK(r32(rec[1], 0x1c) == node(0) && r32(rec[1], 0x20) == headp);
  CHECK(r32(rec[0], 0x1c) == headp && r32(rec[0], 0x20) == node(1));
  // rec0 again: already bound, no SetTexture, no count.
  mg::bind_color(e, A(shared), A(rec[0]), 0);
  CHECK(log.tex == 1 && binds == 6 && r32(stats, 0x48) == 300);
  // rec1 on stage 1: alpha ref, dirty LOD reset, scale pair of stage 1; second time in the frame: no LRU move.
  mg::bind_color(e, A(shared), A(rec[1]), 1);
  CHECK(log.tex == 2 && log.stage == 1 && log.surf == 0x1001 && log.aref == 1 && log.aref_v == 0x40);
  CHECK(log.lod == 1 && log.lod_surf == 0x1001 && r16(rec[1], 0x44) == 0);
  CHECK(scale[2] == su && scale[3] == sv && r32(stats, 0x48) == 601 && binds == 7);
  CHECK(r32(head, 0) == node(0) && r32(head, 4) == node(1));  // ring head <-> rec0 <-> rec1
  bound[1] = 0, w16(rec[1], 0x44, 1);
  mg::bind_color(e, A(shared), A(rec[1]), 1);
  CHECK(r32(stats, 0x48) == 601 && log.tex == 3 && log.lod == 2);  // same frame: no bytes counted again
  bound[1] = A(rec[1]), w16(rec[1], 0x44, 1);
  mg::bind_color(e, A(shared), A(rec[1]), 1);
  CHECK(log.tex == 3 && log.lod == 3 && r16(rec[1], 0x44) == 0);  // already bound: dirty reset only
}

static void test_mirror_props() {
  // F5.7h2b1 (D536-D539): mirror props meter helpers (core/mirror_props.h). Colors packed from light-call output
  // vertices and compared; world nodes W x inv(B) x (B x N) give the node itself for any B; diff and age bins.
  namespace mp = core::mirror_props;
  alignas(4) uint8_t out[3 * 0x20] = {};
  for (int i = 0; i < 3; ++i) {
    const uint32_t d = 0xff102030u + uint32_t(i), sp = 0x00000000u + uint32_t(i) * 0x10101u;
    std::memcpy(out + i * 0x20 + 0x10, &d, 4);
    std::memcpy(out + i * 0x20 + 0x14, &sp, 4);
  }
  std::vector<uint32_t> a, b;
  mp::pack_colors(out, 3, &a);
  CHECK(a.size() == 6 && a[0] == 0xff102030u && a[3] == 0x10101u && a[5] == 0x20202u);
  b = a;
  mp::ColorDiff d = mp::compare_colors(a, b);
  CHECK(d.verts == 3 && d.equal == 3 && d.max == 0 && !d.sizes_differ);
  b[3] = 0x00010601u;  // vertex 1 specular: green 1 -> 6
  b[4] = 0xff102030u;  // vertex 2 diffuse: blue 0x32 -> 0x30
  d = mp::compare_colors(a, b);
  CHECK(d.verts == 3 && d.equal == 1 && d.max == 5);
  b.pop_back();
  d = mp::compare_colors(a, b);
  CHECK(d.sizes_differ && d.verts == 0);
  // B x N with a known N: the world node is W x N.
  const float w[16] = {1, 0, 0, 100, 0, 1, 0, -20, 0, 0, 1, 5, 0, 0, 0, 1};
  const float bm[16] = {0, -1, 0, 3, 1, 0, 0, 4, 0, 0, 2, 0, 0, 0, 0, 1};
  const float n[16] = {1, 0, 0, 7, 0, 1, 0, 8, 0, 0, 1, 9, 0, 0, 0, 1};
  float bn[16], wn[16], got[16];
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      float s1 = 0, s2 = 0;
      for (int k = 0; k < 4; ++k) s1 += bm[r * 4 + k] * n[k * 4 + c], s2 += w[r * 4 + k] * n[k * 4 + c];
      bn[r * 4 + c] = s1, wn[r * 4 + c] = s2;
    }
  CHECK(mp::world_nodes(w, bm, bn, 1, got));
  CHECK(mp::max_abs_diff(got, wn, 16) < 1e-5f);
  CHECK(wn[3] == 107 && wn[7] == -12 && wn[11] == 14);
  const float sing[16] = {};
  CHECK(!mp::world_nodes(w, sing, bn, 1, got));
  const float nan = std::nanf("");
  CHECK(mp::max_abs_diff(&nan, wn, 1) != 0 && mp::diff_bin(nan) == 4);
  CHECK(mp::diff_bin(0) == 0 && mp::diff_bin(0.0005f) == 1 && mp::diff_bin(0.05f) == 2 && mp::diff_bin(0.5f) == 3 &&
        mp::diff_bin(2) == 4);
  CHECK(mp::age_bin(true, 10, 10) == 0 && mp::age_bin(true, 10, 9) == 1 && mp::age_bin(true, 10, 3) == 2 &&
        mp::age_bin(false, 10, 10) == 3 && mp::age_bin(true, 3, 10) == 3);
  mp::ObjectCheck oc;
  CHECK(!oc.usable());
  oc.any_call = true;
  CHECK(oc.usable());
  oc.colors = false;
  CHECK(!oc.usable());
}

static void test_mirror_geo() {
  // F5.7h2a: world polygon vertex build for the GPU mirror (core/mirror_geo.h). Position goes to the screen and back
  // to the same world point; u0/v0 scale; lightmap formula against hand numbers; compare() measures each field.
  namespace mg = core::mirror_geo;
  float view[16], proj[16];
  const double pos[3] = {100, 50, -200};
  lt_camera(0.4, -0.3, pos, 1.6, 1.0, view, proj);
  const core::reproject::Camera cam = core::reproject::make(view, proj, 0, 0, 1280, 720);
  CHECK(cam.ok);
  mg::Lm lm;
  const float a[3] = {1, 0, 0}, b[3] = {0, 0, 1}, o[3] = {10, 0, 20};
  for (int k = 0; k < 3; ++k) lm.a[k] = a[k], lm.b[k] = b[k], lm.o[k] = o[k];
  lm.grid = 16, lm.mul_u = 1.0f / 64, lm.mul_v = 1.0f / 64;
  const mg::Src s = {{300, 20, 250}, 0.25f, 3.5f, 0.1f, 0.2f};
  mg::Tl t;
  CHECK(mg::build(cam, s, 2.0f, 0.5f, &lm, &t));
  double w[3];
  core::reproject::to_world(cam, t.x, t.y, t.rhw, w);
  CHECK(std::fabs(w[0] - 300) < 1e-6 && std::fabs(w[1] - 20) < 1e-6 && std::fabs(w[2] - 250) < 1e-6);
  CHECK(t.x > 0 && t.x < 1280 && t.y > 0 && t.y < 720 && t.z > 0 && t.z < 1);
  CHECK(t.u0 == 0.5 && t.v0 == 1.75);
  CHECK(std::fabs(t.u1 - ((290.0 / 16 + 0.5) / 64)) < 1e-12 && std::fabs(t.v1 - ((230.0 / 16 + 0.5) / 64)) < 1e-12);
  // Behind the camera: refused.
  const mg::Src back = {{float(pos[0] - 300 * std::sin(0.4)), 50, float(pos[2] - 300 * std::cos(0.4))}, 0, 0, 0, 0};
  CHECK(!mg::build(cam, back, 1, 1, nullptr, &t));
  // compare(): the engine's own floats give zero; one pixel, a lightmap texel, rhw 1% show in their field only.
  CHECK(mg::build(cam, s, 2.0f, 0.5f, &lm, &t));
  float e[10] = {float(t.x), float(t.y), float(t.z), float(t.rhw), 0, 0, float(t.u0), float(t.v0), float(t.u1), float(t.v1)};
  mg::Err z = mg::compare(t, e);
  CHECK(z.xy < 1e-3 && z.rhw_rel < 1e-6 && z.uv == 0 && z.lm < 1e-6);
  e[0] += 1, e[3] *= 1.01f, e[8] += 1.0f / 64;
  z = mg::compare(t, e);
  CHECK(std::fabs(z.xy - 1) < 1e-3 && std::fabs(z.rhw_rel - 0.01 / 1.01) < 1e-4 && z.uv == 0 &&
        std::fabs(z.lm - 1.0 / 64) < 1e-6);
  // No lightmap axes: the corner's own lightmap u, v.
  CHECK(mg::build(cam, s, 1, 1, nullptr, &t) && t.u1 == double(0.1f) && t.v1 == double(0.2f));
  // The client's mapping is [0, size - clip]; inside() is that box with z in [0, 1].
  const float vp[4] = {0, 0, 1280, 720};
  const core::reproject::Camera cc = mg::client_camera(view, proj, vp, 0.1);
  CHECK(cc.ok && std::fabs(cc.hw - 639.95) < 1e-9 && std::fabs(cc.cx - 639.95) < 1e-9);
  CHECK(mg::inside(cc, 0, 0, 0.5) && mg::inside(cc, 1279.9, 719.9, 1) && !mg::inside(cc, 1279.95, 10, 0.5) &&
        !mg::inside(cc, -0.01, 10, 0.5) && !mg::inside(cc, 10, 10, 1.01));
  mg::Err all;
  all.add(z);
  all.add(mg::Err{});
  CHECK(all.xy == z.xy && all.lm == z.lm);
}

static void test_vis_keep() {
  using core::vis_keep::Why;
  core::vis_keep::Stamp s;
  const float p[3] = {100, 50, -20}, q[4] = {0, 0, 0, 1};
  auto at = [&](uint32_t now, const float* pos, const float* rot) { return core::vis_keep::check(s, now, 100, pos, rot); };
  CHECK(at(0, p, q) == Why::none);
  s.valid = true, s.built = 0xffffffd0u;  // the ms clock wraps 48 ms later
  std::memcpy(s.pos, p, sizeof p), std::memcpy(s.rot, q, sizeof q);
  CHECK(at(0xffffffd0u, p, q) == Why::keep);
  CHECK(at(51, p, q) == Why::keep);  // 99 ms
  CHECK(at(52, p, q) == Why::old);   // 100 ms, as the engine
  const float near_p[3] = {107, 50, -20}, far_p[3] = {108, 50, -20};
  CHECK(at(0, near_p, q) == Why::keep);
  CHECK(at(0, far_p, q) == Why::moved);
  const float neg[4] = {0, 0, 0, -1};  // the same rotation
  CHECK(at(0, p, neg) == Why::keep);
  auto turned = [](float deg, float* r) { r[0] = r[2] = 0, r[1] = std::sin(deg / 2 / 57.29578f), r[3] = std::cos(deg / 2 / 57.29578f); };
  float r1[4], r3[4];
  turned(1, r1), turned(3, r3);
  CHECK(at(0, p, r1) == Why::keep);
  CHECK(at(0, p, r3) == Why::moved);
  const float bad[3] = {NAN, 0, 0};
  CHECK(at(0, bad, q) == Why::moved);
}

static void test_occl_items() {
  using namespace core::occl_items;
  int a, b, c;
  Table t;
  for (int f = 0; f < 10; ++f) {
    t.add(&a, kProp, 0, 4), t.add(&a, kProp, 0, 2);          // two draws, always hidden
    t.add(&b, kProp, f == 9 ? 50 : 0, 1);                     // shows up after nine hidden frames
    if (f != 4) t.add(&c, kLightmapped, f == 5 ? 7 : 0, 2);  // hidden, not drawn, seen: not a pop; then hidden
    t.add_other(0, 1);
    t.end_frame();
  }
  CHECK(t.frames() == 10);
  const Totals& p = t.totals(kProp);
  CHECK(p.items == 20 && p.hidden == 19 && p.draws == 30 && p.draws_hidden == 29 && p.tris == 70 && p.tris_hidden == 69);
  CHECK(p.pop == 1 && p.pop_samples == 50 && p.pop_long == 1 && p.pop_long_samples == 50);
  CHECK(t.totals(kLightmapped).pop == 0 && t.totals(kLightmapped).hidden == 8);
  CHECK(t.totals(kOther).hidden == 10);
  std::vector<const void*> h;
  t.each_hidden(10, [&](const void* i, Kind) { h.push_back(i); });
  CHECK(h.size() == 1 && h[0] == &a);
  PtrSet none, s;
  CHECK(!none.has(&a));
  std::vector<int> many(5000);
  std::vector<const void*> even;
  for (size_t i = 0; i < many.size(); i += 2) even.push_back(&many[i]);
  even.push_back(even[0]);
  s.build(even);
  CHECK(s.size() == 2500 && !s.has(nullptr));
  int wrong = 0;
  for (size_t i = 0; i < many.size(); ++i) wrong += s.has(&many[i]) != (i % 2 == 0);
  CHECK(wrong == 0);
}

static void test_occluders() {
  using namespace core::occluders;
  // Eye at 0, looking along +z, near 7, far 10000, 45 degrees to each side, 30 up and down.
  const float h = 0.70710678f, c30 = 0.8660254f;
  const float pl[24] = {h, 0, h, 0, -h, 0, h, 0, 0, c30, 0.5f, 0, 0, -c30, 0.5f, 0, 0, 0, 1, 7, 0, 0, -1, -10000};
  const float eye[3] = {0, 0, 0}, back[3] = {0, 0, -1};
  Camera cam;
  CHECK(make_camera(pl, eye, &cam));
  CHECK(std::fabs(cam.tx - 1) < 1e-4f && std::fabs(cam.ty - 0.57735f) < 1e-4f && std::fabs(cam.near_z - 7) < 1e-4f);
  std::vector<int> keys(4096);
  size_t used = 0;
  World w;
  const auto quad = [&](float x0, float y0, float x1, float y1, float z) {
    const float v[12] = {x0, y0, z, x1, y0, z, x1, y1, z, x0, y1, z};
    CHECK(w.add(&keys[used], v, 4, back));
    ++used;
    return int(w.polys.size()) - 1;
  };
  static View view;
  const auto draw_all = [&] {
    view.begin(&w, cam);
    for (size_t i = 0; i < w.polys.size(); ++i) view.add(int(i));
    view.finish();
  };
  const auto hid = [&](float x, float y, float z, float r) {
    const float p[3] = {x, y, z};
    return view.hidden(p, r);
  };
  // One wall 100 x 100 at z 100.
  quad(-50, -50, 50, 50, 100);
  w.build();
  draw_all();
  CHECK(view.drawn == 1);
  CHECK(hid(0, 0, 200, 20) && !hid(0, 0, 110, 20) && !hid(0, 0, 50, 5) && !hid(0, 0, 5, 1));
  CHECK(!hid(95, 0, 200, 20) && !hid(300, 0, 200, 20) && hid(70, 0, 200, 20));
  // Two halves of it, the right one in two pieces (T-junction): still closed.
  w.clear();
  quad(-50, -50, 0.3f, 50, 100), quad(0.3f, -50, 50, 7.1f, 100);
  const int last = quad(0.3f, 7.1f, 50, 50, 100);
  w.build();
  draw_all();
  CHECK(hid(0, 0, 200, 20) && hid(5, 14, 200, 20));
  // One piece not drawn in this view: open again.
  view.begin(&w, cam);
  for (int i = 0; i < last; ++i) view.add(i);
  view.finish();
  CHECK(!hid(0, 0, 200, 20) && hid(-40, 0, 200, 20));
  // A slit far narrower than a pixel of the image (0.05 units at distance 100: 1 pixel is 0.78) stays open.
  w.clear();
  quad(-50, -50, 0.3f, 50, 100), quad(0.35f, -50, 50, 50, 100);
  w.build(0.01f);
  draw_all();
  CHECK(!hid(0, 0, 200, 20) && hid(-40, 0, 200, 20));
  // Drawn only above height 0 (mirror): the lower half hides nothing.
  w.clear();
  quad(-50, -50, 50, 50, 100);
  w.build();
  view.begin(&w, cam, 0.0f);
  view.add(0);
  view.finish();
  CHECK(hid(0, 45, 200, 20) && !hid(0, -45, 200, 20) && !hid(0, 0, 200, 20));
  // The same wall seen from behind hides nothing.
  w.clear();
  const float v[12] = {-50, -50, 100, 50, -50, 100, 50, 50, 100, -50, 50, 100}, away[3] = {0, 0, 1};
  CHECK(w.add(&keys[0], v, 4, away));
  w.build();
  draw_all();
  CHECK(view.drawn == 0 && !hid(0, 0, 200, 20));
  // Random walls and spheres against rays: a sphere called hidden has no point a ray from the eye reaches.
  uint32_t seed = 12345;
  const auto rnd = [&](float a, float b) {
    seed = seed * 1664525u + 1013904223u;
    return a + (b - a) * float(seed >> 8) / 16777216.0f;
  };
  int wrong = 0, called = 0, rays = 0;
  for (int round = 0; round < 60; ++round) {
    w.clear();
    std::vector<std::vector<float>> walls;
    for (int i = 0; i < 12; ++i) {
      // Tilted parallelograms, some crossing the near plane, facing the eye.
      const float o[3] = {rnd(-150, 100), rnd(-90, 50), rnd(-20, 200)};
      const float a[3] = {rnd(40, 220), rnd(-30, 30), rnd(-60, 60)}, b[3] = {rnd(-30, 30), rnd(40, 160), rnd(-60, 60)};
      std::vector<float> q;
      for (const auto& st : {std::pair<int, int>{0, 0}, {1, 0}, {1, 1}, {0, 1}})
        for (int k = 0; k < 3; ++k) q.push_back(o[k] + a[k] * st.first + b[k] * st.second);
      float nn[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
      if (dot3(nn, o) > 0)
        for (float& f : nn) f = -f;
      w.add(&keys[size_t(i)], q.data(), 4, nn);
      walls.push_back(q);
    }
    w.build();
    draw_all();
    for (int i = 0; i < 200; ++i) {
      const float c[3] = {rnd(-200, 200), rnd(-120, 120), rnd(30, 400)}, r = rnd(1, 25);
      if (!view.hidden(c, r)) continue;
      ++called;
      for (int k = 0; k < 40; ++k) {
        float d[3] = {rnd(-1, 1), rnd(-1, 1), rnd(-1, 1)};
        const float l = std::sqrt(dot3(d, d));
        if (l < 0.1f) continue;
        for (int m = 0; m < 3; ++m) d[m] = c[m] + d[m] / l * r;
        if (std::fabs(d[0]) > d[2] || std::fabs(d[1]) > 0.577f * d[2]) continue;
        ++rays;
        bool stopped = false;
        for (const auto& q : walls) {
          const float e1[3] = {q[3] - q[0], q[4] - q[1], q[5] - q[2]}, e2[3] = {q[9] - q[0], q[10] - q[1], q[11] - q[2]};
          const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
          const float t = dot3(n, q.data()) / dot3(n, d);
          if (!(t > 0 && t < 1) || t * d[2] < 7) continue;
          const float g[3] = {d[0] * t - q[0], d[1] * t - q[1], d[2] * t - q[2]};
          const float a11 = dot3(e1, e1), a12 = dot3(e1, e2), a22 = dot3(e2, e2), b1 = dot3(g, e1), b2 = dot3(g, e2);
          const float det = a11 * a22 - a12 * a12, s = (b1 * a22 - b2 * a12) / det, u = (b2 * a11 - b1 * a12) / det;
          stopped = stopped || (s >= 0 && s <= 1 && u >= 0 && u <= 1);
        }
        wrong += !stopped;
      }
    }
  }
  CHECK(called > 300 && rays > 5000 && wrong == 0);
}

static void test_wall_skip() {
  using namespace core::wall_skip;
  Need n;
  n.age = ~0u;
  CHECK(decide(n) == What::draw_new);
  // Not needed elsewhere: left out, a real draw at least every kRefresh frames.
  for (uint32_t phase = 0; phase < 8; ++phase) {
    n = Need{};
    n.phase = phase;
    uint32_t age = 1, longest = 0, draws = 0;
    for (int f = 0; f < 400; ++f) {
      n.age = age;
      const bool d = drawn(decide(n));
      longest = (std::max)(longest, age), draws += d;
      age = d ? 1 : age + 1;
    }
    CHECK(longest <= kRefresh && draws <= 400 / (kRefresh - 3) + 1);
  }
  n = Need{};
  n.age = 1, n.tile = true;
  CHECK(decide(n) == What::draw_tile);
  n.tile = false, n.mirror = true;
  CHECK(decide(n) == What::draw_moving);
  n.can_hold = true;
  CHECK(decide(n) == What::skip_held);
  n.age = kRefreshHeld;
  CHECK(decide(n) == What::draw_refresh && drawn(What::draw_refresh) && !drawn(What::skip_held));
}

static void test_portal_box() {
  using core::portal_box::Box;
  const Box door = {{10593.0f, 562.5f, -502.0f}, {0.0f, 53.5f, 64.0f}};
  auto vis = [](const Box& b, float ex, float ey, float ez, float dir) {
    // near 7, side planes at 45 degrees and top/bottom at 30 degrees through the eye, inside = n.p > d
    const float n[5][3] = {{dir, 0, 0},
                           {dir * 0.7071f, 0, 0.7071f},
                           {dir * 0.7071f, 0, -0.7071f},
                           {dir * 0.5f, 0.866f, 0},
                           {dir * 0.5f, -0.866f, 0}};
    float p[5][4];
    for (int i = 0; i < 5; ++i) {
      for (int k = 0; k < 3; ++k) p[i][k] = n[i][k];
      p[i][3] = n[i][0] * ex + n[i][1] * ey + n[i][2] * ez + (i == 0 ? 7.0f : 0.0f);
    }
    return core::portal_box::visible(b, p, 5);
  };
  const Box g = core::portal_box::grown(door, 32.0f);
  const float y = 575.96f, z = -509.74f;
  CHECK(vis(door, 10580.0f, y, z, 1.0f));    // 13 units before it: stock draws the room
  CHECK(!vis(door, 10591.95f, y, z, 1.0f));  // the bug: 1 unit before it
  CHECK(vis(g, 10591.95f, y, z, 1.0f));      // fixed
  CHECK(!vis(door, 10594.0f, y, z, -1.0f));  // the same from inside, looking out
  CHECK(vis(g, 10594.0f, y, z, -1.0f));
  CHECK(!vis(g, 10500.0f, y, z, -1.0f));     // a door well behind the camera stays out
  CHECK(!vis(g, 10580.0f, y, 400.0f, 1.0f));  // and one far to the side
}


// G1b1 (D412, D413): save/load list by file, scroll, slot for a new or overwritten save.
static void test_map_view() {
  namespace mv = core::map_view;
  auto check = [](bool ok, const char* what) {
    if (!ok) std::printf("%s:\n", what);
    CHECK(ok);
  };
  auto close = [](float a, float b, float e = 0.01f) { return std::fabs(a - b) <= e; };
  // The stock view: 1:1, left/top = party - (272, 190), clamped to the image.
  mv::View v = mv::open(545, 380, 1140, 790, 600, 400, 1);
  mv::Rect s, d;
  mv::visible(v, &s, &d);
  check(close(s.x, 600 - 272.5f) && close(s.y, 210) && close(s.w, 545) && close(d.x, 0) && close(d.h, 380),
        "map view: opens 1:1 centered on the party");
  v = mv::open(545, 380, 1140, 790, 5, 785, 1);
  mv::visible(v, &s, &d);
  check(close(s.x, 0) && close(s.y, 790 - 380), "map view: clamped at the image's edges");
  // Whole image at the smallest zoom, centered; more is refused both ways.
  v = mv::open(545, 380, 260, 718, 100, 100, 0.01f);
  mv::visible(v, &s, &d);
  check(close(v.zoom, 380.0f / 718) && close(s.w, 260) && close(s.h, 718) && close(d.x * 2 + d.w, 545) && close(d.h, 380),
        "map view: smallest zoom shows the whole image centered");
  check(close(mv::clamp_zoom(v, 9), 3) && close(mv::min_zoom(mv::open(545, 380, 300, 200, 0, 0, 1)), 1),
        "map view: zoom limits 3x and 1x for an image smaller than the window");
  // The point under the cursor stays there during the eased zoom, and it arrives.
  v = mv::open(545, 380, 1140, 790, 600, 400, 1);
  const float ix = mv::to_image_x(v, 400), iy = mv::to_image_y(v, 100);
  mv::zoom_to(v, 2, 400, 100);
  bool still = true;
  int steps = 0;
  for (; v.zoom != v.target && steps < 500; ++steps) {
    mv::step(v, 0.006f);
    still = still && close(mv::to_view_x(v, ix), 400, 0.05f) && close(mv::to_view_y(v, iy), 100, 0.05f);
  }
  check(still && v.zoom == 2 && steps > 5 && steps < 120, "map view: zoom keeps the point under the cursor still");
  const float before = mv::to_view_x(v, ix);
  mv::drag(v, 37, -12);
  check(close(mv::to_view_x(v, ix), before + 37) && close(mv::to_view_y(v, iy), 88), "map view: drag follows the hand");
  mv::drag(v, 99999, 99999);
  mv::visible(v, &s, &d);
  check(close(s.x, 0) && close(s.y, 0) && close(d.w, 545), "map view: drag stops at the edge");
  bool round = true;
  for (float z = mv::min_zoom(v); z <= 3; z += 0.1f) round = round && close(mv::zoom_of(v, mv::slider_of(v, z)), z);
  check(round && close(mv::slider_of(v, 3), 1) && close(mv::zoom_of(v, 0), mv::min_zoom(v)), "map view: slider and back");
  // Formula of cshell 0x10020713: abs(min) whatever its sign; flipped = half a turn.
  const int32_t box[4] = {-1000, 3000, 500, 1500};
  int x = 0, y = 0;
  mv::world_to_image(box, 400, 200, false, 0, 500, &x, &y);
  check(x == 100 && y == 100, "map view: world to image");
  mv::world_to_image(box, 400, 200, true, 0, 500, &x, &y);
  check(x == 300 && y == 100, "map view: world to image, flipped");
  // Art: deterministic dark sky with stars; arrow pointing up, then right.
  const std::vector<uint32_t> sky = mv::night_sky(545, 380);
  int stars = 0;
  for (uint32_t c : sky) stars += ((c >> 8) & 255) > 60;
  check(sky == mv::night_sky(545, 380) && stars > 100 && stars < 500, "map view: night sky");
  const std::vector<uint32_t> tiled = mv::tile_sky({1, 2, 3, 4}, 2, 6, 4);  // tiles: as is, mirrored, upside down, ...
  check(tiled.size() == 24 && tiled[0] == 0xff000001u && tiled[1] == 0xff000002u && tiled[2] == 0xff000002u &&
            tiled[3] == 0xff000001u && tiled[4] == 0xff000003u && tiled[6] == 0xff000003u,
        "map view: star texture tiled, each tile turned");
  std::vector<uint8_t> dtx(164 + 2 * 1 * 4, 0);
  dtx[4] = 0xfb, dtx[5] = dtx[6] = dtx[7] = 0xff, dtx[8] = 2, dtx[10] = 1, dtx[26] = 3;
  dtx[164] = 0x11, dtx[171] = 0x80;
  std::vector<uint32_t> dp;
  int dw = 0, dh = 0;
  const bool read = core::rez::decode_dtx(dtx.data(), dtx.size(), &dp, &dw, &dh);
  check(read && dw == 2 && dh == 1 && dp[0] == 0x11u && dp[1] == 0x80000000u, "rez: 32-bit DTX decoded");
  check(!core::rez::decode_dtx(dtx.data(), dtx.size() - 1, &dp, &dw, &dh), "rez: truncated DTX refused");
  auto weight = [](const std::vector<uint32_t>& a, int n, bool horizontal, bool first) {
    int sum = 0;
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i)
        if (((horizontal ? i : j) < n / 2) == first) sum += a[static_cast<size_t>(j) * n + i] >> 24;
    return sum;
  };
  const std::vector<uint32_t> up = mv::arrow(17, 0, 0x16d4ff, 0x00b2e9, 0x341806), rt = mv::arrow(17, -90, 1, 1, 1);
  check((up[17 + 8] >> 24) > 0 && (up[16 * 17 + 8] >> 24) == 0 && (up[0] >> 24) == 0 &&
            weight(up, 17, false, false) > weight(up, 17, false, true) && (rt[8 * 17 + 15] >> 24) > 0 &&
            weight(rt, 17, true, true) > weight(rt, 17, true, false),
        "map view: arrow points up, and right when turned 90 clockwise");
  check((up[8 * 17 + 7] & 0xffffff) == 0x16d4ff && (up[8 * 17 + 9] & 0xffffff) == 0x00b2e9,
        "map view: arrow light and dark halves");
}

static void test_map_flags() {
  namespace mf = core::map_fog;
  namespace fl = core::map_flags;
  auto check = [](bool ok, const char* what) {
    if (!ok) std::printf("%s:\n", what);
    CHECK(ok);
  };
  // File: a tail after the explored areas; a file without it is an old record and has no flags.
  mf::Record r, seen;
  mf::visit(r, mf::key("a", 0), 5, 5);
  const std::vector<uint8_t> old = mf::write(r);
  fl::Flags f, back;
  f.push_back({mf::key("SturmfordCity", 0), -1234.5f, 88.25f, 7, "Po\xe7\xe3o"});
  f.push_back({mf::key("LichLab", 'B'), 0, 0, 0, ""});
  std::vector<uint8_t> d = old;
  fl::append(f, &d);
  size_t tail = 0;
  check(mf::read(d, &seen, &tail) && seen == r && tail == old.size() && fl::read(d, tail, &back) && back == f,
        "map flags: file round trip, record kept");
  check(mf::read(old, &seen, &tail) && fl::read(old, tail, &back) && back.empty(), "map flags: old file, no flags");
  bool refused = true;
  for (size_t n = old.size() + 1; n < d.size(); ++n)
    refused = refused && !fl::read({d.begin(), d.begin() + static_cast<ptrdiff_t>(n)}, old.size(), &back) && back.empty();
  check(refused, "map flags: cut file refused");
  std::vector<uint8_t> same = old;
  fl::append({}, &same);
  check(same == old, "map flags: no flags, file unchanged");
  // World <-> image, the rounded formula of the screen inside one pixel; turned images and min > 0 too.
  const int32_t boxes[2][4] = {{-6000, 5000, -4000, 7000}, {300, 9000, 200, 8000}};
  bool near_px = true, inverse = true;
  for (const auto& b : boxes)
    for (int flip = 0; flip < 2; ++flip)
      for (int i = 0; i < 50; ++i) {
        const float x = -900.0f + i * 71, z = 2500.0f - i * 43;
        float px = 0, py = 0, bx = 0, bz = 0;
        int sx = 0, sy = 0;
        fl::to_image(b, 600, 700, flip != 0, x, z, &px, &py);
        core::map_view::world_to_image(b, 600, 700, flip != 0, x, z, &sx, &sy);
        near_px = near_px && std::fabs(px - sx) <= 1 && std::fabs(py - sy) <= 1;
        fl::to_world(b, 600, 700, flip != 0, px, py, &bx, &bz);
        inverse = inverse && std::fabs(bx - x) < 0.1f && std::fabs(bz - z) < 0.1f;
      }
  check(near_px && inverse, "map flags: world to image and back");
  // Hit: topmost first, the foot is on the flag, just outside is not.
  const std::vector<fl::Point> feet = {{100, 100}, {105, 100}, {300, 50}};
  check(fl::hit(feet, 106, 90) == 1 && fl::hit(feet, 98, 90) == 0 && fl::hit(feet, 300, 50) == 2 &&
            fl::hit(feet, 300, 51) == -1 && fl::hit(feet, 317, 40) == -1 && fl::hit(feet, 96, 90) == -1,
        "map flags: hit test");
  // Notes stay inside the view and off their flag.
  bool in = true, off = true;
  for (float w : {40.0f, 200.0f, 520.0f})
    for (int x = 0; x <= 545; x += 5)
      for (int y = 0; y <= 380; y += 5) {
        const fl::Point p = fl::note_at({static_cast<float>(x), static_cast<float>(y)}, w, 21, 545, 380);
        in = in && p.x >= 0 && p.y >= 0 && p.x + w <= 545 && p.y + 21 <= 380;
        off = off && (p.x >= x + 17 || p.x + w <= x - 3 || p.y + 21 <= y - 21 || p.y >= y + 1 || y < 46);
      }
  check(in && off, "map flags: note inside the view, beside its flag");
  // Picture: 8 colors, same outline.
  check(std::strlen(fl::picture()) == fl::kW * fl::kH && fl::pixel(0, 0, 0) == 0 && fl::pixel(0, 2, 0) == fl::kOutline &&
            fl::pixel(0, 5, 6) != fl::pixel(1, 5, 6) && fl::pixel(0, 2, fl::kH - 2) >> 24 == 255,
        "map flags: picture");
  // Letters of a sheet.
  const uint32_t o = 0xff000000u;
  const uint32_t sheet[] = {0, o, 0, 0, o, o, 0, o, 0, 0, o, 0, o, o, 0, o};
  const std::vector<fl::Glyph> g = fl::runs(sheet, 8, 2);
  check(g.size() == 3 && g[0].x == 1 && g[0].w == 2 && g[1].x == 4 && g[1].w == 2 && g[2].x == 7 && g[2].w == 1,
        "map flags: letters of a sheet");
  // Editor.
  fl::Edit e;
  for (char c : std::string("casa")) fl::insert(e, c);
  fl::edit(e, fl::Move::left), fl::edit(e, fl::Move::back), fl::insert(e, 'l');
  fl::edit(e, fl::Move::home), fl::edit(e, fl::Move::back), fl::edit(e, fl::Move::del), fl::insert(e, 'm');
  check(e.text == "mala" && e.at == 1, "map flags: editor");
  fl::edit(e, fl::Move::end), fl::edit(e, fl::Move::del), fl::edit(e, fl::Move::right);
  while (fl::insert(e, 'x')) {}
  check(e.text.size() == fl::kMaxNote && e.at == fl::kMaxNote && fl::trim("  a b ") == "a b" && fl::trim("   ").empty(),
        "map flags: 40 letters, trimmed");
}
static void test_map_fog() {
  namespace mf = core::map_fog;
  auto check = [](bool ok, const char* what) {
    if (!ok) std::printf("%s:\n", what);
    CHECK(ok);
  };
  // Record: one entry per cell, negative positions, maps by name without case, floors apart.
  mf::Record r;
  const mf::Key k = mf::key("SturmfordCity", 0), fa = mf::key("LichLab", 'A'), fb = mf::key("LICHLAB", 'B');
  check(mf::visit(r, k, 10, -10) && !mf::visit(r, k, 60, -60) && mf::visit(r, k, 70, -10), "map fog: one entry per cell");
  check(mf::visit(r, fa, 0, 0) && mf::visit(r, fb, 0, 0) && r.size() == 3 && fa.map == fb.map && mf::key("STURMFORDCITY", 0) == k,
        "map fog: floors apart, names without case");
  check(!mf::visit(r, k, std::nanf(""), 0) && mf::cell_of(-1) == -1 && mf::cell_of(-64) == -1 && mf::cell_of(-64.5f) == -2,
        "map fog: cells of negative positions, no NaN");
  // File round trip; damaged data gives an empty record.
  for (int i = 0; i < 3000; ++i) mf::visit(r, k, i * 37.0f - 50000, i * -11.0f);
  std::vector<uint8_t> d = mf::write(r);
  mf::Record back;
  check(mf::read(d, &back) && back == r, "map fog: file round trip");
  bool refused = true;
  for (size_t n = 0; n < d.size(); n += 7) refused = refused && !mf::read({d.begin(), d.begin() + n}, &back) && back.empty();
  std::vector<uint8_t> bad = d;
  bad[0] ^= 1;
  check(refused && !mf::read(bad, &back), "map fog: cut or foreign file refused");
  mf::Record none;
  check(mf::read(mf::write(none), &back) && back.empty(), "map fog: empty record round trip");
  // Floor rule of cshell 0x100208a0.
  const float two[] = {768, -128}, three[] = {1448, 656, 256};
  check(mf::floor_at(two, 2, "BAB", 900) == 'B' && mf::floor_at(two, 2, "BAB", 38.5f) == 'A' &&
            mf::floor_at(two, 2, "BAB", -200) == 'B' && mf::floor_at(three, 3, "CABC", 2000) == 'C' &&
            mf::floor_at(three, 3, "CABC", 1000) == 'A' && mf::floor_at(three, 3, "CABC", 300) == 'B' &&
            mf::floor_at(three, 3, "CABC", 0) == 'C',
        "map fog: floors by height");
  // Distance against brute force, points off the image ignored.
  const std::vector<std::pair<int, int>> pts = {{5, 7}, {60, 3}, {33, 44}, {79, 49}, {-3, 4}, {10, 50}};
  std::vector<float> dist = mf::distance(80, 50, pts);
  bool same = true;
  for (int y = 0; y < 50; ++y)
    for (int x = 0; x < 80; ++x) {
      float best = 1e9f;
      for (size_t i = 0; i < 4; ++i) best = std::min(best, std::hypot(static_cast<float>(x - pts[i].first), static_cast<float>(y - pts[i].second)));
      same = same && std::fabs(best - dist[static_cast<size_t>(y) * 80 + x]) < 0.001f;
    }
  check(same && mf::distance(4, 4, {})[5] > 1e8f, "map fog: exact distance");
  // A walk: the corridor within the radius is open, nothing beyond it, the edge is soft and the same every time.
  std::vector<std::pair<int, int>> walk;
  for (int x = 100; x <= 300; x += 3) walk.push_back({x, 120});
  const std::vector<uint8_t> a = mf::reveal(400, 240, walk, 36);
  dist = mf::distance(400, 240, walk);
  bool in = true, out = true;
  int soft = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    if (dist[i] <= 36 - mf::kSoft - mf::kRough) in = in && a[i] == 255;
    if (dist[i] >= 36) out = out && a[i] == 0;
    soft += a[i] > 0 && a[i] < 255;
  }
  check(in && out && soft > 1000 && a == mf::reveal(400, 240, walk, 36), "map fog: revealed = path within the radius");
  const std::vector<uint8_t> nothing = mf::reveal(50, 50, {}, 36);
  check(std::count(nothing.begin(), nothing.end(), 0) == 2500, "map fog: no path, nothing shown");
  check(mf::radius(47, 36, 350) == 36 && std::fabs(mf::radius(3.8f, 36, 350) - 92.1f) < 0.1f, "map fog: radius by scale");
}

static void test_save_list() {
  namespace sl = core::save_list;
  std::vector<sl::Save> s = {{"Luz", 4, 50}, {"QuickSave", 0, 90}, {"Chams", 4, 70}, {"autosave", 1, 95},
                             {"Start", 2, 10}, {"Copa", 6, 70}};
  sl::Layout l = sl::layout(s, false);
  CHECK(l.fixed[0] == 1 && l.fixed[1] == 3);  // by name, case ignored
  // newest first, ties by name: Chams(70) Copa(70) Luz(50) Start(10); shared slot 4 shows both
  CHECK(l.scroll.size() == 4 && l.scroll[0] == 2 && l.scroll[1] == 5 && l.scroll[2] == 0 && l.scroll[3] == 4);
  CHECK(sl::max_offset(l) == 0 && sl::row_entry(l, 3, 2) == 2);  // offset clamped
  CHECK(sl::row_entry(l, 0, 5) == 4 && sl::row_entry(l, 0, 6) == sl::kEmpty && sl::row_entry(l, 0, 10) == sl::kEmpty);
  sl::Layout w = sl::layout(s, true);
  CHECK(w.scroll.size() == 5 && w.scroll[0] == sl::kNewSave && sl::row_entry(w, 0, 2) == sl::kNewSave);
  CHECK(sl::layout({{"autosave", 1, 1}}, false).fixed[0] == sl::kEmpty);
  CHECK(sl::new_save_row(w, 0) == 2 && sl::new_save_row(l, 0) == -1);
  // 20 named saves: 12 positions to scroll
  std::vector<sl::Save> many;
  for (int i = 0; i < 20; ++i) many.push_back({"s" + std::to_string(i), i + 2, static_cast<uint64_t>(i)});
  sl::Layout m = sl::layout(many, false);
  CHECK(sl::max_offset(m) == 12 && sl::clamp_offset(m, -3) == 0 && sl::clamp_offset(m, 99) == 12);
  CHECK(sl::row_entry(m, 0, 2) == 19 && sl::row_entry(m, 12, 9) == 0 && sl::row_entry(m, 5, 2) == 14);
  CHECK(sl::max_offset(sl::layout(many, true)) == 13);
  CHECK(sl::new_save_row(sl::layout(many, true), 1) == -1 && sl::new_save_row(sl::layout(many, true), 0) == 2);
  // Scroll bar thumb: 8 of 20 rows shown in a 280 px track = 112 px, top 0..168.
  CHECK(sl::thumb(m, 0, 280, 12).top == 0 && sl::thumb(m, 0, 280, 12).len == 112);
  CHECK(sl::thumb(m, 6, 280, 12).top == 84 && sl::thumb(m, 12, 280, 12).top == 168);
  CHECK(sl::thumb(m, 99, 280, 12).top == 168 && sl::thumb(m, -1, 280, 12).top == 0);
  CHECK(sl::thumb(sl::layout(std::vector<sl::Save>(many.begin(), many.begin() + 8), false), 0, 280, 12).len == 0);
  std::vector<sl::Save> lots;
  for (int i = 0; i < 200; ++i) lots.push_back({"t" + std::to_string(i), 2 + i % 100, static_cast<uint64_t>(i)});
  CHECK(sl::thumb(sl::layout(lots, false), 0, 280, 12).len == 12 && sl::thumb(m, 0, 5, 12).len == 5);
  // slots: keep an unshared old slot, else the lowest free; quick/auto never chosen; 127 is the last
  CHECK(sl::pick_slot(s, 7) == 7);
  CHECK(sl::pick_slot(s, 4) == 3);   // 4 still used by another save
  CHECK(sl::pick_slot(s, -1) == 3);  // new save
  CHECK(sl::pick_slot(s, 0) == 3 && sl::pick_slot(s, 126) == 126 && sl::pick_slot(s, 128) == 3);
  std::vector<sl::Save> full;
  for (int k = sl::kFirstFree; k <= sl::kLastFree; ++k) full.push_back({"f", k, 0});
  CHECK(sl::pick_slot(full, -1) == -1);
  full.pop_back();
  CHECK(sl::pick_slot(full, -1) == sl::kLastFree);
  CHECK(sl::slot_ok(0) && sl::slot_ok(127) && !sl::slot_ok(128) && !sl::slot_ok(0xffffffffu));
}

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) {
    std::printf("usage: core_tests <scratch dir>\n");
    return 2;
  }
  g_dir = argv[1];
  std::filesystem::create_directories(g_dir);
  test_log();
  test_hooks();
  test_ini_and_meters();
  test_hotkey();
  test_mark();
  test_pe_and_memory();
  test_hid_guard();
  test_pace_stats();
  test_step_carry();
  test_frame_stats();
  test_frame_limiter();
  test_frametime_stats();
  test_fps_drop();
  test_swap_slot();
  test_first_seen();
  test_projection();
  test_mouse_config();
  test_reproject();
  test_poly_match();
  test_sun_rule();
  test_write_ranges();
  test_byte_marks();
  test_water_reflect();
  test_smooth_normals();
  test_world_normals();
  test_rock_normals();
  test_model_light_pair();
  test_lamp_light();
  test_day_fog();
  test_loot_fade();
  test_twilight_fog();
  test_party_light_state();
  test_party_light_math();
  test_lamp_view();
  test_skin_pose();
  test_world_lights();
  test_lamp_store();
  test_lamp_pages();
  test_input_memo();
  test_model_light();
  test_color_carry();
  test_fit_map();
  test_hud_edges();
  test_frame_window();
  test_thread_sample();
  test_stack_scan();
  test_d3d7_meter();
  test_rez();
  test_sound_track();
  test_heap_shim();
  test_fast_clock();
  test_poly_fan();
  test_portal_box();
  test_vis_keep();
  test_occl_items();
  test_occluders();
  test_wall_skip();
  test_mirror_geo();
  test_mirror_bind();
  test_mirror_props();
  test_dyn_lights();
  test_seamless_strip();
  test_save_list();
  test_map_view();
  test_map_fog();
  test_map_flags();
  core::log::shutdown();
  std::printf("core_tests: %s (%d failed)\n", g_failed ? "FAILED" : "ok", g_failed);
  return g_failed ? 1 : 0;
}
