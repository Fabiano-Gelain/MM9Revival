#include "game/mirror_gpu.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "core/hook.h"
#include "core/fast_clock.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/mirror_geo.h"
#include "core/reproject.h"
#include "ddraw11/ddraw11.h"
#include "game/render_attach.h"
#include "game/shot_meter.h"
#include "game/water_mirror.h"

namespace mm9r::mirror_gpu {
namespace {

namespace mg = core::mirror_geo;

// d3d.ren world polygon draw (water_gpu.md): cdecl, the polygon at [esp+4] (read as [ebp+8]); keeps ebx, esi, edi;
// ends in DrawPrimitive fan FVF 0x2c4 returning to 0x100685a2. push ebp; mov ebp, esp; mov eax, 0x1b40.
constexpr uintptr_t kPolyDrawRva = 0x66bc0;
constexpr uint8_t kPolyDrawBytes[] = {0x55, 0x8b, 0xec, 0xb8, 0x40, 0x1b, 0x00, 0x00};
// Globals (d3d.ren RVAs): T-junction corner lists on (0x10007660), color texture stage (0x10068527 path), world (+0x100 lightmap grid), lightmap u/v multipliers, the 0.5 adds of 0x10066ab0, view sides to clip.
constexpr uintptr_t kTJuncRva = 0x94f88, kTexStageRva = 0x95b40, kWorldRva = 0x9419c;
constexpr uintptr_t kLmMulU = 0x9694c, kLmMulV = 0x96950, kLmAddU = 0xb4214, kLmAddV = 0xb421c, kClipRva = 0x93b64;
// Polygon: +0x28 surface (vtable[0] = thiscall lightmap axes (out A[3], out B[3])), +0x2c lightmap data, +0x34
// lightmap origin, +0x4c / +0x52 corner list with T-junctions, +0x54 / +0x50 own corners; corner record 0x18 bytes:
// -> world position, u, v, lightmap u, v. Surface +0x30 SharedTexture, +0x0c its texture records: [1], [2] u/v
// scale, [3] IDirectDrawSurface7, [0xc] next, word +0x42 stage.
constexpr size_t kPolySurf = 0x28, kPolyLm = 0x2c, kPolyO = 0x34, kVertStride = 0x18;
constexpr uint32_t kFvf = 0x2c4;
constexpr double kClientClip = 0.1;  // the client's 3D fills [0, size - 0.1] (ddraw11 kClientClip, F3.5b)

using AxesFn = void(__fastcall*)(void* self, void* edx, float* a, float* b);  // thiscall, callee pops 8

// F5.7h2a2b (D532, D535; off by default): our draw in place of the client's world polygon draw in the mirror pass. Lightmap page bind
// 0x10061470 (cdecl poly, stage; 0 = no page), then the color texture bind (core::mirror_geo::bind_color), then the
// polygon as world positions through ddraw11::draw_world, then the client's draw count. Globals (RVAs): device,
// lightmap stage, bound records per stage, u/v scale pairs, frame stamp, use stamp, LRU head, stats block, bind count,
// draw count.
constexpr uintptr_t kLmBindRva = 0x61470;
constexpr uint8_t kLmBindBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x14, 0x89, 0x74, 0x24, 0x04};
constexpr uintptr_t kDeviceRva = 0x95cf8, kLmStageRva = 0x95b3c, kBoundRva = 0x96964, kScaleRva = 0x96944;
constexpr uintptr_t kFrameRva = 0x94198, kUseStampRva = 0x93b60, kLruRva = 0x96914, kStatsRva = 0x94fd0;
constexpr uintptr_t kBindsRva = 0x94070, kDrawsRva = 0x9414c;
constexpr uint32_t kMaxCorners = 0x80;  // the client refuses more (0x10014df0, "vertex buffer overflow")
using LmBindFn = int(__cdecl*)(const void* poly, uint32_t stage);
using SetTextureFn = HRESULT(__stdcall*)(void* dev, uint32_t stage, uint32_t surf);
using SetStateFn = HRESULT(__stdcall*)(void* dev, uint32_t state, uint32_t value);
using SetLodFn = HRESULT(__stdcall*)(uint32_t surf, uint32_t lod);
bool g_ours = false, g_meter = false;
int g_handled = 0;  // try_ours drew the polygon (the detour returns 1 without the client's draw)
struct Ours {
  uint64_t drawn = 0, outside = 0, fb_lm = 0, fb_page = 0, fb_corners = 0, fb_shared = 0, fb_rec = 0, fb_draw = 0;
  uint64_t vertices = 0;
  uint64_t ours_ticks = 0, ours_calls = 0, eng_ticks = 0, eng_calls = 0;  // mirror-pass calls: ours, the engine's
} g_ours_st;
uint64_t g_eng_t0 = 0;

void* g_orig = nullptr;
uintptr_t g_addr = 0, g_base = 0;
const uint8_t* volatile g_poly = nullptr;  // the polygon being drawn (render thread)

struct Stats {
  uint64_t clipped_same = 0, calls = 0, draws = 0, other_draws = 0, no_tex = 0, tex_other = 0, clipped = 0, compared = 0, behind = 0;
  uint64_t no_lm = 0, shifted = 0, bad_xy = 0, bad_uv = 0, bad_lm = 0, bad_rhw = 0, vertices = 0, unreadable = 0;
  double build_ms = 0;
  mg::Err worst;
  // F5.7h2a2: world polygons redrawn into side 1 (the engine's vertices) and side 2 (ours, world space on the GPU).
  uint64_t redrawn = 0, redraw_fail = 0, ours_vertices = 0, diffuse_other = 0, spec_other = 0;
  uint32_t first_diffuse = 0, first_spec = 0;
  double hook_ms = 0, side1_ms = 0, ours_ms = 0;
  uint64_t images = 0;
  mg::ImgDiff img;
} g_st;
// Ours: x y z (world), diffuse, specular, u0 v0 (color texture), u1 v1 (lightmap) = FVF 0x2c2.
constexpr uint32_t kOursFvf = 0x2c2, kOursDiffuse = 0xffffffffu, kOursSpec = 0xff000000u;
struct OursVertex {
  float p[3];
  uint32_t diffuse, spec;
  float u0, v0, u1, v1;
};
ULONGLONG g_cmp_due = 0;
bool g_side_drawn = false;  // side images hold a pass drawn since the last compare
int g_detail = 0;
constexpr int kDetailMax = 12;
ULONGLONG g_log_due = 0;

template <class T>
T rd(const void* p, size_t off) {
  T v{};
  std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
  return v;
}

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

double now_ms() {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return 1000.0 * double(t.QuadPart) / double(f.QuadPart);
}

double now_ms();

template <class T>
T& gv(uintptr_t rva) {
  return *reinterpret_cast<T*>(g_base + rva);
}
void* vfn(uint32_t obj, size_t off) { return (*reinterpret_cast<void***>(obj))[off / 4]; }
void cb_tex(void* ctx, uint32_t stage, uint32_t surf) {
  reinterpret_cast<SetTextureFn>(vfn(reinterpret_cast<uint32_t>(ctx), 0x8c))(ctx, stage, surf);
}
void cb_aref(void* ctx, uint32_t v) {
  reinterpret_cast<SetStateFn>(vfn(reinterpret_cast<uint32_t>(ctx), 0x50))(ctx, 0x18 /* ALPHAREF */, v);
}
void cb_lod(void*, uint32_t surf) { reinterpret_cast<SetLodFn>(vfn(surf, 0xbc))(surf, 0); }

// The client's world polygon draw done by us (F5.7h2a2b): same binds, the polygon in world space on the GPU. Not
// handled (the client draws): outside the mirror pass, lightmap made per draw (+0x2c), no lightmap page, too many
// corners, no SharedTexture or no texture record yet (D532), or our draw refused (the binds are then the client's own).
void try_ours_timed(const uint8_t* poly);
void __cdecl try_ours(const uint8_t* poly) {
  g_handled = 0;
  if (!g_ours || !water_mirror::in_pass()) return;
  const uint64_t t0 = core::fast_clock::now();
  try_ours_timed(poly);
  if (g_handled) g_ours_st.ours_ticks += core::fast_clock::now() - t0, ++g_ours_st.ours_calls;
}

void try_ours_timed(const uint8_t* poly) {
  Ours& o = g_ours_st;
  if (rd<uint32_t>(poly, kPolyLm) != 0) return void(++o.fb_lm);
  if (!rd<uint32_t>(poly, 0x44)) return void(++o.fb_page);
  const bool tj = gv<uint32_t>(kTJuncRva) != 0;
  const uint8_t* rec = tj ? rd<const uint8_t*>(poly, 0x4c) : poly + 0x54;
  const uint32_t n = rd<uint16_t>(poly, tj ? 0x52 : 0x50);
  if (n < 3 || n > kMaxCorners || !rec) return void(++o.fb_corners);
  const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurf);
  const uint32_t shared = surf ? rd<uint32_t>(surf, 0x30) : 0;
  if (!shared) return void(++o.fb_shared);
  const uint32_t stage = gv<uint32_t>(kTexStageRva);
  const uint32_t r = mg::find_record(shared, stage);
  if (!r) return void(++o.fb_rec);
  reinterpret_cast<LmBindFn>(g_base + kLmBindRva)(poly, gv<uint32_t>(kLmStageRva));
  void* dev = gv<void*>(kDeviceRva);
  const mg::BindEnv e{&gv<uint32_t>(kBoundRva), &gv<float>(kScaleRva), &gv<uint16_t>(kFrameRva),
                      &gv<uint16_t>(kUseStampRva), &gv<uint32_t>(kLruRva), &gv<uint32_t>(kStatsRva),
                      &gv<uint32_t>(kBindsRva), dev, &cb_tex, &cb_aref, &cb_lod};
  mg::bind_color(e, shared, r, stage);
  const float su = (&gv<float>(kScaleRva))[0], sv = (&gv<float>(kScaleRva))[1];  // stage 0 pair, as 0x10068546
  OursVertex v[kMaxCorners];
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* c = rec + i * kVertStride;
    std::memcpy(v[i].p, rd<const float*>(c, 0), 12);
    v[i].diffuse = kOursDiffuse, v[i].spec = kOursSpec;
    v[i].u0 = rd<float>(c, 4) * su, v[i].v0 = rd<float>(c, 8) * sv;
    v[i].u1 = rd<float>(c, 12), v[i].v1 = rd<float>(c, 16);
  }
  if (!ddraw11::draw_world(dev, 6 /* D3DPT_TRIANGLEFAN */, kOursFvf, v, n)) return void(++o.fb_draw);
  ++gv<uint32_t>(kDrawsRva);
  ++o.drawn, o.vertices += n;
  g_handled = 1;
}

