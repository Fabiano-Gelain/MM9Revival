#include "game/widescreen.h"

#include <windows.h>
#include <intrin.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/projection.h"
#include "game/hud_edges.h"
#include "game/render_attach.h"
#include "game/render_backend.h"
#include "game/side_art.h"
#include "game/window_map.h"

namespace mm9r::widescreen {
namespace {

namespace pj = core::projection;

constexpr int kUiW = 800, kUiH = 600;  // the game's 2D layout (hud_ui.md) and its stock mode

// cshell.dll OnEngineInitialized (0x1009bde0, image base 0x10000000) reads the ScreenWidth console variable and
// stores it with "mov [0x101735e4], eax" at 0x1009c06e: that is the width of render mode #2 (0x101733e0 + 0x204);
// 0x1009c086 copies it into mode #1 (0x101731c8 + 0x204 = 0x101733cc); one of the two is asked for, and #1 also
// gives the camera rect (camera.md, F4.1). The store becomes a call to store_width_stub: the stock value is
// kept here and W is stored instead.
constexpr uintptr_t kWidthStoreRva = 0x9c06d;  // push esi; mov [W2], eax; call [edx+0x1dc]
constexpr uintptr_t kWidthVarRva = 0x1735e4;
uintptr_t g_cshell = 0;
// The game's 2D UI is an 800x600 program (hud_ui.md, F4.1b): its controls keep 800x600 literals, the game's own
// classes anchor them with 0x1009b850, and layout code copies one control's GetRect result into another's position
// (list -> item -> icon). Any offset added inside that logic compounds (F4.1b trace: list text x 104 -> 503, 3x).
// So the UI keeps the stock 800x600 canvas: the anchors' only screen-size source, the 2D wrapper's screen rect
// (0x1008c6c0, vtable +0x50, {0, 0, w, h}), reads 800x600; our renderer moves every 2D blit by (W - 800) / 2
// (render_attach) and the mouse reaches the game moved back (window_map).
// Callers of the screen rect (cshell, F4.1b): the anchors 0x1009b4b0..0x1009b7f0, the screen panel GetRect
// 0x10001210, popup centering 0x10031ef0, cursor owner/centering 0x1009db4a / 0x100a4050 -> 800x600; one exception:
// 0x10037690 (before the movie/menu screen switch) compares it with render mode #1 and re-inits the renderer when
// they differ: it gets the real size (with 800 it looped into a stack overflow, F4.1b dump).
constexpr uintptr_t kScreenRectRva = 0x8c6c0;
constexpr uintptr_t kModeCheckRetRva = 0x376e0;  // return address of the call at 0x100376dd
// 0x1008c020: the 2D wrapper's surface draw (thiscall: dest, x, y, src, rect* {x, y, w, h} or null), wrapper +0x14
// = the screen surface. A draw onto the screen becomes BlitToScreen (moved by render_attach); a copy FROM the screen
// reads the stock canvas rect and needs +dx too: the loading boat saves the background under it that way and puts
// it back next frame (cshell 0x10034b42; trail at the wrong place, user F4.1b).
constexpr uintptr_t kSurfDrawRva = 0x8c020;
constexpr uintptr_t kSurfDrawSehRva = 0xbb058;  // push -1; push 0x100bb058 (SEH scope table, relocated)
constexpr size_t kWrapperScreen = 0x14;
using SurfDrawFn = uint32_t(__thiscall*)(void*, uintptr_t, int, int, uintptr_t, int*);
SurfDrawFn g_surf_draw_orig = nullptr;
uint32_t g_screen_reads = 0, g_screen_reads_whole = 0;
constexpr uint8_t kScreenRectBytes[] = {0x83, 0xec, 0x08, 0x8d, 0x44, 0x24, 0x04, 0x8d, 0x54, 0x24, 0x00};
struct UiRect {
  int x, y, w, h;
};
using ScreenRectFn = UiRect*(__thiscall*)(void*, UiRect*);
ScreenRectFn g_screen_orig = nullptr;
bool g_canvas = false;  // the screen-rect hook is in: the UI canvas can be centered
uint32_t g_screen_800 = 0, g_screen_real = 0;
int g_ui_dx_now = 0;
// lithtech.exe 0x40f1eb: saves the console variables to a config file (autoexec.cfg at shutdown); the engine set
// ScreenWidth to the mode it got at renderer init (0x450090 area), so the stock value is put back first.
constexpr uintptr_t kSaveConfig = 0x40f1eb;
constexpr uint8_t kSaveConfigBytes[] = {0x8b, 0x44, 0x24, 0x04, 0x83, 0xb8, 0x7c, 0x19, 0x00, 0x00, 0x00};
// 0x419726: runs one console command line (the engine's own "ScreenWidth %d" goes through it).
constexpr uintptr_t kConsoleRun = 0x419726;
constexpr uint8_t kConsoleRunBytes[] = {0xff, 0x74, 0x24, 0x04, 0x68, 0xf8, 0x6e, 0x49, 0x00};
using SaveConfigFn = void(__cdecl*)(int, const char*);
using ConsoleRunFn = void(__cdecl*)(const char*);
SaveConfigFn g_save_orig = nullptr;

// RenderStruct +0x3c screen width; SceneDesc (camera.md): +0xa4 rect l,t,r,b, +0xb4 fovX, +0xb8 fovY (radians).
constexpr size_t kRsScreenWidth = 0x3c;
constexpr size_t kSceneRect = 0xa4, kSceneFovX = 0xb4, kSceneFovY = 0xb8;

bool g_meter = false;
bool g_hud_edges = true;  // [Render] HudEdges (D90)
int g_w = kUiW;
double g_fov_scale = 1.1;  // D598
bool g_patched = false;
int g_stock_w = 0;          // the console variable's value, saved by the stub
int g_screen_w_now = 0;     // the attached renderer's screen width
uintptr_t g_width_var = 0;  // absolute address of cshell's 0x101735e4

__declspec(naked) void store_width_stub() {
  __asm {
    mov g_stock_w, eax
    mov eax, g_w
    push ecx
    mov ecx, g_width_var
    mov [ecx], eax
    pop ecx
    ret
  }
}

// cshell CRT static initializers (camera.md, F4.4) store two camera rects {x, y, w, h} for the stock 800-wide
// screen: full screen {0,0,800,600} at 0x100df7c0 (0x10090b80) and the cutscene letterbox {0,100,800,400} at
// 0x100df7b0 (0x10090bc0). The camera manager sets them at cutscene start/end (0x10091f50 area, 0x10091f80,
// 0x10092140) and the bars animation stops at the letterbox (0x100920a0): left at 800, a cutscene draws in the left
// 800 columns and the world after it keeps the 800 rect. They already ran when on_module sees the DLL, so the
// stored widths become W (their code bytes and values are checked first).
constexpr uintptr_t kFullInitRva = 0x90b80, kFullRectRva = 0xdf7c0;
constexpr uintptr_t kBoxInitRva = 0x90bc0, kBoxRectRva = 0xdf7b0;
int g_rects_widened = 0;
uint32_t g_scenes = 0, g_hor_plus = 0, g_left = 0, g_other_rect = 0, g_band = 0;
uint32_t g_fov_lines = 0, g_rect_lines = 0;
float g_last_fx = 0, g_last_fy = 0;
render_attach::LTRect g_last_rect = {-1, -1, -1, -1};
constexpr uint32_t kMaxFovLines = 400, kMaxRectLines = 100;

bool ends_with(const char* s, const char* tail) {
  const size_t n = std::strlen(s), m = std::strlen(tail);
  return n >= m && _stricmp(s + n - m, tail) == 0;
}

void put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }

UiRect* __fastcall screen_rect_detour(void* self, void*, UiRect* out) {
  if (g_ui_dx_now > 0 && reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_cshell + kModeCheckRetRva) {
    ++g_screen_real;
  } else if (g_ui_dx_now > 0) {
    ++g_screen_800;
    *out = UiRect{0, 0, kUiW, kUiH};
    return out;
  }
  return g_screen_orig(self, out);
}

uint32_t __fastcall surf_draw_detour(void* self, void*, uintptr_t dest, int x, int y, uintptr_t src, int* rect) {
  const uintptr_t screen = *reinterpret_cast<uintptr_t*>(static_cast<uint8_t*>(self) + kWrapperScreen);
  if (g_ui_dx_now > 0 && src && src == screen && dest != screen) {
    if (!rect) {
      ++g_screen_reads_whole;  // the whole screen: left as asked
    } else {
      ++g_screen_reads;
      int moved[4] = {rect[0] + g_ui_dx_now + hud_edges::screen_read_extra(), rect[1], rect[2], rect[3]};
      return g_surf_draw_orig(self, dest, x, y, src, moved);
    }
  }
  return g_surf_draw_orig(self, dest, x, y, src, rect);
}

// Code of both initializers with the relocated rect addresses; values as stored.
bool rect_inits_match(uintptr_t base) {
  const uint32_t f = static_cast<uint32_t>(base + kFullRectRva), b = static_cast<uint32_t>(base + kBoxRectRva);
  uint8_t full[] = {0x33, 0xc0, 0xc7, 0x05, 0, 0, 0, 0, 0x20, 0x03, 0x00, 0x00, 0xa3, 0, 0, 0, 0, 0xa3, 0, 0, 0, 0,
                    0xc7, 0x05, 0, 0, 0, 0, 0x58, 0x02, 0x00, 0x00, 0xc3};
  put32(full + 4, f + 8);
  put32(full + 13, f);
  put32(full + 18, f + 4);
  put32(full + 24, f + 12);
  uint8_t box[] = {0xc7, 0x05, 0, 0, 0, 0, 0x00, 0x00, 0x00, 0x00, 0xc7, 0x05, 0, 0, 0, 0, 0x64, 0x00, 0x00, 0x00,
                   0xc7, 0x05, 0, 0, 0, 0, 0x20, 0x03, 0x00, 0x00, 0xc7, 0x05, 0, 0, 0, 0, 0x90, 0x01, 0x00, 0x00, 0xc3};
  for (int i = 0; i < 4; ++i) put32(box + 2 + i * 10, b + 4 * i);
  return std::memcmp(reinterpret_cast<void*>(base + kFullInitRva), full, sizeof(full)) == 0 &&
         std::memcmp(reinterpret_cast<void*>(base + kBoxInitRva), box, sizeof(box)) == 0;
}

void widen_camera_rects(uintptr_t base) {
  int* full = reinterpret_cast<int*>(base + kFullRectRva);
  int* box = reinterpret_cast<int*>(base + kBoxRectRva);
  if (!rect_inits_match(base)) {
    CORE_LOG("wide: cshell camera rect initializers differ: cutscene/full rects left at 800 (F4.4 fix off)");
    return;
  }
  const bool stock = full[0] == 0 && full[1] == 0 && full[2] == kUiW && full[3] == kUiH && box[0] == 0 &&
                     box[1] == 100 && box[2] == kUiW && box[3] == 400;
  if (!stock) {
    CORE_LOG("wide: cshell camera rects not stock (full %d,%d,%d,%d box %d,%d,%d,%d): left (F4.4 fix off)", full[0],
             full[1], full[2], full[3], box[0], box[1], box[2], box[3]);
    return;
  }
  g_rects_widened = pj::widen_full_width_rect(full, kUiW, g_w) + pj::widen_full_width_rect(box, kUiW, g_w);
  CORE_LOG("wide: cshell camera rects widened (%d of 2): full %d,%d,%dx%d, cutscene %d,%d,%dx%d", g_rects_widened,
           full[0], full[1], full[2], full[3], box[0], box[1], box[2], box[3]);
}

void on_module(HMODULE m, const char* name) {
  if (g_patched || !ends_with(name, "cshell.dll")) return;
  const uintptr_t base = reinterpret_cast<uintptr_t>(m);
  uint8_t expect[12] = {0x56, 0xa3, 0, 0, 0, 0, 0xff, 0x92, 0xdc, 0x01, 0x00, 0x00};
  put32(expect + 2, static_cast<uint32_t>(base + kWidthVarRva));
  const uintptr_t at = base + kWidthStoreRva + 1;
  uint8_t repl[5] = {0xe8, 0, 0, 0, 0};
  put32(repl + 1, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&store_width_stub) - (at + 5)));
  g_width_var = base + kWidthVarRva;
  // The check covers push esi .. call; the call replaces only the 5-byte store.
  if (std::memcmp(reinterpret_cast<void*>(base + kWidthStoreRva), expect, sizeof(expect)) != 0) {
    core::hook::patch(at, expect + 1, 5, repl, sizeof(repl), "cshell screen width store -> widescreen width");
    return;  // logs the skip (bytes differ)
  }
  if (!core::hook::patch(at, expect + 1, 5, repl, sizeof(repl), "cshell screen width store -> widescreen width"))
    return;
  g_patched = true;
  g_cshell = base;
  widen_camera_rects(base);
  uint8_t head[sizeof(kScreenRectBytes)];
  std::memcpy(head, kScreenRectBytes, sizeof(head));
  g_canvas = core::hook::install(base + kScreenRectRva, head, sizeof(head), reinterpret_cast<void*>(&screen_rect_detour),
                                 reinterpret_cast<void**>(&g_screen_orig), "cshell 2D screen rect (UI canvas 800x600)");
  if (g_canvas) {
    uint8_t sd[7] = {0x6a, 0xff, 0x68, 0, 0, 0, 0};
    put32(sd + 3, static_cast<uint32_t>(base + kSurfDrawSehRva));
    core::hook::install(base + kSurfDrawRva, sd, sizeof(sd), reinterpret_cast<void*>(&surf_draw_detour),
                        reinterpret_cast<void**>(&g_surf_draw_orig), "cshell surface draw (screen reads on the canvas)");
    if (g_hud_edges) hud_edges::install(base, g_meter);
    else CORE_LOG("hud: edge groups off ([Render] HudEdges=0): HUD centered with the canvas");
  }
  CORE_LOG("wide: cshell at %08x: mode width %d; UI canvas %s", static_cast<unsigned>(base), g_w,
           g_canvas ? "800x600, centered by the renderer" : "as the game anchors it (hook skipped)");
}

