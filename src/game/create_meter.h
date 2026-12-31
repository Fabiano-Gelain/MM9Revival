#pragma once

#include <cstdint>

namespace mm9r::create_meter {

// Character creation meter (F4.3b; docs/research/hud_ui.md). Read-only: logs what the game does on the
// creation screen (mmixcreatechar.cpp, vtable 0x100be9bc), never changes it.
// - "create: cmd": every command the screen handles (0x10015ec0, control id from the control's vtable +0x3c;
//   0x3fd-0x400 = select character 1-4, the face hotspots and keys 1-4), with the selected character
//   (0x100e0358) before and after.
// - "create: mouse": each left down/up a control of the creation screen takes or refuses (base handlers
//   0x10083c90 / 0x10083cd0), with the control's vtable, id, rect and the point.
// - "create: name": the name edit (screen +0xa0) when its state changes: alignment +0x64, caret index +0x84,
//   text +0x98, the centered text x +0xa4 that the caret uses (0x10087000), and the caret x/y the game set.
// Installs once cshell.dll is loaded and its bytes match (logged "create: ..."); [Meters] create.
void install();
void finish();

}  // namespace mm9r::create_meter
