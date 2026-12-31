#include "game/render_attach.h"

#include <windows.h>

#include <cstring>

#include "core/hook.h"
#include "core/log.h"
#include "core/pe.h"

namespace mm9r::render_attach {
namespace {

constexpr uintptr_t kRenderAttached = 0x40ce90;
constexpr uint8_t kRenderAttachedBytes[] = {0x8b, 0x44, 0x24, 0x04, 0x68, 0x20, 0x4a, 0x49, 0x00,
                                            0xa3, 0x6c, 0x4a, 0x49, 0x00};
using RenderAttachedFn = int(__cdecl*)(uint8_t*);
RenderAttachedFn g_orig = nullptr;

// Callbacks per kind. Was 8: with the test profile on, more than 8 modules registered on_attach and the later ones
// (char_light: shadows on characters, soft light, lamps per pixel) were dropped without a word (F5.6d2 session,
// 2026-12-19: no char_light hook in any test-profile log since F5.6d1). A full list is now logged.
constexpr int kMaxCallbacks = 32;
void full(const char* kind) { CORE_LOG("render_attach: %s callback list full (%d): callback DROPPED", kind, kMaxCallbacks); }
Callback g_callbacks[kMaxCallbacks] = {};
int g_count = 0;
bool g_installed = false;
DWORD g_tid = 0;

constexpr size_t kSwapBuffers = 0xbc;
using SwapBuffersFn = int(__cdecl*)(uint32_t);
SwapBuffersFn g_swap = nullptr;
SwapCallback g_before[kMaxCallbacks] = {}, g_after[kMaxCallbacks] = {};
int g_swap_count = 0;
SwapCallback g_first = nullptr;

// Term (+0x70): the engine calls it before it unloads d3d.ren (rendering.md). One owner (F5.3: two meters
// swapping it themselves left the second one out, its code hook stale after a renderer reload).
constexpr size_t kTerm = 0x70;
using TermFn = void(__cdecl*)();
TermFn g_term = nullptr;
SwapCallback g_term_cbs[kMaxCallbacks] = {};
int g_term_count = 0;

void __cdecl term_wrap() {
  for (int i = 0; i < g_term_count; ++i) g_term_cbs[i]();
  g_term();
}

constexpr size_t kRenderScene = 0xb0;
constexpr size_t kScenePos = 0xc0, kSceneRot = 0xcc, kSceneFovX = 0xb4, kSceneFovY = 0xb8, kSceneRect = 0xa4;
using RenderSceneFn = uint32_t(__cdecl*)(uint8_t*);
RenderSceneFn g_render_scene = nullptr;
SceneCallback g_scene_cbs[kMaxCallbacks] = {};
int g_scene_count = 0;
volatile uint32_t g_scenes = 0;
Camera g_camera = {};
bool g_private = false;  // set_private_scenes(): our own scenes pass without observers

uint32_t __cdecl scene_wrap(uint8_t* sd) {
  if (sd && !g_private) {
    Camera c;
    std::memcpy(c.pos, sd + kScenePos, sizeof(c.pos));
    std::memcpy(c.rot, sd + kSceneRot, sizeof(c.rot));
    std::memcpy(&c.fov_x, sd + kSceneFovX, 4);
    std::memcpy(&c.fov_y, sd + kSceneFovY, 4);
    std::memcpy(c.rect, sd + kSceneRect, sizeof(c.rect));
    g_scenes = g_scenes + 1;
    for (int i = 0; i < g_scene_count; ++i) g_scene_cbs[i](sd);
    std::memcpy(&c.out_fov_x, sd + kSceneFovX, 4);
    std::memcpy(&c.out_fov_y, sd + kSceneFovY, 4);
    g_camera = c;
  }
  return g_render_scene(sd);
}

// CreateContext (+0x8c, d3d.ren 0x10018ad0): RenderContextInit* -> context; init +0 = the main world, paged into
// lightmaps inside the call (sun_lighting.md). Observers run after it returned.
constexpr size_t kCreateContext = 0x8c;
using CreateContextFn = uint8_t*(__cdecl*)(uint8_t*);
CreateContextFn g_create_context = nullptr;
ContextCallback g_context_cbs[kMaxCallbacks] = {};
int g_context_count = 0;

uint8_t* __cdecl create_context_wrap(uint8_t* init) {
  uint8_t* ctx = g_create_context(init);
  for (int i = 0; i < g_context_count; ++i) g_context_cbs[i](init, ctx);
  return ctx;
}

// StartOptimized2D (+0xa4) returns nonzero when the renderer is in its 2D mode (point filter, Z off, art tiles
// drawn as quads); EndOptimized2D (+0xa8) leaves it (docs/research/rendering.md). Our renderer is told, so
// it can place and filter the 2D on its own (F3.4a, F3.4b).
constexpr size_t kStartOptimized2D = 0xa4, kEndOptimized2D = 0xa8;
using Optimized2DFn = int(__cdecl*)();
using EndOptimized2DFn = void(__cdecl*)();
Optimized2DFn g_start2d = nullptr;
EndOptimized2DFn g_end2d = nullptr;
TwoDCallback g_2d_cb = nullptr;

int __cdecl start2d_wrap() {
  const int r = g_start2d();
  if (g_2d_cb) g_2d_cb(r != 0);
  return r;
}

void __cdecl end2d_wrap() {
  g_end2d();
  if (g_2d_cb) g_2d_cb(false);
}

// ---- 2D blit slots (docs/research/rendering.md: RenderStruct slot table): observers only ----
constexpr size_t kBlitToScreen = 0xec, kWarpToScreen = 0xf0;
using BlitFn = uint32_t(__cdecl*)(BlitRequest*);
BlitFn g_blit = nullptr, g_warp = nullptr;
BlitCallback g_blit_cbs[kMaxCallbacks] = {};
int g_blit_count = 0;

BlitSkip g_blit_skip = nullptr;
bool g_own_blits = false;
int g_blit_dx = 0;
int g_blit_extra = 0;  // HUD edge group / cursor (F4.2), on top of g_blit_dx
uint32_t g_blits_moved = 0;

// Moves the destination by g_blit_dx for the observers and the renderer, then puts the game's rect back (the game
// may reuse it). Single render thread.
uint32_t blit_common(BlitFn fn, BlitRequest* r, bool warp) {
  LTRect* d = (g_blit_dx && r) ? r->dst : nullptr;
  const int dx = g_blit_dx + g_blit_extra;
  if (d) {
    d->l += dx;
    d->r += dx;
    ++g_blits_moved;
  }
  for (int i = 0; i < g_blit_count; ++i) g_blit_cbs[i](r, warp);
  // d3d.ren BlitToScreen 0x1001c820 returns nothing (void): a skipped blit returns 0.
  const bool skip = g_blit_skip && g_blit_skip(r);
  const uint32_t res = skip ? 0 : fn(r);
  if (d) {
    d->l -= dx;
    d->r -= dx;
  }
  return res;
}

// The engine's FillRect(surface, LTRect* or NULL, color) (ILTClient +0x1c4, lithtech.exe 0x40cb91) locks the
// surface and fills its pixels itself, so a fill on the screen surface never reaches BlitToScreen: the name-edit
// caret of character creation is one (F4.3b, hud_ui.md). On the screen it moves with the blits; a NULL rect (the
// whole surface) stays as it is.
constexpr uintptr_t kFillRect = 0x40cb91;
constexpr uint8_t kFillRectBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x78, 0x53, 0x56};
// GetScreenSurface (ILTClient +0x15c, 0x40b5fd): mov eax, [renderer]; neg eax; sbb eax, eax; and eax, 0x4948e8; ret
constexpr uintptr_t kGetScreen = 0x40b5fd;
constexpr uint8_t kGetScreenBytes[] = {0xa1, 0x6c, 0x4a, 0x49, 0x00, 0xf7, 0xd8, 0x1b, 0xc0,
                                       0x25, 0xe8, 0x48, 0x49, 0x00, 0xc3};
constexpr uintptr_t kScreenSurface = 0x4948e8;
using FillRectFn = uint32_t(__cdecl*)(void*, LTRect*, uint32_t);
FillRectFn g_fill = nullptr;
uint32_t g_fills_moved = 0;

// Only inside the exe's image (a test host has none of the game's code there).
bool same_bytes(uintptr_t addr, const uint8_t* want, size_t n) {
  HMODULE exe = GetModuleHandleW(nullptr);
  const uintptr_t lo = reinterpret_cast<uintptr_t>(exe), hi = lo + core::pe::image_size(exe);
  return addr >= lo && addr + n <= hi && std::memcmp(reinterpret_cast<const void*>(addr), want, n) == 0;
}

uint32_t __cdecl fill_wrap(void* surf, LTRect* r, uint32_t color) {
  const int dx = g_blit_dx + g_blit_extra;
  if (!g_blit_dx || !r || reinterpret_cast<uintptr_t>(surf) != kScreenSurface) return g_fill(surf, r, color);
  LTRect m = *r;
  m.l += dx;
  m.r += dx;
  ++g_fills_moved;
  return g_fill(surf, &m, color);
}

uint32_t __cdecl blit_wrap(BlitRequest* r) { return blit_common(g_blit, r, false); }

uint32_t __cdecl warp_wrap(BlitRequest* r) { return blit_common(g_warp, r, true); }

int __cdecl swap_wrap(uint32_t flags) {
  if (g_first) g_first();
  for (int i = 0; i < g_swap_count; ++i)
    if (g_before[i]) g_before[i]();
  const int r = g_swap(flags);
  for (int i = 0; i < g_swap_count; ++i)
    if (g_after[i]) g_after[i]();
  return r;
}

int __cdecl detour(uint8_t* rs) {
  g_tid = GetCurrentThreadId();
  if (rs && (g_swap_count || g_first))
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kSwapBuffers), reinterpret_cast<void*>(&swap_wrap),
                          reinterpret_cast<void**>(&g_swap), "d3d.ren", "render.SwapBuffers (meters)");
  if (rs && g_term_count)
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kTerm), reinterpret_cast<void*>(&term_wrap),
                          reinterpret_cast<void**>(&g_term), "d3d.ren", "render.Term (meters)");
  if (rs)
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kRenderScene), reinterpret_cast<void*>(&scene_wrap),
                          reinterpret_cast<void**>(&g_render_scene), "d3d.ren", "render.RenderScene (meters)");
  if (rs && g_context_count)
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kCreateContext), reinterpret_cast<void*>(&create_context_wrap),
                          reinterpret_cast<void**>(&g_create_context), "d3d.ren", "render.CreateContext (meters)");
  if (rs && g_2d_cb) {
    g_2d_cb(false);
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kStartOptimized2D), reinterpret_cast<void*>(&start2d_wrap),
                          reinterpret_cast<void**>(&g_start2d), "d3d.ren", "render.StartOptimized2D");
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kEndOptimized2D), reinterpret_cast<void*>(&end2d_wrap),
                          reinterpret_cast<void**>(&g_end2d), "d3d.ren", "render.EndOptimized2D");
  }
  if (rs && (g_blit_count || g_own_blits)) {
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kBlitToScreen), reinterpret_cast<void*>(&blit_wrap),
                          reinterpret_cast<void**>(&g_blit), "d3d.ren", "render.BlitToScreen");
    core::hook::swap_slot(reinterpret_cast<void**>(rs + kWarpToScreen), reinterpret_cast<void*>(&warp_wrap),
                          reinterpret_cast<void**>(&g_warp), "d3d.ren", "render.WarpToScreen");
  }
  if (rs)
    for (int i = 0; i < g_count; ++i) g_callbacks[i](rs);
  return g_orig(rs);
}

}  // namespace

