#pragma once

#include <windows.h>
#include <d3d.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>

#include "core/world_normals.h"
#include <string>
#include <unordered_map>
#include <vector>

#include "core/frame_window.h"
#include "ddraw11/ddraw11.h"
#include "ddraw11/format.h"

namespace ddraw11 {

using Microsoft::WRL::ComPtr;

// Bumped by every ddraw11.h setter the draw state depends on (F5.6h): a draw may reuse the state of the draw before
// only while it stands still.
inline std::atomic<uint32_t> g_param_serial{1};
inline void params_changed() { g_param_serial.fetch_add(1, std::memory_order_relaxed); }

// One compile() request; the lists below name every shader of their file (F6d, prepare_shaders): a new shader or macro
// set goes in there too, or the tests that compare them with the shaders really asked for fail.
struct ShaderReq {
  std::string src;
  const char* entry;
  const char* target;
  std::vector<D3D_SHADER_MACRO> macros;  // without the null end
};
void list_gpu_shaders(std::vector<ShaderReq>* out);
void list_device_shaders(std::vector<ShaderReq>* out);
void list_skin_shaders(std::vector<ShaderReq>* out);
void list_sun_shaders(std::vector<ShaderReq>* out);
void list_water_shaders(std::vector<ShaderReq>* out);

// The D3D11 side: device, the back-buffer render target, readback/writeback of its rectangles, the output
// window and swap chain, and the dynamic buffers the draws stream through.
class Gpu {
 public:
  explicit Gpu(const Options& o) : opt_(o) {}

  // Draw batch (F5.6h): small triangle draws wait here while the context state they need stays bound and go out as one
  // indexed draw, in order. Every use of the context (Ctx below) sends them first, so nothing can overtake them or
  // change what they read: clears, uploads, binds, copies, queries, present.
  class Ctx {
   public:
    explicit Ctx(Gpu* g) : g_(g) {}
    ID3D11DeviceContext1* operator->() { return Get(); }
    ID3D11DeviceContext1* Get() {
      g_->flush_batch();
      return p_.Get();
    }
    explicit operator bool() const { return p_ != nullptr; }
    ComPtr<ID3D11DeviceContext1>& ptr() { return p_; }

   private:
    Gpu* g_;
    ComPtr<ID3D11DeviceContext1> p_;
  };
  // Adds a fan (idx null, fan true), a list (idx null) or an indexed list for owner, whose state is bound.
  static constexpr UINT kBatchVerts = 64;  // larger draws go out alone
  // vis: the batch's pixels are counted as visible water (water_vis_begin), one query for the whole batch.
  void batch_add(const void* owner, const uint8_t* v, UINT count, UINT stride, bool fan, const uint16_t* idx, UINT nidx,
                 bool vis = false);
  void flush_batch() {
    if (batch_.draws) send_batch();
  }
  static uint64_t batch_calls_total();  // context draws the batches made, every device
  ~Gpu();
  bool init();

  ID3D11Device* dev() { return dev_.Get(); }
  ID3D11DeviceContext1* ctx() { return ctx_.Get(); }
  Ctx& ctx_ref() { return ctx_; }  // for code that may end up calling nothing (Device::prepare)
  // Bumped whenever Gpu changes pipeline bindings itself (present, fills): draw state caches rebind.
  uint32_t epoch() const { return epoch_; }
  // Shadow layer bindings (PS slots 2..6, Device::prepare keeps them bound across draws, F5.5 FPS): dropped before
  // any pass that writes a layer; the generation tells the device its cached binding is gone.
  void drop_shadow_srvs() {
    ID3D11ShaderResourceView* none[7] = {};
    if (ctx_) ctx_->PSSetShaderResources(2, 7, none), ctx_->PSSetShaderResources(12, 2, none);
    ++srv_gen_;
  }
  uint32_t srv_gen() const { return srv_gen_; }

  // The game image: one render target the back buffer maps to (B8G8R8A8, alpha kept at 1). w x h is the
  // client's (logical) size; the texture is that times the internal scale (Options::scale, F3.4a). Every
  // rectangle below is logical; draws scale through viewport() and phys().
  bool make_target(int w, int h);
  // Draws bind this view: the multisampled texture when MSAA is on (F3.5), else the target itself; the offscreen
  // target while one is on (below).
  ID3D11RenderTargetView* rtv() { return mir_on_ ? (mir_side_ ? side_rtv_[mir_side_ - 1].Get() : mir_rtv_.Get()) : off_on_ ? (static_c_ >= 0 ? nullptr : off_rtv_.Get()) : rtv_.Get(); }

