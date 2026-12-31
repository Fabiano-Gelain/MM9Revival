#include "game/mirror_props.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "core/ini.h"
#include "core/lamp_light.h"
#include "core/mirror_geo.h"
#include "core/log.h"
#include "core/mirror_props.h"
#include "core/sun_rule.h"
#include "ddraw11/ddraw11.h"
#include "game/render_attach.h"
#include "game/shot_meter.h"
#include "game/skin_tiles.h"
#include "game/sun_view.h"
#include "game/water_mirror.h"

namespace mm9r::mirror_props {
namespace {

namespace mp = core::mirror_props;
namespace mg = core::mirror_geo;

// Draw context (skin_tiles, char_light): +0x0c model data, +0x10 object, +0x320 world matrix, +0x45c LOD level.
constexpr size_t kCtxModel = 0x0c, kCtxObject = 0x10, kCtxWorld = 0x320, kCtxLod = 0x45c;
// Model data: +0x78 nodes, +0x16c animations (the character rule, core/sun_rule.h).
constexpr size_t kMdNodes = 0x78, kMdAnims = 0x16c;
constexpr size_t kKeep = 20000;  // game-view color sets kept at most (props x pieces)
// F5.7h2b2a: ctx +0x318 = skin index bound for the piece being emitted (0x1002d2c0 writes it); model piece +0x24 =
// its skin index (0x1003cff4); +8 source vertex count. Per-vertex u/v function 0x10037f90 (FVF 0x1c4 draws): u + [a],
// v + [b], the two addresses read from its fadd operands (D8 05 at +9 and +0x12).
constexpr size_t kCtxSkin = 0x318, kPieceSkin = 0x24, kPieceVerts = 8;
constexpr uintptr_t kUvFnRva = 0x37f90;
const float* g_uv_add[2] = {};
bool g_sides = false;   // [Debug] MirrorPropsSides (1 with the meter): props redrawn into side images, engine vs ours
DWORD g_cull = 3;       // [Debug] MirrorPropsCull: 0 none, 1 back (D3DCULL_CCW), 2 front (D3DCULL_CW)
uint64_t g_cmp_due = 0;
bool g_side_drawn = false;
int g_images_saved = 0;

bool g_on = false;     // kept data collected (meter or ours)
bool g_meter = false;  // the `mirror_props` meter (stats, probe, side images)
bool g_ours = false;   // F5.7h2b3 [Render] WaterMirrorProps: props drawn by us in place of the engine's in the mirror
uint64_t g_frame = 1;
uint64_t g_pass_frame = 0;  // frame of the last mirror pass with a model draw
uint64_t g_log_due = 0;
double g_tick_ms = 0;

template <class T>
T rd(const void* p, size_t off) {
  T v;
  std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
  return v;
}
uint64_t ticks() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return static_cast<uint64_t>(t.QuadPart);
}

struct Key {
  const void* obj;
  const void* piece;
  bool operator==(const Key& o) const { return obj == o.obj && piece == o.piece; }
};
struct KeyHash {
  size_t operator()(const Key& k) const {
    return std::hash<uintptr_t>()(reinterpret_cast<uintptr_t>(k.obj) * 31 + reinterpret_cast<uintptr_t>(k.piece));
  }
};
struct Colors {
  uint64_t frame = 0;
  std::vector<uint32_t> c;
  bool lamp = false;  // F5.7h2b2b: the game-view call had a per-pixel lamp set, kept here
  core::lamp_light::Set set{};
};
std::unordered_map<Key, Colors, KeyHash>* g_main = nullptr;     // game view, last frame each was drawn
std::unordered_map<Key, Colors, KeyHash>* g_pending = nullptr;  // mirror of this frame, for the age-0 compare
std::unordered_map<Key, const void*, KeyHash>* g_tex = nullptr;  // texture of a piece's first mirror draw
// F5.7h2b2a (D541): per (object, skin index) the game view's first draw of that skin in a frame: texture, states,
// specular alpha of its first vertex.
struct SkinState {
  uint64_t frame = 0;
  const void* tex = nullptr;
  uint32_t rs[ddraw11::kProbeStates] = {};
  uint32_t spec_alpha = 0;
  uint32_t rs_all[256] = {}, tss_all[64] = {};  // F5.7h2b3: every render state, stage 0-1 texture stage states
};
std::unordered_map<Key, SkinState, KeyHash>* g_skin = nullptr;
std::unordered_map<const void*, uint64_t>* g_used = nullptr;  // object -> frame the mirror drew it by us
const uint8_t* g_main_obj = nullptr;  // game-view prop being drawn (model draw hook), its draw context (light call)
const uint8_t* g_main_ctx = nullptr;

// The object being drawn in the mirror pass.
struct Cur {
  const uint8_t* obj = nullptr;
  bool is_char = false;
  bool setup_done = false;
  uint64_t t0 = 0;
  double draw_ms0 = 0;
  uint64_t light_ticks = 0;
  Key last{};
  int draws_since = 0;          // draws since the last light call
  const void* first_tex = nullptr;  // texture of the first draw after it
  uint32_t last_tris = 0;       // triangles of that piece (+0x18)
  mp::ObjectCheck check;
  const uint8_t* ctx = nullptr;  // draw context (first light call)
  int draws = 0;                 // engine draws of this object so far
  bool ours = false;             // F5.7h2b2a: drawn by us into side 2 (decided at its first draw or at the end)
  bool decided = false;
} g_cur;

struct ColorStats {
  uint64_t calls = 0, missing = 0, sizes = 0, verts = 0, equal = 0, calls_equal = 0, max = 0;
  void add(const mp::ColorDiff& d) {
    ++calls;
    if (d.sizes_differ) {
      ++sizes;
      return;
    }
    verts += d.verts, equal += d.equal, calls_equal += d.equal == d.verts;
    max = std::max<uint64_t>(max, d.max);
  }
};

struct Stats {
  uint64_t passes = 0;
  uint64_t objects[2] = {}, no_call = 0;                  // props / characters drawn; props without a light call
  uint64_t pose_age[mp::kAgeBins] = {}, pose_model = 0, pose_not_ok = 0;  // per prop object
  uint64_t setup_none = 0, setup_singular = 0, node_count = 0, node_bin[mp::kDiffBins] = {};
  double node_max = 0;
  uint64_t calls = 0, calls_out = 0, verts = 0, lod = 0, piece_in = 0, piece_out = 0, lamp = 0;
  ColorStats age1, age0;
  uint64_t pending_left = 0;
  uint64_t draws = 0, draws_out = 0, idx = 0, tris_list = 0, other_type = 0, tex0_null = 0, tex1 = 0, tex_new = 0,
           tex_changed = 0, no_call_draw = 0;
  uint64_t cull[4] = {}, blend = 0, atest = 0, zwrite_off = 0, z_off = 0;
  uint32_t fvf[4] = {}, fvf_n[4] = {}, fvf_more = 0;
  uint64_t verts_drawn = 0, indices = 0;
  uint64_t ord[4] = {}, ord_blend[4] = {}, later_same_tex = 0, calls_undrawn = 0, verts_eq = 0, verts_less = 0,
           verts_more = 0;
  uint32_t bpair[4] = {}, bpair_n[4] = {}, bpair_more = 0;
  double ms[2] = {}, our_ms = 0, light_ms = 0, usable_ms = 0;
  uint64_t usable = 0;
  // F5.7h2b2a sides: objects drawn by us / left to the engine (why), engine draws of ours, pieces drawn, refused;
  // mirror draws vs the game view's kept skin state.
  uint64_t s_ours = 0, s_ours_nodraw = 0, s_eng = 0, s_no_pose = 0, s_old_pose = 0, s_no_nw = 0, s_no_colors = 0,
           s_bad_colors = 0, s_no_skin = 0, s_tex_dead = 0, s_nested = 0;
  uint64_t s_eng_draws = 0, s_pieces = 0, s_refused = 0, s_idx = 0;
  uint64_t k_draws = 0, k_none = 0, k_old = 0, k_tex = 0, k_rs = 0, k_alpha = 0, k_equal = 0, k_alpha_ctx = 0;
  uint64_t main_draws = 0, main_kept = 0;
  uint64_t lamp_kept = 0, s_lamp = 0, s_lamp_full = 0;
  uint64_t o_calls = 0, o_ours = 0, o_pieces = 0, o_part = 0;  // F5.7h2b3: mirror prop draws asked, ours, pieces
  double o_ms = 0;  // F5.7h2b2b: game-view lamp sets kept; ours with a set; table full
  float uv_seen[2] = {}, uv_other = 0;
  mg::ImgDiff img;
  uint64_t images = 0;
} g_st;

bool decide_ours();
void side_draw(const ddraw11::DrawProbe& d);

void probe(const ddraw11::DrawProbe& d) {
  if (!water_mirror::in_pass()) return;
  if (!g_cur.obj || g_cur.is_char) {
    if (!g_cur.obj) ++g_st.draws_out;
    return;
  }
  ++g_st.draws;
  if (d.idx) ++g_st.idx, g_st.indices += d.nidx;
  g_st.verts_drawn += d.count;
  if (d.type == 4) ++g_st.tris_list;  // D3DPT_TRIANGLELIST
  else ++g_st.other_type;
  int k = 0;
  while (k < 4 && g_st.fvf_n[k] && g_st.fvf[k] != d.fvf) ++k;
  if (k < 4) g_st.fvf[k] = d.fvf, ++g_st.fvf_n[k];
  else ++g_st.fvf_more;
  if (!d.tex[0]) ++g_st.tex0_null;
  if (d.tex[1]) ++g_st.tex1;
  ++g_st.cull[d.rs[ddraw11::kPsCull] & 3];
  g_st.blend += d.rs[ddraw11::kPsBlend] != 0;
  g_st.atest += d.rs[ddraw11::kPsAlphaTest] != 0;
  g_st.zwrite_off += d.rs[ddraw11::kPsZWrite] == 0;
  g_st.z_off += d.rs[ddraw11::kPsZEnable] == 0;
  if (!g_cur.last.piece) {
    ++g_st.no_call_draw;
    if (g_sides) side_draw(d);
    return;
  }
  const int o = std::min(g_cur.draws_since++, 3);
  ++g_st.ord[o];
  g_st.ord_blend[o] += d.rs[ddraw11::kPsBlend] != 0;
  if (o == 0) g_cur.first_tex = d.tex[0];
  else g_st.later_same_tex += d.tex[0] == g_cur.first_tex;
  const uint64_t tv = uint64_t(g_cur.last_tris) * 3;
  ++(d.count == tv ? g_st.verts_eq : d.count < tv ? g_st.verts_less : g_st.verts_more);
  if (d.rs[ddraw11::kPsBlend]) {
    const uint32_t pair = (d.rs[ddraw11::kPsSrcBlend] << 8) | d.rs[ddraw11::kPsDestBlend];
    int b = 0;
    while (b < 4 && g_st.bpair_n[b] && g_st.bpair[b] != pair) ++b;
    if (b < 4) g_st.bpair[b] = pair, ++g_st.bpair_n[b];
    else ++g_st.bpair_more;
  }
  if (g_sides) side_draw(d);
  if (o > 0) return;  // texture per piece: its first draw
  const auto it = g_tex->find(g_cur.last);
  if (it == g_tex->end()) {
    if (g_tex->size() < kKeep) (*g_tex)[g_cur.last] = d.tex[0];
    ++g_st.tex_new;
  } else if (it->second != d.tex[0]) {
    ++g_st.tex_changed;
    it->second = d.tex[0];
  }
}

bool is_char_md(const uint8_t* md) {
  return md && core::sun_rule::is_character(rd<uint32_t>(md, kMdNodes), rd<uint32_t>(md, kMdAnims));
}

// The pose check of the current object, at its first light call (the mirror's SetupTransforms ran just before).
void check_pose(const uint8_t* ctx) {
  g_cur.setup_done = true;
  skin_tiles::PoseView pv;
  const bool kept = skin_tiles::pose_of(g_cur.obj, &pv);
  ++g_st.pose_age[mp::age_bin(kept, g_frame, kept ? g_frame - pv.age : 0)];
  const void* md = rd<const void*>(ctx, kCtxModel);
  if (!kept || pv.age != 1) g_cur.check.pose = false;
  if (kept && pv.model != md) ++g_st.pose_model, g_cur.check.pose = false;
  if (kept && !pv.ok) ++g_st.pose_not_ok, g_cur.check.pose = false;
  const skin_tiles::Setup& s = skin_tiles::last_setup();
  if (!s.arr || s.model != md || s.nodes.empty()) {
    ++g_st.setup_none;
    g_cur.check.nodes = false;
    return;
  }
  if (!kept || !pv.nw || pv.nodes * 16 != s.nodes.size()) {
    g_cur.check.nodes = false;
    return;
  }
  float w[16];
  std::memcpy(w, ctx + kCtxWorld, sizeof w);
  std::vector<float> nw(s.nodes.size());
  if (!mp::world_nodes(w, s.base_m, s.nodes.data(), pv.nodes, nw.data())) {
    ++g_st.setup_singular;
    g_cur.check.nodes = false;
    return;
  }
  const float d = mp::max_abs_diff(nw.data(), pv.nw, nw.size());
  ++g_st.node_count;
  ++g_st.node_bin[mp::diff_bin(d)];
  g_st.node_max = std::max<double>(g_st.node_max, d == d ? d : 1e30);
  if (mp::diff_bin(d) > 1) g_cur.check.nodes = false;
}

Key skin_key(const void* obj, uint32_t skin) { return Key{obj, reinterpret_cast<const void*>(uintptr_t(skin))}; }

// F5.7h2b2a: what the object can be drawn from, all kept by the game view one frame before (what h2b3 can know): a
// pose of age 1 with world nodes; per pose piece its colors (frame before, one pair per source vertex) and the skin
// state of its skin index (frame before, live texture).
bool decide_ours() {
  g_cur.decided = true;
  skin_tiles::PoseView pv;
  if (!skin_tiles::pose_of(g_cur.obj, &pv) || pv.npieces <= 0) return ++g_st.s_no_pose, false;
  if (pv.age != 1 || !pv.ok) return ++g_st.s_old_pose, false;
  if (!pv.nw) return ++g_st.s_no_nw, false;
  for (int i = 0; i < pv.npieces; ++i) {
    const ddraw11::SkinPiece& pp = pv.pieces[i];
    const auto c = g_main->find(Key{g_cur.obj, pp.piece});
    if (c == g_main->end() || c->second.frame + 1 != g_frame) return ++g_st.s_no_colors, false;
    if (c->second.c.size() != size_t(pp.verts) * 2) return ++g_st.s_bad_colors, false;
    const auto k = g_skin->find(skin_key(g_cur.obj, rd<uint32_t>(pp.piece, kPieceSkin)));
    if (k == g_skin->end() || k->second.frame + 1 != g_frame || !k->second.tex) return ++g_st.s_no_skin, false;
    if (!ddraw11::texture_alive(k->second.tex)) return ++g_st.s_tex_dead, false;
  }
  return true;
}

// The object's pieces from the kept data into side image `side` (0 = the mirror image; ddraw11::skin_side, GPU-kept
// buffers). Returns the pieces drawn.
int draw_ours(int side) {
  int drawn = 0;
  skin_tiles::PoseView pv;
  if (!skin_tiles::pose_of(g_cur.obj, &pv) || !pv.nw) return 0;
  float uv[2] = {g_uv_add[0] ? *g_uv_add[0] : 0.0f, g_uv_add[1] ? *g_uv_add[1] : 0.0f};
  if (g_st.uv_seen[0] == 0 && g_st.uv_seen[1] == 0) g_st.uv_seen[0] = uv[0], g_st.uv_seen[1] = uv[1];
  else if (uv[0] != g_st.uv_seen[0] || uv[1] != g_st.uv_seen[1]) ++g_st.uv_other;
  for (int i = 0; i < pv.npieces; ++i) {
    const ddraw11::SkinPiece& pp = pv.pieces[i];
    const Colors& c = (*g_main)[Key{g_cur.obj, pp.piece}];
    const SkinState& k = (*g_skin)[skin_key(g_cur.obj, rd<uint32_t>(pp.piece, kPieceSkin))];
    ddraw11::SkinDraw sd;
    sd.nodes = pv.nw;
    sd.node_count = pv.nodes;
    sd.piece = &pp;
    sd.colors = c.c.data();
    sd.spec_alpha = k.spec_alpha;
    sd.uv_add[0] = uv[0], sd.uv_add[1] = uv[1];
    sd.tex = k.tex;
    std::memcpy(sd.rs, k.rs, sizeof sd.rs);
    sd.rs_all = k.rs_all, sd.tss_all = k.tss_all;
    if (c.lamp) {
      sd.lamp_set = ddraw11::lamp_add_set(c.set);
      ++(sd.lamp_set >= 0 ? g_st.s_lamp : g_st.s_lamp_full);
    }
    sd.rs[ddraw11::kPsCull] = g_cull;
    if (ddraw11::skin_side(side, sd)) ++g_st.s_pieces, ++drawn, g_side_drawn = side != 0;
    else ++g_st.s_refused;
  }
  return drawn;
}

// An engine draw of the current mirror prop: into side 1 as it is; into side 2 too when the object is the engine's.
// Its state is compared with the game view's kept state of the bound skin.
void side_draw(const ddraw11::DrawProbe& d) {
  if (d.idx) {
    ++g_st.s_idx;
    return;
  }
  if (!g_cur.decided) g_cur.ours = decide_ours();
  ++g_cur.draws;
  ddraw11::probe_redraw(1, d.type, d.fvf, d.v, d.count);
  g_side_drawn = true;
  if (g_cur.ours) ++g_st.s_eng_draws;
  else ddraw11::probe_redraw(2, d.type, d.fvf, d.v, d.count);
  if (!g_cur.ctx || d.fvf != 0x1c4 || !d.count) return;
  ++g_st.k_draws;
  const uint32_t alpha = rd<uint32_t>(d.v, 0x14) & 0xff000000u;
  g_st.k_alpha_ctx += alpha == (rd<uint32_t>(g_cur.ctx, 0x490) & 0xff000000u);
  const auto it = g_skin->find(skin_key(g_cur.obj, rd<uint32_t>(g_cur.ctx, kCtxSkin)));
  if (it == g_skin->end()) return void(++g_st.k_none);
  if (it->second.frame + 1 != g_frame) return void(++g_st.k_old);
  const bool tex = it->second.tex == d.tex[0];
  bool rs = true;
  for (int i = 0; i < ddraw11::kProbeStates; ++i) rs = rs && it->second.rs[i] == d.rs[i];
  const bool a = it->second.spec_alpha == alpha;
  g_st.k_tex += !tex, g_st.k_rs += !rs, g_st.k_alpha += !a, g_st.k_equal += tex && rs && a;
}

// Game-image draw (set_main_probe): the first draw of each skin of the game-view prop being drawn is kept.
void main_probe(const ddraw11::DrawProbe& d) {
  if (!g_main_obj || !g_main_ctx || d.idx || d.fvf != 0x1c4 || !d.count) return;
  if (rd<const uint8_t*>(g_main_ctx, kCtxObject) != g_main_obj) return;
  ++g_st.main_draws;
  SkinState& k = (*g_skin)[skin_key(g_main_obj, rd<uint32_t>(g_main_ctx, kCtxSkin))];
  if (k.frame == g_frame) return;
  k.frame = g_frame;
  k.tex = d.tex[0];
  std::memcpy(k.rs, d.rs, sizeof k.rs);
  k.spec_alpha = rd<uint32_t>(d.v, 0x14) & 0xff000000u;
  if (d.rs_all) std::memcpy(k.rs_all, d.rs_all, sizeof k.rs_all);
  if (d.tss_all) std::memcpy(k.tss_all, d.tss_all, sizeof k.tss_all);
  ++g_st.main_kept;
}

// Side images of the last pass compared every 2 s; the first three pairs saved as BMP (with a diff image).
void compare_sides() {
  if (!g_side_drawn || GetTickCount64() < g_cmp_due) return;
  g_cmp_due = GetTickCount64() + 2000;
  g_side_drawn = false;
  std::vector<uint32_t> a, b;
  int wa = 0, ha = 0, wb = 0, hb = 0;
  if (!ddraw11::read_mirror_side(1, &a, &wa, &ha) || !ddraw11::read_mirror_side(2, &b, &wb, &hb) || wa != wb ||
      ha != hb)
    return;
  const mg::ImgDiff d = mg::diff_images(a.data(), b.data(), a.size());
  g_st.img.both += d.both, g_st.img.a_only += d.a_only, g_st.img.b_only += d.b_only, g_st.img.px += d.px;
  g_st.img.over2 += d.over2, g_st.img.over8 += d.over8, g_st.img.over32 += d.over32, g_st.img.sum += d.sum;
  g_st.img.max = (std::max)(g_st.img.max, d.max);
  ++g_st.images;
  if (g_images_saved >= 3) return;
  ++g_images_saved;
  std::vector<uint32_t> c(a.size());
  for (size_t i = 0; i < a.size(); ++i) {
    const bool ca = a[i] != 0, cb = b[i] != 0;
    const uint32_t m = static_cast<uint32_t>((std::min)(255, mg::channel_diff(a[i], b[i]) * 8));
    c[i] = ca && cb ? (m << 16 | m << 8 | m) : ca ? 0xff0000u : cb ? 0x00ff00u : 0;
  }
  char n[3][48];
  std::snprintf(n[0], sizeof n[0], "mirror_props_engine_%d.bmp", g_images_saved);
  std::snprintf(n[1], sizeof n[1], "mirror_props_ours_%d.bmp", g_images_saved);
  std::snprintf(n[2], sizeof n[2], "mirror_props_diff_%d.bmp", g_images_saved);
  shot::save_bmp(n[0], a, wa, ha);
  shot::save_bmp(n[1], b, wb, hb);
  shot::save_bmp(n[2], c, wa, ha);
  CORE_LOG("mirror_props: image %llu %dx%d: covered both %llu, engine only %llu, ours only %llu; diff mean %.3f max %d, "
           "over 2 %llu, 8 %llu, 32 %llu (saved shots\\mirror_props_*_%d.bmp)",
           static_cast<unsigned long long>(g_st.images), wa, ha, static_cast<unsigned long long>(d.both),
           static_cast<unsigned long long>(d.a_only), static_cast<unsigned long long>(d.b_only),
           d.both ? d.sum / double(d.both) : 0.0, d.max, static_cast<unsigned long long>(d.over2),
           static_cast<unsigned long long>(d.over8), static_cast<unsigned long long>(d.over32), g_images_saved);
}

void log_sides(const char* why) {
  const double p = g_st.passes ? double(g_st.passes) : 1.0;
  const ddraw11::SkinMirrorStats m = ddraw11::skin_mirror_stats();
  CORE_LOG("mirror_props: %s: sides: per pass props ours %.2f (of them without an engine draw %.2f), engine %.2f; left "
           "to the engine: no pose %llu, pose not age 1 %llu, no world nodes %llu, no colors %llu, color count %llu, "
           "no skin state %llu; nested model draws %llu; engine draws of ours %.2f, our pieces %.2f, refused %llu, "
           "indexed %llu; GPU draws %llu (%llu tris), pieces made %llu bad %llu refused %llu; u/v add %.4f %.4f "
           "(other %g); cull %lu",
           why, g_st.s_ours / p, g_st.s_ours_nodraw / p, g_st.s_eng / p, (unsigned long long)g_st.s_no_pose,
           (unsigned long long)g_st.s_old_pose, (unsigned long long)g_st.s_no_nw, (unsigned long long)g_st.s_no_colors,
           (unsigned long long)g_st.s_bad_colors, (unsigned long long)g_st.s_no_skin, (unsigned long long)g_st.s_nested,
           g_st.s_eng_draws / p, g_st.s_pieces / p, (unsigned long long)g_st.s_refused, (unsigned long long)g_st.s_idx,
           (unsigned long long)m.draws, (unsigned long long)m.tris, (unsigned long long)m.pieces_made,
           (unsigned long long)m.pieces_bad, (unsigned long long)m.refused, g_st.uv_seen[0], g_st.uv_seen[1],
           double(g_st.uv_other), (unsigned long)g_cull);
  CORE_LOG("mirror_props: %s: mirror draws vs the game view's kept skin state: %llu draws, none kept %llu, not age 1 "
           "%llu, texture differs %llu, states differ %llu, specular alpha differs %llu, all equal %llu; specular alpha "
           "= ctx +0x490 %llu; game-view prop draws %llu, skin states kept %llu; lamp sets kept %llu, our pieces with "
           "a lamp set %llu (table full %llu)",
           why, (unsigned long long)g_st.k_draws, (unsigned long long)g_st.k_none, (unsigned long long)g_st.k_old,
           (unsigned long long)g_st.k_tex, (unsigned long long)g_st.k_rs, (unsigned long long)g_st.k_alpha,
           (unsigned long long)g_st.k_equal, (unsigned long long)g_st.k_alpha_ctx,
           (unsigned long long)g_st.main_draws, (unsigned long long)g_st.main_kept,
           (unsigned long long)g_st.lamp_kept, (unsigned long long)g_st.s_lamp, (unsigned long long)g_st.s_lamp_full);
  const mg::ImgDiff& d = g_st.img;
  CORE_LOG("mirror_props: %s: side images %llu: covered both %llu, engine only %llu (%.4f%%), ours only %llu (%.4f%%); "
           "diff mean %.3f max %d, over 2 %llu, over 8 %llu (%.4f%% of covered), over 32 %llu",
           why, (unsigned long long)g_st.images, (unsigned long long)d.both, (unsigned long long)d.a_only,
           d.px ? 100.0 * double(d.a_only) / double(d.px) : 0.0, (unsigned long long)d.b_only,
           d.px ? 100.0 * double(d.b_only) / double(d.px) : 0.0, d.both ? d.sum / double(d.both) : 0.0, d.max,
           (unsigned long long)d.over2, (unsigned long long)d.over8,
           d.both ? 100.0 * double(d.over8) / double(d.both) : 0.0, (unsigned long long)d.over32);
}

void log_stats(const char* why) {
  const double p = g_st.passes ? double(g_st.passes) : 1.0;
  CORE_LOG("mirror_props: %s: passes with model draws %llu; per pass props %.1f (%.3f ms), characters %.1f (%.3f ms), props without a "
           "light call %.1f; prop light calls %.1f (%.3f ms, vertices %.1f), light calls outside a model draw %.1f",
           why, (unsigned long long)g_st.passes, g_st.objects[0] / p, g_st.ms[0] / p, g_st.objects[1] / p,
           g_st.ms[1] / p, g_st.no_call / p, g_st.calls / p, g_st.light_ms / p, g_st.verts / p, g_st.calls_out / p);
  CORE_LOG("mirror_props: %s: pose of the game view (props): age 0 %llu, age 1 %llu, age 2+ %llu, none %llu; other "
           "model %llu, not taken %llu; mirror setup missing %llu, singular %llu; world nodes vs game view %llu: exact "
           "%llu, <0.001 %llu, <0.1 %llu, <1 %llu, >=1 %llu (max %.4g)",
           why, (unsigned long long)g_st.pose_age[0], (unsigned long long)g_st.pose_age[1],
           (unsigned long long)g_st.pose_age[2], (unsigned long long)g_st.pose_age[3],
           (unsigned long long)g_st.pose_model, (unsigned long long)g_st.pose_not_ok,
           (unsigned long long)g_st.setup_none, (unsigned long long)g_st.setup_singular,
           (unsigned long long)g_st.node_count, (unsigned long long)g_st.node_bin[0],
           (unsigned long long)g_st.node_bin[1], (unsigned long long)g_st.node_bin[2],
           (unsigned long long)g_st.node_bin[3], (unsigned long long)g_st.node_bin[4], g_st.node_max);
  CORE_LOG("mirror_props: %s: pieces: calls %llu at LOD > 0 %llu, piece among the pose's %llu, not %llu; lamp calls "
           "%llu",
           why, (unsigned long long)g_st.calls, (unsigned long long)g_st.lod, (unsigned long long)g_st.piece_in,
           (unsigned long long)g_st.piece_out, (unsigned long long)g_st.lamp);
  const ColorStats* cs[2] = {&g_st.age1, &g_st.age0};
  const char* name[2] = {"frame before (age 1)", "same frame (age 0)"};
  for (int i = 0; i < 2; ++i)
    CORE_LOG("mirror_props: %s: colors vs game view %s: calls %llu, no game-view colors %llu, vertex count differs "
             "%llu; vertices %llu, equal %llu (%.2f%%), calls all equal %llu, max byte diff %llu",
             why, name[i], (unsigned long long)cs[i]->calls, (unsigned long long)cs[i]->missing,
             (unsigned long long)cs[i]->sizes, (unsigned long long)cs[i]->verts, (unsigned long long)cs[i]->equal,
             cs[i]->verts ? 100.0 * double(cs[i]->equal) / double(cs[i]->verts) : 0.0,
             (unsigned long long)cs[i]->calls_equal, (unsigned long long)cs[i]->max);
  CORE_LOG("mirror_props: %s: mirror colors never drawn in that frame's game view %llu", why,
           (unsigned long long)g_st.pending_left);
  CORE_LOG("mirror_props: %s: prop draws %llu (outside any model draw %llu, before a light call %llu): indexed %llu "
           "(%llu indices), triangle lists %llu, other types %llu, vertices %llu; fvf %08x x%u %08x x%u %08x x%u %08x "
           "x%u more %u; tex0 null %llu, tex1 set %llu; texture per piece new %llu changed %llu; cull none/cw/ccw "
           "%llu/%llu/%llu, blend %llu, alpha test %llu, z write off %llu, z off %llu",
           why, (unsigned long long)g_st.draws, (unsigned long long)g_st.draws_out,
           (unsigned long long)g_st.no_call_draw, (unsigned long long)g_st.idx, (unsigned long long)g_st.indices,
           (unsigned long long)g_st.tris_list, (unsigned long long)g_st.other_type,
           (unsigned long long)g_st.verts_drawn, g_st.fvf[0], g_st.fvf_n[0], g_st.fvf[1], g_st.fvf_n[1], g_st.fvf[2],
           g_st.fvf_n[2], g_st.fvf[3], g_st.fvf_n[3], g_st.fvf_more, (unsigned long long)g_st.tex0_null,
           (unsigned long long)g_st.tex1, (unsigned long long)g_st.tex_new, (unsigned long long)g_st.tex_changed,
           (unsigned long long)g_st.cull[1], (unsigned long long)g_st.cull[2], (unsigned long long)g_st.cull[3],
           (unsigned long long)g_st.blend, (unsigned long long)g_st.atest, (unsigned long long)g_st.zwrite_off,
           (unsigned long long)g_st.z_off);
  CORE_LOG("mirror_props: %s: draws after a light call: 1st %llu (blend %llu), 2nd %llu (blend %llu), 3rd %llu "
           "(blend %llu), more %llu (blend %llu); later draws with the 1st's texture %llu; calls followed by another "
           "call before any draw %llu; draw vertices = 3 x piece triangles %llu, fewer %llu, more %llu; blend "
           "src/dest %04x x%u %04x x%u %04x x%u %04x x%u more %u",
           why, (unsigned long long)g_st.ord[0], (unsigned long long)g_st.ord_blend[0], (unsigned long long)g_st.ord[1],
           (unsigned long long)g_st.ord_blend[1], (unsigned long long)g_st.ord[2], (unsigned long long)g_st.ord_blend[2],
           (unsigned long long)g_st.ord[3], (unsigned long long)g_st.ord_blend[3],
           (unsigned long long)g_st.later_same_tex, (unsigned long long)g_st.calls_undrawn,
           (unsigned long long)g_st.verts_eq, (unsigned long long)g_st.verts_less, (unsigned long long)g_st.verts_more,
           g_st.bpair[0], g_st.bpair_n[0], g_st.bpair[1], g_st.bpair_n[1], g_st.bpair[2], g_st.bpair_n[2], g_st.bpair[3],
           g_st.bpair_n[3], g_st.bpair_more);
  CORE_LOG("mirror_props: %s: per pass: props %.3f ms, of it our draw path %.3f ms, light calls %.3f ms; props usable "
           "from kept data (pose age 1, nodes < 0.001, pieces, colors equal) %.1f in %.3f ms",
           why, g_st.ms[0] / p, g_st.our_ms / p, g_st.light_ms / p, g_st.usable / p, g_st.usable_ms / p);
  if (g_sides) log_sides(why);
}

void log_ours(const char* why);

void on_swap() {
  if (!g_on) return;
  g_st.pending_left += g_pending->size();
  g_pending->clear();
  ++g_frame;
  if ((g_frame & 1023) == 0) {
    for (auto it = g_used->begin(); it != g_used->end();) it = g_frame - it->second > 600 ? g_used->erase(it) : std::next(it);
    for (auto it = g_main->begin(); it != g_main->end();)
      it = g_frame - it->second.frame > 600 ? g_main->erase(it) : std::next(it);
    for (auto it = g_skin->begin(); it != g_skin->end();)
      it = g_frame - it->second.frame > 600 ? g_skin->erase(it) : std::next(it);
  }
  if (g_sides) compare_sides();
  if (GetTickCount64() < g_log_due || (!g_st.passes && !g_st.o_calls)) return;
  g_log_due = GetTickCount64() + 60000;
  if (g_st.passes) log_stats("60 s");
  if (g_ours) log_ours("60 s");
}

void on_attach(uint8_t*) {
  if (g_meter) ddraw11::set_draw_probe(&probe, 1);
  if (!g_sides && !g_ours) return;
  g_uv_add[0] = g_uv_add[1] = nullptr;
  const auto* fn = reinterpret_cast<const uint8_t*>(GetModuleHandleA("d3d.ren"));
  if (fn) fn += kUvFnRva;
  // mov eax,[esp+4]; sub esp,0xc (char_light's emit hook replaces these 7 bytes); fld [eax]; fadd [a]; fld [eax+4];
  // fadd [b]
  static const uint8_t kBody[] = {0xd9, 0x00, 0xd8, 0x05};
  if (fn && !std::memcmp(fn + 7, kBody, sizeof kBody) && fn[0x0f] == 0xd9 && fn[0x10] == 0x40 && fn[0x11] == 0x04 &&
      fn[0x12] == 0xd8 && fn[0x13] == 0x05) {
    g_uv_add[0] = reinterpret_cast<const float*>(rd<uintptr_t>(fn, 0x0b));
    g_uv_add[1] = reinterpret_cast<const float*>(rd<uintptr_t>(fn, 0x14));
  }
  if (!g_uv_add[0]) {
    CORE_LOG("mirror_props: sides and ours off (u/v function 0x10037f90 bytes differ); the engine draws the props");
    g_sides = g_ours = false;
    return;
  }
  ddraw11::set_main_probe(&main_probe);
  CORE_LOG("mirror_props: %s on (cull %lu, u/v adds at %p %p)", g_ours ? "props drawn by us in the mirror" : "sides",
           (unsigned long)g_cull, (const void*)g_uv_add[0], (const void*)g_uv_add[1]);
}

void on_term() {
  ddraw11::set_draw_probe(nullptr, 1);
  ddraw11::set_main_probe(nullptr);
  g_main_obj = g_main_ctx = nullptr;
  if (g_st.passes) log_stats("Term");
  if (g_ours) log_ours("Term");
  g_main->clear(), g_pending->clear(), g_tex->clear(), g_skin->clear(), g_used->clear();
}

}  // namespace

