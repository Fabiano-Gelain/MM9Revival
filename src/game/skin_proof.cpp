#include "game/skin_proof.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "core/ini.h"
#include "core/log.h"
#include "core/meters.h"
#include "core/skin_pose.h"
#include "ddraw11/ddraw11.h"
#include "game/render_attach.h"
#include "game/skin_tiles.h"
#include "game/sun_view.h"

namespace mm9r::skin_proof {
namespace {

namespace sp = core::skin_pose;

// Draw context (decompile 0x10076154): +0x0c model data (+4 file name, +0x204 checked by SetupVerts), +0x10 object,
// +0x320 world matrix (+0x360 view x world, no projection), +0x460 LOD morph (other loop in 0x1003d724).
constexpr size_t kCtxModel = 0x0c, kCtxObject = 0x10, kCtxWorld = 0x320, kCtxMorph = 0x460;
constexpr size_t kModelSetupVer = 0x204;
// Piece: +4 source vertices (0x20 bytes: +0 weight list, +4 ushort weight count).
constexpr size_t kPieceSrc = 4, kSrcStride = 0x20, kOutStride = 0x20;
constexpr size_t kPieceTris = 0x18;  // triangle count (list at +0x14, 0x20 bytes each; 0x1003cca0)
constexpr uint64_t kLogFrames = 600;
uint64_t g_base_ctx360 = 0;
uint64_t g_setups = 0, g_setup_world = 0, g_setup_fail = 0;

bool g_on = false;
uint64_t g_frame = 0, g_logged_frame = 0;
double g_tick_ms = 0;

struct Pose {
  uint64_t frame = 0;
  bool from_pass = false;
  std::vector<double> pw;    // 4 per vertex
  std::vector<float> nodes;  // world nodes of that call
};
struct Key {
  const void* obj;
  const void* piece;
  bool operator==(const Key& o) const { return obj == o.obj && piece == o.piece; }
};
struct KeyHash {
  size_t operator()(const Key& k) const {
    return std::hash<const void*>()(k.obj) * 31u ^ std::hash<const void*>()(k.piece);
  }
};
std::unordered_map<Key, Pose, KeyHash>* g_poses = nullptr;

struct Stats {
  uint64_t calls_main = 0, calls_pass = 0, calls_other = 0, morph = 0, singular = 0, no_setup = 0, base_world = 0;
  double node_diff_max = 0, cam_diff_max = 0, self_max = 0;
  uint64_t rep_verts = 0, rep_exact = 0;
  double rep_max = 0;
  uint64_t cmp_calls = 0, cmp_pass_from_main = 0, cmp_main_from_pass = 0, cmp_pass_from_pass = 0;
  uint64_t cmp_verts = 0, over_001 = 0, over_1 = 0, behind = 0, count_mismatch = 0;
  double err_max = 0, err_sum = 0, z_max = 0, rhw_rel_max = 0;
  uint64_t pass_engine_ticks = 0, main_engine_ticks = 0, pose_ticks = 0, pose_verts = 0, pass_verts = 0;
  uint32_t setup_ver[8] = {};  // +0x204 values 0..6, 7 = other
  uint64_t setup_ticks_pass = 0, setup_ticks_main = 0, setups_pass = 0;
  uint64_t weights[6] = {};  // vertices by weight count 0..4, 5 = more
  uint32_t weights_max = 0, nodes_max = 0;
  uint32_t samples = 0;
  uint64_t piece_tris_pass = 0;  // triangles of the pieces drawn in tile passes (piece +0x18)
} g_s, g_total;

void add(Stats& t, const Stats& s) {
  t.calls_main += s.calls_main, t.calls_pass += s.calls_pass, t.calls_other += s.calls_other, t.morph += s.morph;
  t.singular += s.singular, t.rep_verts += s.rep_verts, t.rep_exact += s.rep_exact;
  t.no_setup += s.no_setup, t.base_world += s.base_world;
  t.node_diff_max = (std::max)(t.node_diff_max, s.node_diff_max);
  t.cam_diff_max = (std::max)(t.cam_diff_max, s.cam_diff_max);
  t.self_max = (std::max)(t.self_max, s.self_max);
  t.rep_max = (std::max)(t.rep_max, s.rep_max);
  t.cmp_calls += s.cmp_calls, t.cmp_pass_from_main += s.cmp_pass_from_main;
  t.cmp_main_from_pass += s.cmp_main_from_pass;
  t.cmp_pass_from_pass += s.cmp_pass_from_pass, t.cmp_verts += s.cmp_verts, t.over_001 += s.over_001;
  t.over_1 += s.over_1, t.behind += s.behind, t.count_mismatch += s.count_mismatch;
  t.err_max = (std::max)(t.err_max, s.err_max), t.err_sum += s.err_sum, t.z_max = (std::max)(t.z_max, s.z_max);
  t.rhw_rel_max = (std::max)(t.rhw_rel_max, s.rhw_rel_max);
  t.pass_engine_ticks += s.pass_engine_ticks, t.main_engine_ticks += s.main_engine_ticks;
  t.pose_ticks += s.pose_ticks, t.pose_verts += s.pose_verts, t.pass_verts += s.pass_verts;
  for (int i = 0; i < 8; ++i) t.setup_ver[i] += s.setup_ver[i];
  t.setup_ticks_pass += s.setup_ticks_pass, t.setup_ticks_main += s.setup_ticks_main, t.setups_pass += s.setups_pass;
  for (int i = 0; i < 6; ++i) t.weights[i] += s.weights[i];
  t.piece_tris_pass += s.piece_tris_pass;
  t.weights_max = (std::max)(t.weights_max, s.weights_max), t.nodes_max = (std::max)(t.nodes_max, s.nodes_max);
}

void log_stats(const char* why, const Stats& s, uint64_t frames) {
  const double f = frames ? double(frames) : 1.0;
  CORE_LOG("skin_proof: %s: %llu frames; calls main %llu pass %llu other %llu, morph %llu, singular %llu, without "
           "setup %llu, base = ctx world %llu, = ctx +0x360 %llu; setups %llu (world flag %llu, failed %llu); replica verts %llu exact "
           "%llu (max %.3g px); world pose in its own camera max %.4g px; camera from node 0 vs others max %.3g",
           why, (unsigned long long)frames, (unsigned long long)s.calls_main, (unsigned long long)s.calls_pass,
           (unsigned long long)s.calls_other, (unsigned long long)s.morph, (unsigned long long)s.singular,
           (unsigned long long)s.no_setup, (unsigned long long)s.base_world, (unsigned long long)g_base_ctx360,
           (unsigned long long)g_setups,
           (unsigned long long)g_setup_world, (unsigned long long)g_setup_fail, (unsigned long long)s.rep_verts,
           (unsigned long long)s.rep_exact, s.rep_max, s.self_max, s.cam_diff_max);
  CORE_LOG("skin_proof: %s: reprojected calls %llu (tile from main %llu, main from tile %llu, tile from tile %llu), "
           "verts %llu, error max %.4f px mean %.5f, over 0.01 px %llu, over 1 px %llu, z max %.3g, rhw rel max %.3g, "
           "behind %llu, count differs %llu; world nodes vs the kept pose max %.3g",
           why, (unsigned long long)s.cmp_calls, (unsigned long long)s.cmp_pass_from_main,
           (unsigned long long)s.cmp_main_from_pass, (unsigned long long)s.cmp_pass_from_pass,
           (unsigned long long)s.cmp_verts, s.err_max, s.cmp_verts ? s.err_sum / double(s.cmp_verts) : 0.0,
           (unsigned long long)s.over_001, (unsigned long long)s.over_1, s.z_max, s.rhw_rel_max,
           (unsigned long long)s.behind, (unsigned long long)s.count_mismatch, s.node_diff_max);
  CORE_LOG("skin_proof: %s: vertices by weight count 0:%llu 1:%llu 2:%llu 3:%llu 4:%llu more:%llu, max %u; nodes per "
           "model max %u",
           why, (unsigned long long)s.weights[0], (unsigned long long)s.weights[1], (unsigned long long)s.weights[2],
           (unsigned long long)s.weights[3], (unsigned long long)s.weights[4], (unsigned long long)s.weights[5],
           s.weights_max, s.nodes_max);
  CORE_LOG("skin_proof: %s: per frame: SetupTransforms in tile passes %.3f ms (%.1f calls), in the game view %.3f ms",
           why, s.setup_ticks_pass * g_tick_ms / f, s.setups_pass / f, s.setup_ticks_main * g_tick_ms / f);
  CORE_LOG("skin_proof: %s: per frame: engine vertex call in tile passes %.3f ms (%.0f verts), in the game view %.3f "
           "ms; our world pose %.3f ms (%.0f verts); model +0x204: 0:%u 1:%u 2:%u 3:%u 4:%u 5:%u 6:%u other:%u",
           why, s.pass_engine_ticks * g_tick_ms / f, s.pass_verts / f, s.main_engine_ticks * g_tick_ms / f,
           s.pose_ticks * g_tick_ms / f, s.pose_verts / f, s.setup_ver[0], s.setup_ver[1], s.setup_ver[2],
           s.setup_ver[3], s.setup_ver[4], s.setup_ver[5], s.setup_ver[6], s.setup_ver[7]);
  const ddraw11::TileStateStats t = ddraw11::tile_state_stats();  // since start, sun and lamp tiles
  CORE_LOG("skin_proof: %s: piece triangles in tile calls %llu (%.0f per frame); tile draws so far %llu, triangles "
           "%llu, prim list/strip/fan %llu/%llu/%llu, indexed %llu, cull none/cw/ccw %llu/%llu/%llu, zfunc le/less "
           "%llu/%llu, Z write off %llu, blend %llu (alpha tex %llu), alpha test %llu (alpha tex %llu, func greater/"
           "gequal/notequal %llu/%llu/%llu, ref max %u), texture none %llu with alpha %llu, stage 1 %llu",
           why, (unsigned long long)s.piece_tris_pass, s.piece_tris_pass / f, (unsigned long long)t.draws,
           (unsigned long long)t.tris, (unsigned long long)t.prim[4], (unsigned long long)t.prim[5],
           (unsigned long long)t.prim[6], (unsigned long long)t.indexed, (unsigned long long)t.cull[1],
           (unsigned long long)t.cull[2], (unsigned long long)t.cull[3], (unsigned long long)t.zfunc[4],
           (unsigned long long)t.zfunc[2], (unsigned long long)t.zwrite_off, (unsigned long long)t.blend,
           (unsigned long long)t.blend_alpha_tex, (unsigned long long)t.atest, (unsigned long long)t.atest_alpha_tex,
           (unsigned long long)t.afunc[5], (unsigned long long)t.afunc[7], (unsigned long long)t.afunc[6], t.aref_max,
           (unsigned long long)t.tex_none, (unsigned long long)t.tex_alpha, (unsigned long long)t.tex_stage1);
}

uint64_t now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return static_cast<uint64_t>(t.QuadPart);
}

template <class T>
T rd(const void* p, size_t off) {
  T v;
  std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
  return v;
}

const float* W_ctx(const uint8_t* ctx) { return reinterpret_cast<const float*>(ctx + kCtxWorld); }

void after_swap() {
  if (!g_on) return;
  ++g_frame;
  if (g_poses) g_poses->clear();
  if (g_frame - g_logged_frame >= kLogFrames) {
    log_stats("last 600", g_s, g_frame - g_logged_frame);
    add(g_total, g_s);
    g_s = Stats{};
    g_logged_frame = g_frame;
  }
}

void on_term() {
  if (!g_on) return;
  add(g_total, g_s);
  g_s = Stats{};
  log_stats("total", g_total, g_frame);
  if (g_poses) g_poses->clear();
}

}  // namespace

