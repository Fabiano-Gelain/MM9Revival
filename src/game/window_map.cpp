#include "game/window_map.h"

#include <intrin.h>

#include <cstdio>
#include <cstring>

#include "core/fit_map.h"
#include "core/hook.h"
#include "core/iat.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/pe.h"
#include "game/hud_edges.h"
#include "game/render_backend.h"

// Replica of the GOG ddraw.dll wrapper's window/mouse handling for lithtech.exe (docs/research/input_window.md):
//   window procedure 0x18040f30 (mouse 0x200-0x20a lParam, WM_SIZE, WM_ACTIVATE/WM_EXITSIZEMOVE clip,
//   deactivate/WM_KILLFOCUS release), installed with SetWindowLongA(GWL_WNDPROC) at SetDisplayMode
//   (0x1801a650 family) and restored at teardown only if still on top (0x1801a9b0 area);
//   lithtech.exe imports patched at load (0x18042c50): of SetWindowLongA, GetCursorPos and SetCursorPos the
//   exe imports only SetCursorPos (0x18042650 replica). Arithmetic: core/fit_map.h.

namespace mm9r::window_map {
namespace {

using SetWindowLongAFn = LONG(WINAPI*)(HWND, int, LONG);
using SetCursorPosFn = BOOL(WINAPI*)(int, int);

SetWindowLongAFn g_swl = &SetWindowLongA;  // user32 (the meter's trampoline when the meter is on)
SetCursorPosFn g_scp = &SetCursorPos;
bool g_meter = false;
bool g_center_cursor = true;  // [Fixes] CenterCursor (F4.6)
int g_clicks_logged = 0;
constexpr int kClicksLogged = 40;

// State of the active display mode (the wrapper's "active" flag 0x1844eee0 and game window 0x18443f80).
HWND g_wnd = nullptr;
bool g_active = false;
core::fit_map::Fit g_fit;
WNDPROC g_prev = nullptr;
bool g_subclassed = false;
void release(const char* why) {
  ClipCursor(nullptr);
  if (g_meter) CORE_LOG_RATE(500, "window_map: cursor released (%s)", why);
}

void clip(HWND w, const char* why) {
  const RECT c = core::fit_map::clip_rect(g_fit);
  POINT a = {c.left, c.top}, b = {c.right, c.bottom};
  ClientToScreen(w, &a);
  ClientToScreen(w, &b);
  const RECT r = {a.x, a.y, b.x, b.y};
  ClipCursor(&r);
  if (g_meter) CORE_LOG_RATE(500, "window_map: cursor clipped to (%ld,%ld)-(%ld,%ld) (%s)", r.left, r.top, r.right, r.bottom, why);
}

// Focus meter (F4.4 session, user: the window does not come to the front at launch): who holds the foreground
// (window, process, title) at each startup step and every activation/focus message the game window gets.
void foreground_text(char* out, size_t n) {
  HWND f = GetForegroundWindow();
  DWORD pid = 0;
  GetWindowThreadProcessId(f, &pid);
  char title[48] = "";
  if (f) GetWindowTextA(f, title, sizeof(title));
  char exe[MAX_PATH] = "?";
  if (pid == GetCurrentProcessId()) {
    std::strcpy(exe, "this process");
  } else if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
    DWORD len = sizeof(exe);
    if (QueryFullProcessImageNameA(h, 0, exe, &len)) {
      const char* slash = std::strrchr(exe, '\\');
      if (slash) std::memmove(exe, slash + 1, std::strlen(slash));
    }
    CloseHandle(h);
  }
  std::snprintf(out, n, "%p pid %lu %s \"%s\"", static_cast<void*>(f), static_cast<unsigned long>(pid), exe, title);
}

uint32_t g_focus_lines = 0;
constexpr uint32_t kFocusLines = 60;
void log_focus_message(HWND w, UINT m, WPARAM wp) {
  if (!g_meter || g_focus_lines >= kFocusLines) return;
  const char* name = m == WM_ACTIVATE ? "WM_ACTIVATE" : m == WM_ACTIVATEAPP ? "WM_ACTIVATEAPP"
                     : m == WM_SETFOCUS ? "WM_SETFOCUS" : m == WM_KILLFOCUS ? "WM_KILLFOCUS"
                     : m == WM_NCACTIVATE ? "WM_NCACTIVATE" : nullptr;
  if (!name) return;
  ++g_focus_lines;
  char fg[160];
  foreground_text(fg, sizeof(fg));
  CORE_LOG("focus: %s wParam %08lx to %p; foreground %s", name, static_cast<unsigned long>(wp), static_cast<void*>(w), fg);
}

void log_foreground(const char* when) {
  if (!g_meter) return;
  char fg[160];
  foreground_text(fg, sizeof(fg));
  RECT wr = {};
  if (g_wnd) GetWindowRect(g_wnd, &wr);
  CORE_LOG("focus: %s: foreground %s; game window rect (%ld,%ld)-(%ld,%ld)", when, fg, wr.left, wr.top, wr.right,
           wr.bottom);
}

bool mouse_message(UINT m) { return m >= WM_MOUSEMOVE && m <= WM_MOUSEWHEEL; }  // 0x200..0x20a

int g_ui_dx = 0, g_ui_w = 0;
int g_canvas_raw_x = 0, g_canvas_x = 0;
uint32_t g_scp_lines = 0;  // last mouse x on the canvas before / after the clamp

MessageWatch g_watch = nullptr;
KeyFilter g_filter = nullptr;

LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
  log_focus_message(w, m, wp);
  if (g_watch && (m == WM_MOUSEWHEEL || m == WM_KEYDOWN)) g_watch(m, wp, lp);
  if (g_filter && (m == WM_KEYDOWN || m == WM_KEYUP || m == WM_CHAR) && g_filter(m, wp)) return 0;
  if (m == WM_ACTIVATE) {
    if (LOWORD(wp) != 0) clip(w, "activated");
    else release("deactivated");
  } else if (m == WM_EXITSIZEMOVE) {
    clip(w, "size/move ended");
  } else if (m == WM_KILLFOCUS) {
    release("focus lost");
  } else if (m == WM_ACTIVATEAPP && !wp && g_active && !IsIconic(w)) {
    // An exclusive DirectDraw application is minimized when another application takes the foreground (the
    // GOG wrapper's D3D9 fullscreen does the same); the game only shuts its renderer down and would leave
    // a black window covering the desktop (Win+D measurement, F3.2b).
    if (g_meter) CORE_LOG("window_map: application deactivated: window minimized");
    ShowWindow(w, SW_MINIMIZE);
  } else if (mouse_message(m)) {
    LPARAM mapped = core::fit_map::map_lparam(g_fit, lp);
    if (g_ui_dx && m != WM_MOUSEWHEEL) {  // client-area messages; the wheel's lParam is screen coordinates
      const int raw = static_cast<short>(LOWORD(mapped)) - g_ui_dx;
      const int x = raw < 0 ? 0 : (raw >= g_ui_w ? g_ui_w - 1 : raw);
      g_canvas_raw_x = raw;
      g_canvas_x = x;
      mapped = MAKELPARAM(x, HIWORD(mapped));
    }
    if (g_meter && (m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) && g_clicks_logged < kClicksLogged) {
      ++g_clicks_logged;
      CORE_LOG("window_map: click %04x client (%d,%d) -> game (%d,%d)", m, static_cast<int>(LOWORD(lp)),
               static_cast<int>(HIWORD(lp)), static_cast<int>(LOWORD(mapped)), static_cast<int>(HIWORD(mapped)));
    }
    lp = mapped;
  } else if (m == WM_SIZE) {
    lp = MAKELPARAM(g_fit.game_w, g_fit.game_h);
  }
  return CallWindowProcA(g_prev, w, m, wp, lp);
}