  // Offscreen target (F5.3a3 sun view, ddraw11.h begin_offscreen): while on, draws and clears go to a size x size
  // single-sample B8G8R8A8 texture with its own Z (D24S8) instead of the game image; the logical square
  // [0, logical) maps onto it. The game image, its mirror and its Z are not touched.
  bool begin_offscreen(int size, int logical);
  void end_offscreen();
  bool offscreen() const { return off_on_; }
  ID3D11DepthStencilView* offscreen_dsv() {
    if (mir_on_) return mir_side_ ? side_dsv_[mir_side_ - 1].Get() : mir_dsv_.Get();
    return static_c_ >= 0 ? st_dsv_[st_far_ ? st_far_target_ : 0][static_c_].Get() : off_dsv_.Get();
  }
  // Static layer (F5.5, D203; ddraw11.h begin_static_layer, static_layer.cpp): during its pass offscreen() is true
  // too; static_pass() then gives the cascade, else -1. static_draw_vp/rect: the pass's world -> clip matrix and
  // the client's camera rect (logical pixels).
  bool begin_static(int cascade, const float vp[16], float depth_range, int logical, const float rect[4]);
  bool end_static();
  bool begin_far(int cascade, const float rect[4], int mode);  // F5.6e: far characters into a combined layer
  bool end_far();
  void swap_far();
  void drop_static();
  int static_pass() const { return off_on_ ? static_c_ : -1; }
  const float* static_draw_vp() const { return st_cur_vp_; }
  const float* static_draw_rect() const { return st_cur_rect_; }
  void note_static_draw(const D3DMATRIX& view, const D3DMATRIX& proj, DWORD fvf, const uint8_t* v, DWORD count,
                        UINT stride);
  void note_static_clear() { ++st_stats_.clears_ignored; }
  void note_static_state(bool blend, bool zwrite, bool z, bool atest) {
    st_stats_.d_blend += blend, st_stats_.d_zwrite_off += !zwrite, st_stats_.d_z_off += !z, st_stats_.d_atest += atest;
  }
  // Receivers: views of both layers (props, world; 2-slice arrays), each cascade's vp and depth range; dp: count of
  // usable cascades (0..2: cascade 0 usable alone only), range 0, range 1, 0. False when none is usable.
  // Redraw cross-fade (F5.5e, D295): srv[2..3] the old combined and world layers of the fading cascade (single
  // slices), ovp its old vp, ofd: x fading cascade (-1 none), y old weight (core/sun_rule.h static_old_weight), z old
  // depth range.
  bool static_map(ID3D11ShaderResourceView* srv[6], float vp[][16], float dp[4], float ovp[16], float ofd[4]);
  StaticStats static_stats() const;
  bool read_static_depths(int cascade, std::vector<float>* props, std::vector<float>* world,
                          std::vector<float>* props_only);
  bool read_offscreen(std::vector<uint32_t>* px, int* w, int* h);
  struct OffStats {
    uint64_t passes, draws, vertices, clears;
  };
  OffStats& off_stats() { return off_stats_; }
  // Mirror target (F5.7d1, ddraw11.h begin_mirror): while on, offscreen() is true too (no pick, census, water,
  // shadows), draws and clears go to a B8G8R8A8 image (frac x the game image's real size) with its own Z; the client's logical lw x lh screen
  // fills it; pre-transformed pixels whose rebuilt world y is below the plane are dropped.
  bool begin_mirror(float frac, int lw, int lh, float plane_y, bool sky);
  void end_mirror();
  bool mirror() const { return mir_on_; }
  float mirror_plane() const { return mir_sky_ ? -1e30f : mir_plane_; }  // sky alone: nothing is clipped
  bool mirror_sky() const { return mir_sky_; }
  bool read_mirror(std::vector<uint32_t>* px, int* w, int* h);
  OffStats& mirror_stats() { return mir_stats_; }
  // The mirror image for a water draw of this frame (F5.7d2): null unless drawn this frame (counters().presents)
  // for a plane and viewport that fit (core::water_reflect::mirror_fits); *w, *h = its size in texels.
  ID3D11ShaderResourceView* mirror_image(float water_plane, int vw, int vh, int* w, int* h) const;
  // Mirror side images (F5.7h2a2, `mirror_gpu` meter): inside a mirror pass, set_mirror_side(1 or 2) sends draws and
  // clears to side image 1 or 2 (the mirror's size, own Z, cleared to black alpha 0 + Z 1 at their first use in a
  // pass) instead of the mirror image; 0 = back to the mirror. False outside a pass or when a side cannot be made.
  bool set_mirror_side(int side);
  bool read_mirror_side(int side, std::vector<uint32_t>* px, int* w, int* h);
  // Sun map (F5.3b1, ddraw11.h set_sun_world): the offscreen Z above is the character layer; a second Z of the same
  // size holds the world layer, drawn by draw_sun_world with the camera of the last pass (note_sun_draw).
  static void set_sun_world(const float* xyz, size_t vertices);
  // World sun normals (ddraw11.h set_world_polys, F5.6b2e): kept for every device; world_normals builds them for
  // these tol / crease (again when they change) and gives the generation (changes at each new world). nullptr = none.
  static void set_world_polys(const float* xyz, const uint16_t* counts, const uint32_t* tags, const uint32_t* flags,
                              size_t polys);
  static const core::world_normals::World* world_normals(float tol, float crease_deg, uint32_t* gen, double* build_ms);
  static uint32_t world_normals_gen();  // the world_normals generation, without a build
  void note_sun_draw(const D3DMATRIX& view, const D3DMATRIX& proj, const D3DVIEWPORT7& vp, DWORD fvf,
                     const uint8_t* v, DWORD count, UINT stride);
  SunPass sun_pass() const { return sun_pass_; }
  bool draw_sun_world(float cut_y, uint64_t* triangles) { return draw_sun_layer(false, cut_y, triangles); }
  bool draw_sun_tiles(float margin, uint64_t* triangles) { return draw_sun_layer(true, margin, triangles); }
  // GPU tiles (F5.6j2b2, ddraw11.h skin_tile; skin_tile.cpp).
  bool skin_tile(int tile, const float view[16], const float proj[16], const float* nodes, uint32_t node_count,
                 const SkinPiece* pieces, int n, float shift, int cull, bool top);
  void drop_skin_geometry();
  SkinTileStats skin_tile_stats() const { return skin_stats_; }
  // Mirror props from GPU-kept buffers (F5.7h2b2a, ddraw11.h skin_side): after the device's prepare of the world-space
  // program, binds the SKIN vertex stage (vs, layout), the piece's buffers, palette and colors, and draws.
  bool skin_mirror(const SkinDraw& d, ID3D11VertexShader* vs, ID3D11InputLayout* layout);
  SkinMirrorStats skin_mirror_stats() const { return mskin_stats_; }
  // Lamp shadows (F5.6j2a, ddraw11.h keep_lamp_tiles).
  bool keep_lamp_tiles(const LampTile* info, int n, uint64_t* triangles);
  void drop_lamp_tiles();
  int lamp_tiles() const { return lamp_n_; }
  bool keep_lamp_cubes(int slice, const LampCube cubes[2], uint64_t* triangles);
  void drop_lamp_cubes();
  void drop_lamp_cube(int cube);
  int lamp_cubes() const;
  static LampShadowParams& lamp_params();
  void touch_lamps() { ++lamp_gen_; }  // view or lamp parameters changed: the lamp constants are uploaded again
  // The lamp map's views (t16 character tiles, t17 their world, t18 cube props, t19 cube world) and constants (b3,
  // counts 0 when none); generation for the device's cached binding.
  void lamp_bind(ID3D11ShaderResourceView* srv[4], ID3D11Buffer** cb);
  uint32_t lamp_gen() const { return lamp_gen_; }
  void set_sun_tile(int index, const float rect[4]);
  int sun_tiles() const { return tiles_n_; }
  SunTile sun_tile(int index) const { return index >= 0 && index < tiles_n_ ? tiles_[index] : SunTile{}; }
  bool read_sun_depths(std::vector<float>* chars, std::vector<float>* world, int* size);
  // Character shadows (F5.3b2, ddraw11.h set_shadow_params): the map of the last successful draw_sun_world. True
  // with the two layer views (character, world), the light's VIEW*PROJ (row vectors) and its depth constants
  // (k = p33/p34, a = p43/p34: view z = a / (z - k); map size; 1/p34) while usable. char_shift: texels the
  // character layer lies right/down of the world layer (the D3D7 half-pixel rule moved the client's draws by half a
  // logical pixel; the world layer is drawn by our own pipeline without it).
  // Tiles (F5.3b4): vp[i] and rect[i] (texels) for each usable tile; dp[2] = their count. srv[2]: the uncut world
  // layer (F5.3c2, D183; null unless ShadowParams::chars).
  bool shadow_map(ID3D11ShaderResourceView* srv[3], float vp[][16], float rect[][4], float dp[4], float* char_shift);
  void drop_shadow() { shadow_ready_ = false, ++sh_data_gen_; }
  // Changes whenever what shadow_map / static_map hand out may change (F5.5b: the device rebuilds its shadow constants
  // only then): passes, drops, a new sun world.
  uint64_t shadow_data_key() const;
  static ShadowParams& shadow_params();
  static WorldSun& world_sun();  // F5.6b2 (ddraw11.h set_world_sun)
  static ShadowStats& shadow_counters();
  // Water reflection (F5.7b1, water.cpp): once per presented frame, at the first water draw, the game image (resolved)
  // and the Z buffer behind dsv (sample 0, as R32 float raw screen z) are copied. srv[0] the color copy, srv[1] the Z
  // copy, both of the target's size. False when the copy cannot be made (then the water is drawn as the game does).
  bool water_capture(ID3D11DepthStencilView* dsv, ID3D11ShaderResourceView* srv[2]);
  static WaterParams& water_params();
  static WaterStats& water_counters();
  // Rain drops (F5.7f2, ddraw11.h set_rain): the last rain report when it is fresh and raining; false otherwise.
  static bool rain_now(RainState* out);
  static void set_walls(const float* xyz, size_t tris);  // what hides a lamp (set_sun_world's triangles)
  // At most n water lamps the eye sees, nearest first: position + radius, color; returns the count (ddraw11.h
  // water_lamp).
  static int lamps_near(const float eye[3], int n, float (*pos)[4], float (*rgb)[4]);
  // Mirror plane choice (F5.7d2, D337): each water draw adds its plane with its triangle count; water_stats() gives
  // the plane with the most triangles of the last finished frame as plane_y.
  // Visible water (F5.5g): occlusion queries around the water draws, read without waiting some frames later.
  // water_vis_begin returns a query to end with water_vis_end (null: none free, the frame then counts as unknown).
  static Gpu* newest();
  ID3D11Query* water_vis_begin();
  void water_vis_end(ID3D11Query* q) { if (q) ctx_->End(q); }
  bool water_visible(double* px);  // newest finished count; false = none fresh
  static void water_plane_note(float plane_y, uint64_t pixels, uint64_t frame);  // F5.7e: screen pixels
  // MSAA (D73): samples per pixel of the draw target (1 = off). Requests are applied at the next present
  // (apply_samples): the target is remade with its image kept, Z buffers are remade on their next use
  // (depth_view). Every read of the target (CPU, present, shots, pick) goes through the resolved copy.
  int samples() const { return samples_; }
  uint32_t samples_generation() const { return ms_gen_; }
  // The single-sample target with the latest draws resolved into it.
  ID3D11Texture2D* resolved();
  // Z view of z made for the current sample count (remade empty after a change). Null on failure.
  // (Pass the ComPtr itself: WRL's operator& releases it.)
  ID3D11DepthStencilView* depth_view(Fmt f, int w, int h, ComPtr<ID3D11DepthStencilView>& dsv, uint32_t& gen);
  int texture_width() const { return rt_w_; }  // the target texture (scaled)
  int texture_height() const { return rt_h_; }
  bool scaled() const { return rt_w_ != lw_ || rt_h_ != lh_; }
  float scale_x() const { return lw_ ? static_cast<float>(rt_w_) / lw_ : 1.0f; }
  float scale_y() const { return lh_ ? static_cast<float>(rt_h_) / lh_ : 1.0f; }
  // A logical rectangle as the render-target pixels whose centers it covers (the rasterizer's rule).
  D3D11_RECT phys(const D3D11_RECT& r) const;
  // A logical viewport as a render-target viewport.
  D3D11_VIEWPORT viewport(float x, float y, float w, float h, float zmin, float zmax) const;
  // Z buffer for the target: w x h logical, made at the scaled size.
  bool make_depth(Fmt f, int w, int h, ComPtr<ID3D11DepthStencilView>* out);
  // The whole target at its real size (read_target()).
  bool read_whole(std::vector<uint32_t>* px, int* w, int* h);

