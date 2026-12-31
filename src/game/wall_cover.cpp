#include "game/wall_cover.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/fast_clock.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/occluders.h"
#include "core/wall_skip.h"
#include "core/water_reflect.h"
#include "ddraw11/ddraw11.h"
#include "game/mirror_props.h"
#include "game/render_attach.h"
#include "game/render_backend.h"
#include "game/skin_tiles.h"

namespace mm9r::wall_cover {
namespace {

namespace oc = core::occluders;

// World models, polygons, surfaces: layout in sun_view.cpp (world layer) and core/world_cull.h.
constexpr size_t kWorldModels = 0x194, kWorldModelCount = 0x198, kBsp = 4, kBspTexNames = 0xbc, kBspTexCount = 0xc0;
constexpr size_t kPolys = 0xa0, kPolyCount = 0xa4, kPolyVerts = 0x50, kPolyVert0 = 0x54, kVertStride = 0x18;
constexpr size_t kPolyCenter = 0x18, kPolyRadius = 0x24, kPolySurface = 0x28;
constexpr size_t kSurfTexture = 0x30, kSurfPlane = 0x34, kSurfFlags = 0x38, kSurfTex = 0x3e;
constexpr uint32_t kNotWall = 0x4 | 0x8 | 0x10;  // invisible, translucent, sky
// SharedTexture +0xc: its texture record, dword 3 the surface, word +0x16 the alpha test reference (water_gpu.md).
constexpr size_t kTexRecord = 0xc, kRecSurface = 0xc, kRecAlphaRef = 0x16;
// Object: flags +0x88 (0x40: drawn with planes of its own), scale +0xac, position +0x16c, model data +0x1cc with its radius
// at +0xa4: the sphere of the renderer's own view test (0x10073f00).
constexpr size_t kObjFlags = 0x88, kObjScale = 0xac, kObjPos = 0x16c, kObjModel = 0x1cc, kModelRadius = 0xa4;
constexpr uintptr_t kPlanesRva = 0x93f40, kEyeRva = 0x94024;

template <class T>
T rd(const void* p, size_t off) {
  T v;
  std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
  return v;
}

struct Region {  // readable memory, one VirtualQuery per region
  uintptr_t lo = 0, hi = 0;
  bool ok(const void* p, size_t n) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (a && a >= lo && a + n <= hi) return true;
    MEMORY_BASIC_INFORMATION m;
    if (!p || !VirtualQuery(p, &m, sizeof m) || m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    lo = reinterpret_cast<uintptr_t>(m.BaseAddress), hi = lo + m.RegionSize;
    return a + n <= hi;
  }
};

bool g_on = false, g_view_ok = false, g_feature = false, g_installed = false;
uint32_t g_frame = 1;
std::unordered_map<const void*, uint32_t> g_drawn;  // model -> frame of its last draw in the game view
float g_min_wall = 0.01f;  // [Debug] OcclMinWall / 1000: walls smaller than this (radius / distance) are not drawn
const float *g_planes = nullptr, *g_eye = nullptr;
oc::World g_world;
std::unique_ptr<oc::View> g_view;
Stats g_st;

// Texture -> opaque, asked once per view.
struct TexSlot {
  const void* tex;
  uint32_t stamp;
  bool solid;
} g_tex[512];
uint32_t g_stamp = 0;

// The walls are drawn by a second thread while the renderer draws the world. The world and the picked list stay untouched
// from g_go to g_done; wait_walls() before anything else touches them.
std::vector<void*> g_seen;
HANDLE g_go = nullptr, g_done = nullptr;
bool g_busy = false;  // render thread: handed over, not waited for yet
double g_thread_ms = 0;

DWORD WINAPI worker(void*) {
  while (WaitForSingleObject(g_go, INFINITE) == WAIT_OBJECT_0) {
    const uint64_t t0 = core::fast_clock::now();
    g_view->finish();
    g_thread_ms = core::fast_clock::ms(core::fast_clock::now() - t0);
    SetEvent(g_done);
  }
  return 0;
}

void wait_walls() {
  if (!g_busy) return;
  const uint64_t t0 = core::fast_clock::now();
  // Often done already or about to be: a short spin is cheaper than a sleep.
  bool done = false;
  for (int i = 0; i < 2000 && !(done = WaitForSingleObject(g_done, 0) == WAIT_OBJECT_0); ++i) YieldProcessor();
  if (!done) WaitForSingleObject(g_done, INFINITE);
  g_busy = false;
  g_st.wait_ms += core::fast_clock::ms(core::fast_clock::now() - t0);
  g_st.walls_ms += g_thread_ms, g_st.walls += g_view->drawn;
}

bool solid(const uint8_t* tex) {
  TexSlot& s = g_tex[(reinterpret_cast<uintptr_t>(tex) >> 4) * 2654435761u >> 23];
  if (s.tex == tex && s.stamp == g_stamp) return s.solid;
  s.tex = tex, s.stamp = g_stamp;
  const uint8_t* rec = rd<const uint8_t*>(tex, kTexRecord);  // none: not used yet, known from its first draw on
  s.solid = rec && !rd<uint16_t>(rec, kRecAlphaRef) && !ddraw11::texture_holes(rd<void*>(rec, kRecSurface));
  return s.solid;
}

void on_context(uint8_t* init, uint8_t*) {
  wait_walls();
  g_world.clear(), g_drawn.clear(), g_view_ok = false;
  const uint64_t t0 = core::fast_clock::now();
  Region rc;
  const uint8_t* world = rc.ok(init, 4) ? rd<const uint8_t*>(init, 0) : nullptr;
  if (!rc.ok(world, kWorldModelCount + 4)) return;
  const uint32_t models = rd<uint32_t>(world, kWorldModelCount);
  const uint8_t* list = rd<const uint8_t*>(world, kWorldModels);
  if (models > 100000 || !rc.ok(list, size_t(models) * 4)) return;
  uint32_t bad = 0, water = 0, other = 0;
  for (uint32_t m = 0; m < models; ++m) {
    const uint8_t* wm = rd<const uint8_t*>(list, m * 4);
    const uint8_t* bsp = rc.ok(wm, kBsp + 4) ? rd<const uint8_t*>(wm, kBsp) : nullptr;
    if (!rc.ok(bsp, kBspTexCount + 4)) { ++bad; continue; }
    const uint32_t np = rd<uint32_t>(bsp, kPolyCount), ntex = rd<uint32_t>(bsp, kBspTexCount);
    const uint8_t *pl = rd<const uint8_t*>(bsp, kPolys), *names = rd<const uint8_t*>(bsp, kBspTexNames);
    if (np > 1000000 || !rc.ok(pl, size_t(np) * 4)) { ++bad; continue; }
    const bool named = ntex && ntex < 100000 && rc.ok(names, size_t(ntex) * 4);
    for (uint32_t i = 0; i < np; ++i) {
      const uint8_t* poly = rd<const uint8_t*>(pl, i * 4);
      if (!rc.ok(poly, kPolyVert0)) { ++bad; continue; }
      const uint16_t n = rd<uint16_t>(poly, kPolyVerts);
      const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurface);
      if (n < 3 || n > 60 || !rc.ok(poly + kPolyVert0, size_t(n) * kVertStride) || !rc.ok(surf, kSurfTex + 2)) { ++bad; continue; }
      if (rd<uint32_t>(surf, kSurfFlags) & kNotWall) { ++other; continue; }
      const uint16_t ti = rd<uint16_t>(surf, kSurfTex);
      const char* src = named && ti < ntex ? rd<const char*>(names, ti * 4u) : nullptr;
      char name[96];
      size_t len = 0;
      while (src && len + 1 < sizeof name && rc.ok(src + len, 1) && src[len]) name[len] = src[len], ++len;
      name[len] = 0;
      if (!len) { ++other; continue; }
      if (core::water_reflect::water_art(name)) { ++water; continue; }  // see-through in our renderer
      const float* plane = rd<const float*>(surf, kSurfPlane);
      float v[60][3];
      bool ok = rc.ok(plane, 16);
      for (uint16_t k = 0; k < n && ok; ++k) {
        const float* pos = rd<const float*>(poly, kPolyVert0 + k * kVertStride);
        if ((ok = rc.ok(pos, 12))) std::memcpy(v[k], pos, 12);
      }
      if (!ok || !g_world.add(poly, &v[0][0], n, plane)) ++bad;
    }
  }
  g_world.build();
  uint32_t shared = 0;
  for (const oc::Edge& e : g_world.edges) shared += e.parts != 0;
  CORE_LOG("wall_cover: world %p: models %u, walls %zu, edges %zu (shared %u), left out: water %u, see-through or unnamed %u, "
           "unusable %u; %.1f ms",
           static_cast<const void*>(world), models, g_world.polys.size(), g_world.edges.size(), shared, water, other, bad,
           core::fast_clock::ms(core::fast_clock::now() - t0));
}

void on_attach(uint8_t*) {
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleA("d3d.ren"));
  g_view_ok = false;
  g_planes = base ? reinterpret_cast<const float*>(base + kPlanesRva) : nullptr;
  g_eye = base ? reinterpret_cast<const float*>(base + kEyeRva) : nullptr;
}