void own_blits() {
  if (g_own_blits) return;
  g_own_blits = true;
  if (same_bytes(kGetScreen, kGetScreenBytes, sizeof kGetScreenBytes))
    core::hook::install(kFillRect, kFillRectBytes, reinterpret_cast<void*>(&fill_wrap),
                        reinterpret_cast<void**>(&g_fill), "engine FillRect (screen fills move with the UI)");
  else
    CORE_LOG("hook engine FillRect skipped: GetScreenSurface bytes differ (screen fills not moved)");
}

void set_blit_offset(int dx) { g_blit_dx = dx; }
int blit_offset() { return g_blit_dx; }

bool fill_screen(int l, int t, int r, int b, uint32_t color) {
  static const bool ok = same_bytes(kGetScreen, kGetScreenBytes, sizeof kGetScreenBytes) &&
                         same_bytes(kFillRect, kFillRectBytes, sizeof kFillRectBytes);
  if (!g_fill && !ok) return false;
  LTRect rc{l, t, r, b};
  void* screen = reinterpret_cast<void*>(kScreenSurface);
  if (g_fill) fill_wrap(screen, &rc, color);
  else reinterpret_cast<FillRectFn>(kFillRect)(screen, &rc, color);
  return true;
}

int set_blit_extra(int extra) {
  const int prev = g_blit_extra;
  g_blit_extra = extra;
  return prev;
}

