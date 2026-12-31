#pragma once

namespace mm9r::mirror_gpu {

// GPU mirror proof (F5.7h2a, D519, D522-D524; docs/research/water_gpu.md). Meter `mirror_gpu` (heavy; with
// [Render] WaterMirror=1): during the mirror pass d3d.ren's world polygon draw (0x10066bc0, cdecl polygon) is hooked
// and each of its draws (FVF 0x2c4) is compared with the vertices core::mirror_geo builds from the polygon's own data
// (record positions and u/v, color texture record scale, lightmap axes) and the draw's transform: screen px, depth,
// rhw, u/v and lightmap u/v errors; polygons without a texture record of ours counted (D524). Logs every 60 s and at
// renderer Term ("mirror_gpu:" lines).
// F5.7h2a2b (D532, D535): with [Render] WaterMirrorWorld=1 (default 0: slower per polygon than the engine) the
// hook draws each mirror world polygon itself (the client's lightmap and texture binds, then world positions through
// ddraw11::draw_world) and skips the client's CPU transform; polygons it cannot rebuild stay with the client.
// "mirror_world:" lines at 60 s (meter) and Term: counts, per call time of ours and of the client's draw.
void install(bool meter);

}  // namespace mm9r::mirror_gpu
