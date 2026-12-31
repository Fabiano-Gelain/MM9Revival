#pragma once

#include <cstdint>

namespace mm9r::skin_proof {

// Skin proof (F5.6j2b, D507, docs/research/point_lights.md "Model skinning path"): meter `skin_proof` ([Debug]
// SkinProof=1). A hook on SetupTransforms (d3d.ren 0x100805b0) copies the world-space nodes it leaves (the engine then
// multiplies them by its screen matrix in place). At every model vertex call (0x1003d724, through char_light's hook)
// the call's camera is taken back from one node (S = engine node x inv(world node)), the source vertices are skinned
// in world space from the copy (core/skin_pose.h) and kept per (object, piece) for the frame. A later call of the
// same piece in the same frame (a lamp or sun tile, or the game view after a tile) projects the kept pose with its
// own camera and compares it with the vertices the engine wrote: max error in pixels, vertices over 0.01 and 1 px,
// world nodes kept vs now. Also: our float replica vs the engine (bit for bit), the time inside the engine call in
// tile passes vs our world pose, model data +0x204 values, LOD-morph calls (ctx +0x460, not replicated).
// "skin_proof:" lines every 600 frames and at Term.
void install();
bool on();
// ctx = draw context, piece = LOD piece (arg 1), out = engine output (0x20 bytes per vertex), nodes = arg 5, n =
// vertices; main = the main model draw's call (not the shadow texture path); pass = inside our sun/lamp tile pass;
// call_ticks = QueryPerformanceCounter ticks spent in the engine call. Render thread.
// One SetupTransforms call (skin_tiles' hook): its time, success, world flag (block +0xec).
void note_setup(uint64_t ticks, bool ok, bool world_flag);
void note(const uint8_t* ctx, const uint8_t* piece, const uint8_t* out, const float* nodes, uint32_t n, bool main,
          bool pass, uint64_t call_ticks);

}  // namespace mm9r::skin_proof