void __cdecl save_config_detour(int engine, const char* file) {
  if (g_patched) {
    const int stock = (g_stock_w > 0 && g_stock_w <= 16384) ? g_stock_w : kUiW;
    if (std::memcmp(reinterpret_cast<void*>(kConsoleRun), kConsoleRunBytes, sizeof(kConsoleRunBytes)) == 0) {
      char cmd[48];
      std::snprintf(cmd, sizeof(cmd), "ScreenWidth %d", stock);
      reinterpret_cast<ConsoleRunFn>(kConsoleRun)(cmd);
      CORE_LOG("wide: config save (%s): '%s' first", file ? file : "?", cmd);
    } else {
      CORE_LOG("wide: config save (%s): console code differs, ScreenWidth not restored", file ? file : "?");
    }
  }
  g_save_orig(engine, file);
}

void on_attach(uint8_t* rs) {
  g_screen_w_now = *reinterpret_cast<int*>(rs + kRsScreenWidth);
  g_ui_dx_now = (g_canvas && g_screen_w_now > kUiW) ? (g_screen_w_now - kUiW) / 2 : 0;
  render_attach::set_blit_offset(g_ui_dx_now);
  window_map::set_ui_offset(g_ui_dx_now, kUiW);
  hud_edges::set_dx(g_ui_dx_now);
  side_art::set_dx(g_ui_dx_now);
  CORE_LOG("wide: renderer attached, screen %d wide (%s)", g_screen_w_now, g_screen_w_now == g_w ? "wide" : "not wide");
}