void __cdecl count_call() {
  if (water_mirror::in_pass()) ++g_st.calls, g_eng_t0 = core::fast_clock::now();
}

void __cdecl end_call() {
  if (!g_eng_t0) return;
  const uint64_t t = core::fast_clock::now() - g_eng_t0;
  g_st.hook_ms += core::fast_clock::ms(t);
  g_ours_st.eng_ticks += t, ++g_ours_st.eng_calls;
  g_eng_t0 = 0;
}

__declspec(naked) void poly_detour() {
  __asm {
    pushad
    push dword ptr [esp + 36]
    call try_ours
    add esp, 4
    popad
    cmp dword ptr [g_handled], 0
    jne handled
    pushad
    call count_call
    popad
    mov eax, dword ptr [esp + 4]
    mov dword ptr [g_poly], eax
    push eax
    call dword ptr [g_orig]
    add esp, 4
    mov dword ptr [g_poly], 0
    pushad
    call end_call
    popad
    ret
  handled:
    mov eax, 1
    ret
  }
}

// The color texture record bound for the draw: the SharedTexture's record of the color stage.
const uint32_t* tex_record(const uint8_t* poly, uint32_t stage) {
  const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurf);
  if (!readable(surf, 0x34)) return nullptr;
  const uint8_t* st = rd<const uint8_t*>(surf, 0x30);
  if (!readable(st, 0x10)) return nullptr;
  const uint32_t* r = rd<const uint32_t*>(st, 0x0c);
  for (int n = 0; r && n < 64 && readable(r, 0x44); ++n, r = reinterpret_cast<const uint32_t*>(r[0xc]))
    if (rd<uint16_t>(r, 0x42) == (stage & 0xff)) return r;
  return nullptr;
}