  // Back-buffer rectangle <-> CPU memory (B8G8R8A8 rows). write forces alpha to 0xff.
  // Scaled target: a read takes the pixel under each logical pixel's center; a write draws the logical
  // pixels as rectangles of target pixels. The mirror flush writes only the pixels the CPU changed since the
  // read (compared with a copy taken then), so the high-resolution image stays under CPU-drawn 2D.
  // CPU mirror of the render target (the memory of the surface that owns it, x8r8g8b8). Locks and 2D blits
  // work on the mirror; it is read back from the GPU (whole target, once) only after the GPU drew into the
  // target, and CPU changes are uploaded once, before the next GPU use. A menu that locks the screen
  // thousands of times per frame costs one readback instead of one GPU wait per lock (F3.2b).
  void set_mirror(uint8_t* mem, int pitch);
  bool is_mirror(const uint8_t* mem) const { return mem && mem == mirror_; }
  void cpu_read();                                          // mirror up to date for reading
  void cpu_wrote(const RECT& r);                            // mirror changed in r
  void put_rect(const RECT& r, const uint32_t* src, int src_pitch);  // write bgra pixels (mirror or GPU)
  // A whole-rect copy into the target (Blt/BltFast of a 2D surface): put_rect (to_mirror: the destination is
  // the mirrored surface) or write_rect; with a scaled target and the 2D filter on (set_filters), the pending
  // CPU changes are flushed and the rect is drawn bilinearly (clamped to its edges); the mirror and its
  // snapshot take the logical pixels so they are not drawn again.
  void blit_rect(const RECT& r, const uint32_t* src, int src_pitch, bool to_mirror);
  // A color-keyed and/or stretched copy into the target (the renderer's DirectDraw Blt outside the optimized 2D
  // span, F3.4d): src is sw x sh B8G8R8A8 with alpha 0 on key texels. With a scaled target and the 2D filter on,
  // drawn on the GPU with the 2D filter (alpha-weighted, key texels dropped) and the mirror/snapshot take the
  // nearest-sampled logical pixels; returns false otherwise (the caller keeps its CPU copy).
  bool blit_src(const RECT& r, const uint32_t* src, int sw, int sh, bool to_mirror);
  bool filtered_blits() const;  // blit_src would draw (scaled target, 2D filter on)
  void before_gpu_write();  // a draw/clear into the target follows: flush CPU changes, mirror goes stale
  void before_gpu_read();   // the target is shown or copied: flush CPU changes
  void read_rect(const RECT& r, uint8_t* dst, int dst_pitch);
  void write_rect(const RECT& r, const uint8_t* src, int src_pitch);
  // Scaled target: draws logical B8G8R8A8 pixels into r; masked = only pixels whose alpha is >= 0x80.
  void draw_rect(const RECT& r, const uint32_t* src, int src_pitch, bool masked, bool linear = false);
  void fill_rect(const RECT& r, uint32_t bgra);

