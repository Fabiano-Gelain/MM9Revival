#include "game/sun_clock.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/hook.h"
#include "core/hotkey.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/meters.h"
#include "core/sun_rule.h"
#include "core/water_reflect.h"
#include "ddraw11/ddraw11.h"
#include "game/auto_load.h"
#include "game/render_attach.h"
#include "game/render_backend.h"

namespace mm9r::sun_clock {
namespace {

namespace sr = core::sun_rule;

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// lithtech.exe RenderStruct (sun_lighting.md): sun direction +0x130, color +0x13c (floats, 0..255).
constexpr uintptr_t kRenderStruct = 0x49dd40;
constexpr size_t kSunDir = 0x130, kSunColor = 0x13c;
// cshell.dll clock object pointer (0x100d9f40), raw +0x30 sec, +0x34 min, +0x38 hour (day_night.md).
constexpr uintptr_t kClockPtrRva = 0xd9f40;
// cshell.dll 0x100a7240 (__fastcall, ecx = the world properties object): the day/night step that cshell runs from
// its world start (0x100a6470); the object holds LightScale at +0xac..+0xb4 and NightLightScale at +0xb8..+0xc0, each
// / 255 (day_night.md). Hooked only to learn the object; the first 13 bytes (up to fld [edi+0xb8]) are checked.
constexpr uintptr_t kDayNightRva = 0xa7240;
constexpr uint8_t kDayNightHead[13] = {0x83, 0xec, 0x14, 0x53, 0x57, 0x8b, 0xf9, 0xd9, 0x87, 0xb8, 0x00, 0x00, 0x00};
constexpr size_t kNightScale = 0xb8;

bool g_on = false;  // [Render] SunClock: the archived clock sun (D271)
sr::SunPath g_path;
// Fixed sun (F5.6z, D272, D276-D278): [Render] FixedSun (1) on the maps the clock sun served when SunClock is 0;
// FixedSunNight (75, percent of the day light and shadows at night), FixedSunLow / FixedSunHigh (30 / 65 deg).
bool g_fixed = true;
float g_fixed_night = 0.75f;
float g_fixed_lo = 30.0f, g_fixed_hi = 65.0f;
float g_fixed_dir[3] = {0, -1, 0};  // this world's engine direction (light travel)
// Heading (from +Z, the skybox N face, toward +X) and height of the sun glare painted in each world's sky (day_night.md
// "Fixed sun"): SNOWMTNS_W and ISLANDS_W upper right (north-west, low), REDSKY_FRONT sunset (north-north-east, on the
// horizon); the height is clamped to FixedSunLow..High. Worlds whose sky has no glare (SEASKY: DRANGHEIM, FROSGARD,
// ISLEOFASHES, TASARACADEMY) take kFixedDefault: west, 45 deg (D277).
constexpr sr::FixedSun kFixedSuns[] = {
    {"FROSGARDCITY", -58.5f, 22.3f}, {"GUBERLAND", -58.5f, 22.3f}, {"LINDISFARNE", -58.5f, 22.3f},
    {"THJORGARD", -58.5f, 22.3f},    {"THRONHEIM", -58.5f, 22.3f}, {"TRAININGHALL", -58.5f, 22.3f},
    {"YORWICK", -58.5f, 22.3f},      {"STURMFORD", -49.2f, 13.8f}, {"AFTERWORLD", 16.7f, 4.1f},
};
constexpr sr::FixedSun kFixedDefault = {"", -90.0f, 45.0f};
// The 13 day/night worlds without a StaticSunLight (wprops, day_night.md): our fixed sun even when the engine still
// holds the previous world's sun (user session 2026-12-14: STURMFORD after STURMFORDCITY kept its 0.388 -0.866 0.315
// color 255, so "sun off" was false and the terrain lost its shade). Angles unused (lookup by name only).
constexpr sr::FixedSun kNoBakedSun[] = {
    {"FROSGARDCITY", 0, 0}, {"GUBERLAND", 0, 0}, {"LINDISFARNE", 0, 0}, {"THJORGARD", 0, 0}, {"THRONHEIM", 0, 0},
    {"TRAININGHALL", 0, 0}, {"YORWICK", 0, 0},   {"STURMFORD", 0, 0},   {"AFTERWORLD", 0, 0}, {"DRANGHEIM", 0, 0},
    {"FROSGARD", 0, 0},     {"ISLEOFASHES", 0, 0}, {"TASARACADEMY", 0, 0},
};
float g_color[3] = {255, 240, 215};
float g_strength = 0.6f;
double g_blend_ms = 1000;
float g_step_deg = 0.25f;

// Session keys (F5.6b1): [Debug] SunClockKey (Ctrl+F7) switches our sun off/on, ClockStepKey (Ctrl+F9) moves the game
// clock one hour on. The key thread only raises a request; the scene applies it on the game's thread.
volatile LONG g_toggle_req = 0, g_step_req = 0;
bool g_user_off = false;
void on_toggle_key() { InterlockedIncrement(&g_toggle_req); }
void on_step_key() { InterlockedIncrement(&g_step_req); }
// Sun hold (F5.6b2d, user test): SunHoldKey (K) keeps our sun at the clock time of the key press (the game clock
// runs on), to tell light changes from sun steps apart from those from camera turns.
volatile LONG g_hold_req = 0;
bool g_hold = false;
int g_hold_h = 0, g_hold_m = 0, g_hold_s = 0;
void on_hold_key() { InterlockedIncrement(&g_hold_req); }
// cshell 0x10054990 rebuilds the clock's total seconds from its raw fields (day_night.md); checked like sun_meter.
constexpr uintptr_t kClockTotalRva = 0x54990;
constexpr uint8_t kClockTotalHead[16] = {0x8b, 0x41, 0x44, 0x8b, 0x51, 0x40, 0x8d, 0x04,
                                         0x40, 0x8d, 0x04, 0x82, 0x8d, 0x14, 0xc5, 0x00};

bool g_world_new = true;
bool g_active = false;  // this world gets our sun
volatile bool g_day_night = false;  // this world has day and night (NightLightScale not white)
bool g_wrote = false;   // our values are in the engine sun
float g_orig_dir[3] = {}, g_orig_color[3] = {};
float g_last_dir[3] = {}, g_last_color[3] = {};
sr::SunStepper g_stepper;
float g_last_step = -1000;
uint32_t g_scenes = 0;
// F5.6b2 world sun: [Render] WorldSun switch, SunAmbient (day ambient percent, D230); day ambient for characters.
bool g_world_sun = true;
float g_amb_day = 0.6f;
// F5.6b2b moon (D251-D256): [Render] Moon (1), MoonColor (neutral: the stock night tint, the map's NightLightScale,
// colors it afterwards), MoonStrength (percent of the sun's SunStrength), MoonAmbient (percent of the baked light at
// full night).
bool g_moon_on = true;
float g_moon_color[3] = {255, 255, 255};
float g_moon_strength = 0.42f;
float g_amb_night = 0.70f;
bool g_was_moon = false;
bool g_smooth = true;            // [Render] WorldSunSmooth (D244)
float g_smooth_tol = 1.0f;       // [Debug] SmoothTol10 (tenths of a world unit)
float g_smooth_crease = 60.0f;   // [Debug] SmoothCrease (degrees)
bool g_normal_check = false;     // [Debug] WorldNormalCheck (F5.6b2e meter)
volatile float g_day_amb = 1.0f;
volatile float g_moon_now = 0.0f;  // moon weight of the last scene (0 = the moon is not the light)
bool g_ws_sent = false;  // a world sun "on" was sent (an "off" follows when ours stops)

void send_world_sun_off() {
  g_day_amb = 1.0f;
  g_moon_now = 0.0f;
  if (!g_ws_sent) return;
  ddraw11::set_world_sun(ddraw11::WorldSun{});
  g_ws_sent = false;
}

double now_ms() {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

float* rs_vec(size_t off) { return reinterpret_cast<float*>(kRenderStruct + off); }

bool same3(const float* a, const float* b) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; }

using DayNightFn = void(__fastcall*)(uint8_t*, void*);
DayNightFn g_day_night_orig = nullptr;
uint8_t* volatile g_props = nullptr;  // last world properties object cshell's day/night step ran with
uintptr_t g_cshell = 0;

void __fastcall day_night_detour(uint8_t* props, void* edx) {
  if (props != g_props) {
    g_props = props;
    if (readable(props + kNightScale, 12)) {
      const float* n = reinterpret_cast<const float*>(props + kNightScale);
      CORE_LOG("sun_clock: cshell world properties %p, night scale %.3f %.3f %.3f", static_cast<void*>(props), n[0],
               n[1], n[2]);
    }
  }
  g_day_night_orig(props, edx);
}

void on_module(HMODULE m, const char* name) {
  const size_t n = std::strlen(name);
  if (n < 10 || _stricmp(name + n - 10, "cshell.dll") != 0) return;
  const uintptr_t base = reinterpret_cast<uintptr_t>(m);
  if (base == g_cshell) return;
  g_cshell = base;
  core::hook::install(base + kDayNightRva, kDayNightHead, reinterpret_cast<void*>(&day_night_detour),
                      reinterpret_cast<void**>(&g_day_night_orig), "cshell day/night step (world properties, sun_clock)");
}

bool read_clock(int* h, int* m, int* s) {
  HMODULE cs = GetModuleHandleA("cshell.dll");
  const uint8_t* slot = cs ? reinterpret_cast<const uint8_t*>(cs) + kClockPtrRva : nullptr;
  const uint8_t* clock = slot && readable(slot, 4) ? *reinterpret_cast<const uint8_t* const*>(slot) : nullptr;
  if (!readable(clock, 0x3c)) return false;
  std::memcpy(s, clock + 0x30, 4);
  std::memcpy(m, clock + 0x34, 4);
  std::memcpy(h, clock + 0x38, 4);
  return *h >= 0 && *h < 24 && *m >= 0 && *m < 60;
}

// Every point light of the map (D453), asked from the renderer's own light tree with a box over the whole world, as the
// model light setup does around one model (0x1007a73c; docs/research/point_lights.md). Light: position +0x68, radius
// +0x74, color +0x78 (0..255).
constexpr uintptr_t kLightQueryRva = 0x7a73c;  // d3d.ren moves at each load
bool g_lamps_due = false;                      // a closed map started, its lights not read yet
constexpr uint8_t kLightQueryBytes[] = {0x8b, 0x41, 0x6c, 0x8d, 0x95, 0xbc, 0xfb, 0xff, 0xff, 0x83,
                                        0xc1, 0x6c, 0x52, 0x8b, 0x40, 0x08, 0xff, 0xd0};
struct LightQuery {
  uint32_t a, kind;  // kind 1, as the engine passes
  float lo[3], hi[3];
  uint32_t b[3];
  void(__cdecl* fn)(const uint8_t*, void*);
  void* user;
  uint32_t c[8];
};
static_assert(offsetof(LightQuery, fn) == 0x2c && offsetof(LightQuery, lo) == 8, "engine layout");

void __cdecl on_light(const uint8_t* l, void* user) {
  if (!readable(l + 0x68, 0x1c)) return;
  float v[7];
  std::memcpy(v, l + 0x68, sizeof v);
  const float rgb[3] = {v[4] / 255.0f, v[5] / 255.0f, v[6] / 255.0f};
  if (!(v[3] > 0) || !(rgb[0] + rgb[1] + rgb[2] > 0.02f)) return;
  ddraw11::water_lamp(v, v[3], rgb);
  float* r = static_cast<float*>(user);
  r[0] = (std::min)(r[0], v[3]), r[1] = (std::max)(r[1], v[3]);
}

// The renderer's own world pointer (d3d.ren+9419c) is set only while it draws a world scene (0x1000271e), so the tree
// comes from the scene as there: kind 1 at +0, its world part at +0x34, the world at +8 of that.
void collect_lamps(const uint8_t* scene) {
  if (!readable(scene, 0x38) || *reinterpret_cast<const uint32_t*>(scene) != 1) return;  // next world scene
  g_lamps_due = false;
  ddraw11::water_lamps_clear();
  const uintptr_t ren = reinterpret_cast<uintptr_t>(GetModuleHandleA("d3d.ren"));
  const auto* code = reinterpret_cast<const uint8_t*>(ren + kLightQueryRva);
  if (!ren || !readable(code, sizeof kLightQueryBytes) || std::memcmp(code, kLightQueryBytes, sizeof kLightQueryBytes) != 0) {
    CORE_LOG("sun_clock: map lights: other renderer code, none read");
    return;
  }
  const uint8_t* part = *reinterpret_cast<uint8_t* const*>(scene + 0x34);
  uint8_t* world = readable(part, 12) ? *reinterpret_cast<uint8_t* const*>(part + 8) : nullptr;
  if (!world || !readable(world + 0x6c, 4)) {
    CORE_LOG("sun_clock: map lights: no world in the scene (part %p, world %p), none read", part, world);
    return;
  }
  uint8_t* tree = world + 0x6c;
  const uintptr_t* vt = *reinterpret_cast<uintptr_t* const*>(tree);
  if (!readable(vt, 12) || !readable(reinterpret_cast<const void*>(vt[2]), 1)) {
    CORE_LOG("sun_clock: map lights: light tree %p has no query, none read", tree);
    return;
  }
  float r[2] = {1e9f, 0};
  LightQuery q = {};
  q.kind = 1, q.fn = &on_light, q.user = r;
  for (int k = 0; k < 3; ++k) q.lo[k] = -1e6f, q.hi[k] = 1e6f;
  reinterpret_cast<void(__thiscall*)(void*, LightQuery*)>(vt[2])(tree, &q);
  CORE_LOG("sun_clock: map lights %zu, radius %.0f..%.0f", ddraw11::water_lamps(), r[0], r[1]);
}

// First scene of a world: does it get our sun.
void decide() {
  float* dir = rs_vec(kSunDir);
  float* col = rs_vec(kSunColor);
  if (!readable(dir, 12) || !readable(col, 12)) {
    g_active = false;
    return;
  }
  std::memcpy(g_orig_dir, dir, 12);
  std::memcpy(g_orig_color, col, 12);
  const sr::FixedSun none = {"", 0, 0};
  const bool listed = sr::find_fixed(kNoBakedSun, static_cast<int>(sizeof kNoBakedSun / sizeof kNoBakedSun[0]),
                                     auto_load::world_name(), none).world[0] != 0;
  const bool sun_off = (col[0] == 0 && col[1] == 0 && col[2] == 0) || listed;
  float n[3] = {-1, -1, -1};
  uint8_t* props = g_props;
  const bool got = props && readable(props + kNightScale, 12);
  if (got) std::memcpy(n, props + kNightScale, 12);
  // Day and night maps: a night scale other than white (the 24 dungeons and interiors keep 255 255 255 = 1.0);
  // cshell skips its own day/night when it is 0.
  const bool day_night = got && !(n[0] == 0 && n[1] == 0 && n[2] == 0) && !(n[0] >= 1 && n[1] >= 1 && n[2] >= 1);
  g_day_night = day_night;
  g_active = (g_on || g_fixed) && sun_off && day_night;
  if (g_active && !g_on) {
    const char* world = auto_load::world_name();
    const sr::FixedSun f = sr::find_fixed(kFixedSuns, static_cast<int>(sizeof kFixedSuns / sizeof kFixedSuns[0]),
                                          world, kFixedDefault);
    float toward[3];
    sr::fixed_toward(f.az_deg, f.elev_deg, g_fixed_lo, g_fixed_hi, toward);
    sr::engine_dir(toward, g_fixed_dir);
    CORE_LOG("sun_clock: fixed sun for \"%s\": %s heading %.1f deg, glare height %.1f -> toward %.3f %.3f %.3f "
             "(F5.6z)", world, f.world[0] ? "sky glare" : "no glare, default", f.az_deg, f.elev_deg, toward[0],
             toward[1], toward[2]);
  }
  g_was_moon = false;
  g_user_off = false;  // F2 lasts until the next world load (session 1: an F2 at night hid the sun all session)
  g_stepper = sr::SunStepper{};
  g_last_step = -1000;
  CORE_LOG("sun_clock: world start: engine sun dir %.3f %.3f %.3f color %.1f %.1f %.1f, night scale %.3f %.3f %.3f "
           "%s-> our sun %s%s", dir[0], dir[1], dir[2], col[0], col[1], col[2], n[0], n[1], n[2],
           listed ? "(listed without a baked sun) " : "",
           g_active ? (g_on ? "on (clock)" : "on (fixed)") : "off", g_on || g_fixed ? "" : " (SunClock=0, FixedSun=0)");
  if (!g_active) {  // closed maps (no day and night, D451): no sun on their water, the lamps shine on it
    ddraw11::WorldSun ws;
    // BOOTCAMP is the one map under the sky without day and night.
    const bool closed = got && !day_night && core::water_reflect::texture_key(auto_load::world_name()) != "bootcamp";
    ws.none = closed;
    g_lamps_due = closed;
    CORE_LOG("sun_clock: water light: %s", closed ? "lamps (closed map)" : "sun");
    ddraw11::set_world_sun(ws);
  }
}

void clock_step_hour() {
  HMODULE cs = GetModuleHandleA("cshell.dll");
  if (!cs) return;
  const uint8_t* fn = reinterpret_cast<const uint8_t*>(cs) + kClockTotalRva;
  const uint8_t* slot = reinterpret_cast<const uint8_t*>(cs) + kClockPtrRva;
  uint8_t* clock = readable(slot, 4) ? *reinterpret_cast<uint8_t* const*>(slot) : nullptr;
  if (!readable(clock, 0x3c) || !readable(fn, sizeof kClockTotalHead) ||
      std::memcmp(fn, kClockTotalHead, sizeof kClockTotalHead) != 0) {
    CORE_LOG("sun_clock: clock step refused (clock or cshell 0x10054990 not as expected)");
    return;
  }
  int32_t h;
  std::memcpy(&h, clock + 0x38, 4);
  h = (h + 1) % 24;
  std::memcpy(clock + 0x38, &h, 4);
  reinterpret_cast<void(__fastcall*)(uint8_t*)>(const_cast<uint8_t*>(fn))(clock);
  CORE_LOG("sun_clock: key: clock moved to %02d h", h);
}

void put_back() {
  float* dir = rs_vec(kSunDir);
  float* col = rs_vec(kSunColor);
  if (!g_wrote || !readable(dir, 12) || !readable(col, 12)) return;
  std::memcpy(dir, g_orig_dir, 12);
  std::memcpy(col, g_orig_color, 12);
  g_wrote = false;
}

void on_scene(uint8_t* scene) {
  if (InterlockedExchange(&g_toggle_req, 0)) {
    g_user_off = !g_user_off;
    if (g_user_off) put_back(), send_world_sun_off();
    g_stepper = sr::SunStepper{};
    g_last_step = -1000;
    Beep(g_user_off ? 440 : 880, 120);  // low = off, high = on
    CORE_LOG("sun_clock: key: our sun %s", g_user_off ? "off (engine's own)" : "on");
  }
  if (InterlockedExchange(&g_step_req, 0)) clock_step_hour();
  if (g_world_new) {
    g_world_new = false;
    g_lamps_due = false;
    decide();
  }
  if (g_lamps_due) collect_lamps(scene);
  if (!g_active || g_user_off) {
    send_world_sun_off();
    return;
  }
  int h, m, s;
  if (!read_clock(&h, &m, &s)) return;
  if (InterlockedExchange(&g_hold_req, 0)) {
    g_hold = !g_hold;
    g_hold_h = h, g_hold_m = m, g_hold_s = s;
    Beep(g_hold ? 660 : 990, 120);
    CORE_LOG("sun_clock: key: sun %s at %02d:%02d:%02d", g_hold ? "held" : "free", h, m, s);
  }
  if (!g_on) {
    // Fixed sun (D276): one direction at every hour; color and shadows x the weight (1 day, FixedSunNight at night).
    const float w = sr::fixed_weight(h, m, g_fixed_night);
    const float col[3] = {g_color[0] * g_strength * w, g_color[1] * g_strength * w, g_color[2] * g_strength * w};
    std::memcpy(rs_vec(kSunDir), g_fixed_dir, 12);
    std::memcpy(rs_vec(kSunColor), col, 12);
    std::memcpy(g_last_dir, g_fixed_dir, 12);
    std::memcpy(g_last_color, col, 12);
    g_wrote = true;
    ++g_scenes;
    g_moon_now = 0.0f;
    if (g_world_sun) {
      ddraw11::WorldSun ws;
      ws.on = true;
      for (int k = 0; k < 3; ++k) ws.toward[k] = -g_fixed_dir[k], ws.rgb[k] = col[k] / 255.0f;
      // Always the sun term (wdir.w 1): at night the same light x w, the ambient raised to match (day_ambient).
      ws.day = 1.0f;
      ws.ambient = sr::day_ambient(w, g_amb_day);
      ws.smooth = g_smooth, ws.tol = g_smooth_tol, ws.crease_deg = g_smooth_crease, ws.check = g_normal_check;
      g_day_amb = ws.ambient;
      ddraw11::set_world_sun(ws);
      g_ws_sent = true;
    }
    if (w != g_last_step) {
      CORE_LOG("sun_clock: fixed sun %02d:%02d weight %.3f, color %.1f %.1f %.1f, ambient %.2f", h, m, w, col[0],
               col[1], col[2], static_cast<float>(g_day_amb));
      g_last_step = w;
    }
    return;
  }
  if (g_hold) h = g_hold_h, m = g_hold_m, s = g_hold_s;
  // The light is the sun by day and the moon at night (F5.6b2b, D251, D256): never both (core::sun_rule::moon_weight).
  const float sun_arc = sr::arc_deg(g_path, h, m, s);
  const float sun_w = (sun_arc < 0 || sun_arc > 180 ? 0.0f : 1.0f) * sr::day_weight(h, m);
  const float moon_w = g_moon_on ? sr::moon_weight(h, m) : 0.0f;
  const bool moon = sun_w <= 0 && moon_w > 0;
  g_moon_now = moon ? moon_w : 0.0f;
  if (moon != g_was_moon) {
    CORE_LOG("sun_clock: %02d:%02d light is now the %s", h, m, moon ? "moon" : "sun");
    g_was_moon = moon;
  }
  const float arc = moon ? sr::moon_arc_deg(g_path, h, m, s) : sun_arc;
  const float step = sr::arc_step(arc, g_step_deg);
  float toward[3], target[3], dir[3];
  sr::sun_toward(g_path, step, toward);
  sr::engine_dir(toward, target);
  // No light (dusk before the moon, dawn after it, or moon off): the engine's own direction stays (D178).
  if (!moon && (arc < 0 || arc > 180)) std::memcpy(target, g_orig_dir, 12);
  sr::stepper_update(g_stepper, target, now_ms(), g_blend_ms, dir);
  const float w = moon ? moon_w * g_moon_strength : sun_w * g_strength;
  const float* base = moon ? g_moon_color : g_color;
  const float col[3] = {base[0] * w, base[1] * w, base[2] * w};
  std::memcpy(rs_vec(kSunDir), dir, 12);
  std::memcpy(rs_vec(kSunColor), col, 12);
  std::memcpy(g_last_dir, dir, 12);
  std::memcpy(g_last_color, col, 12);
  g_wrote = true;
  ++g_scenes;
  if (g_world_sun) {
    const float day = sr::day_weight(h, m);
    ddraw11::WorldSun ws;
    ws.on = true;
    for (int k = 0; k < 3; ++k) ws.toward[k] = -dir[k], ws.rgb[k] = col[k] / 255.0f;
    // The shader's light weight (wdir.w): the sun's day weight, or the moon's at night; its ambient scale likewise.
    ws.day = moon ? moon_w : day;
    ws.ambient = moon ? sr::day_ambient(moon_w, g_amb_night) : sr::day_ambient(day, g_amb_day);
    ws.smooth = g_smooth, ws.tol = g_smooth_tol, ws.crease_deg = g_smooth_crease, ws.check = g_normal_check;
    // Characters and props keep their full ambient at night (D257): the moon only adds to them, so the night ground
    // factor (ShadowNight) does not stack with a lower ambient (Copa 0:00: tree in shade 9.4 -> 3.2 with it).
    g_day_amb = moon ? 1.0f : ws.ambient;
    ddraw11::set_world_sun(ws);
    g_ws_sent = true;
  }
  if (step != g_last_step) {
    // Every step (one line per 0.25 deg, ~2 s of play): F5.6b2d ties light changes to sun steps.
    if (g_last_step != -1000)
      CORE_LOG("sun_clock: step %02d:%02d:%02d arc %.2f deg (day weight %.3f)", h, m, s, step, sr::day_weight(h, m));
    if (g_last_step == -1000 || std::fabs(step - g_last_step) >= 15 ||
        std::floor(step / 15) != std::floor(g_last_step / 15))
      CORE_LOG("sun_clock: %02d:%02d arc %.0f deg, dir %.3f %.3f %.3f, color %.1f %.1f %.1f (day weight %.2f)", h, m,
               step, target[0], target[1], target[2], col[0], col[1], col[2], sr::day_weight(h, m));
    g_last_step = step;
  }
}

// A world ends (the renderer builds the next context): put the engine's own sun back if ours is still there, so
// the next world's rule sees what its map set.
void on_context(uint8_t*, uint8_t*) {
  g_world_new = true;
  send_world_sun_off();
  if (!g_wrote) return;
  g_wrote = false;
  float* dir = rs_vec(kSunDir);
  float* col = rs_vec(kSunColor);
  if (!readable(dir, 12) || !readable(col, 12)) return;
  if (same3(dir, g_last_dir) && same3(col, g_last_color)) {
    std::memcpy(dir, g_orig_dir, 12);
    std::memcpy(col, g_orig_color, 12);
    CORE_LOG("sun_clock: new world: engine sun put back to dir %.3f %.3f %.3f color %.1f %.1f %.1f (after %u scenes)",
             dir[0], dir[1], dir[2], col[0], col[1], col[2], g_scenes);
  } else {
    CORE_LOG("sun_clock: new world: engine sun already set by the engine (kept)");
  }
  g_scenes = 0;
}

void parse_color(const std::string& s, float out[3]) {
  float r, g, b;
  if (std::sscanf(s.c_str(), "%f , %f , %f", &r, &g, &b) == 3) out[0] = r, out[1] = g, out[2] = b;
}

}  // namespace

float day_ambient() { return g_day_amb; }
float moon_weight() { return g_moon_now; }
bool day_night_world() { return g_day_night; }

void install() {
  g_on = core::ini::get_int("Render", "SunClock", 0) != 0;
  g_fixed = core::ini::get_int("Render", "FixedSun", 1) != 0;
  g_fixed_night = core::ini::get_int("Render", "FixedSunNight", 75) / 100.0f;
  g_fixed_lo = static_cast<float>(core::ini::get_int("Render", "FixedSunLow", 30));
  g_fixed_hi = static_cast<float>(core::ini::get_int("Render", "FixedSunHigh", 65));
  CORE_LOG("sun_clock: fixed sun %s (night %.2f, height %.0f..%.0f deg) (F5.6z)", g_fixed && !g_on ? "on" : "off",
           g_fixed_night, g_fixed_lo, g_fixed_hi);
  parse_color(core::ini::get_str("Render", "SunColor", "255,240,215"), g_color);
  g_strength = core::ini::get_int("Render", "SunStrength", 60) / 100.0f;
  g_path.rise_h = static_cast<float>(core::ini::get_int("Render", "SunRise", 5));
  g_path.set_h = static_cast<float>(core::ini::get_int("Render", "SunSet", 18));
  g_path.max_elev_deg = static_cast<float>(core::ini::get_int("Render", "SunHigh", 65));
  g_path.tilt_z = core::ini::get_int("Render", "SunTiltZ", 1) < 0 ? -1.0f : 1.0f;
  g_path.min_elev_deg = static_cast<float>(core::ini::get_int("Render", "SunLow", 20));
  g_blend_ms = core::ini::get_int("Render", "SunBlendMs", 1000);
  g_step_deg = core::ini::get_int("Render", "SunStep100", 25) / 100.0f;
  g_world_sun = core::ini::get_int("Render", "WorldSun", 1) != 0;
  g_amb_day = core::ini::get_int("Render", "SunAmbient", 60) / 100.0f;
  if (g_amb_day < 0) g_amb_day = 0;
  g_moon_on = core::ini::get_int("Render", "Moon", 1) != 0;
  parse_color(core::ini::get_str("Render", "MoonColor", "255,255,255"), g_moon_color);
  g_moon_strength = g_strength * core::ini::get_int("Render", "MoonStrength", 70) / 100.0f;
  g_amb_night = core::ini::get_int("Render", "MoonAmbient", 70) / 100.0f;
  if (g_amb_night < 0) g_amb_night = 0;
  CORE_LOG("sun_clock: moon %s, color %.0f %.0f %.0f x %.3f, night ambient %.2f (F5.6b2b)", g_moon_on ? "on" : "off",
           g_moon_color[0], g_moon_color[1], g_moon_color[2], g_moon_strength, g_amb_night);
  g_smooth = core::ini::get_int("Render", "WorldSunSmooth", 1) != 0;
  g_smooth_tol = core::ini::get_int("Debug", "SmoothTol10", 10) / 10.0f;
  g_smooth_crease = static_cast<float>(core::ini::get_int("Debug", "SmoothCrease", 60));
  g_normal_check = core::meters::add("world_normal_check", core::meters::Class::heavy,
                                     "world sun normals (F5.6b2e): does a world point get the same normal from every "
                                     "view? (render11 world normals check)") ||
                   core::ini::get_int("Debug", "WorldNormalCheck", 0) != 0;
  CORE_LOG("sun_clock: world sun per pixel %s, day ambient %.2f, smooth normals %s (tol %.1f, crease %.0f deg) (F5.6b2)",
           g_world_sun ? "on" : "off", g_amb_day, g_smooth ? "on" : "off", g_smooth_tol, g_smooth_crease);
  CORE_LOG("sun_clock: %s, color %.0f %.0f %.0f x %.2f, rise %.0f set %.0f high %.0f low %.0f tilt %+.0f, blend %.0f ms, step %.2f deg",
           g_on ? "on" : "off", g_color[0], g_color[1], g_color[2], g_strength, g_path.rise_h, g_path.set_h,
           g_path.max_elev_deg, g_path.min_elev_deg, g_path.tilt_z, g_blend_ms, g_step_deg);
  const std::string tk = core::meters::test_key("SunClockKey", "F2");
  const std::string sk = core::meters::test_key("ClockStepKey", "F3");
  if (!tk.empty() && core::watch_hotkey(core::parse_hotkey(tk.c_str()), &on_toggle_key))
    CORE_LOG("sun_clock: key %s switches our sun off/on", tk.c_str());
  // F3 and K serve only the archived clock sun (D279).
  if (g_on && !sk.empty() && core::watch_hotkey(core::parse_hotkey(sk.c_str()), &on_step_key))
    CORE_LOG("sun_clock: key %s moves the game clock one hour on", sk.c_str());
  const std::string hk = core::meters::test_key("SunHoldKey", "K");
  if (g_on && !hk.empty() && core::watch_hotkey(core::parse_hotkey(hk.c_str()), &on_hold_key))
    CORE_LOG("sun_clock: key %s holds the sun at its clock time / frees it", hk.c_str());
  render_backend::on_module_loaded(&on_module);
  render_attach::on_scene(&on_scene);
  render_attach::on_context(&on_context);
  render_attach::install();
}

}  // namespace mm9r::sun_clock
