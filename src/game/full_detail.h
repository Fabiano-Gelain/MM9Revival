#pragma once

namespace mm9r::full_detail {

// Full model detail (F5.3b2, D167; docs/research/sun_lighting.md "Character shadows"): d3d.ren's model draw
// (0x10076154) skips a model when the camera is farther than the model's own far distance (model +0xbc squared) and
// fades it before that; 0x10078544 then picks a lower LOD by distance. With [Render] FullDetail=1 (default) the far
// test is patched out (full alpha, always drawn) and the LOD picker always returns level 0 (full detail, no blend):
// game view and sun pass alike. Meter `model_limits` (or [Debug] ModelLimits=1): one line per model drawn (name,
// far/fade values, LOD distances), observe only when FullDetail is off.
void install();

// True while the far-cut patch is applied in the loaded d3d.ren (the sun pass then needs no override of its own).
bool active();
// While on, the engine's own LOD picker runs (stock detail by distance) instead of level 0: the far shadow pass
// (F5.6e) draws far characters from a camera g_tile_dist away, so they take their low levels. Render thread.
void set_stock_lod(bool on);

}  // namespace mm9r::full_detail