  // Output: a borderless window over the monitor of wnd (no change in headless mode).
  void set_window(HWND wnd);
  // Drops the swap chain and forgets the window (presents do nothing until set_window again).
  void release_output();
  void present();

  // Streams vertices/indices into the ring buffers and binds them; returns false on failure.
  bool push_vertices(const void* data, UINT bytes, UINT stride, UINT* first_vertex);
  bool push_indices(const uint16_t* data, UINT count, UINT* first_index);
  // Static index buffer for triangle fans (0, i+1, i+2); max vertices per fan.
  bool bind_fan_indices();
  // Input-assembler cache (F5.5b): the vertex ring, index buffer and topology the draw path last set; any other path
  // that sets them (blits, sun and static passes, ClearState) calls ia_forget().
  void set_topology(D3D11_PRIMITIVE_TOPOLOGY t) {
    if (t != ia_topo_ || !ia_cache_on()) ctx_->IASetPrimitiveTopology(ia_topo_ = t);
  }
  static bool ia_cache_on();
  void ia_forget() { ia_stride_ = 0, ia_ib_ = 0, ia_topo_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED; }
  // A path outside the device set context state (hidden-work meter): the draw state caches rebind.
  void touch_state() {
    ++epoch_;
    ia_forget();
    gs_reset();
  }
  // World-normal geometry shader (F5.5d): the device binds it for smooth receiver draws only; every Gpu draw of its
  // own (and ClearState) unbinds it first and bumps gs_gen, so the device binds it again for its next such draw.
  void gs_reset() {
    if (ctx_) ctx_->GSSetShader(nullptr, nullptr, 0);
    ++gs_gen_;
  }
  uint32_t gs_gen() const { return gs_gen_; }
  static constexpr UINT kMaxFan = 4096;

