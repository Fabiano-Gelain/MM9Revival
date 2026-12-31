#pragma once

#include <windows.h>

#include <cstdint>
#include <vector>

namespace core::lamp_light {
struct Set;
struct Side;
}  // namespace core::lamp_light

// ddraw11: DirectDraw 7 / Direct3D 7 implemented on Direct3D 11 (generic: knows no game).
// The client gets an IDirectDraw7 from create(); every object made from it (surfaces, IDirect3D7,
// IDirect3DDevice7, vertex buffers) is ours. Surfaces live in CPU memory, except the flip chain's back
// buffer (a D3D11 render target) and Z buffers; textures are uploaded when a draw uses them after a change.
// A fullscreen cooperative level + display mode is shown as a borderless window covering the monitor (or
// exclusive fullscreen at the monitor's mode), the game image fitted inside it (core/fit_map.h). Methods outside what is implemented return DDERR_UNSUPPORTED
// and are logged once (`unsupported()` in the stats).
namespace ddraw11 {

struct Options {
  bool warp = false;      // WARP (software) adapter: tests
  bool headless = false;  // no window changes, no swap chain: Flip only counts (tests)
  bool point_present = false;  // scale the game image with point sampling instead of linear
  // Internal resolution (F3.4a): the render target is the display mode size times this factor; the client
  // still sees the mode size (draws, rects, locks are scaled by us). 0 = fit the output: the size the image
  // takes on the monitor (D66). 1 = the mode size. Headless: 0 means 1.
  float scale = 1.0f;
  // Called whenever the render target is read back for the CPU (a Lock or a Blt from the back buffer after
  // GPU draws), on the thread that caused it: the client can tell which of its code paths reads the screen.
  void (*on_readback)() = nullptr;
  bool keep_window = false;    // never restyle/move the window (tests with a hidden window and a swap chain)
  bool exclusive = false;      // exclusive fullscreen at the monitor's mode instead of a borderless window
  // Texture sampling for A/B comparisons; both override set_filters(). as_asked = exactly as the client asks
  // (D3D7 filters, mip filter, SetLOD). wrapper_sampling = as the GOG D3D9 wrapper does (F3.3a trace): linear
  // minification becomes 16x anisotropic, mip maps never used.
  bool as_asked = false;
  bool wrapper_sampling = false;
  // GOG wrapper half-pixel shift on Z-tested draws, for A/B only (F3.3a/b): 0 none (D3D7 rules); 1 positions
  // moved half a pixel up-left, minus one 1/256 snap step so edges that fall exactly on the sample point go
  // the way the GOG image shows them (F3.3b pick meter on the window seams of save Start).
  int wrapper_offset = 0;
  // Presentation (flip model always): vsync waits for the vertical blank (never tears; a VRR display still
  // follows the frame rate below its maximum); off = sync interval 0 with tearing allowed where DXGI
  // supports it (for VRR above the cap, or to measure). max_latency = frames DXGI may queue ahead (1-16).
  bool vsync = true;
  int max_latency = 1;
  // On-screen counter (set_overlay): extra text drawn under the frame and present lines, e.g. the limiter mode;
  // '\n' starts a new line (up to 5 lines of 60 characters).
  const char* (*overlay_extra)() = nullptr;
  // Called after a fullscreen SetDisplayMode has sized the output window (game image w x h), and when the
  // mode ends (RestoreDisplayMode or the DirectDraw object released). The client maps input there.
  void (*on_display_mode)(HWND wnd, int w, int h) = nullptr;
  void (*on_display_end)(HWND wnd) = nullptr;
  // Called for each texture CreateSurface, on the client's thread, with the size and the return address of the
  // call (the client may replace it with its own caller; the pick meter prints it). True marks the texture
  // soft: it follows set_soft_filter() instead of the 3D filter option (F3.4c: lightmaps).
  bool (*soft_texture)(int w, int h, void** creator) = nullptr;
  // Frame census (census()): called on the draw's thread to name its call site; writes up to max client-chosen
  // site numbers (e.g. module offsets of return addresses, innermost first) and returns how many.
  int (*draw_sites)(uintptr_t* out, int max) = nullptr;
  // MSAA samples per pixel at start (F3.5, D73): 0/1 off, 2, 4, 8; the highest supported count at or below
  // it is used. set_msaa() changes it later.
  int msaa = 0;
  // Tests: before each present, read the output buffer back and keep its lowest alpha (Stats::output_alpha_min).
  bool probe_output_alpha = false;
};

// Creates the DirectDraw object (iid must be IID_IDirectDraw7). Returns DDERR_* on failure.
HRESULT create(const Options& options, const IID& iid, void** out);

struct Stats {
  uint64_t draws, vertices, presents, uploads, upload_bytes, readbacks, writebacks, unsupported_calls;
  uint64_t swap_chains, swap_chain_failures;  // swap chains created / creation failures
  double readback_ms;  // time spent waiting for render-target readbacks
  int surfaces_alive, textures_alive;
  uint64_t present_failures;  // Present calls that returned an error
  uint64_t overlay_updates;   // times the on-screen counter text was redrawn
  double latency_wait_ms;     // time waiting on the frame-latency object (display queue full)
  // State coverage: distinct fixed-function state combinations drawn, those the shaders do not emulate,
  // and draws made with one of them (each combination is logged once as "render11 state:").
  uint64_t states, states_uncovered, draws_uncovered;
  // MSAA (F3.5): samples in use, resolves of the multisampled target, 2D draws snapped to whole target pixels
  // (axis-aligned rectangles) and 2D draws left as they are (other shapes), 3D draws with the alpha test
  // evaluated per sample.
  int samples;
  uint64_t msaa_resolves, snapped_2d, unsnapped_2d, a2c_draws;
  int output_alpha_min;  // lowest alpha of the last probed output frame (Options::probe_output_alpha), -1 = none
  // 2D paths on a scaled target (F3.4d): textured quads inside set_2d(true), CPU rectangles drawn with the 2D
  // filter (blits), CPU rectangles drawn point-sampled (writes while the CPU mirror is stale, UiFilter off) and
  // CPU-changed pixels flushed from the mirror (point); pixel counts at logical size.
  uint64_t draws_2d, rects_linear, rects_point, rects_changed, px_linear, px_point, px_changed;
};
Stats stats();
// Same counters without taking the layer's lock (values may tear): for a watchdog thread that must not
// block while the render thread is stuck inside the layer.
Stats stats_nolock();
// The renderer lock as it is now, without taking it (hang meter, F5.6j2b2 play-test hang): owner thread id (0 =
// free), recursion count, lock count (-1 = free; lower = waiters). Any thread.
void lock_state(unsigned long* owner, long* recursion, long* lock_count);

// The client marks its screen-space 2D (HUD and menu art drawn as textured quads) from here until set_2d(false).
// With a scaled target (Options::scale) pre-transformed draws in that span are placed on the logical pixel
// grid (a quad from x to x + w covers target pixels x*k to (x + w)*k) instead of the half-pixel D3D7 rule
// that 3D keeps, so 2D art lines up with blits and CPU-drawn pixels. No effect at scale 1. Render thread.
void set_2d(bool on);

// Texture filters (F3.4b, D69), independent, switchable at any time (any thread); both false at start.
// tex3d_filtered: draws outside the 2D span that the client samples linearly get 16x anisotropic filtering with
// linear mips (its point draws stay point); false = every such draw point sampled, mip maps kept as asked.
// ui_filtered: the 2D span (set_2d) and whole-rect blits into a scaled target are sampled bilinearly, clamped
// to the source (tile) edges; false = point. CPU pixels written through a lock stay point.
// Options::as_asked / wrapper_sampling override both.
void set_filters(bool tex3d_filtered, bool ui_filtered);
void get_filters(bool* tex3d_filtered, bool* ui_filtered);
// 2D filter mode (F4.1c, D83) for the same 2D span and blits; set_filters(.., true) = bilinear, false = point;
// get_filters reports any mode but point as filtered. sharp = bilinear only across the one target pixel at each
// texel boundary (point at whole scales); bicubic = Catmull-Rom; lanczos = Lanczos-3. All alpha-weighted and
// clamped to the quad's u/v rectangle. Any thread.
enum class UiFilter { point = 0, bilinear, sharp, bicubic, lanczos };
constexpr int kUiFilterCount = 5;
void set_ui_filter(UiFilter f);
UiFilter ui_filter();
const char* ui_filter_name(UiFilter f);
// INI value -> mode: point|bilinear|sharp|bicubic|lanczos, or filtered (= bilinear); false if unknown.
bool parse_ui_filter(const char* s, UiFilter* out);
// Soft textures (Options::soft_texture) outside the 2D span: filtered (default) = sampled as the client asks
// while the 3D option is point, as the 3D option otherwise; false = point always. Any thread.
void set_soft_filter(bool filtered);
bool soft_filter();
// Translucent effects (F3.4c, D72): when on, 3D draws with alpha blending, Z test on and Z write off (halos, glows,
// particles) are sampled like soft textures. Off at start. Any thread.
void set_soft_translucent(bool on);
bool soft_translucent();
// MSAA (F3.5, D73-D75): request n samples per pixel (0/1 off, 2, 4, 8), applied at the next present (the
// highest supported count at or below n). msaa() = samples in use by the newest device (1 before one). With
// MSAA on, the 2D span (set_2d) is drawn pixel-exact (axis-aligned quads snapped to whole target pixels) and
// alpha-tested 3D draws evaluate the alpha test at every sample (smooth cut-out edges, same shape). Any thread.
void set_msaa(int n);
int msaa();
// Tests: D3D11_FILTER, MaxAnisotropy and AddressU of the sampler bound at pixel-shader slot `slot` of the newest
// device (the last draw's); false if none.
bool bound_sampler(int slot, int* filter, int* max_anisotropy, int* address_u);

// The whole render target at its real (scaled) size, B8G8R8A8 rows, from the newest DirectDraw object;
// false before one exists. For screenshots at the internal resolution and the tests. Any thread.
bool read_target(std::vector<uint32_t>* px, int* w, int* h);

// Offscreen target (F5.3a3 sun view, D153): from begin_offscreen until end_offscreen, every draw and clear of the
// newest device goes to a size x size image with its own Z (both cleared at begin: black, alpha 0, Z 1) instead of
// the game image; the client's logical square [0, logical) x [0, logical) fills it. Viewport and transforms the
// client sets meanwhile are put back at its next call after end (the game frame keeps its state). Render thread.
// read_offscreen: the image of the last pass (B8G8R8A8 rows). False before a device or while on.
bool begin_offscreen(int size, int logical);
void end_offscreen();
bool read_offscreen(std::vector<uint32_t>* px, int* w, int* h);
struct OffscreenStats {
  uint64_t passes, draws, vertices, clears;
};
OffscreenStats offscreen_stats();
// Mirror target (F5.7d1, D310, D328-D332): from begin_mirror until end_mirror, every draw and clear of the newest
// device goes to an image of frac x the game image's real size with its own Z (cleared at begin: black, alpha 0, Z 1) instead of the game image; the
// client's logical lw x lh screen fills it (any aspect). Pre-transformed 3D pixels whose world position (rebuilt from
// x, y, rhw with the client's VIEW/PROJECTION, core/reproject.h) lies below plane_y are dropped: the planar
// reflection's clip at the water. Game-image meters (pick, census, water, shadows) skip these draws. Viewport and
// transforms come back as for begin_offscreen. read_mirror: the last image (B8G8R8A8 rows). Render thread.
// sky (F5.5ib3d): the client draws its sky alone; nothing is clipped and the image fits water at any height.
bool begin_mirror(float frac, int lw, int lh, float plane_y, bool sky = false);
void end_mirror();
bool read_mirror(std::vector<uint32_t>* px, int* w, int* h);
OffscreenStats mirror_stats();
// Mirror census (F5.7h): while on, mirror-pass draws are grouped by the client's call sites, FVF, textures, blend;
// mirror_census_log(passes) logs the groups per pass, costliest first ("mirror_census:" lines). Render thread.
void set_mirror_census(bool on);
// begin: the client starts drawing the mirror scene; end: it finished (time after the last draw).
void mirror_census_pass(bool begin);
void mirror_census_log(uint64_t passes);
// Mirror draw probe (F5.7h2a, `mirror_gpu` meter): during the mirror pass every pre-transformed draw is given to fn
// before it is drawn, with the transform and viewport the client set and the surfaces bound on stages 0-1 (the
// client's IDirectDrawSurface7 pointers). Render thread. nullptr = off. Two slots (0: mirror_gpu, 1: mirror_props),
// called in slot order. F5.7h2b1: indexed draws are given too (idx != nullptr), with the states a prop draw needs.
enum ProbeState { kPsCull, kPsBlend, kPsSrcBlend, kPsDestBlend, kPsAlphaTest, kPsAlphaRef, kPsZWrite, kPsZEnable,
                  kProbeStates };
struct DrawProbe {
  uint32_t type, fvf, count;  // D3DPRIMITIVETYPE, FVF, vertices
  const uint8_t* v;           // the client's vertices
  float view[16], proj[16];   // row order
  float vp[4];                // device viewport x, y, w, h
  const void* tex[2];
  const uint16_t* idx;        // indexed draw: the client's indices, else nullptr
  uint32_t nidx;
  uint32_t rs[kProbeStates];  // D3D7 render states, ProbeState order
  const uint32_t* rs_all;     // F5.7h2b3: all 256 render states and stages 0-1's 32 texture stage states (valid
  const uint32_t* tss_all;    // during the call only)
};
void set_draw_probe(void (*fn)(const DrawProbe&), int slot = 0);
// Mirror side images (F5.7h2a2, `mirror_gpu` meter). Only inside a draw probe call: draws v with the client's
// current state into side image 1 or 2 (the mirror's size, own Z, cleared at their first use in a pass) instead of
// the mirror image; fvf XYZRHW as the client's, or XYZ world positions through the client's VIEW/PROJECTION with
// WORLD identity (the mirror clip at the water applies to both). read_mirror_side: the last pass's side image.
bool probe_redraw(int side, uint32_t type, uint32_t fvf, const void* v, uint32_t count);
bool read_mirror_side(int side, std::vector<uint32_t>* px, int* w, int* h);
// GPU mirror world (F5.7h2a2b): during the mirror pass, draws XYZ world positions with the client's current state
// (textures, render states, VIEW/PROJECTION, WORLD identity) into the mirror image, in place of the client's own
// pre-transformed draw. dev = the client's IDirect3DDevice7 (must be the newest device); false outside the pass.
bool draw_world(const void* dev, uint32_t type, uint32_t fvf, const void* v, uint32_t count);
// GPU cost meter (F5.5): logs and clears the "gpu_cost:" frame / sun pass GPU times gathered so far.
void gpu_cost_log(const char* why);
// GPU ms of the latest frame read back (3 frames old; 0 = none yet).
float gpu_frame_ms();
// GPU time by pass (F5.5ib4): a timestamp at every change of pass. kGpuOut = MSAA resolve + copy to the window;
// kGpuIdle = from there to the first pass of the next frame, where the GPU waits for commands or for the display.
enum GpuPass {
  kGpuSun, kGpuStatic, kGpuFar, kGpuLamps, kGpuMirror, kGpuScene, kGpuWater, kGpuUi, kGpuOut, kGpuIdle, kGpuPasses
};
void gpu_pass(GpuPass kind);  // the commands from here on belong to this pass (render thread)
void gpu_pass_ms(float out[kGpuPasses]);  // the latest frame read back
// cpu_cost meter (F5.5): milliseconds spent in the device draw path so far (render thread); parts (optional):
// share scan, prepare (state + shader), submit (upload + draw call).
double draw_cpu_ms(double parts[3] = nullptr);
// prepare by stage so far (ms): states + targets, shadow/camera, vertex constants, pixel constants, pixel binds.
void prepare_cpu_ms(double out[5]);
// Draw-merge meter (F5.6h): game-image 3D triangle draws; same = nothing changed since the draw before; by / only =
// draws that changed this (alone): states, vertex constants, shadow data, pixel constants, textures, shader or
// sampler, target or viewport or layout.
struct MergeStats {
  uint64_t draws, verts, fans, same, by[7], only[7];
  uint64_t fast, batched, calls;  // state reused from the draw before; joined a batch; context draws the batches made
  // State reuse (F5.5ib5a): only textures bound; full preparations and why: draw not batchable, no state kept, other
  // states, other kind of texture, the rest (camera, FVF, shadow data).
  uint64_t tex_fast, prepared, not_small, no_reuse, dirty, tex_unlike, moved;
  uint64_t checked, wrong;  // set_draw_reuse(2)
  double refan_ms;                 // fixed triangles (set by PolyColors, F5.6g) so far
};
MergeStats merge_stats();
// Tile draw states (F5.6j2b2): the client's draws into sun/lamp tiles of an offscreen pass, so far: triangles, primitive
// type (index = D3DPRIMITIVETYPE), cull mode, Z func, alpha test (func, largest ref), blend, stage 0 texture with alpha.
struct TileStateStats {
  uint64_t draws, tris, prim[7], indexed, blend, zwrite_off, cull[4], zfunc[8], atest, afunc[8];
  uint32_t aref_max;
  uint64_t tex_none, tex_alpha, atest_alpha_tex, blend_alpha_tex, tex_stage1;
};
TileStateStats tile_state_stats();
// The far distance of the client's game-image camera (1 / PROJECTION _34 it last set outside offscreen passes); 0 none.
float game_far();
// Draw batch (F5.6h, [Debug] DrawBatch, default on): small 3D triangle draws with the same state go out as one draw.
void set_draw_batch(bool on);
// State reuse across texture and toggled state changes (F5.5ib5a, [Debug] DrawReuse, default 1): a small 3D draw whose
// states are those of the last full state preparation, whatever was set in between, only binds its textures.
// 0 = only when nothing was set; 2 = check: every such draw is prepared in full and what changed is compared.
void set_draw_reuse(int mode);
// Lamp vertex table by address page (F5.5ib5a, [Debug] LampPages, default on); before set_lamps().
void set_lamp_pages(bool on);
// API lock without a critical section (F5.5ib5a, [Debug] FastLock, default on); before the first create() only.
void set_fast_lock(bool on);
// Timers of the parts of the draw path (draw_cpu_ms parts, prepare_cpu_ms, fixed triangles): off = 0 (D553).
void set_fine_timers(bool on);
// Shadow bindings, constants and the reprojection camera kept across draws (default on; [Debug] BindCache=0 = old
// per-draw rebind, F5.5 FPS).
void set_bind_cache(bool on);
// 3D reaches every border of a scaled or multisampled game image (F3.5b; default on; [Debug] EdgeFill=0 = old
// half-pixel offset with a strip of clear color at the top and left, for comparisons).
void set_edge_fill(bool on);
// Hidden-work meter (F5.5d, [Debug] HiddenEvery=N, 0 off): every Nth frame each game-view Z-tested 3D draw is drawn
// again at the frame's end against the final depth in an occlusion query; "hidden_work:" lines.
void set_hidden_every(int frames);
// The same test asked for frame by frame, each draw reported with the thing it belongs to (F5.5ib6): set_hidden_frame
// before the frame's first draw, set_hidden_item before a thing's draws (kept until the next one). The water mirror's draws
// are tested too, on the mirror's own depth.
using HiddenSink = void (*)(const void* item, uint32_t tag, uint64_t samples, uint32_t tris);
void set_hidden_sink(HiddenSink fn);
void set_hidden_frame(bool on);
void set_hidden_item(const void* item, uint32_t tag);
// An IDirectDrawSurface7 texture of ours has texels the alpha test drops (F5.5ib7); true when it is not a live one.
bool texture_holes(void* tex);
// World-normal triangle -> polygon answers kept across frames (F5.5d, [Debug] PolyCache, default on).
void set_poly_cache(bool on);
// World-sun smooth normals in a geometry shader (F5.5d, [Debug] WorldNormalGpu, default on; 0 = CPU path).
void set_world_normal_gpu(bool on);
// Input-assembler cache (F5.5b, [Debug] IaCache): vertex ring / index buffer / topology set only when they change.
void set_ia_cache(bool on);
// track_state shortcut (F5.5b, [Debug] TrackSkip): no hash when no state changed since the last draw.
void set_track_skip(bool on);
// cpu_cost meter (F5.5): milliseconds in Present plus the frame-latency wait so far.
double present_cpu_ms();

// Sun map (F5.3b1, D156-D158): two depth layers from one light camera. The character layer is the Z of the
// offscreen pass (whatever the client draws in it); the world layer is a triangle list given once per world
// (set_sun_world, world space, xyz per vertex; empty clears it) and drawn by draw_sun_world after a pass with that
// pass's camera: clip = p * VIEW * PROJ onto the pass's logical square scaled to the offscreen size, depth less, no culling;
// pixels with world y above cut_y are dropped (ceilings and roofs over the casters). sun_pass: the camera the
// client set during the last pass and what its pre-transformed (XYZRHW) vertices give rebuilt into world space
// with it (core/reproject: highest y, and how far each vertex z is from PROJ's). read_sun_depths: both layers,
// rows of size floats in [0, 1] (1 = nothing). Render thread; false before a device or a pass.
struct SunPass {
  bool camera;                     // a draw was made during the last pass (matrices below are valid)
  float view[16], proj[16];        // row order (_11, _12, ...)
  float vp[4];                     // camera square x, y, w, h: 0, 0, logical, logical (the pass)
  float dev_vp[4];                 // the device viewport the client left set (not used: its transform maps the rect)
  uint64_t rhw_vertices, rebuilt;  // pre-transformed vertices seen / rebuilt (perspective PROJ)
  float top_y;                     // highest world y of the rebuilt vertices
  float z_err;                     // largest |vertex z - PROJ z at the rebuilt point|
};
void set_sun_world(const float* xyz, size_t vertices);
// World sun normals (F5.6b2e, D249, core/world_normals.h): the world's receiver polygons (convex; xyz per vertex,
// vertex count, tag = model index and polygon flags per polygon), given once per world load; 0 polygons clears them.
// Corner normals and the lookup grid are built at the first receiver draw that needs them.
void set_world_polys(const float* xyz, const uint16_t* counts, const uint32_t* tags, const uint32_t* flags,
                     size_t polys);
SunPass sun_pass();
bool draw_sun_world(float cut_y, uint64_t* triangles);
// Shadow tiles (F5.3b4, D169): during a pass, set_sun_tile(i, rect) before the client's draws of tile i (rect x, y,
// w, h in logical pixels of the square); its draws until the next call belong to it (camera, vertices). No call
// in a pass = one tile covering the whole square (F5.3b1). draw_sun_tiles: the world layer of every tile with its
// own camera, cut at that tile's highest rebuilt vertex + cut_margin (D156). sun_tile: what tile i saw (spill =
// vertices outside its rect by more than one logical pixel: a character larger than its tile).
constexpr int kSunTiles = 16;
struct SunTile {
  bool camera;              // a draw was made for this tile in the last pass
  float view[16], proj[16];  // row order
  float rect[4];            // x, y, w, h logical
  uint64_t vertices, spill;
  float top_y;              // highest world y of its rebuilt vertices
};
void set_sun_tile(int index, const float rect[4]);
int sun_tiles();
SunTile sun_tile(int index);
bool draw_sun_tiles(float cut_margin, uint64_t* triangles);
bool read_sun_depths(std::vector<float>* chars, std::vector<float>* world, int* size);

// Lamp shadows (F5.6j2a, D493, D497, D498, D500; device_hlsl.h lamp_cut): after a pass whose tiles were drawn by the
// client from map lamps (begin_offscreen, set_sun_tile per tile, camera at the lamp, end_offscreen),
// keep_lamp_tiles draws each tile's world layer uncut with its camera, copies both layers into the lamp shadow map
// and keeps every tile's camera with info[i] (tile i's lamp: world position, radius, its baked share color at the lamp
// in lightmap units 0..1, lamp index; tiles of one lamp must be next to each other). World receivers then lose the
// shadowed share of each lamp. The sun map of that pass is not usable (the client's sun pass draws it next).
// drop_lamp_tiles: none (no casters, world load, switch off). Render thread.
struct LampTile {
  float pos[3], radius, color[3];
  int lamp;  // >= 0: the cube slot of the same lamp (kLampCubes); < 0: tiles of one lamp share one negative value
  bool roofed = false;  // a lamp under a roof: LampShadowParams::roof_*
};
struct LampShadowParams {
  float strength = 1.0f;     // x the share taken away ([Render] LampShadowStrength / 100)
  float bias = 2.0f;         // units, plus 1.5 texels at the receiver's distance
  float world_bias = 8.0f;   // units: the receiver is in the lamp's view when the world layer is not nearer by more
  float near_prop = 96.0f;   // units behind a prop where a wall before the prop does not cut its shadow (0: always cuts);
                             // the client leaves out props the lamp does not see at all
  // Lamps under a roof (F5.6j2e2, D586): the share x roof_gain, down to the map's ambient x roof_floor, but never less
  // than roof_least of the light is left (1, 1 = the exact share only).
  float roof_gain = 1.0f, roof_floor = 1.0f, roof_least = 0.35f;
  bool plane = true;         // the world compare follows the receiver's plane (F5.6j2e1: a grazing floor hid itself in stripes)
};
bool keep_lamp_tiles(const LampTile* info, int n, uint64_t* triangles);
// GPU tiles (F5.6j2b2, D510-D513): during an offscreen pass, after set_sun_tile(tile), skin_tile draws a skinned model
// into that tile ourselves instead of the client: depth only (the client's tile draws are), clip = (node[i] x v) x
// VIEW x PROJ with the given row-vector matrices; nodes: node_count world-space matrices (16 floats, row-major,
// column vectors); pieces: the model's pieces as the client drew them (source vertices of 0x20 bytes with one weight
// each, triangle lists of 0x20 bytes); buffers are made per piece at first use and kept. shift: logical pixels
// right/down (the client's draws get 0.5, the D3D7 half-pixel rule); cull 0 none, 1 back, 2 front. The tile then
// holds this camera and counts the vertices as if the client had drawn; top: also its highest world y (SunTile top_y,
// the cut of draw_sun_tiles; F5.5ib1). False (nothing drawn) when a piece cannot be
// drawn this way (more than one weight, node past the palette) or the pipeline failed. drop_skin_geometry: free the
// buffers (world change). Render thread.
constexpr int kSkinNodes = 128;
struct SkinPiece {
  const void* piece;
  const uint8_t* src;
  const uint8_t* tris;
  uint32_t verts, ntris;
};
bool skin_tile(int tile, const float view[16], const float proj[16], const float* nodes, uint32_t node_count,
               const SkinPiece* pieces, int n, float shift, int cull, bool top = false);
void drop_skin_geometry();
struct SkinTileStats {
  uint64_t tiles, draws, tris, pieces_made, pieces_bad, refused, drops, bytes;
};
SkinTileStats skin_tile_stats();
// Mirror props drawn by us (F5.7h2b2a, D538, D541-D543; docs/research/water_gpu.md): during the mirror pass, one
// model piece drawn from buffers kept on the GPU (made per piece at first use, kept until drop_skin_geometry: per
// triangle corner the model-space vector of its single weight, its node, the corner's u/v, its source vertex) into
// side image `side` (1, 2; 0 = the mirror image) by the client's world-space draw path (its pixel shader, filters,
// fog, mirror clip), WORLD identity, with this draw's texture (stage 0, stage 1 none) and render states in place of
// the client's (ProbeState order; cull as D3D7: the engine drops back faces in software, so a GPU cull is given).
// Vertex = node[n] x v, colors[2 src] = diffuse, colors[2 src + 1] = specular RGB (its alpha replaced by spec_alpha's
// bits 24-31), u/v + uv_add. False: outside the pass, a piece that cannot be drawn so, or the pipeline failed.
struct SkinDraw {
  const float* nodes = nullptr;  // world nodes, 16 floats each (row-major, column vectors)
  uint32_t node_count = 0;
  const SkinPiece* piece = nullptr;
  const uint32_t* colors = nullptr;  // 2 per source vertex (piece->verts)
  uint32_t spec_alpha = 0;
  float uv_add[2] = {};
  const void* tex = nullptr;  // the client's IDirectDrawSurface7 (must be alive)
  uint32_t rs[kProbeStates] = {};
  // F5.7h2b2b: map lamps per pixel: index of this frame's lamp set (lamp_add_set) for every vertex, < 0 none; the
  // side vertex is the source vertex's model-space position (+8) and normal (+0x14), weight 1.
  int lamp_set = -1;
  // F5.7h2b3: when set, every render state (256) and stage 0-1 texture stage state (2 x 32) as the client had them
  // at the kept draw, in place of the client's current ones (rs above still gives the cull).
  const uint32_t* rs_all = nullptr;
  const uint32_t* tss_all = nullptr;
};
bool skin_side(int side, const SkinDraw& d);
// True while tex is a live surface of the newest DirectDraw (F5.7h2b3: check before drawing a kept texture).
bool texture_alive(const void* tex);
struct SkinMirrorStats {
  uint64_t draws, tris, pieces_made, pieces_bad, refused;
};
SkinMirrorStats skin_mirror_stats();
// Game-image probe (F5.7h2b2a, `mirror_props` meter): every pre-transformed 3D draw of the game image (not offscreen,
// not 2D) is given to fn before it is drawn, as the mirror probe's (DrawProbe). nullptr = off. Render thread.
void set_main_probe(void (*fn)(const DrawProbe&));
void drop_lamp_tiles();
int lamp_tiles();
// Lamp cubes (D503): props and the world around a lamp in 6 faces, cached. After a pass whose tiles 6 k + f (k 0..1,
// faces +x -x +y -y +z -z) were drawn from cubes[k]'s lamp (radius 0 = no cube k), keep_lamp_cubes draws their world
// layer uncut, copies both layers into slice `slice` of the cube layers (kLampSlices, two cubes each) and keeps the
// faces' cameras: cube 2 slice + k. drop_lamp_cubes: all slots empty (world load, switch off).
constexpr int kLampSlices = 4, kLampCubes = 2 * kLampSlices;
struct LampCube {
  float pos[3], radius, color[3];
  bool roofed = false;  // as LampTile
};
bool keep_lamp_cubes(int slice, const LampCube cubes[2], uint64_t* triangles);
void drop_lamp_cubes();
void drop_lamp_cube(int cube);  // one slot empty (its lamp reaches no prop any more)
int lamp_cubes();
void set_lamp_shadow_params(const LampShadowParams& p);

// Static layer (F5.5, D203): casters that do not move (props) drawn into a cached light map of kStaticCascades
// cascades (kStaticSize squares, orthographic, shared light direction), redrawn only when the client asks. Between
// begin_static_layer and end_static_layer the client's pre-transformed draws are rebuilt in world space with the
// camera it set (rect: its camera rect, logical pixels of [0, logical)) and drawn with vp (world -> clip, row
// vectors: x, y in [-1, 1] over the cascade, z in [0, 1] over depth_range world units) into the cascade's prop
// layer, both faces, alpha test kept; the client's clears are ignored (the layer is cleared at begin). end draws the
// world triangles (set_sun_world, roofs included) with the same vp into the cascade's world layer and makes the
// cascade usable. Receivers use the finest cascade that covers them (0, then 1, then 2). drop_static_layer: none
// usable (world load, switch off). Render thread.
// Far characters (F5.6e, D280): the shaders read a combined layer per cascade = the prop layer plus the characters
// without a tile; it has two copies, front (read) and back (being built over several frames, D281). end_static_layer
// copies the props into both; between begin_far_layer and end_far_layer (cascade usable) the client's draws are
// rebuilt as above with the cascade's own vp and drawn into a combined layer. mode: kFarFront = the props copied into
// the front again, then drawn there (at once); kFarBackNew = the same into the back; kFarBackMore = more draws into
// the back. swap_far_layers: the back becomes the front. rect: the client's camera rect.
constexpr int kStaticCascades = 3;
constexpr int kStaticSize = 2048;
bool begin_static_layer(int cascade, const float vp[16], float depth_range, int logical, const float rect[4]);
bool end_static_layer();
enum FarMode { kFarFront = 0, kFarBackNew = 1, kFarBackMore = 2 };
bool begin_far_layer(int cascade, const float rect[4], int mode);
bool end_far_layer();
void swap_far_layers();
void drop_static_layer();
struct StaticStats {
  uint64_t passes, draws, vertices, clears_ignored;
  // Pre-transformed vertices rebuilt on the CPU too (same rule as the shader): inside the cascade (x, y in [-1, 1],
  // z in [0, 1]), outside across, outside in depth, not rebuilt (no rhw or camera); sample: last rebuilt world point.
  uint64_t v_inside, v_out_xy, v_out_z, v_bad;
  float sample_world[3], sample_clip[3];
  float z_err;            // largest |vertex z - PROJ z at the rebuilt point| (the rebuild matches the client's own)
  float draw_min_y[8];    // lowest rebuilt world y of the first 8 draws of the last pass
  uint32_t draw_verts[8];
  uint64_t d_blend, d_zwrite_off, d_z_off, d_atest;  // draws with alpha blend on, Z write off, Z off, alpha test on
  uint32_t fades, fades_cut;  // F5.5e: cross-fades started; of them, started while another fade was running
  bool valid[kStaticCascades];
};
StaticStats static_stats();
// Layers of one cascade as depths in [0, 1] (1 = nothing), kStaticSize rows (debug images); props = the front
// combined layer (props and far characters, F5.6e), props_only = the prop layer alone (any may be null).
bool read_static_depths(int cascade, std::vector<float>* props, std::vector<float>* world,
                        std::vector<float>* props_only = nullptr);
// Redraw cross-fade (F5.5e, D295): on (default) a redrawn cascade 1 or 2 is read with a copy of its old layer for
// 2 s (core/sun_rule.h static_old_weight); off = switch at once ([Debug] StaticFade=0, A/B only).
void set_static_fade(bool on);
// Baked-sun maps (F5.5f, D300): on (default) a shadow brings the baked light down to the map's lightmap floor (its
// baked shade tone) and is not cut where the world blocks the sun; off = fixed strength with the cut (A/B).
void set_baked_floor(bool on);

// Character shadows on the world (F5.3b2, D161-D164): the lightmap pass (soft textures, opaque, Z written) of the
// game image is darkened where the sun map's character layer lies between the pixel and the light and the world
// layer does not (core/sun_rule.h caster_shadow; tent grid of bilinear comparisons). Uses the map of the last
// draw_sun_world that succeeded (one frame old: the sun pass runs after the game's scene); sun_shadow_drop() until
// the next one. Any thread.
struct ShadowParams {
  bool on = false;
  float strength = 0.6f;      // darkening of the lightmap light in full shadow (0..1)
  float step_texels = 1.5f;   // spacing of the 4x4 comparison grid in map texels (softness)
  float bias = 1.5f;          // world units: a caster/occluder must be this much nearer the light
  float normal_offset = 2.5f; // world units the receiver is moved along its normal before the lookup
  float light[3] = {0, 1, 0}; // unit vector toward the light
  // Shadow-only view (debug, F5.3b2): lightmap-pass pixels show the shadow alone on white (gray = shadow, blue = a
  // caster in the map but a world surface nearer the light there, pink = outside the map, yellow = facing away
  // from the sun, light gray = no map); the world's color multiply pass is left out (white).
  bool view = false;
  // World shadows on characters (F5.3c2, D183-D184): an uncut world layer is drawn with each map, and draws whose
  // vertex specular RGB is not 0 (the client puts the sun's share of each model vertex there) get their diffuse
  // lowered by that share where the uncut layer blocks the sun.
  bool chars = false;
  // Characters shade characters (F5.5, D185, D202): with chars on, the character layer blocks the sun on character
  // pixels too (self-shadow included).
  bool char_casters = true;
  // Models in shade at least as dark as the ground (F5.5 session 2026-12-09): the engine's sun share is small (its
  // model ambient already holds the sun: tree 8%, stone bench 14% of the lit color), so the share alone barely darkens;
  // with this on a model pixel in shade also gets the ground's factor (1 - strength), the darker of the two.
  bool model_ground = true;
  // Floor shadow fade on faces lit at a grazing angle: a *= saturate(ndl * ndl_fade); 0 = no fade. 4 (before F5.6b1)
  // faded every face under ~14 deg per flat triangle: at a low sun the terrain showed one shade per triangle.
  float ndl_fade = 0.0f;
  int cut = 0;  // [Debug] ShadowCut cost bits (F5.5 FPS): 1 models unshaded, 2 floors without tiles, 4 floors without props;
  // 8 = roofed casters cast no sun shadow (F5.6j1, D496, [Render] IndoorSunShadows=0)
  // Static layer on receivers (F5.5, D203): floors, characters (and props) also test the static prop layer.
  bool props = true;
};
void set_shadow_params(const ShadowParams& p);
// Per-pixel sun on world surfaces (F5.6b2, D230, D239, D241, D242; core/sun_rule.h world_pixel): on clock-sun maps
// (game/sun_clock) every receiver gets baked light x ambient + sun x N.L x visibility by day; world surfaces nearer
// the sun (static world layer) and faces turned away are shade; at night the F5.6b1 multiply. Set before each scene.
struct WorldSun {
  bool on = false;
  bool none = false;            // with on false: the map has no sun at all (indoors): its water shines by the lamps (water_lamp)
  float toward[3] = {0, 1, 0};  // unit vector toward the sun
  float rgb[3] = {};            // sun color 0..1 (already x the day weight)
  float ambient = 1.0f;         // baked light scale (core::sun_rule::day_ambient)
  float day = 0.0f;             // day weight 0..1
  // Smooth vertex normals (D244, D249, core/world_normals.h): built from the world's polygons (set_world_polys),
  // corners within tol world units welded, faces within crease_deg smoothed; off = flat normal per triangle.
  bool smooth = true;
  float tol = 1.0f;
  float crease_deg = 60.0f;
  // Meter (F5.6b2e): every world position (2-unit cells) of each polygon keeps the first normal it was given; later ones that differ
  // are counted, whatever the view (the normals must not depend on the camera).
  bool check = false;
};
void set_world_sun(const WorldSun& s);
void sun_shadow_drop();
struct ShadowStats {
  uint64_t receiver_draws;  // lightmap-pass draws seen with shadows on
  uint64_t shadowed_draws;  // of those, drawn with a valid map (shadow shader active)
  uint64_t maps;            // maps made usable (draw_sun_world successes)
  uint64_t span_draws;      // of receiver_draws, those taken by set_receiver_span (no soft texture needed)
  uint64_t share_draws;     // game-image 3D draws whose vertex specular RGB is not 0 (counted with shadows on)
  uint64_t share_verts;     // vertices of those draws with a specular RGB not 0
  uint64_t ours_draws;      // of share_draws, those holding vertices the client shaded (add_share_bytes)
  uint64_t char_draws;      // of ours_draws, drawn with the character shader (map with the uncut layer)
};
ShadowStats shadow_stats();
// Receiver span (F5.3b5, D173): the client marks a stretch of its draws (render thread) whose opaque, Z-written,
// pre-transformed 3D draws are shadow receivers too, without a soft texture (surfaces drawn in one pass, color
// texture x vertex color, no lightmap). Same shader and strength as the lightmap pass.
void set_receiver_span(bool on);

// Fixed triangles for polygons lit per vertex (F5.6g, D349, core/poly_fan.h): the client fills the whole polygon it
// is about to clip and draw as a fan (corners in world units, colors 0x00rrggbb as it puts them in the vertices) and
// sets n = 0 after its draws. Fans whose colors are the corners' are cut along the polygon's own diagonals.
struct PolyColors {
  static constexpr int kMax = 128;
  int n = 0;
  float p[kMax][3];
  uint32_t c[kMax];
};
PolyColors& poly_colors();
struct FanStats {
  uint64_t same, cut, refused;  // polygons set: fans drawn as given (not clipped) / cut again / left alone (colors not the corners')
};
FanStats fan_stats();

// Distance fog per pixel (F5.6g, D348): the client's renderer computes its fog (distance from the eye, linear from
// start to end) at the corners of each world polygon only, so big polygons show the wrong amount inside and change
// tone as the camera moves. With a source set, world draws (receiver span, soft texture, color multiply pass, water)
// whose fog comes from the vertices use the same formula at each pixel. Read at every such draw: the vertex value
// stays in use while *fn != radial (other fog kinds) or end <= start. Pointers into the client's memory; null = off.
struct FogSource {
  const uint32_t* fn = nullptr;  // the client's current fog function
  uint32_t radial = 0;           // its value when the fog is the plain distance fog
  const float* start = nullptr;
  const float* end = nullptr;
};
void set_fog_source(const FogSource& s);
// Meter: every `frames` presents, per kind of draw, the vertices inside the screen whose fog from the client is within 2/255
// of the formula, and how far the others are. 0 = off.
void set_fog_check(uint32_t frames);
struct FogStats {
  uint64_t draws, verts, match;  // world draws with per-pixel fog; their unclipped vertices; those that match
};
FogStats fog_stats();

// Specular probe (F5.3c1, debug): counts the game image's 3D draws that carry a specular color and
// those whose vertex specular RGB is kSpecMarker (written by the client into model vertices), to prove the field
// reaches the draw unchanged. Render thread.
constexpr uint32_t kSpecMarker = 0x00ff00ff;
struct SpecProbeStats {
  uint64_t spec_draws;    // 3D draws with a specular field
  uint64_t xyz_draws;     // of those, untransformed (XYZ, device transform)
  uint64_t marked_draws;  // of those, with at least one vertex carrying the marker RGB
  uint64_t marked_verts;  // marker vertices
  uint64_t mixed_draws;   // marked draws where some vertices lack the marker
};
void set_spec_probe(bool on);
// Share sample (F5.3c2, debug): the next `lines` game-image draws whose vertex specular RGB is not 0 are logged
// ("render11 share draw:" lines: FVF, first specular and diffuse, texture, blend, call sites).
void set_share_log(int lines);
// Compiled shaders kept on disk (F5.5 session: ~10 s of compiles before the menu): entries are keyed by the whole
// source + entry + target + macros, so a changed shader compiles again; empty path = memory only (tests).
void set_shader_cache(const wchar_t* path);
// Rewrites the cache file with only the shaders asked for in this process (drops variants of older sources);
// returns the records kept, -1 without a path or on a write error.
int compact_shader_cache();
// Every shader the renderer can ask for (F6d): compiles those the cache file lacks, on several threads, and appends
// them. progress(ctx, done, total) comes from any thread, one call at a time; false stops after the running compiles.
// Returns how many shaders are still missing (0 = the next start compiles nothing). Needs no device.
using ShaderProgress = bool (*)(void* ctx, size_t done, size_t total);
int prepare_shaders(ShaderProgress progress, void* ctx);
// How many of them the cache file lacks now, and how many there are.
int missing_shaders(int* total = nullptr);
// Shaded vertices (F5.3c2): the client names the draw-vertex memory it wrote a sun share into (render thread); only
// draws whose vertices overlap these bytes use the character shader (other draws can carry a specular RGB of
// their own: lightmap pages, additive effects, sky; run f53c2_share). Cleared by the client once per frame.
void add_share_bytes(const void* p, size_t bytes);
void clear_share_bytes();
// Whether any of these bytes were named by add_share_bytes this frame (F5.6b2f: the screen clipper's output is
// named when its input was).
bool share_bytes_overlap(const void* p, size_t bytes);
SpecProbeStats spec_probe_stats();

// Map lamps per pixel on models (F5.6d2, D391-D393; core/lamp_light.h): the client lights each model piece's
// vertices with the base only and adds one light set (the lights the engine picked) per piece; every draw vertex it
// emits gets a side vertex (model-space position, normal, set) keyed by its address. A game-image draw holding side
// vertices is drawn from a copy carrying them (kFvfLamp) with the lamp pixel shader; the sets go to the GPU as they
// are appended. Render thread; lamp_new_frame once per frame (after the swap).
struct LampStats {
  uint64_t frames, sets, sets_full, puts, full, uploads, draws, verts, plain_verts;
  uint32_t max_sets, max_used;  // largest per frame: sets, side vertices stored
};
void set_lamps(bool on);
bool lamps_on();
int lamp_add_set(const core::lamp_light::Set& set);  // index, or -1 (off or table full)
bool lamp_set_of(int index, core::lamp_light::Set* out);  // a set of this frame's table (F5.7h2b2b); false: none
void lamp_put(const void* draw_vertex, const core::lamp_light::Side& side);
const core::lamp_light::Side* lamp_get(const void* draw_vertex);  // null: none, or the vertex bytes changed
void lamp_new_frame();
LampStats lamp_stats();
int lamp_probe(const void* draw_vertex, float xyzw[4]);  // meter: 0 not stored, 1 bytes changed, 2 found

// Party light (F5.6d3, D395-D397; core/party_light.h): a light at the camera eye (lowered by drop) added per pixel to
// the world's light: the lightmap pass (the pixel is the light), one-pass surfaces (texture x light; the draws the
// shadow receivers are taken from) and vertex-lit world polygons (opaque, Z written, vertex color, not a lamp copy),
// shadows on or off; falloff core::party_light::falloff, a share nshare of
// |n . l| from the pixel's world normal (screen derivatives). Models get it through their lamp sets (the client adds
// it there). Any thread; read by the render thread at each draw.
struct PartyLight {
  bool on = false;
  float radius = 0;           // world units
  float color[3] = {};        // added light at the eye, 0..1 (x strength)
  float atten = 0;            // falloff strength (as LampAtten)
  float drop = 0;             // world units below the eye
  float nshare = 0.5f;        // share of the facing term
};
void set_party_light(const PartyLight& pl);
PartyLight party_light();
struct PartyStats {
  uint64_t draws_light_pass, draws_one_pass, draws_vertex_lit;
};
PartyStats party_stats();

// Name of each unsupported method seen (first 32), for the meter and the tests.
int unsupported_names(const char** out, int max);

// Side panels (art beside a narrower image on a wide target): a texture tiled with mirroring over the logical
// columns [0, x0) and [x1, w) of the target, its u running away from the image edge on both sides (one texel per
// logical pixel), darkened from 1 at the image edge to edge_dark at the target edge (ramp t^1.2), then a soft
// shadow cast by the image (1 - shadow * exp(-2.2 (d / shadow_px)^2), d = distance past the rule), and a rule
// rule_px wide touching the image: the panel color multiplied by rule_rgb * 2.2, mixed in with rule_alpha.
struct SidePanels {
  std::vector<uint32_t> tex;  // B8G8R8A8 rows, tex_w x tex_h
  int tex_w = 0, tex_h = 0;
  int x0 = 0, x1 = 0;  // logical columns of the image kept
  float edge_dark = 0.72f;
  float shadow = 0.45f, shadow_px = 25.0f;
  uint32_t rule_rgb = 0x5d4d3a;  // 0xRRGGBB
  float rule_alpha = 1.0f, rule_px = 0.835f;
  // Fill art (B8G8R8A8, fill_w x fill_h), tiled across x0..x1 at one texture pixel per logical pixel by
  // draw_side_fill(); empty = none.
  std::vector<uint32_t> fill;
  int fill_w = 0, fill_h = 0;
};
// Sets (copies) the panels; tex empty = none. Any thread.
void set_side_panels(const SidePanels& p);
// Draws the panels into the target now (any thread; the client draws its own 2D on top afterwards). keep = false:
// the next present shows them and then clears the two side areas to black, so a frame that does not ask again
// (e.g. a movie) never shows them; keep = true: they stay in the target through every present until
// clear_side_panels() or a draw with keep = false (a screen that is presented several times without being
// redrawn). False when no panels or no target.
bool draw_side_panels(bool keep = false);
// Clears the side areas drawn last to black now (when any are drawn or kept).
void clear_side_panels();
// Draws the fill art over the image columns x0..x1 now, under the client's next 2D (the loot screen's background
// shows it through its transparent pixels, D366); not cleared by present. False when no fill art or no target.
bool draw_side_fill();

// Art of our own drawn into the target now, under the client's next 2D (the map screen, G2b1): up to kArtSlots images
// (B8G8R8A8, straight alpha), each drawn as any part of it (texels, may be fractional) over any logical rectangle,
// with the 2D filter (set_ui_filter; point = sharp pixels, D459).
constexpr int kArtSlots = 8;
struct ArtRect {
  float x, y, w, h;
};
// Copies the image into a slot; w or h 0 frees it. Any thread.
void set_art(int slot, const uint32_t* px, int w, int h);
// False when the slot is empty or there is no target. Any thread.
bool draw_art(int slot, const ArtRect& src, const ArtRect& dst);

// On-screen counter (FPS, frame time avg/p99/max, present mode, Options::overlay_extra); any thread.
void set_overlay(bool on);
bool overlay();

// How frames are presented, e.g. "flip-discard vsync latency 1 borderless" ("" before a swap chain).
const char* present_mode();

// The adapter and output in use, once a device exists ("" before).
const char* adapter_name();

// Pixel pick meter (F3.3b): from now until the next present, every draw that touches one of the n pixels
// (xy = x0, y0, x1, y1, ...; at most 4) is logged as "render11 pick:" with its primitive, vertices, states and
// the render-target pixel after the draw. Answers which draw makes (or misses) a given pixel. Any thread.
void pick(const int* xy, int n);

// Frame census (F5.0): every draw of the next frame is grouped by call sites (Options::draw_sites), primitive,
// FVF, Z, blend, alpha test, fog and the textures of stages 0/1 (format, size, creator); at present one
// "render11 census:" line per group in order of its first draw (draw index, count, vertices, screen z range).
// Answers which passes make a frame and in what order. Any thread.
void census();

// World grid debug view (F5.2, D105): pre-transformed Z-tested draws get a line every `spacing` world units,
// their world position rebuilt from x, y, rhw with the VIEW/PROJECTION the client set (core/reproject.h).
// 0 = off.
void set_world_grid(float spacing);

// Census points (F5.3b3, D179): at the end of each census frame (census()), fn gets one point per triangle of
// every Z-tested pre-transformed draw of that frame, 5 floats each: world x, y, z of the triangle's center (rebuilt
// from x, y, rhw with the draw's VIEW/PROJECTION/viewport, core/reproject.h) and its class: 0 = lightmap pass (a
// soft texture bound, opaque, Z written), 1 = color multiply pass (blend ZERO/SRCCOLOR), 2 = other opaque Z-written,
// 3 = any other; then the census group number (as in the "render11 census: g<n>" lines). Answers which world polygons the client draws. Render thread, under the layer lock. nullptr = off.
void set_census_points(void (*fn)(const float* xyzc, size_t n));

// Water reflection (F5.7b1, D303-D309; water.cpp, core/water_reflect.h): a game-image draw that is pre-transformed,
// Z-tested, blended and writes no Z is offered to the classifier (up to kWaterSamples triangle centers, world x, y, z
// rebuilt as for the census); it returns the reflection strength (0 = not water) and the water plane's world y. At
// the first water draw of a frame the image and its Z are copied; the water's pixels then mix in what the reflected
// ray meets in that copy (screen-space reflection, F5.5ib3d), else the scene's colors where the ray leaves the screen, else the sky image.
// See-through (F5.7b2a, D312, D317): the water crossed by the view, from the pixel's surface point to the bottom in
// the Z copy (core::water_reflect::path_through), sets the alpha: min(game alpha, 1 - see_through(path, clear, depth))
// (D319); no bottom (clear Z) = the game's alpha; eye under the plane = the game's alpha. Render thread. nullptr = off.
constexpr int kWaterSamples = 8;
struct WaterClass {
  float reflect = 0;  // reflection strength (0 = none)
  float clear = 0;    // see-through share at no water crossed (0 = the game's alpha)
  float depth = 0;    // water crossed (world units) from which it is opaque
  float plane_y = 0;  // water plane world y
  float lift = 0;        // under-water lift strength (F5.7b2c, 0 = none): dark bottoms seen through, lifted
  float lift_limit = 0;  // bottom luminance (0..1) from which nothing is lifted
  float bright = 1;      // gain on the water's own color (F5.7b2c; 1 = as the game draws it)
  bool hold = false;  // an opaque draw of it may be drawn late and see-through (set_water_hold)
  float wave = 0;         // wave slope strength (F5.7f1, 0 = flat)
  float wave_size = 400;  // base wave tile (world units)
  float wave_plain = 0;   // 0..1: the painted texture gives way to its own mean color (F5.7g, D447)
};
// Returns false: not water.
void set_water_classifier(bool (*fn)(const float* xyz, size_t n, WaterClass* out));
// Opaque water (F5.7b2b): the client draws some waters opaque with Z write before what lies under them (the bottom then
// fails the Z test). With ranges set (world y low, high of those waters), an opaque Z-written draw whose first vertex
// lies in one and that the classifier calls water with `hold` is kept, and drawn before the client's first translucent
// 3D draw, 2D draw, Z clear or EndScene: blended, no Z write, game alpha 1, see-through and reflection as any other
// water, shadows and light as the opaque draw had. No ranges = off.
void set_water_hold(const float* lo_hi, size_t ranges);
struct WaterParams {
  // Light of the waves (F5.7f1, F5.7g).
  float wave_shade = 0.35f;  // share of the slope-to-sun shading on the water's own color
  float wave_spec = 0.8f;    // sun highlight strength
  float wave_sharp = 180.0f; // highlight exponent
  float wave_tint = 0;        // crests lighter, troughs darker (share per height sigma)
  float wave_glow = 0;        // small crisp sky glints on the slopes that face the eye, from any direction
  float wave_ripple = 0;      // slope strength of the fine ripples
  float wave_cell = 0;        // light cell (world units): the waves carry no finer detail; 0 = per pixel
  bool wave_crisp = false;    // cells with sharp edges, like point-sampled texels; false = smooth
  float wave_sky = 0;         // 0..1: tilted slopes reflect more (Schlick power 5 -> 3)
  float lamp = 1.0f;    // lamps on the waves of a world without sun (water_lamp)
  float haze = 0;       // share of the world's distance fog the water gets too (the client draws it without, D454)
  float sheen = 0.35f;  // there too: wet sheen in the water's own color
  bool on = false;
  bool fresnel = true;   // false: the strength alone (tests)
  float f0 = 0.02f;      // reflection looking straight down (Schlick)
  bool depth_view = false;  // debug: water pixels show the water crossed (black 0 .. white = depth), opaque
  // Planar reflection (F5.7d2, D328-D337): `reflect` is the strength of the mirror image (begin_mirror) instead of
  // the SSR; a water draw reads it only when it was drawn this frame for its plane (+-8 units) at its viewport size
  // (core::water_reflect::mirror_fits), else the draw keeps the see-through alone.
  bool planar = false;
  bool sky = false;  // not planar: the client draws a mirror image of its sky (begin_mirror sky), used where the march finds nothing
  // Fogged bottom: in a frame whose world draws had distance fog, the bottom seen through the (unfogged) water has the
  // fog taken off (core::water_reflect unfog_bottom); false = as before.
  bool unfog = true;
  // Waves (F5.7f1, D370; core::water_wave): shading only, the water stays flat. Strength and size per water
  // (WaterClass wave, wave_size); these are shared.
  float shore = 0;           // shore fade (D380): water depth (world units) over which the water fades in; 0 = off
  bool wave_on = false;
  float wave_bend = 5.0f;    // logical pixels the mirror image moves at a full tilt
  // Volume and light from every side (F5.7g, D444, D445); all 0 and wave_style false = the F5.7f1 look.
  bool wave_style = false;    // slopes toward the sun brighten too, broad second sun lobe
  float wave_relief = 0;      // parallax relief (1 = the waves' own height)
  float wave_fade = 3000.0f; // world units at which the slope strength is halved
  float wave_speed = 40.0f;  // base layer speed (world units per second)
  // Rain drops (F5.7f2, D372; core::water_rain): rings on every water while set_rain reports rain; shading only, like
  // the waves (normal, reflection bend, highlight).
  bool rain_on = false;
  float rain_density = 0.5f;   // share of cells with a drop per life at the client's full rain rate
  float rain_cell = 96.0f;     // cell side (world units)
  float rain_life = 0.9f;      // drop life (seconds)
  float rain_width = 3.0f;     // crest half-width (world units)
  float rain_strength = 1.0f;  // peak tilt of a new ring
  bool merge = true;  // F5.5i: neighbour water draws with the same state and class go out as one draw and one query
};
void set_water_params(const WaterParams& p);
void set_water_mode(bool planar, bool sky);  // these two of the current parameters
// Lamps over the water (F5.7g, D451, D453): the client reports the map's point lights at each world start (world
// position, radius, color 0..1). In a world without sun (WorldSun::none) the waves carry their highlights: those of the
// kWaterLamps nearest lamps that no wall (set_sun_world) hides from the eye.
constexpr int kWaterLamps = 16, kWaterLampsMax = 2048;
void water_lamp(const float pos[3], float radius, const float rgb[3]);
void water_lamps_clear();  // a new world
size_t water_lamps();      // how many are kept
// Is there a wall (set_sun_world's triangles) between two world points? world_walls: 0 = no walls known, else a number
// that changes with each set (D457).
bool world_blocked(const float a[3], const float b[3]);
unsigned world_walls();

// Rain now (F5.7f2): the client reports its rain at each of its updates; the water draws rings while the last report is
// at most kRainStaleMs old. density 0..1 (core::water_rain::density_from_rate; 0 = not raining here), box = world
// x min, z min, x max, z max of the rain volume, view_dist = distance from the eye at which the rings are gone.
constexpr double kRainStaleMs = 500.0;
struct RainState {
  float density = 0;
  float box[4] = {};
  float view_dist = 0;
};
void set_rain(const RainState& r);
struct WaterStats {
  uint64_t candidates;  // draws offered to the classifier
  uint64_t water;       // of them water (water shader drawn)
  uint64_t clear;       // of them see-through (clear > 0)
  uint64_t no_camera;   // water but no usable camera / copy: drawn as the game does
  uint64_t captures;    // frame copies made
  uint64_t frames;      // presents
  double classify_ms;   // CPU time of the classifier calls (centers + callback)
  double capture_ms;    // CPU time of the copy calls (GPU work not included)
  float plane_y;        // water plane world y with the most water triangles in frame plane_frame (F5.7d2 mirror)
  uint64_t plane_frame; // the last finished frame with water draws
  uint64_t planar;      // water draws mixed with the mirror image (F5.7d2)
  uint64_t held;        // opaque water draws kept and drawn late (F5.7b2b)
  uint64_t no_mirror;   // planar on and reflect > 0, but no fitting mirror image: see-through alone
  float miss_plane;     // plane of the last no-mirror water draw (F5.7e)
  uint64_t unfog;       // water draws with the fogged bottom unfogged (this frame's world draws had fog)
  uint64_t waves;       // water draws with waves (F5.7f1)
  uint64_t rain;        // water draws with rain drops (F5.7f2)
  uint64_t plain;       // water draws with the texture replaced by its mean color (F5.7g)
  bool vis_known;       // vis_px is a fresh count (F5.5g; counted while planar is on)
  double vis_px;        // water pixels (logical) that passed the Z test in the newest counted frame
  uint64_t vis_counted; // frames whose visible-water count was read (F5.5h meter)
  uint64_t vis_partial; // frames dropped: more water draws than occlusion queries
  uint64_t vis_max_q;   // most queries (single water draws or merged runs) in one frame
  uint64_t merged;      // water draws sent with the water draw before them (F5.5i)
};
WaterStats water_stats();
// The water planes of the last finished frame with water draws (y, triangles; planes within
// core::water_reflect::kPlaneMerge merged), at most max; returns the count (F5.7d2 mirror plane choice, D342).
int water_planes(float* y, unsigned long long* tris, int max);

}  // namespace ddraw11
