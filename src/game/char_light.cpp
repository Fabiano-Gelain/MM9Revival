#include "game/char_light.h"

#include <windows.h>
#include <intrin.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <algorithm>
#include <cstdlib>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/byte_marks.h"
#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/write_ranges.h"
#include "core/hotkey.h"
#include "core/input_memo.h"
#include "core/model_verts.h"
#include "core/lamp_light.h"
#include "core/lamp_view.h"
#include "core/meters.h"
#include "core/model_light.h"
#include "core/party_light.h"
#include "core/sun_rule.h"
#include "ddraw11/ddraw11.h"
#include "game/render_attach.h"
#include "game/render_backend.h"
#include "game/sun_clock.h"
#include "game/dark_models.h"
#include "game/mirror_props.h"
#include "game/skin_proof.h"
#include "game/skin_tiles.h"
#include "game/water_mirror.h"
#include "game/sun_view.h"

namespace mm9r::char_light {
namespace {

// d3d.ren RVA from image base 0x10000000; prologue push ebp; mov ebp,esp; sub esp,0xf4; ends with ret 0x14.
constexpr uintptr_t kLightRva = 0x3d724;
constexpr uint8_t kLightBytes[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0xf4, 0x00, 0x00, 0x00};
// Draw context: +0x0c model data (+4 file name), +0x654 sun visibility. Piece (arg 1): +8 vertex count.
constexpr size_t kCtxModel = 0x0c, kCtxObject = 0x10, kCtxSunVis = 0x654, kPieceCount = 8, kVertStride = 0x20, kVertSpec = 0x14;
constexpr size_t kCtxPos = 0x420, kCtxGrid = 0x658;  // world position; light grid color
constexpr uintptr_t kWorldRva = 0x9419c;              // the renderer's world, 0 in a scene without one
void* const* g_world_ptr = nullptr;
constexpr uint64_t kLogEvery = 20000;  // calls between summary lines
// Return address of the main model draw's call (0x1003d3e0 calls at 0x1003d685); the other caller, the model shadow
// texture path (0x10032c02 -> 0x1003d720), is left alone (D189). Byte scan of d3d.ren call rel32, 2026-12-08.
constexpr uintptr_t kMainRetRva = 0x3d68a;

// Per-vertex emit functions (draw context +0x444, set by 0x1002b004): fastcall, ecx = draw vertex, edx = source
// vertex (0x1003d724 output or a clipped copy), one stack argument (u/v pair), ret 4. The triangle emitters
// (0x1003c8f0, 0x1003bbd0, 0x1003adc0) write the draw vertex's diffuse from the source and its specular from the
// context constant +0x490 just before the call; the wrappers carry the source specular RGB over (alpha kept).
constexpr uintptr_t kEmitRva[] = {0x37f90, 0x37fc0, 0x38020};
constexpr uint8_t kEmitBytes[] = {0x8b, 0x44, 0x24, 0x04, 0x83, 0xec, 0x0c, 0xd9, 0x00};

// Screen clipper of the draw vertices (draw context +0x450, set at 0x1003d05b): fastcall, ecx = plane bits, edx =
// pointer to the polygon's vertex pointer, one stack argument = pointer to the vertex count (both rewritten to the
// clipped polygon in a global buffer), returns 0 when nothing is left, ret 4. New vertices get position, diffuse and
// fog alpha interpolated but no specular RGB (disassembly 0x10038337..0x10038517, F5.5c): the wrapper rebuilds it
// (core/sun_rule.h clipped_share).
constexpr uintptr_t kClipRva = 0x381c0;
constexpr uint8_t kClipBytes[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x14, 0x07, 0x00, 0x00};
// Clipped-vertex copy (draw context +0x44c, set at 0x1003d04e for the 0x20-byte vertex): fastcall, ecx = draw
// vertex, edx = vertex of the clipper's output; copies the 32 bytes whole (specular included), ret. The triangle
// emitters call it for each corner of a clipped polygon (0x1003c440..0x1003c48c) instead of the emit functions, so
// the copied bytes were never named as shaded (F5.6b2f: trunk pieces at the screen edge lost the character shader
// whenever the engine's translucent batch held only clipped pieces; disassembly 2026-12-13).
constexpr uintptr_t kCopyRva = 0x38130;
constexpr uint8_t kCopyBytes[] = {0x83, 0xec, 0x0c, 0x8b, 0x02, 0x89, 0x7c, 0x24, 0x08};
using CopyFn = void(__fastcall*)(uint8_t* dst, const uint8_t* src);
CopyFn g_copy_orig = nullptr;
uintptr_t g_copy_addr = 0;
uint64_t g_copy_calls = 0, g_copy_named = 0;
// The last clipper output (its own global buffer) and whether its input was shaded vertices: the copies that follow
// it name their destination.
uintptr_t g_clip_out_lo = 0, g_clip_out_hi = 0;
using ClipFn = int(__fastcall*)(uint32_t planes, uint8_t** poly, int* count);
ClipFn g_clip_orig = nullptr;
uintptr_t g_clip_addr = 0;
uint64_t g_clip_calls = 0, g_clip_new = 0, g_clip_fixed = 0;
bool g_clip_fix = true;  // [Debug] ClipShare (1): 0 = wrapper counts only, stale shares kept (A/B)
// [Debug] ClipShareBytes (1, F5.6b2f): the copies of a clipped polygon into the draw buffer are named as shaded bytes
// when the clipper's input was; a draw made only of clipped pieces (a translucent batch split differently each frame)
// lost the character shader.
bool g_clip_bytes = true;
uint64_t g_clip_named = 0;  // clipper outputs whose copies get named
uint64_t g_clip_src_named = 0;  // clipper inputs in the named bytes (the emit wrapper wrote them with a share)
int g_clip_log = 0;  // [Debug] ClipLog: first N clipper calls logged (input, output, where the input lies)

using LightFn = void(__fastcall*)(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5);
LightFn g_orig = nullptr;
uintptr_t g_addr = 0;
using EmitFn = void(__fastcall*)(uint8_t* dst, const uint8_t* src, const float* uv);
EmitFn g_emit_orig[3] = {};
uintptr_t g_emit_addr[3] = {};
uint64_t g_emit_calls = 0;
bool g_mark = false;
bool g_meter = false;
// World shadows on characters (F5.3c2, D184, D190): for objects with a shadow tile (sun_view::char_tile) the main
// draw's call runs twice, sun visibility 0 then 1; the diffuse is the lit color and the specular RGB the sun's share
// (core/sun_rule.h sun_share). Every other call of the function gets its specular RGB cleared (the output buffers
// are reused and the function never writes that field).
bool g_shade = false;
uintptr_t g_main_ret = 0;
uintptr_t g_ren_base = 0;  // d3d.ren (party light: the engine view struct)
// Party light on models (F5.6d3): d3d.ren view struct 0x10093b70, view matrix at +0xdc (row-major, translation in
// column 3; effects.md 0x1000c930); draw context +0x320 object transform (the light setup inverts it, 0x10078ca4);
// object flags +0x88 & 0x40 = drawn in camera space (that setup multiplies by the view first): no party light.
constexpr uintptr_t kViewRva = 0x93b70;
constexpr size_t kViewMatrix = 0xdc, kCtxXform = 0x320, kObjFlags = 0x88;
uint64_t g_party_sets = 0, g_party_skip = 0;
std::vector<uint32_t> g_d0;
// Output buffers of this frame's shaded calls: an emitted vertex carries the share only when its source lies in one
// (the rest get specular RGB 0, so nothing else reaches the character shader); cleared after each swap.
core::ByteMarks g_shaded;
// Map lamps per pixel (F5.6d2, D391-D394; core/lamp_light.h): [Render] LampPixel (1, on since the user session),
// key [Debug] LampPixelKey (O). A main-draw call of a model with lights is lit with the base only (no
// lights, hard clip: the pixel shader adds the lights and the knee); its lights go to ddraw11 as one set, and its
// output range is kept so each emitted draw vertex gets its side vertex (source vertex position, normal, set).
bool g_lamp = false;
std::unordered_map<const void*, uint32_t> g_lamp_models;  // LampPick: objects logged, cube state
int g_lamp_models_left = 0;
uint64_t g_lamp_named[2] = {};  // lamps given to models: without, with a cube
volatile LONG g_lamp_on = 1;
char g_lamp_key[24] = "";
core::lamp_light::Set g_lamp_tpl = {};  // knee, atten, scale, mode from the INI
bool g_lamp_call = false;  // the call being made is a lamp call (base only)
// Every light call's output range of this frame, the latest writer of each address (core/write_ranges.h): the engine
// reuses its output buffers, and a lamp call's range named the vertices of a later model without lamps written there
// (F5.6j1: Rua NPC lit in patches by another model's lamps until the camera turned). set < 0 = a call without lamps.
using LampRange = core::write_ranges::Range;
std::vector<LampRange> g_lamp_ranges;
bool g_lamp_any = false;  // a lamp call this frame (else no vertex can take lamps)
size_t g_lamp_last = 0;
uint64_t g_lamp_copy_miss[3] = {};  // meter: copies without a side vertex by store probe (none, changed, -)
int g_lamp_copy_lines = 0;
const void* g_lamp_last_out = nullptr;
int g_lamp_last_n = 0;
// The last clipper output's side vertices (F5.6d2): the clipper works before the projection to the screen (run
// f56d2_on3: output x y z w = 337 -177 342 0 at the call, 794 455 0.98 0.0029 at the copy), so its outputs are
// named by address only, until the next clipper call.
core::lamp_light::Side g_clip_side[16];
bool g_clip_has[16];
uintptr_t g_clip_lo = 0, g_clip_hi = 0;
uint64_t g_lamp_calls = 0, g_lamp_skip = 0, g_lamp_emits = 0, g_lamp_clip_out = 0, g_lamp_copies = 0, g_lamp_clip_emits = 0;
bool lamp_active() { return g_lamp && g_lamp_on && ddraw11::lamps_on(); }
uint64_t g_emit_shared = 0;
// Writer trace (F5.5c meter, char_light meter on): every light call of the frame (output range, model data, shaded),
// so an emit can tell which call last wrote its source vertex. Emits that take a share from a call made for another
// model than the one being drawn (the last model lit) are "foreign" (church podium: dark wedge at the near plane).
struct Write {
  uintptr_t lo, hi;
  const void* md;
  bool shaded;
};
std::vector<Write> g_writes;
const void* g_last_md = nullptr;
uint64_t g_tr_emits = 0, g_tr_nowriter = 0, g_tr_nowriter_spec = 0, g_tr_foreign = 0, g_tr_foreign_share = 0,
         g_tr_beyond = 0, g_tr_stale = 0;
int g_tr_lines = 0;
// Engine sun visibility kept through our sun pass (F5.5e, D297): the pass's RenderObjects recomputes a moving model's
// cached visibility (+0x654) from the sun camera, often 0 (far character dark one scene in 8, FarEvery 8, run
// f55d_z_walk); the pass writes back the game view's last value. [Debug] PassVisKeep=0 = old behaviour (A/B).
bool g_pass_vis_keep = true;
uint64_t g_pass_vis_kept = 0, g_pass_vis_changed = 0;
uint64_t g_shade_calls = 0, g_shade_verts = 0, g_shade_ticks = 0, g_plain_ticks = 0, g_plain_calls = 0;
// Share meter (F5.5 user session: props in shade stayed lit): per class (0 character, 1 prop) the brightest channel of
// the lit color (d1) and of the sun share, summed per vertex; share/d1 bins below 5, 15, 30, 50 percent, then above;
// per model the same sums (first 48 models). Heavy meter share_stats: 0.25 ms per frame at the bootcamp moat (F5.5ib2).
bool g_share_stats = false;
uint64_t g_sh_verts[2] = {}, g_sh_d1[2] = {}, g_sh_share[2] = {}, g_sh_hist[2][5] = {};
struct ShareModel {
  const void* model;
  int cls;
  uint64_t verts, d1, share;
  uint64_t vis[3];  // calls by the engine's own sun visibility: 0, between, 1
  char name[48];
};
ShareModel g_sh_models[48];
int g_sh_model_n = 0;
const uint8_t* g_cur_ctx = nullptr;
int g_cur_cls = 0;
double g_tick_ms = 0;
uint64_t g_calls = 0, g_verts = 0, g_vis0 = 0, g_vis1 = 0, g_vis_mid = 0, g_spec_zero = 0, g_spec_other = 0;
uint32_t g_samples = 0;
// Shadow edge finder (F5.3c2 session): characters with a tile whose engine sun visibility is between 0 and 1 (the
// engine's bisection: the model straddles a shadow edge, where the per-pixel shade differs from the stock light).
// Gathered per frame from the main draw's calls, shown on the on-screen counter and logged when one appears.
struct Seen {
  const void* obj;
  const uint8_t* model;  // model data (+4 file name), taken at the call: the draw context is reused
  float vis;
};
Seen g_seen[32], g_prev_edge[32];
int g_seen_n = 0, g_prev_edge_n = 0;
uint32_t g_edge_lines = 0;
constexpr uint32_t kEdgeLinesMax = 300;
SRWLOCK g_line_lock = SRWLOCK_INIT;
// Soft model light (F5.4, D192-D194): the main draw's call is lit again by core::model_light with the soft knee and
// falloff ([Render] CharLight=1, CharLightKnee, CharLightAtten; key [Debug] CharLightKey, F8). The meter compares
// the engine bytes with the replica in stock mode first (match / mismatch per channel) and counts clipped vertices.
core::model_light::Soft g_soft;
// [Debug] CharShadeCheck=1: every fast call is redone the slow way and both outputs compared (diffuse + specular).
bool g_check = false;
uint64_t g_check_calls = 0, g_check_bad = 0;
std::vector<uint8_t> g_check_buf;
volatile LONG g_soft_on = 1;
char g_soft_key[16] = "";
constexpr size_t kPieceVerts = 4, kSrcStride = 0x20, kSrcPos = 0x08, kSrcNormal = 0x14;
constexpr size_t kCtxLights = 0x48, kCtxLightCount = 0x308, kCtxAdd = 0x624;
constexpr uint32_t kMaxLights = 16;  // engine MaxModelLights is 4..5; more = not the layout we know
uint64_t g_cmp_verts = 0, g_cmp_bad = 0, g_cmp_bad_max = 0, g_clip_verts = 0, g_soft_verts = 0, g_relit_calls = 0;
uint64_t g_skip_calls = 0;
// Histograms (meter): per call the ambient level (light grid x object color + add, brightest channel), per vertex the
// stock light before the clip (brightest channel); bins below 128, 192, 255, 320, 400, then above.
constexpr float kBins[] = {128, 192, 255, 320, 400};
uint64_t g_hist_amb[6] = {}, g_hist_vert[6] = {};
int bin_of(float v) {
  int b = 0;
  while (b < 5 && v >= kBins[b]) ++b;
  return b;
}
uint32_t g_bad_lines = 0;
char g_line[96] = "";
uint64_t g_edge_frames = 0;
constexpr uint64_t kSeenLogEvery = 600;  // frames between "char_shadow: tiles" lines

bool soft_active() { return g_soft.on && g_soft_on; }

// Model light memo (F5.5d, Debug LightMemo): a static prop's light inputs are the same every frame, so its replica
// colors are kept per (source vertices, object) and given back while every input byte is unchanged.
bool g_memo_on = true;
bool g_memo_check = false;  // LightMemo=2: a hit is computed again and compared (meter)
uint64_t g_memo_bad = 0, g_memo_checked = 0;
uint32_t g_memo_csr_seen[8], g_memo_csr_n = 0;
void memo_note_csr() {
  const uint32_t c = _mm_getcsr();
  for (uint32_t i = 0; i < g_memo_csr_n; ++i)
    if (g_memo_csr_seen[i] == c) return;
  if (g_memo_csr_n < 8) g_memo_csr_seen[g_memo_csr_n++] = c;
}
core::InputMemo* g_pair_memo = nullptr;  // shade_fast: visibility 0 and 1 colors
core::InputMemo* g_soft_memo = nullptr;  // relight: soft color

// Model vertices made by us (our_verts below): mode, calls, engine calls kept by reason, check results.
int g_verts_mode = 1;
uint64_t g_ours_calls = 0, g_ours_verts = 0, g_ours_kept[4] = {}, g_ours_checked = 0, g_ours_bad = 0;

uint64_t memo_id(const uint8_t* ctx, const uint8_t* src) {
  return uint64_t(reinterpret_cast<uintptr_t>(src)) << 32 | uint32_t(reinterpret_cast<uintptr_t>(
             *reinterpret_cast<const void* const*>(ctx + kCtxObject)));
}
// Soft light with the light grid ambient x the day ambient of our clock sun (F5.6b2, D241: same scale as the floor's
// baked light; 1 when our sun is off).
core::model_light::Soft soft_now() {
  core::model_light::Soft s = g_soft;
  s.ambient *= sun_clock::day_ambient();
  return s;
}
// The light written into the vertices: the soft light (CharLight on) or the engine's; a lamp call (F5.6d2) writes
// the base with a hard clip (its lights and the knee are added per pixel).
core::model_light::Soft write_soft() {
  core::model_light::Soft s = soft_active() ? soft_now() : core::model_light::Soft{};
  if (g_lamp_call) s.knee = 255.0f;
  return s;
}

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

template <class T>
T rd(const uint8_t* p, size_t off) {
  T v{};
  std::memcpy(&v, p + off, sizeof v);
  return v;
}

void data_name(const uint8_t* md, char* nm, size_t cap) {
  std::strcpy(nm, "?");
  if (!readable(md, 8)) return;
  const char* name = rd<const char*>(md, 4);
  size_t j = 0;
  for (; name && j + 1 < cap && readable(name + j, 1) && name[j]; ++j) nm[j] = name[j];
  nm[j] = 0;
}

void model_name(const uint8_t* ctx, char* nm, size_t cap) { data_name(rd<const uint8_t*>(ctx, kCtxModel), nm, cap); }

void summary(const char* why) {
  const ddraw11::SpecProbeStats s = ddraw11::spec_probe_stats();
  CORE_LOG("char_light: %s: calls %llu verts %llu; sun vis 0: %llu, 1: %llu, between: %llu; specular after the call "
           "zero %llu other %llu; emits %llu; marker %s: spec draws %llu (xyz %llu) marked %llu (verts %llu, mixed %llu)",
           why, (unsigned long long)g_calls, (unsigned long long)g_verts, (unsigned long long)g_vis0,
           (unsigned long long)g_vis1, (unsigned long long)g_vis_mid, (unsigned long long)g_spec_zero,
           (unsigned long long)g_spec_other, (unsigned long long)g_emit_calls, g_mark ? "on" : "off", (unsigned long long)s.spec_draws, (unsigned long long)s.xyz_draws,
           (unsigned long long)s.marked_draws, (unsigned long long)s.marked_verts, (unsigned long long)s.mixed_draws);
  if (g_meter || g_soft.on)
    CORE_LOG("char_light: %s: relit calls %llu (skipped %llu); replica vs engine: verts %llu, differ %llu (max %llu), "
             "clipped %llu (%.1f%%); soft %s knee %.0f atten %.1f: verts %llu",
             why, (unsigned long long)g_relit_calls, (unsigned long long)g_skip_calls, (unsigned long long)g_cmp_verts,
             (unsigned long long)g_cmp_bad, (unsigned long long)g_cmp_bad_max, (unsigned long long)g_clip_verts,
             g_cmp_verts ? 100.0 * g_clip_verts / g_cmp_verts : 0.0, soft_active() ? "on" : "off", g_soft.knee,
             g_soft.atten, (unsigned long long)g_soft_verts);
  if (g_meter)
    CORE_LOG("char_light: %s: ambient per call <128 %llu, <192 %llu, <255 %llu, <320 %llu, <400 %llu, more %llu; stock "
             "vertex light <128 %llu, <192 %llu, <255 %llu, <320 %llu, <400 %llu, more %llu; soft ambient %.2f lights %.2f",
             why, (unsigned long long)g_hist_amb[0], (unsigned long long)g_hist_amb[1], (unsigned long long)g_hist_amb[2],
             (unsigned long long)g_hist_amb[3], (unsigned long long)g_hist_amb[4], (unsigned long long)g_hist_amb[5],
             (unsigned long long)g_hist_vert[0], (unsigned long long)g_hist_vert[1], (unsigned long long)g_hist_vert[2],
             (unsigned long long)g_hist_vert[3], (unsigned long long)g_hist_vert[4], (unsigned long long)g_hist_vert[5],
             g_soft.ambient, g_soft.lights);
  CORE_LOG("model_verts: %s: mode %d: ours %llu calls %llu verts; engine calls kept: u/v function %llu, blend %llu, x87 "
           "precision %llu, color needed %llu; checked %llu verts, %llu differ", why, g_verts_mode,
           (unsigned long long)g_ours_calls, (unsigned long long)g_ours_verts, (unsigned long long)g_ours_kept[0],
           (unsigned long long)g_ours_kept[1], (unsigned long long)g_ours_kept[2], (unsigned long long)g_ours_kept[3],
           (unsigned long long)g_ours_checked, (unsigned long long)g_ours_bad);
  if (g_lamp) {
    const ddraw11::LampStats ls = ddraw11::lamp_stats();
    CORE_LOG("lamp_pixel: %s: %s; calls %llu (skipped %llu), emits %llu (from the clipper %llu), clipped out %llu, copies %llu (without: not stored %llu, bytes changed %llu); frames %llu, "
             "sets %llu (table full %llu, most per frame %u), side vertices put %llu (store full %llu, most %u); draws "
             "%llu, vertices with lamps %llu, without %llu; uploads %llu",
             why, lamp_active() ? "on" : "off", (unsigned long long)g_lamp_calls, (unsigned long long)g_lamp_skip,
             (unsigned long long)g_lamp_emits, (unsigned long long)g_lamp_clip_emits, (unsigned long long)g_lamp_clip_out, (unsigned long long)g_lamp_copies, (unsigned long long)g_lamp_copy_miss[0], (unsigned long long)g_lamp_copy_miss[1],
             (unsigned long long)ls.frames, (unsigned long long)ls.sets, (unsigned long long)ls.sets_full, ls.max_sets,
             (unsigned long long)ls.puts, (unsigned long long)ls.full, ls.max_used, (unsigned long long)ls.draws,
             (unsigned long long)ls.verts, (unsigned long long)ls.plain_verts, (unsigned long long)ls.uploads);
    CORE_LOG("lamp_pixel: %s: lamp shadows on models: lamps with a cube %llu, without %llu", why,
             (unsigned long long)g_lamp_named[1], (unsigned long long)g_lamp_named[0]);
    const ddraw11::PartyStats ps = ddraw11::party_stats();
    CORE_LOG("party_light: %s: model sets with the party light %llu (not added %llu); world draws lit: light pass %llu, "
             "one-pass %llu, vertex-lit %llu", why, (unsigned long long)g_party_sets, (unsigned long long)g_party_skip,
             (unsigned long long)ps.draws_light_pass, (unsigned long long)ps.draws_one_pass,
             (unsigned long long)ps.draws_vertex_lit);
  }
  if (!g_shade) return;
  const ddraw11::ShadowStats ss = ddraw11::shadow_stats();
  if (g_check)
    CORE_LOG("char_shadow: %s: fast/slow check: %llu calls compared, %llu mismatches", why,
             static_cast<unsigned long long>(g_check_calls), static_cast<unsigned long long>(g_check_bad));
  if (g_pair_memo && g_soft_memo)
    CORE_LOG("char_shadow: %s: light memo %s: shaded hits %llu misses %llu resets %llu, plain hits %llu misses %llu "
             "resets %llu", why, g_memo_on ? "on" : "off", (unsigned long long)g_pair_memo->hits,
             (unsigned long long)g_pair_memo->misses, (unsigned long long)g_pair_memo->resets,
             (unsigned long long)g_soft_memo->hits, (unsigned long long)g_soft_memo->misses,
             (unsigned long long)g_soft_memo->resets);
  if (g_memo_check) {
    char csr[96] = "";
    for (uint32_t i = 0, at = 0; i < g_memo_csr_n && at < sizeof csr - 10; ++i)
      at += std::snprintf(csr + at, sizeof csr - at, " %08x", g_memo_csr_seen[i]);
    CORE_LOG("char_shadow: %s: light memo check: %llu vertices compared, %llu differ; mxcsr seen:%s", why,
             (unsigned long long)g_memo_checked, (unsigned long long)g_memo_bad, csr);
  }
  CORE_LOG("char_shadow: %s: sun pass kept the game view's engine sun visibility in %llu calls (%llu had another "
           "value)%s", why, (unsigned long long)g_pass_vis_kept, (unsigned long long)g_pass_vis_changed,
           g_pass_vis_keep ? "" : " [off: PassVisKeep=0]");
  CORE_LOG("char_shadow: %s: shaded calls %llu verts %llu (%.3f ms, %.4f ms per call), plain calls %llu (%.4f ms per "
           "call); emits with a share %llu; share draws %llu verts %llu, ours %llu, drawn with the character shader %llu",
           why, (unsigned long long)g_shade_calls, (unsigned long long)g_shade_verts, g_shade_ticks * g_tick_ms,
           g_shade_calls ? g_shade_ticks * g_tick_ms / g_shade_calls : 0.0, (unsigned long long)g_plain_calls,
           g_plain_calls ? g_plain_ticks * g_tick_ms / g_plain_calls : 0.0, (unsigned long long)g_emit_shared,
           (unsigned long long)ss.share_draws, (unsigned long long)ss.share_verts, (unsigned long long)ss.ours_draws,
           (unsigned long long)ss.char_draws);
  for (int c = 0; c < 2; ++c)
    if (g_sh_verts[c])
      CORE_LOG("char_shadow: %s: share %s: verts %llu, mean lit %.1f, mean share %.1f; share/lit <5%% %llu, <15%% %llu, "
               "<30%% %llu, <50%% %llu, more %llu",
               why, c ? "props" : "characters", (unsigned long long)g_sh_verts[c], double(g_sh_d1[c]) / g_sh_verts[c],
               double(g_sh_share[c]) / g_sh_verts[c], (unsigned long long)g_sh_hist[c][0],
               (unsigned long long)g_sh_hist[c][1], (unsigned long long)g_sh_hist[c][2],
               (unsigned long long)g_sh_hist[c][3], (unsigned long long)g_sh_hist[c][4]);
  CORE_LOG("char_shadow: %s: screen clipper (fix %s, bytes %s): calls %llu, new vertices %llu, specular rebuilt %llu, "
           "outputs shaded %llu; inputs named %llu; copies %llu, named %llu", why, g_clip_fix ? "on" : "OFF",
           g_clip_bytes ? "on" : "OFF", (unsigned long long)g_clip_calls, (unsigned long long)g_clip_new,
           (unsigned long long)g_clip_fixed, (unsigned long long)g_clip_named, (unsigned long long)g_clip_src_named,
           (unsigned long long)g_copy_calls, (unsigned long long)g_copy_named);
  if (g_meter)
    CORE_LOG("char_shadow: %s: writer trace: emits %llu, no writer %llu (specular RGB set %llu), foreign writer %llu "
             "(with a share %llu, beyond the own output %llu), stale share from the own model %llu",
             why, (unsigned long long)g_tr_emits, (unsigned long long)g_tr_nowriter,
             (unsigned long long)g_tr_nowriter_spec, (unsigned long long)g_tr_foreign,
             (unsigned long long)g_tr_foreign_share, (unsigned long long)g_tr_beyond, (unsigned long long)g_tr_stale);
  if (std::strcmp(why, "so far") == 0) return;
  for (int k = 0; k < g_sh_model_n; ++k) {
    const ShareModel& m = g_sh_models[k];
    if (m.verts)
      CORE_LOG("char_shadow: share model \"%s\" (%s): verts %llu mean lit %.1f mean share %.1f; engine sun "
               "visibility 0/between/1: %llu/%llu/%llu calls", m.name, m.cls ? "prop" : "character",
               (unsigned long long)m.verts, double(m.d1) / m.verts, double(m.share) / m.verts,
               (unsigned long long)m.vis[0], (unsigned long long)m.vis[1], (unsigned long long)m.vis[2]);
  }
}

uint64_t ticks() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return static_cast<uint64_t>(t.QuadPart);
}

void lamp_key() {
  const LONG v = InterlockedXor(&g_lamp_on, 1) ^ 1;
  CORE_LOG("lamp_pixel: %s (key)", v ? "on" : "off");
}

void soft_key() {
  const LONG v = InterlockedXor(&g_soft_on, 1) ^ 1;
  CORE_LOG("char_light: soft model light %s (key)", v ? "on" : "off");
}

// Relight the output of one main-draw call: compare with the replica (meter), then write the soft color.
void relight(const uint8_t* ctx, const uint8_t* piece, uint8_t* out, uint32_t n) {
  namespace ml = core::model_light;
  const bool soft = soft_active() || g_lamp_call;  // a lamp call writes the base (replica without lights)
  if (!soft && !g_meter) return;
  ml::Model m;
  std::memcpy(&m, ctx + kCtxAdd, ml::kModelFloats);  // +0x624..+0x663
  m.lights = reinterpret_cast<const ml::Light*>(ctx + kCtxLights);
  m.nlights = rd<uint32_t>(ctx, kCtxLightCount);
  const uint8_t* src = rd<const uint8_t*>(piece, kPieceVerts);
  if (m.nlights > kMaxLights || !src) {
    ++g_skip_calls;
    return;
  }
  ++g_relit_calls;
  if (g_meter) {
    float amb = 0;
    for (int c = 0; c < 3; ++c) amb = std::max(amb, m.grid[c] * m.obj[c] + m.add[c]);
    ++g_hist_amb[bin_of(amb)];
  }
  if (soft && !g_meter && g_memo_on && g_soft_memo) {
    const ml::Soft sn = write_soft();
    if (g_lamp_call) m.nlights = 0;
    if (g_memo_check) memo_note_csr();
    const float sk[5] = {sn.on ? 1.0f : 0.0f, sn.knee, sn.atten, sn.ambient, sn.lights};
    const core::InputMemo::Span key[] = {{&m, ml::kModelFloats},
                                         {&m.nlights, sizeof m.nlights},
                                         {m.lights, m.nlights * sizeof(ml::Light)},
                                         {sk, sizeof sk},
                                         {src, size_t(n) * kSrcStride}};
    bool hit = false;
    uint32_t* mo = g_soft_memo->get(memo_id(ctx, src), key, 5, n, hit);
    for (uint32_t i = 0; i < n; ++i) {
      uint8_t* v = out + size_t(i) * kVertStride;
      if (!hit || g_memo_check) {
        const uint8_t* sv = src + size_t(i) * kSrcStride;
        float pos[3], nor[3];
        std::memcpy(pos, sv + kSrcPos, sizeof pos);
        std::memcpy(nor, sv + kSrcNormal, sizeof nor);
        const ml::Result r = ml::light(m, pos, nor, sn);
        const uint32_t c = uint32_t(r.b) | uint32_t(r.g) << 8 | uint32_t(r.r) << 16;
        if (!hit) {
          mo[i] = c;
        } else {
          ++g_memo_checked;
          if (mo[i] != c && g_memo_bad++ < 10)
            CORE_LOG("char_shadow: light memo check: plain vertex %u stored %06x now %06x mxcsr %08x", i, mo[i], c,
                     _mm_getcsr());
        }
      }
      v[0x10] = uint8_t(mo[i]), v[0x11] = uint8_t(mo[i] >> 8), v[0x12] = uint8_t(mo[i] >> 16);
    }
    g_soft_verts += n;
    return;
  }
  const ml::Soft stock{};
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* sv = src + size_t(i) * kSrcStride;
    uint8_t* v = out + size_t(i) * kVertStride;
    float pos[3], nor[3];
    std::memcpy(pos, sv + kSrcPos, sizeof pos);
    std::memcpy(nor, sv + kSrcNormal, sizeof nor);
    if (g_meter) {
      const ml::Result r = ml::light(m, pos, nor, stock);
      ++g_cmp_verts;
      if (r.clipped) ++g_clip_verts;
      ++g_hist_vert[bin_of(std::max({r.rgb[0], r.rgb[1], r.rgb[2]}))];
      const int d = std::max({std::abs(int(r.b) - v[0x10]), std::abs(int(r.g) - v[0x11]), std::abs(int(r.r) - v[0x12])});
      if (d) {
        ++g_cmp_bad;
        if (uint64_t(d) > g_cmp_bad_max) g_cmp_bad_max = d;
        if (g_bad_lines < 20) {
          ++g_bad_lines;
          CORE_LOG("char_light: replica mismatch: engine %02x%02x%02x ours %02x%02x%02x (%.4f %.4f %.4f) n %.4f %.4f "
                   "%.4f vis %.4f lights %u",
                   v[0x12], v[0x11], v[0x10], r.r, r.g, r.b, r.rgb[0], r.rgb[1], r.rgb[2], nor[0], nor[1], nor[2],
                   m.sun_vis, m.nlights);
        }
      }
    }
    if (soft) {
      ml::Model mw = m;
      if (g_lamp_call) mw.nlights = 0;
      const ml::Result r = ml::light(mw, pos, nor, write_soft());
      v[0x10] = r.b, v[0x11] = r.g, v[0x12] = r.r;
      ++g_soft_verts;
    }
  }
}