void log_stats(const char* why) {
  const double n = g_st.views ? static_cast<double>(g_st.views) : 1;
  CORE_LOG("wall_cover: %s: views %llu; per view: walls %.0f, models asked %.1f, hidden %.1f: left out %.1f, left out with the "
           "mirror's data kept %.1f; drawn: new %.1f, refresh %.1f, shadow tile %.1f, moving in the mirror %.1f; pick %.3f ms, "
           "asking %.3f, waiting %.3f (other thread %.3f)",
           why, static_cast<unsigned long long>(g_st.views), g_st.walls / n, g_st.asked / n, g_st.hidden / n, g_st.what[4] / n,
           g_st.what[5] / n, g_st.what[0] / n, g_st.what[1] / n, g_st.what[2] / n, g_st.what[3] / n, g_st.pick_ms / n,
           g_st.ask_ms / n, g_st.wait_ms / n, g_st.walls_ms / n);
}

void after_swap() {
  wait_walls();
  g_view_ok = false;
  if ((++g_frame & 1023) == 0)
    for (auto it = g_drawn.begin(); it != g_drawn.end();) it = g_frame - it->second > 600 ? g_drawn.erase(it) : std::next(it);
}

// Another scene (an item view, a menu model): the walls of the one before mean nothing there.
void on_scene(uint8_t*) {
  wait_walls();
  g_view_ok = false;
}

