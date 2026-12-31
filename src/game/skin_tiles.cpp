#include "game/skin_tiles.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/skin_pose.h"
#include "core/wall_skip.h"
#include "ddraw11/ddraw11.h"
#include "game/mirror_props.h"
#include "game/render_attach.h"
#include "game/skin_proof.h"
#include "game/sun_view.h"

namespace mm9r::skin_tiles {
namespace {

namespace sp = core::skin_pose;

// Draw context (decompile 0x10076154): +0x0c model data, +0x10 object, +0x320 world matrix.
constexpr size_t kCtxModel = 0x0c, kCtxObject = 0x10, kCtxWorld = 0x320;
// LOD level of the draw (ctx +0x45c, 0x1003d3e0 param_1[0x117]): 0 = the model's pieces, k = entry k - 1 of each
// piece's LOD list (piece +0x38, 0x24 bytes each, count +0x3c). Model data +0x38 piece list, +0x3c count.
constexpr size_t kCtxLod = 0x45c, kPieceLods = 0x38, kPieceLodCount = 0x3c, kLodStride = 0x24;
constexpr size_t kModelPieces = 0x38, kModelPieceCount = 0x3c;
// LOD piece (0x1003d3e0 / 0x1003cca0): +4 source vertices (0x20 bytes), +8 count, +0x14 triangles (0x20 bytes),
// +0x18 count.
constexpr size_t kPieceSrc = 4, kPieceVerts = 8, kPieceTris = 0x14, kPieceTriCount = 0x18;
// SetupTransforms (decompile 0x100805b0): fastcall, ecx = tracker block on the model draw's stack; block +0xe4 base
// matrix, +0xe8 node array out, +0xec world flag, +0x1a4 model data (+0x78 node count).
constexpr uintptr_t kSetupRva = 0x805b0;
constexpr uint8_t kSetupBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x18, 0x89, 0x1c, 0x24};
constexpr size_t kBlockBase = 0xe4, kBlockOut = 0xe8, kBlockFlag = 0xec, kBlockModel = 0x1a4, kModelNodeCount = 0x78;
using SetupFn = int(__fastcall*)(uint8_t* block);

SetupFn g_setup_orig = nullptr;
uintptr_t g_setup_addr = 0;
bool g_on = false;
Setup g_last;
uint64_t g_frame = 1;
float g_shift = 0.5f;  // [Debug] GpuTileShift: logical pixels (the client's draws get the D3D7 half pixel)
bool g_lod0 = true;  // [Debug] GpuTileLod0: draw the LOD 0 piece whatever LOD the game view drew
int g_cull = 1;        // [Debug] GpuTileCull: 0 none, 1 back (the engine drops back faces itself), 2 front

struct Pose {
  uint64_t frame = 0;
  const void* model = nullptr;
  bool ok = false;          // W, B and the nodes were taken
  bool world_done = false;  // nw made
  float w[16], b[16];
  std::vector<float> bn;  // engine nodes B x N
  std::vector<float> nw;  // world nodes
  std::vector<ddraw11::SkinPiece> pieces;
  uint64_t asked = 0;  // frame of the last tile asked
  // Standing still (F5.5ib7b): world nodes of the draw before, draws in a row equal to it, the object's own fields then.
  std::vector<float> ref;
  uint32_t still = 0;
  bool fresh = false;  // drawn since can_hold looked last
  uint8_t fields[0x3c] = {};
};
// Object +0x88 flags .. color .. rotation .. scale (+0xb4), position +0x16c.
constexpr size_t kObjFields = 0x88, kObjFieldsLen = 0x30, kObjPos = 0x16c, kObjModel = 0x1cc;
void read_fields(const void* obj, uint8_t out[0x3c]) {
  std::memcpy(out, static_cast<const uint8_t*>(obj) + kObjFields, kObjFieldsLen);
  std::memcpy(out + kObjFieldsLen, static_cast<const uint8_t*>(obj) + kObjPos, 12);
}
std::unordered_map<const void*, Pose>* g_poses = nullptr;
Stats g_st = {};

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

int __fastcall setup_detour(uint8_t* block) {
  const bool meter = skin_proof::on();
  const uint64_t t0 = meter ? ticks() : 0;
  const int r = g_setup_orig(block);
  if (!r) {
    g_last.arr = nullptr;
    if (meter) skin_proof::note_setup(ticks() - t0, false, false);
    return r;
  }
  const uint8_t* md = rd<const uint8_t*>(block, kBlockModel);
  const auto* arr = rd<const float*>(block, kBlockOut);
  const uint32_t count = md ? rd<uint32_t>(md, kModelNodeCount) : 0;
  g_last.arr = arr && count && count < 1024 ? arr : nullptr;
  g_last.base = rd<const void*>(block, kBlockBase);
  g_last.model = md;
  g_last.flag = rd<uint32_t>(block, kBlockFlag);
  if (g_last.base) std::memcpy(g_last.base_m, g_last.base, sizeof g_last.base_m);
  else g_last.arr = nullptr;
  if (g_last.arr) g_last.nodes.assign(arr, arr + size_t(count) * 16);
  if (meter) skin_proof::note_setup(ticks() - t0, true, g_last.flag != 0);
  return r;
}

void unhook(const char* why) {
  if (!g_setup_addr) return;
  core::hook::remove(g_setup_addr, "d3d.ren SetupTransforms (skin_tiles)");
  CORE_LOG("skin_tiles: SetupTransforms unhooked (%s)", why);
  g_setup_addr = 0;
  g_setup_orig = nullptr;
}

void on_attach(uint8_t*) {
  if (g_setup_addr) {  // d3d.ren went away without Term: its memory may be gone, so it is not touched
    CORE_LOG("skin_tiles: renderer attached again without Term; old hook at %08x left as is", unsigned(g_setup_addr));
    g_setup_addr = 0;
  }
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) return;
  const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
  if (core::hook::install(base + kSetupRva, kSetupBytes, reinterpret_cast<void*>(&setup_detour),
                          reinterpret_cast<void**>(&g_setup_orig), "d3d.ren SetupTransforms (skin_tiles)"))
    g_setup_addr = base + kSetupRva;
  CORE_LOG("skin_tiles: SetupTransforms %s", g_setup_addr ? "hooked" : "not hooked");
}