// Model vertices made by us (F5.5ib5b, [Debug] ModelVerts: 0 the engine, 1 ours, 2 both compared): a call whose colors
// come from relight or shade_fast needs only the positions, the object alpha and the u/v function from the engine,
// which also lights every vertex again (43 against 5-10 ns per vertex; core/model_verts.h, same bytes).
constexpr size_t kCtxMorph = 0x460, kCtxAlpha = 0x67c;  // 0x460: blend toward a second piece (the engine's own path)
constexpr uintptr_t kUvNone = 0x38050, kUvChrome = 0x38060, kUvLight = 0x380d0;  // read context and source normal only
std::vector<uint8_t> g_ours_buf;

bool our_verts(uint8_t* ctx, uint8_t* piece, uint8_t* out, void* cb, int a5, uint32_t n) {
  namespace mv = core::model_verts;
  const uintptr_t uv = reinterpret_cast<uintptr_t>(cb) - g_ren_base;
  if (uv != kUvNone && uv != kUvChrome && uv != kUvLight) return ++g_ours_kept[0], false;
  if (rd<uint32_t>(ctx, kCtxMorph)) return ++g_ours_kept[1], false;
  uint16_t cw = 0;
  __asm fnstcw cw
  const int pc = cw >> 8 & 3;  // x87 precision: 0 = 24 bits, 2 = 53, 3 = 64
  if (pc != 0 && pc != 2) return ++g_ours_kept[2], false;
  const uint8_t* src = rd<const uint8_t*>(piece, kPieceVerts);
  const auto* nodes = reinterpret_cast<const uint8_t*>(a5);
  const uint8_t alpha = ctx[kCtxAlpha];
  const auto none = [](const uint8_t*, uint8_t*) {};
  using UvFn = void(__fastcall*)(uint8_t*, const uint8_t*, uint8_t*);
  const auto call = [&](const uint8_t* s, uint8_t* o) { reinterpret_cast<UvFn>(cb)(ctx, s, o); };
  if (pc == 0) {
    if (uv == kUvNone) mv::positions<mv::Precision::single>(src, n, nodes, alpha, out, none);
    else mv::positions<mv::Precision::single>(src, n, nodes, alpha, out, call);
  } else {
    if (uv == kUvNone) mv::positions<mv::Precision::twice>(src, n, nodes, alpha, out, none);
    else mv::positions<mv::Precision::twice>(src, n, nodes, alpha, out, call);
  }
  ++g_ours_calls;
  g_ours_verts += n;
  return true;
}

