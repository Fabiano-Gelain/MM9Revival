#include "game/doorway_fix.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/portal_box.h"
#include "game/render_attach.h"

namespace mm9r::doorway_fix {
namespace {

// d3d.ren RVA: portal box in view, cdecl(user portal), returns 0/1. Its only use is the portal callback of the world
// visibility query (0x1007f1eb), called by lithtech.exe 0x46c20f for each leaf list behind an open portal.
constexpr uintptr_t kTestRva = 0x2030;
constexpr uint8_t kTestBytes[] = {0x53, 0x8b, 0x44, 0x24, 0x08, 0x83, 0xec, 0x60, 0xd9, 0x40, 0x20, 0xd8, 0x40, 0x14};
// User portal (0x24 bytes): +0 name, +4 dword, +8 index and view flags, +0xc center, +0x18 half sizes.
constexpr size_t kPortalSize = 0x24, kBox = 0x0c;
static_assert(kBox + sizeof(core::portal_box::Box) == kPortalSize);

using TestFn = int(__cdecl*)(const uint8_t* portal);
TestFn g_orig = nullptr;
uintptr_t g_addr = 0;
float g_margin = 32.0f;
uint64_t g_calls = 0, g_kept = 0;
const uint8_t* g_last = nullptr;  // last portal kept: one log line per doorway entered
int g_lines = 0;

int __cdecl test_detour(const uint8_t* portal) {
  ++g_calls;
  if (g_orig(portal)) return 1;
  uint8_t copy[kPortalSize];
  std::memcpy(copy, portal, sizeof copy);
  core::portal_box::Box box;
  std::memcpy(&box, copy + kBox, sizeof box);
  box = core::portal_box::grown(box, g_margin);
  std::memcpy(copy + kBox, &box, sizeof box);
  if (!g_orig(copy)) return 0;
  ++g_kept;
  if (portal != g_last && g_lines < 40) {
    ++g_lines;
    g_last = portal;
    CORE_LOG("doorway: room kept, portal at (%.0f,%.0f,%.0f)", box.center[0], box.center[1], box.center[2]);
  }
  return 1;
}

void on_term() {
  if (!g_addr) return;
  core::hook::remove(g_addr, "d3d.ren portal box test (doorway)");
  CORE_LOG("doorway: %llu portal tests, %llu kept by the margin", static_cast<unsigned long long>(g_calls),
           static_cast<unsigned long long>(g_kept));
  g_addr = 0;
  g_orig = nullptr;
  g_last = nullptr;
}

void on_attach(uint8_t*) {
  if (g_addr) return;
  HMODULE mod = GetModuleHandleW(L"d3d.ren");
  if (!mod) {
    CORE_LOG("doorway: d3d.ren not loaded at attach, fix off");
    return;
  }
  const uintptr_t at = reinterpret_cast<uintptr_t>(mod) + kTestRva;
  if (core::hook::install(at, kTestBytes, reinterpret_cast<void*>(&test_detour), reinterpret_cast<void**>(&g_orig),
                          "d3d.ren portal box test (doorway)"))
    g_addr = at;
}

}  // namespace

void install() {
  const bool on = core::ini::get_bool("Fixes", "Doorways", true);
  g_margin = static_cast<float>(core::ini::get_int("Fixes", "DoorwayMargin", 32));
  CORE_LOG("doorway: %s, margin %.0f ([Fixes] Doorways)", on ? "on" : "OFF: stock (rooms can vanish in doorways)",
           g_margin);
  if (!on) return;
  render_attach::on_attach(&on_attach);
  render_attach::on_term(&on_term);
  render_attach::install();
}

}  // namespace mm9r::doorway_fix