  // Side panels (ddraw11.h set_side_panels / draw_side_panels): drawn into the target now; present() clears
  // the side areas to black after showing them.
  bool draw_side_panels(const SidePanels& p, uint32_t generation, bool keep);
  void clear_side_panels();
  // The fill art tiled over the image columns x0..x1 (ddraw11.h draw_side_fill); not cleared by present().
  bool draw_side_fill(const SidePanels& p, uint32_t generation);
  // ddraw11.h set_art / draw_art: the slot's image is uploaded again when its generation changes.
  struct Art {
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    uint32_t generation = 0;
  };
  bool draw_art(int slot, const Art& a, const ArtRect& src, const ArtRect& dst);

  static ComPtr<ID3DBlob> compile(const char* src, const char* entry, const char* target, const D3D_SHADER_MACRO* defines);
  const std::string& adapter() const { return adapter_; }

 public:
  float gq_last() const { return gq_last_; }
  void gq_log(const char* why);  // gpu_cost lines (ddraw11.h gpu_cost_log)
  void gpu_pass(int kind) {
    if (gq_open_ && kind != gp_kind_) gp_mark(kind);
  }
  const float* gpu_pass_last() const { return gp_last_; }

 private:
  // GPU cost meter (F5.5 FPS): per presented frame a disjoint query and timestamps at the frame start, at the sun
  // pass start (first begin_offscreen) and end (draw_sun_layer done) and before Present; read 3 frames later without
  // a flush. Logged as "gpu_cost:" lines every 60 s and at exit: whole frame and sun pass ms (avg, p50, p99, max).
  struct WaterVis {
    std::vector<ComPtr<ID3D11Query>> q;
    size_t used = 0;
    uint64_t frame = ~0ull;  // ~0: nothing to read
    bool partial = false;    // more water draws than queries
    double per_px = 1;       // samples per logical pixel
  };
  WaterVis wvis_[6];
  int wvis_at_ = 0;
  uint64_t wvis_frame_ = ~0ull;  // frame of wvis_px_
  double wvis_px_ = 0;
  float gq_last_ = 0;
  struct GpuFrameQ {
    ComPtr<ID3D11Query> dj, t0, ta, tb, t1;
    bool used = false, a = false, b = false;
    // Pass changes of the frame (F5.5ib4): kind[i] runs from m[i] to the next mark or t1; kGpuOut from t0 to m[0].
    static constexpr int kMarks = 96;
    ComPtr<ID3D11Query> m[kMarks];
    uint8_t kind[kMarks] = {};
    int n = 0;
  };
  int gp_kind_ = kGpuOut;
  float gp_last_[kGpuPasses] = {};
  double gp_sum_[kGpuPasses] = {};
  uint64_t gp_frames_ = 0, gp_marks_ = 0, gp_over_ = 0;  // over: changes past kMarks, left in the pass before
  void gp_mark(int kind);
  void gp_read(GpuFrameQ& q, uint64_t t0, uint64_t t1, double ms_per_tick);
  static constexpr int kGpuQ = 4;
  GpuFrameQ gq_[kGpuQ];
  int gq_i_ = 0;
  bool gq_open_ = false, gq_failed_ = false;
  std::vector<float> gq_frame_, gq_sun_;
  double gq_last_log_ = 0;
  void gq_mark(bool end);
  void gq_boundary();
  // Static layer (sun_map.cpp): [0] props, [1] world, [2] and [3] combined = props + far characters (F5.6e; the
  // front one, st_front_, is what the shaders read); one kStaticCascades-slice R32 typeless array each.
  // Layer 4 (F5.6g, D346): the nearest world surface behind the nearest prop (the nearest one where no prop lies).
  static constexpr int kStaticLayers = 5;
  int static_c_ = -1;
  bool st_far_ = false;  // the pass draws far characters into the combined layer st_far_target_
  int st_far_target_ = 2, st_front_ = 2;
  float st_cur_vp_[16] = {}, st_cur_rect_[4] = {};
  ComPtr<ID3D11Texture2D> st_tex_[kStaticLayers];
  ComPtr<ID3D11DepthStencilView> st_dsv_[kStaticLayers][kStaticCascades];
  ComPtr<ID3D11ShaderResourceView> st_srv_[kStaticLayers];
  void copy_props_to_combined(int cascade, int layer);
  bool st_valid_[kStaticCascades] = {};
  uint32_t st_world_gen_[kStaticCascades] = {};  // world triangles the cascade's world layer was drawn from
  float st_vp_[kStaticCascades][16] = {}, st_range_[kStaticCascades] = {};
  StaticStats st_stats_ = {};
  uint64_t st_pass_draw0_ = 0;
  bool make_static();
  // Redraw cross-fade (F5.5e, D295; sun_map.cpp begin_static): one copy slot, [0] combined, [1] world, [2] world behind.
  ComPtr<ID3D11Texture2D> st_old_tex_[3];
  ComPtr<ID3D11ShaderResourceView> st_old_srv_[3];
  float st_old_vp_[16] = {}, st_old_range_ = 0;
  int st_old_c_ = -1;  // fading cascade, -1 none
  double st_old_t0_ = 0;
  uint32_t st_old_gen_ = 0;  // world generation of the copy
  int st_old_logq_ = -1;
  bool make_static_old();
  void begin_static_fade(int cascade);
  float static_fade_weight() const;  // of the fading cascade now; 0 = over
  bool sun_world_buffer();  // world triangles (set_sun_world) into sun_vb_ when they changed (sun_map.cpp)
  bool make_swapchain(int w, int h);
  bool make_present_pipeline();
  bool make_scaled_targets();  // resolve, upload and staging textures at the logical size
  // Highest sample count <= n the device supports for the target and Z formats (1 = none).
  int supported_samples(int n);
  void apply_samples(int n);  // remakes the target with n samples, keeping its image
  void resolve_ms();          // ms_ -> rt_ when draws went into ms_ since the last resolve
  // Copies the target into lo_ (logical size, pixel under each logical center).
  void resolve();
  // Draws srv's uv rectangle (u, v, du, dv) over rect (x, y, w, h in pixels) of the bound tw x th target
  // (rect pipeline); masked: alpha < 0.5 discarded. clamp (u0, v0, u1, v1) or null: with it the texture is
  // sampled bilinearly with uv kept inside clamp (half a texel inside the source rect's edges).
  void draw_textured(ID3D11ShaderResourceView* srv, int tw, int th, const float rect[4], const float uv[4],
                     bool masked, const float* clamp = nullptr);
  void manage_fullscreen();
  // On-screen counter: text redrawn with GDI into a small bitmap a few times per second, uploaded to a
  // texture and copied to the top-left of the swap chain with point sampling. Lines: frame times, present mode,
  // then each line of Options::overlay_extra (lines split at '\n', up to kOverlayExtra, kOverlayChars each).
  static constexpr int kOverlayChars = 60, kOverlayExtra = 5;
  void draw_overlay(double now);
  void probe_output_alpha();
  bool make_overlay(int lines);  // remade when the text size or the line count changes
  void free_overlay();