// Every output field but the color, which the caller writes for all n vertices.
void make_verts(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5, uint32_t n) {
  if (g_verts_mode == 0) return g_orig(ctx, edx, piece, a2, out, cb, a5);
  if (g_verts_mode == 1) {
    if (!our_verts(ctx, piece, out, cb, a5, n)) g_orig(ctx, edx, piece, a2, out, cb, a5);
    return;
  }
  // Check: ours into a copy of the output, then the engine; all bytes but the color must be equal.
  g_ours_buf.assign(out, out + size_t(n) * kVertStride);
  const bool made = our_verts(ctx, piece, g_ours_buf.data(), cb, a5, n);
  g_orig(ctx, edx, piece, a2, out, cb, a5);
  if (!made) return;
  g_ours_checked += n;
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t *e = out + size_t(i) * kVertStride, *o = g_ours_buf.data() + size_t(i) * kVertStride;
    if (!std::memcmp(e, o, 0x10) && !std::memcmp(e + 0x13, o + 0x13, kVertStride - 0x13)) continue;
    if (g_ours_bad++ < 10)
      CORE_LOG("model_verts: vertex %u of %u differs: engine %.9g %.9g %.9g %.9g ours %.9g %.9g %.9g %.9g", i, n,
               rd<float>(e, 0), rd<float>(e, 4), rd<float>(e, 8), rd<float>(e, 12), rd<float>(o, 0), rd<float>(o, 4),
               rd<float>(o, 8), rd<float>(o, 12));
  }
}