void on_scene(uint8_t* sd) {
  if (!g_patched || !sd || g_screen_w_now != g_w) return;  // only on the wide screen
  ++g_scenes;
  const auto* rc = reinterpret_cast<const render_attach::LTRect*>(sd + kSceneRect);
  float* fx = reinterpret_cast<float*>(sd + kSceneFovX);
  float* fy = reinterpret_cast<float*>(sd + kSceneFovY);
  // Full screen, or a full-width band (cutscene letterbox, bars animation; D134): Hor+ on the band, its stock
  // vertical FOV kept.
  const double stock_aspect = pj::band_stock_aspect(rc->l, rc->t, rc->r, rc->b, g_w, kUiH, kUiW);
  const bool full = stock_aspect > 0.0;
  const bool band = full && !(rc->t == 0 && rc->b == kUiH);
  const float in_x = *fx, in_y = *fy;
  bool ok = false;
  if (full) {
    if (band) ++g_band;
    const pj::FovPair p = pj::hor_plus_from_linear(in_x, in_y, g_w, rc->b - rc->t, stock_aspect, g_fov_scale);
    ok = p.ok;
    if (ok) {
      ++g_hor_plus;
      *fx = static_cast<float>(p.x);
      *fy = static_cast<float>(p.y);
    } else {
      ++g_left;
    }
  } else {
    ++g_other_rect;  // a camera in a part of the screen: FOV as the game set it
  }
  if (!g_meter) return;
  if (std::memcmp(rc, &g_last_rect, sizeof(g_last_rect)) != 0 && g_rect_lines < kMaxRectLines) {
    ++g_rect_lines;
    g_last_rect = *rc;
    CORE_LOG("wide: scene %u rect (%d,%d,%d,%d) -> %s", g_scenes, rc->l, rc->t, rc->r, rc->b,
             full ? (band ? "full-width band (letterbox), hor+" : "full screen")
                  : "part of the screen, left as is");
  }
  const double tol = pj::rad(0.2);
  if ((std::fabs(in_x - g_last_fx) > tol || std::fabs(in_y - g_last_fy) > tol) && g_fov_lines < kMaxFovLines) {
    ++g_fov_lines;
    g_last_fx = in_x;
    g_last_fy = in_y;
    const int w = rc->r - rc->l, h = rc->b - rc->t;
    CORE_LOG("wide: scene %u fov in x %.2f y %.2f -> out x %.2f y %.2f deg (%s), stretch %.3f -> %.3f", g_scenes,
             pj::deg(in_x), pj::deg(in_y), pj::deg(*fx), pj::deg(*fy),
             full ? (ok ? "hor+" : "not the game's rule, left") : "rect", pj::vertical_stretch(in_x, in_y, w, h),
             pj::vertical_stretch(*fx, *fy, w, h));
  }
}

}  // namespace