// lithtech.exe import (it imports neither SetWindowLongA nor GetCursorPos: the wrapper's patches of those do
// nothing in this game).
BOOL WINAPI set_cursor_pos(int x, int y) {
  if (!g_active) return g_scp(x, y);
  if (g_center_cursor) {
    // F4.6: the game asks for the window center in real screen pixels (lithtech 0x402cca, e.g. (1280,720) on a
    // 2560x1440 client); kept as asked, so the cursor appears at the screen center after mouse look (dialogs,
    // spell targeting) instead of the reference's divided point (the first party portrait).
    static int last_x = -1, last_y = -1;
    if (g_meter && g_scp_lines < 200 && (x != last_x || y != last_y)) {
      ++g_scp_lines;
      last_x = x, last_y = y;
      CORE_LOG("window_map: SetCursorPos(%d,%d) kept (CenterCursor)", x, y);
    }
    return g_scp(x, y);
  }
  RECT cr = {};
  GetClientRect(g_wnd, &cr);
  POINT o = {cr.left, cr.top};
  ClientToScreen(g_wnd, &o);
  if (g_ui_dx) {
    // Widescreen canvas (F4.2): the point the stock 4:3 game would get (the reference's division: mouse look parks
    // the cursor on the first party frame, where the spell cursor then appears), shown where that canvas point is
    // on screen now (a HUD side group at its edge, else the centered canvas).
    const POINT g = core::fit_map::stock_parked_point(cr.right - cr.left, cr.bottom - cr.top, g_ui_w, g_fit.game_h,
                                                      POINT{x, y}, o);
    const int lx = g.x + g_ui_dx + hud_edges::extra_at(g.x, g.y);
    const int cx = g_fit.ox + static_cast<int>((lx + 0.5) * g_fit.sx);
    const int cy = g_fit.oy + static_cast<int>((g.y + 0.5) * g_fit.sy);
    // Logged when the requested point changes (mouse look repeats the same one every frame), at most 200 lines.
    static int last_x = -1, last_y = -1;
    if (g_meter && g_scp_lines < 200 && (x != last_x || y != last_y)) {
      ++g_scp_lines;
      last_x = x, last_y = y;
      CORE_LOG("window_map: SetCursorPos(%d,%d) -> stock canvas (%ld,%ld) -> screen x %d -> client (%d,%d)", x, y, g.x,
               g.y, lx, cx, cy);
    }
    return g_scp(o.x + cx, o.y + cy);
  }
  const POINT t = core::fit_map::set_cursor_target(g_fit, POINT{x, y}, o);
  return g_scp(t.x, t.y);
}