// F5.7h2a2: the engine's draw as it is into side image 1; ours (the whole polygon in world space from its corner
// records, the GPU transforms and clips it) into side image 2, both with the engine's current state. A polygon without
// a texture record is not drawn by us (D524).
void redraw(const ddraw11::DrawProbe& d, const uint8_t* rec, uint32_t n, const uint32_t* tr, float su, float sv,
            const mg::Lm* lm) {
  const float* ev = reinterpret_cast<const float*>(d.v);
  for (uint32_t i = 0; i < d.count; ++i) {
    uint32_t df, sp;
    std::memcpy(&df, ev + 10 * i + 4, 4), std::memcpy(&sp, ev + 10 * i + 5, 4);
    if (df != kOursDiffuse && !g_st.diffuse_other++) g_st.first_diffuse = df;
    if (sp != kOursSpec && !g_st.spec_other++) g_st.first_spec = sp;
  }
  const double t0 = now_ms();
  const bool ok1 = ddraw11::probe_redraw(1, d.type, d.fvf, d.v, d.count);
  const double t1 = now_ms();
  g_st.side1_ms += t1 - t0;
  if (!tr) return;
  OursVertex v[256];
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* r = rec + i * kVertStride;
    const float* p = rd<const float*>(r, 0);
    if (!readable(p, 12)) return;
    std::memcpy(v[i].p, p, 12);
    v[i].diffuse = kOursDiffuse, v[i].spec = kOursSpec;
    v[i].u0 = rd<float>(r, 4) * su, v[i].v0 = rd<float>(r, 8) * sv;
    double lu = rd<float>(r, 12), lv = rd<float>(r, 16);
    if (lm) mg::lightmap_uv(*lm, p, &lu, &lv);
    v[i].u1 = float(lu), v[i].v1 = float(lv);
  }
  const bool ok2 = ddraw11::probe_redraw(2, 6 /* D3DPT_TRIANGLEFAN */, kOursFvf, v, n);
  g_st.ours_ms += now_ms() - t1;
  g_st.ours_vertices += n;
  if (ok1 && ok2) ++g_st.redrawn, g_side_drawn = true;
  else ++g_st.redraw_fail;
}

