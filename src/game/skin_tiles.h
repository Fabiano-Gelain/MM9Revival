#pragma once

#include <cstdint>
#include <vector>

#include "ddraw11/ddraw11.h"

namespace mm9r::skin_tiles {

// GPU tiles (F5.6j2b2, D510-D513, docs/research/point_lights.md "GPU tiles"): a character's pose taken once per frame
// at its game-view draw and drawn by our renderer into its lamp tiles (ddraw11::skin_tile) instead of the engine's
// RenderObjects per tile. A hook on SetupTransforms (d3d.ren 0x100805b0) copies the nodes it leaves (view x world x
// node, the engine then puts its projection in front, in place); at each game-view model vertex call (char_light's
// hook) the object's world matrix, the base and that copy are kept with the pieces drawn; at a tile the world nodes
// W x inv(B) x (B x N) are made once (core/skin_pose.h). Objects not drawn in the game view this frame have no pose:
// the engine draws them (D510).
void install();
// The hook is in (LampShadows or SkinProof), so poses are kept.
bool hooked();

// The latest SetupTransforms: arr = its node array (null after a failure), base = the base matrix it read (block
// +0xe4), model = model data (block +0x1a4), flag = block +0xec, base_m = that base, nodes = copy of the nodes it left.
struct Setup {
  const float* arr = nullptr;
  const void* base = nullptr;
  const void* model = nullptr;
  uint32_t flag = 0;
  float base_m[16] = {};
  std::vector<float> nodes;
};
const Setup& last_setup();

// A game-view model vertex call (main renderer call, not in a tile pass or the water mirror): ctx = draw context,
// piece = the LOD piece drawn. Render thread.
void note_main(const uint8_t* ctx, const uint8_t* piece);
// Draws obj into tile `tile` of the running offscreen pass (after ddraw11::set_sun_tile) with VIEW/PROJ (row vectors);
// false = no pose of obj this frame or a piece that cannot be drawn so (the engine must draw it). top: the
// tile's highest world y too (sun tiles: the world layer's cut).
bool draw_tile(const void* obj, int tile, const float view[16], const float proj[16], bool top = false);
// F5.7h2b1 (`mirror_props` meter): the game-view pose kept for obj. age = frames since it was taken (0 = this
// frame); ok = W, B and the nodes were taken; nw = its world nodes (made on first ask, null when B is singular).
// False = nothing kept for obj. The pointers live until the next note of obj. Render thread.
struct PoseView {
  uint64_t age = 0;
  const void* model = nullptr;
  bool ok = false;
  const float* nw = nullptr;
  uint32_t nodes = 0;
  const ddraw11::SkinPiece* pieces = nullptr;
  int npieces = 0;
};
bool pose_of(const void* obj, PoseView* out);
// The LOD 0 piece of a model vertex call at ctx's LOD (the piece itself at LOD 0 or when no model piece lists it).
const uint8_t* lod0_piece(const uint8_t* ctx, const uint8_t* piece);
// F5.5ib7b (wall_cover): a model hidden behind walls. tile_asked: its pose was asked for a tile in the last few frames.
// can_hold: its pose is of the frame before, was the same in its last draws, and the object did not change since;
// hold: that pose counts as this frame's. The mirror must have made the pose's world nodes (it did if it used them).
bool tile_asked(const void* obj);
bool can_hold(const uint8_t* obj);
void hold(const uint8_t* obj);
// Stats for the lamp_view / gpu_tile lines.
struct Stats {
  uint64_t notes, objects, no_setup, singular, tiles, no_pose, refused;
  uint64_t lod_notes, lod_mapped;  // game-view calls at LOD > 0; of them, replaced by their LOD 0 piece
};
Stats stats();

}  // namespace mm9r::skin_tiles