void engine_call(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5, uint32_t n,
                 bool main_call) {
  // relight writes every color of a main call under these conditions; without one of them the engine's color is needed.
  const bool colors_ours = main_call && (soft_active() || g_lamp_call) && !g_meter &&
                           rd<uint32_t>(ctx, kCtxLightCount) <= kMaxLights && rd<const uint8_t*>(piece, kPieceVerts);
  if (colors_ours) make_verts(ctx, edx, piece, a2, out, cb, a5, n);
  else {
    ++g_ours_kept[3];
    g_orig(ctx, edx, piece, a2, out, cb, a5);
  }
  if (main_call) relight(ctx, piece, out, n);
}

void share_stats(const uint8_t* out, uint32_t n) {
  const int c = g_cur_cls;
  uint64_t sd1 = 0, ssh = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* v = out + size_t(i) * kVertStride;
    const uint32_t d1 = std::max({v[0x10], v[0x11], v[0x12]});
    const uint32_t sh = std::max({v[kVertSpec], v[kVertSpec + 1], v[kVertSpec + 2]});
    sd1 += d1;
    ssh += sh;
    const uint32_t pct = d1 ? sh * 100 / d1 : 0;
    ++g_sh_hist[c][pct < 5 ? 0 : pct < 15 ? 1 : pct < 30 ? 2 : pct < 50 ? 3 : 4];
  }
  g_sh_verts[c] += n;
  g_sh_d1[c] += sd1;
  g_sh_share[c] += ssh;
  if (g_cur_ctx) {
    const void* md = rd<const void*>(g_cur_ctx, kCtxModel);
    int k = 0;
    while (k < g_sh_model_n && g_sh_models[k].model != md) ++k;
    if (k == g_sh_model_n && k < 48) {
      g_sh_models[k] = {md, c, 0, 0, 0, {0, 0, 0}, ""};
      model_name(g_cur_ctx, g_sh_models[k].name, sizeof g_sh_models[k].name);
      ++g_sh_model_n;
    }
    if (k < g_sh_model_n) {
      g_sh_models[k].verts += n;
      g_sh_models[k].d1 += sd1;
      g_sh_models[k].share += ssh;
      const float vis = rd<float>(g_cur_ctx, kCtxSunVis);
      ++g_sh_models[k].vis[vis <= 0.0f ? 0 : vis >= 1.0f ? 2 : 1];
    }
  }
}

void note_shaded(uint8_t* out, uint32_t n, uint64_t t0) {
  g_shaded.add(out, size_t(n) * kVertStride);
  ++g_shade_calls;
  g_shade_verts += n;
  if (g_share_stats) share_stats(out, n);
  g_shade_ticks += ticks() - t0;
}

// Soft light on (CharLight=1): the engine's diffuse is replaced by our replica anyway, so the engine runs once (for
// every other output field) and the replica gives both colors (visibility 0 and 1). The double engine call made
// props as receivers cost ~1.1 ms per frame on Teste Sol (runs f55_ts_all4 vs f55_ts_norecv2). False: not possible
// (too many lights, no source vertices), the caller takes the slow way.
bool shade_fast(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5, uint32_t n) {
  namespace ml = core::model_light;
  const uint64_t t0 = ticks();
  ml::Model m;
  std::memcpy(&m, ctx + kCtxAdd, ml::kModelFloats);
  m.lights = reinterpret_cast<const ml::Light*>(ctx + kCtxLights);
  m.nlights = rd<uint32_t>(ctx, kCtxLightCount);
  const uint8_t* src = rd<const uint8_t*>(piece, kPieceVerts);
  if (m.nlights > kMaxLights || !src) return false;
  make_verts(ctx, edx, piece, a2, out, cb, a5, n);
  ++g_relit_calls;
  const ml::Soft soft = write_soft();
  if (g_lamp_call) m.nlights = 0;
  if (g_memo_check) memo_note_csr();
  // Memo (g_memo_on): colors without alpha, visibility 0 then 1, per vertex; the key is every replica input.
  uint32_t* mo = nullptr;
  bool hit = false;
  if (g_memo_on && g_pair_memo) {
    const float sk[5] = {soft.on ? 1.0f : 0.0f, soft.knee, soft.atten, soft.ambient, soft.lights};
    const core::InputMemo::Span key[] = {{&m, ml::kModelFloats},
                                         {&m.nlights, sizeof m.nlights},
                                         {m.lights, m.nlights * sizeof(ml::Light)},
                                         {sk, sizeof sk},
                                         {src, size_t(n) * kSrcStride}};
    mo = g_pair_memo->get(memo_id(ctx, src), key, 5, size_t(n) * 2, hit);
  }
  for (uint32_t i = 0; i < n; ++i) {
    uint8_t* v = out + size_t(i) * kVertStride;
    uint32_t c0, c1;
    if (hit && !g_memo_check) {
      c0 = mo[2 * i], c1 = mo[2 * i + 1];
    } else {
      const uint8_t* sv = src + size_t(i) * kSrcStride;
      float pos[3], nor[3];
      std::memcpy(pos, sv + kSrcPos, sizeof pos);
      std::memcpy(nor, sv + kSrcNormal, sizeof nor);
      ml::Result r0, r1;
      if (!ml::light_pair(m, pos, nor, soft, r0, r1)) {
        m.sun_vis = 0.0f;
        r0 = ml::light(m, pos, nor, soft);
        m.sun_vis = 1.0f;
        r1 = ml::light(m, pos, nor, soft);
      }
      c0 = uint32_t(r0.r) << 16 | uint32_t(r0.g) << 8 | r0.b;
      c1 = uint32_t(r1.r) << 16 | uint32_t(r1.g) << 8 | r1.b;
      if (hit) {
        ++g_memo_checked;
        if (mo[2 * i] != c0 || mo[2 * i + 1] != c1) {
          if (g_memo_bad++ < 10)
            CORE_LOG("char_shadow: light memo check: shaded vertex %u stored %06x %06x now %06x %06x mxcsr %08x", i,
                     mo[2 * i], mo[2 * i + 1], c0, c1, _mm_getcsr());
        }
        c0 = mo[2 * i], c1 = mo[2 * i + 1];
      } else if (mo) {
        mo[2 * i] = c0, mo[2 * i + 1] = c1;
      }
    }
    const uint32_t a = uint32_t(v[0x13]) << 24;
    const uint32_t d0 = a | c0;
    const uint32_t d1 = a | c1;
    std::memcpy(v + 0x10, &d1, 4);
    const uint32_t sp = core::sun_rule::receiver_share(d0, d1, rd<uint32_t>(v, kVertSpec));
    std::memcpy(v + kVertSpec, &sp, 4);
  }
  g_soft_verts += n;
  note_shaded(out, n, t0);
  return true;
}

// The main draw's call for an object with a tile: lit twice (visibility 0, then 1), engine value put back.
void shade_slow(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5, uint32_t n);