void probe(const ddraw11::DrawProbe& d) {
  const uint8_t* poly = g_poly;
  if (!water_mirror::in_pass()) return;
  if (!poly || d.fvf != kFvf) {
    ++g_st.other_draws;
    return;
  }
  ++g_st.draws;
  const double t0 = now_ms();
  const uint8_t* base = reinterpret_cast<const uint8_t*>(g_base);
  const bool tj = rd<uint32_t>(base, kTJuncRva) != 0;
  const uint8_t* rec = tj ? rd<const uint8_t*>(poly, 0x4c) : poly + 0x54;
  const uint32_t n = rd<uint16_t>(poly, tj ? 0x52 : 0x50);
  if (!readable(rec, size_t(n) * kVertStride) || n < 3 || n > 256) {
    ++g_st.unreadable;
    return;
  }
  const uint32_t stage = rd<uint32_t>(base, kTexStageRva);
  const uint32_t* tr = tex_record(poly, stage);
  float su = 1, sv = 1;
  if (!tr) {
    ++g_st.no_tex;
  } else {
    std::memcpy(&su, tr + 1, 4), std::memcpy(&sv, tr + 2, 4);
    const void* bound = stage < 2 ? d.tex[stage] : nullptr;
    if (bound != reinterpret_cast<const void*>(tr[3])) ++g_st.tex_other;
  }
  mg::Lm lm;
  const bool has_lm = rd<uint32_t>(poly, kPolyLm) != 0;
  if (!has_lm) ++g_st.no_lm;
  if (has_lm) {
    void* surf = rd<void*>(poly, kPolySurf);
    const AxesFn fn = *static_cast<AxesFn*>(*static_cast<void**>(surf));
    fn(surf, nullptr, lm.a, lm.b);
    std::memcpy(lm.o, poly + kPolyO, 12);
    lm.grid = rd<float>(rd<const uint8_t*>(base, kWorldRva), 0x100);
    lm.add_u = rd<float>(base, kLmAddU), lm.add_v = rd<float>(base, kLmAddV);
    lm.mul_u = rd<float>(base, kLmMulU), lm.mul_v = rd<float>(base, kLmMulV);
  }
  redraw(d, rec, n, tr, su, sv, has_lm ? &lm : nullptr);
  if (d.count != n) {
    ++g_st.clipped;
    g_st.build_ms += now_ms() - t0;
    return;
  }
  const core::reproject::Camera cam = mg::client_camera(d.view, d.proj, d.vp, kClientClip);
  mg::Tl tl[256];
  bool ok = cam.ok, out = false;
  for (uint32_t i = 0; ok && i < n; ++i) {
    const uint8_t* r = rec + i * kVertStride;
    const float* p = rd<const float*>(r, 0);
    if (!readable(p, 12)) {
      ++g_st.unreadable;
      return;
    }
    mg::Src s;
    std::memcpy(s.p, p, 12);
    s.u = rd<float>(r, 4), s.v = rd<float>(r, 8), s.lu = rd<float>(r, 12), s.lv = rd<float>(r, 16);
    ok = mg::build(cam, s, su, sv, has_lm ? &lm : nullptr, &tl[i]);
    if (ok && !mg::inside(cam, tl[i].x, tl[i].y, tl[i].z)) out = true;
  }
  if (ok && out) {
    ++g_st.clipped_same;
    g_st.build_ms += now_ms() - t0;
    return;
  }
  if (!ok) {
    ++g_st.behind;
    g_st.build_ms += now_ms() - t0;
    return;
  }
  // The engine's corners in order (shift 0); else the cyclic shift that puts our first corner nearest its first.
  const float* ev = reinterpret_cast<const float*>(d.v);
  auto err_at = [&](uint32_t shift) {
    mg::Err e;
    for (uint32_t i = 0; i < n; ++i) e.add(mg::compare(tl[(i + shift) % n], ev + 10 * i));
    return e;
  };
  mg::Err e = err_at(0);
  if (e.xy > 0.5) {
    for (uint32_t k = 1; k < n; ++k) {
      const mg::Err f = err_at(k);
      if (f.xy < e.xy) e = f;
    }
    if (e.xy <= 0.5) ++g_st.shifted;
  }
  g_st.build_ms += now_ms() - t0;
  ++g_st.compared;
  g_st.vertices += n;
  g_st.worst.add(e);
  const bool bxy = e.xy > 0.05, buv = e.uv > 1e-4, blm = e.lm > 1e-4, brhw = e.rhw_rel > 1e-5;
  g_st.bad_xy += bxy, g_st.bad_uv += buv, g_st.bad_lm += blm, g_st.bad_rhw += brhw;
  if ((bxy || buv || blm || brhw) && g_detail < kDetailMax) {
    ++g_detail;
    CORE_LOG("mirror_gpu: poly %p corners %u tj %d clip %08x lm %d tex %s scale %.5f %.5f: err xy %.4f z %.6f rhw %.6f "
             "uv %.6f lm %.6f; v0 engine %.3f %.3f %.6f %.6f uv %.5f %.5f lm %.5f %.5f / ours %.3f %.3f %.6f %.6f uv "
             "%.5f %.5f lm %.5f %.5f",
             static_cast<const void*>(poly), n, tj ? 1 : 0, rd<uint32_t>(base, kClipRva), has_lm ? 1 : 0,
             tr ? "rec" : "none", su, sv, e.xy, e.z, e.rhw_rel, e.uv, e.lm, ev[0], ev[1], ev[2], ev[3], ev[6], ev[7],
             ev[8], ev[9], tl[0].x, tl[0].y, tl[0].z, tl[0].rhw, tl[0].u0, tl[0].v0, tl[0].u1, tl[0].v1);
  }
}