uint32_t blits_moved() { return g_blits_moved; }
uint32_t fills_moved() { return g_fills_moved; }

void on_attach(Callback cb) {
  if (!cb) return;
  if (g_count < kMaxCallbacks) g_callbacks[g_count++] = cb;
  else full("attach");
}

void on_swap(SwapCallback before, SwapCallback after) {
  if (g_swap_count < kMaxCallbacks) {
    g_before[g_swap_count] = before;
    g_after[g_swap_count++] = after;
  } else {
    full("swap");
  }
}

void on_swap_first(SwapCallback first) { g_first = first; }

void on_term(SwapCallback cb) {
  if (!cb) return;
  if (g_term_count < kMaxCallbacks) g_term_cbs[g_term_count++] = cb;
  else full("term");
}

void on_scene(SceneCallback cb) {
  if (!cb) return;
  if (g_scene_count < kMaxCallbacks) g_scene_cbs[g_scene_count++] = cb;
  else full("scene");
}

void on_context(ContextCallback cb) {
  if (!cb) return;
  if (g_context_count < kMaxCallbacks) g_context_cbs[g_context_count++] = cb;
  else full("context");
}

void on_2d(TwoDCallback cb) { g_2d_cb = cb; }

void on_blit(BlitCallback cb) {
  if (!cb) return;
  if (g_blit_count < kMaxCallbacks) g_blit_cbs[g_blit_count++] = cb;
  else full("blit");
}

void set_blit_skip(BlitSkip fn) { g_blit_skip = fn; }


uint32_t scenes() { return g_scenes; }

void set_private_scenes(bool on) { g_private = on; }
bool private_scenes() { return g_private; }
Camera last_camera() { return g_camera; }

void install() {
  if (g_installed) return;
  g_installed = true;
  core::hook::install(kRenderAttached, kRenderAttachedBytes, reinterpret_cast<void*>(&detour),
                      reinterpret_cast<void**>(&g_orig), "render_attached");
}

unsigned long render_thread() { return g_tid; }

}  // namespace mm9r::render_attach
