#pragma once

#include <cstdint>

namespace mm9r::widescreen {

// Widescreen projection (F4.1, D79-D81; docs/research/camera.md, hud_ui.md). With our renderer and
// [Render] Widescreen=auto the game runs a logical screen of 600 lines with the monitor's aspect (2560x1440 ->
// 1067x600): cshell.dll's screen-width store is patched when it loads (the mode it asks for and its camera rect
// follow), the engine's config save gets the stock ScreenWidth back first (autoexec.cfg keeps 800), each world
// scene gets the Hor+ square-pixel FOV of the stock vertical (wobble kept, [Render] FovScale trims it). Menus and
// HUD (F4.1b): the game's UI keeps its stock 800x600 canvas (cshell's screen rect reads 800x600); every 2D blit
// is moved right by (W - 800) / 2 and the mouse reaches the game moved back (render_attach, window_map).
// [Render] Widescreen=auto | off | <w>:<h> (forced aspect, shown fitted).
// meter: "wide:" lines (setup, patch, renderer screen width, scene FOV in -> out, scene rects, totals at exit:
// canvas screen-rect reads, blits moved).
void install(bool ours, bool meter);
void finish();

}  // namespace mm9r::widescreen