void on_term() {
  wait_walls();
  g_view_ok = false, g_planes = g_eye = nullptr;
  g_drawn.clear();
  log_stats("Term");
}

}  // namespace

void feature() {
  g_feature = core::ini::get_int("Render", "WallSkip", 1) != 0 && render_backend::ours();
  CORE_LOG("wall_cover: models hidden behind walls %s ([Render] WallSkip)", g_feature ? "left out" : "drawn");
  if (g_feature) install();
}

bool feature_on() { return g_feature; }

void install() {
  if (g_installed) return;
  g_installed = true;
  g_min_wall = static_cast<float>(core::ini::get_int("Debug", "OcclMinWall", 10)) / 1000.0f;
  g_view = std::make_unique<oc::View>();
  g_go = CreateEventA(nullptr, FALSE, FALSE, nullptr), g_done = CreateEventA(nullptr, FALSE, FALSE, nullptr);
  HANDLE t = g_go && g_done ? CreateThread(nullptr, 0, &worker, nullptr, 0, nullptr) : nullptr;
  if (!t) return CORE_LOG("wall_cover: off: no thread (error %lu)", GetLastError());
  CloseHandle(t);
  render_attach::on_attach(&on_attach);
  render_attach::on_context(&on_context);
  render_attach::on_swap(nullptr, &after_swap);
  render_attach::on_scene(&on_scene);
  render_attach::on_term(&on_term);
  g_on = true;
}