  Options opt_;
  ComPtr<ID3D11Device> dev_;
  Ctx ctx_{this};
  struct Batch {
    const void* owner = nullptr;
    uint32_t draws = 0;
    UINT stride = 0, verts = 0;
    bool vis = false;
    std::vector<uint8_t> v;
    std::vector<uint16_t> idx;
  } batch_;
  void send_batch();
  uint32_t epoch_ = 1;
  uint32_t gs_gen_ = 1;
  uint32_t srv_gen_ = 1;
  uint32_t sh_data_gen_ = 1;  // shadow_data_key()
  UINT ia_stride_ = 0;  // vertex ring bound with this stride (0: unknown)
  int ia_ib_ = 0;       // 1 index ring, 2 fan indices bound (0: unknown)
  D3D11_PRIMITIVE_TOPOLOGY ia_topo_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  std::string adapter_;

  ComPtr<ID3D11Texture2D> rt_;  // the image (single sample): drawn into directly without MSAA, resolved into with it
  ComPtr<ID3D11Texture2D> ms_;  // MSAA only: the multisampled draw target (rtv_ views it)
  int samples_ = 1;
  int samples_req_ = 1;  // last request applied (option or set_msaa)
  bool ms_dirty_ = false;
  uint32_t ms_gen_ = 1;
  ComPtr<ID3D11RenderTargetView> rtv_;
  ComPtr<ID3D11ShaderResourceView> rt_srv_;
  ComPtr<ID3D11Texture2D> staging_;
  int rt_w_ = 0, rt_h_ = 0;  // texture size (scaled)
  int lw_ = 0, lh_ = 0;      // client size
  ComPtr<ID3D11Texture2D> lo_, up_;  // scaled target only: resolve target, upload texture (logical size)
  ComPtr<ID3D11RenderTargetView> lo_rtv_;
  ComPtr<ID3D11ShaderResourceView> up_srv_;
  std::vector<uint32_t> snap_;  // scaled target: the mirror as read back (finds the pixels the CPU changed)
  ComPtr<ID3D11VertexShader> rect_vs_;
  ComPtr<ID3D11PixelShader> rect_ps_;
  ComPtr<ID3D11Buffer> rect_cb_;
  uint8_t* mirror_ = nullptr;
  int mirror_pitch_ = 0;
  bool mirror_valid_ = false;
  RECT dirty_ = {0, 0, 0, 0};  // empty when right <= left

  HWND wnd_ = nullptr;
  ComPtr<IDXGISwapChain1> swap_;
  UINT swap_flags_ = 0;              // creation flags (ResizeBuffers must repeat them)
  bool tearing_ = false;             // swap chain made with ALLOW_TEARING (vsync off and supported)
  HANDLE latency_wait_ = nullptr;    // frame-latency waitable object (owned by the swap chain)
  core::frame_window::Window frames_;  // present times for the counter
  ComPtr<ID3D11RenderTargetView> swap_rtv_;
  int swap_w_ = 0, swap_h_ = 0;
  DWORD fs_retry_ = 0;  // tick of the last failed SetFullscreenState(TRUE), 0 = none
  ComPtr<ID3D11VertexShader> present_vs_;
  ComPtr<ID3D11PixelShader> present_ps_;
  ComPtr<ID3D11SamplerState> present_sampler_;
  ComPtr<ID3D11RasterizerState> present_raster_;
  ComPtr<ID3D11SamplerState> point_sampler_;
  ComPtr<ID3D11SamplerState> linear_sampler_;  // rect pipeline, 2D filter on (clamp address)