// Meter: lithtech.exe's ShowWindow calls (the engine minimizes/hides the window in its render shutdown,
// lithtech+29e80, flags bit 0 = SW_MINIMIZE, bit 1 = SW_HIDE).
using ShowWindowFn = BOOL(WINAPI*)(HWND, int);
ShowWindowFn g_show = &ShowWindow;
BOOL WINAPI show_window(HWND w, int cmd) {
  char at[96];
  core::pe::where(reinterpret_cast<uintptr_t>(_ReturnAddress()), at, sizeof(at));
  const BOOL r = g_show(w, cmd);
  CORE_LOG("window_map: ShowWindow(%p, %d) from %s -> visible %d iconic %d", static_cast<void*>(w), cmd, at,
           IsWindowVisible(w) ? 1 : 0, IsIconic(w) ? 1 : 0);
  log_foreground("after ShowWindow");
  return r;
}

// d3d.ren makes the game window topmost when it starts fullscreen (d3d.ren+58d1: SetWindowPos(wnd,
// HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE)). Under the GOG wrapper the window is minimized on
// focus loss, so it never shows; our borderless window would stay above every other window after Alt+Tab.
using SetWindowPosFn = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
SetWindowPosFn g_swp = &SetWindowPos;
BOOL WINAPI renderer_set_window_pos(HWND w, HWND after, int x, int y, int cx, int cy, UINT flags) {
  if (after == HWND_TOPMOST) {
    CORE_LOG_RATE(60000, "window_map: renderer asked for a topmost window: placed on top, not topmost");
    after = HWND_TOP;
  }
  return g_swp(w, after, x, y, cx, cy, flags);
}

