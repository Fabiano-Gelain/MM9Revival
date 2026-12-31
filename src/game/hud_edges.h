#pragma once

#include <cstdint>

namespace mm9r::hud_edges {

// Widescreen HUD edge groups (F4.2, D88-D90; docs/research/hud_ui.md). The HUD (mmixhud.cpp, class vtable
// 0x100bf3f0) and its panel (hud +0x18c) add every element through the container AddChild 0x10084ac0; each
// child is drawn through vtable +0x08 (no arguments; +0x14 is the update tick) and gets the mouse through
// +0x20 left down/double, +0x24 left up, +0x28 right down, +0x2c right up, +0x30 move; one argument: the mouse point {x, y}). Each direct
// child of those two containers gets a copy of its class vtable with those six slots wrapped: by its stock rect
// (vtable +0x04 GetRect) it belongs to the left group, the right group or the center (core/hud_edges.h). A side
// group's draw moves its blits to the screen edge (render_attach extra offset); its mouse handlers see the point
// where the stock rect is shown, so the stock hit tests and actions run unchanged and the place the left column
// leaves behind no longer hits it (D89). The game's cursor (object at 0x10173604, draw = vtable +0x28, no
// arguments, called from 0x10033537 and 0x100a4fb8) is drawn at the real mouse x when the canvas clamp moved it.
// Needs the widescreen UI canvas (F4.1b). [Render] HudEdges=1 (default, D90) | 0 (stock layout, centered).
// meter: "hud:" lines (wrapped controls with rect and group, side-group clicks with the point they saw and
// whether they took it, cursor class); totals at exit.
void install(uintptr_t cshell_base, bool meter);
void set_dx(int dx);  // the canvas offset of the attached screen; 0 = off
int screen_read_extra();
// The extra x of the side-group control drawn last frame at canvas (x, y) (left -dx, right +dx), 0 elsewhere.
int extra_at(int x, int y);  // the extra x for screen reads made inside a side group's draw
void finish();

}  // namespace mm9r::hud_edges