bool on() { return g_on; }

void install() {
  g_on = core::meters::add("skin_proof", core::meters::Class::heavy,
                           "F5.6j2b: a model's pose kept in world space once per frame and projected into a tile "
                           "camera = the engine's own tile vertices (max px error); engine vertex call cost") ||
         core::ini::get_int("Debug", "SkinProof", 0) == 1;
  if (!g_on) return;
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_tick_ms = 1000.0 / double(f.QuadPart);
  g_poses = new std::unordered_map<Key, Pose, KeyHash>();
  render_attach::on_swap(nullptr, &after_swap);
  render_attach::on_term(&on_term);
  render_attach::install();
}

void note_setup(uint64_t ticks, bool ok, bool world_flag) {
  if (!g_on) return;
  if (sun_view::in_pass()) {
    g_s.setup_ticks_pass += ticks;
    ++g_s.setups_pass;
  } else {
    g_s.setup_ticks_main += ticks;
  }
  ++g_setups;
  g_setup_fail += !ok;
  g_setup_world += world_flag;
}

void note(const uint8_t* ctx, const uint8_t* piece, const uint8_t* out, const float* nodes, uint32_t n, bool main,
          bool pass, uint64_t call_ticks) {
  if (!g_on || !g_poses || !n) return;
  const skin_tiles::Setup& g_last = skin_tiles::last_setup();
  Stats& s = g_s;
  if (!main) {
    ++s.calls_other;
    return;
  }
  if (pass) {
    ++s.calls_pass;
    s.pass_engine_ticks += call_ticks;
    s.pass_verts += n;
    s.piece_tris_pass += rd<uint32_t>(piece, kPieceTris);
  } else {
    ++s.calls_main;
    s.main_engine_ticks += call_ticks;
  }
  const uint8_t* md = rd<const uint8_t*>(ctx, kCtxModel);
  if (md) {
    const uint32_t v = rd<uint32_t>(md, kModelSetupVer);
    ++s.setup_ver[v < 7 ? v : 7];
  }
  if (rd<uint32_t>(ctx, kCtxMorph) != 0) {
    ++s.morph;
    return;
  }
  // SetupTransforms of this model draw left B x N (B = its base matrix, the draw's view x world ctx +0x360 in every
  // call seen) and the engine then put the projection in front (in place, or into ctx +0x614 by 0x1007a974): the
  // world nodes are W x inv(B) x (B x N), W = ctx +0x320.
  if (!g_last.arr || g_last.model != md || g_last.nodes.empty()) {
    ++s.no_setup;
    return;
  }
  const uint32_t ncount = uint32_t(g_last.nodes.size() / 16);
  s.nodes_max = (std::max)(s.nodes_max, ncount);
  s.base_world += g_last.base == ctx + kCtxWorld;
  g_base_ctx360 += g_last.base == ctx + 0x360;
  std::vector<float> nwv(g_last.nodes.size());
  {
    double wd[16], bd[16], bi[16], m[16];
    sp::to_double(W_ctx(ctx), wd);
    sp::to_double(g_last.base_m, bd);
    if (!sp::inverse(bd, bi)) {
      ++s.singular;
      return;
    }
    sp::mul(wd, bi, m);
    for (uint32_t k = 0; k < ncount; ++k) {
      double nk[16], o[16];
      sp::to_double(&g_last.nodes[size_t(k) * 16], nk);
      sp::mul(m, nk, o);
      for (int i = 0; i < 16; ++i) nwv[size_t(k) * 16 + i] = static_cast<float>(o[i]);
    }
  }
  const float* nw = nwv.data();
  double cam[16];
  if (!sp::camera_from_node(nodes, nw, &cam[0])) {
    ++s.singular;
    return;
  }
  for (uint32_t k = 1; k < ncount && k < 4; ++k) {  // the same camera from other nodes
    double ck[16];
    if (!sp::camera_from_node(nodes + size_t(k) * 16, nw + size_t(k) * 16, ck)) continue;
    for (int i = 0; i < 16; ++i)
      s.cam_diff_max = (std::max)(s.cam_diff_max, std::fabs(ck[i] - cam[i]) / (1.0 + std::fabs(cam[i])));
  }
  const uint8_t* src = rd<const uint8_t*>(piece, kPieceSrc);
  const uint64_t t0 = now();
  std::vector<double> pw(size_t(n) * 4);
  bool bad_index = false;
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* v = src + size_t(i) * kSrcStride;
    const auto* w = rd<const sp::Weight*>(v, 0);
    const uint16_t cnt = rd<uint16_t>(v, 4);
    ++s.weights[cnt < 5 ? cnt : 5];
    s.weights_max = (std::max)(s.weights_max, uint32_t(cnt));
    for (uint16_t k = 0; k < cnt; ++k) bad_index = bad_index || w[k].node >= ncount;
    if (bad_index) break;
    sp::skin_world(nw, w, cnt, &pw[size_t(i) * 4]);
  }
  s.pose_ticks += now() - t0;
  s.pose_verts += n;
  if (bad_index) {
    ++s.singular;
    return;
  }
  // Replica (engine nodes, float, bit for bit) and the world pose projected with this call's own camera.
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* v = src + size_t(i) * kSrcStride;
    float clip[4], scr[4], eng[4];
    sp::skin_clip(nodes, rd<const sp::Weight*>(v, 0), rd<uint16_t>(v, 4), clip);
    sp::to_screen(clip, scr);
    std::memcpy(eng, out + size_t(i) * kOutStride, sizeof eng);
    ++s.rep_verts;
    if (std::memcmp(scr, eng, 16) == 0) ++s.rep_exact;
    else if (std::isfinite(scr[0]) && std::isfinite(eng[0]))
      s.rep_max = (std::max)(s.rep_max, double((std::max)(std::fabs(scr[0] - eng[0]), std::fabs(scr[1] - eng[1]))));
    double got[4];
    sp::world_to_screen(cam, &pw[size_t(i) * 4], got);
    if (eng[3] > 0 && got[3] > 0)
      s.self_max = (std::max)(s.self_max, (std::max)(std::fabs(got[0] - eng[0]), std::fabs(got[1] - eng[1])));
  }
  const Key key{rd<const void*>(ctx, kCtxObject), piece};
  auto it = g_poses->find(key);
  if (it == g_poses->end() || it->second.frame != g_frame) {
    Pose& p = (*g_poses)[key];
    p.frame = g_frame;
    p.from_pass = pass;
    p.pw = std::move(pw);
    p.nodes = nwv;
    return;
  }
  // A kept pose of this piece in this frame: project it with this call's camera and compare with the engine.
  const Pose& p = it->second;
  ++s.cmp_calls;
  if (pass && !p.from_pass) ++s.cmp_pass_from_main;
  else if (!pass && p.from_pass) ++s.cmp_main_from_pass;
  else if (pass) ++s.cmp_pass_from_pass;
  if (p.pw.size() != size_t(n) * 4 || p.nodes.size() != nwv.size()) {
    ++s.count_mismatch;
    return;
  }
  for (size_t i = 0; i < p.nodes.size(); ++i)
    s.node_diff_max = (std::max)(s.node_diff_max, double(std::fabs(p.nodes[i] - nwv[i])));
  double worst = 0;
  for (uint32_t i = 0; i < n; ++i) {
    float eng[4];
    std::memcpy(eng, out + size_t(i) * kOutStride, sizeof eng);
    double got[4];
    sp::world_to_screen(cam, &p.pw[size_t(i) * 4], got);
    if (!(eng[3] > 0) || !(got[3] > 0)) {
      ++s.behind;
      continue;
    }
    const double e = (std::max)(std::fabs(got[0] - eng[0]), std::fabs(got[1] - eng[1]));
    ++s.cmp_verts;
    s.err_sum += e;
    worst = (std::max)(worst, e);
    s.over_001 += e > 0.01;
    s.over_1 += e > 1.0;
    s.z_max = (std::max)(s.z_max, std::fabs(got[2] - eng[2]));
    s.rhw_rel_max = (std::max)(s.rhw_rel_max, std::fabs(got[3] - eng[3]) / eng[3]);
  }
  s.err_max = (std::max)(s.err_max, worst);
  if (worst > 1.0 && g_total.samples + s.samples < 12) {
    ++s.samples;
    char nm[48] = "?";
    if (md) {
      const char* name = rd<const char*>(md, 4);
      if (name && !IsBadReadPtr(name, 1)) std::snprintf(nm, sizeof nm, "%s", name);
    }
    CORE_LOG("skin_proof: frame %llu %s %p piece %p (%u verts): %s pose into a %s camera, worst %.2f px",
             (unsigned long long)g_frame, nm, key.obj, piece, n, p.from_pass ? "tile" : "game-view",
             pass ? "tile" : "game-view", worst);
  }
}

}  // namespace mm9r::skin_proof