void log_stats(const char* why) {
  const Stats& s = g_st;
  CORE_LOG("mirror_gpu: %s: world polygon calls %llu, their draws %llu (other mirror draws %llu); no texture record "
           "%llu, bound texture not the record's %llu; clipped (not compared): corners changed %llu, same count %llu; behind "
           "%llu, unreadable %llu",
           why, s.calls, s.draws, s.other_draws, s.no_tex, s.tex_other, s.clipped, s.clipped_same, s.behind,
           s.unreadable);
  CORE_LOG("mirror_gpu: %s: compared %llu polygons (%llu vertices, %llu corner order shifted, %llu without lightmap axes); "
           "worst xy %.4f px z %.6f rhw %.2e uv %.2e lm %.2e; polygons over xy 0.05 px %llu, uv 1e-4 %llu, lm 1e-4 "
           "%llu, rhw 1e-5 %llu; build %.3f ms total",
           why, s.compared, s.vertices, s.shifted, s.no_lm, s.worst.xy, s.worst.z, s.worst.rhw_rel, s.worst.uv,
           s.worst.lm, s.bad_xy, s.bad_uv, s.bad_lm, s.bad_rhw, s.build_ms);
  const double calls = s.calls ? double(s.calls) : 1.0;
  CORE_LOG("mirror_gpu: %s: redrawn %llu polygons (%llu failed, %llu ours vertices); engine vertices with diffuse not "
           "%08x %llu (first %08x), specular not %08x %llu (first %08x); per call ms: engine (call minus redraws) %.5f, "
           "side 1 redraw %.5f, ours (build + draw) %.5f",
           why, s.redrawn, s.redraw_fail, s.ours_vertices, kOursDiffuse, s.diffuse_other, s.first_diffuse, kOursSpec,
           s.spec_other, s.first_spec, (s.hook_ms - s.side1_ms - s.ours_ms) / calls, s.side1_ms / calls,
           s.ours_ms / calls);
  const mg::ImgDiff& d = s.img;
  CORE_LOG("mirror_gpu: %s: images %llu, pixels %llu: covered both %llu, engine only %llu, ours only %llu; diff mean "
           "%.3f max %d, over 2 %llu, 8 %llu, 32 %llu",
           why, s.images, d.px, d.both, d.a_only, d.b_only, d.both ? d.sum / double(d.both) : 0.0, d.max, d.over2,
           d.over8, d.over32);
}