// cshell.dll imports GetCursorPos itself (not patched by the GOG wrapper, input_window.md): when the cursor owner
// changes (spell target mode, 0x100a4050) it reads GetCursorPos + ScreenToClient as the cursor's first position.
// Unmapped, that is the physical client position (e.g. 533 on a 2560 client) on the 800 canvas: the cursor showed
// on the right for a moment until the next mouse move (user, F4.2). Ours returns the point whose client
// coordinates are the game's: fitted, canvas offset taken off and clamped like the mouse messages.
using GetCursorPosFn = BOOL(WINAPI*)(POINT*);
GetCursorPosFn g_gcp = &GetCursorPos;
uint32_t g_gcp_calls = 0;
BOOL WINAPI cshell_get_cursor_pos(POINT* p) {
  const BOOL r = g_gcp(p);
  if (!r || !p || !g_active || !g_wnd) return r;
  POINT c = *p;
  ScreenToClient(g_wnd, &c);
  const LPARAM m = core::fit_map::map_lparam(g_fit, MAKELPARAM(c.x, c.y));
  int x = static_cast<short>(LOWORD(m)), y = static_cast<short>(HIWORD(m));
  if (g_ui_dx) {
    x -= g_ui_dx;
    x = x < 0 ? 0 : (x >= g_ui_w ? g_ui_w - 1 : x);
  }
  POINT g = {x, y};
  ClientToScreen(g_wnd, &g);
  if (g_meter && g_gcp_calls < 40)
    CORE_LOG("window_map: cshell GetCursorPos client (%ld,%ld) -> game (%d,%d)", c.x, c.y, x, y);
  ++g_gcp_calls;
  *p = g;
  return r;
}

void on_module(HMODULE m, const char* name) {
  const size_t n = name ? std::strlen(name) : 0;
  if (n < 10 || _stricmp(name + n - 10, "cshell.dll") != 0) return;
  if (void* p = core::patch_iat(m, "USER32.dll", "GetCursorPos", reinterpret_cast<void*>(&cshell_get_cursor_pos)))
    if (p != reinterpret_cast<void*>(&cshell_get_cursor_pos)) g_gcp = reinterpret_cast<GetCursorPosFn>(p);
}

void on_renderer(HMODULE renderer, const char*) {
  if (void* p = core::patch_iat(renderer, "USER32.dll", "SetWindowPos", reinterpret_cast<void*>(&renderer_set_window_pos)))
    if (p != reinterpret_cast<void*>(&renderer_set_window_pos)) g_swp = reinterpret_cast<SetWindowPosFn>(p);
}

// Meter: every GWL_WNDPROC change on any window, with the caller (who subclasses the game window, and when).
SetWindowLongAFn g_swl_api = nullptr;
LONG WINAPI swl_api(HWND w, int index, LONG value) {
  const LONG prev = g_swl_api(w, index, value);
  if (index == GWL_WNDPROC) {
    char at[96], nv[96], pv[96];
    core::pe::where(reinterpret_cast<uintptr_t>(_ReturnAddress()), at, sizeof(at));
    core::pe::where(static_cast<uintptr_t>(value), nv, sizeof(nv));
    core::pe::where(static_cast<uintptr_t>(prev), pv, sizeof(pv));
    CORE_LOG("wndproc: SetWindowLongA(%p, GWL_WNDPROC) new %s prev %s from %s", static_cast<void*>(w), nv, pv, at);
  }
  return prev;
}

}  // namespace

CanvasX last_canvas_x() { return CanvasX{g_canvas_raw_x, g_canvas_x}; }

bool cursor_logical(POINT* out) {
  if (!g_active || !g_wnd || !out) return false;
  POINT p = {};
  if (!GetCursorPos(&p) || !ScreenToClient(g_wnd, &p)) return false;
  const LPARAM m = core::fit_map::map_lparam(g_fit, MAKELPARAM(p.x, p.y));
  out->x = static_cast<int16_t>(LOWORD(m));
  out->y = static_cast<int16_t>(HIWORD(m));
  return out->x >= 0 && out->y >= 0 && out->x < g_fit.game_w && out->y < g_fit.game_h;
}

// The game's main window when our window map is not active (GOG backend): visible, unowned, this process.
BOOL CALLBACK find_main(HWND w, LPARAM out) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid != GetCurrentProcessId() || !IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
  *reinterpret_cast<HWND*>(out) = w;
  return FALSE;
}

