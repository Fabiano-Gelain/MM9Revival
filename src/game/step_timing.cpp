#include "game/step_timing.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/color_carry.h"
#include "core/frame_stats.h"
#include "core/hook.h"
#include "core/hotkey.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/pace_stats.h"
#include "core/step_carry.h"
#include "game/frame_cap.h"

namespace mm9r::step_timing {
namespace {

// Server step clamp in CServerMgr::Update 0x45bd2c: `fcom [0x482f7c]` at 0x45be6f and `fld [0x482f7c]` at
// 0x45be82 (0.01 s; the constant itself is shared by ~20 other engine sites, so only these operands move to
// g_min_step) (disassembly 0x45be69..0x45be9d, 2026-12-05).
constexpr uintptr_t kClampCompare = 0x45be6f;
constexpr uint8_t kClampCompareBytes[] = {0xd8, 0x15, 0x7c, 0x2f, 0x48, 0x00};
constexpr uintptr_t kClampLoad = 0x45be82;
constexpr uint8_t kClampLoadBytes[] = {0xd9, 0x05, 0x7c, 0x2f, 0x48, 0x00};

// Model animation feeds: `fmul [0x482c84]` (1000.0) then `call 0x472d30` (_ftol, chop) turn the step in s
// into whole ms. Server 0x4548af (per object per step; step = g_server+0x6b8), client 0x412f6d (client frame
// delta ClientMgr+0x16c4, once per frame) (disassembly, 2026-12-05).
constexpr uintptr_t kServerFtolCall = 0x4548ce;
constexpr uint8_t kServerFtolBytes[] = {0xe8, 0x5d, 0xe4, 0x01, 0x00};
constexpr uintptr_t kClientFtolCall = 0x412f90;
constexpr uint8_t kClientFtolBytes[] = {0xe8, 0x9b, 0xfd, 0x05, 0x00};
// g_server (CServerMgr*) and its step counter / game time, used to tell one server step from the next.
uintptr_t* const kServerMgr = reinterpret_cast<uintptr_t*>(0x4a22b4);
constexpr size_t kStepCount = 0x6d8;
constexpr size_t kGameTime = 0x6d4;

// Game clock 0x46a62c (cdecl, st0 = seconds): (timeGetTime() - [0x4a2718]) * 0.001, 21 callers; 1 ms steps
// (disassembly 0x46a62c..0x46a64e, 2026-12-05).
constexpr uintptr_t kClock = 0x46a62c;
constexpr uint8_t kClockBytes[] = {0x55, 0x8b, 0xec, 0x51, 0x51, 0xff, 0x15, 0x70, 0x22, 0x48, 0x00};
const DWORD* const kClockBase = reinterpret_cast<const DWORD*>(0x4a2718);
using TimeGetTimeFn = DWORD(WINAPI*)();
TimeGetTimeFn* const kTimeGetTime = reinterpret_cast<TimeGetTimeFn*>(0x482270);  // lithtech.exe IAT slot
using ClockFn = double(__cdecl*)();
ClockFn g_clock_orig = nullptr;
bool g_clock_hooked = false;
bool g_cfg_qpc = false;
std::atomic<bool> g_qpc{false};
// Anchor: timeGetTime and QPC read together at install; the QPC clock is that ms value plus the QPC time
// since, so it stays continuous with the stock clock whatever the game sets as its base.
DWORD g_anchor_tgt = 0;
LARGE_INTEGER g_anchor_qpc{}, g_qpc_freq{};

// Object color (F5.2b): ILTServer GetObjectColor 0x45a0fd (cdecl obj, float* r, g, b, a: byte * 1/255) and
// SetObjectColor 0x45a176 (cdecl obj, r, g, b, a: _ftol(v * 255) into obj +0x94..+0x97, chop). A fade made of
// steps below 1/255 stops (treasure bags at 180 fps, main_loop_timing.md); ColorCarry keeps the exact value.
constexpr uintptr_t kGetColor = 0x45a0fd;
constexpr uint8_t kGetColorBytes[] = {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x85, 0xc0, 0x75, 0x02};
constexpr uintptr_t kSetColor = 0x45a176;
constexpr uint8_t kSetColorBytes[] = {0x55, 0x8b, 0xec, 0x56, 0x8b, 0x75, 0x08, 0x85, 0xf6, 0x75};
constexpr size_t kObjColor = 0x94;
using GetColorFn = int(__cdecl*)(uint8_t*, float*, float*, float*, float*);
using SetColorFn = int(__cdecl*)(uint8_t*, float, float, float, float);
GetColorFn g_get_color = nullptr;
SetColorFn g_set_color = nullptr;
bool g_cfg_color = false;
std::atomic<bool> g_color{false};
SRWLOCK g_color_lock = SRWLOCK_INIT;
core::color_carry::Table g_colors;
std::atomic<uint32_t> g_color_sets{0}, g_color_carried{0};

constexpr float kStockMinStep = 0.01f;

// Read by the patched clamp instructions: must stay a 4-byte float at a fixed address.
float g_min_step = kStockMinStep;
float g_cfg_min_step = kStockMinStep;
bool g_cfg_carry = false;
bool g_carry = false;
bool g_clamp_patched = false;
bool g_server_patched = false;
bool g_client_patched = false;
bool g_meter = false;
std::atomic<bool> g_want_stock{false};
bool g_stock = false;
char g_key[16] = "";  // short name of the watched timing key (overlay)

core::step_carry::Carry g_server_carry, g_client_carry;
core::step_carry::Account g_server_win, g_server_tot, g_client_win, g_client_tot;
uint32_t g_server_key_count = 0;
float g_server_key_time = -1.0f;
uint32_t g_server_ms = 0;
double g_window_start = -1.0;

void log_account(const char* what, const core::step_carry::Account& s, const core::step_carry::Account& c) {
  if (!s.steps && !c.steps) return;
  CORE_LOG("%s: server %u steps, real %.1f ms, given %.0f ms (x%.4f); client %u frames, real %.1f ms, given %.0f ms "
           "(x%.4f); carry %s, min step %.4f s",
           what, s.steps, s.real_ms, s.given_ms, core::step_carry::ratio(s), c.steps, c.real_ms, c.given_ms,
           core::step_carry::ratio(c), g_carry ? "on" : "off", g_min_step);
}

void close_window() {
  if (g_meter) log_account("anim", g_server_win, g_client_win);
  g_server_win = {};
  g_client_win = {};
}

uint32_t __cdecl server_ms(double ms) {
  const uintptr_t server = *kServerMgr;
  if (!server) return core::step_carry::truncate(ms);
  uint32_t count;
  float time;
  std::memcpy(&count, reinterpret_cast<const void*>(server + kStepCount), sizeof count);
  std::memcpy(&time, reinterpret_cast<const void*>(server + kGameTime), sizeof time);
  // Every object of one step gets the same step: compute once per step (step counter or game time moved).
  if (count != g_server_key_count || time != g_server_key_time) {
    g_server_key_count = count;
    g_server_key_time = time;
    g_server_ms = g_carry ? core::step_carry::take(g_server_carry, ms) : core::step_carry::truncate(ms);
    core::step_carry::add(g_server_win, ms, g_server_ms);
    core::step_carry::add(g_server_tot, ms, g_server_ms);
  }
  return g_server_ms;
}

uint32_t __cdecl client_ms(double ms) {
  const uint32_t r = g_carry ? core::step_carry::take(g_client_carry, ms) : core::step_carry::truncate(ms);
  core::step_carry::add(g_client_win, ms, r);
  core::step_carry::add(g_client_tot, ms, r);
  return r;
}

// Replace `call _ftol` (value in st0, popped; result in edx:eax). The callers use only eax afterwards and do
// not keep ecx across the call (disassembly at both sites), so a cdecl C function may run in between.
__declspec(naked) void server_ftol_thunk() {
  __asm {
    sub esp, 8
    fstp qword ptr [esp]
    call server_ms
    add esp, 8
    xor edx, edx
    ret
  }
}

__declspec(naked) void client_ftol_thunk() {
  __asm {
    sub esp, 8
    fstp qword ptr [esp]
    call client_ms
    add esp, 8
    xor edx, edx
    ret
  }
}

double __cdecl clock_detour() {
  if (!g_qpc.load(std::memory_order_relaxed)) return g_clock_orig();
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  const double since_ms = 1000.0 * static_cast<double>(now.QuadPart - g_anchor_qpc.QuadPart) /
                          static_cast<double>(g_qpc_freq.QuadPart);
  // The game moves its base to "now" at world loads, after our anchor: the anchor-to-base difference is signed
  // (unsigned it wrapped to ~4.3e6 s, where a float clock no longer moves; F3.6a highqpc run).
  return core::step_carry::anchored_clock_s(g_anchor_tgt, *kClockBase, since_ms);
}

int __cdecl get_color_detour(uint8_t* obj, float* r, float* g, float* b, float* a) {
  const int ret = g_get_color(obj, r, g, b, a);
  if (!obj || !g_color.load(std::memory_order_relaxed)) return ret;
  float* out[4] = {r, g, b, a};
  float v[4];
  uint8_t cur[4];
  std::memcpy(cur, obj + kObjColor, 4);
  for (int k = 0; k < 4; ++k) v[k] = out[k] ? *out[k] : 0.0f;
  AcquireSRWLockShared(&g_color_lock);
  const int n = g_colors.on_get(reinterpret_cast<uintptr_t>(obj), cur, v);
  ReleaseSRWLockShared(&g_color_lock);
  if (n) {
    for (int k = 0; k < 4; ++k)
      if (out[k]) *out[k] = v[k];
    g_color_carried.fetch_add(1, std::memory_order_relaxed);
  }
  return ret;
}

int __cdecl set_color_detour(uint8_t* obj, float r, float g, float b, float a) {
  const int ret = g_set_color(obj, r, g, b, a);
  if (!obj || !g_color.load(std::memory_order_relaxed)) return ret;
  const float in[4] = {r, g, b, a};
  uint8_t stored[4];
  std::memcpy(stored, obj + kObjColor, 4);
  AcquireSRWLockExclusive(&g_color_lock);
  g_colors.on_set(reinterpret_cast<uintptr_t>(obj), in, stored);
  ReleaseSRWLockExclusive(&g_color_lock);
  g_color_sets.fetch_add(1, std::memory_order_relaxed);
  return ret;
}

bool patch_call(uintptr_t at, const uint8_t (&expect)[5], void* target, const char* name) {
  uint8_t repl[5] = {0xe8};
  const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(target) - (at + 5));
  std::memcpy(repl + 1, &rel, sizeof rel);
  return core::hook::patch(at, expect, repl, name);
}

bool patch_operand(uintptr_t at, const uint8_t (&expect)[6], const char* name) {
  uint8_t repl[6];
  std::memcpy(repl, expect, 2);
  const uint32_t addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_min_step));
  std::memcpy(repl + 2, &addr, sizeof addr);
  return core::hook::patch(at, expect, repl, name);
}