void install(bool ours, bool meter) {
  g_meter = meter;
  const std::string mode = core::ini::get_str("Render", "Widescreen", "auto");
  g_fov_scale = std::atof(core::ini::get_str("Render", "FovScale", "1.1").c_str());
  if (!(g_fov_scale >= 0.5 && g_fov_scale <= 2.0)) g_fov_scale = 1.1;
  g_hud_edges = core::ini::get_int("Render", "HudEdges", 1) != 0;
  if (_stricmp(mode.c_str(), "off") == 0) {
    CORE_LOG("wide: off ([Render] Widescreen=off): stock 800x600 and FOV");
    return;
  }
  if (!ours) {
    CORE_LOG("wide: off (needs [Render] Backend=revival)");
    return;
  }
  MONITORINFO mi = {sizeof(mi)};
  if (!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi)) {
    CORE_LOG("wide: off (no monitor info)");
    return;
  }
  int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
  int aw = 0, ah = 0;  // Widescreen=<w>:<h> forces an aspect (tests now, launcher later: D80); shown fitted
  if (std::sscanf(mode.c_str(), "%d:%d", &aw, &ah) == 2 && aw > 0 && ah > 0) {
    mw = aw;
    mh = ah;
  } else if (_stricmp(mode.c_str(), "auto") != 0) {
    aw = 0;
    CORE_LOG("wide: [Render] Widescreen=%s unknown, auto used", mode.c_str());
  }
  g_w = pj::wide_width(mw, mh, kUiH, kUiW);
  if (g_w <= kUiW) {
    CORE_LOG("wide: off (aspect %dx%d is not wider than 4:3)", mw, mh);
    return;
  }
  CORE_LOG("wide: %s %dx%d -> logical %dx%d, FovScale %.3f of the stock vertical FOV (D79, D598)", aw ? "aspect" : "monitor",
           mw, mh, g_w, kUiH, g_fov_scale);
  render_backend::on_module_loaded(&on_module);
  core::hook::install(kSaveConfig, kSaveConfigBytes, reinterpret_cast<void*>(&save_config_detour),
                      reinterpret_cast<void**>(&g_save_orig), "engine config save (widescreen ScreenWidth restore)");
  render_attach::on_attach(&on_attach);
  render_attach::on_scene(&on_scene);
  render_attach::own_blits();
  side_art::install(g_meter);
  render_attach::install();
}

void finish() {
  if (!g_patched) return;
  hud_edges::finish();
  side_art::finish();
  CORE_LOG("wide totals: %u wide scenes (%u hor+, %u of them letterbox bands, %u not the game's rule, %u in part of "
           "the screen); cutscene/full camera rects widened %d of 2; UI canvas: "
           "screen rect read as 800x600 %u times (real size for the mode check %u), %u 2D blits moved right, %u screen "
           "reads moved (%u whole-screen reads left), %u screen fills moved", g_scenes, g_hor_plus, g_band, g_left,
           g_other_rect, g_rects_widened,
           g_screen_800, g_screen_real, render_attach::blits_moved(), g_screen_reads, g_screen_reads_whole,
           render_attach::fills_moved());
}

}  // namespace mm9r::widescreen