bool post_mouse(UINT msg, WPARAM wp, int x, int y) {
  HWND wnd = g_wnd;
  core::fit_map::Fit f = g_fit;
  if (!g_active || !wnd) {
    // GOG backend: its window procedure maps client points to the 800x600 game image with the same fit
    // (input_window.md, 0x180410a2), so the inverse of that fit lands on (x, y).
    wnd = nullptr;
    EnumWindows(&find_main, reinterpret_cast<LPARAM>(&wnd));
    if (!wnd) return false;
    RECT cr = {};
    GetClientRect(wnd, &cr);
    f = core::fit_map::fit(cr.right - cr.left, cr.bottom - cr.top, 800, 600);
  }
  // The pixel center of logical (x, y) in the client: the wndproc maps it back to (x, y).
  const int cx = f.ox + static_cast<int>((x + 0.5) * f.sx);
  const int cy = f.oy + static_cast<int>((y + 0.5) * f.sy);
  return PostMessageA(wnd, msg, wp, MAKELPARAM(cx, cy)) != 0;
}

void watch_messages(MessageWatch fn) { g_watch = fn; }
void filter_keys(KeyFilter fn) { g_filter = fn; }
bool post_char(uint8_t c) { return g_active && g_wnd && PostMessageA(g_wnd, WM_CHAR, c, 1) != 0; }

void set_ui_offset(int dx, int canvas_w) {
  g_ui_dx = canvas_w > 0 ? dx : 0;
  g_ui_w = canvas_w;
}

void on_display_mode(HWND wnd, int w, int h) {
  RECT cr = {};
  GetClientRect(wnd, &cr);
  g_wnd = wnd;
  g_fit = core::fit_map::fit(cr.right - cr.left, cr.bottom - cr.top, w, h);
  g_active = true;
  if (!g_subclassed) {
    g_prev = reinterpret_cast<WNDPROC>(g_swl(wnd, GWL_WNDPROC, reinterpret_cast<LONG>(&proc)));
    g_subclassed = true;
  }
  const RECT c = core::fit_map::clip_rect(g_fit);
  CORE_LOG("window_map: mode %dx%d in client %ldx%ld -> scale %.4f x %.4f offset (%d,%d) clip (%ld,%ld)-(%ld,%ld); "
           "window procedure %s",
           w, h, cr.right - cr.left, cr.bottom - cr.top, g_fit.sx, g_fit.sy, g_fit.ox, g_fit.oy, c.left, c.top, c.right,
           c.bottom, g_subclassed ? "on top" : "not installed");
  // The window is usually already active when the mode is set (no WM_ACTIVATE follows): clip now (D45).
  log_foreground("display mode set");
  if (GetForegroundWindow() == wnd) clip(wnd, "mode set, window in front");
}

void on_display_end(HWND wnd) {
  if (g_subclassed && reinterpret_cast<WNDPROC>(GetWindowLongA(wnd, GWL_WNDPROC)) == &proc) {
    g_swl(wnd, GWL_WNDPROC, reinterpret_cast<LONG>(g_prev));
    g_subclassed = false;
    CORE_LOG("window_map: display mode ended, window procedure removed");
  } else if (g_subclassed) {
    CORE_LOG("window_map: display mode ended, window procedure not on top: left in the chain");
  }
  g_active = false;
  release("display mode ended");
}

void install(bool ours, bool meter) {
  g_meter = meter;
  if (meter) {
    core::hook::install_api(reinterpret_cast<void*>(&SetWindowLongA), reinterpret_cast<void*>(&swl_api),
                            reinterpret_cast<void**>(&g_swl_api), "user32 SetWindowLongA (wndproc meter)");
    if (g_swl_api) g_swl = g_swl_api;
  }
  if (!ours) return;  // the GOG wrapper patches these imports itself when it loads
  g_center_cursor = core::ini::get_bool("Fixes", "CenterCursor", true);
  CORE_LOG("window_map: SetCursorPos %s ([Fixes] CenterCursor)",
           g_center_cursor ? "kept as asked (cursor at the screen center)" : "stock wrapper division");
  render_backend::on_renderer_loaded(&on_renderer);
  render_backend::on_module_loaded(&on_module);
  if (meter)
    if (void* p = core::patch_iat(GetModuleHandleW(nullptr), "USER32.dll", "ShowWindow", reinterpret_cast<void*>(&show_window)))
      g_show = reinterpret_cast<ShowWindowFn>(p);
  if (void* p = core::patch_iat(GetModuleHandleW(nullptr), "USER32.dll", "SetCursorPos",
                                reinterpret_cast<void*>(&set_cursor_pos)))
    g_scp = reinterpret_cast<SetCursorPosFn>(p);
}

}  // namespace mm9r::window_map
