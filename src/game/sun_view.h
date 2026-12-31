#pragma once

#include <cstdint>

namespace mm9r::sun_view {

// sun_objects (F5.3a3, D127/D132/D152-D154, docs/research/sun_lighting.md): after each RenderCamera of the game
// (lithtech 0x407dbb), the engine's own RenderObjects (0x407e8d) draws the characters near the player from our own
// camera object (CreateObject type 5, made once per world) placed far along the engine sun, into ddraw11's
// 1024x1024 offscreen target; the game frame is not touched. Logs the first pass and every SunViewEvery passes
// (characters listed, draws, vertices, clears, time) and saves one image of the sun view per run
// (shots\sun_view.bmp, debug key only). Feeds the character shadows (F5.3b2, ddraw11 ShadowParams: strength by the
// game clock, stable light: fixed width, centered on the player and snapped to the map grid, D166). Our renderer
// only; on with [Render] Shadows=1 (default 1, D172) or [Debug] SunObjects=1 (images and checks, D127).
void install();

// World shadows on characters (F5.3c2, D184, D188): true when this object (lithtech object pointer) got a shadow tile
// in the last sun pass with the uncut layer, so its pixels can be shaded by the map; false during our own sun pass
// and when shadows on characters are off. Render thread.
bool char_tile(const void* object);
// The same without the in-game switch (CharShadowKey): the object has a tile in the last pass.
bool has_tile(const void* object);
// cpu_cost meter (F5.5 FPS): logs and clears the per-frame CPU cost lines gathered so far.
void log_costs(const char* why);
// Props receive (F5.5): true when this object was drawn into a usable cascade of the static prop layer and the
// shadows on characters are on (same switch): its pixels are shaded like a character's. Render thread.
bool prop_receiver(const void* object);
// Receiver meter (F5.5d, [Debug] ReceiverLog=N lines): the game view drew `object` with engine sun visibility `vis`
// and our decision `shaded`; each change of its state (lists it is in, vis 0/between/1, shaded) is logged with its
// distance from the player camera. Render thread.
void note_receiver(const void* object, float vis, bool shaded);
// The game view's model light call of `object` with the engine sun visibility `vis` (char_light, main draw only):
// far shadows (F5.6e) skip characters not drawn lately or without engine sun (indoors, D214). Render thread.
void note_main_draw(const void* object, float vis);
// Lamp view proof (F5.6j1b, [Debug] LampView=1): the game view's model light call of `object` at world point `at` with
// its object transform (world = R model + t) and its `count` engine light entries (core::model_light::Light, 0x2c
// each, model space); the strongest is kept (in world space) for the lamp tile.
// Lamp cubes (F5.6j2a, D503): the cube slot holding the map lamp at world `pos` with radius `r` (within 2 units),
// or -1; lamp_cubes_on: lamp shadows on and some cube kept. Render thread.
int lamp_cube(const float pos[3], float r);
bool lamp_cubes_on();
void note_main_lamps(const void* object, const float at[3], const float xform[16], const void* lights, uint32_t count);
// Our own sun pass is running (its RenderObjects calls light models too). Render thread.
bool in_pass();
// The engine sun visibility `object` last had in a game-view model light call (note_main_draw); false if never seen.
bool main_vis(const void* object, float* vis);
// Shadows on characters configured and switched on (CharShadowKey); the key's name ("" when not watched).
bool chars_on();
const char* chars_key();
// Water key (L, F5.7b1/F5.7d2): false while switched off in game (planar mode: the reflection only).
bool water_key_on();
// Water reflection drawn now: 0 off, 1 full (planar), 2 light (screen-space march + sky image, F5.5ib3d); hands a change
// by the key to the renderer. Render thread, before the frame's scenes.
int reflect_mode();

// Engine camera helpers for other passes (F5.7d1 water mirror; same engine functions as the sun pass). own_camera:
// *cam is kept a live engine camera object (type 5), made again when the world dropped it; null if it cannot be.
// place_camera: position, rotation (x, y, z, w), rect (logical l, t, r, b) and FOV (radians). render_camera: the
// engine's RenderCamera (0 = drawn) past our hook. vis_force: the next scene rebuilds d3d.ren's visible-leaf list.
// on_before_camera: fn runs before each game RenderCamera (not inside our own passes). Render thread.
uint8_t* own_camera(uint8_t** cam);
void place_camera(uint8_t* cam, const float pos[3], const float rot[4], const int rect[4], float fov_x, float fov_y);
int render_camera(uint8_t* cam);
void vis_force();
// One visible list per camera (F5.5ib3c): vis_begin puts the camera's kept list in place or forces its rebuild, vis_end
// (after the scene) keeps a list the engine built. vis_begin false = not available: vis_force before and after the pass.
constexpr int kVisGame = 0, kVisMirror = 1;
bool vis_begin(int set, const float pos[3], const float rot[4]);
void vis_end(int set, const float pos[3], const float rot[4]);
// vis_hold: until vis_release(kept, vis_stamp() read after the hold) the visible-leaf list stays as it is, for a pass that
// draws no world (F5.5ib3d); false = the list is empty now (a sun pass emptied it): use vis_force around the pass.
bool vis_hold(uint32_t* kept);
uint32_t vis_stamp();
void vis_release(uint32_t kept, uint32_t held);
using BeforeCamera = void (*)(uint8_t* game_camera);
void on_before_camera(BeforeCamera fn);

}  // namespace mm9r::sun_view