void set_on(bool on) {
  g_on = on && g_view;
  if (!g_on) g_view_ok = false;
}

std::vector<void*>* wanted() {
  if (!g_on) return nullptr;
  g_seen.clear();
  return &g_seen;
}

void begin_view(float min_y) {
  wait_walls();
  g_view_ok = false;
  if (!g_on || !g_planes || g_world.polys.empty()) return;
  const uint64_t t0 = core::fast_clock::now();
  oc::Camera cam;
  if (!oc::make_camera(g_planes, g_eye, &cam)) {
    if (!g_st.no_camera++)
      for (int i = 0; i < 6; ++i)
        CORE_LOG("wall_cover: no camera: plane %d %.5f %.5f %.5f %.3f, eye %.1f %.1f %.1f", i, g_planes[4 * i], g_planes[4 * i + 1],
                 g_planes[4 * i + 2], g_planes[4 * i + 3], g_eye[0], g_eye[1], g_eye[2]);
    return;
  }
  ++g_st.views, ++g_stamp;
  g_view->begin(&g_world, cam, min_y);
  for (const void* seen : g_seen) {
    const uint8_t* poly = static_cast<const uint8_t*>(seen);
    float c[3];
    std::memcpy(c, poly + kPolyCenter, sizeof c);
    for (int k = 0; k < 3; ++k) c[k] -= cam.eye[k];
    const float r = rd<float>(poly, kPolyRadius);
    ++g_st.listed;
    const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurface);
    if (r * r < g_min_wall * g_min_wall * oc::dot3(c, c)) { ++g_st.small_; continue; }
    const int at = g_world.find(poly);
    if (at < 0) { ++g_st.unknown; continue; }
    const uint8_t* tex = rd<const uint8_t*>(surf, kSurfTexture);
    if (!tex || !solid(tex)) { ++g_st.see_through; continue; }
    g_view->add(at);
  }
  g_busy = true, g_view_ok = true;
  SetEvent(g_go);
  g_st.pick_ms += core::fast_clock::ms(core::fast_clock::now() - t0);
}

void end_view() {
  wait_walls();
  g_view_ok = false;
}

float sphere(const uint8_t* obj, float center[3]) {
  const uint8_t* md = rd<const uint8_t*>(obj, kObjModel);
  std::memcpy(center, obj + kObjPos, 12);
  if (!md) return 0;
  return rd<float>(md, kModelRadius) *
         (std::max)({rd<float>(obj, kObjScale), rd<float>(obj, kObjScale + 4), rd<float>(obj, kObjScale + 8)});
}

bool hidden(const uint8_t* obj, float scale) {
  if (!g_view_ok || !obj || (rd<uint32_t>(obj, kObjFlags) & 0x40)) return false;
  wait_walls();
  const uint64_t t0 = core::fast_clock::now();
  float c[3];
  const float r = sphere(obj, c) * scale;
  const bool h = r > 0 && g_view->hidden(c, r);
  ++g_st.asked, g_st.hidden += h;
  g_st.ask_ms += core::fast_clock::ms(core::fast_clock::now() - t0);
  return h;
}

bool leave_out(const uint8_t* obj) {
  namespace ws = core::wall_skip;
  if (!g_view_ok || !obj) return false;
  uint32_t& last = g_drawn[obj];
  if (!hidden(obj)) return last = g_frame, false;
  ws::Need n;
  n.age = last ? g_frame - last : ~0u;
  n.phase = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(obj)) * 2654435761u >> 24;
  n.tile = skin_tiles::tile_asked(obj);
  n.mirror = mirror_props::used(obj);
  n.can_hold = n.mirror && mirror_props::can_hold(obj) && skin_tiles::can_hold(obj);
  const ws::What w = ws::decide(n);
  ++g_st.what[static_cast<int>(w)];
  if (ws::drawn(w)) return last = g_frame, false;
  if (w == ws::What::skip_held) mirror_props::hold(obj), skin_tiles::hold(obj);
  return true;
}

Stats stats() { return g_st; }

}  // namespace mm9r::wall_cover