bool on() { return g_on; }

void install(bool meter) {
  const bool ours = core::ini::get_int("Render", "WaterMirrorProps", 1) != 0;
  if (!meter && !ours) return;
  const int mode = core::ini::get_int("Render", "WaterMirror", 0);
  if (mode != 1) {  // 2 = light: the mirror pass draws no objects (F5.5ib3d)
    CORE_LOG("mirror_props: skipped ([Render] WaterMirror=%d)", mode);
    return;
  }
  g_on = true;
  g_meter = meter;
  g_ours = ours;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_tick_ms = 1000.0 / double(f.QuadPart);
  g_main = new std::unordered_map<Key, Colors, KeyHash>();
  g_pending = new std::unordered_map<Key, Colors, KeyHash>();
  g_tex = new std::unordered_map<Key, const void*, KeyHash>();
  g_skin = new std::unordered_map<Key, SkinState, KeyHash>();
  g_used = new std::unordered_map<const void*, uint64_t>();
  g_sides = meter && !ours && core::ini::get_int("Debug", "MirrorPropsSides", 1) != 0;  // ours: no engine draws
  const int cull = core::ini::get_int("Debug", "MirrorPropsCull", 1);
  g_cull = cull == 0 ? 1 : cull == 2 ? 2 : 3;  // D3DCULL_NONE / CW / CCW
  render_attach::on_attach(&on_attach);
  render_attach::on_swap(nullptr, &on_swap);
  render_attach::on_term(&on_term);
  render_attach::install();
  CORE_LOG("mirror_props: on (%s%s)", meter ? "meter: mirror pass props vs the game view" : "",
           ours ? (meter ? "; props drawn by us" : "props drawn by us in the mirror") : "");
}