void apply(bool stock) {
  core::pace_stats::flush();
  close_window();
  g_stock = stock;
  g_min_step = stock ? kStockMinStep : g_cfg_min_step;
  g_carry = stock ? false : g_cfg_carry;
  g_qpc.store(stock ? false : g_cfg_qpc);
  g_color.store(stock ? false : g_cfg_color);
  g_server_carry = {};
  g_client_carry = {};
  CORE_LOG("timing: %s: min step %.4f s, anim carry %s, clock %s, color carry %s", stock ? "stock" : "configured",
           g_min_step, g_carry ? "on" : "off", g_qpc.load() ? "qpc" : "stock", g_color.load() ? "on" : "off");
}

// Main thread, once per frame: key requests and the 60 s anim window.
void on_frame_end() {
  const bool want = g_want_stock.load(std::memory_order_relaxed);
  if (want != g_stock) apply(want);
  const double now = core::frame_stats::now_ms();
  if (g_window_start < 0.0) g_window_start = now;
  if (now - g_window_start >= 60000.0) {
    close_window();
    g_window_start = now;
  }
}

void on_key() {
  g_want_stock.store(!g_want_stock.load());
  MessageBeep(MB_OK);
}

}  // namespace

const char* mode_label() {
  if (!g_clamp_patched) return "";
  return g_want_stock.load(std::memory_order_relaxed) ? "stock" : "configured";
}

