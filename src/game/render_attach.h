#pragma once

#include <cstdint>

namespace mm9r::render_attach {

// The engine calls 0x40ce90 with its RenderStruct (g_Render 0x49dd40) after every renderer Init
// (docs/research/rendering.md). One hook owns that function; meters register a callback that receives the
// RenderStruct before the engine continues, on the render thread. Register before install().
using Callback = void (*)(uint8_t* render_struct);
void on_attach(Callback cb);

// The renderer's SwapBuffers slot (RenderStruct +0xbc) is owned here so several meters can run around it:
// before() runs before the swap (the frame is still in the back buffer), after() once it returned.
// Register before install(); swapped again after every renderer Init (the engine reloads d3d.ren).
using SwapCallback = void (*)();
void on_swap(SwapCallback before, SwapCallback after);
// One callback that runs before every before() above, so what it draws is in the frame the others see
// (screenshots, meters): the widescreen side art (F4.3).
void on_swap_first(SwapCallback first);
// The renderer's Term slot (+0x70) is owned here: each callback runs before the engine's Term, i.e. before
// d3d.ren is unloaded (remove code hooks placed inside it). Register before install().
void on_term(SwapCallback cb);

// The renderer's RenderScene slot (RenderStruct +0xb0) is owned here too: each callback receives the SceneDesc
// (engine 0x40f232 fills it; docs/research/camera.md) before the renderer draws it, on the render thread.
using SceneCallback = void (*)(uint8_t* scene_desc);
void on_scene(SceneCallback cb);

// The renderer's CreateContext slot (+0x8c): cb(init, ctx) after the renderer built the context for a world
// (init +0 = the main world, ctx +8 = the same; sun_lighting.md). Register before install().
using ContextCallback = void (*)(uint8_t* init, uint8_t* ctx);
void on_context(ContextCallback cb);

// The renderer's StartOptimized2D/EndOptimized2D slots (+0xa4/+0xa8): cb(true) once the renderer entered its
// 2D mode, cb(false) when it left it (and at every renderer Init). One owner (the render backend).
using TwoDCallback = void (*)(bool on);
void on_2d(TwoDCallback cb);

// The 2D blit slots (BlitToScreen +0xec, WarpToScreen +0xf0) are owned here when an observer is registered:
// each request is seen as the game made it (warp = true for WarpToScreen). Register before install().
struct LTRect {
  int32_t l, t, r, b;
};
// BlitRequest: +0x00 surface handle, +0x0c source LTRect* (null = whole), +0x10 destination LTRect*.
struct BlitRequest {
  void* surface;
  uint32_t f04, f08;
  LTRect* src;
  LTRect* dst;
};
using BlitCallback = void (*)(BlitRequest* request, bool warp);
void on_blit(BlitCallback cb);
// One filter asked after the observers: true = the renderer does not draw this blit (the loot screen's photo
// background, D366). Only with the blit slots owned (own_blits).
using BlitSkip = bool (*)(BlitRequest* request);
void set_blit_skip(BlitSkip fn);

// Widescreen UI canvas (F4.1b): own the blit slots (call before install()), then set_blit_offset(dx) moves every
// 2D blit's destination right by dx (observers see the moved rect, the game's rect is put back after the call).
void own_blits();
void set_blit_offset(int dx);
int blit_offset();
// HUD edge groups (F4.2): an extra x on top of the offset for the blits made until it is set back; returns the
// previous value (nesting). Only while the offset is on.
int set_blit_extra(int extra);
uint32_t blits_moved();
// Engine FillRect calls on the screen surface moved the same way (the edit caret, F4.3b); installed with own_blits.
uint32_t fills_moved();
// Fills [l, r) x [t, b) of the screen surface in game UI coordinates with an HLTCOLOR (0x00RRGGBB) through the
// engine FillRect, moved like the game's own fills. Render thread; false when the engine FillRect differs.
bool fill_screen(int l, int t, int r, int b, uint32_t color);

// Camera of the last world scene (SceneDesc +0xc0 position, +0xcc rotation quaternion, +0xb4/+0xb8 fov in
// radians) and how many scenes were rendered so far; valid once scenes() > 0.
struct Camera {
  float pos[3];
  float rot[4];
  float fov_x, fov_y;
  float out_fov_x, out_fov_y;  // after the on_scene observers (widescreen Hor+), as the renderer got it
  int rect[4];                 // SceneDesc +0xa4 l, t, r, b (logical pixels)
};
uint32_t scenes();
Camera last_camera();
// Scenes our own code asks the engine to render (the sun view, F5.3a3) while on: passed straight to the renderer,
// not counted, not seen by on_scene observers, last_camera() unchanged. Render thread.
void set_private_scenes(bool on);
bool private_scenes();

// Installs the hook once (later calls do nothing).
void install();

// Thread that called the hook last (the render thread); 0 before the renderer is attached.
unsigned long render_thread();

}  // namespace mm9r::render_attach
