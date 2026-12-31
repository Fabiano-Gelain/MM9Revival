#pragma once

#include <cstdint>
#include <vector>

namespace mm9r::occl_census {

// Hidden scenery (F5.5ib6, D546, D551): how many models and world polygons of the game view and of the water mirror leave
// nothing in the final depth, and what not drawing them saves. Measures only. [Debug] OcclCensus:
//  1 still camera: OcclLearn frames (40) are tested with occlusion queries from world frame OcclStart (400) on; then
//    blocks of 60 frames in turn: nothing left out, the hidden models, the hidden world polygons, both, both but only in
//    the game view: CPU ms outside Present per kind of block.
//  2 moving camera: every frame from OcclStart on is tested, for OcclLearn frames: hidden things that show up next frame.
//  3 the walls' answer checked (F5.5ib7a, wall_cover): every frame from OcclStart on is tested, for OcclLearn frames:
//    models called hidden against their samples in the final depth.
//  4 the walls' answer used: blocks of 60 frames in turn: off, asked only (its cost), models left out in the game view.
//    Net CPU ms.
// "occl_census:" lines.
void install();
bool on();
bool sampling();  // the frame under way is tested: the client draws everything itself, one draw at a time

// The thing whose draws follow (model draw 0x10074010, polygon draws 0x10066bc0 and 0x100241f4).
void begin_model(const void* object, bool is_char);
void begin_poly(const void* poly, bool one_pass);
void end_item();
// Left out in the pass under way.
bool skip_model(const void* object);
// Where the polygons the pass under way draws are to be noted, null: nobody asks; walked() after the last one.
std::vector<void*>* walls_wanted();
void walked();
// The visible polygon list of the pass under way without the left-out ones; *n changes with it.
void* const* filter(void* const* list, uint32_t* n);

}  // namespace mm9r::occl_census