// Side images of the last pass compared every 2 s; the first pairs (with a diff image) logged and saved as BMP.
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
  g_st.img.add(d);
  if (!g_st.images++ || g_detail < kDetailMax) {
    std::vector<uint32_t> c(a.size());
    for (size_t i = 0; i < a.size(); ++i) {
      const bool ca = a[i] != 0, cb = b[i] != 0;
      const uint32_t m = static_cast<uint32_t>((std::min)(255, mg::channel_diff(a[i], b[i]) * 8));
      c[i] = ca && cb ? (m << 16 | m << 8 | m) : ca ? 0xff0000u : cb ? 0x00ff00u : 0;
    }
    shot::save_bmp("mirror_gpu_engine.bmp", a, wa, ha);
    shot::save_bmp("mirror_gpu_ours.bmp", b, wb, hb);
    shot::save_bmp("mirror_gpu_diff.bmp", c, wa, ha);
    CORE_LOG("mirror_gpu: image %llu %dx%d: covered both %llu, engine only %llu, ours only %llu; diff mean %.3f max %d, "
             "over 2 %llu, 8 %llu, 32 %llu (saved shots\\mirror_gpu_*.bmp)",
             static_cast<unsigned long long>(g_st.images), wa, ha, static_cast<unsigned long long>(d.both),
             static_cast<unsigned long long>(d.a_only), static_cast<unsigned long long>(d.b_only),
             d.both ? d.sum / double(d.both) : 0.0, d.max, static_cast<unsigned long long>(d.over2),
             static_cast<unsigned long long>(d.over8), static_cast<unsigned long long>(d.over32));
    ++g_detail;
  }
}