int g_depth = 0;  // model draws inside a model draw (attachments) are followed as part of the outer one

void begin_object(const uint8_t* obj, bool is_char, bool mirror) {
  if (!g_on) return;
  if (g_depth++ > 0) {
    ++g_st.s_nested;
    return;
  }
  if (!mirror) {
    g_main_obj = is_char ? nullptr : obj;
    g_main_ctx = nullptr;
    return;
  }
  if (!g_meter) return;
  if (g_pass_frame != g_frame) g_pass_frame = g_frame, ++g_st.passes;
  g_cur = Cur{};
  g_cur.obj = obj;
  g_cur.is_char = is_char;
  g_cur.t0 = ticks();
  g_cur.draw_ms0 = ddraw11::draw_cpu_ms();
}

void end_object(bool mirror) {
  if (!g_on) return;
  if (g_depth > 0 && --g_depth > 0) return;
  if (!mirror) {
    g_main_obj = g_main_ctx = nullptr;
    return;
  }
  if (!g_meter || !g_cur.obj) return;
  if (g_sides && !g_cur.is_char) {
    if (!g_cur.decided) g_cur.ours = decide_ours();
    if (g_cur.ours) {
      ++g_st.s_ours;
      g_st.s_ours_nodraw += g_cur.draws == 0;
      draw_ours(2);
    } else {
      ++g_st.s_eng;
    }
  }
  const double ms = double(ticks() - g_cur.t0) * g_tick_ms;
  const int c = g_cur.is_char ? 1 : 0;
  ++g_st.objects[c];
  g_st.ms[c] += ms;
  if (!g_cur.is_char) {
    g_st.our_ms += ddraw11::draw_cpu_ms() - g_cur.draw_ms0;
    g_st.light_ms += double(g_cur.light_ticks) * g_tick_ms;
    if (!g_cur.check.any_call) ++g_st.no_call;
    if (g_cur.check.usable()) ++g_st.usable, g_st.usable_ms += ms;
  }
  g_cur.obj = nullptr;
}

