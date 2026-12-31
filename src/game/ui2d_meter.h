#pragma once

namespace mm9r::ui2d {

// 2D layout meter (docs/research/hud_ui.md, camera.md; D31): every distinct 2D draw sent to the renderer
// (BlitToScreen/WarpToScreen: surface size, source and destination rectangles, the game-code caller), each
// scene's camera rectangle and FOV (RenderScene SceneDesc), and the cursor position at every mouse click.
// Each distinct draw is logged once, so a session that opens every screen lists every HUD/menu element.
void install();

// Session totals at exit.
void finish();

}  // namespace mm9r::ui2d