void shade_call(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5, uint32_t n) {
  if (((soft_active() && !g_meter) || g_lamp_call) && shade_fast(ctx, edx, piece, a2, out, cb, a5, n)) {
    if (!g_check) return;
    if (g_lamp_call) return;  // the slow way has the lights in the vertices: nothing to compare
    g_check_buf.assign(out, out + size_t(n) * kVertStride);
    shade_slow(ctx, edx, piece, a2, out, cb, a5, n);
    ++g_check_calls;
    for (uint32_t i = 0; i < n; ++i)
      if (std::memcmp(out + size_t(i) * kVertStride + 0x10, g_check_buf.data() + size_t(i) * kVertStride + 0x10, 8)) {
        if (!g_check_bad++)
          CORE_LOG("char_shadow: fast/slow mismatch vertex %u: fast %08x %08x slow %08x %08x", i,
                   rd<uint32_t>(g_check_buf.data() + size_t(i) * kVertStride, 0x10),
                   rd<uint32_t>(g_check_buf.data() + size_t(i) * kVertStride, 0x14), rd<uint32_t>(out + size_t(i) * kVertStride, 0x10),
                   rd<uint32_t>(out + size_t(i) * kVertStride, 0x14));
      }
    return;
  }
  shade_slow(ctx, edx, piece, a2, out, cb, a5, n);
}

void shade_slow(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5, uint32_t n) {
  const uint64_t t0 = ticks();
  float vis;
  std::memcpy(&vis, ctx + kCtxSunVis, 4);
  const float zero = 0.0f, one = 1.0f;
  std::memcpy(ctx + kCtxSunVis, &zero, 4);
  engine_call(ctx, edx, piece, a2, out, cb, a5, n, true);
  if (g_d0.size() < n) g_d0.resize(n);
  for (uint32_t i = 0; i < n; ++i) g_d0[i] = rd<uint32_t>(out + size_t(i) * kVertStride, 0x10);
  std::memcpy(ctx + kCtxSunVis, &one, 4);
  engine_call(ctx, edx, piece, a2, out, cb, a5, n, true);
  std::memcpy(ctx + kCtxSunVis, &vis, 4);
  for (uint32_t i = 0; i < n; ++i) {
    uint8_t* v = out + size_t(i) * kVertStride;
    const uint32_t sp = core::sun_rule::receiver_share(g_d0[i], rd<uint32_t>(v, 0x10), rd<uint32_t>(v, kVertSpec));
    std::memcpy(v + kVertSpec, &sp, 4);
  }
  note_shaded(out, n, t0);
}

void note_seen(const uint8_t* ctx, const void* obj) {
  for (int i = 0; i < g_seen_n; ++i)
    if (g_seen[i].obj == obj) return;
  if (g_seen_n >= 32) return;
  g_seen[g_seen_n++] = {obj, rd<const uint8_t*>(ctx, kCtxModel), rd<float>(ctx, kCtxSunVis)};
}

bool is_edge(float v) { return v > 0.02f && v < 0.98f; }

// The party light (F5.6d3) as one more light of a model's set, in model space: at the eye (engine view matrix) lowered
// by drop, its own falloff (pad = atten + 1), color divided by the set's scale (the party strength is its own).
// False: no room, model in camera space, no transform or view.
bool party_to_set(const uint8_t* ctx, const ddraw11::PartyLight& pl, core::lamp_light::Set& set) {
  namespace ll = core::lamp_light;
  namespace pp = core::party_light;
  const int n = static_cast<int>(set.count);
  if (n >= ll::kSetLights || !g_ren_base || set.scale <= 0.0f) return false;
  const uint8_t* obj = rd<const uint8_t*>(ctx, kCtxObject);
  if (!obj || (rd<uint32_t>(obj, kObjFlags) & 0x40)) return false;
  float view[16], m[16], eye[3], p[3];
  std::memcpy(view, reinterpret_cast<const void*>(g_ren_base + kViewRva + kViewMatrix), sizeof view);
  std::memcpy(m, ctx + kCtxXform, sizeof m);
  pp::eye_of_view(view, eye);
  eye[1] -= pl.drop;
  if (!pp::to_model(m, eye, p)) return false;
  ll::Light& o = set.l[n];
  std::memcpy(o.pos, p, sizeof o.pos);
  o.r2 = pl.radius * pl.radius;
  o.inv_r2 = 1.0f / o.r2;
  for (int k = 0; k < 3; ++k) o.color[k] = pl.color[k] * 255.0f / set.scale;
  const float len = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
  for (int k = 0; k < 3; ++k) o.dir[k] = len > 1e-6f ? p[k] / len : 0.0f;
  o.pad = pl.atten + 1.0f;
  set.count = static_cast<float>(n + 1);
  ++g_party_sets;
  return true;
}

// Lamps of the models drawn (F5.6j2c, with [Debug] LampPick=1): once per object and cube state, its base light and each
// lamp's distance, light at the model's center by the pixel falloff (0..255, facing it) and cube.
void lamp_model_log(const uint8_t* ctx, const uint8_t* obj, const float xf[16], const core::lamp_light::Set& set, uint32_t nl) {
  namespace ll = core::lamp_light;
  uint32_t state = 0;
  for (uint32_t i = 0; i < nl; ++i) state = state * 2 + (set.l[i].pad < 0 ? 1 : 0);
  const auto it = g_lamp_models.find(obj);
  if (it != g_lamp_models.end() && it->second == state) return;
  g_lamp_models[obj] = state;
  --g_lamp_models_left;
  char nm[64];
  model_name(ctx, nm, sizeof nm);
  const float at[3] = {rd<float>(ctx, kCtxPos), rd<float>(ctx, kCtxPos + 4), rd<float>(ctx, kCtxPos + 8)};
  std::string s;
  for (uint32_t i = 0; i < nl; ++i) {
    float wp[3], unused[3];
    core::lamp_view::to_world(xf, set.l[i].pos, wp);
    const float d = std::sqrt((wp[0] - at[0]) * (wp[0] - at[0]) + (wp[1] - at[1]) * (wp[1] - at[1]) + (wp[2] - at[2]) * (wp[2] - at[2]));
    const float s2 = core::lamp_view::entry_to_model(xf, wp, unused), r = std::sqrt(set.l[i].r2 * s2);
    const float q = d * d / (r * r), w = (std::max)(0.0f, 1.0f - q * q);
    char b[160];
    std::snprintf(b, sizeof b, "; lamp %.0f %.0f %.0f r %.0f dist %.0f light %.0f cube %d", wp[0], wp[1], wp[2],
                  r, d, set.l[i].color[0] * set.scale * w * w / (1 + set.atten * q),
                  set.l[i].pad < 0 ? static_cast<int>(-set.l[i].pad - 0.5f) : -1);
    s += b;
  }
  CORE_LOG("lamp_model: \"%s\" at %.0f %.0f %.0f grid %.0f add %.0f%s", nm, at[0], at[1], at[2], rd<float>(ctx, kCtxGrid),
           rd<float>(ctx, kCtxAdd), s.c_str());
}

// A main-draw call that takes the lamps per pixel (F5.6d2): the model's lights become one set; false = lit as
// before (lamps off, sun pass, no lights, too many, no source vertices, table full).
bool lamp_begin(const uint8_t* ctx, const uint8_t* piece, float* set_out) {
  namespace ll = core::lamp_light;
  if (!lamp_active() || sun_view::in_pass()) return false;
  const uint32_t nl = rd<uint32_t>(ctx, kCtxLightCount);
  const ddraw11::PartyLight party = ddraw11::party_light();
  const bool with_party = party.on && party.radius > 0;
  if (nl == 0 && !with_party) return false;
  if (nl > uint32_t(ll::kSetLights) || !rd<const uint8_t*>(piece, kPieceVerts)) {
    ++g_lamp_skip;
    return false;
  }
  ll::Set set = g_lamp_tpl;
  const auto* lights = reinterpret_cast<const core::model_light::Light*>(ctx + kCtxLights);
  std::memcpy(set.obj, ctx + kCtxAdd + offsetof(core::model_light::Model, obj), sizeof set.obj);
  set.count = static_cast<float>(nl);
  for (uint32_t i = 0; i < nl; ++i) {
    const core::model_light::Light& l = lights[i];
    ll::Light& o = set.l[i];
    std::memcpy(o.pos, l.pos, sizeof o.pos);
    o.inv_r2 = l.inv_r2;
    std::memcpy(o.color, l.color, sizeof o.color);
    o.r2 = l.r2;
    std::memcpy(o.dir, l.dir, sizeof o.dir);
    o.pad = 0;
  }
  // Lamp shadows on models (F5.6j2a, D498): a map lamp with a cube (sun_view::lamp_cube, world position from the
  // object transform) is named in pad as -1 - cube; the pixel shader shades that light by the cube and its tiles.
  {
    const bool cubes = sun_view::lamp_cubes_on();
    const uint8_t* obj = rd<const uint8_t*>(ctx, kCtxObject);
    if (obj && !(rd<uint32_t>(obj, kObjFlags) & 0x40)) {
      float xf[16];
      std::memcpy(xf, ctx + kCtxXform, sizeof xf);
      for (uint32_t i = 0; i < nl; ++i) {
        float wp[3];
        // A scaled model: the lamp where it is, its radius in model units (the engine's entry is off by the scale squared).
        const float s2 = core::lamp_view::entry_to_model(xf, lights[i].pos, set.l[i].pos);
        if (s2 != 1.0f) set.l[i].r2 = lights[i].r2 / s2, set.l[i].inv_r2 = lights[i].inv_r2 * s2;
        core::lamp_view::to_world(xf, set.l[i].pos, wp);
        if (!cubes) continue;
        const int c = sun_view::lamp_cube(wp, lights[i].r2 > 0 ? std::sqrt(lights[i].r2) : 0.0f);
        if (c >= 0) set.l[i].pad = -1.0f - static_cast<float>(c);
        ++g_lamp_named[c >= 0 ? 1 : 0];
      }
      if (g_lamp_models_left > 0) lamp_model_log(ctx, obj, xf, set, nl);
    }
  }
  if (with_party && !party_to_set(ctx, party, set)) {
    ++g_party_skip;
    if (nl == 0) return false;
  }  const int id = ddraw11::lamp_add_set(set);
  if (id < 0) {
    ++g_lamp_skip;
    return false;
  }
  *set_out = static_cast<float>(id);
  return true;
}

void lamp_note(const uint8_t* piece, const uint8_t* out, uint32_t n, float set) {
  const uintptr_t lo = reinterpret_cast<uintptr_t>(out);
  if (g_lamp_ranges.size() < 8192)
    core::write_ranges::add(g_lamp_ranges, {lo, lo + size_t(n) * kVertStride, rd<const uint8_t*>(piece, kPieceVerts), set},
                            kVertStride, kSrcStride);
}
void lamp_end(const uint8_t* piece, const uint8_t* out, uint32_t n, float set) {
  lamp_note(piece, out, n, set);
  ++g_lamp_calls;
  g_lamp_any = true;
}

