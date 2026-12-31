#include "game/mouse_look.h"

#include <windows.h>

#include <cmath>
#include <cstdint>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"

namespace mm9r::mouse_look {
namespace {

// ReadInput (cdecl: devices, action bits, action counts, float axis offsets[3]); once per frame.
constexpr uintptr_t kReadInput = 0x430c15;
constexpr uint8_t kReadInputBytes[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x40, 0x04, 0x00, 0x00};

// Each relative axis event adds its counts and a time window; the frame then takes counts / window * min(window,
// GetTickCount since the last read). Both patches together take all counts in the frame that read them.
// 1. Window of an event: always 1 ms (stock: from the event's time stamp, 0 = a division by zero, counts lost).
constexpr uintptr_t kWindow = 0x430e6f;  // mov ecx, [InputRate]; cmp eax, ecx; ja +10
constexpr uint8_t kWindowBytes[] = {0x8b, 0x0d, 0x7c, 0xcc, 0x49, 0x00, 0x3b, 0xc1, 0x77, 0x0a};
constexpr uint8_t kWindowPatch[] = {0xb9, 0x01, 0x00, 0x00, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90};  // mov ecx, 1
// 2. Time since the last read: longer than any window (its double must not overflow).
constexpr uintptr_t kElapsed = 0x430c9a;  // mov eax, [now]; sub eax, [device last read]
constexpr uint8_t kElapsedBytes[] = {0x8b, 0x45, 0xec, 0x2b, 0x83, 0xf8, 0x02, 0x00, 0x00};
constexpr uint8_t kElapsedPatch[] = {0xb8, 0x00, 0x00, 0x00, 0x10, 0x90, 0x90, 0x90, 0x90};  // mov eax, 0x10000000

using ReadInputFn = void(__cdecl*)(void*, void*, void*, float*);
ReadInputFn g_orig = nullptr;

constexpr double kGapMs = 40.0;  // still frames between two moving ones, at most this long, are part of the motion
LARGE_INTEGER g_freq{};
int64_t g_last_move = 0;
uint32_t g_still = 0;  // since the last moving frame
uint64_t g_moving = 0, g_held = 0;
double g_sum_x = 0, g_sum_y = 0, g_abs = 0;

void __cdecl read_input_detour(void* a, void* b, void* c, float* axes) {
  g_orig(a, b, c, axes);
  if (axes[0] == 0 && axes[1] == 0) {
    ++g_still;
    return;
  }
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  if (g_last_move && (now.QuadPart - g_last_move) * 1000.0 / g_freq.QuadPart <= kGapMs) g_held += g_still;
  g_last_move = now.QuadPart;
  g_still = 0;
  ++g_moving;
  g_sum_x += axes[0];
  g_sum_y += axes[1];
  g_abs += std::fabs(axes[0]) + std::fabs(axes[1]);
}

}  // namespace

void install(bool meter) {
  bool on = core::ini::get_bool("Fixes", "MouseLook", true);
  if (on) {
    on = core::hook::patch(kWindow, kWindowBytes, kWindowPatch, "mouse look (motion window)");
    if (on && !core::hook::patch(kElapsed, kElapsedBytes, kElapsedPatch, "mouse look (time since the last read)")) {
      core::hook::patch(kWindow, kWindowPatch, kWindowBytes, "mouse look (motion window, restore)");
      on = false;
    }
  }
  CORE_LOG("mouse_look: %s ([Fixes] MouseLook)", on ? "on, all motion in the frame that reads it" : "stock");
  if (!meter) return;
  QueryPerformanceFrequency(&g_freq);
  core::hook::install(kReadInput, kReadInputBytes, reinterpret_cast<void*>(&read_input_detour),
                      reinterpret_cast<void**>(&g_orig), "read_input (mouse look meter)");
}

void finish() {
  if (!g_orig) return;
  const uint64_t all = g_moving + g_held;
  CORE_LOG("mouse_look: exit: %llu frames in motion, %llu of them still (%.1f%%); turned x %.4f y %.4f, per moving "
           "frame %.5f", all, g_held, all ? 100.0 * g_held / all : 0.0, g_sum_x, g_sum_y, g_moving ? g_abs / g_moving : 0.0);
}

}  // namespace mm9r::mouse_look