void on_term() {
  unhook("renderer Term");
  g_last.arr = nullptr;
  if (g_poses) g_poses->clear();
}

void after_swap() {
  ++g_frame;
  if (g_poses && (g_frame & 1023) == 0)  // objects gone: their entries go after a while
    for (auto it = g_poses->begin(); it != g_poses->end();)
      it = g_frame - it->second.frame > 600 ? g_poses->erase(it) : std::next(it);
}

// World nodes of a pose: W x inv(B) x (B x N), in double (core/skin_pose.h).
bool make_world(Pose& p) {
  if (p.world_done) return !p.nw.empty();
  p.world_done = true;
  double wd[16], bd[16], bi[16], m[16];
  sp::to_double(p.w, wd);
  sp::to_double(p.b, bd);
  if (!sp::inverse(bd, bi)) {
    ++g_st.singular;
    return false;
  }
  sp::mul(wd, bi, m);
  const size_t count = p.bn.size() / 16;
  p.nw.resize(p.bn.size());
  for (size_t k = 0; k < count; ++k) {
    double nk[16], o[16];
    sp::to_double(&p.bn[k * 16], nk);
    sp::mul(m, nk, o);
    for (int i = 0; i < 16; ++i) p.nw[k * 16 + i] = static_cast<float>(o[i]);
  }
  return true;
}

}  // namespace

void install() {
  g_on = core::ini::get_int("Render", "LampShadows", 1) != 0 || core::ini::get_int("Render", "Shadows", 0) != 0 || core::ini::get_int("Debug", "SkinProof", 0) == 1 ||
         skin_proof::on() || mirror_props::on();
  if (!g_on) return;
  g_shift = static_cast<float>(std::atof(core::ini::get_str("Debug", "GpuTileShift", "0.5").c_str()));
  g_cull = core::ini::get_int("Debug", "GpuTileCull", 1);
  g_lod0 = core::ini::get_int("Debug", "GpuTileLod0", 1) != 0;
  g_poses = new std::unordered_map<const void*, Pose>();
  render_attach::on_swap(nullptr, &after_swap);
  render_attach::on_attach(&on_attach);
  render_attach::on_term(&on_term);
  render_attach::install();
  CORE_LOG("skin_tiles: on (shift %.2f, cull %d)", g_shift, g_cull);
}

bool hooked() { return g_setup_addr != 0; }

const Setup& last_setup() { return g_last; }