void __fastcall light_detour(uint8_t* ctx, void* edx, uint8_t* piece, int a2, uint8_t* out, void* cb, int a5) {
  const uint32_t n = rd<uint32_t>(piece, kPieceCount);
  const bool is_main = reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_main_ret;
  // Mirror props meter (F5.7h2b1): the call's final colors, after every change below (declared first: runs last).
  struct PropsNote {
    const uint8_t *ctx, *piece, *out;
    uint32_t n;
    bool main, lamp = false;
    uint64_t t0;
    float set = -1.0f;
    ~PropsNote() {
      if (t0) mirror_props::note_light(ctx, piece, out, n, main, lamp, ticks() - t0, set);
    }
  } props_note{ctx, piece, out, n, is_main, false, mirror_props::on() ? ticks() : 0};
  // Grid light from behind walls taken out for this call (F5.6i, D457); not for full-bright objects (flag 0x200) nor
  // scenes without a world (menus).
  struct GridKeep {
    uint8_t* at = nullptr;
    float v[3];
    ~GridKeep() {
      if (at) std::memcpy(at, v, 12);
    }
  } grid_keep;
  if (is_main && g_world_ptr && *g_world_ptr) {
    const auto* ob = rd<const uint8_t*>(ctx, kCtxObject);
    const float at[3] = {rd<float>(ctx, kCtxPos), rd<float>(ctx, kCtxPos + 4), rd<float>(ctx, kCtxPos + 8)};
    float keep[3];
    if (ob && !(rd<uint32_t>(ob, 0x88) & 0x200) && dark_models::share(ob, at, keep)) {
      grid_keep.at = ctx + kCtxGrid;
      std::memcpy(grid_keep.v, grid_keep.at, 12);
      const float cut[3] = {grid_keep.v[0] * keep[0], grid_keep.v[1] * keep[1], grid_keep.v[2] * keep[2]};
      std::memcpy(grid_keep.at, cut, 12);
    }
  }
  float lamp_set = -1.0f;
  g_lamp_call = is_main && lamp_begin(ctx, piece, &lamp_set);
  props_note.lamp = g_lamp_call;
  props_note.set = g_lamp_call ? lamp_set : -1.0f;
  struct LampDone {
    const uint8_t *piece, *out;
    uint32_t n;
    float set;
    ~LampDone() {
      if (g_lamp_call) lamp_end(piece, out, n, set);
      else if (lamp_active()) lamp_note(piece, out, n, -1.0f);  // a call without lamps overwrote this range
      g_lamp_call = false;
    }
  } lamp_done{piece, out, n, lamp_set};
  if (is_main && g_pass_vis_keep && sun_view::in_pass()) {
    float v;
    if (sun_view::main_vis(rd<const void*>(ctx, kCtxObject), &v)) {
      g_pass_vis_changed += rd<float>(ctx, kCtxSunVis) != v;
      std::memcpy(ctx + kCtxSunVis, &v, 4);
      ++g_pass_vis_kept;
    }
  }
  const bool main_call = g_shade && is_main;
  const void* obj = main_call ? rd<const void*>(ctx, kCtxObject) : nullptr;
  if (main_call && sun_view::has_tile(obj)) note_seen(ctx, obj);
  if (is_main) sun_view::note_main_draw(rd<const void*>(ctx, kCtxObject), rd<float>(ctx, kCtxSunVis));
  if (is_main && !sun_view::in_pass() && !water_mirror::in_pass()) skin_tiles::note_main(ctx, piece);
  if (is_main) {
    const float at[3] = {rd<float>(ctx, kCtxPos), rd<float>(ctx, kCtxPos + 4), rd<float>(ctx, kCtxPos + 8)};
    const uint8_t* lobj = rd<const uint8_t*>(ctx, kCtxObject);
    float xf[16];
    std::memcpy(xf, ctx + kCtxXform, sizeof xf);
    if (lobj && !(rd<uint32_t>(lobj, kObjFlags) & 0x40))  // 0x40: model in camera space (no world transform)
      sun_view::note_main_lamps(lobj, at, xf, ctx + kCtxLights, rd<uint32_t>(ctx, kCtxLightCount));
  }
  // The engine's own sun visibility 0 (indoors, tavern tables: run f55_mesa_vis2) means the stock image has no sun
  // on the model: it keeps the engine light and no share (D214), or the model shade would darken it again.
  const bool shaded_call =
      main_call && rd<float>(ctx, kCtxSunVis) > 0.0f && (sun_view::char_tile(obj) || sun_view::prop_receiver(obj));
  if (main_call) sun_view::note_receiver(obj, rd<float>(ctx, kCtxSunVis), shaded_call);
  const uint64_t t_call = skin_proof::on() ? ticks() : 0;
  if (shaded_call) {
    g_cur_ctx = ctx;
    g_cur_cls = sun_view::char_tile(obj) ? 0 : 1;
    shade_call(ctx, edx, piece, a2, out, cb, a5, n);
    g_cur_ctx = nullptr;
  } else {
    const uint64_t t0 = g_shade ? ticks() : 0;
    engine_call(ctx, edx, piece, a2, out, cb, a5, n, is_main);
    if (g_shade) {
      for (uint32_t i = 0; i < n; ++i) {
        uint8_t* s = out + size_t(i) * kVertStride + kVertSpec;
        s[0] = s[1] = s[2] = 0;  // RGB (little endian B, G, R); alpha kept
      }
      ++g_plain_calls;
      g_plain_ticks += ticks() - t0;
    }
  }
  if (skin_proof::on())
    skin_proof::note(ctx, piece, out, reinterpret_cast<const float*>(a5), n, is_main, sun_view::in_pass(),
                     ticks() - t_call);
  if (g_meter && g_shade) {
    const void* md = rd<const void*>(ctx, kCtxModel);
    const bool shaded = main_call && rd<float>(ctx, kCtxSunVis) > 0.0f &&
                        (sun_view::char_tile(obj) || sun_view::prop_receiver(obj));
    const uintptr_t lo = reinterpret_cast<uintptr_t>(out);
    if (g_writes.size() < 16384) g_writes.push_back({lo, lo + size_t(n) * kVertStride, md, shaded});
    g_last_md = md;
  }
  if (!g_meter && !g_mark) return;
  ++g_calls;
  g_verts += n;
  const float vis = rd<float>(ctx, kCtxSunVis);
  if (vis <= 0.0f) ++g_vis0;
  else if (vis >= 1.0f) ++g_vis1;
  else ++g_vis_mid;
  uint32_t first_other = 0;
  for (uint32_t i = 0; i < n; ++i) {
    uint8_t* s = out + size_t(i) * kVertStride + kVertSpec;
    uint32_t spec;
    std::memcpy(&spec, s, 4);
    if (spec == 0) ++g_spec_zero;
    else {
      ++g_spec_other;
      if (!first_other) first_other = spec;
    }
    if (g_mark) {
      spec = (spec & 0xff000000u) | ddraw11::kSpecMarker;
      std::memcpy(s, &spec, 4);
    }
  }
  if (g_samples < 40 && (g_calls % 97) == 1) {
    ++g_samples;
    char nm[64];
    model_name(ctx, nm, sizeof nm);
    const uint32_t d0 = n ? rd<uint32_t>(out, 0x10) : 0, s0 = n ? rd<uint32_t>(out, kVertSpec) : 0;
    CORE_LOG("char_light: sample \"%s\" verts %u sun vis %.3f first diffuse %08x specular %08x (first non-zero "
             "specular %08x)", nm, n, vis, d0, s0, first_other);
  }
  if (g_calls % kLogEvery == 0) summary("so far");
}

// Writer trace of one emitted vertex (meter only): the latest light call of the frame whose output holds the source.
void trace_emit(uintptr_t a, bool ours, uint32_t sp) {
  ++g_tr_emits;
  const Write* w = nullptr;
  for (size_t i = g_writes.size(); i-- > 0;)
    if (a >= g_writes[i].lo && a < g_writes[i].hi) {
      w = &g_writes[i];
      break;
    }
  const bool share = ours && (sp & 0x00ffffffu);
  if (!w) {
    ++g_tr_nowriter;
    if (sp & 0x00ffffffu) ++g_tr_nowriter_spec;
    return;
  }
  // The latest call for the model being drawn: is the source inside its own output?
  const Write* own = nullptr;
  for (size_t i = g_writes.size(); i-- > 0;)
    if (g_writes[i].md == g_last_md) {
      own = &g_writes[i];
      break;
    }
  if (w->md == g_last_md) {
    if (!share) return;
    const bool aligned = (a - w->lo) % kVertStride == 0;
    if (w->shaded && aligned) return;
    ++g_tr_stale;  // a share passed although the latest writer is plain or the source is not one of its vertices
    if (g_tr_lines < 30) {
      ++g_tr_lines;
      char drawn[48];
      data_name(static_cast<const uint8_t*>(g_last_md), drawn, sizeof drawn);
      CORE_LOG("char_shadow: stale share: \"%s\" source %p in its %s call %p..%p (offset %u bytes) spec %08x", drawn,
               reinterpret_cast<void*>(a), w->shaded ? "shaded" : "plain", reinterpret_cast<void*>(w->lo),
               reinterpret_cast<void*>(w->hi), static_cast<unsigned>(a - w->lo), sp);
    }
    return;
  }
  ++g_tr_foreign;
  if (share) ++g_tr_foreign_share;
  if (own && a >= own->hi) ++g_tr_beyond;
  if (g_tr_lines < 30 && share) {
    ++g_tr_lines;
    char drawn[48], writer[48];
    data_name(static_cast<const uint8_t*>(g_last_md), drawn, sizeof drawn);
    data_name(static_cast<const uint8_t*>(w->md), writer, sizeof writer);
    CORE_LOG("char_shadow: foreign share: drawing \"%s\" (own out %p..%p) source %p written by \"%s\" (%s, %p..%p) "
             "spec %08x", drawn, own ? reinterpret_cast<void*>(own->lo) : nullptr,
             own ? reinterpret_cast<void*>(own->hi) : nullptr, reinterpret_cast<void*>(a), writer,
             w->shaded ? "shaded" : "plain", reinterpret_cast<void*>(w->lo), reinterpret_cast<void*>(w->hi), sp);
  }
}

// The side vertex of an emitted draw vertex whose source lies in a lamp call's output (F5.6d2).
// The side vertex of a vertex (F5.6d2): one of a lamp call's outputs (from its source vertex), else one the store
// holds (a draw vertex), or the last clipper output. 0 = none, 1 = from a call, 2 = from the store, 3 = clipper.
int lamp_side(const uint8_t* v, core::lamp_light::Side& side) {
  const uintptr_t a = reinterpret_cast<uintptr_t>(v);
  if (a >= g_clip_lo && a < g_clip_hi && (a - g_clip_lo) % kVertStride == 0) {  // the last clipper output
    const size_t i = (a - g_clip_lo) / kVertStride;
    if (!g_clip_has[i]) return 0;
    side = g_clip_side[i];
    return 3;
  }
  const size_t nr = g_lamp_ranges.size();
  // Ranges never overlap (write_ranges::add), so the last hit is still the latest writer when it holds a.
  if (!(g_lamp_last < nr && a >= g_lamp_ranges[g_lamp_last].lo && a < g_lamp_ranges[g_lamp_last].hi)) {
    const int k = core::write_ranges::find(g_lamp_ranges, a);
    if (k < 0) {
      const core::lamp_light::Side* sd = ddraw11::lamp_get(v);
      if (!sd) return 0;
      side = *sd;
      return 2;
    }
    g_lamp_last = static_cast<size_t>(k);
  }
  const LampRange& r = g_lamp_ranges[g_lamp_last];
  if (r.set < 0 || !r.src || (a - r.lo) % kVertStride) return 0;  // written last by a call without lamps
  const uint8_t* sv = r.src + (a - r.lo) / kVertStride * kSrcStride;
  std::memcpy(side.pos, sv + kSrcPos, sizeof side.pos);
  std::memcpy(side.n, sv + kSrcNormal, sizeof side.n);
  side.set = r.set;
  side.w = 1;
  return 1;
}

