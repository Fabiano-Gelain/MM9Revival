#include "game/party_light.h"

#include <windows.h>

#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/frame_stats.h"
#include "core/hook.h"
#include "core/hotkey.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/meters.h"
#include "core/party_light.h"
#include "ddraw11/ddraw11.h"
#include "game/render_backend.h"

namespace mm9r::party_light {
namespace {

namespace pl = core::party_light;

// cshell.dll HUD update (HUD vtable 0x100bf3f0 slot 2, thiscall, no stack arguments): shows the Torchlight icon
// (HUD +0x2b4) from the members' effect (6, 0x2a) (decompile). First 11 bytes checked: sub esp,0x228; push ebx;
// push ebp; push edi; mov edi,ecx.
constexpr uintptr_t kHudUpdateRva = 0x1cd50;
constexpr uint8_t kHudUpdateHead[11] = {0x81, 0xec, 0x28, 0x02, 0x00, 0x00, 0x53, 0x55, 0x57, 0x8b, 0xf9};
// Party (DAT_100d9f38): members at +4 + 4 i (FUN_10053670, i < 4), count +0x60. Game clock object DAT_100d9f40:
// time at +0x28 (FUN_10054980; effect expiries are in this clock).
constexpr uintptr_t kPartyRva = 0xd9f38, kClockRva = 0xd9f40;
constexpr size_t kPartyMembers = 4, kPartyCount = 0x60, kClockTime = 0x28;
constexpr int kMaxMembers = 4;

using HudUpdateFn = uint32_t(__fastcall*)(void*, void*);
HudUpdateFn g_orig = nullptr;
uintptr_t g_cshell = 0;
bool g_meter = false;
// [Render] PartyLight (D401: on by default since user session 3), key [Debug] PartyLightKey (T); the light's
// look from the INI (radius percent of the rank radius, strength percent, color, falloff, drop, facing share).
bool g_light = false;
volatile LONG g_light_on = 1;
ddraw11::PartyLight g_tpl = {};
float g_radius_scale = 1.0f;
int g_force_rank = 0;     // [Debug] PartyLightRank: 1..4 = this rank whatever the game holds (A/B), 0 = the game's
bool g_fed_on = false;    // what the renderer has now
float g_fed_radius = 0;

uint32_t g_hash = 0;      // all members' effect lists, to log them again on change
int32_t g_amount = -1;    // party Torchlight (largest member amount), -1 = not read yet
uint64_t g_samples = 0;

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

uint32_t fnv(uint32_t h, const void* p, size_t n) {
  const uint8_t* b = static_cast<const uint8_t*>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619u;
  return h;
}

int32_t game_time() {
  const uint8_t* clk = *reinterpret_cast<uint8_t* const*>(g_cshell + kClockRva);
  return readable(clk, kClockTime + 4) ? rd<int32_t>(clk, kClockTime) : -1;
}

// The renderer's party light from the party's Torchlight amount (rank, D396).
void feed(int32_t amount) {
  if (!g_light) return;
  const int rank = g_force_rank > 0 ? g_force_rank : amount;
  const bool on = g_light_on && rank > 0;
  const float radius = on ? pl::radius_for(rank) * g_radius_scale : 0.0f;
  if (on == g_fed_on && radius == g_fed_radius) return;
  ddraw11::PartyLight p = g_tpl;
  p.on = on;
  p.radius = radius;
  ddraw11::set_party_light(p);
  g_fed_on = on, g_fed_radius = radius;
  CORE_LOG("party_light: renderer light %s at frame %u: rank %d (amount %d%s), radius %.0f, color %.2f %.2f %.2f, "
           "atten %.2f, drop %.0f, facing %.2f", on ? "ON" : "off", core::frame_stats::frames(), rank, amount,
           g_force_rank > 0 ? ", forced" : "", radius, p.color[0], p.color[1], p.color[2], p.atten, p.drop, p.nshare);
}

void sample() {
  const uint8_t* party = *reinterpret_cast<uint8_t* const*>(g_cshell + kPartyRva);
  if (!readable(party, kPartyCount + 4)) return;
  int n = rd<int32_t>(party, kPartyCount);
  if (n < 0) return;
  if (n > kMaxMembers) n = kMaxMembers;
  const uint8_t* mem[kMaxMembers] = {};
  int32_t cnt[kMaxMembers] = {};
  uint32_t h = 2166136261u;
  int32_t best = 0;
  int best_i = -1;
  pl::Torch best_t;
  for (int i = 0; i < n; ++i) {
    mem[i] = rd<const uint8_t*>(party, kPartyMembers + size_t(i) * 4);
    if (!readable(mem[i], pl::kEffectCount + 4)) {
      mem[i] = nullptr;
      continue;
    }
    cnt[i] = rd<int32_t>(mem[i], pl::kEffectCount);
    if (cnt[i] < 0 || cnt[i] > pl::kMaxEffects) cnt[i] = 0;
    h = fnv(h, &cnt[i], 4);
    h = fnv(h, mem[i] + pl::kEffects, size_t(cnt[i]) * pl::kEffectSize);
    const pl::Torch t = pl::member_torch(mem[i] + pl::kEffects, cnt[i]);
    if (t.amount > best || best_i < 0 && t.entries > 0) best = t.amount, best_i = i, best_t = t;
  }
  ++g_samples;
  feed(best);
  if (!g_meter) {
    g_amount = best;
    return;
  }
  if (h != g_hash) {
    g_hash = h;
    CORE_LOG("party_light: effects at frame %u, game time %d, members %d", core::frame_stats::frames(), game_time(), n);
    for (int i = 0; i < n; ++i) {
      if (!mem[i]) continue;
      for (int32_t k = 0; k < cnt[i]; ++k) {
        pl::Effect e;
        std::memcpy(&e, mem[i] + pl::kEffects + size_t(k) * pl::kEffectSize, sizeof e);
        CORE_LOG("party_light:   member %d (%p) effect %d: type %d id %d (0x%x) +8 %d +c %d expiry %d amount %d +18 %d "
                 "+1c %d", i, static_cast<const void*>(mem[i]), int(k), e.type, e.id, e.id, e.f08, e.f0c, e.expiry,
                 e.amount, e.f18, e.f1c);
      }
    }
  }
  if (best != g_amount) {
    CORE_LOG("party_light: Torchlight %s at frame %u: amount %d (member %d, %d entries, expiry %d, game time %d)",
             best > 0 ? "ON" : "off", core::frame_stats::frames(), best, best_i, best_t.entries, best_t.first.expiry,
             game_time());
    g_amount = best;
  }
}

void light_key() {
  const LONG v = InterlockedXor(&g_light_on, 1) ^ 1;
  CORE_LOG("party_light: light %s (key)", v ? "on" : "off");
}

}  // namespace
namespace {

uint32_t __fastcall hud_update_detour(void* hud, void* edx) {
  const uint32_t r = g_orig(hud, edx);
  sample();
  return r;
}

void on_module(HMODULE m, const char* name) {
  const size_t n = std::strlen(name);
  if (n < 10 || _stricmp(name + n - 10, "cshell.dll") != 0) return;
  const uintptr_t base = reinterpret_cast<uintptr_t>(m);
  if (base == g_cshell) return;
  g_cshell = base;
  g_hash = 0, g_amount = -1;
  core::hook::install(base + kHudUpdateRva, kHudUpdateHead, reinterpret_cast<void*>(&hud_update_detour),
                      reinterpret_cast<void**>(&g_orig), "cshell HUD update (party_light)");
}

}  // namespace

void install() {
  g_meter = core::meters::add("party_light", core::meters::Class::light,
                              "Torchlight state: party effect lists (type, id, expiry, amount) on change, Torchlight "
                              "start/stop");
  g_light = render_backend::ours() && core::ini::get_int("Render", "PartyLight", 1) != 0;
  if (g_light) {
    g_radius_scale = std::max(0, core::ini::get_int("Render", "PartyLightRadius", 400)) / 100.0f;
    const float strength = std::max(0, core::ini::get_int("Render", "PartyLightStrength", 100)) / 100.0f;
    int rgb[3] = {255, 180, 80};
    std::sscanf(core::ini::get_str("Render", "PartyLightColor", "255,180,80").c_str(), "%d,%d,%d", &rgb[0], &rgb[1],
                &rgb[2]);
    for (int k = 0; k < 3; ++k) g_tpl.color[k] = std::clamp(rgb[k], 0, 255) / 255.0f * strength;
    g_tpl.atten = std::max(0, core::ini::get_int("Render", "PartyLightAtten", 50)) / 100.0f;
    g_tpl.drop = static_cast<float>(core::ini::get_int("Render", "PartyLightDrop", 0));
    g_tpl.nshare = std::clamp(core::ini::get_int("Render", "PartyLightFacing", 0), 0, 100) / 100.0f;
    g_force_rank = std::clamp(core::ini::get_int("Debug", "PartyLightRank", 0), 0, 4);
    const std::string k = core::meters::test_key("PartyLightKey", "T");
    core::watch_hotkey(core::parse_hotkey(k.c_str()), &light_key);
    CORE_LOG("party_light: light on (key %s), radius %d%%, strength %.0f%%, color %d %d %d, atten %.2f, drop %.0f, "
             "facing %.2f, rank %s", k.c_str(), int(g_radius_scale * 100 + 0.5f), strength * 100, rgb[0], rgb[1],
             rgb[2], g_tpl.atten, g_tpl.drop, g_tpl.nshare, g_force_rank ? "forced" : "from the game");
  }
  if (!g_meter && !g_light) return;
  render_backend::on_module_loaded(&on_module);
}

}  // namespace mm9r::party_light
