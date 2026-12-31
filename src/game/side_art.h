#pragma once

#include <cstdint>

// Widescreen menu side art (F4.3, D91-D94): on a wide screen, every frame that drew a full-screen 800x600
// background (a menu screen's background, cshell 0x10033370, or the loading screen, cshell 0x10034cf0) gets
// parchment panels beside the centered 4:3 canvas; other frames (world, movies) keep their sides.
namespace mm9r::side_art {

// [Render] SideArt (default 1), SideRuleAlpha, SideShadow, SideEdge. Loads the parchment from the game's
// ART.REZ and registers the blit and swap observers (call before render_attach::install()). Needs our renderer.
void install(bool meter);
// The attached screen's UI offset (widescreen on_attach): 0 = not wide, no art.
void set_dx(int dx);
void finish();

}  // namespace mm9r::side_art
