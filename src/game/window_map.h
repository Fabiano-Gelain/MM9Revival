#pragma once

#include <windows.h>

#include <cstdint>

namespace mm9r::window_map {

// With our renderer ([Render] Backend=revival) the game window and mouse behave as under the GOG ddraw.dll
// wrapper (docs/research/input_window.md, D44-D47): while a fullscreen display mode is active, a window
// procedure first in the chain (installed at SetDisplayMode, removed at the end of the mode if still on
// top) maps mouse lParams into game coordinates with the fitted image's offsets and scales, reports the game
// size in WM_SIZE, clips the cursor to the image on activation and releases it on deactivation / focus loss;
// lithtech.exe's SetCursorPos import is replaced the same way (its only import of the three the wrapper patches).
// cshell.dll's own imports are left alone (D47). The renderer's request for a topmost window becomes a
// plain top placement (the borderless window must not cover other windows after Alt+Tab).
// ours: replace the import (only with our renderer). meter: log every GWL_WNDPROC change on any window
// (caller module; both backends, to compare the chain order) and the first mapped clicks.
void install(bool ours, bool meter);

// Widescreen UI canvas (F4.1b): mouse x reaches the game moved left by dx and kept inside 0..canvas_w-1 (the game's
// UI is 800 wide); 0 = off.
void set_ui_offset(int dx, int canvas_w);

// The last mouse message's canvas x: raw = screen x - dx (may be outside the canvas), sent = what the game got.
struct CanvasX {
  int raw, sent;
};
CanvasX last_canvas_x();

// The OS cursor in logical screen coordinates of the active mode (e.g. 1067x600; the render target's logical
// pixels). False when no mode of ours is active or the cursor is outside the image.
bool cursor_logical(POINT* out);

// Tests (auto_load clicks): posts a mouse message at logical screen (x, y) (the mode's size, e.g. 1067x600) to
// the game window, through our window procedure like a real one. GOG backend (no map of ours): 800x600 fit in the
// main window's client, which the wrapper's procedure maps back. False when no game window is found.
bool post_mouse(UINT msg, WPARAM wp, int x, int y);

// One watcher of wheel and key-down messages (WM_MOUSEWHEEL, WM_KEYDOWN) that reach our window procedure; it only
// looks (the game still gets them). Called on the window's thread. G1b1 save list scroll.
using MessageWatch = void (*)(UINT msg, WPARAM wp, LPARAM lp);
void watch_messages(MessageWatch fn);

// One filter of keyboard messages (WM_KEYDOWN, WM_KEYUP, WM_CHAR): true = the game does not get it (a note being typed
// on the map screen, G2b3). Called on the window's thread, after the watcher.
using KeyFilter = bool (*)(UINT msg, WPARAM wp);
void filter_keys(KeyFilter fn);
// Tests: posts a typed letter (Windows code page) to the game window.
bool post_char(uint8_t c);

// ddraw11 Options callbacks (set by game/render_backend).
void on_display_mode(HWND wnd, int w, int h);
void on_display_end(HWND wnd);

}  // namespace mm9r::window_map
