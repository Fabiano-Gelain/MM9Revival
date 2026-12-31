#pragma once

namespace mm9r::water_mirror {

// Planar water reflection, proof pass (F5.7d1, D310, D328-D332; docs/research/effects.md "Planar mirror"): before
// each game RenderCamera (sun_view hook) the engine draws the whole scene again from our own camera mirrored in the
// water plane of the last frame's water draws (core::water_reflect::mirror_pos / mirror_quat) into ddraw11's mirror
// target (frac x the game image, pixels under the plane dropped); the water draws of the same frame mix it in
// (F5.7d2, ddraw11 WaterParams::planar, sun_view water strengths). d3d.ren's visible-leaf list is rebuilt for the
// mirror camera and again for the game's. Our renderer only; [Render] WaterMirror=1 (default 0, D336), [Render]
// WaterMirrorScale (percent of the game image, default 100, D339), key L (sun_view water key) skips the pass;
// [Render] WaterMirrorChars=0 (default 1, D331, D344) drops characters from the mirror: d3d.ren's per-model draw is
// hooked and skips character models during the pass (F5.7d2b).
// meter `water_mirror`: first pass, then every 60 s: passes, skipped (no water / eye under it / refused), draws,
// vertices, clears, characters skipped per pass, ms per pass (avg, max); [Debug] WaterMirrorShot=N saves pass N's image
// (shots\water_mirror.bmp, and water_mirror_flip.bmp turned as the water reads it).
void install();
// F5.7e: logs the last pass result (mirror / skip reason, plane, eye, forward y, planes with triangles) and the water
// draws since that pass (offered, water, planar, no mirror); called at each shot. Result changes are logged as they
// happen (`water_mirror: change` lines, at most 400).
void log_state(const char* why);
// True while our mirror pass renders (F5.6d1 meters tell its engine calls from the game view's).
bool in_pass();
// World height under which the pass under way draws nothing.
float pass_height();

}  // namespace mm9r::water_mirror
