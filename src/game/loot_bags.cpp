#include "game/loot_bags.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/loot_fade.h"
#include "game/render_attach.h"
#include "game/render_backend.h"

namespace mm9r::loot_bags {
namespace {

// object.lto, thiscall without arguments: update of chests and bags; "the player is too far, remove it".
constexpr uintptr_t kUpdateRva = 0x7a150, kFarRva = 0x7a0d0;
constexpr uint8_t kUpdateHead[17] = {0x83, 0xec, 0x10, 0x56, 0x8b, 0xf1, 0xe8, 0x05, 0x27,
                                     0x04, 0x00, 0x8a, 0x86, 0x88, 0x04, 0x00, 0x00};
constexpr uint8_t kFarHead[9] = {0x8a, 0x81, 0x8a, 0x04, 0x00, 0x00, 0x83, 0xec, 0x18};
// Object color (thiscall; r, g, b, a): get, set.
constexpr uintptr_t kGetColorRva = 0xbcf20, kSetColorRva = 0xbcf50;
constexpr uint8_t kColorHead[8] = {0x8b, 0x44, 0x24, 0x10, 0x8b, 0x54, 0x24, 0x0c};
constexpr uintptr_t kServerRva = 0x2babe8;  // server interface pointer
constexpr size_t kGetFrameTime = 0x2c, kFadingIn = 0x488;

using UpdateFn = uint32_t(__fastcall*)(uint8_t*, void*);
using FarFn = uint8_t(__fastcall*)(uint8_t*, void*);
using GetColorFn = uint8_t(__fastcall*)(uint8_t*, void*, float*, float*, float*, float*);
using SetColorFn = uint8_t(__fastcall*)(uint8_t*, void*, float, float, float, float);
using FrameTimeFn = float(__cdecl*)();
UpdateFn g_update_orig = nullptr;
FarFn g_far_orig = nullptr;

uint8_t* g_lto = nullptr;
bool g_refused = false;
// Log only: bags kept (last ones, so each is told once) and the fade being timed.
const uint8_t* g_kept[64] = {};
unsigned g_kept_count = 0;
const uint8_t* g_timed = nullptr;
DWORD g_timed_from = 0;

template <class T>
T rd(const uint8_t* p, size_t off) {
  T v;
  std::memcpy(&v, p + off, sizeof v);
  return v;
}

uint32_t __fastcall update_detour(uint8_t* bag, void* edx) {
  if (!bag[kFadingIn]) return g_update_orig(bag, edx);
  float r = 0, g = 0, b = 0, a = 0;
  const uint8_t* server = rd<const uint8_t*>(g_lto, kServerRva);
  if (server && reinterpret_cast<GetColorFn>(g_lto + kGetColorRva)(bag, nullptr, &r, &g, &b, &a)) {
    if (a <= 0) {
      g_timed = bag;
      g_timed_from = GetTickCount();
    }
    const float to = core::loot_fade::before_update(a, rd<FrameTimeFn>(server, kGetFrameTime)());
    if (to > a) reinterpret_cast<SetColorFn>(g_lto + kSetColorRva)(bag, nullptr, r, g, b, to);
  }
  const uint32_t result = g_update_orig(bag, edx);
  if (g_timed == bag && !bag[kFadingIn]) {
    CORE_LOG("loot_bags: bag %p shown after %lu ms", bag, GetTickCount() - g_timed_from);
    g_timed = nullptr;
  }
  return result;
}

uint8_t __fastcall far_detour(uint8_t* bag, void* edx) {
  if (!g_far_orig(bag, edx)) return 0;
  for (const uint8_t* k : g_kept)
    if (k == bag) return 0;
  g_kept[g_kept_count++ % 64] = bag;
  CORE_LOG("loot_bags: bag %p kept, player 960 units or more away (%u so far)", bag, g_kept_count);
  return 0;
}

// object.lto can be loaded again (even at the same address): hooked whenever its code is the game's own.
void attach_lto() {
  auto* lto = reinterpret_cast<uint8_t*>(GetModuleHandleA("object.lto"));
  if (!lto || g_refused || std::memcmp(lto + kUpdateRva, kUpdateHead, sizeof kUpdateHead) != 0) return;
  if (g_lto) {
    core::hook::remove(reinterpret_cast<uintptr_t>(g_lto) + kUpdateRva, "object.lto loot bag update (loot_bags)");
    core::hook::remove(reinterpret_cast<uintptr_t>(g_lto) + kFarRva, "object.lto loot bag far check (loot_bags)");
  }
  g_lto = lto;
  const uintptr_t base = reinterpret_cast<uintptr_t>(lto);
  if (std::memcmp(lto + kGetColorRva, kColorHead, sizeof kColorHead) != 0 ||
      std::memcmp(lto + kSetColorRva, kColorHead, sizeof kColorHead) != 0 ||
      !core::hook::install(base + kFarRva, kFarHead, reinterpret_cast<void*>(&far_detour),
                           reinterpret_cast<void**>(&g_far_orig), "object.lto loot bag far check (loot_bags)") ||
      !core::hook::install(base + kUpdateRva, kUpdateHead, reinterpret_cast<void*>(&update_detour),
                           reinterpret_cast<void**>(&g_update_orig), "object.lto loot bag update (loot_bags)")) {
    g_refused = true;
    CORE_LOG("loot_bags: object.lto is not the known build, bags left to the game");
  }
}

void on_module(HMODULE, const char* name) {
  const size_t n = name ? std::strlen(name) : 0;
  if (n >= 10 && _stricmp(name + n - 10, "object.lto") == 0) attach_lto();
}

void on_scene(uint8_t*) { attach_lto(); }

}  // namespace

void install() {
  const bool on = core::ini::get_bool("Fixes", "LootBags", true);
  CORE_LOG("loot_bags: %s ([Fixes] LootBags)", on ? "on" : "off");
  if (!on) return;
  render_backend::on_module_loaded(&on_module);
  render_attach::on_scene(&on_scene);
  render_attach::install();
}

}  // namespace mm9r::loot_bags