const char* key_label() { return g_key; }

bool high_fps_allowed() { return g_clamp_patched && g_cfg_min_step < kStockMinStep; }

void install(bool anim_meter, bool key) {
  g_meter = anim_meter;
  const std::string min_step = core::ini::get_str("Timing", "MinStep", "0.001");
  double v = std::atof(min_step.c_str());
  if (!(v > 0.0)) v = kStockMinStep;
  if (v < 0.001) v = 0.001;  // the game clock has 1 ms steps; 0 would let a repeated timestamp step by 0
  if (v > kStockMinStep) v = kStockMinStep;
  g_cfg_min_step = static_cast<float>(v);
  g_cfg_carry = core::ini::get_bool("Timing", "AnimCarry", true);
  g_cfg_color = core::ini::get_bool("Timing", "ColorCarry", true);
  if (g_cfg_color || key) {
    const bool a = core::hook::install(kGetColor, kGetColorBytes, reinterpret_cast<void*>(&get_color_detour),
                                       reinterpret_cast<void**>(&g_get_color), "GetObjectColor (ColorCarry)");
    const bool b = a && core::hook::install(kSetColor, kSetColorBytes, reinterpret_cast<void*>(&set_color_detour),
                                            reinterpret_cast<void**>(&g_set_color), "SetObjectColor (ColorCarry)");
    if (!b) g_cfg_color = false;  // with only the get hook in place it stays inert: the table never fills
  }
  g_color.store(g_cfg_color);
  const std::string clock = core::ini::get_str("Timing", "Clock", "qpc");
  g_cfg_qpc = _stricmp(clock.c_str(), "qpc") == 0;
  if (g_cfg_qpc || key) {
    // g_qpc is still false: the detour calls the stock clock until the anchor below is set.
    g_clock_hooked = QueryPerformanceFrequency(&g_qpc_freq) && g_qpc_freq.QuadPart > 0 &&
                     core::hook::install(kClock, kClockBytes, reinterpret_cast<void*>(&clock_detour),
                                         reinterpret_cast<void**>(&g_clock_orig), "game clock (Clock=qpc)");
    if (g_clock_hooked) {
      g_anchor_tgt = (*kTimeGetTime)();  // the game's own import, the one the stock clock calls
      QueryPerformanceCounter(&g_anchor_qpc);
    }
  }
  if (!g_clock_hooked) g_cfg_qpc = false;
  g_qpc.store(g_cfg_qpc);

  if (g_cfg_min_step != kStockMinStep || key) {
    // Both operands or neither: a half-patched clamp would compare with one value and load another.
    const bool a = patch_operand(kClampCompare, kClampCompareBytes, "server step clamp compare (MinStep)");
    const bool b = a && patch_operand(kClampLoad, kClampLoadBytes, "server step clamp load (MinStep)");
    if (a && !b) {
      const uint8_t back[6] = {0xd8, 0x15, 0x7c, 0x2f, 0x48, 0x00};
      uint8_t cur[6];
      std::memcpy(cur, kClampCompareBytes, 2);
      const uint32_t addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&g_min_step));
      std::memcpy(cur + 2, &addr, sizeof addr);
      core::hook::patch(kClampCompare, cur, back, "server step clamp compare (restore)");
    }
    g_clamp_patched = b;
  }
  if (g_cfg_carry || anim_meter || key) {
    g_server_patched = patch_call(kServerFtolCall, kServerFtolBytes, reinterpret_cast<void*>(&server_ftol_thunk),
                                  "server anim ms (AnimCarry)");
    g_client_patched = patch_call(kClientFtolCall, kClientFtolBytes, reinterpret_cast<void*>(&client_ftol_thunk),
                                  "client anim ms (AnimCarry)");
  }
  if (!g_clamp_patched) g_cfg_min_step = kStockMinStep;
  if (!g_server_patched || !g_client_patched) g_cfg_carry = false;
  g_min_step = g_cfg_min_step;
  g_carry = g_cfg_carry;
  frame_cap::on_frame_end(&on_frame_end);
  CORE_LOG("timing: [Timing] MinStep=%s AnimCarry=%d Clock=%s ColorCarry=%d -> min step %.4f s%s, anim carry %s%s, "
           "clock %s", min_step.c_str(), g_cfg_carry ? 1 : 0, clock.c_str(), g_cfg_color ? 1 : 0, g_min_step, g_clamp_patched ? "" : " (stock clamp)",
           g_carry ? "on" : "off", (g_server_patched && g_client_patched) ? "" : " (anim feeds stock)",
           g_cfg_qpc ? "qpc" : "stock");
  if (key && g_clamp_patched) {
    const std::string k = core::ini::get_str("Debug", "TimingKey", "Num3");
    if (core::watch_hotkey(core::parse_hotkey(k.c_str()), &on_key)) {
      const size_t plus = k.rfind('+');
      std::snprintf(g_key, sizeof g_key, "%s", k.substr(plus == std::string::npos ? 0 : plus + 1).c_str());
      CORE_LOG("timing: %s toggles stock (min step 0.01, no carry, stock clock) <-> configured", k.c_str());
    }
  }
}

void finish() {
  if (g_cfg_color)
    CORE_LOG("timing: color carry totals: %u sets, %u reads carried, %zu objects with a fraction", g_color_sets.load(),
             g_color_carried.load(), g_colors.size());
  if (!g_meter) return;
  close_window();
  log_account("anim totals", g_server_tot, g_client_tot);
}

}  // namespace mm9r::step_timing