  ComPtr<ID3D11Texture2D> ov_tex_;
  ComPtr<ID3D11ShaderResourceView> ov_srv_;
  HDC ov_dc_ = nullptr;
  HBITMAP ov_bmp_ = nullptr, ov_old_bmp_ = nullptr;
  HFONT ov_font_ = nullptr, ov_old_font_ = nullptr;
  uint32_t* ov_bits_ = nullptr;
  int ov_w_ = 0, ov_h_ = 0, ov_line_ = 0, ov_font_px_ = 0, ov_lines_ = 0;
  double ov_next_ms_ = 0;

  void present_frame();
  ComPtr<ID3D11VertexShader> side_vs_;
  ComPtr<ID3D11PixelShader> side_ps_;
  ComPtr<ID3D11Buffer> side_cb_;
  ComPtr<ID3D11SamplerState> side_sampler_;  // linear, mirror
  ComPtr<ID3D11SamplerState> side_point_;    // the same with UiFilter point
  ComPtr<ID3D11ShaderResourceView> side_srv_;
  uint32_t side_gen_ = 0;  // generation of the texture in side_srv_
  int side_tw_ = 0, side_th_ = 0;
  ComPtr<ID3D11ShaderResourceView> fill_srv_;  // SidePanels fill art
  uint32_t fill_gen_ = 0;
  ComPtr<ID3D11PixelShader> art_ps_;
  ComPtr<ID3D11BlendState> art_blend_;
  ComPtr<ID3D11ShaderResourceView> art_srv_[kArtSlots];
  uint32_t art_gen_[kArtSlots] = {};
  // Side shader setup and texture upload shared by the panels and the fill.
  bool side_texture(const std::vector<uint32_t>& px, int w, int h, ComPtr<ID3D11ShaderResourceView>* srv);
  void side_pipeline(ID3D11ShaderResourceView* srv);
  RECT side_l_ = {0, 0, 0, 0}, side_r_ = {0, 0, 0, 0};  // logical areas drawn, cleared after the next present
  bool side_drawn_ = false;  // cleared after the next present
  bool side_kept_ = false;   // kept until clear_side_panels()