void lamp_emit(uint8_t* dst, const uint8_t* src) {
  core::lamp_light::Side side;
  const int from = lamp_side(src, side);
  if (!from) return;
  ddraw11::lamp_put(dst, side);
  ++(from == 1 ? g_lamp_emits : g_lamp_clip_emits);
}

template <int I>
void __fastcall emit_detour(uint8_t* dst, const uint8_t* src, const float* uv) {
  g_emit_orig[I](dst, src, uv);
  ++g_emit_calls;
  if (g_lamp_any) lamp_emit(dst, src);
  if (!g_shade && !g_mark) return;  // hooked for the lamps only: the engine's own specular stays
  uint32_t d, sp;
  std::memcpy(&d, dst + kVertSpec, 4);
  std::memcpy(&sp, src + kVertSpec, 4);
  if (g_shade) {  // only sources from this frame's shaded calls carry their share
    const uintptr_t a = reinterpret_cast<uintptr_t>(src);
    // Without a share the answer changes nothing (the draw vertex gets RGB 0 both ways): not looked up.
    const bool ours = (g_meter || (sp & 0x00ffffffu)) && g_shaded.any(src, 1);
    if (g_meter) trace_emit(a, ours, sp);
    if (!ours) sp = 0;
    else if (sp & 0x00ffffffu) {
      ++g_emit_shared;
      ddraw11::add_share_bytes(dst, kVertStride);
    }
  }
  d = (d & 0xff000000u) | (sp & 0x00ffffffu);
  std::memcpy(dst + kVertSpec, &d, 4);
}

// The clipper's output polygon (its own buffer) gets side vertices from the input's (F5.6d2); copies follow them.
void lamp_clip_out(const core::lamp_light::ClipIn* in, int n, uint8_t* out, int count, const uint8_t* src) {
  g_lamp_last_out = out, g_lamp_last_n = count;
  if (out == src || count > 16) return;  // nothing clipped: the input's own vertices are drawn
  for (int i = 0; i < count; ++i) {
    const uint8_t* v = out + size_t(i) * kVertStride;
    float x, y;
    std::memcpy(&x, v, 4);
    std::memcpy(&y, v + 4, 4);
    g_clip_has[i] = core::lamp_light::clip_side(in, n, x, y, 1.0f, g_clip_side[i]);
    g_lamp_clip_out += g_clip_has[i];
  }
  g_clip_lo = reinterpret_cast<uintptr_t>(out);
  g_clip_hi = g_clip_lo + size_t(count) * kVertStride;
}

int __fastcall clip_detour(uint32_t planes, uint8_t** poly, int* count) {
  constexpr int kMaxIn = 16;
  const int n = *count;
  g_clip_out_lo = g_clip_out_hi = 0;  // copies after a polygon this wrapper does not read are not named
  if (n < 1 || n > kMaxIn) {
    g_clip_lo = g_clip_hi = 0;
    return g_clip_orig(planes, poly, count);
  }
  // Side vertices of the input (F5.6d2): the clipper's output gets interpolated ones.
  core::lamp_light::Side lside[kMaxIn];
  core::lamp_light::ClipIn lin[kMaxIn];
  bool lany = false;
  if (g_lamp_any)
    for (int i = 0; i < n; ++i) {
      const uint8_t* v = *poly + size_t(i) * kVertStride;
      std::memcpy(&lin[i].x, v, 4);
      std::memcpy(&lin[i].y, v + 4, 4);
      lin[i].rhw = 1.0f;  // the clipper's space is before the projection: linear weights
      lin[i].side = nullptr;
      if (lamp_side(v, lside[i])) lin[i].side = &lside[i], lany = true;
    }
  g_clip_lo = g_clip_hi = 0;  // inputs read (one may be the last output): forgotten until this call's output
  if (!g_shade) {
    const uint8_t* in0 = *poly;
    const int r = g_clip_orig(planes, poly, count);
    if (r && lany) lamp_clip_out(lin, n, *poly, *count, in0);
    return r;
  }
  core::sun_rule::ClipVert in[kMaxIn];
  const uint8_t* src = *poly;
  for (int i = 0; i < n; ++i) {
    const uint8_t* v = src + size_t(i) * kVertStride;
    std::memcpy(&in[i].x, v, 4);
    std::memcpy(&in[i].y, v + 4, 4);
    std::memcpy(&in[i].spec, v + kVertSpec, 4);
  }
  const bool src_named = ddraw11::share_bytes_overlap(src, size_t(n) * kVertStride);
  g_clip_src_named += src_named;
  const int r = g_clip_orig(planes, poly, count);
  ++g_clip_calls;
  if (g_clip_log > 0) {
    --g_clip_log;
    uint32_t sp0 = 0;
    std::memcpy(&sp0, src + kVertSpec, 4);
    CORE_LOG("char_shadow: clip call: planes %x in %p (%d verts, named %d, spec %08x) -> %p (%d verts) r %d",
             planes, static_cast<const void*>(src), n, src_named ? 1 : 0, sp0,
             static_cast<const void*>(*poly), *count, r);
  }
  g_clip_out_lo = g_clip_out_hi = 0;
  if (r && lany) lamp_clip_out(lin, n, *poly, *count, src);
  if (!r || *poly == src) return r;
  uint8_t* out = *poly;
  // Shaded input: named by the emit wrapper and carrying a share (the polygon buffer is reused by every model, and
  // the emit wrapper writes a 0 share for the others).
  bool src_share = false;
  for (int i = 0; i < n; ++i) src_share = src_share || (in[i].spec & 0x00ffffffu) != 0;
  if (src_named && src_share && g_clip_bytes && *count > 0) {
    g_clip_out_lo = reinterpret_cast<uintptr_t>(out);
    g_clip_out_hi = g_clip_out_lo + size_t(*count) * kVertStride;
    ++g_clip_named;
  } else {
    g_clip_out_lo = g_clip_out_hi = 0;
  }
  for (int i = 0; i < *count; ++i) {
    uint8_t* v = out + size_t(i) * kVertStride;
    float x, y;
    uint32_t sp;
    std::memcpy(&x, v, 4);
    std::memcpy(&y, v + 4, 4);
    std::memcpy(&sp, v + kVertSpec, 4);
    const uint32_t fixed = core::sun_rule::clipped_share(in, n, x, y, sp);
    bool copy = false;
    for (int k = 0; k < n && !copy; ++k) copy = in[k].x == x && in[k].y == y;
    if (!copy) ++g_clip_new;
    if (fixed != sp) {
      ++g_clip_fixed;
      if (g_clip_fix) std::memcpy(v + kVertSpec, &fixed, 4);
    }
  }
  return r;
}

void __fastcall copy_detour(uint8_t* dst, const uint8_t* src) {
  g_copy_orig(dst, src);
  ++g_copy_calls;
  if (g_lamp_any) {
    core::lamp_light::Side side;
    if (lamp_side(src, side)) {
      ddraw11::lamp_put(dst, side);
      ++g_lamp_copies;
    } else {
      float st[4], now[4];
      const int pr = ddraw11::lamp_probe(src, st);
      ++g_lamp_copy_miss[pr];
      if (g_lamp_copy_lines < 12) {
        ++g_lamp_copy_lines;
        std::memcpy(now, src, sizeof now);
        CORE_LOG("lamp_pixel: copy without a side vertex: src %p (last clip out %p n %d) probe %d now %.3f %.3f %.5f "
                 "%.6f stored %.3f %.3f %.5f %.6f", static_cast<const void*>(src), g_lamp_last_out, g_lamp_last_n, pr,
                 now[0], now[1], now[2], now[3], pr ? st[0] : 0.0f, pr ? st[1] : 0.0f, pr ? st[2] : 0.0f,
                 pr ? st[3] : 0.0f);
      }
    }
  }
  const uintptr_t a = reinterpret_cast<uintptr_t>(src);
  if (g_shade && a >= g_clip_out_lo && a < g_clip_out_hi) {
    ddraw11::add_share_bytes(dst, kVertStride);
    ++g_copy_named;
  }
}

// Once per frame (render thread, after the swap): the counter line and a log line for each new edge character.
void edge_frame() {
  int edges = 0, first = -1;
  Seen now_edge[32];
  for (int i = 0; i < g_seen_n; ++i) {
    if (!is_edge(g_seen[i].vis)) continue;
    if (first < 0) first = i;
    now_edge[edges++] = g_seen[i];
    bool was = false;
    for (int j = 0; j < g_prev_edge_n; ++j) was = was || g_prev_edge[j].obj == g_seen[i].obj;
    if (!was && g_edge_lines < kEdgeLinesMax) {
      ++g_edge_lines;
      char nm[64];
      data_name(g_seen[i].model, nm, sizeof nm);
      CORE_LOG("char_shadow: edge \"%s\" obj %p engine vis %.2f (shade %s)", nm, g_seen[i].obj, g_seen[i].vis,
               sun_view::chars_on() ? "on" : "off");
    }
  }
  if (g_seen_n && (g_edge_frames++ % kSeenLogEvery) == 0) {
    char list[400];
    size_t at = 0;
    list[0] = 0;
    for (int i = 0; i < g_seen_n && at + 40 < sizeof list; ++i) {
      char nm[64];
      data_name(g_seen[i].model, nm, sizeof nm);
      const char* b = std::strrchr(nm, '\\');
      at += std::snprintf(list + at, sizeof list - at, "%s%s %.2f", i ? ", " : "", b ? b + 1 : nm, g_seen[i].vis);
    }
    CORE_LOG("char_shadow: tiles %d (edges %d, shade %s): %s", g_seen_n, edges, sun_view::chars_on() ? "on" : "off", list);
  }
  char line[96];
  const char* k = sun_view::chars_key();
  if (first >= 0) {
    char nm[64];
    data_name(g_seen[first].model, nm, sizeof nm);
    const char* base = std::strrchr(nm, '\\');
    std::snprintf(line, sizeof line, "char shadow %s%s%s%s  tiles %d  EDGE %d: %s %.2f", sun_view::chars_on() ? "on" : "off",
                  *k ? " [" : "", k, *k ? "]" : "", g_seen_n, edges, base ? base + 1 : nm, g_seen[first].vis);
  } else {
    std::snprintf(line, sizeof line, "char shadow %s%s%s%s  tiles %d  edge none", sun_view::chars_on() ? "on" : "off",
                  *k ? " [" : "", k, *k ? "]" : "", g_seen_n);
  }
  AcquireSRWLockExclusive(&g_line_lock);
  std::memcpy(g_line, line, sizeof line);
  ReleaseSRWLockExclusive(&g_line_lock);
  std::memcpy(g_prev_edge, now_edge, sizeof(Seen) * edges);
  g_prev_edge_n = edges;
  g_seen_n = 0;
}