void note_light(const uint8_t* ctx, const uint8_t* piece, const uint8_t* out, uint32_t n, bool main, bool lamp,
                uint64_t call_ticks, float set) {
  if (!g_on || !main || !ctx || !piece || !out) return;
  const uint8_t* obj = rd<const uint8_t*>(ctx, kCtxObject);
  if (!obj) return;
  const Key key{obj, piece};
  if (water_mirror::in_pass()) {
    if (!g_meter) return;
    if (!g_cur.obj || rd<const uint8_t*>(ctx, kCtxObject) != g_cur.obj) {
      ++g_st.calls_out;
      return;
    }
    if (g_cur.is_char) return;
    if (!g_cur.ctx) g_cur.ctx = ctx;
    if (!g_cur.setup_done) check_pose(ctx);
    g_cur.check.any_call = true;
    if (g_cur.last.piece && g_cur.draws_since == 0) ++g_st.calls_undrawn;
    g_cur.last = key;
    g_cur.draws_since = 0;
    g_cur.last_tris = rd<uint32_t>(piece, 0x18);  // LOD piece +0x18 triangle count (skin_tiles)
    g_cur.light_ticks += call_ticks;
    ++g_st.calls;
    g_st.verts += n;
    g_st.lamp += lamp;
    if (rd<uint32_t>(ctx, kCtxLod) > 0) ++g_st.lod;
    skin_tiles::PoseView pv;
    bool in = false;
    if (skin_tiles::pose_of(obj, &pv)) {
      const uint8_t* p0 = skin_tiles::lod0_piece(ctx, piece);
      for (int i = 0; i < pv.npieces && !in; ++i) in = pv.pieces[i].piece == p0;
    }
    ++(in ? g_st.piece_in : g_st.piece_out);
    if (!in) g_cur.check.pieces = false;
    Colors mine;
    mine.frame = g_frame;
    mp::pack_colors(out, n, &mine.c);
    const auto it = g_main->find(key);
    if (it == g_main->end() || g_frame - it->second.frame != 1) {
      ++g_st.age1.missing;
      g_cur.check.colors = false;
    } else {
      const mp::ColorDiff d = mp::compare_colors(it->second.c, mine.c);
      g_st.age1.add(d);
      if (d.sizes_differ || d.equal != d.verts) g_cur.check.colors = false;
    }
    if (g_pending->size() < kKeep) (*g_pending)[key] = std::move(mine);
    return;
  }
  if (sun_view::in_pass() || is_char_md(rd<const uint8_t*>(ctx, kCtxModel))) return;
  if (obj == g_main_obj) g_main_ctx = ctx;
  if (g_main->size() > kKeep) g_main->clear();  // too many: forget the oldest pass, keep this one
  Colors& m = (*g_main)[key];
  m.frame = g_frame;
  mp::pack_colors(out, n, &m.c);
  m.lamp = set >= 0 && ddraw11::lamp_set_of(static_cast<int>(set), &m.set);
  g_st.lamp_kept += m.lamp;
  const auto pit = g_pending->find(key);
  if (pit != g_pending->end()) {
    g_st.age0.add(mp::compare_colors(pit->second.c, m.c));
    g_pending->erase(pit);
  }
}