void note_main(const uint8_t* ctx, const uint8_t* piece) {
  if (!g_poses || !piece) return;
  ++g_st.notes;
  const void* obj = rd<const void*>(ctx, kCtxObject);
  const void* md = rd<const void*>(ctx, kCtxModel);
  if (!obj) return;
  Pose& p = (*g_poses)[obj];
  if (p.frame != g_frame || p.model != md) {
    ++g_st.objects;
    p.frame = g_frame;
    p.model = md;
    p.world_done = false;
    p.fresh = true;
    read_fields(obj, p.fields);
    p.pieces.clear();
    p.ok = g_last.arr && g_last.model == md && !g_last.nodes.empty();
    if (p.ok) {
      std::memcpy(p.w, ctx + kCtxWorld, sizeof p.w);
      std::memcpy(p.b, g_last.base_m, sizeof p.b);
      p.bn = g_last.nodes;
    } else {
      ++g_st.no_setup;
    }
  }
  // The LOD 0 piece of a lower-detail draw: the model piece whose LOD list holds this one.
  if (rd<uint32_t>(ctx, kCtxLod) > 0) {
    ++g_st.lod_notes;
    if (g_lod0) {
      const uint8_t* base = lod0_piece(ctx, piece);
      if (base != piece) {
        piece = base;
        ++g_st.lod_mapped;
      }
    }
  }
  for (const ddraw11::SkinPiece& q : p.pieces)
    if (q.piece == piece) return;  // drawn again this frame (another view)
  p.pieces.push_back({piece, rd<const uint8_t*>(piece, kPieceSrc), rd<const uint8_t*>(piece, kPieceTris),
                      rd<uint32_t>(piece, kPieceVerts), rd<uint32_t>(piece, kPieceTriCount)});
}

const uint8_t* lod0_piece(const uint8_t* ctx, const uint8_t* piece) {
  const uint32_t lod = rd<uint32_t>(ctx, kCtxLod);
  const uint8_t* md = rd<const uint8_t*>(ctx, kCtxModel);
  if (lod == 0 || !md) return piece;
  const uint8_t* list = rd<const uint8_t*>(md, kModelPieces);
  const uint32_t count = rd<uint32_t>(md, kModelPieceCount);
  for (uint32_t i = 0; list && i < count && i < 64; ++i) {
    const uint8_t* b = rd<const uint8_t*>(list, size_t(i) * 4);
    if (b && lod <= rd<uint32_t>(b, kPieceLodCount) &&
        rd<const uint8_t*>(b, kPieceLods) + size_t(lod - 1) * kLodStride == piece)
      return b;
  }
  return piece;
}

bool pose_of(const void* obj, PoseView* out) {
  if (!g_poses || !obj) return false;
  const auto it = g_poses->find(obj);
  if (it == g_poses->end()) return false;
  Pose& p = it->second;
  out->age = g_frame >= p.frame ? g_frame - p.frame : ~0ull;
  out->model = p.model;
  out->ok = p.ok;
  out->nw = p.ok && make_world(p) ? p.nw.data() : nullptr;
  out->nodes = static_cast<uint32_t>(p.bn.size() / 16);
  out->pieces = p.pieces.data();
  out->npieces = static_cast<int>(p.pieces.size());
  return true;
}

bool draw_tile(const void* obj, int tile, const float view[16], const float proj[16], bool top) {
  if (!g_poses || !obj) return false;
  (*g_poses)[obj].asked = g_frame;
  const auto it = g_poses->find(obj);
  if (it == g_poses->end() || it->second.frame != g_frame || !it->second.ok || it->second.pieces.empty()) {
    ++g_st.no_pose;
    return false;
  }
  Pose& p = it->second;
  if (!make_world(p)) return false;
  if (!ddraw11::skin_tile(tile, view, proj, p.nw.data(), static_cast<uint32_t>(p.nw.size() / 16), p.pieces.data(),
                          static_cast<int>(p.pieces.size()), g_shift, g_cull, top)) {
    ++g_st.refused;
    return false;
  }
  ++g_st.tiles;
  return true;
}

Stats stats() { return g_st; }

bool tile_asked(const void* obj) {
  if (!g_poses) return false;
  const auto it = g_poses->find(obj);
  return it != g_poses->end() && it->second.asked && g_frame - it->second.asked <= 4;
}

bool can_hold(const uint8_t* obj) {
  if (!g_poses) return false;
  const auto it = g_poses->find(obj);
  if (it == g_poses->end()) return false;
  Pose& p = it->second;
  if (p.frame + 1 != g_frame || !p.ok || !p.world_done || p.nw.empty() || p.model != rd<const void*>(obj, kObjModel)) return false;
  if (p.fresh) {
    p.fresh = false;
    bool same = p.ref.size() == p.nw.size();
    for (size_t i = 0; i < p.nw.size() && same; ++i) same = std::abs(p.nw[i] - p.ref[i]) <= 0.002f;
    // The first pose stays the reference: a slow drift must not pass as standing still.
    if (same) ++p.still;
    else p.still = 0, p.ref = p.nw;
  }
  uint8_t now[0x3c];
  read_fields(obj, now);
  if (std::memcmp(now, p.fields, sizeof now)) p.still = 0;
  return p.still >= core::wall_skip::kStill;
}

void hold(const uint8_t* obj) {
  if (!g_poses) return;
  const auto it = g_poses->find(obj);
  if (it != g_poses->end()) it->second.frame = g_frame;
}

}  // namespace mm9r::skin_tiles