void after_swap() {
  g_lamp_ranges.clear();
  g_lamp_last = 0;
  g_lamp_any = false;
  if (g_lamp) ddraw11::lamp_new_frame();
  if (!g_shade) return;
  g_shaded.clear();
  g_writes.clear();
  ddraw11::clear_share_bytes();
  edge_frame();
}
void* const kEmitDetour[] = {reinterpret_cast<void*>(&emit_detour<0>), reinterpret_cast<void*>(&emit_detour<1>),
                                 reinterpret_cast<void*>(&emit_detour<2>)};

void unhook(const char* why) {
  if (g_copy_addr) {
    core::hook::remove(g_copy_addr, "d3d.ren clipped vertex copy (char_light)");
    g_copy_addr = 0;
    g_copy_orig = nullptr;
  }
  if (g_clip_addr) {
    core::hook::remove(g_clip_addr, "d3d.ren screen clipper (char_light)");
    g_clip_addr = 0;
    g_clip_orig = nullptr;
  }
  for (int i = 0; i < 3; ++i)
    if (g_emit_addr[i]) {
      core::hook::remove(g_emit_addr[i], "d3d.ren model vertex emit (char_light)");
      g_emit_addr[i] = 0;
      g_emit_orig[i] = nullptr;
    }
  if (!g_addr) return;
  core::hook::remove(g_addr, "d3d.ren model vertex light (char_light)");
  summary(why);
  g_addr = 0;
  g_orig = nullptr;
  g_world_ptr = nullptr;
}

void on_term() { unhook("renderer Term"); }

}  // namespace

double light_ms() { return double(g_shade_ticks + g_plain_ticks) * g_tick_ms; }

void log_exit() {
  if (g_addr) summary("exit");
}

namespace {

void on_attach(uint8_t*) {
  if (g_pair_memo) g_pair_memo->clear();  // source vertex pointers of a new renderer may reuse old addresses
  if (g_soft_memo) g_soft_memo->clear();
  if (g_addr) {  // d3d.ren went away without Term: its memory may be gone, so it is not touched
    CORE_LOG("char_light: renderer attached again without Term; old hook at %08x left as is", unsigned(g_addr));
    g_addr = 0;
  }
  HMODULE mod = GetModuleHandleA("d3d.ren");
  g_world_ptr = mod ? reinterpret_cast<void* const*>(reinterpret_cast<uintptr_t>(mod) + kWorldRva) : nullptr;
  if (!mod) {
    CORE_LOG("char_light: d3d.ren not loaded at attach");
    return;
  }
  const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
  if (core::hook::install(base + kLightRva, kLightBytes, reinterpret_cast<void*>(&light_detour),
                          reinterpret_cast<void**>(&g_orig), "d3d.ren model vertex light (char_light)"))
    g_addr = base + kLightRva;
  int emits = 0;
  g_main_ret = base + kMainRetRva;
  g_ren_base = base;
  if (g_mark || g_shade || g_lamp)
    for (int i = 0; i < 3; ++i)
      if (core::hook::install(base + kEmitRva[i], kEmitBytes, kEmitDetour[i], reinterpret_cast<void**>(&g_emit_orig[i]),
                              "d3d.ren model vertex emit (char_light)"))
        g_emit_addr[i] = base + kEmitRva[i], ++emits;
  if (g_shade && emits != 3) {  // the share would not reach the draws: plain engine light
    g_shade = false;
    CORE_LOG("char_shadow: off (emit wrappers %d of 3)", emits);
  }
  bool lamp_ok = g_lamp && emits == 3;
  // Without the clipper wrapper, clipped vertices would carry stale shares (dark wedges, F5.5c): shade off.
  if (g_shade || lamp_ok) {
    if (core::hook::install(base + kClipRva, kClipBytes, reinterpret_cast<void*>(&clip_detour),
                            reinterpret_cast<void**>(&g_clip_orig), "d3d.ren screen clipper (char_light)"))
      g_clip_addr = base + kClipRva;
    else {
      g_shade = false;
      lamp_ok = false;
      CORE_LOG("char_shadow: off (screen clipper wrapper not installed)");
    }
  }
  // Without the copy wrapper only clipped-only draws lose the shade (flicker, F5.6b2f): shade stays on, logged.
  if ((g_shade || lamp_ok) &&
      core::hook::install(base + kCopyRva, kCopyBytes, reinterpret_cast<void*>(&copy_detour),
                          reinterpret_cast<void**>(&g_copy_orig), "d3d.ren clipped vertex copy (char_light)"))
    g_copy_addr = base + kCopyRva;
  else if (g_shade || lamp_ok) {
    CORE_LOG("char_shadow: clipped vertex copy wrapper not installed (clipped-only draws unshaded)");
    lamp_ok = false;  // clipped pieces would lose their lamps
  }
  // Lamps per pixel need all three wrappers (side vertices on every drawn vertex); else the engine light stays.
  if (g_lamp) ddraw11::set_lamps(lamp_ok);
  if (g_lamp)
    CORE_LOG("lamp_pixel: %s (mode %s, knee %.0f, atten %.1f, scale %.2f, key %s)", lamp_ok ? "on" : "OFF (wrappers)",
             g_lamp_tpl.mode > 0.5f ? "soft" : "engine", g_lamp_tpl.knee, g_lamp_tpl.atten, g_lamp_tpl.scale,
             *g_lamp_key ? g_lamp_key : "none");
  CORE_LOG("char_light: %s, specular marker %s, shadows on characters %s, emit wrappers %d, soft light %s (knee %.0f "
           "atten %.1f, key %s)",
           g_addr ? "hooked" : "not hooked", g_mark ? "on" : "off", g_shade ? "on" : "off", emits,
           g_soft.on ? "on" : "off", g_soft.knee, g_soft.atten, *g_soft_key ? g_soft_key : "none");
}

}  // namespace

void overlay_line(char* out, size_t cap) {
  if (!cap) return;
  out[0] = 0;
  if (!g_shade) return;
  AcquireSRWLockShared(&g_line_lock);
  std::snprintf(out, cap, "%s", g_line);
  ReleaseSRWLockShared(&g_line_lock);
}

void install() {
  g_share_stats = core::meters::add("share_stats", core::meters::Class::heavy,
                                    "sun share per shaded model vertex, by class and by model (char_shadow: share lines)");
  const bool meter = core::meters::add("char_light", core::meters::Class::heavy,
                                       "model vertex lighting (F5.3c1): engine sun visibility per call, specular "
                                       "dwords after the call; [Debug] CharSpecMark=1 marks them for the draw probe") ||
                     core::ini::get_int("Debug", "CharLight", 0) == 1;
  g_mark = core::ini::get_int("Debug", "CharSpecMark", 0) == 1;
  g_check = core::ini::get_int("Debug", "CharShadeCheck", 0) == 1;
  g_clip_fix = core::ini::get_int("Debug", "ClipShare", 1) != 0;
  g_clip_bytes = core::ini::get_int("Debug", "ClipShareBytes", 1) != 0;
  g_clip_log = core::ini::get_int("Debug", "ClipLog", 0);
  g_meter = meter;
  // Shadows on characters (F5.3c2, D184): with [Render] Shadows on our renderer, [Debug] CharShadow=0 = engine light.
  g_shade = !g_mark && render_backend::ours() && core::ini::get_int("Render", "Shadows", 1) != 0 &&
            core::ini::get_int("Debug", "CharShadow", 1) != 0;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_tick_ms = 1000.0 / static_cast<double>(f.QuadPart);
  // Soft model light (F5.4, D194): on by default; knee 255 = engine hard clip, atten 0 = engine falloff.
  g_memo_on = core::ini::get_int("Debug", "LightMemo", 1) != 0;
  g_verts_mode = core::ini::get_int("Debug", "ModelVerts", 1);
  g_pass_vis_keep = core::ini::get_int("Debug", "PassVisKeep", 1) != 0;
  g_memo_check = core::ini::get_int("Debug", "LightMemo", 1) == 2;
  if (!g_pair_memo) g_pair_memo = new core::InputMemo();  // never freed: exit-time logging may still read it
  if (!g_soft_memo) g_soft_memo = new core::InputMemo();
  g_soft.on = core::ini::get_int("Render", "CharLight", 1) != 0;
  g_soft.knee = static_cast<float>(core::ini::get_int("Render", "CharLightKnee", 192));
  g_soft.atten = static_cast<float>(core::ini::get_int("Render", "CharLightAtten", 19));
  g_soft.ambient = static_cast<float>(core::ini::get_int("Render", "CharLightAmbient", 100)) / 100.0f;
  if (g_soft.ambient < 0) g_soft.ambient = 0;
  g_soft.lights = static_cast<float>(core::ini::get_int("Render", "CharLightLights", 100)) / 100.0f;
  if (g_soft.lights < 0) g_soft.lights = 0;
  if (g_soft.knee < 0) g_soft.knee = 0;
  if (g_soft.knee > 255) g_soft.knee = 255;
  if (g_soft.atten < 0) g_soft.atten = 0;
  if (g_soft.on) {
    const std::string k = core::meters::test_key("CharLightKey", "F8");
    if (core::watch_hotkey(core::parse_hotkey(k.c_str()), &soft_key)) std::snprintf(g_soft_key, sizeof g_soft_key, "%s", k.c_str());
  }
  // Map lamps per pixel (F5.6d2, D393, D394): on by default (user session, 2026-12-19).
  g_lamp = !g_mark && render_backend::ours() && core::ini::get_int("Render", "LampPixel", 1) != 0;
  if (core::ini::get_int("Debug", "LampPick", 0) != 0) g_lamp_models_left = 400;
  if (g_lamp) {
    g_lamp_tpl = {};
    g_lamp_tpl.mode = core::ini::get_int("Render", "LampMode", 1) != 0 ? 1.0f : 0.0f;
    g_lamp_tpl.knee = std::clamp(static_cast<float>(core::ini::get_int("Render", "LampKnee", 192)), 0.0f, 255.0f);
    g_lamp_tpl.atten = std::max(0.0f, static_cast<float>(core::ini::get_int("Render", "LampAtten", 19)));
    g_lamp_tpl.scale = std::max(0.0f, static_cast<float>(core::ini::get_int("Render", "LampScale", 100)) / 100.0f);
    const std::string k = core::meters::test_key("LampPixelKey", "O");
    if (core::watch_hotkey(core::parse_hotkey(k.c_str()), &lamp_key))
      std::snprintf(g_lamp_key, sizeof g_lamp_key, "%s", k.c_str());
  }
  if (!meter && !g_mark && !g_shade && !g_soft.on && !g_lamp) return;
  if (meter || g_mark) ddraw11::set_spec_probe(true);
  if (g_shade || g_lamp) render_attach::on_swap(nullptr, &after_swap);
  render_attach::on_attach(&on_attach);
  render_attach::on_term(&on_term);
  render_attach::install();
}

}  // namespace mm9r::char_light
