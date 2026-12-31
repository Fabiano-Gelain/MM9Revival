#pragma once

#include <cstdint>

namespace mm9r::mirror_props {

// Mirror props data (F5.7h2b1, D536-D539; docs/research/water_gpu.md "Props in the mirror pass"). Meter
// `mirror_props` (heavy; with [Render] WaterMirror=1): during the water mirror pass each prop model draw (d3d.ren
// 0x74010, water_mirror's hook) is followed: its light calls (char_light's hook, after the engine and our relight)
// and its draws (ddraw11 draw probe slot 1). Each is compared with what the game view kept: the pose (skin_tiles,
// world nodes from the mirror's own SetupTransforms vs the game view's), the pieces (LOD), the light-call colors of
// the frame before (age 1, what a mirror drawn before the game view could use) and of the same frame (age 0); the
// draws' textures, states, types; engine ms per prop. "mirror_props:" lines every 60 s and at renderer Term.
void install(bool meter);
bool on();

// water_mirror's model draw hook, around the engine's draw of one object: mirror = in the water mirror pass, else the
// game view (or another pass: the game-image probe sees only game-image draws). F5.7h2b2a ([Debug] MirrorPropsSides,
// 1 with the meter): the game view keeps per (object, skin index) the texture, states and specular alpha of its first
// draw; in the mirror every engine prop draw goes into side image 1, and a prop whose pose, colors and skin states
// were all kept the frame before is drawn by us into side image 2 (ddraw11::skin_side), else the engine's draws go
// there too; the two are compared every 2 s (shots\mirror_props_*.bmp). [Debug] MirrorPropsCull 0 none, 1 back, 2 front.
// F5.7h2b3 ([Render] WaterMirrorProps=1, the default (D544), needs WaterMirror=1): in the mirror pass, a prop whose kept data is all
// there (as for side image 2) is drawn by us into the mirror image; true = done, the engine's model draw is skipped.
bool draw_instead(const uint8_t* obj, bool is_char);
void begin_object(const uint8_t* obj, bool is_char, bool mirror);
void end_object(bool mirror);
// char_light's hook, after a model vertex light call (engine + our relight): main = the main renderer call site;
// lamp = the call got a per-pixel lamp set; ticks = QPC ticks of the whole call.
// set: the call's per-pixel lamp set (this frame's ddraw11 table), < 0 none; the game view keeps its content and the
// side-image draw of ours adds it to the mirror frame's table again (F5.7h2b2b).
void note_light(const uint8_t* ctx, const uint8_t* piece, const uint8_t* out, uint32_t n, bool main, bool lamp,
                uint64_t ticks, float set);

// F5.5ib7b (wall_cover): a prop hidden behind walls in the game view. used: this frame's mirror pass drew it from the game
// view's data. can_hold: all of that data is of the frame before; hold: it counts as this frame's.
bool used(const uint8_t* obj);
bool can_hold(const uint8_t* obj);
void hold(const uint8_t* obj);

}  // namespace mm9r::mirror_props