namespace {
void log_ours(const char* why) {
  const ddraw11::SkinMirrorStats m = ddraw11::skin_mirror_stats();
  const double n = g_st.o_calls ? double(g_st.o_calls) : 1.0;
  CORE_LOG("mirror_props: %s: in place of the engine: prop draws asked %llu, ours %llu (%.1f%%), pieces %llu, part "
           "drawn %llu; ours per object %.4f ms; left to the engine: no pose %llu, pose not age 1 %llu, no colors "
           "%llu, color count %llu, no skin state %llu, dead texture %llu; GPU draws %llu, refused %llu; lamp sets "
           "%llu (full %llu)",
           why, (unsigned long long)g_st.o_calls, (unsigned long long)g_st.o_ours, 100.0 * double(g_st.o_ours) / n,
           (unsigned long long)g_st.o_pieces, (unsigned long long)g_st.o_part,
           g_st.o_ours ? g_st.o_ms / double(g_st.o_ours) : 0.0, (unsigned long long)g_st.s_no_pose,
           (unsigned long long)g_st.s_old_pose, (unsigned long long)g_st.s_no_colors,
           (unsigned long long)g_st.s_bad_colors, (unsigned long long)g_st.s_no_skin,
           (unsigned long long)g_st.s_tex_dead, (unsigned long long)m.draws, (unsigned long long)m.refused,
           (unsigned long long)g_st.s_lamp, (unsigned long long)g_st.s_lamp_full);
}
}  // namespace

