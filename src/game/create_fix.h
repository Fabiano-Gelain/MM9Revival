#pragma once

namespace mm9r::create_fix {

// Character creation fixes of stock game bugs (F4.3b, D96; docs/research/hud_ui.md).
// Faces: the creation screen (vtable 0x100be9bc) adds four click hotspots (class 0x100beb24, ids 0x3fd-0x400 =
// select character 1-4, the same commands as keys 1-4) with the rect of the face picture taken at init
// (0x10014a2f), before that picture has a size: x 703, y 13 + 100 i, 0x0, so no click hits them (GOG renderer
// too). Once the screen is current, each such hotspot still at 0x0 in the stock place gets the face's drawn
// size 60x80 (the init's own constants for the face, 0x100149dd and 0x10014930) through its SetRect (+0xd0).
// [Fixes] CreationFaces=1 (default) | 0 = stock. Logged "create_fix:".
void install();

}  // namespace mm9r::create_fix