void log_ours(const char* why) {
  const Ours& o = g_ours_st;
  CORE_LOG("mirror_world: %s: drawn by us %llu polygons (%llu vertices); left to the engine: lightmap per draw %llu, "
           "no lightmap page %llu, corners %llu, no SharedTexture %llu, no texture record %llu, draw refused %llu",
           why, o.drawn, o.vertices, o.fb_lm, o.fb_page, o.fb_corners, o.fb_shared, o.fb_rec, o.fb_draw);
  CORE_LOG("mirror_world: %s: per call us: ours %.3f (%llu calls, %.1f ms), engine %.3f (%llu calls, %.1f ms)", why,
           o.ours_calls ? 1000 * core::fast_clock::ms(o.ours_ticks) / double(o.ours_calls) : 0.0, o.ours_calls,
           core::fast_clock::ms(o.ours_ticks),
           o.eng_calls ? 1000 * core::fast_clock::ms(o.eng_ticks) / double(o.eng_calls) : 0.0, o.eng_calls,
           core::fast_clock::ms(o.eng_ticks));
}

void on_swap() {
  if (!g_meter) return;
  compare_sides();
  if (GetTickCount64() < g_log_due || (!g_st.draws && !g_ours_st.drawn)) return;
  g_log_due = GetTickCount64() + 60000;
  log_stats("60 s");
  if (g_ours) log_ours("60 s");
}

void on_attach(uint8_t*) {
  if (g_addr) {
    CORE_LOG("mirror_gpu: renderer attached again without Term; old hook at %08x left as is", unsigned(g_addr));
    g_addr = 0;
  }
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) return;
  g_base = reinterpret_cast<uintptr_t>(mod);
  const float add_u = rd<float>(reinterpret_cast<const void*>(g_base), kLmAddU);
  const float add_v = rd<float>(reinterpret_cast<const void*>(g_base), kLmAddV);
  if (add_u != 0.5f || add_v != 0.5f) {
    CORE_LOG("mirror_gpu: skipped (lightmap adds %.3f %.3f, not 0.5)", add_u, add_v);
    return;
  }
  if (g_ours && std::memcmp(reinterpret_cast<const void*>(g_base + kLmBindRva), kLmBindBytes, sizeof kLmBindBytes)) {
    CORE_LOG("mirror_world: off (lightmap bind 0x10061470 bytes differ); the engine draws the mirror world");
    g_ours = false;
  }
  if (!g_ours && !g_meter) return;
  if (core::hook::install(g_base + kPolyDrawRva, kPolyDrawBytes, sizeof kPolyDrawBytes,
                          reinterpret_cast<void*>(&poly_detour), &g_orig, "d3d.ren world polygon draw (mirror_gpu)")) {
    g_addr = g_base + kPolyDrawRva;
    if (g_meter) ddraw11::set_draw_probe(&probe);
  }
}

void on_term() {
  if (!g_addr) return;
  if (g_meter) ddraw11::set_draw_probe(nullptr), log_stats("Term");
  log_ours("Term");
  core::hook::remove(g_addr, "d3d.ren world polygon draw (mirror_gpu)");
  g_addr = 0;
  g_orig = nullptr;
}

}  // namespace

void install(bool meter) {
  if (core::ini::get_int("Render", "WaterMirror", 0) == 0) {
    if (meter) CORE_LOG("mirror_gpu: skipped ([Render] WaterMirror=0)");
    return;
  }
  g_meter = meter;
  g_ours = core::ini::get_int("Render", "WaterMirrorWorld", 0) != 0;  // off: slower per polygon (D535)
  CORE_LOG("mirror_world: %s ([Render] WaterMirrorWorld=%d)",
           g_ours ? "on (mirror world polygons drawn by us)" : "off (the engine draws the mirror world)", g_ours ? 1 : 0);
  if (!g_meter && !g_ours) return;
  render_attach::on_attach(&on_attach);
  render_attach::on_swap(&on_swap, nullptr);
  render_attach::on_term(&on_term);
  if (g_meter) CORE_LOG("mirror_gpu: on (world polygon draws of the mirror pass vs core::mirror_geo)");
}

}  // namespace mm9r::mirror_gpu
