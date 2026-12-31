#include "game/day_fog.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "core/day_fog.h"
#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "game/render_attach.h"
#include "game/render_backend.h"

namespace mm9r::day_fog {
namespace {

namespace df = core::day_fog;

// object.lto: the weather object's day/night check (thiscall, no arguments; run when a world starts and on one client
// message) and the server step of the game manager (thiscall, no arguments).
constexpr uintptr_t kCheckRva = 0x87820, kStepRva = 0x9b70;
constexpr uint8_t kCheckHead[7] = {0x53, 0x56, 0x57, 0x8b, 0xf9, 0x8b, 0x0d};
constexpr uint8_t kStepHead[10] = {0x83, 0xec, 0x20, 0x55, 0x56, 0x8b, 0xf1, 0x57, 0x8b, 0x0d};
// Weather object: day fog on / night fog on (thiscall; byte: 1 = at once).
constexpr uintptr_t kOnRva = 0x871a0, kOffRva = 0x87310;
constexpr uint8_t kOnHead[7] = {0x83, 0xec, 0x0c, 0x53, 0x8b, 0x5c, 0x24};
constexpr size_t kIsOn = 0x498, kOffAtNight = 0x499, kOnAtNight = 0x49a;
// Server clock object pointer; its raw hour (0..23).
constexpr uintptr_t kClockRva = 0x2a49d4;
constexpr size_t kClockSec = 0x30, kClockMin = 0x34, kClockHour = 0x38;
// Weather object: names of its two fog objects (engine string handles); object by name and class (cdecl); Fog object.
constexpr size_t kFogOnName = 0x484, kFogOffName = 0x488;
constexpr uintptr_t kFindRva = 0xd8ec0, kFogClassRva = 0x1a5ba8, kServerRva = 0x2babe8;
constexpr uint8_t kFindHead[6] = {0x8b, 0x44, 0x24, 0x04, 0x56, 0x50};
constexpr size_t kGetString = 0x90;  // server interface
constexpr size_t kFogEnabled = 0x474, kFogFar = 0x47c, kFogNear = 0x480, kFogSkyNear = 0x484, kFogSkyFar = 0x488,
                 kFogColor = 0x490;
// Game manager: list of weather objects (node: object, next; circular), their count, the current one.
constexpr size_t kList = 0xd03bc, kCount = 0xd03c4, kCurrent = 0xd0dc8;
constexpr DWORD kEveryMs = 250;

// lithtech.exe: far distance of every camera (cvar FarZ), read at 0x40f34e into the SceneDesc.
constexpr uintptr_t kFarLoad = 0x40f34e, kFarZ = 0x48b8a8;
constexpr uint8_t kFarLoadBytes[6] = {0x8b, 0x0d, 0xa8, 0xb8, 0x48, 0x00};
// d3d.ren fog: on, end, sky fog start.
constexpr uintptr_t kFogOnRva = 0x94f10, kFogEndRva = 0x902b8, kSkyStartRva = 0x94f08;

// d3d.ren 0x10017220: sends the fog to the device, right after every setting was copied from the console variables
// (0x10005ec0, in every scene), so what is written here lasts one scene.
constexpr uintptr_t kFogApplyRva = 0x17220, kFogStartRva = 0x94f0c, kSkyEndRva = 0x94f04, kFogRgbRva = 0x902ac;
constexpr uint8_t kFogApplyHead[10] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x7c, 0x89, 0x7c, 0x24, 0x08};

using VoidFn = void(__fastcall*)(uint8_t*, void*);
using SwitchFn = uint32_t(__fastcall*)(uint8_t*, void*, uint32_t);
using ApplyFn = void(__cdecl*)();
using FindFn = uint8_t*(__cdecl*)(const char*, const char*);
using GetStringFn = const char*(__cdecl*)(const void*);
VoidFn g_check_orig = nullptr, g_step_orig = nullptr;

bool g_fix = false;
float g_draw_far = 0;
ApplyFn g_apply_orig = nullptr;
uintptr_t g_apply_at = 0;
bool g_glow = true;
// Dawn and dusk: the map's two fogs and the share of the day one; none outside these hours.
struct Twilight {
  bool on = false, dusk = false;
  float w = 0;
  df::Fog night, day;
} g_twilight;
int g_test_min = 0;    // [Debug] DayFogMinute, with DayFogHour
int g_test_hour = -1;  // [Debug] DayFogHour: this hour once the world runs, to test the change in play
uint8_t* g_lto = nullptr;
bool g_refused = false;
DWORD g_last = 0;
float g_game_far = 0, g_written = 0;

template <class T>
T rd(const uint8_t* p, size_t off) {
  T v;
  std::memcpy(&v, p + off, sizeof v);
  return v;
}

bool readable(uintptr_t at, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(reinterpret_cast<const void*>(at), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return at + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

int hour() {
  const uint8_t* clock = rd<const uint8_t*>(g_lto, kClockRva);
  return clock ? rd<int32_t>(clock, kClockHour) : -1;
}

bool read_fog(const uint8_t* weather, size_t name_at, df::Fog* out) {
  const void* name = rd<const void*>(weather, name_at);
  const uint8_t* server = rd<const uint8_t*>(g_lto, kServerRva);
  if (!name || !server) return false;
  const char* text = rd<GetStringFn>(server, kGetString)(name);
  const uint8_t* fog = text ? reinterpret_cast<FindFn>(g_lto + kFindRva)(
                                  text, reinterpret_cast<const char*>(g_lto + kFogClassRva))
                            : nullptr;
  if (!fog || !fog[kFogEnabled]) return false;
  out->start = rd<float>(fog, kFogNear);
  out->end = rd<float>(fog, kFogFar);
  out->sky_start = rd<float>(fog, kFogSkyNear);
  out->sky_end = rd<float>(fog, kFogSkyFar);
  for (int i = 0; i < 3; ++i) out->rgb[i] = rd<float>(fog, kFogColor + 4 * i);
  return true;
}

// Day share now; the clock runs on while the fogs are read only now and then.
float weight_now(int* h) {
  const uint8_t* clock = rd<const uint8_t*>(g_lto, kClockRva);
  *h = g_test_hour >= 0 ? g_test_hour : hour();
  if (!clock || *h < 0) return 0;
  return g_test_hour >= 0 ? df::day_weight(*h, g_test_min, 0)
                          : df::day_weight(*h, rd<int32_t>(clock, kClockMin), rd<int32_t>(clock, kClockSec));
}

void read_twilight(const uint8_t* weather) {
  int h;
  const float w = weight_now(&h);
  Twilight t;
  const bool off_at_night = weather[kOffAtNight] != 0;
  if (w > 0 && w < 1 && (off_at_night || weather[kOnAtNight])) {
    t.on = read_fog(weather, off_at_night ? kFogOnName : kFogOffName, &t.day) &&
           read_fog(weather, off_at_night ? kFogOffName : kFogOnName, &t.night);
    t.dusk = h >= 12;
    t.w = w;
  }
  if (t.on != g_twilight.on)
    CORE_LOG("day_fog: %s, day share %.2f", t.on ? (t.dusk ? "dusk starts" : "dawn starts") : "dawn or dusk over", w);
  g_twilight = t;
}

void __cdecl apply_detour() {
  if (g_twilight.on) {
    auto* ren = reinterpret_cast<uint8_t*>(g_apply_at - kFogApplyRva);
    const df::Fog f = df::blend(g_twilight.night, g_twilight.day, g_twilight.w,
                                g_glow ? (g_twilight.dusk ? &df::kDusk : &df::kDawn) : nullptr);
    if (rd<int32_t>(ren, kFogOnRva)) {
      std::memcpy(ren + kFogStartRva, &f.start, 4);
      std::memcpy(ren + kFogEndRva, &f.end, 4);
      std::memcpy(ren + kSkyStartRva, &f.sky_start, 4);
      std::memcpy(ren + kSkyEndRva, &f.sky_end, 4);
      for (int i = 0; i < 3; ++i) {
        const int32_t c = static_cast<int32_t>(f.rgb[i] + 0.5f);
        std::memcpy(ren + kFogRgbRva + 4 * i, &c, 4);
      }
    }
  }
  g_apply_orig();
}

void on_attach(uint8_t*) {
  g_apply_at = 0;
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA("d3d.ren"));
  if (base && core::hook::install(base + kFogApplyRva, kFogApplyHead, reinterpret_cast<void*>(&apply_detour),
                                  reinterpret_cast<void**>(&g_apply_orig), "d3d.ren fog to the device (day_fog)"))
    g_apply_at = base + kFogApplyRva;
}

void on_term() {
  if (g_apply_at) core::hook::remove(g_apply_at, "d3d.ren fog to the device (day_fog)");
  g_apply_at = 0;
}

void apply(uint8_t* weather, int h, const char* why) {
  const df::Switch s = df::decide(weather[kIsOn] != 0, weather[kOffAtNight] != 0, weather[kOnAtNight] != 0, h);
  if (s == df::Switch::none) return;
  const bool on = s == df::Switch::on;
  CORE_LOG("day_fog: %s, hour %d: %s fog", why, h, on ? "day" : "night");
  reinterpret_cast<SwitchFn>(g_lto + (on ? kOnRva : kOffRva))(weather, nullptr, 1);
}

void __fastcall check_detour(uint8_t* weather, void*) {
  g_twilight = Twilight();
  g_last = 0;
  apply(weather, hour(), "world start");
}

void __fastcall step_detour(uint8_t* mgr, void* edx) {
  g_step_orig(mgr, edx);
  if (g_twilight.on) {
    int h;
    const float w = weight_now(&h);
    if (w > 0 && w < 1) g_twilight.w = w;
  }
  const DWORD now = GetTickCount();
  if (now - g_last < kEveryMs) return;
  g_last = now;
  uint8_t* current = rd<uint8_t*>(mgr, kCurrent);
  const int count = rd<int32_t>(mgr, kCount);
  if (!current || count <= 0) {
    g_twilight = Twilight();
    return;
  }
  // Only an object still in the manager's list: the pointer to the current one outlives its world.
  const uint8_t* node = rd<const uint8_t*>(mgr, kList);
  for (int i = 0; node && i < count; ++i, node = rd<const uint8_t*>(node, 4))
    if (rd<uint8_t*>(node, 0) == current) {
      apply(current, g_test_hour >= 0 ? g_test_hour : hour(), "clock");
      read_twilight(current);
      return;
    }
  g_twilight = Twilight();
}

// object.lto can be loaded again (even at the same address): hooked whenever its code is the game's own.
void attach_lto() {
  auto* lto = reinterpret_cast<uint8_t*>(GetModuleHandleA("object.lto"));
  if (!lto || g_refused || std::memcmp(lto + kCheckRva, kCheckHead, sizeof kCheckHead) != 0) return;
  if (g_lto) {
    core::hook::remove(reinterpret_cast<uintptr_t>(g_lto) + kCheckRva, "object.lto day/night fog check (day_fog)");
    core::hook::remove(reinterpret_cast<uintptr_t>(g_lto) + kStepRva, "object.lto server step (day_fog)");
  }
  g_lto = lto;
  const uintptr_t base = reinterpret_cast<uintptr_t>(lto);
  g_twilight = Twilight();
  if (std::memcmp(lto + kFindRva, kFindHead, sizeof kFindHead) != 0 ||
      std::memcmp(lto + kFogClassRva, "Fog", 4) != 0 ||
      std::memcmp(lto + kOnRva, kOnHead, sizeof kOnHead) != 0 ||
      std::memcmp(lto + kOffRva, kOnHead, sizeof kOnHead) != 0 ||
      !core::hook::install(base + kCheckRva, kCheckHead, reinterpret_cast<void*>(&check_detour),
                           reinterpret_cast<void**>(&g_check_orig), "object.lto day/night fog check (day_fog)") ||
      !core::hook::install(base + kStepRva, kStepHead, reinterpret_cast<void*>(&step_detour),
                           reinterpret_cast<void**>(&g_step_orig), "object.lto server step (day_fog)")) {
    g_refused = true;
    CORE_LOG("day_fog: object.lto is not the known build, fog left to the game");
  }
}

void on_module(HMODULE, const char* name) {
  const size_t n = name ? std::strlen(name) : 0;
  if (n >= 10 && _stricmp(name + n - 10, "object.lto") == 0) attach_lto();
}

void on_scene(uint8_t*) {
  if (g_fix) attach_lto();
  if (g_draw_far <= 0) return;
  const auto* ren = reinterpret_cast<const uint8_t*>(GetModuleHandleA("d3d.ren"));
  if (!ren) return;
  float* far_now = reinterpret_cast<float*>(kFarZ);
  if (*far_now != g_written) g_game_far = *far_now;  // the game set a new one
  // The renderer still holds the last scene's fog: at dawn and dusk the sky shows through, so the land goes on.
  const float want = g_twilight.on && g_apply_at ? (g_draw_far > g_game_far ? g_draw_far : g_game_far) : df::far_z(g_game_far, rd<int32_t>(ren, kFogOnRva) != 0, rd<float>(ren, kFogEndRva),
                               rd<float>(ren, kSkyStartRva), g_draw_far);
  if (want == *far_now) return;
  CORE_LOG("day_fog: far distance %.0f -> %.0f (the game's %.0f; fog %d end %.0f, sky fog from %.0f)", *far_now, want,
           g_game_far, rd<int32_t>(ren, kFogOnRva), rd<float>(ren, kFogEndRva), rd<float>(ren, kSkyStartRva));
  *far_now = g_written = want;
}

}  // namespace

void install() {
  g_fix = core::ini::get_bool("Fixes", "DayFog", true);
  g_draw_far = static_cast<float>(std::clamp(core::ini::get_int("Render", "DrawFar", 20000), 0, 100000));
  if (g_draw_far > 0 && (!readable(kFarLoad, sizeof kFarLoadBytes) || !readable(kFarZ, 4) ||
                         std::memcmp(reinterpret_cast<const void*>(kFarLoad), kFarLoadBytes,
                                     sizeof kFarLoadBytes) != 0)) {
    CORE_LOG("day_fog: lithtech.exe is not the known build, far distance left to the game");
    g_draw_far = 0;
  }
  g_test_hour = core::ini::get_int("Debug", "DayFogHour", -1);
  g_test_min = core::ini::get_int("Debug", "DayFogMinute", 0);
  g_glow = core::ini::get_bool("Render", "TwilightGlow", true);
  CORE_LOG("day_fog: fog by the clock %s ([Fixes] DayFog), clear sky far distance %.0f ([Render] DrawFar)",
           g_fix ? "on" : "off", g_draw_far);
  if (!g_fix && g_draw_far <= 0) return;
  if (g_fix) {
    render_backend::on_module_loaded(&on_module);
    render_attach::on_attach(&on_attach);
    render_attach::on_term(&on_term);
  }
  render_attach::on_scene(&on_scene);
  render_attach::install();
}

}  // namespace mm9r::day_fog
