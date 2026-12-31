#include "game/ui2d_meter.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <intrin.h>

#include "core/first_seen.h"
#include "core/frame_stats.h"
#include "core/hook.h"
#include "core/log.h"
#include "core/pe.h"
#include "core/projection.h"
#include "core/stack_scan.h"
#include "game/render_attach.h"

namespace mm9r::ui2d {
namespace {

namespace pj = core::projection;

// ---- RenderStruct slots and structures (docs/research/rendering.md, camera.md) ----
constexpr size_t kScreenWidth = 0x3c, kScreenHeight = 0x40, kGetSurfaceInfo = 0xd0;
struct LTRect {
  int32_t l, t, r, b;
};
// BlitRequest: +0x00 surface handle, +0x0c source LTRect* (null = whole), +0x10 destination LTRect*.
struct BlitRequest {
  void* surface;
  uint32_t f04, f08;
  LTRect* src;
  LTRect* dst;
};
// SceneDesc (engine 0x40f232 fills it): +0x00 draw mode, +0xa4 rect l,t,r,b, +0xb4 fovX, +0xb8 fovY (radians).
constexpr size_t kSceneDrawMode = 0x00, kSceneRect = 0xa4, kSceneFovX = 0xb4, kSceneFovY = 0xb8;

using GetSurfaceInfoFn = void(__cdecl*)(void*, uint32_t*, uint32_t*, int*);
GetSurfaceInfoFn g_info = nullptr;

constexpr int32_t kGlyphMax = 24;
constexpr uint32_t kMaxDrawLines = 20000, kMaxSceneLines = 1000, kMaxClickLines = 2000;
core::FirstSeen* g_seen = nullptr;
uint32_t g_draw_lines = 0, g_scene_lines = 0, g_click_lines = 0;
uint32_t g_blits = 0, g_warps = 0, g_scenes = 0;
uint32_t g_frame = 0xffffffff, g_frame_draws = 0, g_frame_new = 0;
bool g_installed = false;
bool g_last_l = false, g_last_r = false;
bool g_have_scene = false;
LTRect g_last_rect = {};
float g_last_fx = 0, g_last_fy = 0;
uintptr_t g_cshell_lo = 0, g_cshell_hi = 0;
bool g_wndproc_tried = false;

bool on_render_thread() { return GetCurrentThreadId() == render_attach::render_thread(); }

void find_game_code() {
  if (g_cshell_lo) return;
  HMODULE m = GetModuleHandleW(L"cshell.dll");
  if (!m) return;
  g_cshell_lo = reinterpret_cast<uintptr_t>(m);
  g_cshell_hi = g_cshell_lo + core::pe::image_size(m);
}

void hook_game_code();

// Game-code frames that are not the 2D wrapper itself (lithrender.cpp: cshell RVA 0x8b000-0x8f000 and the
// wrapper vtable methods 0x9c800-0x9cc00, docs/research/hud_ui.md): the UI element that drew.
bool is_wrapper(uintptr_t rva) { return (rva >= 0x8b000 && rva < 0x8f000) || (rva >= 0x9c800 && rva < 0x9cc00); }

struct Callers {
  uintptr_t a = 0, b = 0;  // first two game-code frames outside the wrapper (absolute addresses)
  uintptr_t direct = 0;    // fallback: the direct caller
};

bool skip_wrapper(uintptr_t a) { return is_wrapper(a - g_cshell_lo); }

// The game code is built without frame pointers, so a frame-pointer walk stops at the 2D wrapper; scan the raw
// stack instead (up to 4 KB) for return addresses into game code outside the wrapper.
Callers capture_callers() {
  find_game_code();
  Callers c;
  void* frames[1];
  if (RtlCaptureStackBackTrace(3, 1, frames, nullptr)) c.direct = reinterpret_cast<uintptr_t>(frames[0]);
  if (!g_cshell_lo) return c;
  uintptr_t found[2] = {};
  core::stack_scan::find_returns(_AddressOfReturnAddress(), 4096, g_cshell_lo, g_cshell_hi, &skip_wrapper, found, 2);
  c.a = found[0];
  c.b = found[1];
  return c;
}

void format_callers(const Callers& c, char* out, size_t n) {
  char x[96], y[96];
  if (c.a) {
    core::pe::where(c.a, x, sizeof(x));
    if (c.b) {
      core::pe::where(c.b, y, sizeof(y));
      std::snprintf(out, n, "%s <- %s", x, y);
    } else {
      std::snprintf(out, n, "%s", x);
    }
  } else if (c.direct) {
    core::pe::where(c.direct, x, sizeof(x));
    std::snprintf(out, n, "%s (no game-code frame)", x);
  } else {
    std::snprintf(out, n, "?");
  }
}

void poll_clicks() {
  const bool l = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
  const bool r = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
  const bool l_down = l && !g_last_l, r_down = r && !g_last_r;
  g_last_l = l;
  g_last_r = r;
  if (!(l_down || r_down) || g_click_lines >= kMaxClickLines) return;
  HWND w = GetForegroundWindow();
  DWORD pid = 0;
  if (!w || !GetWindowThreadProcessId(w, &pid) || pid != GetCurrentProcessId()) return;
  POINT p;
  GetCursorPos(&p);
  POINT c = p;
  ScreenToClient(w, &c);
  RECT cr = {};
  GetClientRect(w, &cr);
  ++g_click_lines;
  CORE_LOG("ui2d: click %s frame %u screen (%ld,%ld) client (%ld,%ld) of %ldx%ld", l_down ? "left" : "right", g_frame,
           p.x, p.y, c.x, c.y, cr.right - cr.left, cr.bottom - cr.top);
}

// Draws that copy part of a surface (font glyphs, sprite-sheet cells, the compass strip) are merged into runs:
// consecutive parts of the same surface on the same row become one logged item (a text line, a strip).
struct Run {
  void* surface = nullptr;
  uint32_t w = 0, h = 0, parts = 0;
  LTRect box = {};
  Callers callers;
};
Run g_run;

void log_item(const char* kind, uint32_t w, uint32_t h, const LTRect* src, const LTRect& d, uint32_t parts,
              const Callers& callers, uint32_t f04, uint32_t f08) {
  const int32_t words[] = {kind[0], int32_t(w), int32_t(h), d.l, d.t, d.r, d.b};
  if (!g_seen->insert(core::hash_words(words, 7))) return;
  ++g_frame_new;
  if (g_draw_lines >= kMaxDrawLines) return;
  ++g_draw_lines;
  char at[200];
  format_callers(callers, at, sizeof(at));
  if (src)
    CORE_LOG("ui2d: %s frame %u surf %ux%u src (%d,%d,%d,%d) dst (%d,%d,%d,%d) size %dx%d flags %08x %08x from %s",
             kind, g_frame, w, h, src->l, src->t, src->r, src->b, d.l, d.t, d.r, d.b, d.r - d.l, d.b - d.t, f04, f08,
             at);
  else
    CORE_LOG("ui2d: parts frame %u surf %ux%u count %u box (%d,%d,%d,%d) size %dx%d from %s", g_frame, w, h, parts,
             d.l, d.t, d.r, d.b, d.r - d.l, d.b - d.t, at);
}

void flush_run() {
  if (g_run.parts) log_item("parts", g_run.w, g_run.h, nullptr, g_run.box, g_run.parts, g_run.callers, 0, 0);
  g_run.parts = 0;
  g_run.surface = nullptr;
}

// Frame boundary seen from the draw side (frame counter of the stall meter's SwapBuffers).
void frame_tick() {
  const uint32_t f = core::frame_stats::frames();
  if (f == g_frame) return;
  flush_run();
  if (g_frame_new && g_draw_lines < kMaxDrawLines)
    CORE_LOG("ui2d: frame %u: %u draws, %u new", g_frame, g_frame_draws, g_frame_new);
  g_frame = f;
  g_frame_draws = 0;
  g_frame_new = 0;
  poll_clicks();
}

void note_draw(const char* kind, BlitRequest* r) {
  frame_tick();
  if (!g_wndproc_tried) {
    find_game_code();
    hook_game_code();
  }
  ++g_frame_draws;
  if (!r) return;
  uint32_t w = 0, h = 0;
  int pitch = 0;
  if (g_info && r->surface) g_info(r->surface, &w, &h, &pitch);
  const LTRect s = r->src ? *r->src : LTRect{0, 0, int32_t(w), int32_t(h)};
  const LTRect d = r->dst ? *r->dst : LTRect{-1, -1, -1, -1};
  // Glyphs come either as parts of a font atlas or as small surfaces of their own (one per character).
  const bool sub = r->src && (s.r - s.l < int32_t(w) || s.b - s.t < int32_t(h));
  const bool glyph = r->dst && int32_t(w) <= kGlyphMax && int32_t(h) <= kGlyphMax;
  if (r->dst && (sub || glyph)) {
    const bool same_source = sub ? g_run.surface == r->surface : g_run.surface == nullptr;
    const bool joins = g_run.parts && same_source && d.t == g_run.box.t && d.b == g_run.box.b &&
                       d.l >= g_run.box.r - 2 && d.l <= g_run.box.r + 64;
    if (joins) {
      if (d.r > g_run.box.r) g_run.box.r = d.r;
      ++g_run.parts;
      return;
    }
    flush_run();
    g_run.surface = sub ? r->surface : nullptr;
    g_run.w = w;
    g_run.h = h;
    g_run.box = d;
    g_run.parts = 1;
    g_run.callers = capture_callers();
    return;
  }
  flush_run();
  const int32_t words[] = {kind[0], int32_t(w), int32_t(h), d.l, d.t, d.r, d.b};
  // Cheap pre-check before the stack walk: most draws repeat every frame.
  if (g_seen->contains(core::hash_words(words, 7))) return;
  log_item(kind, w, h, &s, d, 0, capture_callers(), r->f04, r->f08);
}

void on_blit(render_attach::BlitRequest* req, bool warp) {
  if (!on_render_thread()) return;
  BlitRequest* r = reinterpret_cast<BlitRequest*>(req);  // same layout (render_attach.h)
  if (warp) {
    ++g_warps;
    note_draw("warp", r);
  } else {
    ++g_blits;
    note_draw("blit", r);
  }
}

void on_scene(uint8_t* sd) {
  if (sd && on_render_thread()) {
    ++g_scenes;
    frame_tick();
    const LTRect rc = *reinterpret_cast<LTRect*>(sd + kSceneRect);
    const float fx = *reinterpret_cast<float*>(sd + kSceneFovX);
    const float fy = *reinterpret_cast<float*>(sd + kSceneFovY);
    const bool rect_changed = !g_have_scene || rc.l != g_last_rect.l || rc.t != g_last_rect.t ||
                              rc.r != g_last_rect.r || rc.b != g_last_rect.b;
    const double tol = pj::rad(0.5);
    const bool fov_changed = !g_have_scene || std::fabs(fx - g_last_fx) > tol || std::fabs(fy - g_last_fy) > tol;
    if ((rect_changed || fov_changed) && g_scene_lines < kMaxSceneLines) {
      ++g_scene_lines;
      g_have_scene = true;
      g_last_rect = rc;
      g_last_fx = fx;
      g_last_fy = fy;
      const double w = rc.r - rc.l, h = rc.b - rc.t;
      const double stretch = (w > 0 && h > 0 && fx > 0 && fy > 0) ? pj::vertical_stretch(fx, fy, w, h) : 0.0;
      CORE_LOG("ui2d: scene frame %u mode %u rect (%d,%d,%d,%d) fov x %.2f y %.2f deg, vertical stretch %.3f", g_frame,
               *reinterpret_cast<uint32_t*>(sd + kSceneDrawMode), rc.l, rc.t, rc.r, rc.b, pj::deg(fx), pj::deg(fy),
               stretch);
    }
  }
}

// ---- cshell.dll window procedure (0x1008e800, thiscall: hwnd, msg, wparam, lparam; docs/research/hud_ui.md) ----
constexpr uintptr_t kCshellWndProcRva = 0x8e800;
constexpr uint8_t kCshellWndProcBytes[] = {0x83, 0xec, 0x08, 0x53, 0x55, 0x8b, 0x6c, 0x24, 0x18, 0x56, 0x8b, 0xf1};
using WndProcFn = void(__fastcall*)(void*, void*, HWND, UINT, WPARAM, LPARAM);
WndProcFn g_wndproc_orig = nullptr;
uint32_t g_msg_lines = 0;
constexpr uint32_t kMaxMsgLines = 2000;

void __fastcall wndproc_detour(void* self, void* edx, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if ((msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) && g_msg_lines < kMaxMsgLines) {
    ++g_msg_lines;
    RECT cr = {};
    GetClientRect(hwnd, &cr);
    CORE_LOG("ui2d: game sees %s at (%d,%d) frame %u, client %ldx%ld", msg == WM_LBUTTONDOWN ? "left" : "right",
             int(short(LOWORD(lp))), int(short(HIWORD(lp))), g_frame, cr.right - cr.left, cr.bottom - cr.top);
  }
  g_wndproc_orig(self, edx, hwnd, msg, wp, lp);
}

void hook_game_code() {
  if (g_wndproc_tried || !g_cshell_lo) return;
  g_wndproc_tried = true;
  core::hook::install(g_cshell_lo + kCshellWndProcRva, kCshellWndProcBytes, reinterpret_cast<void*>(&wndproc_detour),
                      reinterpret_cast<void**>(&g_wndproc_orig), "cshell window procedure (ui2d)");
}

void on_render_attached(uint8_t* rs) {
  g_info = *reinterpret_cast<GetSurfaceInfoFn*>(rs + kGetSurfaceInfo);
  CORE_LOG("ui2d: renderer attached, screen %ux%u", *reinterpret_cast<uint32_t*>(rs + kScreenWidth),
           *reinterpret_cast<uint32_t*>(rs + kScreenHeight));
}

}  // namespace

void install() {
  g_seen = new core::FirstSeen(65536);
  render_attach::on_attach(&on_render_attached);
  render_attach::on_scene(&on_scene);
  render_attach::on_blit(&on_blit);
  render_attach::install();
  g_installed = true;
}

void finish() {
  if (!g_installed) return;
  CORE_LOG("ui2d totals: %u blits, %u warps, %u scenes; %u distinct draws (%u logged, %u dropped), %u scene lines, "
           "%u clicks, %u game-seen clicks",
           g_blits, g_warps, g_scenes, g_seen->size(), g_draw_lines, g_seen->dropped(), g_scene_lines, g_click_lines, g_msg_lines);
}

}  // namespace mm9r::ui2d
