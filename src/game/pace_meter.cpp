#include "game/pace_meter.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/frame_stats.h"
#include "core/hook.h"
#include "core/pace_stats.h"

namespace mm9r::pace {
namespace {

// 0x45bd2c CServerMgr::Update (thiscall: flags, client time in s; ret 8). Step = time since the previous
// update clamped to [0.01, 0.2] s (fcom [0x482f7c]/[0x482f54] at 0x45be6f..0x45be97), added to this+0x6d4
// (server game time) at 0x45bea3 (disassembly, 2026-12-04).
constexpr uintptr_t kServerUpdate = 0x45bd2c;
constexpr uint8_t kServerUpdateBytes[] = {0x55, 0x8b, 0xec, 0x51, 0x51, 0x56, 0x57, 0x8b, 0xf1};
constexpr size_t kGameTime = 0x6d4;

using ServerUpdateFn = int(__fastcall*)(void*, void*, uint32_t, float);
ServerUpdateFn g_orig = nullptr;
bool g_installed = false;
double g_prev_ms = -1.0;
float g_last_client = -1.0f, g_last_game = -1.0f;

float game_time(void* self) {
  float t;
  std::memcpy(&t, static_cast<uint8_t*>(self) + kGameTime, sizeof t);
  return t;
}

int __fastcall server_update_detour(void* self, void* edx, uint32_t flags, float client_time) {
  const float before = self ? game_time(self) : 0.0f;
  const int r = g_orig(self, edx, flags, client_time);
  const float after = self ? game_time(self) : 0.0f;
  g_last_client = client_time;
  g_last_game = after;
  const double now = core::frame_stats::now_ms();
  const double game = after - before;
  // A world load resets the server time: a negative or huge jump is not a step.
  core::pace_stats::step(g_prev_ms < 0.0 ? -1.0 : now - g_prev_ms, (game < 0.0 || game > 1.0) ? 0.0 : game);
  g_prev_ms = now;
  return r;
}

}  // namespace

void install() {
  core::pace_stats::configure(60000.0, 10.0);
  g_installed = core::hook::install(kServerUpdate, kServerUpdateBytes, reinterpret_cast<void*>(&server_update_detour),
                                    reinterpret_cast<void**>(&g_orig), "server_update (pace)");
}

float last_client_time() { return g_last_client; }
float last_game_time() { return g_last_game; }

void finish() {
  if (!g_installed) return;
  core::pace_stats::flush();  // the last, partial window (its mode would be lost otherwise)
  core::pace_stats::log_totals();
}

}  // namespace mm9r::pace