bool draw_instead(const uint8_t* obj, bool is_char) {
  if (!g_ours || is_char || !obj || !water_mirror::in_pass()) return false;
  const uint64_t t0 = ticks();
  ++g_st.o_calls;
  const Cur keep = g_cur;
  g_cur = Cur{};
  g_cur.obj = obj;
  bool done = false;
  if (decide_ours()) {
    skin_tiles::PoseView pv;
    const int want = skin_tiles::pose_of(obj, &pv) ? pv.npieces : 0;
    const int got = draw_ours(0);
    g_st.o_pieces += static_cast<uint64_t>(got);
    if (got > 0 && got < want) ++g_st.o_part;  // some pieces drawn: the engine's draw would double them
    done = got > 0;
  }
  g_cur = keep;
  if (done) (*g_used)[obj] = g_frame;
  if (done) ++g_st.o_ours, g_st.o_ms += double(ticks() - t0) * g_tick_ms;
  return done;
}

bool used(const uint8_t* obj) {
  if (!g_used) return false;
  const auto it = g_used->find(obj);
  return it != g_used->end() && it->second == g_frame;
}

namespace {
// Colors and skin state of every piece of the kept pose; f(colors, skin) on each, false stops.
template <class F>
bool each_piece(const uint8_t* obj, F&& f) {
  skin_tiles::PoseView pv;
  if (!g_main || !g_skin || !skin_tiles::pose_of(obj, &pv) || pv.npieces <= 0) return false;
  for (int i = 0; i < pv.npieces; ++i) {
    const auto c = g_main->find(Key{obj, pv.pieces[i].piece});
    const auto k = g_skin->find(skin_key(obj, rd<uint32_t>(pv.pieces[i].piece, kPieceSkin)));
    if (c == g_main->end() || k == g_skin->end() || !f(c->second, k->second)) return false;
  }
  return true;
}
}  // namespace

bool can_hold(const uint8_t* obj) {
  // A skin shared by two pieces is seen twice: both frames are right before hold().
  return each_piece(obj, [](Colors& c, SkinState& k) { return c.frame + 1 == g_frame && k.frame + 1 == g_frame; });
}

void hold(const uint8_t* obj) {
  each_piece(obj, [](Colors& c, SkinState& k) { return c.frame = k.frame = g_frame, true; });
}

}  // namespace mm9r::mirror_props
