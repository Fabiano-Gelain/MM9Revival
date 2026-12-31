#pragma once

namespace mm9r::mirror_flush {

// Meter `mirror_flush` (F5.5ib3b1, docs/research/water_gpu.md "Few large draws"): in the water mirror pass, the time of
// the renderer's three world draw steps (lightmapped polygon lists 0x1006bc50, one-pass polygon lists 0x10026500,
// translucent tree walk 0x10058140) and what the two lists hold when they are drawn: polygons, corners, groups that one
// draw could hold (texture + lightmap page), polygons that need the client's own path. "mirror_flush:" lines at Term.
void install(bool on);

}  // namespace mm9r::mirror_flush