  bool off_on_ = false;
  int off_size_ = 0, off_logical_ = 0;
  ComPtr<ID3D11Texture2D> off_tex_;
  ComPtr<ID3D11RenderTargetView> off_rtv_;
  ComPtr<ID3D11DepthStencilView> off_dsv_;
  OffStats off_stats_ = {};
  bool mir_on_ = false;
  int mir_w_ = 0, mir_h_ = 0, mir_lw_ = 0, mir_lh_ = 0;
  float mir_plane_ = 0;
  bool mir_sky_ = false;  // the image holds the sky alone (F5.5ib3d): it fits any plane
  uint64_t mir_frame_ = ~0ull;  // counters().presents of the last finished pass
  ComPtr<ID3D11Texture2D> mir_tex_, mir_z_;
  ComPtr<ID3D11RenderTargetView> mir_rtv_;
  ComPtr<ID3D11DepthStencilView> mir_dsv_;
  ComPtr<ID3D11ShaderResourceView> mir_srv_;
  OffStats mir_stats_ = {};
  int mir_side_ = 0;                    // 0 = mirror image, 1..2 = side images (set_mirror_side)
  uint64_t side_pass_[2] = {};          // mir_stats_.passes when the side was last cleared
  int side_w_ = 0, side_h_ = 0;
  ComPtr<ID3D11Texture2D> side_tex_[2], side_z_[2];
  ComPtr<ID3D11RenderTargetView> side_rtv_[2];
  ComPtr<ID3D11DepthStencilView> side_dsv_[2];
  ComPtr<ID3D11Texture2D> off_z_;  // R24G8 typeless: DSV D24S8 (draws), read back as the character layer
  // Sun map world layer (sun_map.cpp).
  SunPass sun_pass_ = {};
  uint32_t sun_world_gen_ = 0;  // generation of the world triangles in sun_vb_ (sun_map.cpp)
  UINT sun_world_verts_ = 0;
  ComPtr<ID3D11Buffer> sun_vb_, sun_cb_;
  ComPtr<ID3D11Texture2D> sun_z_;  // R32 typeless: DSV D32_FLOAT
  ComPtr<ID3D11DepthStencilView> sun_dsv_;
  ComPtr<ID3D11ShaderResourceView> sun_srv_, off_z_srv_;  // world layer (R32_FLOAT), character layer (R24_UNORM)
  // Uncut world layer (F5.3c2, D183): the whole world, roofs included, for character receivers; same size and format.
  ComPtr<ID3D11Texture2D> sun_zu_;
  ComPtr<ID3D11DepthStencilView> sun_dsvu_;
  ComPtr<ID3D11ShaderResourceView> sun_srvu_;
  bool shadow_uncut_ = false;  // the uncut layer of the current map is drawn
  bool make_sun_depth(ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11DepthStencilView>& dsv,
                      ComPtr<ID3D11ShaderResourceView>& srv);
  bool shadow_ready_ = false;
  float shadow_vp_[kSunTiles][16] = {}, shadow_rect_[kSunTiles][4] = {}, shadow_dp_[4] = {};
  int shadow_n_ = 0;
  SunTile tiles_[kSunTiles] = {};
  int tiles_n_ = 0, tile_cur_ = -1;
  bool draw_sun_layer(bool per_tile, float cut, uint64_t* triangles);
  bool lamp_layer_ = false;
  uint32_t lamp_skip_ = 0;  // lamp_world_layer: tiles (bits) left without a world layer  // draw_sun_layer for keep_lamp_tiles: no uncut layer, map not usable for the sun
  ComPtr<ID3D11Texture2D> lamp_c_, lamp_w_;
  ComPtr<ID3D11ShaderResourceView> lamp_c_srv_, lamp_w_srv_;
  ComPtr<ID3D11Buffer> lamp_cb_;
  ComPtr<ID3D11Texture2D> lamp_cc_, lamp_cw_;  // cube layers: arrays of kLampSlices
  ComPtr<ID3D11ShaderResourceView> lamp_cc_srv_, lamp_cw_srv_;
  bool lamp_world_layer(uint64_t* triangles);  // draw_sun_layer for a lamp pass
  int lamp_n_ = 0;
  uint32_t lamp_gen_ = 1, lamp_cb_gen_ = 0;
  struct LampConst {
    float vp[16][16], rect[16][4], pos[16][4], col[16][4], dp[16][4], sn[4];
    float cvp[48][16], crect[48][4], cpos[8][4], ccol[8][4], cdp[8][4], view[4];
    uint32_t in[4];
    float str[4];
  } lamp_k_ = {};
  // GPU tiles (F5.6j2b2): buffers per model piece (kept until drop_skin_geometry), pipeline, constants.
  struct SkinKey {
    const void *piece, *src, *tris;
    uint32_t verts, ntris;
    bool operator==(const SkinKey& o) const {
      return piece == o.piece && src == o.src && tris == o.tris && verts == o.verts && ntris == o.ntris;
    }
  };
  struct SkinKeyHash {
    size_t operator()(const SkinKey& k) const {
      return std::hash<const void*>()(k.piece) ^ std::hash<const void*>()(k.src) * 31u ^ (size_t(k.verts) << 7) ^ k.ntris;
    }
  };
  struct SkinGeom {
    ComPtr<ID3D11Buffer> vb, ib;
    UINT indices = 0;
    uint32_t max_node = 0;
    bool ok = false;
    std::vector<float> pts;  // CPU copy for the highest world y: x, y, z, w per vertex
    std::vector<uint32_t> pt_nodes;
  };
  std::unordered_map<SkinKey, SkinGeom, SkinKeyHash> skin_geoms_;
  const SkinGeom* skin_geom(const SkinPiece& p);
  ComPtr<ID3D11VertexShader> skin_vs_;
  ComPtr<ID3D11InputLayout> skin_layout_;
  ComPtr<ID3D11Buffer> skin_cb_;
  ComPtr<ID3D11RasterizerState> skin_raster_[3];  // cull none, back, front
  ComPtr<ID3D11DepthStencilState> skin_depth_;
  bool skin_failed_ = false;
  bool make_skin_pipeline();
  float skin_k_[16 + kSkinNodes * 16] = {};  // VIEW * PROJ, then the node palette
  SkinTileStats skin_stats_ = {};
  struct MirrorSkinGeom {
    ComPtr<ID3D11Buffer> vb;
    UINT corners = 0;
    uint32_t max_node = 0, verts = 0;
    bool ok = false;
  };
  std::unordered_map<SkinKey, MirrorSkinGeom, SkinKeyHash> mskin_geoms_;
  const MirrorSkinGeom* mskin_geom(const SkinPiece& p);
  ComPtr<ID3D11Buffer> mskin_cb_, mskin_cols_;
  ComPtr<ID3D11ShaderResourceView> mskin_cols_srv_;
  UINT mskin_cols_cap_ = 0;  // source vertices the color buffer holds
  SkinMirrorStats mskin_stats_ = {};
  ComPtr<ID3D11VertexShader> sun_vs_;
  ComPtr<ID3D11PixelShader> sun_ps_;
  ComPtr<ID3D11PixelShader> sun_ps_behind_;  // world behind the props (F5.6g)
  ComPtr<ID3D11InputLayout> sun_layout_;
  ComPtr<ID3D11RasterizerState> sun_raster_;
  ComPtr<ID3D11DepthStencilState> sun_depth_;
  bool sun_pipeline_failed_ = false;
  bool make_sun_pipeline();
  bool read_depth(ID3D11Texture2D* tex, bool d24, std::vector<float>* out);

  // Water reflection copies (F5.7b1, water.cpp).
  ComPtr<ID3D11Texture2D> wcol_, wz_;
  ComPtr<ID3D11ShaderResourceView> wcol_srv_, wz_srv_, wzin_srv_;  // color copy, Z copy, the game Z as input
  ComPtr<ID3D11RenderTargetView> wz_rtv_;
  ComPtr<ID3D11Resource> wzin_res_;  // the game Z texture wzin_srv_ views
  ComPtr<ID3D11VertexShader> wvs_;
  ComPtr<ID3D11PixelShader> wps_[2];  // Z copy: single sample, multisample
  bool wfailed_ = false;
  uint64_t wframe_ = ~0ull;  // presents count at the last copy
  int ww_ = 0, wh_ = 0;

  ComPtr<ID3D11Buffer> vb_, ib_, fan_ib_;
  UINT vb_pos_ = 0, ib_pos_ = 0;
  static constexpr UINT kVbBytes = 8u << 20, kIbBytes = 1u << 20;
};

void fog_check_frame();  // device.cpp: fog_check meter, once per present
}  // namespace ddraw11
