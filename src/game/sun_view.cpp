#include "game/sun_view.h"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>

#include "core/hook.h"
#include "core/hotkey.h"
#include "core/lamp_view.h"
#include "core/rez.h"
#include "core/world_lights.h"
#include "core/world_normals.h"
#include "core/model_light.h"
#include "core/ini.h"
#include "core/meters.h"
#include "core/log.h"
#include "core/poly_match.h"
#include "core/reproject.h"
#include "core/sun_rule.h"
#include "core/vis_keep.h"
#include "core/water_reflect.h"
#include "ddraw11/ddraw11.h"
#include "game/auto_load.h"
#include "game/char_light.h"
#include "game/cpu_core.h"
#include "game/fps_drops.h"
#include "game/gpu_clock.h"
#include "game/occl_census.h"
#include "game/full_detail.h"
#include "game/render_attach.h"
#include "game/skin_tiles.h"
#include "game/render_backend.h"
#include "game/shot_meter.h"
#include "game/sun_clock.h"

#pragma comment(lib, "winmm.lib")  // timeGetTime: the clock d3d.ren's visibility timer uses

namespace mm9r::sun_view {
namespace {

// lithtech.exe ILTClient functions (cdecl; docs/research/sun_lighting.md "Engine paths", camera.md).
constexpr uintptr_t kRenderCamera = 0x407dbb;  // (camera) -> 0 drawn
constexpr uint8_t kRenderCameraBytes[] = {0x83, 0x3d, 0x84, 0xdd, 0x49, 0x00, 0x00, 0x75, 0x32};
constexpr uintptr_t kCreateObject = 0x4093e7;  // (ObjectCreateStruct*) -> object
constexpr uint8_t kCreateObjectBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x5c, 0x56, 0x8d, 0x4d, 0xa4};
constexpr uintptr_t kSetPosRot = 0x4094d2;  // (object, pos*, rot*)
constexpr uint8_t kSetPosRotBytes[] = {0x55, 0x8b, 0xec, 0x33, 0xc0, 0x39, 0x45, 0x08, 0x74, 0x21};
constexpr uintptr_t kSetCameraRect = 0x409bd9;  // (camera, fullscreen, l, t, r, b)
constexpr uint8_t kSetCameraRectBytes[] = {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x85, 0xc0, 0x74, 0x36};
constexpr uintptr_t kSetCameraFov = 0x409af9;  // (camera, fovx, fovy) radians
constexpr uint8_t kSetCameraFovBytes[] = {0x55, 0x8b, 0xec, 0x8b, 0x4d, 0x08, 0x85, 0xc9, 0x74, 0x6c};
constexpr uintptr_t kRenderObjects = 0x407e8d;  // (camera, objects*, count) -> 0 drawn
constexpr uint8_t kRenderObjectsBytes[] = {0x55, 0x8b, 0xec, 0x83, 0x3d, 0x84, 0xdd, 0x49, 0x00, 0x00};

using RenderCameraFn = int(__cdecl*)(uint8_t* camera);
using CreateObjectFn = uint8_t*(__cdecl*)(void* ocs);
using SetPosRotFn = int(__cdecl*)(uint8_t* obj, const float* pos, const float* rot);
using SetCameraRectFn = int(__cdecl*)(uint8_t* cam, int fullscreen, int l, int t, int r, int b);
using SetCameraFovFn = int(__cdecl*)(uint8_t* cam, float fx, float fy);
using RenderObjectsFn = int(__cdecl*)(uint8_t* cam, uint8_t** objects, int count);


// Client manager and its object lists (sun_meter object_list, run f53a2_m1).
constexpr uintptr_t kClientMgrPtr = 0x494ac0;
constexpr size_t kObjMgr = 0x1f4, kListBase = 0x22 * 0x10, kListStride = 0x10;
constexpr size_t kLink = 0x7c, kFlags = 0x88, kType = 0xbc, kPos = 0x16c, kRot = 0x9c, kModelData = 0x1cc;
constexpr size_t kMdNodes = 0x78, kMdAnims = 0x16c;
constexpr size_t kMdFadeSq = 0xb4, kMdFarSq = 0xbc;  // squared fade start / far cut (full_detail.cpp)
constexpr float kNoCut = 3.0e38f;
uint32_t g_far_lifted = 0;  // model far cuts lifted for passes (no full_detail)
// RenderStruct (g_Render) sun direction (sun meter).
constexpr uintptr_t kRenderStruct = 0x49dd40;
constexpr size_t kSunDir = 0x130;

// d3d.ren deferred object flush (F5.3b5, D173, D176; sun_lighting.md "Character shadows"): 0x10026500 (cdecl, no
// arguments, only caller 0x1000c81a) walks the queue at 0x100958b4 and hands each entry to the object renderer
// 0x100241f4 (eax = object; its only caller is 0x1002652d). That renderer draws the floors without a lightmap (BOOTCAMP
// pasture: one pass, DXT1 x vertex color, site +261ac); its opaque Z-written draws are shadow receivers.
constexpr uintptr_t kFlushRva = 0x26500;
constexpr uint8_t kFlushBytes[] = {0x57, 0x56, 0x55, 0x53, 0x83, 0xec, 0x0c, 0x8b, 0x35, 0xb4, 0x58};
using FlushFn = void(__cdecl*)();
FlushFn g_flush_orig = nullptr;
uintptr_t g_flush_addr = 0;
uint64_t g_flushes = 0;

constexpr int kMapSize = 1024;  // D153
// d3d.ren world visibility 0x1007f0c0 (sun_lighting.md "visibility throttle"; eax = input, void, plain ret): the cost
// meter times each call and splits calls that rebuilt the visible-leaf list (last time changed) from calls that drew the
// last list again. The rebuild runs every frame while sun passes force it (vis_refresh), every 100 ms otherwise.
constexpr uintptr_t kVisFnRva = 0x7f0c0;
constexpr uint8_t kVisFnBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x68, 0x89, 0x7c, 0x24, 0x08};
void* g_visfn_orig = nullptr;
uintptr_t g_visfn_addr = 0;
struct VisCost {
  uint64_t calls[2] = {}, slow[2] = {};  // [0] list drawn again, [1] list rebuilt; slow = calls >= 2 ms
  double ms[2] = {}, max_ms[2] = {};
} g_vis_cost;
LARGE_INTEGER g_vis_t0 = {};
uint32_t g_vis_last0 = 0;

constexpr int kLogical = 512;   // camera rect: inside every screen mode; fills the map at 2x
constexpr size_t kMaxChars = 64;

RenderCameraFn g_render_camera_orig = nullptr;
bool g_ready = false;  // every engine function matched
bool g_meter_only = false;  // Shadows off: only the cpu_cost / vis_cost meters run (no sun pass)
bool g_debug = false;  // [Debug] SunObjects=1: map images, coherence check, state probe (D127)
// Characters within g_radius of the player camera cast. One map over the whole area gave a character ~10x14 texels
// (F5.3b2, run f53b2_w2): each character now has its own tile (below), far along the sun so the rays are nearly
// parallel, snapped to its texel grid (D166); the engine's per-model far cut (which dropped models at 6000, run
// f53b2_s1) is off by full_detail or, without it, lifted for the listed characters during the pass.
float g_radius = 3000.0f;  // D221
// Per-character tiles (F5.3b4, D169): half width of each tile's view and its camera distance along the sun; the
// tile's center is the character's origin raised by g_tile_lift.
float g_tile_half = 64.0f, g_tile_dist = 4000.0f, g_tile_lift = 0.0f;
uint32_t g_every = 600, g_delay = 2;  // scenes after a world load before the first pass (was 120: 2 s late, F5.5 session)

uint8_t* g_cam = nullptr;
uint32_t g_cams_made = 0;
bool g_busy = false;
// Objects that got a tile in the last pass (F5.3c2, char_tile): the game's next scene lights them for the map of
// that pass. Render thread only.
const void* g_tile_obj[64] = {};
int g_tile_obj_n = 0;
// Props drawn into each usable cascade, sorted (prop_receiver: their pixels are shaded by the map too, F5.5).
std::vector<const void*> g_static_objs[ddraw11::kStaticCascades];
// Far characters (F5.6e, D280, D281, D284): every visible character without a tile is drawn into the combined layer
// of the cascades core/sun_rule.h far_cascades names, each by its own engine camera (g_tile_dist along the sun, half
// width g_far_half), every g_far_every passes (and at once after a cascade's props are redrawn). They and the props
// of cascade 1 are receivers too (self-shadow, D284) unless [Debug] FarReceive=0.
bool g_far_on = true;
uint32_t g_far_every = 8;  // passes from one build's start to the next (D281: run f56e_hi_far1)
uint32_t g_build_start = 0;
bool g_far_checked = false;  // debug: far_check after the first build
float g_far_half = 160.0f, g_far_margin = 600.0f;
// Characters closer than this across the light (from the group's first) share one engine camera and one
// RenderObjects call (0 = one call each; ~0.11 ms per call in Vacas, run f56e_view1).
float g_far_group = 1500.0f;
size_t g_far_group_max = 4;  // [Debug] FarGroupMax
bool g_far_lod = true;  // [Debug] FarLod: the engine's LOD by distance in the far pass (else level 0, full_detail)
bool g_far_receive = true;
std::vector<const void*> g_far_objs;  // sorted: drawn in the last far pass
struct FarCount {
  uint32_t passes, cand, drawn, outside, refused, calls, verts, build_passes, per_c[ddraw11::kStaticCascades];
  float max_dist;
  double ms, ms_max, ms_sum, build_ms;
};
FarCount g_far_n = {};
// Game view draws (note_main_draw): last scene each object was lit in the game view and its engine sun visibility.
// A far character is drawn only if seen within g_far_seen scenes with sun visibility above 0 (user 2026-12-14:
// Vacas NPCs indoors, LobberPods out of view).
struct SeenDraw {
  uint32_t scene;
  float vis;
};
std::unordered_map<const void*, SeenDraw> g_seen_draw;
const void* g_seen_last = nullptr;
uint32_t g_far_seen = 30;  // [Debug] FarSeen (scenes; 0 = every character)
uint32_t g_far_unseen = 0, g_far_nosun = 0;
bool g_tile_seen = true;      // [Debug] TileSeen (D288)
float g_tile_near = 600.0f;   // [Debug] TileNear: always a tile within this distance of the camera
uint32_t g_tiles_unseen = 0;  // characters left out in the last pass
// Drawn by the game view within g_far_seen scenes (true when nothing was noted: model light hook off).
bool seen_recent(const void* o) {
  if (g_seen_draw.empty()) return true;
  const auto it = g_seen_draw.find(o);
  return it != g_seen_draw.end() && render_attach::scenes() - it->second.scene <= (g_far_seen ? g_far_seen : 30u);
}
// Far build jobs (far_pass): one group of one cascade each.
struct FarJob {
  int c;
  bool first;  // copy the cascade's props into the back first
  std::vector<uint8_t*> grp;
};
std::vector<FarJob> g_jobs;
// Debug image marks (F5.5): each listed prop's origin in its cascade (texels), tree or not.
struct StaticMark { float x, y; bool tree; };
std::vector<StaticMark> g_static_marks[ddraw11::kStaticCascades];
bool g_done_this_frame = false;
float g_fd[core::fps_drop::kParts] = {};  // fps_drops: ms of this frame's parts
double g_vis_total = 0;                   // ms in the visibility function so far
bool g_passed = false;  // a sun pass ran since the last game scene
bool g_world_new = false;
uint32_t g_ready_scene = 0;  // scene from which passes run (after a world load)
uint32_t g_passes = 0, g_refused = 0, g_failed = 0;
bool g_image_saved = false;
uint32_t g_image_due = 0;  // pass number of the image (g_delay passes after the first)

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

bool matches(uintptr_t addr, const uint8_t* expect, size_t n) {
  return readable(reinterpret_cast<const void*>(addr), n) && std::memcmp(reinterpret_cast<const void*>(addr), expect, n) == 0;
}

const uint8_t* object_manager() {
  const uint8_t* slot = reinterpret_cast<const uint8_t*>(kClientMgrPtr);
  const uint8_t* cm = readable(slot, 4) ? rd<const uint8_t*>(slot, 0) : nullptr;
  if (!readable(cm, kObjMgr + kListBase + kListStride * 11)) return nullptr;
  return cm + kObjMgr;
}

// Memory regions known readable (one VirtualQuery per region, not per object: the walk of ~500 objects with a query
// each cost ~6 ms per frame, runs f55_ts_nolook vs f55_ts_off). Kept for one walk. 64 entries, replaced round robin
// (F5.5b: with 16 and the last one reused, the objects spread over more regions and ~2% of the render thread went
// to VirtualQuery, run f55b_prof4).
int g_regions_n = 64;  // [Debug] SunRegions: 16 = the F5.5 cache (last entry reused), A/B
uint64_t g_region_queries = 0;  // VirtualQuery calls of the object walks (meter, sun_objects exit line)

struct Regions {
  static constexpr int kN = 64;
  uintptr_t lo[kN] = {}, hi[kN] = {};
  int n = 0, next = 0;
  bool ok(const void* p, size_t len) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (!a) return false;
    for (int i = 0; i < n; ++i)
      if (a >= lo[i] && a + len <= hi[i]) return true;
    MEMORY_BASIC_INFORMATION mbi;
    ++g_region_queries;
    if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return false;
    const int cap = g_regions_n;
    const int k = n < cap ? n++ : (cap == 16 ? 15 : (next++ % kN));
    lo[k] = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    hi[k] = lo[k] + mbi.RegionSize;
    return a + len <= hi[k];
  }
};

// The objects of type t in list order (stops after cap or at a broken link). Reads are guarded by the exception
// handler instead of a VirtualQuery per memory region (F5.5ib2: ~46 queries, 0.10 ms per frame); every page of an
// object up to its model data is touched, so the caller may read it.
constexpr int kWalkMax = 4096;
int walk_list(const uint8_t* om, size_t t, uint8_t** out, int cap) {
  int n = 0;
  __try {
    const uint8_t* sentinel = om + kListBase + kListStride * t + 4;
    const uint8_t* link = *reinterpret_cast<const uint8_t* const volatile*>(sentinel);
    while (link && link != sentinel && n < cap) {
      uint8_t* obj = *reinterpret_cast<uint8_t* const volatile*>(link + 8);
      if (obj != link - kLink || *static_cast<const volatile uint8_t*>(obj + kType) != t) break;
      for (size_t at = 0; at < kModelData + 4; at += 4096) (void)*static_cast<const volatile uint8_t*>(obj + at);
      (void)*static_cast<const volatile uint8_t*>(obj + kModelData + 3);
      const uint8_t* next = *reinterpret_cast<const uint8_t* const volatile*>(link);
      out[n++] = obj;
      link = next;
    }
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
  }
  return n;
}

// Calls fn(obj) for each object of type t.
template <class F>
void for_each(const uint8_t* om, size_t t, F fn) {
  uint8_t* obj[kWalkMax];
  const int n = walk_list(om, t, obj, kWalkMax);
  for (int i = 0; i < n; ++i) fn(obj[i]);
}

bool camera_alive(const uint8_t* om) {
  if (!g_cam) return false;
  bool found = false;
  for_each(om, 5, [&](uint8_t* o) { found = found || o == g_cam; });
  return found;
}

// ObjectCreateStruct as cshell fills it for its camera (0x10090c60): 0x484 bytes, type 5, flags 1, scale 1, rotation
// identity (x, y, z, w).
uint8_t* make_camera() {
  alignas(4) uint8_t ocs[0x484] = {};
  const uint16_t type = 5;
  const uint32_t flags = 1;
  const float one = 1.0f;
  std::memcpy(ocs + 0, &type, 2);
  std::memcpy(ocs + 4, &flags, 4);
  for (int i = 0; i < 3; ++i) std::memcpy(ocs + 0x18 + 4 * i, &one, 4);
  std::memcpy(ocs + 0x30, &one, 4);  // rotation w
  return reinterpret_cast<CreateObjectFn>(kCreateObject)(ocs);
}

struct V3 {
  float x, y, z;
};
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 norm(V3 a) {
  const float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
  return l > 1e-6f ? V3{a.x / l, a.y / l, a.z / l} : V3{0, -1, 0};
}

// Quaternion (x, y, z, w) turning the camera's local axes (x right, y up, z forward; left-handed) onto r, u, f.
void basis_quat(V3 r, V3 u, V3 f, float q[4]) {
  const float m00 = r.x, m01 = u.x, m02 = f.x, m10 = r.y, m11 = u.y, m12 = f.y, m20 = r.z, m21 = u.z, m22 = f.z;
  const float tr = m00 + m11 + m22;
  if (tr > 0) {
    const float s = std::sqrt(tr + 1.0f) * 2.0f;
    q[3] = 0.25f * s, q[0] = (m21 - m12) / s, q[1] = (m02 - m20) / s, q[2] = (m10 - m01) / s;
  } else if (m00 > m11 && m00 > m22) {
    const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
    q[3] = (m21 - m12) / s, q[0] = 0.25f * s, q[1] = (m01 + m10) / s, q[2] = (m02 + m20) / s;
  } else if (m11 > m22) {
    const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
    q[3] = (m02 - m20) / s, q[0] = (m01 + m10) / s, q[1] = 0.25f * s, q[2] = (m12 + m21) / s;
  } else {
    const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
    q[3] = (m10 - m01) / s, q[0] = (m02 + m20) / s, q[1] = (m12 + m21) / s, q[2] = 0.25f * s;
  }
}

// State probe (F5.3a3, run f53a3_m5): the writable sections of a module copied before and after one RenderObjects
// call; each changed dword is logged (module+rva before -> after). Answers which engine globals the sun pass leaves
// changed for the next game scene.
struct Snap {
  HMODULE mod = nullptr;
  const char* name = "";
  std::vector<std::pair<uintptr_t, std::vector<uint32_t>>> parts;
};

void snap_take(Snap& sn) {
  sn.parts.clear();
  if (!sn.mod) return;
  const uint8_t* base = reinterpret_cast<const uint8_t*>(sn.mod);
  const IMAGE_NT_HEADERS* nt =
      reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
  const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
  for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
    if (!(sec[i].Characteristics & IMAGE_SCN_MEM_WRITE)) continue;
    // Region by region (a section spans several regions with different states).
    uintptr_t a = reinterpret_cast<uintptr_t>(base) + sec[i].VirtualAddress;
    const uintptr_t end = a + sec[i].Misc.VirtualSize;
    while (a < end) {
      MEMORY_BASIC_INFORMATION mbi;
      if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof mbi)) break;
      uintptr_t stop = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
      if (stop > end) stop = end;
      if (mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
        std::vector<uint32_t> v((stop - a) / 4);
        std::memcpy(v.data(), reinterpret_cast<const void*>(a), v.size() * 4);
        sn.parts.emplace_back(a, std::move(v));
      }
      a = stop;
    }
  }
  size_t total = 0;
  for (const auto& part : sn.parts) total += part.second.size();
  if (!total) CORE_LOG("sun_objects: probe %s: nothing readable (module %p)", sn.name, static_cast<void*>(sn.mod));
}

void snap_diff(const Snap& a, const char* when) {
  Snap b = a;
  snap_take(b);
  uint32_t changed = 0;
  for (size_t p = 0; p < a.parts.size() && p < b.parts.size(); ++p) {
    const auto& x = a.parts[p].second;
    const auto& y = b.parts[p].second;
    for (size_t i = 0; i < x.size() && i < y.size(); ++i) {
      if (x[i] == y[i]) continue;
      if (++changed <= 300)
        CORE_LOG("sun_objects: probe %s %s+%x: %08x -> %08x", when, a.name,
                 static_cast<unsigned>(a.parts[p].first + i * 4 - reinterpret_cast<uintptr_t>(a.mod)), x[i], y[i]);
    }
  }
  CORE_LOG("sun_objects: probe %s %s: %u dwords changed", when, a.name, changed);
}

// d3d.ren world visibility throttle (0x1007f0c0, sun_lighting.md): the visible-leaf list (0x1009a964) is rebuilt only
// when timeGetTime() - last (0x1009a960) >= interval (0x10094edc); a mode 2 scene (RenderObjects) empties the list
// (0x1007f640), so the next game scene inside the interval drew no world (run f53a3_m3: ~90% of frames). After each
// pass the last time is set back past the interval: the game's next scene rebuilds the list by the engine's own path.
// Addresses are read from the instruction `mov eax,[last]; mov edx,[interval]` at d3d.ren+0x7f10c (relocation-safe).
constexpr uintptr_t kVisCheckRva = 0x7f10c;
uint32_t* g_vis_last = nullptr;
const int32_t* g_vis_interval = nullptr;
HMODULE g_vis_mod = nullptr;
uint32_t g_vis_forced = 0;

bool vis_bind() {
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) return false;
  if (mod == g_vis_mod) return g_vis_last != nullptr;
  g_vis_mod = mod;
  g_vis_last = nullptr;
  const uint8_t* at = reinterpret_cast<const uint8_t*>(mod) + kVisCheckRva;
  if (!readable(at, 11) || at[0] != 0xa1 || at[5] != 0x8b || at[6] != 0x15) {
    CORE_LOG("sun_objects: d3d.ren visibility timer not found at +%x: world list not refreshed", unsigned(kVisCheckRva));
    return false;
  }
  uint32_t* last = rd<uint32_t*>(at, 1);
  const int32_t* interval = rd<const int32_t*>(at, 7);
  const uintptr_t lo = reinterpret_cast<uintptr_t>(mod), hi = lo + 0x100000;
  if (reinterpret_cast<uintptr_t>(last) < lo || reinterpret_cast<uintptr_t>(last) >= hi ||
      reinterpret_cast<uintptr_t>(interval) < lo || reinterpret_cast<uintptr_t>(interval) >= hi ||
      !readable(last, 4) || !readable(interval, 4)) {
    CORE_LOG("sun_objects: d3d.ren visibility timer operands outside the module");
    return false;
  }
  g_vis_last = last;
  g_vis_interval = interval;
  CORE_LOG("sun_objects: d3d.ren visibility timer last %p interval %p = %d ms", static_cast<void*>(last),
           static_cast<const void*>(interval), *interval);
  return true;
}

void vis_refresh() {
  if (!vis_bind()) return;
  *g_vis_last = timeGetTime() - static_cast<uint32_t>(*g_vis_interval) - 1;
  ++g_vis_forced;
}

// RenderObjects empties that list (sun_lighting.md, 0x1007f640): the pass marks it and the next scene rebuilds it. With
// every tile drawn by our renderer (F5.5ib1) the list survives; it is then rebuilt only when the game camera moved or
// turned a little since the last forced rebuild (the list depends on the camera's leaf and on door portals in view;
// frustum tests of the leaves run every frame), else by the engine's own 100 ms timer.
bool g_vis_emptied = false;
bool g_vis_lazy = true;  // [Debug] SunVisLazy=0: forced after every pass, as before
float g_vis_pos[3] = {}, g_vis_rot[4] = {};
uint32_t g_vis_n[3] = {};  // scenes: list emptied, camera moved, kept
// [Debug] SunVisCheck=1: scenes that would keep the list rebuild it and compare (vis_after): leaves / world objects of the
// new list missing from the kept one. d3d.ren: leaves *0x9a978 count 0x9a988, world objects *0x9a990 count 0x9a9a0.
bool g_vis_check = false, g_vis_compare = false;
std::vector<uint32_t> g_vis_old[3];  // leaves, world objects, objects of the 15 lists
struct VisCheck {
  uint32_t scenes, bad;
  uint64_t listed[3], missing[3], gone;  // gone: objects in the kept lists that a rebuild no longer lists
} g_vis_ck = {};
constexpr uintptr_t kVisListRva[2] = {0x9a978, 0x9a990}, kVisCountRva[2] = {0x9a988, 0x9a9a0};
void vis_list(int k, std::vector<uint32_t>* out) {
  out->clear();
  const uint8_t* mod = reinterpret_cast<const uint8_t*>(g_vis_mod);
  if (k == 2) {
    for (int i = 0; i < 15; ++i) {
      const uint8_t* l = mod + 0x9a964 + 0x144 + i * 0x20;
      const uint32_t c = rd<uint32_t>(l, 4);
      const uint32_t* o = rd<const uint32_t*>(l, 0);
      if (o && c && c < 100000 && readable(o, size_t(c) * 4)) out->insert(out->end(), o, o + c);
    }
    std::sort(out->begin(), out->end());
    return;
  }
  const uint32_t n = rd<uint32_t>(mod, kVisCountRva[k]);
  const uint32_t* p = rd<const uint32_t*>(mod, kVisListRva[k]);
  if (p && n && n < 100000 && readable(p, size_t(n) * 4)) out->assign(p, p + n);
  std::sort(out->begin(), out->end());
}
constexpr float kVisMove = 8.0f, kVisTurnCos = 0.99985f;  // units; |quaternion dot| of a 2 degree turn

// One list set per camera (F5.5ib3c, visibility.md; [Debug] VisSets=0: one shared list, rebuilt after every other pass).
// The engine has one set at d3d.ren+0x9a964: world polygons, world objects, 32 entries, 15 object lists of fixed size.
// Each camera's content is copied to our memory when the engine built it and copied back before that camera draws; the
// arrays stay the engine's. Objects created or removed and portal changes set bits in RenderStruct +0x14c, cleared by
// every render call: read before our first pass of a frame, they drop every copy, so no copy holds a removed object. A
// render call we did not see (counter at client manager +0x19f0) may have cleared them: that drops the copies too.
constexpr uintptr_t kVisSetRva = 0x9a964, kVisSetFnRva = 0x7f430;
constexpr size_t kSetPolys = 0x14, kSetPolyCap = 0x18, kSetPolyN = 0x24, kSetObjs = 0x2c, kSetObjCap = 0x30, kSetObjN = 0x3c;
constexpr size_t kSetEntries = 0x40, kSetEntriesN = 0x140, kSetLists = 0x144, kSetListStride = 0x20, kSetListCap = 0x14;
constexpr int kSetListCount = 15;
constexpr uintptr_t kRebuildBits = 0x49de8c;  // RenderStruct +0x14c
constexpr size_t kRenderCount = 0x19f0;       // client manager: render calls so far
struct VisSet {
  core::vis_keep::Stamp stamp;
  std::vector<uint32_t> polys, objs, lists[kSetListCount];
  uint8_t entries[0x100];
  uint32_t entries_n = 0;
};
VisSet g_set[2];  // kVisGame, kVisMirror
int g_set_in = -1;  // the set whose content the engine's arrays hold, -1 none
bool g_sets_on = true;
uint8_t* g_sets_at = nullptr;  // the engine's set, found for g_sets_mod
HMODULE g_sets_mod = nullptr;
uint32_t g_set_calls = 0;      // render calls seen at the end of our last frame hook
uint32_t g_set_last0 = 0;      // the engine's build time when the running scene started
uint32_t g_set_n[2][4] = {}, g_set_dropped[2] = {}, g_set_refused = 0;  // by vis_keep::Why; dropped: bits, unseen call

uint32_t render_calls() {
  const uint8_t* cm = rd<const uint8_t*>(reinterpret_cast<const uint8_t*>(kClientMgrPtr), 0);
  return cm ? rd<uint32_t>(cm, kRenderCount) : 0;
}

void sets_drop() {
  for (VisSet& s : g_set) s.stamp.valid = false;
  g_set_in = -1;
}

bool sets_bind() {
  if (!g_sets_on || !vis_bind()) return false;
  if (g_vis_mod == g_sets_mod) return g_sets_at != nullptr;
  g_sets_mod = g_vis_mod;
  g_sets_at = nullptr;
  sets_drop();
  uint8_t* mod = reinterpret_cast<uint8_t*>(g_vis_mod);
  const uint8_t* fn = mod + kVisSetFnRva;  // mov eax, the set; ret
  if (!readable(fn, 6) || fn[0] != 0xb8 || fn[5] != 0xc3 || rd<uint8_t*>(fn, 1) != mod + kVisSetRva ||
      !readable(mod + kVisSetRva, kSetLists + kSetListCount * kSetListStride)) {
    CORE_LOG("vis_sets: the list set was not found: one shared list as before");
    return false;
  }
  g_sets_at = mod + kVisSetRva;
  CORE_LOG("vis_sets: one visible list per camera, engine set at %p", static_cast<void*>(g_sets_at));
  return true;
}

void copy_out(size_t ptr, size_t n_at, std::vector<uint32_t>* out) {
  const uint32_t* p = rd<const uint32_t*>(g_sets_at, ptr);
  out->assign(p, p + (p ? rd<uint32_t>(g_sets_at, n_at) : 0));
}

bool copy_in(const std::vector<uint32_t>& v, size_t ptr, size_t cap_at, size_t n_at) {
  uint32_t* p = rd<uint32_t*>(g_sets_at, ptr);
  const uint32_t n = static_cast<uint32_t>(v.size());
  if (n && (!p || rd<uint32_t>(g_sets_at, cap_at) < n)) return false;
  if (n) std::memcpy(p, v.data(), size_t(n) * 4);
  std::memcpy(g_sets_at + n_at, &n, 4);
  return true;
}

void set_save(int k, const float pos[3], const float rot[4]) {
  VisSet& s = g_set[k];
  copy_out(kSetPolys, kSetPolyN, &s.polys);
  copy_out(kSetObjs, kSetObjN, &s.objs);
  for (int i = 0; i < kSetListCount; ++i) {
    const size_t at = kSetLists + i * kSetListStride;
    copy_out(at, at + 4, &s.lists[i]);
  }
  std::memcpy(s.entries, g_sets_at + kSetEntries, sizeof s.entries);
  s.entries_n = rd<uint32_t>(g_sets_at, kSetEntriesN);
  s.stamp.built = *g_vis_last;
  std::memcpy(s.stamp.pos, pos, sizeof s.stamp.pos);
  std::memcpy(s.stamp.rot, rot, sizeof s.stamp.rot);
  s.stamp.valid = true;
  g_set_in = k;
}

bool set_restore(int k) {
  const VisSet& s = g_set[k];
  g_set_in = -1;
  bool ok = copy_in(s.polys, kSetPolys, kSetPolyCap, kSetPolyN) && copy_in(s.objs, kSetObjs, kSetObjCap, kSetObjN);
  for (int i = 0; ok && i < kSetListCount; ++i) {
    const size_t at = kSetLists + i * kSetListStride;
    ok = copy_in(s.lists[i], at, at + kSetListCap, at + 4);
  }
  if (!ok) return false;
  std::memcpy(g_sets_at + kSetEntries, s.entries, sizeof s.entries);
  std::memcpy(g_sets_at + kSetEntriesN, &s.entries_n, 4);
  *g_vis_last = s.stamp.built;
  g_set_in = k;
  return true;
}

// Before our first pass of a game RenderCamera (the bits are still those of the game's update).
void sets_begin() {
  if (!sets_bind()) return;
  if (rd<uint32_t>(reinterpret_cast<const uint8_t*>(kRebuildBits), 0) & 3) ++g_set_dropped[0], sets_drop();
  if (render_calls() != g_set_calls) ++g_set_dropped[1], sets_drop();
}

void sets_end() {
  if (g_sets_at) g_set_calls = render_calls();
}

// Before / after a scene of camera k: its own list in place, or a rebuild forced.
void set_before(int k, const float pos[3], const float rot[4]) {
  using core::vis_keep::Why;
  VisSet& s = g_set[k];
  Why why = core::vis_keep::check(s.stamp, timeGetTime(), static_cast<uint32_t>(*g_vis_interval), pos, rot);
  if (why == Why::keep && g_set_in != k && !set_restore(k)) ++g_set_refused, why = Why::none;
  ++g_set_n[k][static_cast<int>(why)];
  if (why != Why::keep) s.stamp.valid = false, g_set_in = -1, vis_refresh();
  else if (g_vis_check) g_vis_compare = true, vis_refresh();
  g_set_last0 = *g_vis_last;
}

void set_after(int k, const float pos[3], const float rot[4]) {
  if (*g_vis_last == g_set_last0) return;                   // drawn from the list in place
  if (g_vis_check && g_set[k].stamp.valid) g_set_in = -1;  // compared only: the copy keeps its age
  else set_save(k, pos, rot);
}

int render_objects(uint8_t* cam, uint8_t** objects, int count) {
  g_vis_emptied = true;
  g_set_in = -1;
  return reinterpret_cast<RenderObjectsFn>(kRenderObjects)(cam, objects, count);
}

// Before a game scene that follows a sun pass.
void vis_before_scene(const uint8_t* camera) {
  float pos[3];
  std::memcpy(pos, camera + kPos, sizeof pos);
  const render_attach::Camera pc = render_attach::last_camera();
  float move = 0, dot = 0;
  for (int k = 0; k < 3; ++k) move += (pos[k] - g_vis_pos[k]) * (pos[k] - g_vis_pos[k]);
  for (int k = 0; k < 4; ++k) dot += pc.rot[k] * g_vis_rot[k];
  const bool moved = !(move < kVisMove * kVisMove) || !(std::fabs(dot) > kVisTurnCos);
  ++g_vis_n[g_vis_emptied ? 0 : moved ? 1 : 2];
  if (!g_vis_emptied && !moved && g_vis_lazy) {
    if (g_vis_check) g_vis_compare = true, vis_refresh();
    return;
  }
  g_vis_emptied = false;
  std::memcpy(g_vis_pos, pos, sizeof pos);
  std::memcpy(g_vis_rot, pc.rot, sizeof g_vis_rot);
  vis_refresh();
}

bool g_vis_fix = true;      // [Debug] SunViewVisFix=0 shows the bug (A/B)
uint32_t g_probe_pass = 0;  // [Debug] SunViewProbe: pass number to probe (0 = never)

double now_ms() {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}


// ---- sun map world layer (F5.3b1, D156-D158) ----
// Main world (CreateContext init +0): +0x194 world model pointers, +0x198 count; each world model +4 = BSP; BSP +0xa0
// polygon pointers, +0xa4 count; polygon +0x14 flags (word), +0x50 vertex count (word), +0x54 vertex entries of 0x18
// bytes whose first dword points at the world position (sun_meter world_geo, run f53a_m3).
// BSP +0x48 model info flags (0x8 terrain), +4 name of 0x40 bytes (lithtech.exe loader 0x41ff70, F5.6b2c).
constexpr size_t kWorldModels = 0x194, kWorldModelCount = 0x198, kBsp = 4, kBspFlags = 0x48, kBspName = 4;
constexpr size_t kPolys = 0xa0, kPolyCount = 0xa4, kPolyFlags = 0x14, kPolyVerts = 0x50, kPolyVert0 = 0x54;
constexpr size_t kVertStride = 0x18;
// Water census (F5.7a): polygon +0x28 -> its surface (0x48 bytes); surface +0x38 file flags (low 29 bits, top 3 =
// axis), +0x3e texture index (word); BSP +0xbc texture name pointers, +0xc0 count (lithtech.exe loader 0x41ff70,
// disassembly 0x420700-0x4207d0). Water = a texture under "sprites\water\" (wgeom over the 45 world files).
constexpr size_t kPolySurface = 0x28, kSurfPlane = 0x34, kSurfFlags = 0x38, kSurfTex = 0x3e, kBspTexNames = 0xbc, kBspTexCount = 0xc0;

// Character shadows (F5.3b2, D161-D164): parameters handed to ddraw11 at each pass.
ddraw11::ShadowParams g_shadow;
// Shadow-only view (debug, user request 2026-12-08): [Debug] ShadowView=1 at start, ShadowViewKey (Num-) toggles.
volatile LONG g_view = 0;
void on_view_key() {
  const LONG v = InterlockedXor(&g_view, 1) ^ 1;
  CORE_LOG("sun_map: shadow-only view %s", v ? "on" : "off");
}
// Shadows on characters switch (F5.3c2 session): CharShadowKey (Num.) turns the per-pixel shade off and on in game
// (engine whole-model light while off), for A/B at the same spot.
volatile LONG g_chars_on = 1;
char g_chars_key[16] = "";
void on_chars_key() {
  const LONG v = InterlockedXor(&g_chars_on, 1) ^ 1;
  CORE_LOG("char_shadow: shadows on characters %s (key)", v ? "on" : "off");
}
// Model shade like the ground (F5.5): [Render] ModelShade=1 (default), ModelShadeKey (F6) toggles it in game.
volatile LONG g_model_ground = 1;
void on_model_key() {
  const LONG v = InterlockedXor(&g_model_ground, 1) ^ 1;
  CORE_LOG("char_shadow: models in shade like the ground %s (key)", v ? "on" : "off");
}
float g_strength_day = 0.6f, g_strength_night = 0.45f;  // D162, D276
float g_strength_moon = 0.3f;  // D258: under the moon, models shade like the floor (ambient 70% of lit)
int g_clock_hour = -1, g_clock_min = 0;
constexpr uintptr_t kClockPtrRva = 0xd9f40;  // cshell clock object pointer (sun meter); raw +0x34 min, +0x38 hour
constexpr size_t kClockMin = 0x34, kClockHour = 0x38;

// 24-hour clock (raw +0x38 is 0..23: cshell 0x10054d60 makes the 12-hour form from it).
void read_clock() {
  HMODULE cs = GetModuleHandleA("cshell.dll");
  const uint8_t* slot = cs ? reinterpret_cast<const uint8_t*>(cs) + kClockPtrRva : nullptr;
  const uint8_t* clock = slot && readable(slot, 4) ? rd<const uint8_t*>(slot, 0) : nullptr;
  if (!readable(clock, kClockHour + 4)) {
    g_clock_hour = -1;
    return;
  }
  const int h = rd<int32_t>(clock, kClockHour), m = rd<int32_t>(clock, kClockMin);
  g_clock_hour = h >= 0 && h < 24 ? h : -1;
  g_clock_min = m;
}

bool g_world_all = false;    // [Debug] SunWorldAll=1: every polygon, not only flag bit 0 (default: bit 0 set)
bool g_terrain = true;       // [Debug] WorldTerrain=0: terrain models (BSP flags 0x8) out of the world layer (D247)
bool g_rock_normals = true;  // [Debug] RockNormals=0: rock in object models keeps flat sun normals (F5.6k, D606)
bool g_poly_lights = true;    // [Debug] PolyLights=0: no poly_lights lines (F5.6g)
bool g_water_blocks = false;  // [Debug] WaterBlocksSun=1: water polygons stay in the world layer (before F5.7b2c)
bool g_vertex_walls = true;  // [Debug] VertexWalls=0: solid walls lit per vertex out of the world layer (F5.6g, D345)
float g_cut_margin = 32.0f;  // [Debug] SunCutMargin: world above the highest character + this is cut (D156)
float g_last_cut = 0;
float g_cam_pos[3] = {};  // our sun camera position of the last pass
uint64_t g_last_tris = 0;
double g_last_world_ms = 0;

// One VirtualQuery per committed region instead of per read (~100 k reads per walk; as sun_meter world_geo).
struct RegionCache {
  uintptr_t lo = 0, hi = 0;
  bool ok(const void* p, size_t n) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (a && a >= lo && a + n <= hi) return true;
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    lo = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    hi = lo + mbi.RegionSize;
    return a + n <= hi;
  }
};

// Flag census (F5.3b3, D179): [Debug] SunFlagCensus=1 keeps every world polygon with its flags; at each census frame
// (ab_run -Census) the points of the client's draws (ddraw11::set_census_points) are matched to them. Answers which
// polygon flags the game draws. Tolerance [Debug] SunFlagTol (world units, 2).
bool g_flag_census = false;
float g_flag_tol = 2.0f;
core::poly_match::Index g_polys;

// Water draw census (F5.7a): the world's water polygons (texture under sprites\\water\\, see core::water_reflect::water_surface), tag =
// index into g_water_keys ("model|texture|flags"); at each census frame every draw triangle center is matched to
// them and the census groups that land on water are logged (`water: census` lines). Tolerance g_flag_tol.
core::poly_match::Index g_water;
std::vector<std::string> g_water_keys;
// Water reflection: [Render] WaterMirror 0 = off, 1 = full (planar, F5.7d2, D328-D338), 2 = light (screen-space march
// with a mirror image of the sky behind it, F5.5ib3d). g_planar: any of the two is on; strength per water key
// ([Water] <world>.<tex>Reflect / <tex>Reflect over [Render] WaterMirrorStrength, percent, D338).
bool g_planar = false;
float g_planar_strength = 0.50f;
// See-through by the water crossed (F5.7b2a, D312, D317): one switch, clear share and opaque depth per type.
bool g_clear_on = false;
bool g_depth_view = false;  // [Debug] WaterDepthView
float g_clear_ocean = 0.85f, g_clear_other = 0.85f, g_depth_ocean = 450.0f, g_depth_other = 450.0f;
std::vector<ddraw11::WaterClass> g_water_cls;  // per g_water_keys entry (plane_y unused)
// Opaque waters (F5.7b2b, D305): fountains, wells, water125: surface flag 0x8 (transparent) not set and facing up (the
// sides and bottoms of water boxes stay as they are). [Render] WaterOpaque=0: drawn as the game does.
bool g_water_opaque = true;
// Waves (F5.7f1, D370, D373): [Render] WaterWaves switch; strength (percent of the slope map's RMS slope) and base
// size (world units) per class, per map/texture keys Wave / WaveSize.
bool g_waves_on = false;
int g_wave_ocean = 25, g_wave_other = 18, g_wave_size_ocean = 600, g_wave_size_other = 160;
int g_wave_plain_ocean = 100, g_wave_plain_other = 0;  // texture replaced by its mean color, percent (D447)
int g_lift = 0, g_lift_limit = 40;  // under-water lift (F5.7b2c, D364; off by D376): [Render] WaterLift, WaterLiftLimit (%)
int g_bright = 200;  // ocean color gain (F5.7b2c, D364): [Render] WaterBright (percent, 100 = the game's)
float g_clear_opaque = 0.35f;  // their see-through at no water crossed: shallow basins look empty at 85%
std::vector<uint8_t> g_water_up;  // per g_water polygon: 1 = opaque water facing up

// ddraw11 water classifier: the draw is water when more than half of its sampled triangle centers lie on a water
// polygon (F5.7a draw link: water groups 100%, others <= 3%); strength of the most hit key, plane y = their mean y.
// WaterKey (L) goes through the reflections in game for A/B at the same spot: full, light, off (F5.5ib3d); the
// see-through stays (D335). Without a reflection in the INI it switches the other water effects.
volatile LONG g_water_key_on = 1;
volatile LONG g_refl_mode = 0;  // 0 off, 1 full, 2 light: what is drawn now
const char* refl_name(LONG m) { return m == 1 ? "full (planar)" : m == 2 ? "light (screen-space)" : "off"; }
void on_water_key() {
  if (g_planar) {
    const LONG m = g_refl_mode == 1 ? 2 : g_refl_mode == 2 ? 0 : 1;
    InterlockedExchange(&g_refl_mode, m);
    InterlockedExchange(&g_water_key_on, m != 0);
    CORE_LOG("water_draw: reflection %s (key)", refl_name(m));
    return;
  }
  const LONG v = InterlockedXor(&g_water_key_on, 1) ^ 1;
  CORE_LOG("water_draw: water effects %s (key)", v ? "on" : "off");
}

bool classify_water(const float* xyz, size_t n, ddraw11::WaterClass* out) {
  if ((!g_clear_on && !g_depth_view && !g_planar) || (!g_water_key_on && !g_planar) ||
      g_water.polys.empty() || !n)
    return false;
  uint32_t tags[ddraw11::kWaterSamples] = {}, counts[ddraw11::kWaterSamples] = {};
  size_t nt = 0, on = 0, up = 0;
  double ysum = 0;
  for (size_t i = 0; i < n; ++i) {
    const float* q = xyz + i * 3;
    int tag = -1;
    bool is_up = false;
    g_water.match(q, g_flag_tol, [&](size_t k) {
      if (tag < 0) tag = static_cast<int>(g_water.polys[k].tag);
      is_up = is_up || (k < g_water_up.size() && g_water_up[k]);
    });
    if (tag < 0) continue;
    up += is_up;
    ++on, ysum += q[1];
    size_t j = 0;
    while (j < nt && tags[j] != static_cast<uint32_t>(tag)) ++j;
    if (j == nt && nt < ddraw11::kWaterSamples) tags[nt++] = static_cast<uint32_t>(tag);
    if (j < nt) ++counts[j];
  }
  if (on * 2 <= n) return false;
  size_t best = 0;
  for (size_t j = 1; j < nt; ++j)
    if (counts[j] > counts[best]) best = j;
  if (tags[best] < g_water_cls.size()) *out = g_water_cls[tags[best]];
  else out->reflect = g_planar ? g_planar_strength : 0, out->clear = g_clear_on ? g_clear_other : 0,
  out->depth = g_depth_other;
  out->plane_y = static_cast<float>(ysum / static_cast<double>(on));
  out->hold = up == on;
  if (!g_water_key_on) out->reflect = 0;  // planar mode, key off: see-through alone
  return true;
}

void water_log(const char* why) {
  static ddraw11::WaterStats last = {};
  const ddraw11::WaterStats s = ddraw11::water_stats();
  const double f = static_cast<double>(s.frames > last.frames ? s.frames - last.frames : 1);
  CORE_LOG("water_draw: lamps known %zu", ddraw11::water_lamps());
  CORE_LOG("water_draw: %s: reflection %s, see-through %s%s; per frame: candidates %.1f, water %.1f (merged %.1f), see-through %.1f, "
           "planar %.1f, no mirror %.2f, opaque drawn late %.2f, not drawn by us %.2f, copies %.2f, fog unfogged %.2f, waves %.2f, plain %.2f, rain %.2f; cpu ms per frame: classify %.4f, copy %.4f "
           "(%.0f frames)", why,
           refl_name(g_refl_mode), g_clear_on ? "on" : "off",
           !g_water_key_on ? " (key: off now)" : "",
           (s.candidates - last.candidates) / f, (s.water - last.water) / f, (s.merged - last.merged) / f, (s.clear - last.clear) / f,
           (s.planar - last.planar) / f, (s.no_mirror - last.no_mirror) / f, (s.held - last.held) / f, (s.no_camera - last.no_camera) / f,
           (s.captures - last.captures) / f, (s.unfog - last.unfog) / f, (s.waves - last.waves) / f, (s.plain - last.plain) / f, (s.rain - last.rain) / f, (s.classify_ms - last.classify_ms) / f,
           (s.capture_ms - last.capture_ms) / f, f);
  last = s;
}

void on_water_points(const float* p, size_t n) {
  std::map<int, std::pair<uint32_t, std::map<uint32_t, uint32_t>>> groups;  // group -> points, water key -> points
  uint32_t on_water = 0;
  for (size_t i = 0; i < n; ++i) {
    const float* q = p + 5 * i;
    auto& g = groups[static_cast<int>(q[4])];
    ++g.first;
    bool hit = false;
    g_water.match(q, g_flag_tol, [&](size_t k) {
      if (!hit) ++g.second[g_water.polys[k].tag], hit = true;
    });
    on_water += hit;
  }
  CORE_LOG("water: census %zu points, %u on water polygons (%zu water polygons, tol %.1f)", n, on_water,
           g_water.polys.size(), g_flag_tol);
  for (const auto& e : groups)
    for (const auto& w : e.second.second)
      CORE_LOG("water: census g%d points %u on water %u: %s", e.first, e.second.first, w.second,
               w.first < g_water_keys.size() ? g_water_keys[w.first].c_str() : "?");
}

void on_census_points(const float* p, size_t n);
void on_points(const float* p, size_t n) {
  on_water_points(p, n);
  if (g_flag_census) on_census_points(p, n);
}

void on_census_points(const float* p, size_t n) {
  static const char* kClass[4] = {"lightmap", "multiply", "opaque", "other"};
  struct Tally {
    uint32_t points = 0, none = 0, kept = 0, clear = 0, both = 0;
  } t[4];
  std::vector<uint8_t> any(g_polys.polys.size()), sole(g_polys.polys.size());  // bit per class
  uint32_t samples = 0;
  std::map<int, uint32_t> clear_groups;  // census group -> points on bit0-clear polygons only
  std::vector<size_t> m;
  for (size_t i = 0; i < n; ++i) {
    const float* q = p + 5 * i;
    const int c = static_cast<int>(q[3]) & 3;
    const int grp = static_cast<int>(q[4]);
    m.clear();
    g_polys.match(q, g_flag_tol, [&](size_t k) { m.push_back(k); });
    bool has_set = false, has_clear = false;
    for (size_t k : m) {
      (g_polys.polys[k].tag & 1 ? has_set : has_clear) = true;
      any[k] |= uint8_t(1u << c);
    }
    ++t[c].points;
    if (m.empty()) ++t[c].none;
    else if (has_set && has_clear) ++t[c].both;
    else if (has_set) ++t[c].kept;
    else {
      ++t[c].clear;
      for (size_t k : m) sole[k] |= uint8_t(1u << c);
      ++clear_groups[grp];
      if (c != 3 && samples < 16) {
        ++samples;
        const core::poly_match::Poly& g = g_polys.polys[m[0]];
        CORE_LOG("sun_flags: %s g%d point %.0f %.0f %.0f on flags %04x only (%zu polygons) box %.0f %.0f %.0f .. %.0f %.0f "
                 "%.0f normal %.2f %.2f %.2f", kClass[c], grp, q[0], q[1], q[2], g.tag, m.size(), g.lo[0], g.lo[1], g.lo[2],
                 g.hi[0], g.hi[1], g.hi[2], g.n[0], g.n[1], g.n[2]);
      }
    }
  }
  for (int c = 0; c < 4; ++c)
    if (t[c].points)
      CORE_LOG("sun_flags: %s points %u: none %u, bit0 set only %u, bit0 clear only %u, both %u (tol %.1f)", kClass[c],
               t[c].points, t[c].none, t[c].kept, t[c].clear, t[c].both, g_flag_tol);
  for (const auto& e : clear_groups)
    CORE_LOG("sun_flags: census g%d: %u points on bit0-clear polygons only", e.first, e.second);
  // Per flags value: polygons in the world, hit by any lightmap/multiply point, hit where no bit0-set polygon was.
  std::map<uint32_t, uint32_t> total, lm, lm_sole, mul, mul_sole, op, op_sole;
  for (size_t k = 0; k < g_polys.polys.size(); ++k) {
    const uint32_t f = g_polys.polys[k].tag;
    ++total[f];
    if (any[k] & 1) ++lm[f];
    if (sole[k] & 1) ++lm_sole[f];
    if (any[k] & 2) ++mul[f];
    if (sole[k] & 2) ++mul_sole[f];
    if (any[k] & 4) ++op[f];
    if (sole[k] & 4) ++op_sole[f];
  }
  for (const auto& e : total)
    CORE_LOG("sun_flags: flags %04x polygons %u: lightmap hit %u (alone %u), multiply hit %u (alone %u), opaque hit "
             "%u (alone %u)", e.first, e.second, lm[e.first], lm_sole[e.first], mul[e.first], mul_sole[e.first],
             op[e.first], op_sole[e.first]);
}

void forget_cubes();

void on_context(uint8_t* init, uint8_t*) {
  g_world_new = true;
  forget_cubes();
  // Shadows and water effects off: no world geometry needed.
  if (g_meter_only && !g_clear_on && !g_depth_view && !g_planar) return;
  for (auto& v : g_static_objs) v.clear();
  g_far_objs.clear();  // F5.6e: the old world's characters
  g_seen_draw.clear();
  g_seen_last = nullptr;
  g_jobs.clear();
  g_polys = core::poly_match::Index();
  g_water = core::poly_match::Index();
  g_water_keys.clear();
  g_water_cls.clear();
  g_water_up.clear();
  std::vector<float> hold;  // y ranges of the opaque waters (F5.7b2b)
  uint32_t hold_polys = 0;
  std::map<std::string, uint32_t> water_key_index;
  ddraw11::sun_shadow_drop();
  ddraw11::drop_lamp_tiles();  // the last map belongs to the old world
  ddraw11::drop_skin_geometry();  // model pieces of the old world (GPU tiles)
  RegionCache rc;
  auto readable = [&rc](const void* p, size_t n) { return rc.ok(p, n); };
  const LARGE_INTEGER t0 = [] { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t; }();
  const uint8_t* world = readable(init, 4) ? rd<const uint8_t*>(init, 0) : nullptr;
  std::vector<float> tri;
  std::vector<float> wn_xyz;  // world sun normal polygons (F5.6b2e)
  std::vector<uint16_t> wn_cnt;
  std::vector<uint32_t> wn_tag, wn_flags;
  std::map<uint16_t, std::pair<uint32_t, uint32_t>> by_flags;  // flags -> polygons, triangles
  std::map<uint32_t, uint32_t> by_model_flags;                  // BSP info flags -> models
  std::map<std::string, uint32_t> water;                         // "model|texture|flags" -> polygons (F5.7a)
  uint32_t water_unnamed = 0;                                    // polygons whose texture name was unreadable
  uint32_t models = 0, bad = 0, kept_polys = 0, terrain_models = 0, terrain_polys = 0, terrain_tris = 0;
  uint32_t wall_polys = 0, wall_tris = 0;  // vertex-lit walls (F5.6g)
  uint32_t panes = 0;                      // see-through panes left out (F5.6j2d)
  uint32_t rocks = 0;                      // rock polygons of object models in the normals set (F5.6k)
  uint32_t water_blockers = 0;             // water polygons the blocker rule would keep (F5.7b2c)
  std::map<std::string, uint32_t> water_blockers_by_model;
  if (readable(world, kWorldModelCount + 4)) {
    models = rd<uint32_t>(world, kWorldModelCount);
    const uint8_t* list = rd<const uint8_t*>(world, kWorldModels);
    if (models > 100000 || !readable(list, size_t(models) * 4)) models = 0;
    for (uint32_t m = 0; m < models; ++m) {
      const uint8_t* wm = rd<const uint8_t*>(list, m * 4);
      const uint8_t* bsp = readable(wm, kBsp + 4) ? rd<const uint8_t*>(wm, kBsp) : nullptr;
      if (!readable(bsp, kPolyCount + 4)) { ++bad; continue; }
      const uint32_t mflags = rd<uint32_t>(bsp, kBspFlags);
      const bool terrain = (mflags & core::sun_rule::kModelTerrain) != 0;
      const uint32_t np = rd<uint32_t>(bsp, kPolyCount);
      ++by_model_flags[mflags];
      if (terrain) {  // meter (F5.6b2c): names and counts must equal the world file (wgeom)
        ++terrain_models;
        char nm[0x41] = "?";
        if (readable(bsp + kBspName, 0x40)) std::memcpy(nm, bsp + kBspName, 0x40), nm[0x40] = 0;
        CORE_LOG("sun_map: terrain model %u '%s' flags %x polygons %u%s", m, nm, mflags, np,
                 g_terrain ? "" : " (off: WorldTerrain=0)");
      }
      char mname[0x41] = "?";
      if (readable(bsp + kBspName, 0x40)) std::memcpy(mname, bsp + kBspName, 0x40), mname[0x40] = 0;
      const uint32_t ntex = readable(bsp, kBspTexCount + 4) ? rd<uint32_t>(bsp, kBspTexCount) : 0;
      const char* const* tex_names =
          ntex && ntex < 100000 && readable(rd<const uint8_t*>(bsp, kBspTexNames), size_t(ntex) * 4)
              ? rd<const char* const*>(bsp, kBspTexNames)
              : nullptr;
      const uint8_t* pl = rd<const uint8_t*>(bsp, kPolys);
      if (np > 1000000 || !readable(pl, size_t(np) * 4)) { ++bad; continue; }
      for (uint32_t i = 0; i < np; ++i) {
        const uint8_t* poly = rd<const uint8_t*>(pl, i * 4);
        if (!readable(poly, kPolyVert0)) { ++bad; continue; }
        const uint16_t n = rd<uint16_t>(poly, kPolyVerts);
        const uint16_t fl = rd<uint16_t>(poly, kPolyFlags);
        int water_tag = -1;
        bool is_water_art = false, sky_art = false, terrain_art = false;
        if (readable(poly, kPolySurface + 4)) {  // water census (F5.7a)
          const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurface);
          if (readable(surf, kSurfTex + 2)) {
            const uint16_t ti = rd<uint16_t>(surf, kSurfTex);
            const char* src = tex_names && ti < ntex ? tex_names[ti] : nullptr;
            char nm[96];
            size_t len = 0;
            while (src && len + 1 < sizeof(nm) && readable(src + len, 1) && src[len]) nm[len] = src[len], ++len;
            nm[len] = 0;
            if (len) {
              is_water_art = core::water_reflect::water_art(nm);
              for (const char* c = nm; *c; ++c) {
                sky_art = sky_art || _strnicmp(c, "\\skybox\\", 8) == 0;
                terrain_art = terrain_art || _strnicmp(c, "\\terrain\\", 9) == 0;
              }
              if (core::water_reflect::water_surface(nm, rd<uint32_t>(surf, kSurfFlags))) {
                char key[256];
                std::snprintf(key, sizeof(key), "%s|%s|%x", mname, nm, rd<uint32_t>(surf, kSurfFlags) & 0x1fffffffu);
                ++water[key];
                auto ins = water_key_index.emplace(key, static_cast<uint32_t>(g_water_keys.size()));
                if (ins.second) {
                  g_water_keys.push_back(key);
                  ddraw11::WaterClass wc;
                  wc.reflect = 0;
                  // See-through per map and texture (D320, D325): [Water] <world>.<tex>Clear (percent) / Depth
                  // (units) over <tex>Clear / Depth over the built-in default.
                  const std::string tk = core::water_reflect::texture_key(nm);
                  const std::string wk = core::water_reflect::texture_key(auto_load::world_name());
                  // An opaque water has its own value and key (OpaqueClear): the bootcamp fountain and moat are both ocean4.
                  const bool opaque = !(rd<uint32_t>(surf, kSurfFlags) & 0x8);
                  const float c0 = opaque ? g_clear_opaque
                                          : core::water_reflect::clear_default(wk, tk, g_clear_ocean, g_clear_other);
                  const float d0 = core::water_reflect::strength_for(nm, g_depth_ocean, g_depth_other);
                  auto val = [&](const char* what, int def) {
                    def = core::ini::get_int("Water", (tk + what).c_str(), def);
                    return core::ini::get_int("Water", (wk + "." + tk + what).c_str(), def);
                  };
                  const float cv = val(opaque ? "OpaqueClear" : "Clear", int(c0 * 100 + 0.5f)) / 100.0f;
                  wc.clear = g_clear_on ? cv : 0;
                  wc.depth = static_cast<float>(val("Depth", int(d0 + 0.5f)));
                  if (g_planar) wc.reflect = val("Reflect", int(g_planar_strength * 100 + 0.5f)) / 100.0f;  // D338
                  // Under-water lift (F5.7b2c, D360): oceans only, per map/texture key Lift over [Render] WaterLift.
                  const bool ocean = tk.find("ocean") != std::string::npos;
                  wc.lift = g_clear_on && !opaque ? val("Lift", ocean ? g_lift : 0) / 100.0f : 0;
                  wc.lift_limit = g_lift_limit / 100.0f;
                  wc.bright = g_clear_on && !opaque
                                  ? val("Bright", core::water_reflect::bright_default(wk, tk, g_bright)) / 100.0f
                                  : 1.0f;
                  const bool slime = tk == "slime";  // sewers: dark, the waves need more to be seen at all
                  wc.wave = g_waves_on ? val("Wave", ocean ? g_wave_ocean : slime ? 2 * g_wave_other : g_wave_other) / 100.0f : 0;
                  wc.wave_size = static_cast<float>(
                      (std::max)(16, val("WaveSize", ocean ? g_wave_size_ocean : g_wave_size_other)));
                  wc.wave_plain = std::clamp(val("Plain", ocean ? g_wave_plain_ocean : g_wave_plain_other), 0, 100) / 100.0f;
                  g_water_cls.push_back(wc);
                  CORE_LOG("water_draw: key %s: world '%s' texture '%s' see-through %.2f depth %.0f reflect %.2f "
                           "lift %.2f limit %.2f bright %.2f waves %.2f size %.0f plain %.2f", key, wk.c_str(), tk.c_str(), cv,
                           wc.depth, wc.reflect, wc.lift, wc.lift_limit, wc.bright, wc.wave, wc.wave_size,
                           wc.wave_plain);
                }
                water_tag = static_cast<int>(ins.first->second);
              }
            } else {
              ++water_unnamed;
            }
          }
        }
        uint32_t sflags = 0;  // surface flags (F5.6g vertex-lit walls)
        if (readable(poly, kPolySurface + 4)) {
          const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurface);
          if (readable(surf, kSurfFlags + 4)) sflags = rd<uint32_t>(surf, kSurfFlags) & 0x1fffffffu;
        }
        const bool wall = g_vertex_walls && !(fl & 1) && !terrain && core::sun_rule::vertex_lit_wall(sflags, mflags);
        auto& h = by_flags[fl];
        ++h.first;
        h.second += n >= 3 ? n - 2u : 0u;
        if (n < 3 || n > 64 || !readable(poly + kPolyVert0, size_t(n) * kVertStride)) continue;
        bool keep = g_world_all || wall || core::sun_rule::world_blocker(fl, mflags, g_terrain);
        // Water lets the sun through (F5.7b2c): the hidden BlueWater0 box put the whole Island seabed in shade.
        if (keep && (water_tag >= 0 || is_water_art)) {
          ++water_blockers;
          ++water_blockers_by_model[mname];
          if (!g_water_blocks) keep = false;
        }
        if (keep && core::sun_rule::see_through_pane(sflags, sky_art)) keep = false, ++panes;  // F5.6j2d
        // World sun normals (F5.6b2e, D249): the polygons the game draws as receivers (D179 + terrain, D247).
        const bool rock = g_rock_normals && core::sun_rule::object_rock(fl, mflags, sflags, terrain_art);  // F5.6k
        rocks += rock;
        const bool for_normals = rock || core::sun_rule::world_blocker(fl, mflags, true);
        if (!keep && !g_flag_census && !for_normals && water_tag < 0) continue;
        float v[64][3];
        bool ok = true;
        for (uint16_t k = 0; k < n && ok; ++k) {
          const float* pos = rd<const float*>(poly, kPolyVert0 + k * kVertStride);
          ok = readable(pos, 12);
          if (ok) std::memcpy(v[k], pos, 12);
        }
        if (!ok) { ++bad; continue; }
        if (g_flag_census) g_polys.add(&v[0][0], n, fl | (terrain ? 0x10000u : 0u));  // bit 16: terrain model
        if (water_tag >= 0 && g_water.add(&v[0][0], n, static_cast<uint32_t>(water_tag))) {
          const float* pn = nullptr;  // surface plane: normal, distance
          const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurface);
          if (readable(surf, kSurfPlane + 4)) pn = rd<const float*>(surf, kSurfPlane);
          const bool up = g_water_opaque && !(sflags & 0x8) && readable(pn, 12) && pn[1] > 0.9f;
          g_water_up.push_back(up ? 1 : 0);
          if (up) {
            ++hold_polys;
            const core::poly_match::Poly& wp = g_water.polys.back();
            core::water_reflect::add_range(&hold, wp.lo[1] - g_flag_tol, wp.hi[1] + g_flag_tol);
          }
        }
        if (for_normals) {
          wn_xyz.insert(wn_xyz.end(), &v[0][0], &v[0][0] + 3 * n);
          wn_cnt.push_back(n), wn_tag.push_back(m), wn_flags.push_back(fl | (rock ? core::world_normals::kRock : 0u));
        }
        if (!keep) continue;
        ++kept_polys;
        if (wall) ++wall_polys, wall_tris += n - 2u;
        if (terrain && !(fl & 1)) ++terrain_polys, terrain_tris += n - 2u;
        for (uint16_t k = 1; k + 1 < n; ++k) {  // fan
          tri.insert(tri.end(), v[0], v[0] + 3);
          tri.insert(tri.end(), v[k], v[k] + 3);
          tri.insert(tri.end(), v[k + 1], v[k + 1] + 3);
        }
      }
    }
  }
  ddraw11::set_sun_world(tri.data(), tri.size() / 3);
  ddraw11::set_world_polys(wn_xyz.data(), wn_cnt.data(), wn_tag.data(), wn_flags.data(), wn_cnt.size());
  CORE_LOG("sun_map: see-through panes left out of the world layer %u (F5.6j2d)", panes);
  CORE_LOG("sun_map: world sun normal polygons %zu vertices %zu (F5.6b2e), rock in object models %u (F5.6k, %s)",
           wn_cnt.size(), wn_xyz.size() / 3, rocks, g_rock_normals ? "on" : "off");
  LARGE_INTEGER t1, f;
  QueryPerformanceCounter(&t1);
  QueryPerformanceFrequency(&f);
  CORE_LOG("sun_map: world %p models %u polygons kept %u triangles %llu (%s) unreadable %u, %.2f ms",
           static_cast<const void*>(world), models, kept_polys, static_cast<unsigned long long>(tri.size() / 9),
           g_world_all ? "all polygons" : (g_terrain ? "flag bit 0 set + terrain" : "flag bit 0 set"), bad,
           double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart));
  CORE_LOG("sun_map: terrain models %u, flags-0 terrain polygons added %u triangles %u (%s)", terrain_models,
           terrain_polys, terrain_tris, g_terrain ? "on" : "off");
  CORE_LOG("sun_map: vertex-lit wall polygons added %u triangles %u (%s)", wall_polys, wall_tris,
           g_vertex_walls ? "on" : "off");
  CORE_LOG("sun_map: water polygons by the blocker rule %u (%s)", water_blockers,
           g_water_blocks ? "kept: WaterBlocksSun=1" : "left out");
  for (const auto& e : water_blockers_by_model)
    CORE_LOG("sun_map:   water blockers in model '%s': %u", e.first.c_str(), e.second);
  for (const auto& e : by_model_flags) CORE_LOG("sun_map:   model flags %x: models %u", e.first, e.second);
  ddraw11::set_water_hold(hold.data(), hold.size() / 2);
  CORE_LOG("water_draw: opaque water polygons facing up %u, y ranges %zu (first %.1f..%.1f)%s", hold_polys, hold.size() / 2,
           hold.empty() ? 0.0f : hold[0], hold.empty() ? 0.0f : hold[1], g_water_opaque ? "" : " (WaterOpaque=0)");
  CORE_LOG("water: world census %zu model/texture/flag sets, polygons without a readable name %u", water.size(),
           water_unnamed);
  for (const auto& e : water) CORE_LOG("water:   %s polygons %u", e.first.c_str(), e.second);
  for (const auto& e : by_flags)
    CORE_LOG("sun_map:   polygon flags %04x: polygons %u triangles %u%s", e.first, e.second.first, e.second.second,
             (g_world_all || (e.first & 1)) ? "" : " (in the map only in terrain models)");
}

// Map images and the coherence check (once per run, at the image pass), per tile (F5.3b4): each listed character's
// origin projected by its tile's camera must land on the character layer inside its tile (within kFindPx texels);
// the caster texels' box in the tile shows how much of the tile the character fills and whether it touches the
// tile's border (cut off: the tile is too small for it).
constexpr int kFindPx = 12;

void map_check(uint8_t** list, int n) {
  std::vector<float> ch, wo;
  int size = 0;
  if (!ddraw11::read_sun_depths(&ch, &wo, &size) || size <= 0) {
    CORE_LOG("sun_map: check skipped (no layers)");
    return;
  }
  namespace sr = core::sun_rule;
  std::vector<uint32_t> cls(ch.size());
  uint32_t counts[4] = {};
  for (size_t i = 0; i < ch.size(); ++i) {
    const sr::Texel t = sr::classify(ch[i], wo[i]);
    ++counts[static_cast<int>(t)];
    cls[i] = t == sr::Texel::empty ? 0xff000000u
           : t == sr::Texel::world ? 0xff606060u
           : t == sr::Texel::caster_lit ? 0xffff3030u : 0xff3050ffu;
  }
  const bool s1 = shot::save_bmp("sun_layers.bmp", cls, size, size);
  CORE_LOG("sun_map: layers %dx%d empty %u world %u caster_lit %u caster_hidden %u; image %s", size, size, counts[0],
           counts[1], counts[2], counts[3], s1 ? "shots\\sun_layers.bmp" : "FAILED");
  const float k = static_cast<float>(size) / static_cast<float>(kLogical);
  int found = 0, touching = 0;
  for (int i = 0; i < n && i < ddraw11::sun_tiles(); ++i) {
    const ddraw11::SunTile t = ddraw11::sun_tile(i);
    const int x0 = static_cast<int>(t.rect[0] * k), y0 = static_cast<int>(t.rect[1] * k);
    const int x1 = static_cast<int>((t.rect[0] + t.rect[2]) * k), y1 = static_cast<int>((t.rect[1] + t.rect[3]) * k);
    int bx0 = x1, by0 = y1, bx1 = -1, by1 = -1, texels = 0, hidden = 0;
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x)
        if (ch[static_cast<size_t>(y) * size + x] < 1.0f) {
          ++texels;
          hidden += cls[static_cast<size_t>(y) * size + x] == 0xff3050ffu;  // world nearer the sun (F5.3c1)
          bx0 = (std::min)(bx0, x), by0 = (std::min)(by0, y), bx1 = (std::max)(bx1, x), by1 = (std::max)(by1, y);
        }
    const bool touch = texels && (bx0 == x0 || by0 == y0 || bx1 == x1 - 1 || by1 == y1 - 1);
    touching += touch;
    const core::reproject::Camera cam = core::reproject::make(t.view, t.proj, t.rect[0], t.rect[1], t.rect[2], t.rect[3]);
    const double p[3] = {rd<float>(list[i], kPos), rd<float>(list[i], kPos + 4), rd<float>(list[i], kPos + 8)};
    double x = 0, y = 0, z = 0, rhw = 0;
    const bool in = t.camera && cam.ok && core::reproject::to_screen(cam, p, &x, &y, &z, &rhw);
    const int mx = static_cast<int>(x * k), my = static_cast<int>(y * k);
    int best = -1;
    for (int dy = -kFindPx; in && dy <= kFindPx; ++dy)
      for (int dx = -kFindPx; dx <= kFindPx; ++dx) {
        const int xx = mx + dx, yy = my + dy;
        if (xx < x0 || yy < y0 || xx >= x1 || yy >= y1 || ch[static_cast<size_t>(yy) * size + xx] >= 1.0f) continue;
        if (best < 0 || dx * dx + dy * dy < best) best = dx * dx + dy * dy;
      }
    found += best >= 0;
    const uint8_t* md = rd<const uint8_t*>(list[i], kModelData);
    const char* name = readable(md, 8) ? rd<const char*>(md, 4) : nullptr;
    char nm[64] = "?";
    if (name && readable(name, 1)) {
      size_t j = 0;
      for (; j + 1 < sizeof nm && readable(name + j, 1) && name[j]; ++j) nm[j] = name[j];
      nm[j] = 0;
    }
    CORE_LOG("sun_map:   tile %d \"%s\" pos %.0f %.0f %.0f top %+.0f: origin %s (%.1f px), caster texels %d (hidden %d) box %dx%d%s, "
             "vertices %llu spill %llu",
             i, nm, p[0], p[1], p[2], t.top_y - p[1], best >= 0 ? "found" : "NOT FOUND",
             best >= 0 ? std::sqrt(float(best)) : -1.0f, texels, hidden, texels ? bx1 - bx0 + 1 : 0, texels ? by1 - by0 + 1 : 0,
             touch ? " TOUCHES THE BORDER" : "", static_cast<unsigned long long>(t.vertices),
             static_cast<unsigned long long>(t.spill));
  }
  CORE_LOG("sun_map: coherence tiles %d found %d touching the border %d world tris %llu %.3f ms", n, found, touching,
           static_cast<unsigned long long>(g_last_tris), g_last_world_ms);
}

// Trembling meter (F5.3b3, D180): [Debug] SunJitter=N reads the map back on N passes from the image pass on
// (g_delay) and follows each listed character: its caster texels in its tile (count, centroid) and the centroid
// relative to the character's origin projected by the tile camera (texels). A still character whose relative
// centroid jumps by >= 1 texel between passes trembles in the map; a smooth drift is its animation. Summary per
// character when the N passes are done ("sun_jitter:" lines). Debug only: one GPU readback per pass.
uint32_t g_jitter_left = 0;
struct JitterTrack {
  char name[48] = "?";
  uint32_t passes = 0, jumps = 0, snap_moves = 0, count_min = 0xffffffffu, count_max = 0, empty = 0;
  double first[3] = {}, pos_move = 0, rel_prev[2] = {}, sum_d = 0, max_d = 0, sc_prev[3] = {};
  bool have_prev = false;
};
std::map<const uint8_t*, JitterTrack> g_jitter;

void jitter_sample(uint8_t** list, int n, const float (*centers)[3]) {
  std::vector<float> ch, wo;
  int size = 0;
  if (!ddraw11::read_sun_depths(&ch, &wo, &size) || size <= 0) return;
  const float k = static_cast<float>(size) / static_cast<float>(kLogical);
  for (int i = 0; i < n && i < ddraw11::sun_tiles(); ++i) {
    const ddraw11::SunTile t = ddraw11::sun_tile(i);
    JitterTrack& j = g_jitter[list[i]];
    const double p[3] = {rd<float>(list[i], kPos), rd<float>(list[i], kPos + 4), rd<float>(list[i], kPos + 8)};
    if (!j.passes) {
      std::memcpy(j.first, p, sizeof p);
      const uint8_t* md = rd<const uint8_t*>(list[i], kModelData);
      const char* name = readable(md, 8) ? rd<const char*>(md, 4) : nullptr;
      size_t c = 0;
      for (; name && c + 1 < sizeof j.name && readable(name + c, 1) && name[c]; ++c) j.name[c] = name[c];
      j.name[c] = 0;
    }
    ++j.passes;
    const double dm = std::sqrt((p[0] - j.first[0]) * (p[0] - j.first[0]) + (p[1] - j.first[1]) * (p[1] - j.first[1]) +
                                (p[2] - j.first[2]) * (p[2] - j.first[2]));
    j.pos_move = (std::max)(j.pos_move, dm);
    if (j.passes > 1 && (centers[i][0] != j.sc_prev[0] || centers[i][1] != j.sc_prev[1] || centers[i][2] != j.sc_prev[2]))
      ++j.snap_moves;
    for (int a = 0; a < 3; ++a) j.sc_prev[a] = centers[i][a];
    const int x0 = static_cast<int>(t.rect[0] * k), y0 = static_cast<int>(t.rect[1] * k);
    const int x1 = static_cast<int>((t.rect[0] + t.rect[2]) * k), y1 = static_cast<int>((t.rect[1] + t.rect[3]) * k);
    double sx = 0, sy = 0;
    uint32_t cnt = 0;
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x)
        if (ch[static_cast<size_t>(y) * size + x] < 1.0f) sx += x, sy += y, ++cnt;
    j.count_min = (std::min)(j.count_min, cnt);
    j.count_max = (std::max)(j.count_max, cnt);
    const core::reproject::Camera cam = core::reproject::make(t.view, t.proj, t.rect[0], t.rect[1], t.rect[2], t.rect[3]);
    double ox = 0, oy = 0, oz = 0, orhw = 0;
    if (!cnt || !t.camera || !cam.ok || !core::reproject::to_screen(cam, p, &ox, &oy, &oz, &orhw)) {
      ++j.empty;
      j.have_prev = false;
      continue;
    }
    const double rel[2] = {sx / cnt - ox * k, sy / cnt - oy * k};
    if (j.have_prev) {
      const double d = std::hypot(rel[0] - j.rel_prev[0], rel[1] - j.rel_prev[1]);
      j.sum_d += d;
      j.max_d = (std::max)(j.max_d, d);
      j.jumps += d >= 1.0;
    }
    j.rel_prev[0] = rel[0], j.rel_prev[1] = rel[1];
    j.have_prev = true;
  }
  if (--g_jitter_left) return;
  for (const auto& e : g_jitter) {
    const JitterTrack& j = e.second;
    const uint32_t steps = j.passes > j.empty + 1 ? j.passes - j.empty - 1 : 0;
    CORE_LOG("sun_jitter: \"%s\" passes %u moved %.1f units, snap moves %u, caster texels %u..%u, empty %u, centroid "
             "step mean %.3f max %.3f texels, jumps >= 1 texel %u", j.name, j.passes, j.pos_move, j.snap_moves,
             j.count_min == 0xffffffffu ? 0 : j.count_min, j.count_max, j.empty, steps ? j.sum_d / steps : 0.0, j.max_d,
             j.jumps);
  }
  CORE_LOG("sun_jitter: done, %zu characters", g_jitter.size());
}

// The engine's own model shadow (d3d.ren 0x1002e2f0, effects.md "Model shadows") projects onto the world through a
// renderer global that is null in our private scenes: props with its switch on (braziers) crashed at
// d3d.ren+2e787 (run f55_view1). Its count (MaxModelShadows) is copied from the console before each scene
// (0x10005ec0), so it cannot be lowered for a pass. Instead the model draw's call of it (d3d.ren+2a182:
// `mov eax,[esi+0x66c]; test al,2; je +7; mov ecx,esi; call 0x1002e2f0`) has its je turned into jmp while our
// passes draw; every bytes checked before each write.
constexpr size_t kModelShadowCallRva = 0x2a182;
constexpr uint8_t kModelShadowCall[] = {0x8b, 0x86, 0x6c, 0x06, 0x00, 0x00, 0xa8, 0x02, 0x74, 0x07, 0x8b, 0xce, 0xe8};
uint32_t g_model_shadow_skips = 0, g_model_shadow_refused = 0;
bool model_shadow_call(bool skip) {
  const HMODULE m = GetModuleHandleA("d3d.ren");
  if (!m) return false;
  uint8_t* at = reinterpret_cast<uint8_t*>(m) + kModelShadowCallRva;
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(at, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  uint8_t want[sizeof kModelShadowCall];
  std::memcpy(want, kModelShadowCall, sizeof want);
  want[8] = skip ? 0x74 : 0xeb;  // the byte expected now
  if (std::memcmp(at, want, sizeof want) != 0) {
    if (!g_model_shadow_refused++)
      CORE_LOG("sun_objects: engine model shadow call bytes differ at d3d.ren+%zx: not skipped", kModelShadowCallRva);
    return false;
  }
  // The page stays writable (F5.5ib2: two protection changes per call were 0.08 ms per frame); asked every time, as a
  // renderer loaded again has a fresh page.
  DWORD old = 0;
  if (mbi.Protect != PAGE_EXECUTE_READWRITE && !VirtualProtect(at + 8, 1, PAGE_EXECUTE_READWRITE, &old)) return false;
  at[8] = skip ? 0xeb : 0x74;
  FlushInstructionCache(GetCurrentProcess(), at + 8, 1);
  return true;
}
struct NoModelShadows {
  bool on = model_shadow_call(true);
  NoModelShadows() { g_model_shadow_skips += on; }
  ~NoModelShadows() { if (on) model_shadow_call(false); }
};

// Static prop layer (F5.5, D203-D205): props (models that are not characters, visible bit set) around the player
// drawn by the engine's RenderObjects from a far sun camera into two cached orthographic cascades (our layer
// rebuilds each vertex in world space). A cascade is redrawn only when core/sun_rule.h static_redraw says so; at
// most one per pass.
bool g_props_on = true;
// Cascade 2 (F5.6e, D282): the far hills; world only unless [Debug] PropHillsProps (the engine camera that draws
// props sits 4000 along the sun and 12000 drew nothing, f55_va_all). Off with [Render] FarShadows=0.
float g_static_half[ddraw11::kStaticCascades] = {1024.0f, 4096.0f, 16384.0f};
bool g_hills_props = false;
bool g_static_redrawn[ddraw11::kStaticCascades] = {};  // this pass (the far characters must be drawn in again)
float g_static_dist = 4000.0f;    // engine camera distance along the sun (12000 drew nothing in BOOTCAMP: f55_va_all)
float g_static_depth = 6000.0f;   // depth half range of the orthographic layer
float g_static_margin = 600.0f;   // props whose origin lies this far outside the square still cast into it
float g_static_rise = 1500.0f;    // props up to this far toward the light from the center stay in the engine frustum
bool g_prop_receive = true;       // [Debug] PropReceive: props are shaded by the map too
core::sun_rule::StaticState g_static[ddraw11::kStaticCascades];
struct StaticCount {
  uint32_t draws_by[5];  // Redraw reasons (first, moved, light, props) index 1..4
  uint32_t props, refused;
  double ms, ms_max;
};
StaticCount g_static_n[ddraw11::kStaticCascades] = {};
bool g_static_image_saved = false;

// Props over the square of half width `half` (+ margin) around c across the light (r, u); their hash.
uint32_t static_props(const uint8_t* om, const float c[3], V3 r, V3 u, float half, std::vector<uint8_t*>* out) {
  uint32_t h = 0;
  const float reach = half + g_static_margin;
  Regions mem;
  for_each(om, 1, [&](uint8_t* o) {
    const uint8_t* md = rd<const uint8_t*>(o, kModelData);
    if (!mem.ok(md, kMdAnims + 4)) return;
    if (core::sun_rule::is_character(rd<uint32_t>(md, kMdNodes), rd<uint32_t>(md, kMdAnims))) return;
    const uint32_t vis = rd<uint32_t>(o, kFlags) & 1;
    const float d[3] = {rd<float>(o, kPos) - c[0], rd<float>(o, kPos + 4) - c[1], rd<float>(o, kPos + 8) - c[2]};
    const float a = d[0] * r.x + d[1] * r.y + d[2] * r.z, b = d[0] * u.x + d[1] * u.y + d[2] * u.z;
    if (std::fabs(a) > reach || std::fabs(b) > reach) return;
    h = core::sun_rule::set_hash_add(h, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(o)) | vis);
    if (vis && out) out->push_back(o);
  });
  return h;
}

// [Debug] StaticListLog=N (F5.5d): props entering / leaving a cascade's list at each redraw, with their origin across
// the light (a, b) from the new center and their distance from the camera; N lines at most.
int g_list_log = 0;
// Redraw cross-fade (F5.5e, D295; ddraw11.h set_static_fade): [Debug] StaticFade=0 switches at once (A/B).
// [Debug] StaticForce=pass:cascade:shift (meter): once, at that pass, the cascade is redrawn around a center `shift`
// units across the light from the camera (a still camera sees a re-centre as a walk would make it, without motion).
bool g_static_fade = true;
uint32_t g_force_pass = 0;
int g_force_c = -1;
float g_force_shift = 0;
void log_list_change(int c, const std::vector<const void*>& old_list, const std::vector<const void*>& new_list,
                     const float sc[3], V3 r, V3 u) {
  const render_attach::Camera pc = render_attach::last_camera();
  auto one = [&](const void* obj, const char* what) {
    if (g_list_log <= 0) return;
    --g_list_log;
    const uint8_t* o = static_cast<const uint8_t*>(obj);
    const float p[3] = {rd<float>(o, kPos), rd<float>(o, kPos + 4), rd<float>(o, kPos + 8)};
    const float d[3] = {p[0] - sc[0], p[1] - sc[1], p[2] - sc[2]};
    const float e[3] = {p[0] - pc.pos[0], p[1] - pc.pos[1], p[2] - pc.pos[2]};
    const uint8_t* md = rd<const uint8_t*>(o, kModelData);
    const char* nm = readable(md, 8) ? rd<const char*>(md, 4) : nullptr;
    CORE_LOG("static_list: cascade %d %s %p a %.0f b %.0f cam dist %.0f %s", c, what, obj,
             d[0] * r.x + d[1] * r.y + d[2] * r.z, d[0] * u.x + d[1] * u.y + d[2] * u.z,
             std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]),
             nm && readable(nm, 1) ? std::string(nm, strnlen(nm, 60)).c_str() : "?");
  };
  for (const void* o : new_list)
    if (!std::binary_search(old_list.begin(), old_list.end(), o)) one(o, "in ");
  for (const void* o : old_list)
    if (!std::binary_search(new_list.begin(), new_list.end(), o)) one(o, "out");
}

const char* redraw_name(core::sun_rule::Redraw w) {
  using R = core::sun_rule::Redraw;
  return w == R::first ? "first" : w == R::moved ? "moved" : w == R::light ? "light" : w == R::props ? "props" : "none";
}

void static_image() {
  for (int c = 0; c < ddraw11::kStaticCascades; ++c) {
    std::vector<float> pr, wo;
    if (!ddraw11::read_static_depths(c, &pr, &wo)) continue;
    const int n = ddraw11::kStaticSize, step = 2;  // half size image
    std::vector<uint32_t> px(static_cast<size_t>(n / step) * (n / step));
    uint32_t texels = 0;
    for (int y = 0; y < n; y += step)
      for (int x = 0; x < n; x += step) {
        const float p = pr[static_cast<size_t>(y) * n + x], w = wo[static_cast<size_t>(y) * n + x];
        uint32_t v;
        if (p < 1.0f) {  // any prop texel: green, brighter when nearer the light than the world
          const bool above = w >= 1.0f || p < w;
          const uint32_t g = above ? 255 : 110;
          const uint32_t rb = above ? 0 : static_cast<uint32_t>((1.0f - p) * 120.0f) % 120;
          v = (g << 8) | (rb << 16);
          ++texels;
        } else {
          const uint32_t g = w < 1.0f ? static_cast<uint32_t>(40 + (1.0f - w) * 200.0f) : 0;
          v = (g > 255 ? 255 : g) * 0x010101u;
        }
        px[static_cast<size_t>(y / step) * (n / step) + x / step] = v | 0xff000000u;
      }
    for (const StaticMark& mk : g_static_marks[c])
      for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
          const int xx = static_cast<int>(mk.x) / step + dx, yy = static_cast<int>(mk.y) / step + dy;
          if (xx >= 0 && yy >= 0 && xx < n / step && yy < n / step)
            px[static_cast<size_t>(yy) * (n / step) + xx] = mk.tree ? 0xffff0000u : 0xff3060ffu;
        }
    char name[32];
    std::snprintf(name, sizeof name, "static_props%d.bmp", c);
    const bool ok = shot::save_bmp(name, px, n / step, n / step);
    CORE_LOG("static_layer: image cascade %d %s, prop texels (half size) %u", c, ok ? name : "FAILED", texels);
  }
}

void static_update(const uint8_t* om) {
  if (!g_props_on || !g_shadow.on) return;
  const uint8_t* rs = reinterpret_cast<const uint8_t*>(kRenderStruct);
  V3 f = norm({rd<float>(rs, kSunDir), rd<float>(rs, kSunDir + 4), rd<float>(rs, kSunDir + 8)});
  const V3 up = std::fabs(f.y) > 0.99f ? V3{0, 0, 1} : V3{0, 1, 0};
  const V3 r = norm(cross(up, f));
  const V3 u = cross(f, r);
  const float rr[3] = {r.x, r.y, r.z}, uu[3] = {u.x, u.y, u.z}, ff[3] = {f.x, f.y, f.z};
  const render_attach::Camera pc = render_attach::last_camera();
  const ddraw11::StaticStats ss = ddraw11::static_stats();
  for (bool& b : g_static_redrawn) b = false;
  for (int c = 0; c < ddraw11::kStaticCascades; ++c) {
    core::sun_rule::StaticState& st = g_static[c];
    if (!ss.valid[c]) st.valid = false, g_static_objs[c].clear();  // dropped by our layer (new world, new device)
    if (c == 2 && !g_far_on) break;  // hills cascade: part of the far shadows (D283)
    const float half = g_static_half[c];
    const bool with_props = c < 2 || g_hills_props;
    const float depth = (std::max)(g_static_depth, half);  // the hills cascade reaches far along the light too
    // The prop set is checked every 30 passes (props appear or hide rarely); between checks its hash is assumed.
    const bool check_set = with_props && st.valid && (g_passes + static_cast<uint32_t>(c) * 15) % 30 == 0;
    const uint32_t old_hash = check_set ? static_props(om, st.center, r, u, half, nullptr) : st.set_hash;
    const bool forced = g_force_c == c && st.valid && g_passes >= g_force_pass;
    if (forced) g_force_c = -1;
    const core::sun_rule::Redraw why =
        forced ? core::sun_rule::Redraw::moved : core::sun_rule::static_redraw(st, pc.pos, ff, old_hash, half);
    if (why == core::sun_rule::Redraw::none) continue;
    // Redraw this cascade around the player, centered on its texel grid.
    const float texel = 2.0f * half / ddraw11::kStaticSize;
    float sc[3];
    const float at_pos[3] = {pc.pos[0] + (forced ? g_force_shift * r.x : 0.0f), pc.pos[1],
                             pc.pos[2] + (forced ? g_force_shift * r.z : 0.0f)};
    core::sun_rule::snap_center(at_pos, rr, uu, texel, sc);
    if (forced) CORE_LOG("static_layer: cascade %d forced redraw at pass %u, center %.0f across the light", c, g_passes, g_force_shift);
    const uint32_t fades0 = ddraw11::static_stats().fades;
    std::vector<uint8_t*> list;
    const uint32_t hash = with_props ? static_props(om, sc, r, u, half, &list) : 0;
    float m[16];
    core::sun_rule::ortho_light(sc, rr, uu, ff, half, depth, m);
    const float pos[3] = {sc[0] - f.x * g_static_dist, sc[1] - f.y * g_static_dist, sc[2] - f.z * g_static_dist};
    float q[4];
    basis_quat(r, u, f, q);
    // The engine frustum must hold the whole square down to the nearest prop (depth half range nearer).
    const float fov = 2.0f * std::atan(1.15f * half / (std::max)(g_static_dist - g_static_rise, 100.0f));
    const double t0 = now_ms();
    const float rect[4] = {0, 0, static_cast<float>(kLogical), static_cast<float>(kLogical)};
    int refused = 0;
    if (ddraw11::begin_static_layer(c, m, 2.0f * depth, kLogical, rect)) {
      std::vector<std::pair<uint8_t*, std::pair<float, float>>> saved;
      if (!full_detail::active())
        for (uint8_t* o : list) {
          uint8_t* md = rd<uint8_t*>(o, kModelData);
          if (!readable(md, kMdFarSq + 4)) continue;
          bool dup = false;
          for (const auto& e : saved) dup = dup || e.first == md;
          if (dup) continue;
          saved.push_back({md, {rd<float>(md, kMdFadeSq), rd<float>(md, kMdFarSq)}});
          std::memcpy(md + kMdFadeSq, &kNoCut, 4);
          std::memcpy(md + kMdFarSq, &kNoCut, 4);
        }
      render_attach::set_private_scenes(true);
      const NoModelShadows no_model_shadows;
      reinterpret_cast<SetPosRotFn>(kSetPosRot)(g_cam, pos, q);
      reinterpret_cast<SetCameraRectFn>(kSetCameraRect)(g_cam, 0, 0, 0, kLogical, kLogical);
      reinterpret_cast<SetCameraFovFn>(kSetCameraFov)(g_cam, fov, fov);
      if (g_debug && why == core::sun_rule::Redraw::first) {
        // Per-object census (debug, first draw of each cascade): one call per prop, draws counted by model and flags.
        std::map<std::string, std::pair<int, int>> by;  // "flags name" -> objects, objects that made draws
        std::map<std::string, std::string> st_by;          // draws: blend / Z write off / alpha test of the last one
        for (uint8_t* o : list) {
          const ddraw11::StaticStats a0 = ddraw11::static_stats();
          const uint64_t d0 = a0.draws;
          refused += render_objects(g_cam, &o, 1) != 0;
          const ddraw11::StaticStats a1 = ddraw11::static_stats();
          const bool drew = a1.draws > d0;
          const uint8_t* md = rd<const uint8_t*>(o, kModelData);
          const char* nm = readable(md, 8) ? rd<const char*>(md, 4) : nullptr;
          char key[128];
          std::snprintf(key, sizeof key, "%08x %s", rd<uint32_t>(o, kFlags), nm && readable(nm, 1) ? nm : "?");
          auto& e = by[key];
          ++e.first;
          e.second += drew;
          char sk[64];
          std::snprintf(sk, sizeof sk, " [d%llu b%llu zw0 %llu at%llu]", static_cast<unsigned long long>(a1.draws - a0.draws),
                        static_cast<unsigned long long>(a1.d_blend - a0.d_blend),
                        static_cast<unsigned long long>(a1.d_zwrite_off - a0.d_zwrite_off),
                        static_cast<unsigned long long>(a1.d_atest - a0.d_atest));
          st_by[key] = sk;
        }
        std::string line;
        for (const auto& e : by)
          line += e.first + " " + std::to_string(e.second.second) + "/" + std::to_string(e.second.first) + st_by[e.first] + "; ";
        CORE_LOG("static_layer: cascade %d census (flags model drawn/listed): %s", c, line.c_str());
      } else if (!list.empty()) {
        refused = render_objects(g_cam, list.data(), static_cast<int>(list.size())) != 0;
      }
      render_attach::set_private_scenes(false);
      for (const auto& e : saved) {
        std::memcpy(e.first + kMdFadeSq, &e.second.first, 4);
        std::memcpy(e.first + kMdFarSq, &e.second.second, 4);
      }
      ddraw11::end_static_layer();
      st.valid = true;
      std::memcpy(st.center, sc, sizeof sc);
      std::memcpy(st.light, ff, sizeof ff);
      st.set_hash = hash;
      std::vector<const void*> next(list.begin(), list.end());
      std::sort(next.begin(), next.end());
      if (g_list_log > 0) log_list_change(c, g_static_objs[c], next, sc, r, u);
      g_static_objs[c].swap(next);
      g_static_redrawn[c] = true;
      const ddraw11::StaticStats fs = ddraw11::static_stats();
      if (fs.fades != fades0) CORE_LOG("static_layer: cascade %d fades from its old copy (2 s)", c);
    }
    const double ms = now_ms() - t0;
    StaticCount& n = g_static_n[c];
    ++n.draws_by[static_cast<int>(why)];
    n.props = static_cast<uint32_t>(list.size());
    n.refused += refused;
    n.ms = ms;
    n.ms_max = (std::max)(n.ms_max, ms);
    if (g_debug) {
      g_static_marks[c].clear();
      for (uint8_t* o : list) {
        const float p3[3] = {rd<float>(o, kPos), rd<float>(o, kPos + 4), rd<float>(o, kPos + 8)};
        const float cx = p3[0] * m[0] + p3[1] * m[4] + p3[2] * m[8] + m[12];
        const float cy = p3[0] * m[1] + p3[1] * m[5] + p3[2] * m[9] + m[13];
        const uint8_t* md = rd<const uint8_t*>(o, kModelData);
        const char* nm = readable(md, 8) ? rd<const char*>(md, 4) : nullptr;
        const bool tree = nm && readable(nm, 1) && std::strstr(nm, "Tree");
        g_static_marks[c].push_back({(cx * 0.5f + 0.5f) * ddraw11::kStaticSize, (-cy * 0.5f + 0.5f) * ddraw11::kStaticSize, tree});
      }
    }
    if (g_debug && why == core::sun_rule::Redraw::first) {
      std::map<std::string, int> names;
      for (uint8_t* o : list) {
        const uint8_t* md = rd<const uint8_t*>(o, kModelData);
        const char* nm = readable(md, 8) ? rd<const char*>(md, 4) : nullptr;
        ++names[nm && readable(nm, 1) ? std::string(nm, strnlen(nm, 80)) : std::string("?")];
      }
      std::string line;
      for (const auto& e : names) line += e.first + " x" + std::to_string(e.second) + "; ";
      CORE_LOG("static_layer: cascade %d props: %s", c, line.c_str());
    }
    const ddraw11::StaticStats s1 = ddraw11::static_stats();
    CORE_LOG("static_layer: cascade %d drawn (%s) half %.0f center %.0f %.0f %.0f props %zu refused %d %.2f ms; totals "
             "passes %llu draws %llu verts %llu clears ignored %llu; vertices inside %llu out across %llu out in depth "
             "%llu not rebuilt %llu; last %.0f %.0f %.0f -> %.3f %.3f %.3f",
             c, redraw_name(why), half, sc[0], sc[1], sc[2], list.size(), refused, ms,
             static_cast<unsigned long long>(s1.passes), static_cast<unsigned long long>(s1.draws),
             static_cast<unsigned long long>(s1.vertices), static_cast<unsigned long long>(s1.clears_ignored),
             static_cast<unsigned long long>(s1.v_inside), static_cast<unsigned long long>(s1.v_out_xy),
             static_cast<unsigned long long>(s1.v_out_z), static_cast<unsigned long long>(s1.v_bad), s1.sample_world[0],
             s1.sample_world[1], s1.sample_world[2], s1.sample_clip[0], s1.sample_clip[1], s1.sample_clip[2]);
    if (g_debug)
      CORE_LOG("static_layer: draw states so far: blend %llu, Z write off %llu, Z off %llu, alpha test %llu of %llu",
               static_cast<unsigned long long>(s1.d_blend), static_cast<unsigned long long>(s1.d_zwrite_off),
               static_cast<unsigned long long>(s1.d_z_off), static_cast<unsigned long long>(s1.d_atest),
               static_cast<unsigned long long>(s1.draws));
    if (g_debug)
      CORE_LOG("static_layer: cascade %d check: z err %.6f; first draws lowest y (verts): %.0f (%u) %.0f (%u) %.0f (%u) "
               "%.0f (%u) %.0f (%u) %.0f (%u) %.0f (%u) %.0f (%u)", c, s1.z_err, s1.draw_min_y[0], s1.draw_verts[0],
               s1.draw_min_y[1], s1.draw_verts[1], s1.draw_min_y[2], s1.draw_verts[2], s1.draw_min_y[3],
               s1.draw_verts[3], s1.draw_min_y[4], s1.draw_verts[4], s1.draw_min_y[5], s1.draw_verts[5],
               s1.draw_min_y[6], s1.draw_verts[6], s1.draw_min_y[7], s1.draw_verts[7]);
    if (ms >= 40.0) CORE_LOG("static_layer: slow redraw cascade %d: %.1f ms", c, ms);
    if (g_debug && !g_static_image_saved && ddraw11::static_stats().valid[ddraw11::kStaticCascades - 1]) {
      g_static_image_saved = true;
      static_image();
    }
    break;  // one cascade per pass
  }
}

// Far characters (F5.6e, D280, D281): far_chars = (squared distance, object) of every visible character without a
// tile. A build draws them into the back combined layer a share per pass (about 1 / g_far_every of the characters,
// whole groups), then swaps it to the front; a cascade whose props were just redrawn gets its far characters in the
// front at once and the build in progress starts again.
size_t g_job_i = 0;
uint32_t g_job_chars = 0, g_job_quota = 1;
std::vector<const void*> g_build_drawn;
double g_build_ms = 0;
uint32_t g_build_passes = 0, g_builds = 0, g_build_restarts = 0;

struct FarBasis {
  V3 f, r, u;
  float q[4];
};
FarBasis far_basis() {
  FarBasis k;
  const uint8_t* rs = reinterpret_cast<const uint8_t*>(kRenderStruct);
  k.f = norm({rd<float>(rs, kSunDir), rd<float>(rs, kSunDir + 4), rd<float>(rs, kSunDir + 8)});
  const V3 up = std::fabs(k.f.y) > 0.99f ? V3{0, 0, 1} : V3{0, 1, 0};
  k.r = norm(cross(up, k.f));
  k.u = cross(k.f, k.r);
  basis_quat(k.r, k.u, k.f, k.q);
  return k;
}

// Groups of one cascade: the first character left and every other one within g_far_group of it across the light, at
// most g_far_group_max (so a build can be shared out evenly).
std::vector<std::vector<uint8_t*>> far_groups(const std::vector<uint8_t*>& chars, const FarBasis& k) {
  std::vector<std::vector<uint8_t*>> out;
  std::vector<uint8_t*> left = chars;
  while (!left.empty()) {
    const V3 p0 = {rd<float>(left[0], kPos), rd<float>(left[0], kPos + 4), rd<float>(left[0], kPos + 8)};
    std::vector<uint8_t*> grp, rest;
    for (uint8_t* o : left) {
      const V3 d = {rd<float>(o, kPos) - p0.x, rd<float>(o, kPos + 4) - p0.y, rd<float>(o, kPos + 8) - p0.z};
      const float da = d.x * k.r.x + d.y * k.r.y + d.z * k.r.z, db = d.x * k.u.x + d.y * k.u.y + d.z * k.u.z;
      if (grp.size() >= g_far_group_max || std::fabs(da) > g_far_group || std::fabs(db) > g_far_group)
        rest.push_back(o);
      else
        grp.push_back(o);
    }
    left.swap(rest);
    out.push_back(std::move(grp));
  }
  return out;
}

// One group by one engine camera over its square (center across the light, mean along it, g_tile_dist up the sun).
int far_draw_group(const std::vector<uint8_t*>& grp, const FarBasis& k) {
  if (grp.empty()) return 0;
  const V3 p0 = {rd<float>(grp[0], kPos), rd<float>(grp[0], kPos + 4), rd<float>(grp[0], kPos + 8)};
  float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f}, mf = 0;
  for (uint8_t* o : grp) {
    const V3 d = {rd<float>(o, kPos) - p0.x, rd<float>(o, kPos + 4) - p0.y, rd<float>(o, kPos + 8) - p0.z};
    const float da = d.x * k.r.x + d.y * k.r.y + d.z * k.r.z, db = d.x * k.u.x + d.y * k.u.y + d.z * k.u.z;
    lo[0] = (std::min)(lo[0], da), hi[0] = (std::max)(hi[0], da);
    lo[1] = (std::min)(lo[1], db), hi[1] = (std::max)(hi[1], db);
    mf += (d.x * k.f.x + d.y * k.f.y + d.z * k.f.z) / static_cast<float>(grp.size());
  }
  const float ma = (lo[0] + hi[0]) * 0.5f, mb = (lo[1] + hi[1]) * 0.5f;
  const V3 ctr = {p0.x + k.r.x * ma + k.u.x * mb + k.f.x * mf, p0.y + k.r.y * ma + k.u.y * mb + k.f.y * mf,
                  p0.z + k.r.z * ma + k.u.z * mb + k.f.z * mf};
  const float half = (std::max)(hi[0] - lo[0], hi[1] - lo[1]) * 0.5f + g_far_half;
  const float fov = 2.0f * std::atan((grp.size() == 1 ? 1.0f : 1.15f) * half / g_tile_dist);
  reinterpret_cast<SetCameraFovFn>(kSetCameraFov)(g_cam, fov, fov);
  const float pos[3] = {ctr.x - k.f.x * g_tile_dist, ctr.y - k.f.y * g_tile_dist, ctr.z - k.f.z * g_tile_dist};
  reinterpret_cast<SetPosRotFn>(kSetPosRot)(g_cam, pos, k.q);
  ++g_far_n.calls;
  uint8_t** list = const_cast<uint8_t**>(grp.data());
  if (g_debug && g_builds < 3) {
    // Census (debug, first builds): one call per character, draws and vertices each, with the group's camera.
    int refused = 0;
    for (uint8_t* o : grp) {
      const ddraw11::StaticStats a0 = ddraw11::static_stats();
      refused += render_objects(g_cam, &o, 1) != 0;
      const ddraw11::StaticStats a1 = ddraw11::static_stats();
      const uint8_t* md = rd<const uint8_t*>(o, kModelData);
      const char* nm = readable(md, 8) ? rd<const char*>(md, 4) : nullptr;
      CORE_LOG("far_shadows: census build %u: %s at %.0f %.0f %.0f flags %08x group %zu half %.0f: draws %llu verts %llu "
               "inside %llu out across %llu out in depth %llu", g_builds, nm && readable(nm, 1) ? nm : "?",
               rd<float>(o, kPos), rd<float>(o, kPos + 4), rd<float>(o, kPos + 8), rd<uint32_t>(o, kFlags), grp.size(),
               half, static_cast<unsigned long long>(a1.draws - a0.draws),
               static_cast<unsigned long long>(a1.vertices - a0.vertices),
               static_cast<unsigned long long>(a1.v_inside - a0.v_inside),
               static_cast<unsigned long long>(a1.v_out_xy - a0.v_out_xy),
               static_cast<unsigned long long>(a1.v_out_z - a0.v_out_z));
    }
    return refused != 0;
  }
  return render_objects(g_cam, list, static_cast<int>(grp.size())) != 0;
}

// Groups into cascade c of the combined layer (mode: ddraw11::FarMode); engine state as in the tile pass.
void far_draw(int c, int mode, const std::vector<std::vector<uint8_t*>>& groups, const FarBasis& k,
              std::vector<const void*>* drawn) {
  const float rect[4] = {0, 0, static_cast<float>(kLogical), static_cast<float>(kLogical)};
  if (!ddraw11::begin_far_layer(c, rect, mode)) return;
  bool any = false;
  for (const auto& g : groups) any = any || !g.empty();
  if (any) {
    std::vector<std::pair<uint8_t*, std::pair<float, float>>> saved;
    if (!full_detail::active())
      for (const auto& g : groups)
        for (uint8_t* o : g) {
          uint8_t* md = rd<uint8_t*>(o, kModelData);
          if (!readable(md, kMdFarSq + 4)) continue;
          bool dup = false;
          for (const auto& e : saved) dup = dup || e.first == md;
          if (dup) continue;
          saved.push_back({md, {rd<float>(md, kMdFadeSq), rd<float>(md, kMdFarSq)}});
          std::memcpy(md + kMdFadeSq, &kNoCut, 4);
          std::memcpy(md + kMdFarSq, &kNoCut, 4);
        }
    render_attach::set_private_scenes(true);
    {
      const NoModelShadows no_model_shadows;
      full_detail::set_stock_lod(g_far_lod);
      reinterpret_cast<SetCameraRectFn>(kSetCameraRect)(g_cam, 0, 0, 0, kLogical, kLogical);
      for (const auto& g : groups) {
        g_far_n.refused += far_draw_group(g, k);
        for (uint8_t* o : g) drawn->push_back(o);
      }
      full_detail::set_stock_lod(false);
    }
    render_attach::set_private_scenes(false);
    for (const auto& e : saved) {
      std::memcpy(e.first + kMdFadeSq, &e.second.first, 4);
      std::memcpy(e.first + kMdFarSq, &e.second.second, 4);
    }
  }
  ddraw11::end_far_layer();
}

// Debug check (F5.6e): every far character drawn leaves texels nearer the light than the props alone around its
// origin in each cascade it belongs to (window of g_far_half + 64 units).
void far_check(const FarBasis& k, int usable) {
  uint32_t ok = 0, bad = 0;
  std::string worst;
  for (int c = 0; c < usable; ++c) {
    std::vector<float> comb, po;
    if (!ddraw11::read_static_depths(c, &comb, nullptr, &po)) continue;
    const int n = ddraw11::kStaticSize;
    const float half = g_static_half[c], texel = 2.0f * half / n;
    for (const void* ov : g_far_objs) {
      const uint8_t* o = static_cast<const uint8_t*>(ov);
      float aa[ddraw11::kStaticCascades], bb[ddraw11::kStaticCascades];
      for (int j = 0; j < usable; ++j) {
        const float* mj = g_static[j].center;
        const float dj[3] = {rd<float>(o, kPos) - mj[0], rd<float>(o, kPos + 4) - mj[1], rd<float>(o, kPos + 8) - mj[2]};
        aa[j] = dj[0] * k.r.x + dj[1] * k.r.y + dj[2] * k.r.z;
        bb[j] = dj[0] * k.u.x + dj[1] * k.u.y + dj[2] * k.u.z;
      }
      // Only the cascades it is drawn into (same rule as far_pass).
      if (!(core::sun_rule::far_cascades(aa, bb, g_static_half, usable, g_far_margin, ddraw11::kStaticSize) & (1u << c)))
        continue;
      const float a = aa[c], b = bb[c];
      if (std::fabs(a) > half || std::fabs(b) > half) continue;
      const int cx = static_cast<int>((a / half * 0.5f + 0.5f) * n), cy = static_cast<int>((-b / half * 0.5f + 0.5f) * n);
      const int w = static_cast<int>((g_far_half + 64.0f) / texel) + 1;
      uint32_t texels = 0;
      for (int y = (std::max)(0, cy - w); y <= (std::min)(n - 1, cy + w); ++y)
        for (int x = (std::max)(0, cx - w); x <= (std::min)(n - 1, cx + w); ++x) {
          const size_t i = static_cast<size_t>(y) * n + x;
          texels += comb[i] < po[i];
        }
      if (texels) {
        ++ok;
      } else {
        ++bad;
        if (worst.size() < 400) worst += " c" + std::to_string(c) + "@" + std::to_string(static_cast<int>(rd<float>(o, kPos))) + "," +
                                         std::to_string(static_cast<int>(rd<float>(o, kPos + 8)));
      }
    }
  }
  CORE_LOG("far_shadows: check: %u character-cascade pairs with texels, %u without%s", ok, bad, worst.c_str());
}

void far_pass(const std::vector<std::pair<float, uint8_t*>>& far_chars) {
  const ddraw11::StaticStats ss = ddraw11::static_stats();
  int usable = 0;
  while (usable < ddraw11::kStaticCascades && ss.valid[usable] && g_static[usable].valid) ++usable;
  if (!usable) return;
  const double t0 = now_ms();
  const uint64_t v0 = ddraw11::static_stats().vertices;
  const FarBasis k = far_basis();
  // Cascades of each character (core/sun_rule.h far_cascades).
  std::vector<uint8_t*> in_c[ddraw11::kStaticCascades];
  auto assign = [&]() {
    uint32_t outside = 0;
    float max_d = 0;
    g_far_unseen = g_far_nosun = 0;
    const uint32_t now = render_attach::scenes();
    for (const auto& e : far_chars) {
      if (g_far_seen && !g_seen_draw.empty()) {  // empty: no game-view notes (model light hook off)
        const auto it = g_seen_draw.find(e.second);
        if (it == g_seen_draw.end() || now - it->second.scene > g_far_seen) { ++g_far_unseen; continue; }
        if (!(it->second.vis > 0.0f)) { ++g_far_nosun; continue; }
      }
      const float p[3] = {rd<float>(e.second, kPos), rd<float>(e.second, kPos + 4), rd<float>(e.second, kPos + 8)};
      float a[ddraw11::kStaticCascades], b[ddraw11::kStaticCascades];
      for (int c = 0; c < usable; ++c) {
        const float* m = g_static[c].center;
        const float d[3] = {p[0] - m[0], p[1] - m[1], p[2] - m[2]};
        a[c] = d[0] * k.r.x + d[1] * k.r.y + d[2] * k.r.z;
        b[c] = d[0] * k.u.x + d[1] * k.u.y + d[2] * k.u.z;
      }
      const uint32_t mask = core::sun_rule::far_cascades(a, b, g_static_half, usable, g_far_margin, ddraw11::kStaticSize);
      if (!mask) { ++outside; continue; }
      max_d = (std::max)(max_d, std::sqrt(e.first));
      for (int c = 0; c < usable; ++c)
        if (mask & (1u << c)) in_c[c].push_back(e.second);
    }
    g_far_n.cand = static_cast<uint32_t>(far_chars.size());
    g_far_n.outside = outside;
    g_far_n.max_dist = max_d;
    for (int c = 0; c < ddraw11::kStaticCascades; ++c) g_far_n.per_c[c] = static_cast<uint32_t>(in_c[c].size());
  };
  bool assigned = false;
  // Props just redrawn: that cascade's far characters into the front at once; the build starts again.
  for (int c = 0; c < usable; ++c) {
    if (!g_static_redrawn[c]) continue;
    if (!assigned) assign(), assigned = true;
    std::vector<const void*> tmp;
    far_draw(c, ddraw11::kFarFront, far_groups(in_c[c], k), k, &tmp);
    if (!g_jobs.empty()) ++g_build_restarts;
    g_jobs.clear();
  }
  // A new build every g_far_every passes: every usable cascade gets a first job (props copied into the back, even
  // with no character).
  if (g_jobs.empty() && (g_builds == 0 || g_passes - g_build_start >= g_far_every)) {
    g_build_start = g_passes;
    if (!assigned) assign(), assigned = true;
    g_job_i = 0;
    g_job_chars = 0;
    g_build_drawn.clear();
    g_build_ms = 0;
    g_build_passes = 0;
    uint32_t total = 0;
    for (int c = 0; c < usable; ++c) {
      std::vector<std::vector<uint8_t*>> groups = far_groups(in_c[c], k);
      if (groups.empty()) groups.emplace_back();
      for (size_t i = 0; i < groups.size(); ++i) {
        total += static_cast<uint32_t>(groups[i].size());
        g_jobs.push_back({c, i == 0, std::move(groups[i])});
      }
    }
    // Shared over half the period: the swap comes well before the next build starts.
    const uint32_t spread = (std::max)(1u, g_far_every / 2);
    g_job_quota = (std::max)(1u, (total + spread - 1) / spread);
  }
  if (g_jobs.empty()) return;
  // This pass's share: whole jobs until the quota of characters is reached.
  uint32_t done = 0;
  while (g_job_i < g_jobs.size() && (done < g_job_quota || g_jobs[g_job_i].grp.empty())) {
    // Consecutive jobs of one cascade in one layer pass.
    const int c = g_jobs[g_job_i].c;
    const int mode = g_jobs[g_job_i].first ? ddraw11::kFarBackNew : ddraw11::kFarBackMore;
    std::vector<std::vector<uint8_t*>> groups;
    do {
      done += static_cast<uint32_t>(g_jobs[g_job_i].grp.size());
      groups.push_back(g_jobs[g_job_i].grp);
      ++g_job_i;
    } while (g_job_i < g_jobs.size() && g_jobs[g_job_i].c == c && !g_jobs[g_job_i].first && done < g_job_quota);
    far_draw(c, mode, groups, k, &g_build_drawn);
  }
  const double ms = now_ms() - t0;
  g_build_ms += ms;
  ++g_build_passes;
  if (g_job_i >= g_jobs.size()) {
    ddraw11::swap_far_layers();
    std::sort(g_build_drawn.begin(), g_build_drawn.end());
    g_build_drawn.erase(std::unique(g_build_drawn.begin(), g_build_drawn.end()), g_build_drawn.end());
    g_far_objs = g_build_drawn;
    g_far_n.drawn = static_cast<uint32_t>(g_far_objs.size());
    g_far_n.build_ms = g_build_ms;
    g_far_n.build_passes = g_build_passes;
    ++g_builds;
    g_jobs.clear();
    if (g_debug && !g_far_checked && g_builds >= 3) {
      g_far_checked = true;
      far_check(k, usable);
    }
  }
  g_far_n.verts = static_cast<uint32_t>(ddraw11::static_stats().vertices - v0);
  ++g_far_n.passes;
  g_far_n.ms = ms;
  g_far_n.ms_max = (std::max)(g_far_n.ms_max, ms);
  g_far_n.ms_sum += ms;
}

// Lamp tiles (F5.6j1b proof, F5.6j2a shadows; D492-D500): before each sun pass the characters of the pass list with a
// strong map lamp (the game view's light call named them, note_main_lamps; the 2 strongest each, D497) are drawn by
// the engine from a camera at each lamp (core/lamp_view) into the 16 tiles of the offscreen square, at most 16 pairs by
// share; [Render] LampShadows=1 keeps them as the lamp shadow map (ddraw11::keep_lamp_tiles), the sun pass right after
// clears the square and draws its own tiles. [Debug] LampView=1: the same pass (also with LampShadows=0, then not
// kept), "lamp_view:" lines and once (LampViewShot) tile 0's color and depth as shots\lamp_view.bmp.
bool g_lamp_view = false, g_lamp_shadows = false;
// GPU tiles (F5.6j2b2, D510-D513): [Debug] GpuTileCheck=1 compares our tile camera (lamp_view::matrices) and later our
// tile depth with the engine's own tile (the engine still draws); "gpu_tile:" lines.
bool g_tile_check = false;
bool g_gpu_sun = true;            // [Debug] GpuSunTiles=0: sun tiles by the engine (A/B); needs GpuTiles
uint32_t g_tile_alt = 0;          // [Debug] GpuTileAlt=N: N passes ours, N the engine's, in one run (same camera)
bool g_gpu_tiles = false;          // [Render] GpuTiles: our draw of characters with a game-view pose (D512)
uint32_t g_tile_check_every = 30;  // [Debug] GpuTileCheckEvery: passes between depth compares
struct TileCheck {
  uint32_t tiles = 0, logged = 0, far_differs = 0;
  double view_max = 0, proj_rel_max = 0;
  // Depth compares (engine tile vs ours, same pass camera): tiles, texels covered by both / only the engine / only
  // ours (and those not at an edge of the engine's coverage), view-depth difference where both (units).
  uint32_t cmp_passes = 0, cmp_tiles = 0;
  uint64_t both = 0, only_eng = 0, only_ours = 0, only_inner = 0, over1 = 0, over1_smooth = 0;
  double dz_smooth_max = 0;  // where the engine's 3x3 around spans < 1 unit (no silhouette or depth step)
  double dz_max = 0, dz_sum = 0;
} g_tc, g_tc_sun;  // lamp tiles, sun tiles
uint32_t g_sun_ours = 0, g_sun_engine = 0;  // sun tiles drawn by us / by the engine (F5.5ib1)
double g_top_max = 0;                       // sun tile compares: highest world y, ours - engine
float g_lv_min = 40.0f;
uint32_t g_lv_shot = 300;
bool g_lv_shot_done = false;
volatile LONG g_lamp_shadows_on = 1;  // key
struct LampOne {
  float pos[3], r, color[3], share;
};
constexpr int kLampsKept = 6;  // the engine gives up to 32; the 2 strongest no wall hides get a tile (D497)
struct LampSeen {
  LampOne l[kLampsKept];  // strongest first; share 0 = none
  uint32_t scene;
};
std::unordered_map<const void*, LampSeen> g_lamp_seen;
std::vector<LampOne> g_lamps_logged;  // LampView: distinct lamps already logged (world position, radius, color)
// [Debug] LampPick=1 (F5.6j2d): every LampPickEvery passes each character drawn lately with all the lamps the engine gave
// it (share, distance, a wall between, its cube, taken or why not) and the lamps nearest the camera; "lamp_pick:" lines.
bool g_lamp_pick = false;
uint32_t g_lamp_pick_every = 120, g_lamp_pick_n = 0;
struct LampAll {
  std::vector<LampOne> l;
  uint32_t scene, count;  // count: the engine's own, also 0
};
std::unordered_map<const void*, LampAll> g_lamp_all;
struct LampViewStats {
  uint32_t passes, none, no_aim, refused, empty, spilled, kept, tiles, gpu;
  double ms, ms_max;
  uint64_t draws, verts, tris;
} g_lv = {};

bool alt_engine() { return g_tile_alt && ((g_passes / g_tile_alt) & 1); }

void lamp_view_shot(const core::lamp_view::Aim& a, float tile_px) {
  std::vector<uint32_t> px;
  std::vector<float> z;
  int w = 0, h = 0, size = 0;
  if (!ddraw11::read_offscreen(&px, &w, &h) || !ddraw11::read_sun_depths(&z, nullptr, &size) || size != w) {
    CORE_LOG("lamp_view: shot FAILED (no offscreen image)");
    return;
  }
  const int t = static_cast<int>(tile_px);
  float zmin = 1.0f, zmax = 0.0f;
  int covered = 0, x0 = t, y0 = t, x1 = -1, y1 = -1;
  for (int y = 0; y < t; ++y)
    for (int x = 0; x < t; ++x) {
      const float d = z[static_cast<size_t>(y) * size + x];
      if (d >= 1.0f) continue;
      ++covered;
      zmin = (std::min)(zmin, d), zmax = (std::max)(zmax, d);
      x0 = (std::min)(x0, x), y0 = (std::min)(y0, y), x1 = (std::max)(x1, x), y1 = (std::max)(y1, y);
    }
  // Left: color as drawn; right: depth, near white .. far dark gray, empty black.
  std::vector<uint32_t> img(static_cast<size_t>(2 * t) * t);
  for (int y = 0; y < t; ++y)
    for (int x = 0; x < t; ++x) {
      img[static_cast<size_t>(y) * 2 * t + x] = px[static_cast<size_t>(y) * size + x] | 0xff000000u;
      const float d = z[static_cast<size_t>(y) * size + x];
      uint32_t g = 0;
      if (d < 1.0f) g = 255 - static_cast<uint32_t>(200.0f * (d - zmin) / (std::max)(zmax - zmin, 1e-6f));
      img[static_cast<size_t>(y) * 2 * t + t + x] = 0xff000000u | g << 16 | g << 8 | g;
    }
  const bool ok = shot::save_bmp("lamp_view.bmp", img, 2 * t, t);
  const bool edge = covered && (x0 == 0 || y0 == 0 || x1 == t - 1 || y1 == t - 1);
  CORE_LOG("lamp_view: shot %s %dx%d: caster texels %d (%.1f%% of the tile) box %d %d - %d %d%s, depth %.6f .. %.6f "
           "(distance %.0f fov %.1f deg)", ok ? "saved shots\\lamp_view.bmp" : "FAILED", 2 * t, t, covered,
           100.0 * covered / (t * t), x0, y0, x1, y1, edge ? " TOUCHES THE TILE BORDER" : "", zmin, zmax, a.dist,
           a.fov * 57.29578f);
}

// Map lights of the current world (D505): the .DAT's Light objects (LightColor x BrightScale is what the lightmap
// holds), read from WORLDS.REZ once per world.
std::string g_ml_world;
std::vector<core::world_lights::MapLight> g_map_lights;
uint32_t g_ml_found = 0, g_ml_missed = 0;
const std::vector<core::world_lights::MapLight>& map_lights() {
  const char* w = auto_load::world_name();
  if (!w || g_ml_world == w) return g_map_lights;
  g_ml_world = w;
  g_map_lights.clear();
  if (!*w) return g_map_lights;
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring dir = exe;
  const size_t sl = dir.find_last_of(L"\\/");
  dir.resize(sl == std::wstring::npos ? 0 : sl);
  const double t0 = now_ms();
  std::vector<uint8_t> dat;
  std::string err;
  const std::string path = std::string(w) + ".DAT";
  if (core::rez::read((dir + L"\\data\\WORLDS.REZ").c_str(), path.c_str(), &dat, &err))
    g_map_lights = core::world_lights::read(dat.data(), dat.size());
  CORE_LOG("lamp_view: map lights of %s: %zu (%s, %.1f ms)", path.c_str(), g_map_lights.size(),
           err.empty() ? "read" : err.c_str(), now_ms() - t0);
  return g_map_lights;
}
// The lightmap share color (0..1) of an engine lamp: its map light's color x BrightScale, else the engine color.
void lamp_share_color(const float pos[3], float r, const float engine[3], float out[3]) {
  const core::world_lights::MapLight* m = core::world_lights::find(map_lights(), pos, r, 2.0f);
  ++(m ? g_ml_found : g_ml_missed);
  for (int k = 0; k < 3; ++k) out[k] = (m ? m->color[k] * m->bright : engine[k]) / 255.0f;
}

// Is a lamp under a roof (F5.6j2e2, D586: only those get the stronger shadow)? Something of the world above it; the
// sky lamps and most street lamps have nothing. Kept per lamp until the walls change.
bool lamp_roofed(const float pos[3]) {
  struct Known {
    float pos[3];
    bool roofed;
  };
  static std::vector<Known> known;
  static unsigned known_walls = 0;
  const unsigned walls = ddraw11::world_walls();
  if (!walls) return false;
  if (walls != known_walls || known.size() > 1024) known.clear(), known_walls = walls;
  for (const Known& k : known)
    if (std::memcmp(k.pos, pos, sizeof k.pos) == 0) return k.roofed;
  const float from[3] = {pos[0], pos[1] - 4.0f, pos[2]}, to[3] = {pos[0], pos[1] + 2000.0f, pos[2]};
  const bool r = ddraw11::world_blocked(from, to);
  known.push_back({{pos[0], pos[1], pos[2]}, r});
  return r;
}

// Looks compared in one run (F5.6j2e2): [Debug] LampLooks = "frame:gain:floor:limit|..." (percent, percent, 0..255) at
// world frames of the automatic load.
ddraw11::LampShadowParams g_lsp;
struct LampLook {
  unsigned frame;
  int gain, floor, limit;
};
std::vector<LampLook> g_looks;
void read_looks(const std::string& s) {
  for (size_t at = 0; at < s.size();) {
    const size_t end = (std::min)(s.find('|', at), s.size());
    LampLook l = {};
    if (std::sscanf(s.substr(at, end - at).c_str(), "%u:%d:%d:%d", &l.frame, &l.gain, &l.floor, &l.limit) == 4) g_looks.push_back(l);
    at = end + 1;
  }
}
void step_looks() {
  while (!g_looks.empty() && auto_load::world_frames() >= g_looks.front().frame) {
    const LampLook l = g_looks.front();
    g_looks.erase(g_looks.begin());
    g_lsp.roof_gain = l.gain / 100.0f, g_lsp.roof_floor = l.floor / 100.0f, g_lv_min = static_cast<float>(l.limit);
    ddraw11::set_lamp_shadow_params(g_lsp);
    CORE_LOG("lamp_view: look at world frame %u: gain %d%%, floor %d%%, weakest lamp %d", auto_load::world_frames(), l.gain, l.floor, l.limit);
  }
}

// Lamp cubes (D503): props and the world in 6 faces around the kLampCubes map lamps nearest the camera (radius >= 150,
// in reach: camera within radius + LampCubeReach); a slice (two cubes) is redrawn at most once per pass, only when a
// wanted lamp has no cube. Props: non-character objects within the radius + 64, not a holder (within 40 units).
struct CubeSlot {
  bool used;
  core::world_lights::MapLight l;
  uint64_t mark;  // its props when drawn (core/lamp_view.h prop_mark)
  bool stale;     // they changed since: drawn again, or dropped when the lamp reaches no prop any more
};
CubeSlot g_cubes[ddraw11::kLampCubes] = {};
std::string g_cube_world;
float g_cube_reach = 1200.0f;
constexpr float kCubeKeep = 100.0f;
// Props each lamp reaches with no wall between (F5.6j2d), found when a lamp comes in range and again when the props around
// it change (F5.6j2c: rooms are empty from afar), one lamp per pass (up to ~100 rays): lamps
// rank by the nearest one. By distance - radius the big lamps in the sky took up to 5 of the 8 cubes inside houses.
bool in_cube(const core::world_lights::MapLight& l, const float p[3]);
struct LampReach {
  const core::world_lights::MapLight* l;
  std::vector<float> props;  // positions, 3 floats each
  core::lamp_view::ReachState st;
};
std::vector<LampReach> g_reach;
unsigned g_reach_walls = 0;
uint32_t g_reach_rays = 0, g_reach_open = 0, g_reach_again = 0, g_reach_woke = 0;
size_t g_want_max = 0;     // lamps that reach a prop, before the cube limit
uint32_t g_want_over = 0;  // passes with more of them than cubes
constexpr uint32_t kMarkEvery = 30;  // passes between looks for a prop taken, put down or moved
uint32_t g_mark_n = 0, g_mark_changes = 0;
double g_reach_ms = 0, g_reach_ms_max = 0;
std::vector<core::world_lights::MapLight> g_cube_bare;  // wanted lamps that had no prop in reach (this world)

// A new renderer context has none of the cubes drawn before. Alt+Tab ends the renderer and makes a new one with the same
// world, so the world check in cube_pass did not see it: the slots stayed taken and the indoor shadows were gone.
void forget_cubes() {
  int n = 0;
  for (CubeSlot& c : g_cubes) n += c.used, c = {};
  g_cube_bare.clear();
  ddraw11::drop_lamp_cubes();
  if (n) CORE_LOG("lamp_view: new renderer context: %d lamp cubes to draw again", n);
}

struct CubeStats {
  uint32_t slices, props_max, lamps_max;
  double ms, ms_max;
  uint64_t props, tris;
} g_cs = {};

bool same_light(const core::world_lights::MapLight& a, const core::world_lights::MapLight& b) {
  return a.radius == b.radius && a.pos[0] == b.pos[0] && a.pos[1] == b.pos[1] && a.pos[2] == b.pos[2];
}

int cube_of(const float pos[3], float r) {
  for (int c = 0; c < ddraw11::kLampCubes; ++c)
    if (g_cubes[c].used && std::fabs(g_cubes[c].l.radius - r) < 0.5f &&
        std::fabs(g_cubes[c].l.pos[0] - pos[0]) + std::fabs(g_cubes[c].l.pos[1] - pos[1]) +
                std::fabs(g_cubes[c].l.pos[2] - pos[2]) < 2.0f)
      return c;
  return -1;
}

// Does the lamp see any part of a prop (F5.6j2e1)? Its middle, above it and four points around; kept per prop until it
// moves. Props no point of which is seen stay out of the cube: near a prop the shader lets its shadow pass a wall that
// stands before it (LampShadowParams::near_prop), and the next room must not get any.
int g_prop_near = 96;  // [Debug] LampShadowNear
struct PropSeen {
  float at[3], lamp[3];
  bool seen;
};
std::unordered_map<const void*, std::vector<PropSeen>> g_prop_seen;
unsigned g_prop_seen_walls = 0;
uint32_t g_ps_tests = 0, g_ps_hidden = 0;
double g_ps_ms = 0;
bool lamp_blocked(const float lamp[3], const float at[3]);
bool prop_seen(const void* o, const float at[3], const float lamp[3]) {
  if (g_prop_near <= 0) return true;
  const unsigned walls = ddraw11::world_walls();
  if (walls != g_prop_seen_walls || g_prop_seen.size() > 4096) g_prop_seen.clear(), g_prop_seen_walls = walls;
  std::vector<PropSeen>& v = g_prop_seen[o];
  if (!v.empty() && std::memcmp(v[0].at, at, sizeof v[0].at) != 0) v.clear();
  for (const PropSeen& s : v)
    if (std::memcmp(s.lamp, lamp, sizeof s.lamp) == 0) return s.seen;
  const double t0 = now_ms();
  static const float kOff[6][3] = {{0, 0, 0}, {0, 24, 0}, {20, 12, 0}, {-20, 12, 0}, {0, 12, 20}, {0, 12, -20}};
  PropSeen s = {{at[0], at[1], at[2]}, {lamp[0], lamp[1], lamp[2]}, false};
  for (const auto& k : kOff) {
    const float p[3] = {at[0] + k[0], at[1] + k[1], at[2] + k[2]};
    if (!lamp_blocked(lamp, p)) {
      s.seen = true;
      break;
    }
  }
  if (v.size() > 64) v.clear();
  v.push_back(s);
  ++g_ps_tests, g_ps_hidden += !s.seen, g_ps_ms += now_ms() - t0;
  return s.seen;
}

// A wall between a lamp and a point: the ray stops 12 units before the lamp, which may sit in its bracket or wall.
bool lamp_blocked(const float lamp[3], const float at[3]) {
  const float v[3] = {lamp[0] - at[0], lamp[1] - at[1], lamp[2] - at[2]};
  const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), f = len > 24 ? (len - 12) / len : 0.5f;
  const float end[3] = {at[0] + v[0] * f, at[1] + v[1] * f, at[2] + v[2] * f};
  return ddraw11::world_blocked(at, end);
}

const LampReach* reach_of(const core::world_lights::MapLight& l) {
  for (const LampReach& r : g_reach)
    if (r.l == &l) return &r;
  return nullptr;
}

void find_reach(const uint8_t* om, const core::world_lights::MapLight& l) {
  const double t0 = now_ms();
  LampReach r = {&l, {}, {}};
  size_t had = 0;
  bool again = false;
  Regions mem;
  for_each(om, 1, [&](uint8_t* o) {
    const uint8_t* md = rd<const uint8_t*>(o, kModelData);
    if (!mem.ok(md, kMdAnims + 4) || !(rd<uint32_t>(o, kFlags) & 1)) return;
    if (core::sun_rule::is_character(rd<uint32_t>(md, kMdNodes), rd<uint32_t>(md, kMdAnims))) return;
    const float p[3] = {rd<float>(o, kPos), rd<float>(o, kPos + 4), rd<float>(o, kPos + 8)};
    const float d = std::sqrt((p[0] - l.pos[0]) * (p[0] - l.pos[0]) + (p[1] - l.pos[1]) * (p[1] - l.pos[1]) +
                              (p[2] - l.pos[2]) * (p[2] - l.pos[2]));
    if (in_cube(l, p)) r.st.mark += core::lamp_view::prop_mark(reinterpret_cast<uintptr_t>(o), p);
    if (d < 40.0f || d > l.radius) return;
    ++g_reach_rays;
    if (lamp_blocked(l.pos, p)) return;
    ++g_reach_open;
    r.props.insert(r.props.end(), p, p + 3);
  });
  const size_t got = r.props.size();
  for (LampReach& e : g_reach)
    if (e.l == &l) {
      had = e.props.size(), again = true;
      e = std::move(r);
      break;
    }
  if (!again) g_reach.push_back(std::move(r));
  if (again) ++g_reach_again;
  if (again && !had && got && ++g_reach_woke <= 40)
    CORE_LOG("lamp_view: the lamp at %.0f %.0f %.0f r %.0f had no prop, now reaches %zu", l.pos[0], l.pos[1], l.pos[2],
             l.radius, got / 3);
  const double ms = now_ms() - t0;
  g_reach_ms += ms, g_reach_ms_max = (std::max)(g_reach_ms_max, ms);
}

// Is o a prop that casts in the cube of l? p: its position. The rule of cube_pass and cube_marks.
bool cube_prop(Regions& mem, uint8_t* o, float p[3]) {
  const uint8_t* md = rd<const uint8_t*>(o, kModelData);
  if (!mem.ok(md, kMdAnims + 4) || !(rd<uint32_t>(o, kFlags) & 1)) return false;
  if (core::sun_rule::is_character(rd<uint32_t>(md, kMdNodes), rd<uint32_t>(md, kMdAnims))) return false;
  for (int k = 0; k < 3; ++k) p[k] = rd<float>(o, kPos + 4 * k);
  return true;
}
bool in_cube(const core::world_lights::MapLight& l, const float p[3]) {
  const float d = std::sqrt((p[0] - l.pos[0]) * (p[0] - l.pos[0]) + (p[1] - l.pos[1]) * (p[1] - l.pos[1]) +
                            (p[2] - l.pos[2]) * (p[2] - l.pos[2]));
  return d >= 40.0f && d <= l.radius + 64.0f;  // its holder casts none of its light (D503)
}

// A cube is drawn once and kept: an item taken from a counter left its shadow behind (user, 2026-12-29). A cube whose
// props changed is marked here; the pass draws it again.
void cube_marks(const uint8_t* om) {
  uint64_t now[ddraw11::kLampCubes] = {};
  std::vector<uint64_t> around(g_reach.size(), 0);
  Regions mem;
  for_each(om, 1, [&](uint8_t* o) {
    float p[3];
    if (!cube_prop(mem, o, p)) return;
    for (int c = 0; c < ddraw11::kLampCubes; ++c)
      if (g_cubes[c].used && in_cube(g_cubes[c].l, p)) now[c] += core::lamp_view::prop_mark(reinterpret_cast<uintptr_t>(o), p);
    for (size_t i = 0; i < g_reach.size(); ++i)
      if (in_cube(*g_reach[i].l, p)) around[i] += core::lamp_view::prop_mark(reinterpret_cast<uintptr_t>(o), p);
  });
  for (size_t i = 0; i < g_reach.size(); ++i)
    if (core::lamp_view::reach_look(g_reach[i].st, around[i]))
      for (size_t b = 0; b < g_cube_bare.size(); ++b)
        if (same_light(g_cube_bare[b], *g_reach[i].l)) {  // had no prop: it may have some now
          g_cube_bare.erase(g_cube_bare.begin() + static_cast<ptrdiff_t>(b));
          break;
        }
  for (int c = 0; c < ddraw11::kLampCubes; ++c) {
    CubeSlot& s = g_cubes[c];
    if (!s.used || s.stale || s.mark == now[c]) continue;
    if (++g_mark_changes <= 20)
      CORE_LOG("lamp_view: props around the lamp at %.0f %.0f %.0f r %.0f changed: cube %d drawn again", s.l.pos[0],
               s.l.pos[1], s.l.pos[2], s.l.radius, c);
    s.stale = true;
  }
}

void cube_pass(const uint8_t* om, float tile_l) {
  namespace lv = core::lamp_view;
  namespace wl = core::world_lights;
  const std::vector<wl::MapLight>& all = map_lights();
  if (g_cube_world != g_ml_world) {
    g_cube_world = g_ml_world;
    for (CubeSlot& c : g_cubes) c.used = false;
    g_cube_bare.clear();
    g_reach.clear();
    ddraw11::drop_lamp_cubes();
  }
  const unsigned walls = ddraw11::world_walls();
  if (!walls) return;  // the world's walls come with the first sun map
  if (g_reach_walls != walls) g_reach_walls = walls, g_reach.clear();
  if (++g_mark_n % kMarkEvery == 0) cube_marks(om);
  const render_attach::Camera pc = render_attach::last_camera();
  std::vector<std::pair<float, const wl::MapLight*>> want;
  bool refreshed = false;  // one list made again per pass
  for (const wl::MapLight& l : all) {
    const float c = (std::max)(l.color[0], (std::max)(l.color[1], l.color[2])) * l.bright;
    if (l.radius < 150.0f || c < 40.0f) continue;
    const float d = std::sqrt((l.pos[0] - pc.pos[0]) * (l.pos[0] - pc.pos[0]) + (l.pos[1] - pc.pos[1]) * (l.pos[1] - pc.pos[1]) +
                              (l.pos[2] - pc.pos[2]) * (l.pos[2] - pc.pos[2]));
    if (d - l.radius > g_cube_reach) continue;
    bool bare = false;
    for (const wl::MapLight& b : g_cube_bare) bare = bare || same_light(b, l);
    if (bare) continue;  // no prop in reach: a cube would cast nothing
    const LampReach* r = reach_of(l);
    if (!r) {  // ranked once every lamp around is known: no cube drawn twice at a load
      find_reach(om, l);
      return;
    }
    if (r->st.stale && !refreshed) {
      refreshed = true;
      find_reach(om, l);
      r = reach_of(l);
    }
    float near_p = FLT_MAX;
    for (size_t i = 0; i + 2 < r->props.size(); i += 3) {
      const float* p = &r->props[i];
      near_p = (std::min)(near_p, (p[0] - pc.pos[0]) * (p[0] - pc.pos[0]) + (p[1] - pc.pos[1]) * (p[1] - pc.pos[1]) +
                                      (p[2] - pc.pos[2]) * (p[2] - pc.pos[2]));
    }
    if (near_p == FLT_MAX) continue;  // reaches no prop
    if (g_lamp_pick && (g_lamp_pick_n + 1) % g_lamp_pick_every == 0) {
      int seen = 0, strong = 0;
      float best = 0;  // largest share at a prop the camera sees (x BrightScale: what the lightmap loses)
      for (size_t i = 0; i + 2 < r->props.size(); i += 3) {
        const float* p = &r->props[i];
        const float pd = std::sqrt((p[0] - l.pos[0]) * (p[0] - l.pos[0]) + (p[1] - l.pos[1]) * (p[1] - l.pos[1]) +
                                   (p[2] - l.pos[2]) * (p[2] - l.pos[2]));
        const float share = c * (1 - pd / l.radius), up[3] = {p[0], p[1] + 24.0f, p[2]};
        strong += share >= 20.0f;
        if (ddraw11::world_blocked(pc.pos, p) && ddraw11::world_blocked(pc.pos, up)) continue;
        ++seen, best = (std::max)(best, share);
      }
      CORE_LOG("lamp_pick:  wanted lamp %.0f %.0f %.0f r %.0f, roofed %d, nearest prop %.0f, props %zu (share >= 20: %d, seen from the "
               "camera %d, best share there %.0f), cube %d", l.pos[0], l.pos[1], l.pos[2], l.radius, lamp_roofed(l.pos),
               std::sqrt(near_p), r->props.size() / 3, strong, seen, best, cube_of(l.pos, l.radius));
    }
    // A lamp that has a cube keeps it until another is kCubeKeep units nearer: lamps near rank 8 swapped a slice
    // every few passes as the camera moved (SlowFPSShadows, 4-15 ms per redraw).
    want.push_back({std::sqrt(near_p) - (cube_of(l.pos, l.radius) >= 0 ? kCubeKeep : 0.0f), &l});
  }
  std::sort(want.begin(), want.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  g_want_max = (std::max)(g_want_max, want.size());
  g_want_over += want.size() > static_cast<size_t>(ddraw11::kLampCubes);
  if (want.size() > static_cast<size_t>(ddraw11::kLampCubes)) want.resize(ddraw11::kLampCubes);
  auto wanted = [&](const wl::MapLight& l) {
    for (const auto& w : want)
      if (same_light(*w.second, l)) return true;
    return false;
  };
  std::vector<const wl::MapLight*> missing;
  for (const auto& w : want) {
    bool have = false;
    for (const CubeSlot& c : g_cubes) have = have || (c.used && same_light(c.l, *w.second));
    if (!have) missing.push_back(w.second);
  }
  int slice = -1, best_free = -1;
  for (int c = 0; c < ddraw11::kLampCubes; ++c) {
    CubeSlot& s = g_cubes[c];
    if (!s.used || !s.stale) continue;
    if (wanted(s.l)) slice = c / 2, best_free = 2;  // its slice is drawn again, whatever is missing
    else s = {}, ddraw11::drop_lamp_cube(c);        // its last prop is gone
  }
  if (missing.empty() && slice < 0) return;
  // The slice whose cubes are least wanted (empty or unwanted slots free), filled with up to two missing lamps;
  // a wanted lamp already in that slice is drawn again with it.
  for (int sl = 0; sl < ddraw11::kLampSlices && best_free < 2; ++sl) {
    int free = 0;
    for (int k = 0; k < 2; ++k) free += !g_cubes[2 * sl + k].used || !wanted(g_cubes[2 * sl + k].l);
    if (free > best_free) best_free = free, slice = sl;
  }
  if (slice < 0 || best_free <= 0) return;
  CubeSlot next[2];
  size_t mi = 0;
  for (int k = 0; k < 2; ++k) {
    const CubeSlot& cur = g_cubes[2 * slice + k];
    if (cur.used && wanted(cur.l)) next[k] = cur;
    else if (mi < missing.size()) next[k] = {true, *missing[mi++], 0};
    else next[k] = {false, {}, 0};
    next[k].mark = 0, next[k].stale = false;
  }
  // Props per cube.
  std::vector<uint8_t*> props[2];
  Regions mem;
  for_each(om, 1, [&](uint8_t* o) {
    float p[3];
    if (!cube_prop(mem, o, p)) return;
    for (int k = 0; k < 2; ++k) {
      if (!next[k].used || !in_cube(next[k].l, p)) continue;
      next[k].mark += core::lamp_view::prop_mark(reinterpret_cast<uintptr_t>(o), p);
      if (prop_seen(o, p, next[k].l.pos)) props[k].push_back(o);
    }
  });
  for (int k = 0; k < 2; ++k)
    if (next[k].used && props[k].empty()) {
      g_cube_bare.push_back(next[k].l);
      next[k] = {false, {}, 0};
    }
  const double t0 = now_ms();
  if (!ddraw11::begin_offscreen(kMapSize, kLogical)) return;
  std::vector<std::pair<uint8_t*, std::pair<float, float>>> saved;
  if (!full_detail::active())
    for (int k = 0; k < 2; ++k)
      for (uint8_t* o : props[k]) {
        uint8_t* md = rd<uint8_t*>(o, kModelData);
        if (!readable(md, kMdFarSq + 4)) continue;
        bool dup = false;
        for (const auto& e : saved) dup = dup || e.first == md;
        if (dup) continue;
        saved.push_back({md, {rd<float>(md, kMdFadeSq), rd<float>(md, kMdFarSq)}});
        std::memcpy(md + kMdFadeSq, &kNoCut, 4);
        std::memcpy(md + kMdFarSq, &kNoCut, 4);
      }
  render_attach::set_private_scenes(true);
  {
    const NoModelShadows no_model_shadows;
    constexpr int kPerRow = 4;
    for (int k = 0; k < 2; ++k)
      for (int f = 0; f < 6; ++f) {
        const int i = 6 * k + f;
        const float rect[4] = {(i % kPerRow) * tile_l, (i / kPerRow) * tile_l, tile_l, tile_l};
        ddraw11::set_sun_tile(i, rect);
        if (!next[k].used) continue;
        const lv::Aim a = lv::face(f, 1.1f);
        const V3 vf = {a.f[0], a.f[1], a.f[2]}, vr = {a.r[0], a.r[1], a.r[2]}, vu = {a.u[0], a.u[1], a.u[2]};
        float q[4];
        basis_quat(vr, vu, vf, q);
        reinterpret_cast<SetPosRotFn>(kSetPosRot)(g_cam, next[k].l.pos, q);
        reinterpret_cast<SetCameraRectFn>(kSetCameraRect)(g_cam, 0, static_cast<int>(rect[0]), static_cast<int>(rect[1]),
                                                          static_cast<int>(rect[0] + tile_l), static_cast<int>(rect[1] + tile_l));
        reinterpret_cast<SetCameraFovFn>(kSetCameraFov)(g_cam, a.fov, a.fov);
        // A face gets its camera from its first draw: one without any prop drawn has none and casts nothing.
        if (!props[k].empty())
          render_objects(g_cam, props[k].data(), static_cast<int>(props[k].size()));
      }
  }
  render_attach::set_private_scenes(false);
  for (const auto& e : saved) {
    std::memcpy(e.first + kMdFadeSq, &e.second.first, 4);
    std::memcpy(e.first + kMdFarSq, &e.second.second, 4);
  }
  ddraw11::end_offscreen();
  ddraw11::LampCube lc[2] = {};
  int faces_ok = 0;
  for (int k = 0; k < 2; ++k) {
    if (!next[k].used) continue;
    for (int f = 0; f < 6; ++f) faces_ok += ddraw11::sun_tile(6 * k + f).camera;
    std::memcpy(lc[k].pos, next[k].l.pos, sizeof lc[k].pos);
    lc[k].radius = next[k].l.radius;
    lc[k].roofed = lamp_roofed(lc[k].pos);
    for (int i = 0; i < 3; ++i) lc[k].color[i] = next[k].l.color[i] * next[k].l.bright / 255.0f;
  }
  uint64_t tris = 0;
  const bool kept = ddraw11::keep_lamp_cubes(slice, lc, &tris);
  for (int k = 0; k < 2; ++k) g_cubes[2 * slice + k] = next[k];
  const double ms = now_ms() - t0;
  ++g_cs.slices;
  g_cs.ms += ms, g_cs.ms_max = (std::max)(g_cs.ms_max, ms);
  g_cs.props += props[0].size() + props[1].size(), g_cs.tris += tris;
  g_cs.props_max = (std::max)(g_cs.props_max, static_cast<uint32_t>((std::max)(props[0].size(), props[1].size())));
  g_cs.lamps_max = (std::max)(g_cs.lamps_max, static_cast<uint32_t>(want.size()));
  if (g_lamp_view || g_cs.slices <= 8)
    CORE_LOG("lamp_view: cube slice %d redrawn: %s at %.0f %.0f %.0f r %.0f (%zu props), %s at %.0f %.0f %.0f r %.0f "
             "(%zu props); faces with a camera %d (of 6 per cube, %d cubes), world tris %llu, kept %d, %.3f ms; wanted %zu, missing %zu",
             slice, next[0].used ? "lamp" : "none", next[0].l.pos[0], next[0].l.pos[1], next[0].l.pos[2], next[0].l.radius,
             props[0].size(), next[1].used ? "lamp" : "none", next[1].l.pos[0], next[1].l.pos[1], next[1].l.pos[2],
             next[1].l.radius, props[1].size(), faces_ok, int(next[0].used) + int(next[1].used),
             static_cast<unsigned long long>(tris), kept ? 1 : 0, ms, want.size(), missing.size());
}

void on_lamp_shadow_key() {
  const LONG v = InterlockedXor(&g_lamp_shadows_on, 1) ^ 1;
  CORE_LOG("lamp_view: lamp shadows %s (key)", v ? "on" : "off");
}

// Our tile camera vs the one the engine set for its draw of tile i (GpuTileCheck): VIEW absolute, PROJ relative.
template <class P>
void tile_camera_check(const std::vector<P>& use) {
  for (size_t i = 0; i < use.size(); ++i) {
    const ddraw11::SunTile t = ddraw11::sun_tile(static_cast<int>(i));
    if (!t.camera) continue;
    float view[16], proj[16];
    core::lamp_view::matrices(use[i].l.pos, use[i].a, 7.0f, 1.0f / t.proj[11], view, proj);
    double vm = 0, pm = 0;
    for (int k = 0; k < 16; ++k) {
      vm = (std::max)(vm, double(std::fabs(view[k] - t.view[k])));
      const double ref = (std::max)(std::fabs(double(t.proj[k])), 1e-12);
      if (t.proj[k] != 0 || proj[k] != 0) pm = (std::max)(pm, std::fabs(double(proj[k]) - t.proj[k]) / ref);
    }
    ++g_tc.tiles;
    const float gf = ddraw11::game_far();
    if (!(std::fabs(gf * t.proj[11] - 1.0f) < 1e-5f) && g_tc.far_differs++ < 4)
      CORE_LOG("gpu_tile: tile %zu far %.1f, game view far %.1f", i, 1.0f / t.proj[11], gf);
    g_tc.view_max = (std::max)(g_tc.view_max, vm), g_tc.proj_rel_max = (std::max)(g_tc.proj_rel_max, pm);
    if (g_tc.logged < 2 || ((vm > 0.01 || pm > 1e-4) && g_tc.logged < 8)) {
      ++g_tc.logged;
      const float* a = t.view;
      const float* b = t.proj;
      CORE_LOG("gpu_tile: camera tile %zu: view diff %.3g proj rel %.3g; engine view %.5f %.5f %.5f %.5f | %.5f %.5f %.5f "
               "%.5f | %.5f %.5f %.5f %.5f | %.3f %.3f %.3f %.3f; proj %.6g %.6g %.6g %.6g | %.6g %.6g %.6g %.6g | %.6g "
               "%.6g %.6g %.6g | %.6g %.6g %.6g %.6g; ours p11 %.6g p33 %.6g p34 %.6g p43 %.6g",
               i, vm, pm, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13], a[14],
               a[15], b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15],
               proj[0], proj[10], proj[11], proj[14]);
    }
  }
}

// Engine tile depth vs ours (GpuTileCheck): per tile drawn by us, texels by coverage and the view-depth difference
// where both cover (stored z = k + a / vz of the tile PROJ, sun_map shadow_dp).
void tile_depth_check(TileCheck& tc, const char* what, size_t tiles, const bool* ours, const std::vector<float>& eng, const std::vector<float>& our,
                      int size, float tile_l) {
  ++tc.cmp_passes;
  const float sc = static_cast<float>(size) / static_cast<float>(kLogical);
  const int tt = static_cast<int>(tile_l * sc);
  for (size_t i = 0; i < tiles; ++i) {
    if (!ours[i]) continue;
    const ddraw11::SunTile t = ddraw11::sun_tile(static_cast<int>(i));
    const float* P = t.proj;
    if (P[11] == 0) continue;
    const double k = P[10] / P[11], a = P[14] / P[11];
    ++tc.cmp_tiles;
    const int x0 = static_cast<int>(t.rect[0] * sc), y0 = static_cast<int>(t.rect[1] * sc);
    uint64_t only_e = 0, only_o = 0;
    for (int y = y0; y < y0 + tt && y < size; ++y)
      for (int x = x0; x < x0 + tt && x < size; ++x) {
        const float e = eng[size_t(y) * size + x], o = our[size_t(y) * size + x];
        const bool ce = e < 1.0f, co = o < 1.0f;
        if (ce && co) {
          ++tc.both;
          const double dz = std::fabs(a / (e - k) - a / (o - k));
          tc.dz_max = (std::max)(tc.dz_max, dz);
          tc.dz_sum += dz;
          tc.over1 += dz > 1.0;
          double lo = 1e30, hi = -1e30;
          bool full = true;
          for (int dy = -1; dy <= 1 && full; ++dy)
            for (int dx = -1; dx <= 1 && full; ++dx) {
              const int xx = x + dx, yy = y + dy;
              const float n = xx < x0 || yy < y0 || xx >= x0 + tt || yy >= y0 + tt ? 1.0f : eng[size_t(yy) * size + xx];
              if (!(n < 1.0f)) full = false;
              else lo = (std::min)(lo, a / (n - k)), hi = (std::max)(hi, a / (n - k));
            }
          if (full && hi - lo < 1.0) {
            tc.over1_smooth += dz > 1.0;
            tc.dz_smooth_max = (std::max)(tc.dz_smooth_max, dz);
          }
        } else if (ce != co) {
          ce ? ++only_e : ++only_o;
          bool edge = false;  // a texel of the 3x3 around has the other coverage in the engine's tile
          for (int dy = -1; dy <= 1 && !edge; ++dy)
            for (int dx = -1; dx <= 1 && !edge; ++dx) {
              const int xx = x + dx, yy = y + dy;
              if (xx < x0 || yy < y0 || xx >= x0 + tt || yy >= y0 + tt) continue;
              edge = (eng[size_t(yy) * size + xx] < 1.0f) != ce;
            }
          tc.only_inner += !edge;
        }
      }
    tc.only_eng += only_e, tc.only_ours += only_o;
    if (tc.logged < 6 && only_e + only_o > 64) {
      ++tc.logged;
      CORE_LOG("gpu_tile: %s pass %u tile %zu: only engine %llu, only ours %llu texels", what, g_passes, i,
               static_cast<unsigned long long>(only_e), static_cast<unsigned long long>(only_o));
    }
  }
}

// Hidden from a caster: a wall between the lamp and both its middle and its upper body. Kept per caster until it moves
// 16 units (up to kLampsKept rays each time).
struct LampHidden {
  float at[3];
  unsigned walls;
  std::vector<std::pair<LampOne, bool>> l;
};
std::unordered_map<const void*, LampHidden> g_lamp_hidden;
uint32_t g_hidden_tests = 0, g_hidden_yes = 0;
bool lamp_hidden(const void* o, const float at[3], const LampOne& l) {
  const unsigned walls = ddraw11::world_walls();
  if (!walls) return false;
  if (g_lamp_hidden.size() > 4096) g_lamp_hidden.clear();
  LampHidden& h = g_lamp_hidden[o];
  const float d[3] = {at[0] - h.at[0], at[1] - h.at[1], at[2] - h.at[2]};
  if (h.walls != walls || h.l.size() > 32 || d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 256.0f)
    std::memcpy(h.at, at, sizeof h.at), h.walls = walls, h.l.clear();
  for (const auto& k : h.l)
    if (std::fabs(k.first.pos[0] - l.pos[0]) + std::fabs(k.first.pos[1] - l.pos[1]) + std::fabs(k.first.pos[2] - l.pos[2]) < 1.0f)
      return k.second;
  const float up[3] = {at[0], at[1] + 24.0f, at[2]};
  const bool hidden = lamp_blocked(l.pos, at) && lamp_blocked(l.pos, up);
  h.l.push_back({l, hidden});
  ++g_hidden_tests, g_hidden_yes += hidden;
  return hidden;
}

void lamp_pick_log(uint8_t* const* list, int n) {
  const uint32_t now = render_attach::scenes();
  const render_attach::Camera pc = render_attach::last_camera();
  CORE_LOG("lamp_pick: pass %u: %d characters in the pass, walls known %u, camera %.0f %.0f %.0f", g_passes, n,
           ddraw11::world_walls(), pc.pos[0], pc.pos[1], pc.pos[2]);
  Regions mem;
  for_each(object_manager(), 1, [&](uint8_t* o) {
    const uint8_t* md = rd<const uint8_t*>(o, kModelData);
    if (!mem.ok(md, kMdAnims + 4) || !core::sun_rule::is_character(rd<uint32_t>(md, kMdNodes), rd<uint32_t>(md, kMdAnims)))
      return;
    const float p[3] = {rd<float>(o, kPos), rd<float>(o, kPos + 4), rd<float>(o, kPos + 8)};
    const float dist = std::sqrt((p[0] - pc.pos[0]) * (p[0] - pc.pos[0]) + (p[1] - pc.pos[1]) * (p[1] - pc.pos[1]) +
                                 (p[2] - pc.pos[2]) * (p[2] - pc.pos[2]));
    if (dist > 1500.0f) return;
    const bool in_list = std::find(list, list + n, o) != list + n;
    const char* nm = rd<const char*>(md, 4);
    const auto it = g_lamp_all.find(o);
    const bool lately = it != g_lamp_all.end() && now - it->second.scene <= 30;
    CORE_LOG("lamp_pick:  %s at %.0f %.0f %.0f, camera %.0f away, flags %x, %s, %s, engine lamps %d", readable(nm, 1) ? nm : "?",
             p[0], p[1], p[2], dist, rd<uint32_t>(o, kFlags), in_list ? "in the pass" : "NOT in the pass",
             lately ? "drawn lately" : it == g_lamp_all.end() ? "never lit" : "not drawn lately",
             it == g_lamp_all.end() ? -1 : static_cast<int>(it->second.count));
    if (it == g_lamp_all.end()) return;
    std::vector<LampOne> l = it->second.l;
    std::sort(l.begin(), l.end(), [](const LampOne& a, const LampOne& b) { return a.share > b.share; });
    const float tgt[3] = {p[0], p[1] + g_tile_lift, p[2]};
    int taken = 0;
    for (size_t i = 0; i < l.size(); ++i) {
      core::lamp_view::Aim a;
      const bool hidden = l[i].share >= g_lv_min && lamp_hidden(o, p, l[i]);
      const bool past = taken >= 2;
      taken += l[i].share >= g_lv_min && !hidden;
      const core::world_lights::MapLight* m = core::world_lights::find(map_lights(), l[i].pos, l[i].r, 2.0f);
      const float d = std::sqrt((l[i].pos[0] - p[0]) * (l[i].pos[0] - p[0]) + (l[i].pos[1] - p[1]) * (l[i].pos[1] - p[1]) +
                                (l[i].pos[2] - p[2]) * (l[i].pos[2] - p[2]));
      CORE_LOG("lamp_pick:    lamp %.0f %.0f %.0f r %.0f share %.0f x bright %.2f, %.0f away, wall %d, cube %d: %s",
               l[i].pos[0], l[i].pos[1], l[i].pos[2], l[i].r, l[i].share, m ? m->bright : -1.0f, d,
               lamp_blocked(l[i].pos, tgt) ? 1 : 0, cube_of(l[i].pos, l[i].r),
               l[i].share < g_lv_min ? "weak" : hidden ? "behind a wall" : past ? "past the 2 strongest"
               : !core::lamp_view::aim(l[i].pos, tgt, g_tile_half, 2.6f, &a) ? "too near" : "taken");
    }
  });
  std::vector<std::pair<float, const core::world_lights::MapLight*>> near_l;
  for (const core::world_lights::MapLight& l : map_lights()) {
    const float d = std::sqrt((l.pos[0] - pc.pos[0]) * (l.pos[0] - pc.pos[0]) + (l.pos[1] - pc.pos[1]) * (l.pos[1] - pc.pos[1]) +
                              (l.pos[2] - pc.pos[2]) * (l.pos[2] - pc.pos[2]));
    near_l.push_back({d - l.radius, &l});
  }
  std::sort(near_l.begin(), near_l.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  for (size_t i = 0; i < near_l.size() && i < 16; ++i) {
    const core::world_lights::MapLight& l = *near_l[i].second;
    CORE_LOG("lamp_pick:  map lamp %zu: %.0f %.0f %.0f r %.0f bright %.2f, wall to the camera %d, cube %d", i, l.pos[0],
             l.pos[1], l.pos[2], l.radius, l.bright, lamp_blocked(l.pos, pc.pos) ? 1 : 0, cube_of(l.pos, l.radius));
  }
}

void lamp_pass(uint8_t* const* list, int n, float tile_l) {
  namespace lv = core::lamp_view;
  if (!g_looks.empty()) step_looks();
  const bool keep = g_lamp_shadows && g_lamp_shadows_on;
  if (!keep) {
    ddraw11::drop_lamp_tiles();
    if (ddraw11::lamp_cubes()) ddraw11::drop_lamp_cubes();
    for (CubeSlot& c : g_cubes) c.used = false;
    if (!g_lamp_view) return;
  }
  if (keep) cube_pass(object_manager(), tile_l);
  if (g_lamp_pick && ++g_lamp_pick_n % g_lamp_pick_every == 0) lamp_pick_log(list, n);
  // Pairs (character, lamp) by share, strongest first, at most 16; then grouped by lamp (same position).
  struct Pick {
    float share;
    uint8_t* o;
    LampOne l;
    int lamp;
    lv::Aim a;
  };
  std::vector<Pick> picks;
  const uint32_t now = render_attach::scenes();
  for (int i = 0; i < n; ++i) {
    const auto it = g_lamp_seen.find(list[i]);
    if (it == g_lamp_seen.end() || now - it->second.scene > 30) continue;
    float shares[kLampsKept];
    for (int k = 0; k < kLampsKept; ++k) shares[k] = it->second.l[k].share;
    const float at[3] = {rd<float>(list[i], kPos), rd<float>(list[i], kPos + 4), rd<float>(list[i], kPos + 8)};
    int got[2];
    const int m = lv::pick(shares, kLampsKept, (std::max)(g_lv_min, 0.01f), 2,
                           [&](int k) { return lamp_hidden(list[i], at, it->second.l[k]); }, got);
    for (int k = 0; k < m; ++k) picks.push_back({shares[got[k]], list[i], it->second.l[got[k]], -1, {}});
  }
  std::sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.share > b.share; });
  std::vector<Pick> use;
  for (Pick& p : picks) {
    if (use.size() >= static_cast<size_t>(ddraw11::kSunTiles) || (!keep && !use.empty())) break;
    const float tgt[3] = {rd<float>(p.o, kPos), rd<float>(p.o, kPos + 4) + g_tile_lift, rd<float>(p.o, kPos + 8)};
    if (!lv::aim(p.l.pos, tgt, g_tile_half, 2.6f, &p.a)) {
      ++g_lv.no_aim;
      continue;
    }
    use.push_back(p);
  }
  if (use.empty()) {
    ++g_lv.none;
    ddraw11::drop_lamp_tiles();
    return;
  }
  // Lamp ids: the cube slot of the same lamp (>= 0), else -1, -2, ... one per lamp.
  std::vector<LampOne> ids;
  for (Pick& p : use) {
    const int c = cube_of(p.l.pos, p.l.r);
    if (c >= 0) {
      p.lamp = c;
      continue;
    }
    int id = 0;
    for (size_t k = 0; k < ids.size() && !id; ++k)
      if (std::fabs(ids[k].pos[0] - p.l.pos[0]) + std::fabs(ids[k].pos[1] - p.l.pos[1]) +
              std::fabs(ids[k].pos[2] - p.l.pos[2]) < 1.0f)
        id = -1 - static_cast<int>(k);
    if (!id) id = -1 - static_cast<int>(ids.size()), ids.push_back(p.l);
    p.lamp = id;
  }
  std::stable_sort(use.begin(), use.end(), [](const Pick& a, const Pick& b) { return a.lamp < b.lamp; });
  const ddraw11::OffscreenStats s0 = ddraw11::offscreen_stats();
  const double t0 = now_ms();
  if (!ddraw11::begin_offscreen(kMapSize, kLogical)) return;
  std::vector<std::pair<uint8_t*, std::pair<float, float>>> saved;
  if (!full_detail::active())
    for (const Pick& p : use) {
      uint8_t* md = rd<uint8_t*>(p.o, kModelData);
      if (!readable(md, kMdFarSq + 4)) continue;
      bool dup = false;
      for (const auto& e : saved) dup = dup || e.first == md;
      if (dup) continue;
      saved.push_back({md, {rd<float>(md, kMdFadeSq), rd<float>(md, kMdFarSq)}});
      std::memcpy(md + kMdFadeSq, &kNoCut, 4);
      std::memcpy(md + kMdFarSq, &kNoCut, 4);
    }
  render_attach::set_private_scenes(true);
  int refused = 0;
  uint32_t gpu_n = 0;
  const float far_z = ddraw11::game_far();
  // Tile i: ours from the game-view pose (GpuTiles, D512), else the engine's RenderObjects (no pose: off screen, D510).
  bool ours[ddraw11::kSunTiles] = {};
  auto draw_tiles = [&](bool gpu) {
    const NoModelShadows no_model_shadows;
    constexpr int kPerRow = 4;
    for (size_t i = 0; i < use.size(); ++i) {
      const lv::Aim& a = use[i].a;
      const int col = static_cast<int>(i) % kPerRow, row = static_cast<int>(i) / kPerRow;
      const float rect[4] = {col * tile_l, row * tile_l, tile_l, tile_l};
      ddraw11::set_sun_tile(static_cast<int>(i), rect);
      ours[i] = false;
      if (gpu && far_z > 7.0f) {
        float view[16], proj[16];
        lv::matrices(use[i].l.pos, a, 7.0f, far_z, view, proj);
        if (skin_tiles::draw_tile(use[i].o, static_cast<int>(i), view, proj)) {
          ours[i] = true;
          ++gpu_n;
          continue;
        }
      }
      const V3 f = {a.f[0], a.f[1], a.f[2]}, r = {a.r[0], a.r[1], a.r[2]}, u = {a.u[0], a.u[1], a.u[2]};
      float q[4];
      basis_quat(r, u, f, q);
      reinterpret_cast<SetPosRotFn>(kSetPosRot)(g_cam, use[i].l.pos, q);
      reinterpret_cast<SetCameraRectFn>(kSetCameraRect)(g_cam, 0, static_cast<int>(rect[0]), static_cast<int>(rect[1]),
                                                        static_cast<int>(rect[0] + tile_l), static_cast<int>(rect[1] + tile_l));
      reinterpret_cast<SetCameraFovFn>(kSetCameraFov)(g_cam, a.fov, a.fov);
      uint8_t* o = use[i].o;
      refused += render_objects(g_cam, &o, 1) != 0;
    }
  };
  // Depth compare (GpuTileCheck with GpuTiles, every g_tile_check_every passes): the engine draws every tile, its
  // character depth is read back, then the pass is drawn again with ours; the pass goes on with ours.
  const bool compare = g_gpu_tiles && g_tile_check && g_lv.passes % g_tile_check_every == 0;
  std::vector<float> eng_z;
  int z_size = 0;
  if (compare) {
    draw_tiles(false);
    ddraw11::end_offscreen();
    if (!ddraw11::read_sun_depths(&eng_z, nullptr, &z_size)) eng_z.clear();
    ddraw11::begin_offscreen(kMapSize, kLogical);
    gpu_n = 0;
  }
  draw_tiles(g_gpu_tiles && !alt_engine());
  render_attach::set_private_scenes(false);
  for (const auto& e : saved) {
    std::memcpy(e.first + kMdFadeSq, &e.second.first, 4);
    std::memcpy(e.first + kMdFarSq, &e.second.second, 4);
  }
  ddraw11::end_offscreen();
  if (g_tile_check && !g_gpu_tiles) tile_camera_check(use);
  if (compare && !eng_z.empty()) {
    std::vector<float> our_z;
    int sz = 0;
    if (ddraw11::read_sun_depths(&our_z, nullptr, &sz) && sz == z_size) tile_depth_check(g_tc, "lamp", use.size(), ours, eng_z, our_z, sz, tile_l);
  }
  uint32_t empty = 0, spilled = 0;
  for (size_t i = 0; i < use.size(); ++i) {
    const ddraw11::SunTile t = ddraw11::sun_tile(static_cast<int>(i));
    empty += t.vertices == 0;
    spilled += t.spill != 0;
  }
  const bool shot_now = g_lamp_view && !g_lv_shot_done && g_passes >= g_lv_shot;
  if (shot_now) {
    g_lv_shot_done = true;
    lamp_view_shot(use[0].a, static_cast<float>(kMapSize) / 4.0f);
  }
  uint64_t tris = 0;
  bool kept = false;
  if (keep) {
    ddraw11::LampTile info[ddraw11::kSunTiles];
    for (size_t i = 0; i < use.size(); ++i) {
      std::memcpy(info[i].pos, use[i].l.pos, sizeof info[i].pos);
      info[i].radius = use[i].l.r;
      lamp_share_color(use[i].l.pos, use[i].l.r, use[i].l.color, info[i].color);
      info[i].lamp = use[i].lamp;
      info[i].roofed = lamp_roofed(info[i].pos);
    }
    kept = ddraw11::keep_lamp_tiles(info, static_cast<int>(use.size()), &tris);
  }
  const double ms = now_ms() - t0;
  const ddraw11::OffscreenStats s1 = ddraw11::offscreen_stats();
  ++g_lv.passes;
  g_lv.refused += refused;
  g_lv.empty += empty, g_lv.spilled += spilled, g_lv.kept += kept;
  g_lv.tiles += static_cast<uint32_t>(use.size());
  g_lv.gpu += gpu_n;
  g_lv.ms += ms, g_lv.ms_max = (std::max)(g_lv.ms_max, ms);
  g_lv.draws += s1.draws - s0.draws, g_lv.verts += s1.vertices - s0.vertices, g_lv.tris += tris;
  if (g_lamp_view && (g_lv.passes == 1 || shot_now || (g_every && g_passes % g_every == 0))) {
    CORE_LOG("lamp_view: pass %u: tiles %zu (lamps %zu, pairs %zu) empty %u spilled %u, draws %llu verts %llu, world "
             "tris %llu, kept %d, refused %d, %.3f ms", g_passes, use.size(), ids.size(), picks.size(), empty, spilled,
             static_cast<unsigned long long>(s1.draws - s0.draws), static_cast<unsigned long long>(s1.vertices - s0.vertices),
             static_cast<unsigned long long>(tris), kept ? 1 : 0, refused, ms);
    for (size_t i = 0; i < use.size(); ++i) {
      const uint8_t* mdc = rd<const uint8_t*>(use[i].o, kModelData);
      const char* nm = readable(mdc, 8) ? rd<const char*>(mdc, 4) : nullptr;
      CORE_LOG("lamp_view:   tile %zu: %s at %.0f %.0f %.0f, lamp %d at %.0f %.0f %.0f r %.0f color %.0f %.0f %.0f share "
               "%.0f; distance %.0f fov %.1f deg", i, nm && readable(nm, 1) ? nm : "?", rd<float>(use[i].o, kPos),
               rd<float>(use[i].o, kPos + 4), rd<float>(use[i].o, kPos + 8), use[i].lamp, use[i].l.pos[0], use[i].l.pos[1],
               use[i].l.pos[2], use[i].l.r, use[i].l.color[0], use[i].l.color[1], use[i].l.color[2], use[i].share,
               use[i].a.dist, use[i].a.fov * 57.29578f);
    }
  }
}

void lamp_view_log(const char* why) {
  if (!g_lamp_view && !g_lamp_shadows) return;
  CORE_LOG("lamp_view: %s: shadows %s; passes %u (no strong lamp %u, lamp too near or cone too wide %u), kept %u, tiles "
           "%.2f per pass, refused %u, empty tiles %u, spilled tiles %u; ms mean %.3f max %.3f; draws %.1f verts %.0f world "
           "tris %.0f per pass; characters with lamps seen %zu", why,
           g_lamp_shadows ? (g_lamp_shadows_on ? "on" : "off (key)") : "off", g_lv.passes, g_lv.none, g_lv.no_aim,
           g_lv.kept, g_lv.passes ? double(g_lv.tiles) / g_lv.passes : 0.0, g_lv.refused, g_lv.empty, g_lv.spilled,
           g_lv.passes ? g_lv.ms / g_lv.passes : 0.0, g_lv.ms_max, g_lv.passes ? double(g_lv.draws) / g_lv.passes : 0.0,
           g_lv.passes ? double(g_lv.verts) / g_lv.passes : 0.0, g_lv.passes ? double(g_lv.tris) / g_lv.passes : 0.0,
           g_lamp_seen.size());
  CORE_LOG("lamp_view: %s: cubes: slices redrawn %u (%.3f ms mean, max %.3f), props per cube %.1f (max %u), world tris "
           "%.0f per slice, wanted lamps max %u, lamps without props %zu; tile lamps matched to the map file %u, not %u",
           why, g_cs.slices,
           g_cs.slices ? g_cs.ms / g_cs.slices : 0.0, g_cs.ms_max, g_cs.slices ? double(g_cs.props) / (2.0 * g_cs.slices) : 0.0,
           g_cs.props_max, g_cs.slices ? double(g_cs.tris) / g_cs.slices : 0.0, g_cs.lamps_max, g_cube_bare.size(), g_ml_found, g_ml_missed);
  CORE_LOG("lamp_view: %s: cubes drawn again for a changed prop %u", why, g_mark_changes);
  CORE_LOG("lamp_view: %s: props tested for a cube %u, not seen by the lamp %u (left out), %.1f ms in all", why, g_ps_tests, g_ps_hidden, g_ps_ms);
  CORE_LOG("lamp_view: %s: lamps ranked again for changed props %u, of them empty before %u; lamps wanted before the limit of %d: "
           "max %zu, passes over it %u", why, g_reach_again, g_reach_woke, ddraw11::kLampCubes, g_want_max, g_want_over);
  CORE_LOG("lamp_view: %s: walls: lamps of characters tested %u, hidden %u; lamps ranked %zu (props tested %u, reached %u, "
           "%.2f ms in all, max %.3f)", why, g_hidden_tests, g_hidden_yes, g_reach.size(), g_reach_rays, g_reach_open,
           g_reach_ms, g_reach_ms_max);
  if (g_tile_check)
    CORE_LOG("gpu_tile: %s: camera checked tiles %u, view max diff %.3g, proj max rel %.3g, far differs from the "
             "game view's %u", why, g_tc.tiles, g_tc.view_max, g_tc.proj_rel_max, g_tc.far_differs);
  if (g_gpu_tiles || g_tile_check) {
    const ddraw11::SkinTileStats g = ddraw11::skin_tile_stats();
    const skin_tiles::Stats s = skin_tiles::stats();
    CORE_LOG("gpu_tile: %s: GpuTiles %d; tiles ours %u of %u (%.1f%%); poses: notes %llu objects %llu without setup "
             "%llu singular %llu, tile asks without a pose %llu, refused %llu, LOD > 0 calls %llu (LOD 0 used %llu); gpu: "
             "tiles %llu draws %llu tris %llu, pieces made %llu unusable %llu, %.1f KB, drops %llu",
             why, g_gpu_tiles ? 1 : 0, g_lv.gpu, g_lv.tiles, g_lv.tiles ? 100.0 * g_lv.gpu / g_lv.tiles : 0.0,
             (unsigned long long)s.notes, (unsigned long long)s.objects, (unsigned long long)s.no_setup,
             (unsigned long long)s.singular, (unsigned long long)s.no_pose, (unsigned long long)s.refused,
             (unsigned long long)s.lod_notes, (unsigned long long)s.lod_mapped,
             (unsigned long long)g.tiles, (unsigned long long)g.draws, (unsigned long long)g.tris,
             (unsigned long long)g.pieces_made, (unsigned long long)g.pieces_bad, g.bytes / 1024.0,
             (unsigned long long)g.drops);
    if (g_tc.cmp_passes)
      CORE_LOG("gpu_tile: %s: depth compares: passes %u tiles %u; texels both %llu, only engine %llu, only ours %llu, "
               "not at an edge %llu; depth diff max %.3f mean %.4f units, over 1 unit %llu; on smooth surfaces max %.4f, "
               "over 1 unit %llu",
               why, g_tc.cmp_passes, g_tc.cmp_tiles, (unsigned long long)g_tc.both, (unsigned long long)g_tc.only_eng,
               (unsigned long long)g_tc.only_ours, (unsigned long long)g_tc.only_inner, g_tc.dz_max,
               g_tc.both ? g_tc.dz_sum / double(g_tc.both) : 0.0, (unsigned long long)g_tc.over1, g_tc.dz_smooth_max,
               (unsigned long long)g_tc.over1_smooth);
  }
}

void pass() {
  const uint8_t* om = object_manager();
  if (!om) return;
  if (!camera_alive(om)) {
    g_cam = make_camera();
    ++g_cams_made;
    CORE_LOG("sun_objects: camera %u made %p (type %u)", g_cams_made, static_cast<void*>(g_cam),
             g_cam && readable(g_cam, kType + 1) ? unsigned(rd<uint8_t>(g_cam, kType)) : 0u);
    if (!g_cam || !readable(g_cam, 0x1b0) || rd<uint8_t>(g_cam, kType) != 5) {
      g_cam = nullptr;
      ++g_failed;
      return;
    }
  }
  const double t_st = now_ms();
  ddraw11::gpu_pass(ddraw11::kGpuStatic);
  struct BackToScene {
    ~BackToScene() { ddraw11::gpu_pass(ddraw11::kGpuScene); }
  } back_to_scene;
  static_update(om);
  g_fd[fps_drops::kStatic] += float(now_ms() - t_st);
  // Characters near the player camera (class rule nodes >= 20 and animations >= 8, visible flag bit 0), nearest
  // first, one shadow tile each (at most ddraw11::kSunTiles, D169).
  const render_attach::Camera pc = render_attach::last_camera();
  std::vector<std::pair<float, uint8_t*>> near_list, far_list;
  uint32_t chars = 0, hidden = 0, far_away = 0;
  g_tiles_unseen = 0;
  Regions mem;
  for_each(om, 1, [&](uint8_t* o) {
    const uint8_t* md = rd<const uint8_t*>(o, kModelData);
    if (!mem.ok(md, kMdAnims + 4) || !core::sun_rule::is_character(rd<uint32_t>(md, kMdNodes), rd<uint32_t>(md, kMdAnims)))
      return;
    ++chars;
    if (!(rd<uint32_t>(o, kFlags) & 1)) { ++hidden; return; }
    const V3 p = {rd<float>(o, kPos), rd<float>(o, kPos + 4), rd<float>(o, kPos + 8)};
    const float dx = p.x - pc.pos[0], dy = p.y - pc.pos[1], dz = p.z - pc.pos[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    // Tiles only for characters the game view drew lately or very near the camera (F5.6e, D288: Start, animals
    // behind a closed door took every tile and each receiver pixel tested them all).
    if (g_tile_seen && d2 > g_tile_near * g_tile_near && !seen_recent(o)) {
      ++g_tiles_unseen;
      return;
    }
    if (d2 > g_radius * g_radius) {
      ++far_away;
      far_list.push_back({d2, o});
      return;
    }
    near_list.push_back({d2, o});
  });
  std::sort(near_list.begin(), near_list.end());
  uint8_t* list[kMaxChars];
  const int n = static_cast<int>((std::min)(near_list.size(), static_cast<size_t>(ddraw11::kSunTiles)));
  for (int i = 0; i < n; ++i) list[i] = near_list[i].second;
  // Past the tile cap: far characters too (F5.6e).
  for (size_t i = static_cast<size_t>(n); i < near_list.size(); ++i) far_list.push_back(near_list[i]);
  const double t_far = now_ms();
  ddraw11::gpu_pass(ddraw11::kGpuFar);
  if (g_far_on && g_props_on) far_pass(far_list);
  g_fd[fps_drops::kFar] += float(now_ms() - t_far);
  const bool log_now = g_passes == 0 || (g_every && g_passes % g_every == 0);
  g_tile_obj_n = 0;  // set again once the map is drawn
  // The shadow-only key applies at once, also with nobody in range (F5.6b2d: it waited for a character).
  if (g_shadow.view != (g_view != 0)) {
    g_shadow.view = g_view != 0;
    ddraw11::set_shadow_params(g_shadow);
  }
  // Lamp shadows first (they use the offscreen square too), also with no character near: the cubes of the props and
  // the switch key work in an empty room (F5.6j2a play test).
  const double t_lamp = now_ms();
  ddraw11::gpu_pass(ddraw11::kGpuLamps);
  lamp_pass(list, n, static_cast<float>(kLogical) / 4.0f);
  g_fd[fps_drops::kLamps] += float(now_ms() - t_lamp);
  ddraw11::gpu_pass(ddraw11::kGpuSun);
  if (!n) {
    ddraw11::sun_shadow_drop();  // nobody to cast: the old map would leave shadows where characters were
    if (log_now)
      CORE_LOG("sun_objects: pass %u: no character within %.0f (chars %u hidden %u far %u)", g_passes, g_radius, chars,
               hidden, far_away);
    ++g_passes;
    return;
  }
  const uint8_t* rs = reinterpret_cast<const uint8_t*>(kRenderStruct);
  V3 f = {rd<float>(rs, kSunDir), rd<float>(rs, kSunDir + 4), rd<float>(rs, kSunDir + 8)};
  f = norm(f);
  const V3 up = std::fabs(f.y) > 0.99f ? V3{0, 0, 1} : V3{0, 1, 0};
  const V3 r = norm(cross(up, f));
  const V3 u = cross(f, r);
  float q[4];
  basis_quat(r, u, f, q);
  const float rr[3] = {r.x, r.y, r.z}, uu[3] = {u.x, u.y, u.z};
  // Tile i: column i % 4, row i / 4 of the logical square; its camera g_tile_dist along the sun from the
  // character's center (origin + g_tile_lift up), snapped to the tile's texel grid (D166), half width g_tile_half.
  constexpr int kPerRow = 4;
  const float tile_l = static_cast<float>(kLogical) / kPerRow;
  const float texel = 2.0f * g_tile_half / (static_cast<float>(kMapSize) / kPerRow);
  const float fov = 2.0f * std::atan(g_tile_half / g_tile_dist);
  // Shadow parameters for the next game scenes (the map below is read by their lightmap pass).
  read_clock();
  const float mw = sun_clock::moon_weight();
  const float night = g_strength_night + (g_strength_moon - g_strength_night) * mw;
  g_shadow.strength = g_clock_hour < 0 || !sun_clock::day_night_world() ? g_strength_day
                                       : core::sun_rule::shadow_strength(g_clock_hour, g_clock_min, g_strength_day,
                                                                         night);
  g_shadow.light[0] = -f.x, g_shadow.light[1] = -f.y, g_shadow.light[2] = -f.z;
  g_shadow.view = g_view != 0;
  g_shadow.model_ground = g_model_ground != 0;
  ddraw11::set_shadow_params(g_shadow);

  const ddraw11::OffscreenStats s0 = ddraw11::offscreen_stats();
  const double t0 = now_ms();
  int refused = 0;
  if (ddraw11::begin_offscreen(kMapSize, kLogical)) {
    // Without full_detail the engine's per-model far cut (model +0xb4/+0xbc squared, d3d.ren 0x10076154) would
    // drop models seen from this far camera: lifted for the listed characters during the pass only.
    std::vector<std::pair<uint8_t*, std::pair<float, float>>> saved;
    if (!full_detail::active())
      for (int i = 0; i < n; ++i) {
        uint8_t* md = rd<uint8_t*>(list[i], kModelData);
        if (!readable(md, kMdFarSq + 4)) continue;
        bool dup = false;
        for (const auto& e : saved) dup = dup || e.first == md;
        if (dup) continue;
        saved.push_back({md, {rd<float>(md, kMdFadeSq), rd<float>(md, kMdFarSq)}});
        std::memcpy(md + kMdFadeSq, &kNoCut, 4);
        std::memcpy(md + kMdFarSq, &kNoCut, 4);
      }
    render_attach::set_private_scenes(true);
    const NoModelShadows no_model_shadows;  // our passes never draw the engine's model shadow
    float centers[kMaxChars][3] = {};
    // Tile i: ours from the game-view pose (GpuTiles, F5.5ib1), else the engine's RenderObjects (D510).
    bool ours[ddraw11::kSunTiles] = {};
    const float far_z = ddraw11::game_far();
    auto draw_tiles = [&](bool gpu) {
      for (int i = 0; i < n; ++i) {
        const float cpos[3] = {rd<float>(list[i], kPos), rd<float>(list[i], kPos + 4) + g_tile_lift,
                               rd<float>(list[i], kPos + 8)};
        float sc[3];
        core::sun_rule::snap_center(cpos, rr, uu, texel, sc);
        std::memcpy(centers[i], sc, sizeof sc);
        const float pos[3] = {sc[0] - f.x * g_tile_dist, sc[1] - f.y * g_tile_dist, sc[2] - f.z * g_tile_dist};
        if (i == 0) std::memcpy(g_cam_pos, pos, sizeof g_cam_pos);
        const int col = i % kPerRow, row = i / kPerRow;
        const float rect[4] = {col * tile_l, row * tile_l, tile_l, tile_l};
        ddraw11::set_sun_tile(i, rect);
        ours[i] = false;
        if (gpu && far_z > 7.0f) {
          core::lamp_view::Aim a = {};
          std::memcpy(a.r, rr, sizeof a.r), std::memcpy(a.u, uu, sizeof a.u);
          a.f[0] = f.x, a.f[1] = f.y, a.f[2] = f.z;
          a.fov = fov;
          float view[16], proj[16];
          core::lamp_view::matrices(pos, a, 7.0f, far_z, view, proj);
          ours[i] = skin_tiles::draw_tile(list[i], i, view, proj, true);
          if (ours[i]) continue;
        }
        reinterpret_cast<SetPosRotFn>(kSetPosRot)(g_cam, pos, q);
        reinterpret_cast<SetCameraRectFn>(kSetCameraRect)(g_cam, 0, static_cast<int>(rect[0]), static_cast<int>(rect[1]),
                                                          static_cast<int>(rect[0] + tile_l), static_cast<int>(rect[1] + tile_l));
        reinterpret_cast<SetCameraFovFn>(kSetCameraFov)(g_cam, fov, fov);
        refused += render_objects(g_cam, &list[i], 1) != 0;
      }
    };
    // Depth compare (GpuTileCheck), as in lamp_pass: the engine's tiles are read back, then the pass runs with ours.
    const bool compare = g_gpu_sun && g_tile_check && g_passes % g_tile_check_every == 0;
    std::vector<float> eng_z;
    float eng_top[ddraw11::kSunTiles] = {};
    int z_size = 0;
    if (compare) {
      draw_tiles(false);
      ddraw11::end_offscreen();
      for (int i = 0; i < n; ++i) eng_top[i] = ddraw11::sun_tile(i).top_y;
      if (!ddraw11::read_sun_depths(&eng_z, nullptr, &z_size)) eng_z.clear();
      ddraw11::begin_offscreen(kMapSize, kLogical);
    }
    if (g_tile_alt && g_passes % g_tile_alt == 0)
      CORE_LOG("gpu_tile: alt: from scene %u tiles by %s", render_attach::scenes() + 1, alt_engine() ? "the engine" : "us");
    draw_tiles(g_gpu_sun && !alt_engine());
    for (int i = 0; i < n; ++i) ++(ours[i] ? g_sun_ours : g_sun_engine);
    render_attach::set_private_scenes(false);
    for (const auto& e : saved) {
      std::memcpy(e.first + kMdFadeSq, &e.second.first, 4);
      std::memcpy(e.first + kMdFarSq, &e.second.second, 4);
    }
    g_far_lifted += static_cast<uint32_t>(saved.size());
    ddraw11::end_offscreen();
    if (compare && !eng_z.empty()) {
      std::vector<float> our_z;
      int sz = 0;
      if (ddraw11::read_sun_depths(&our_z, nullptr, &sz) && sz == z_size)
        tile_depth_check(g_tc_sun, "sun", static_cast<size_t>(n), ours, eng_z, our_z, sz, tile_l);
      for (int i = 0; i < n; ++i)
        if (ours[i]) g_top_max = (std::max)(g_top_max, std::fabs(double(ddraw11::sun_tile(i).top_y) - eng_top[i]));
    }
    // World layer per tile with its camera, cut above that tile's character (D156).
    const double tw = now_ms();
    if (!ddraw11::draw_sun_tiles(g_cut_margin, &g_last_tris)) g_last_tris = 0;
    else
      for (int i = 0; i < n; ++i) g_tile_obj[g_tile_obj_n++] = list[i];
    g_last_world_ms = now_ms() - tw;
    if (g_jitter_left && g_passes >= g_delay) jitter_sample(list, n, centers);
  } else {
    ++g_failed;
    ddraw11::sun_shadow_drop();
  }
  const double ms = now_ms() - t0;
  if (ms >= 40.0)
    CORE_LOG("sun_objects: slow pass %u: %.1f ms (world layer %.1f ms)", g_passes, ms, g_last_world_ms);
  const ddraw11::OffscreenStats s1 = ddraw11::offscreen_stats();
  if (refused) ++g_refused;
  ++g_passes;
  if (log_now) {
    uint64_t spill = 0;
    int empty = 0;
    for (int i = 0; i < ddraw11::sun_tiles(); ++i) {
      const ddraw11::SunTile t = ddraw11::sun_tile(i);
      spill += t.spill;
      empty += !t.vertices;
    }
    CORE_LOG("sun_objects: pass %u scene %u: tiles %d (chars all %u hidden %u unseen %u far %u) sun %.3f %.3f %.3f half %.0f "
             "distance %.0f lift %.0f fov %.2f deg refused %d draws %llu verts %llu spill %llu empty tiles %d %.3f ms "
             "(world layer: tris %llu %.3f ms); totals passes %u refused %u failed %u cameras %u vis refreshed %u far "
             "cut %s (lifted %u), region queries %llu",
             g_passes, render_attach::scenes(), n, chars, hidden, g_tiles_unseen, far_away, f.x, f.y, f.z, g_tile_half, g_tile_dist,
             g_tile_lift, fov * 57.29578f, refused, static_cast<unsigned long long>(s1.draws - s0.draws),
             static_cast<unsigned long long>(s1.vertices - s0.vertices), static_cast<unsigned long long>(spill), empty, ms,
             static_cast<unsigned long long>(g_last_tris), g_last_world_ms, g_passes, g_refused, g_failed, g_cams_made,
             g_vis_forced, full_detail::active() ? "off (full_detail)" : "lifted per pass", g_far_lifted,
             static_cast<unsigned long long>(g_region_queries));
    if (g_far_on)
      CORE_LOG("far_shadows: pass %u: candidates %u drawn %u (cascades %u/%u/%u) outside %u farthest %.0f; %.3f ms (max "
               "%.3f, mean per pass %.3f over %u passes, every %u) engine calls %u, last pass vertices %u, refused %u; LOD %s; receivers %s; builds %u (restarts %u), "
               "last build %.3f ms over %u passes; skipped: not seen %u, no engine sun %u",
               g_passes, g_far_n.cand, g_far_n.drawn, g_far_n.per_c[0], g_far_n.per_c[1], g_far_n.per_c[2],
               g_far_n.outside, g_far_n.max_dist, g_far_n.ms, g_far_n.ms_max,
               g_far_n.passes ? g_far_n.ms_sum / g_far_n.passes : 0.0, g_far_n.passes, g_far_every, g_far_n.calls,
               g_far_n.verts, g_far_n.refused, g_far_lod ? "engine" : "0",
               g_far_receive ? "on" : "off", g_builds, g_build_restarts, g_far_n.build_ms, g_far_n.build_passes, g_far_unseen,
               g_far_nosun);
    for (int c = 0; c < ddraw11::kStaticCascades; ++c) {
      const StaticCount& k = g_static_n[c];
      CORE_LOG("static_layer: cascade %d %s: redraws first %u moved %u light %u props %u; last %u props %.2f ms, max %.2f "
               "ms, refused %u", c, ddraw11::static_stats().valid[c] ? "usable" : "not usable", k.draws_by[1],
               k.draws_by[2], k.draws_by[3], k.draws_by[4], k.props, k.ms, k.ms_max, k.refused);
    }
    const ddraw11::StaticStats fs = ddraw11::static_stats();
    CORE_LOG("static_layer: cross-fades %u (cut by the next redraw %u), %s", fs.fades, fs.fades_cut,
             g_static_fade ? "on" : "off ([Debug] StaticFade=0)");
    const ddraw11::ShadowStats ss = ddraw11::shadow_stats();
    CORE_LOG("sun_map: shadows %s strength %.2f (clock %d:%02d) light %.3f %.3f %.3f step %.2f bias %.1f offset %.1f; "
             "totals receiver draws %llu (object flush %llu, flushes %llu) shadowed %llu maps %llu; characters %s (char on char %s): "
             "share draws %llu (verts %llu, ours %llu) character shader %llu",
             g_shadow.on ? "on" : "off", g_shadow.strength, g_clock_hour, g_clock_min, g_shadow.light[0],
             g_shadow.light[1], g_shadow.light[2], g_shadow.step_texels, g_shadow.bias, g_shadow.normal_offset,
             static_cast<unsigned long long>(ss.receiver_draws), static_cast<unsigned long long>(ss.span_draws),
             static_cast<unsigned long long>(g_flushes), static_cast<unsigned long long>(ss.shadowed_draws),
             static_cast<unsigned long long>(ss.maps), g_shadow.chars ? "on" : "off", g_shadow.char_casters ? "on" : "off",
             static_cast<unsigned long long>(ss.share_draws), static_cast<unsigned long long>(ss.share_verts),
             static_cast<unsigned long long>(ss.ours_draws), static_cast<unsigned long long>(ss.char_draws));
  }
  if (g_debug && !g_image_saved && g_passes >= g_image_due) {
    g_image_saved = true;
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    uint32_t lit = 0;
    bool ok = ddraw11::read_offscreen(&px, &w, &h);
    if (ok) {
      for (uint32_t& p : px) {
        if (p & 0xffffff) ++lit;
        p |= 0xff000000u;
      }
      ok = shot::save_bmp("sun_view.bmp", px, w, h);
    }
    CORE_LOG("sun_objects: image pass %u %s %dx%d, non-black pixels %u", g_passes, ok ? "saved shots\\sun_view.bmp" : "FAILED",
             w, h, lit);
    map_check(list, n);
  }
}

// cpu_cost meter (F5.5 FPS): per presented frame the wall interval and the CPU ms of the game's 3D scene
// (render_camera, our draw path inside), our sun pass, our draw path (ddraw11 draw_cpu_ms) and the object flush;
// at Term the averages over all frames, frames >= 8 ms and frames < 8 ms ("cpu_cost:" lines).
struct FrameCost {
  float interval, scene, pass, draw, flush, scan, prep, submit, present, draws;
};
std::vector<FrameCost> g_fc;
FrameCost g_fc_cur = {};
double g_fc_last = 0, g_fc_draw0 = 0, g_fc_parts0[3] = {}, g_fc_present0 = 0;
uint64_t g_fc_draws0 = 0;

void frame_cost_swap() {
  double parts[3];
  const double now = now_ms(), d = ddraw11::draw_cpu_ms(parts);
  if (g_fc_last > 0 && g_fc.size() < 200000) {
    g_fc_cur.interval = float(now - g_fc_last);
    g_fc_cur.draw = float(d - g_fc_draw0);
    g_fc_cur.scan = float(parts[0] - g_fc_parts0[0]);
    g_fc_cur.prep = float(parts[1] - g_fc_parts0[1]);
    g_fc_cur.submit = float(parts[2] - g_fc_parts0[2]);
    g_fc_cur.present = float(ddraw11::present_cpu_ms() - g_fc_present0);
    g_fc_cur.draws = float(ddraw11::stats().draws - g_fc_draws0);
    g_fc.push_back(g_fc_cur);
  }
  if (g_fc_last > 0 && g_fd[fps_drops::kEngine] > 0) {  // a game scene was drawn
    using namespace fps_drops;
    const double ms = now - g_fc_last;
    g_fd[kSunTiles] = g_fc_cur.pass - g_fd[kLamps] - g_fd[kFar] - g_fd[kStatic];
    g_fd[kPresent] = float(ddraw11::present_cpu_ms() - g_fc_present0);
    double sum = 0;
    for (int i = 0; i < kRest; ++i) sum += g_fd[i];
    g_fd[kRest] = float(ms - sum);
    g_fd[kGpu] = ddraw11::gpu_frame_ms();
    fps_drops::cpu_state(&g_fd[kRun], &g_fd[kProbe]);
    static_assert(kClock - kGpuPass0 == ddraw11::kGpuPasses);
    ddraw11::gpu_pass_ms(&g_fd[kGpuPass0]);
    gpu_clock::read(&g_fd[kClock]);
    cpu_core::frame(&g_fd[kWide], &g_fd[kMoves], &g_fd[kSibling]);
    fps_drops::frame(ms, g_fd, float(ddraw11::stats().draws - g_fc_draws0),
                     {g_shadow.on, g_lamp_shadows && g_lamp_shadows_on, g_planar && g_water_key_on});
  }
  std::memset(g_fd, 0, sizeof g_fd);
  g_fc_last = now;
  g_fc_draw0 = d;
  for (int i = 0; i < 3; ++i) g_fc_parts0[i] = parts[i];
  g_fc_present0 = ddraw11::present_cpu_ms();
  g_fc_draws0 = ddraw11::stats().draws;
  g_fc_cur = {};
}

void frame_cost_log(const char* why) {
  if (g_fc.empty()) return;
  const char* names[3] = {"all frames", "frames 8-20 ms", "frames < 8 ms"};
  for (int k = 0; k < 3; ++k) {
    double n = 0, sum[10] = {};
    for (const FrameCost& c : g_fc) {
      if (k == 1 && (c.interval < 8.0f || c.interval >= 20.0f)) continue;
      if (k == 2 && c.interval >= 8.0f) continue;
      ++n;
      sum[0] += c.interval, sum[1] += c.scene, sum[2] += c.pass, sum[3] += c.draw, sum[4] += c.flush;
      sum[5] += c.scan, sum[6] += c.prep, sum[7] += c.submit, sum[8] += c.present, sum[9] += c.draws;
    }
    if (n == 0) continue;
    CORE_LOG("cpu_cost: %s: %s: %.0f, avg ms: interval %.3f, game scene %.3f, sun pass %.3f, our draw path %.3f, "
             "object flush %.3f; draw path parts: share scan %.3f, prepare %.3f, submit %.3f; present + wait %.3f; "
             "rest (game, limiter) %.3f; draws %.0f", why, names[k], n, sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n,
             sum[4] / n, sum[5] / n, sum[6] / n, sum[7] / n, sum[8] / n, (sum[0] - sum[1] - sum[2] - sum[8]) / n,
             sum[9] / n);
  }
  g_fc.clear();
}

BeforeCamera g_before_camera = nullptr;  // water mirror (F5.7d1): runs before the game's own RenderCamera

int __cdecl render_camera_detour(uint8_t* camera) {
  const double tm = now_ms();
  const bool sets = !g_busy && camera && g_vis_fix && (sets_begin(), g_sets_at != nullptr) && g_sets_on;
  if (g_before_camera && !g_busy) g_before_camera(camera);
  const double t0 = now_ms();
  const double vis0 = g_vis_total, light0 = char_light::light_ms(), draw0 = ddraw11::draw_cpu_ms();
  float cpos[3], crot[4];
  if (sets) {
    std::memcpy(cpos, camera + kPos, sizeof cpos);
    std::memcpy(crot, camera + kRot, sizeof crot);
    set_before(kVisGame, cpos, crot);
    g_vis_emptied = false;
  } else if (g_vis_fix && !g_busy && g_passed && camera) {
    vis_before_scene(camera);
  }
  if (!g_busy) g_passed = false;
  const int r = g_render_camera_orig(camera);
  if (sets) set_after(kVisGame, cpos, crot);
  const double t1 = now_ms();
  if (!g_busy) {
    g_fc_cur.scene += float(t1 - t0);
    using namespace fps_drops;
    const float v = float(g_vis_total - vis0), l = float(char_light::light_ms() - light0),
                d = float(ddraw11::draw_cpu_ms() - draw0);
    g_fd[kMirror] += float(t0 - tm);
    g_fd[kVisible] += v, g_fd[kLight] += l, g_fd[kOurDraws] += d;
    g_fd[kEngine] += float(t1 - t0) - v - l - d;
  }
  if (r == 0 && g_ready && !g_meter_only && !g_busy && !g_done_this_frame) {
    if (g_world_new) {
      g_world_new = false;
      g_ready_scene = render_attach::scenes() + g_delay;
    }
    if (g_ready_scene && render_attach::scenes() >= g_ready_scene) {
      g_busy = true;
      g_done_this_frame = true;
      pass();
      g_busy = false;
      g_passed = true;
      g_fc_cur.pass += float(now_ms() - t1);
    }
  }
  if (sets) sets_end();
  return r;
}

// Game-frame draws per swap (layer total minus the offscreen ones): each change across 300 draws is logged (the world
// pass is ~450 draws in the Start hall), to see when the game frame loses its world (run f53a3_m2).
uint64_t g_last_draws = 0, g_last_off = 0;
uint32_t g_frames = 0, g_low_frames = 0, g_changes = 0;
bool g_low = false;

void after_swap() {
  g_done_this_frame = false;
  frame_cost_swap();
  {
    static ULONGLONG water_due = 0;  // water_draw meter every 60 s (F5.7b1)
    const ULONGLONG now = GetTickCount64();
    if (!water_due) water_due = now + 60000;
    if (now >= water_due) water_due = now + 60000, water_log("60 s");
  }
  const ddraw11::Stats s = ddraw11::stats();
  const ddraw11::OffscreenStats o = ddraw11::offscreen_stats();
  const uint64_t frame = (s.draws - g_last_draws) - (o.draws - g_last_off);
  const bool first = g_frames == 0;
  g_last_draws = s.draws;
  g_last_off = o.draws;
  if (first || !g_passes) {
    ++g_frames;
    return;
  }
  ++g_frames;
  const bool low = frame < 300;
  if (low) ++g_low_frames;
  if (low != g_low && g_changes < 400) {
    ++g_changes;
    CORE_LOG("sun_objects: frame %u scene %u game draws %llu -> %s (passes %u, low frames %u)", g_frames,
             render_attach::scenes(), static_cast<unsigned long long>(frame), low ? "LOW" : "normal", g_passes,
             g_low_frames);
  }
  g_low = low;
}

// poly_lights meter (F5.6g): the lights d3d.ren adds per vertex to the polygons of the object renderer (0x100241f4:
// vertex color += color x (1 - d / radius), list at polygon +0x2c; stock code). Light array 0x10094078, count
// 0x10094074 (effects.md); object position +0x16c, color +0x94..+0x96 (b, g, r), radius +0x188. Queue 0x100958b4:
// group {_, first, next}, entry {polygon, .., +0x14 next}. Every 600 flushes and whenever the count changes.
void poly_lights_log() {
  static uint32_t last = ~0u;
  static int lines = 0;
  const uint8_t* base = reinterpret_cast<const uint8_t*>(g_flush_addr - kFlushRva);
  const uint32_t n = rd<uint32_t>(base, 0x94074);
  if ((n == last && g_flushes % 600 != 1) || lines >= 400) return;
  last = n;
  uint32_t polys = 0, lit = 0, guard = 0;
  for (const uint8_t* g = rd<const uint8_t*>(base, 0x958b4); g && guard < 100000; g = rd<const uint8_t*>(g, 8))
    for (const uint8_t* e = rd<const uint8_t*>(g, 4); e && guard < 100000; e = rd<const uint8_t*>(e, 0x14), ++guard) {
      const uint8_t* p = rd<const uint8_t*>(e, 0);
      ++polys;
      if (p && rd<const void*>(p, 0x2c)) ++lit;
    }
  const render_attach::Camera pc = render_attach::last_camera();
  ++lines;
  CORE_LOG("poly_lights: flush %llu lights %u, polygons %u, with lights %u, camera %.0f %.0f %.0f",
           static_cast<unsigned long long>(g_flushes), n, polys, lit, pc.pos[0], pc.pos[1], pc.pos[2]);
  const uint8_t* const* list = reinterpret_cast<const uint8_t* const*>(base + 0x94078);
  for (uint32_t i = 0; i < n && i < 12; ++i) {
    const uint8_t* o = list[i];
    if (!readable(o, 0x18c)) continue;
    const float d[3] = {rd<float>(o, kPos) - pc.pos[0], rd<float>(o, kPos + 4) - pc.pos[1], rd<float>(o, kPos + 8) - pc.pos[2]};
    ++lines;
    CORE_LOG("poly_lights:   light %u obj %p id %04x flags %08x radius %.0f color %u %u %u from camera %.0f %.0f %.0f", i,
             static_cast<const void*>(o), rd<uint16_t>(o, 0xb8), rd<uint32_t>(o, 0x8c), rd<float>(o, 0x188), o[0x96],
             o[0x95], o[0x94], d[0], d[1], d[2]);
  }
}

void __cdecl flush_detour() {
  ++g_flushes;
  if (g_poly_lights) poly_lights_log();
  const double t0 = now_ms();
  ddraw11::set_receiver_span(true);
  g_flush_orig();
  ddraw11::set_receiver_span(false);
  g_fc_cur.flush += float(now_ms() - t0);
}

void __cdecl vis_before() {
  g_vis_last0 = vis_bind() ? *g_vis_last : 0;
  if (g_vis_compare && g_vis_last)
    for (int k = 0; k < 3; ++k) vis_list(k, &g_vis_old[k]);
  QueryPerformanceCounter(&g_vis_t0);
}

void __cdecl vis_after() {
  LARGE_INTEGER t, f;
  QueryPerformanceCounter(&t);
  QueryPerformanceFrequency(&f);
  const double ms = double(t.QuadPart - g_vis_t0.QuadPart) * 1000.0 / double(f.QuadPart);
  const int k = (g_vis_last && *g_vis_last != g_vis_last0) ? 1 : 0;
  ++g_vis_cost.calls[k];
  g_vis_cost.ms[k] += ms;
  g_vis_total += ms;
  if (ms > g_vis_cost.max_ms[k]) g_vis_cost.max_ms[k] = ms;
  if (ms >= 2.0) ++g_vis_cost.slow[k];
  if (g_vis_compare && k) {
    ++g_vis_ck.scenes;
    uint32_t miss = 0;
    for (int j = 0; j < 3; ++j) {
      std::vector<uint32_t> now;
      vis_list(j, &now);
      if (j == 2)
        for (uint32_t x : g_vis_old[j]) g_vis_ck.gone += !std::binary_search(now.begin(), now.end(), x);
      uint32_t m = 0;
      for (uint32_t x : now) m += !std::binary_search(g_vis_old[j].begin(), g_vis_old[j].end(), x);
      g_vis_ck.listed[j] += now.size(), g_vis_ck.missing[j] += m, miss += m;
    }
    g_vis_ck.bad += miss != 0;
  }
  g_vis_compare = false;
}

// eax carries the function's input. d3d.ren callers may rely on registers the original keeps (register-preserving
// code: runs f55_fps_all2/off2 crashed with only eax saved), so every register is kept around our two calls.
__declspec(naked) void vis_detour() {
  __asm {
    pushad
    call vis_before
    popad
    call dword ptr [g_visfn_orig]
    pushad
    call vis_after
    popad
    ret
  }
}

void vis_cost_log(const char* why) {
  CORE_LOG("gpu_tile: %s: sun tiles ours %u, engine %u (GpuSunTiles %d); visible list after a sun pass: emptied %u, camera "
           "moved %u, kept %u scenes (lazy %d)", why, g_sun_ours, g_sun_engine, g_gpu_sun ? 1 : 0, g_vis_n[0], g_vis_n[1],
           g_vis_n[2], g_vis_lazy ? 1 : 0);
  if (g_vis_check)
    CORE_LOG("gpu_tile: %s: kept list vs a rebuild: scenes %u, with something missing %u; leaves listed %llu missing %llu, "
             "world objects listed %llu missing %llu, objects listed %llu missing %llu gone %llu", why, g_vis_ck.scenes, g_vis_ck.bad,
             (unsigned long long)g_vis_ck.listed[0], (unsigned long long)g_vis_ck.missing[0],
             (unsigned long long)g_vis_ck.listed[1], (unsigned long long)g_vis_ck.missing[1],
             (unsigned long long)g_vis_ck.listed[2], (unsigned long long)g_vis_ck.missing[2],
             (unsigned long long)g_vis_ck.gone);
  if (g_sets_at)
    for (int k = 0; k < 2; ++k)
      CORE_LOG("vis_sets: %s: %s camera: kept %u, rebuilt: no copy %u, 100 ms %u, moved %u; copies dropped: engine bits %u, "
               "unseen render %u; refused %u", why, k ? "mirror" : "game", g_set_n[k][0], g_set_n[k][1], g_set_n[k][2],
               g_set_n[k][3], g_set_dropped[0], g_set_dropped[1], g_set_refused);
  if (g_tc_sun.cmp_passes)
    CORE_LOG("gpu_tile: %s: sun depth compares: passes %u tiles %u; texels both %llu, only engine %llu, only ours %llu, not "
             "at an edge %llu; depth diff max %.3f mean %.4f units, over 1 unit %llu; on smooth surfaces max %.4f, over 1 "
             "unit %llu; top y max diff %.3f", why, g_tc_sun.cmp_passes, g_tc_sun.cmp_tiles,
             (unsigned long long)g_tc_sun.both, (unsigned long long)g_tc_sun.only_eng, (unsigned long long)g_tc_sun.only_ours,
             (unsigned long long)g_tc_sun.only_inner, g_tc_sun.dz_max,
             g_tc_sun.both ? g_tc_sun.dz_sum / double(g_tc_sun.both) : 0.0, (unsigned long long)g_tc_sun.over1,
             g_tc_sun.dz_smooth_max, (unsigned long long)g_tc_sun.over1_smooth, g_top_max);
  for (int k = 0; k < 2; ++k)
    CORE_LOG("vis_cost: %s: %s: calls %llu, %.3f ms avg, max %.2f ms, >= 2 ms %llu", why,
             k ? "list rebuilt" : "list drawn again", static_cast<unsigned long long>(g_vis_cost.calls[k]),
             g_vis_cost.calls[k] ? g_vis_cost.ms[k] / double(g_vis_cost.calls[k]) : 0.0, g_vis_cost.max_ms[k],
             static_cast<unsigned long long>(g_vis_cost.slow[k]));
}

void flush_unhook(const char* why) {
  frame_cost_log(why);
  if (g_visfn_addr) {
    core::hook::remove(g_visfn_addr, "d3d.ren world visibility (vis_cost)");
    vis_cost_log(why);
    g_visfn_addr = 0;
    g_vis_cost = VisCost{};
  }
  if (!g_flush_addr) return;
  core::hook::remove(g_flush_addr, "d3d.ren object flush (shadow receivers)");
  CORE_LOG("sun_map: object flush hook removed (%s), %llu flushes", why, static_cast<unsigned long long>(g_flushes));
  g_flush_addr = 0;
  g_flush_orig = nullptr;
}

// Distance fog per pixel (F5.6g, D348): d3d.ren 0x10009220 (ecx = world position, edx = output specular; called through
// the pointer 0x10095280, set by 0x10011470) writes alpha = 255 x (end - d) / (end - start), d = distance from the eye
// (0x10094054), start 0x10094f0c, end 0x100902b8, at polygon corners only. Other functions there: 0x10009210 no vertex
// fog, 0x10009310 sky fog; the renderer keeps the vertex fog while one of them is set.
constexpr uintptr_t kFogFnRva = 0x9220, kFogPtrRva = 0x95280, kFogStartRva = 0x94f0c, kFogEndRva = 0x902b8;
bool g_fog_pixel = true;  // [Render] FogPixel

void fog_attach(HMODULE mod) {
  const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
  const uint8_t* f = reinterpret_cast<const uint8_t*>(base + kFogFnRva);
  // push ebp; mov ebp, esp; .. fld [ecx+8] .. fld [start] .. fld [end]: the operands hold the relocated addresses.
  const bool ok = readable(f, 0x70) && f[0] == 0x55 && f[1] == 0x8b && f[2] == 0xec && f[9] == 0xd9 && f[10] == 0x41 &&
                  f[11] == 0x08 && f[0x35] == 0xd9 && f[0x36] == 0x05 && rd<uint32_t>(f, 0x37) == base + kFogStartRva &&
                  f[0x55] == 0xd9 && f[0x56] == 0x05 && rd<uint32_t>(f, 0x57) == base + kFogEndRva;
  ddraw11::FogSource s;
  if (ok && g_fog_pixel) {
    s.fn = reinterpret_cast<const uint32_t*>(base + kFogPtrRva);
    s.radial = static_cast<uint32_t>(base + kFogFnRva);
    s.start = reinterpret_cast<const float*>(base + kFogStartRva);
    s.end = reinterpret_cast<const float*>(base + kFogEndRva);
  }
  ddraw11::set_fog_source(s);
  CORE_LOG("fog_pixel: %s", !ok ? "off (d3d.ren fog function bytes differ)" : g_fog_pixel ? "on" : "off ([Render] FogPixel=0)");
}

// Fixed triangles (F5.6g, D349): the object renderer 0x100241f4 (eax = polygon; only caller 0x1002652d) copies the
// polygon's corners (0x10007660: +0x4c / word +0x52 with the corners added against T-junctions while 0x10094f88, else
// +0x54 / word +0x50), puts their colors (+0x16 r, +0x15 g, +0x14 b) through the tables 0x100955b0, 0x100956b0,
// 0x100957b0, clips on the CPU (each clipped side starts the output at another corner) and draws a fan.
constexpr uintptr_t kPolyDrawRva = 0x241f4, kTJuncRva = 0x94f88, kTableR = 0x955b0, kTableG = 0x956b0, kTableB = 0x957b0;
constexpr uintptr_t kPolyClipRva = 0x93b64;  // sides of the view the polygon may cross (queue entry +0x10); 0 = no clip
constexpr uint8_t kPolyDrawBytes[] = {0x55, 0x8b, 0xec, 0x50, 0xb8, 0xc4, 0x17, 0x00, 0x00};
void* g_polydraw_orig = nullptr;
uintptr_t g_polydraw_addr = 0;
bool g_fixed_fans = true;  // [Render] FixedFans

void __cdecl poly_before(const uint8_t* poly) {
  if (occl_census::sampling()) occl_census::begin_poly(poly, true);
  const uint8_t* base = reinterpret_cast<const uint8_t*>(g_polydraw_addr - kPolyDrawRva);
  ddraw11::PolyColors& out = ddraw11::poly_colors();
  out.n = 0;
  if (!poly || !rd<uint32_t>(base, kPolyClipRva)) return;  // not clipped: the fan is the polygon's own
  const bool tj = rd<uint32_t>(base, kTJuncRva) != 0;
  const uint8_t* e = tj ? rd<const uint8_t*>(poly, 0x4c) : poly + kPolyVert0;
  const int n = rd<uint16_t>(poly, tj ? 0x52 : kPolyVerts);
  if (!e || n < 4 || n > ddraw11::PolyColors::kMax) return;
  for (int i = 0; i < n; ++i, e += kVertStride) {
    std::memcpy(out.p[i], rd<const void*>(e, 0), 12);
    out.c[i] = uint32_t(base[kTableR + e[0x16]]) << 16 | uint32_t(base[kTableG + e[0x15]]) << 8 | base[kTableB + e[0x14]];
  }
  out.n = n;
}
void __cdecl poly_after() {
  ddraw11::poly_colors().n = 0;
  if (occl_census::sampling()) occl_census::end_item();
}

__declspec(naked) void polydraw_detour() {
  __asm {
    pushad
    push eax
    call poly_before
    add esp, 4
    popad
    call dword ptr [g_polydraw_orig]
    pushad
    call poly_after
    popad
    ret
  }
}

void fans_log(const char* why) {
  const ddraw11::FanStats s = ddraw11::fan_stats();
  CORE_LOG("fixed_fans: %s: %s, fans as drawn %llu, cut again %llu, refused %llu", why, g_polydraw_addr ? "on" : "off", s.same, s.cut, s.refused);
}

void on_flush_term() {
  ddraw11::set_fog_source(ddraw11::FogSource());
  fans_log("renderer Term");
  if (g_polydraw_addr) core::hook::remove(g_polydraw_addr, "d3d.ren polygon draw (fixed triangles)");
  g_polydraw_addr = 0;
  flush_unhook("renderer Term");
  sets_drop();
  g_sets_mod = nullptr, g_sets_at = nullptr;
}

// Attach: object receivers (shadows on) and the vis_cost meter ([Debug] VisCost, default on, also with shadows off).
void on_flush_attach(uint8_t*) {
  g_polydraw_addr = 0;
  if (g_flush_addr || g_visfn_addr) {  // d3d.ren went away without Term: its memory may be gone, so it is not touched
    CORE_LOG("sun_map: renderer attached again without Term; old hooks at %08x %08x left as is",
             unsigned(g_flush_addr), unsigned(g_visfn_addr));
    g_flush_addr = 0;
    g_visfn_addr = 0;
  }
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) {
    CORE_LOG("sun_map: d3d.ren not loaded at attach (no object receivers)");
    return;
  }
  fog_attach(mod);
  if (g_fixed_fans &&
      core::hook::install(reinterpret_cast<uintptr_t>(mod) + kPolyDrawRva, kPolyDrawBytes, sizeof kPolyDrawBytes,
                          reinterpret_cast<void*>(&polydraw_detour), &g_polydraw_orig, "d3d.ren polygon draw (fixed triangles)"))
    g_polydraw_addr = reinterpret_cast<uintptr_t>(mod) + kPolyDrawRva;
  if (core::ini::get_int("Debug", "VisCost", 1) != 0 &&
      core::hook::install(reinterpret_cast<uintptr_t>(mod) + kVisFnRva, kVisFnBytes, sizeof kVisFnBytes,
                          reinterpret_cast<void*>(&vis_detour), &g_visfn_orig, "d3d.ren world visibility (vis_cost)"))
    g_visfn_addr = reinterpret_cast<uintptr_t>(mod) + kVisFnRva;
  if (!g_shadow.on) return;
  const uintptr_t at = reinterpret_cast<uintptr_t>(mod) + kFlushRva;
  if (core::hook::install(at, kFlushBytes, sizeof kFlushBytes, reinterpret_cast<void*>(&flush_detour),
                          reinterpret_cast<void**>(&g_flush_orig), "d3d.ren object flush (shadow receivers)"))
    g_flush_addr = at;
  CORE_LOG("sun_map: object receivers %s", g_flush_addr ? "on (flush hooked)" : "off (flush bytes differ)");
}

}  // namespace

void log_costs(const char* why) {
  fps_drops::flush(why);
  frame_cost_log(why);
  water_log(why);
  fans_log(why);
  if (g_visfn_addr) vis_cost_log(why);  // F5.5d: the rebuild cost at exit too (Term may not run)
  lamp_view_log(why);
}

bool has_tile(const void* object) {
  if (g_busy || !object || !g_shadow.chars) return false;  // our own sun pass lights models too: not for the image
  for (int i = 0; i < g_tile_obj_n; ++i)
    if (g_tile_obj[i] == object) return true;
  return false;
}

bool char_tile(const void* object) { return g_chars_on && has_tile(object); }

bool in_pass() { return g_busy; }

uint8_t* own_camera(uint8_t** cam) {
  const uint8_t* om = g_ready ? object_manager() : nullptr;
  if (!om) return nullptr;
  bool found = false;
  if (*cam) for_each(om, 5, [&](uint8_t* o) { found = found || o == *cam; });
  if (!found) {
    *cam = make_camera();
    if (!*cam || !readable(*cam, 0x1b0) || rd<uint8_t>(*cam, kType) != 5) *cam = nullptr;
    CORE_LOG("engine_camera: made %p", static_cast<void*>(*cam));
  }
  return *cam;
}

void place_camera(uint8_t* cam, const float pos[3], const float rot[4], const int rect[4], float fov_x, float fov_y) {
  reinterpret_cast<SetPosRotFn>(kSetPosRot)(cam, pos, rot);
  reinterpret_cast<SetCameraRectFn>(kSetCameraRect)(cam, 0, rect[0], rect[1], rect[2], rect[3]);
  reinterpret_cast<SetCameraFovFn>(kSetCameraFov)(cam, fov_x, fov_y);
}

int render_camera(uint8_t* cam) { return g_render_camera_orig ? g_render_camera_orig(cam) : -1; }

void vis_force() {
  g_set[kVisGame].stamp.valid = false;
  vis_refresh();
}

bool vis_begin(int set, const float pos[3], const float rot[4]) {
  if (!g_sets_on || !g_vis_fix || !g_sets_at) return false;
  set_before(set, pos, rot);
  return true;
}

void vis_end(int set, const float pos[3], const float rot[4]) { set_after(set, pos, rot); }

bool vis_hold(uint32_t* kept) {
  if (!vis_bind()) return false;
  if (g_sets_on && g_sets_at) {  // no other camera's list may stay: the game's own, or none
    if (g_set_in != kVisGame && (!g_set[kVisGame].stamp.valid || !set_restore(kVisGame))) return false;
  } else if (g_vis_emptied) {
    return false;
  }
  *kept = *g_vis_last;
  *g_vis_last = timeGetTime() + 1000;  // "last" ahead of now: the interval has not passed
  return true;
}

void vis_release(uint32_t kept, uint32_t held) {
  if (*g_vis_last == held) *g_vis_last = kept;
  else g_set_in = -1, vis_force();  // rebuilt after all (the engine's own force flag): the game camera needs its own list
}

uint32_t vis_stamp() { return g_vis_last ? *g_vis_last : 0; }

void on_before_camera(BeforeCamera fn) { g_before_camera = fn; }

bool main_vis(const void* object, float* vis) {
  const auto it = g_seen_draw.find(object);
  if (it == g_seen_draw.end()) return false;
  *vis = it->second.vis;
  return true;
}

int lamp_cube(const float pos[3], float r) { return g_lamp_shadows && g_lamp_shadows_on ? cube_of(pos, r) : -1; }

bool lamp_cubes_on() {
  if (!g_lamp_shadows || !g_lamp_shadows_on) return false;
  for (const CubeSlot& c : g_cubes)
    if (c.used) return true;
  return false;
}

void note_main_lamps(const void* object, const float at[3], const float xform[16], const void* lights, uint32_t count) {
  if (g_lamp_pick && !g_busy && object && g_lamp_all.size() < 4096) {
    LampAll& all = g_lamp_all[object];
    all.scene = render_attach::scenes(), all.count = count;
    all.l.clear();
    const auto* e = static_cast<const core::model_light::Light*>(lights);
    for (uint32_t i = 0; e && xform && i < count && i < 32; ++i) {
      LampOne one = {};
      one.r = e[i].r2 > 0 ? std::sqrt(e[i].r2) : 0.0f;
      core::lamp_view::entry_to_world(xform, e[i].pos, one.pos);
      std::memcpy(one.color, e[i].color, sizeof one.color);
      one.share = core::lamp_view::share(one.pos, one.r, one.color, at);
      all.l.push_back(one);
    }
  }
  if ((!g_lamp_view && !g_lamp_shadows) || g_busy || !object || !lights || !xform || count == 0 || count > 32) return;
  const auto* l = static_cast<const core::model_light::Light*>(lights);
  LampSeen best = {};
  for (uint32_t i = 0; i < count; ++i) {
    LampOne one = {};
    one.r = l[i].r2 > 0 ? std::sqrt(l[i].r2) : 0.0f;
    core::lamp_view::entry_to_world(xform, l[i].pos, one.pos);  // in model space
    std::memcpy(one.color, l[i].color, sizeof one.color);
    one.share = core::lamp_view::share(one.pos, one.r, one.color, at);
    if (one.share <= best.l[kLampsKept - 1].share) continue;
    int at_k = kLampsKept - 1;
    for (; at_k > 0 && best.l[at_k - 1].share < one.share; --at_k) best.l[at_k] = best.l[at_k - 1];
    best.l[at_k] = one;
    if (g_lamp_view && g_lamps_logged.size() < 40) {
      bool known = false;
      for (const LampOne& k : g_lamps_logged)
        known = known || std::fabs(k.pos[0] - one.pos[0]) + std::fabs(k.pos[1] - one.pos[1]) + std::fabs(k.pos[2] - one.pos[2]) < 1.0f;
      if (!known) {
        g_lamps_logged.push_back(one);
        CORE_LOG("lamp_view: lamp seen at %.1f %.1f %.1f r %.1f color %.1f %.1f %.1f", one.pos[0], one.pos[1], one.pos[2],
                 one.r, one.color[0], one.color[1], one.color[2]);
      }
    }
  }
  if (best.l[0].share <= 0) return;
  best.scene = render_attach::scenes();
  if (g_lamp_seen.size() < 4096 || g_lamp_seen.count(object)) g_lamp_seen[object] = best;
}

void note_main_draw(const void* object, float vis) {
  if (g_busy || !object || !g_shadow.on) return;
  const uint32_t now = render_attach::scenes();
  if (object == g_seen_last) {
    SeenDraw& d = g_seen_draw[object];
    if (d.scene == now) {
      d.vis = (std::max)(d.vis, vis);
      return;
    }
  }
  g_seen_last = object;
  SeenDraw& d = g_seen_draw[object];
  if (d.scene != now) d.vis = vis;
  else d.vis = (std::max)(d.vis, vis);
  d.scene = now;
}

bool prop_receiver(const void* object) {
  if (g_busy || !object || !g_props_on || !g_prop_receive || !g_shadow.chars || !g_chars_on) return false;
  // Near cascade only: far props are small on screen and keep the engine's whole-model light (as characters
  // without a tile, D188); all of them cost +0.7 ms on Teste Sol (run f55_ts_all5).
  const auto& v = g_static_objs[0];
  if (std::binary_search(v.begin(), v.end(), object)) return true;
  // Far band (F5.6e, D284): far characters and the props of cascade 1 shade themselves too.
  if (!g_far_on || !g_far_receive) return false;
  const auto& v1 = g_static_objs[1];
  return std::binary_search(g_far_objs.begin(), g_far_objs.end(), object) ||
         std::binary_search(v1.begin(), v1.end(), object);
}

int g_receiver_log = 0;  // [Debug] ReceiverLog: lines left
std::unordered_map<const void*, uint32_t>* g_receiver_state = nullptr;

void note_receiver(const void* object, float vis, bool shaded) {
  if (g_receiver_log <= 0 || !object || g_busy) return;
  if (!g_receiver_state) g_receiver_state = new std::unordered_map<const void*, uint32_t>();
  auto in = [&](const auto& v) {
    using T = typename std::decay_t<decltype(v)>::value_type;
    return std::binary_search(v.begin(), v.end(), (T)(object));
  };
  const uint32_t st = (in(g_static_objs[0]) ? 1u : 0u) | (in(g_static_objs[1]) ? 2u : 0u) |
                      (in(g_far_objs) ? 4u : 0u) |
                      (has_tile(object) ? 8u : 0u) | (vis <= 0.0f ? 16u : vis >= 1.0f ? 32u : 48u) |
                      (shaded ? 64u : 0u);
  auto it = g_receiver_state->find(object);
  const bool fresh = it == g_receiver_state->end();
  if (!fresh && it->second == st) return;
  const uint32_t old = fresh ? 0 : it->second;
  (*g_receiver_state)[object] = st;
  const uint8_t* o = static_cast<const uint8_t*>(object);
  const render_attach::Camera pc = render_attach::last_camera();
  const float dx = rd<float>(o, kPos) - pc.pos[0], dy = rd<float>(o, kPos + 4) - pc.pos[1],
              dz = rd<float>(o, kPos + 8) - pc.pos[2];
  --g_receiver_log;
  CORE_LOG("receiver: scene %u obj %p dist %.0f state %02x -> %02x (c0 %d c1 %d far %d tile %d vis %.2f shaded %d)%s",
           render_attach::scenes(), object, std::sqrt(dx * dx + dy * dy + dz * dz), old, st, (st & 1) != 0,
           (st & 2) != 0, (st & 4) != 0, (st & 8) != 0, vis, shaded ? 1 : 0, fresh ? " first" : "");
}

bool chars_on() { return g_shadow.chars && g_chars_on; }

const char* chars_key() { return g_chars_key; }

bool water_key_on() { return g_water_key_on != 0; }

int reflect_mode() {
  static LONG set = -1;
  const LONG m = g_refl_mode;
  if (m != set) {  // first call or the key: the water shader follows from this frame on
    ddraw11::set_water_mode(m == 1, m == 2);
    set = m;
  }
  return static_cast<int>(m);
}

void install() {
  if (!render_backend::ours()) {
    CORE_LOG("sun_objects: skipped (needs our renderer)");
    return;
  }
  g_debug = core::ini::get_int("Debug", "SunObjects", 0) == 1;
  g_receiver_log = core::ini::get_int("Debug", "ReceiverLog", 0);
  g_tile_half = static_cast<float>(core::ini::get_int("Debug", "SunTileHalf", 64));
  g_lamp_view = core::ini::get_int("Debug", "LampView", 0) != 0;
  g_lamp_shadows = core::ini::get_int("Render", "LampShadows", 1) != 0;
  g_lamp_pick = core::ini::get_int("Debug", "LampPick", 0) != 0;
  g_lamp_pick_every = static_cast<uint32_t>((std::max)(1, core::ini::get_int("Debug", "LampPickEvery", 120)));
  g_tile_check = core::ini::get_int("Debug", "GpuTileCheck", 0) != 0;
  g_gpu_tiles = core::ini::get_int("Render", "GpuTiles", 1) != 0;
  g_gpu_sun = g_gpu_tiles && core::ini::get_int("Debug", "GpuSunTiles", 1) != 0;
  g_tile_alt = static_cast<uint32_t>((std::max)(0, core::ini::get_int("Debug", "GpuTileAlt", 0)));
  g_vis_check = core::ini::get_int("Debug", "SunVisCheck", 0) != 0;
  g_vis_lazy = core::ini::get_int("Debug", "SunVisLazy", 1) != 0;
  g_sets_on = core::ini::get_int("Debug", "VisSets", 1) != 0;
  g_tile_check_every = static_cast<uint32_t>((std::max)(1, core::ini::get_int("Debug", "GpuTileCheckEvery", 30)));
  g_cube_reach = static_cast<float>(core::ini::get_int("Debug", "LampCubeReach", 1200));
  if (g_lamp_shadows) {
    const std::string lk = core::meters::test_key("LampShadowKey", "P");
    if (core::watch_hotkey(core::parse_hotkey(lk.c_str()), &on_lamp_shadow_key))
      CORE_LOG("lamp_view: %s toggles lamp shadows", lk.c_str());
  }
  {
    ddraw11::LampShadowParams& lp = g_lsp;
    lp.roof_gain = static_cast<float>((std::max)(0, core::ini::get_int("Render", "LampShadowIndoor", 200))) / 100.0f;
    lp.roof_floor = static_cast<float>(std::clamp(core::ini::get_int("Render", "LampShadowFloor", 60), 0, 100)) / 100.0f;
    read_looks(core::ini::get_str("Debug", "LampLooks", ""));
    lp.strength = static_cast<float>(core::ini::get_int("Render", "LampShadowStrength", 100)) / 100.0f;
    lp.bias = static_cast<float>(core::ini::get_int("Debug", "LampShadowBias", 2));
    lp.world_bias = static_cast<float>(core::ini::get_int("Debug", "LampShadowWorldBias", 8));
    g_prop_near = core::ini::get_int("Debug", "LampShadowNear", 96);
    lp.near_prop = static_cast<float>(g_prop_near);
    lp.plane = core::ini::get_int("Debug", "LampShadowPlane", 1) != 0;
    ddraw11::set_lamp_shadow_params(lp);
    CORE_LOG("lamp_view: under a roof: share x %.2f, down to the ambient x %.2f", lp.roof_gain, lp.roof_floor);
    CORE_LOG("lamp_view: lamp shadows %s (strength %.2f, bias %.1f, world bias %.1f)%s", g_lamp_shadows ? "on" : "off",
             lp.strength, lp.bias, lp.world_bias, g_lamp_view ? ", LampView meter on" : "");
  }
  g_lv_min = static_cast<float>(core::ini::get_int("Debug", "LampViewMin", 40));
  g_lv_shot = static_cast<uint32_t>(core::ini::get_int("Debug", "LampViewShot", 300));
  g_tile_dist = static_cast<float>(core::ini::get_int("Debug", "SunTileDistance", 4000));
  g_tile_lift = static_cast<float>(core::ini::get_int("Debug", "SunTileLift", 0));
  g_radius = static_cast<float>(core::ini::get_int("Debug", "SunViewRadius", 3000));
  g_every = static_cast<uint32_t>(core::ini::get_int("Debug", "SunViewEvery", 600));
  g_delay = static_cast<uint32_t>(core::ini::get_int("Debug", "SunViewDelay", 2));
  g_image_due = g_delay;
  g_probe_pass = static_cast<uint32_t>(core::ini::get_int("Debug", "SunViewProbe", 0));
  g_vis_fix = core::ini::get_int("Debug", "SunViewVisFix", 1) != 0;
  g_world_all = core::ini::get_int("Debug", "SunWorldAll", 0) != 0;
  g_terrain = core::ini::get_int("Debug", "WorldTerrain", 1) != 0;
  g_rock_normals = core::ini::get_int("Debug", "RockNormals", 1) != 0;
  g_poly_lights = core::ini::get_int("Debug", "PolyLights", 1) != 0;
  g_vertex_walls = core::ini::get_int("Debug", "VertexWalls", 1) != 0;
  g_water_blocks = core::ini::get_int("Debug", "WaterBlocksSun", 0) != 0;
  g_fixed_fans = core::ini::get_int("Render", "FixedFans", 1) != 0;
  g_fog_pixel = core::ini::get_int("Render", "FogPixel", 1) != 0;
  ddraw11::set_fog_check(static_cast<uint32_t>((std::max)(0, core::ini::get_int("Debug", "FogCheck", 0))));
  g_cut_margin = static_cast<float>(core::ini::get_int("Debug", "SunCutMargin", 32));
  g_jitter_left = static_cast<uint32_t>(core::ini::get_int("Debug", "SunJitter", 0));
  g_flag_census = core::ini::get_int("Debug", "SunFlagCensus", 0) != 0;
  g_flag_tol = static_cast<float>(core::ini::get_int("Debug", "SunFlagTol", 2));
  ddraw11::set_census_points(&on_points);  // water draw census always (F5.7a), flag census on request
  // Reflection (F5.7d2, F5.5ib3d): the mirror pass is water_mirror.cpp's; here the mode, strengths and water draws.
  g_refl_mode = render_backend::ours() ? std::clamp(core::ini::get_int("Render", "WaterMirror", 0), 0, 2) : 0;
  g_planar = g_refl_mode != 0;
  g_planar_strength = core::ini::get_int("Render", "WaterMirrorStrength", 50) / 100.0f;
  // See-through (F5.7b2a, D312, D317): [Render] WaterClear switch; share in percent, opaque depth in world units.
  g_clear_on = core::ini::get_int("Render", "WaterClear", 0) != 0;
  g_water_opaque = core::ini::get_int("Render", "WaterOpaque", 1) != 0;
  g_clear_opaque = core::ini::get_int("Render", "WaterClearOpaque", 35) / 100.0f;
  g_lift = (std::max)(0, core::ini::get_int("Render", "WaterLift", 0));
  g_lift_limit = (std::max)(1, core::ini::get_int("Render", "WaterLiftLimit", 40));
  g_bright = (std::max)(0, core::ini::get_int("Render", "WaterBright", 200));
  g_clear_ocean = core::ini::get_int("Render", "WaterClearOcean", 85) / 100.0f;
  g_clear_other = core::ini::get_int("Render", "WaterClearOther", 85) / 100.0f;
  g_depth_ocean = static_cast<float>(core::ini::get_int("Render", "WaterDepthOcean", 450));
  g_depth_other = static_cast<float>(core::ini::get_int("Render", "WaterDepthOther", 450));
  {
    ddraw11::WaterParams wp;
    wp.depth_view = g_depth_view = core::ini::get_int("Debug", "WaterDepthView", 0) != 0;
    g_waves_on = core::ini::get_int("Render", "WaterWaves", 0) != 0 && render_backend::ours();
    g_wave_ocean = (std::max)(0, core::ini::get_int("Render", "WaterWaveOcean", 25));
    g_wave_other = (std::max)(0, core::ini::get_int("Render", "WaterWaveOther", 18));
    g_wave_size_ocean = core::ini::get_int("Render", "WaterWaveSizeOcean", 600);
    g_wave_size_other = core::ini::get_int("Render", "WaterWaveSizeOther", 160);
    g_wave_plain_ocean = core::ini::get_int("Render", "WaterWavePlainOcean", 50);
    g_wave_plain_other = core::ini::get_int("Render", "WaterWavePlainOther", 0);
    wp.wave_on = g_waves_on;
    wp.wave_bend = static_cast<float>(core::ini::get_int("Render", "WaterWaveBend", 5));
    wp.wave_shade = core::ini::get_int("Render", "WaterWaveShade", 55) / 100.0f;
    wp.wave_style = core::ini::get_int("Render", "WaterWaveStyle", 1) != 0;  // F5.7g; 0 = the F5.7f1 look
    if (wp.wave_style) {
      wp.wave_relief = core::ini::get_int("Render", "WaterWaveRelief", 60) / 100.0f;
      wp.wave_tint = core::ini::get_int("Render", "WaterWaveTint", 4) / 100.0f;
      wp.wave_glow = core::ini::get_int("Render", "WaterWaveGlow", 30) / 100.0f;
      wp.wave_ripple = core::ini::get_int("Render", "WaterWaveRipple", 20) / 100.0f;
      wp.wave_sky = std::clamp(core::ini::get_int("Render", "WaterWaveSky", 60), 0, 100) / 100.0f;
      wp.wave_cell = (std::max)(0, core::ini::get_int("Render", "WaterWaveCell", 10)) / 10.0f;  // tenths of a unit
    }
    wp.wave_spec = core::ini::get_int("Render", "WaterWaveSun", 60) / 100.0f;
    wp.wave_sharp = static_cast<float>((std::max)(1, core::ini::get_int("Render", "WaterWaveSharp", 150)));
    const bool crisp = _stricmp(core::ini::get_str("Render", "TextureFilter", "filtered").c_str(), "point") == 0;
    wp.wave_crisp = crisp;
    wp.lamp = (std::max)(0, core::ini::get_int("Render", "WaterLamp", 100)) / 100.0f;
    wp.haze = std::clamp(core::ini::get_int("Render", "WaterHaze", 0), 0, 100) / 100.0f;
    wp.sheen = (std::max)(0, core::ini::get_int("Render", "WaterSheen", 35)) / 100.0f;
    wp.wave_fade = static_cast<float>((std::max)(1, core::ini::get_int("Render", "WaterWaveFade", 3000)));
    wp.wave_speed = static_cast<float>(core::ini::get_int("Render", "WaterWaveSpeed", 40));
    // Shore fade (D380): [Render] WaterShore, water depth in world units over which the water fades in (0 = off).
    wp.shore = static_cast<float>((std::max)(0, core::ini::get_int("Render", "WaterShore", 0)));
    // Rain drops (F5.7f2, D372, D373): [Render] WaterRain switch; drop density at the game's full rain (percent of the
    // cells per life), cell side (units), drop life (ms), crest half-width (units), strength (percent peak tilt).
    wp.rain_on = core::ini::get_int("Render", "WaterRain", 0) != 0 && render_backend::ours();
    wp.rain_density = (std::max)(0, core::ini::get_int("Render", "WaterRainDensity", 50)) / 100.0f;
    wp.rain_cell = static_cast<float>((std::max)(8, core::ini::get_int("Render", "WaterRainCell", 96)));
    wp.rain_life = (std::max)(100, core::ini::get_int("Render", "WaterRainLife", 900)) / 1000.0f;
    wp.rain_width = static_cast<float>((std::max)(1, core::ini::get_int("Render", "WaterRainWidth", 3)));
    wp.rain_strength = (std::max)(0, core::ini::get_int("Render", "WaterRainStrength", 100)) / 100.0f;
    wp.on = g_clear_on || wp.depth_view || g_planar || g_waves_on || wp.shore > 0 || wp.rain_on;
    wp.planar = g_refl_mode == 1, wp.sky = g_refl_mode == 2;
    wp.f0 = core::ini::get_int("Debug", "WaterF0", 2) / 100.0f;
    wp.fresnel = core::ini::get_int("Debug", "WaterFresnel", 1) != 0;
    wp.merge = core::ini::get_int("Debug", "WaterMerge", 1) != 0;
    wp.unfog = core::ini::get_int("Render", "WaterUnfog", 1) != 0;
    ddraw11::set_water_params(wp);
    ddraw11::set_water_classifier(&classify_water);
    CORE_LOG("water_draw: reflection %s, strength %.2f, f0 %.2f%s",
             refl_name(g_refl_mode), g_planar_strength, wp.f0, wp.fresnel ? "" : ", Fresnel off");
    CORE_LOG("water_draw: waves %s, strength ocean %d%% other %d%%, size ocean %d other %d, bend %.0f px, shade %.2f, "
             "sun %.2f sharp %.0f, fade %.0f, speed %.0f", g_waves_on ? "on" : "off", g_wave_ocean, g_wave_other,
             g_wave_size_ocean, g_wave_size_other, wp.wave_bend, wp.wave_shade, wp.wave_spec, wp.wave_sharp,
             wp.wave_fade, wp.wave_speed);
    CORE_LOG("water_draw: wave style %s, relief %.2f, tint %.2f, glow %.2f, ripple %.2f, sky %.2f, cell %.1f, "
             "plain ocean %d%% other %d%%", wp.wave_style ? "new" : "old",
             wp.wave_relief, wp.wave_tint, wp.wave_glow, wp.wave_ripple, wp.wave_sky, wp.wave_cell, g_wave_plain_ocean,
             g_wave_plain_other);
    CORE_LOG("water_draw: cell %.1f, cells %s", wp.wave_cell, crisp ? "crisp" : "smooth");
    CORE_LOG("water_draw: closed maps: lamps %.2f sheen %.2f; haze %.2f", wp.lamp, wp.sheen, wp.haze);
    CORE_LOG("water_draw: rain drops %s, density %.2f, cell %.0f, life %.2f s, width %.0f, strength %.2f",
             wp.rain_on ? "on" : "off", wp.rain_density, wp.rain_cell, wp.rain_life, wp.rain_width, wp.rain_strength);
    CORE_LOG("water_draw: shore fade %s (%.0f units)", wp.shore > 0 ? "on" : "off", wp.shore);
    CORE_LOG("water_draw: see-through %s, clear ocean %.2f other %.2f, opaque depth ocean %.0f other %.0f%s",
             g_clear_on ? "on" : "off", g_clear_ocean, g_clear_other, g_depth_ocean, g_depth_other,
             wp.depth_view ? ", depth view (debug)" : "");
    const std::string wk = core::meters::test_key("WaterKey", "L");
    if (wp.on && core::watch_hotkey(core::parse_hotkey(wk.c_str()), &on_water_key))
      CORE_LOG("water_draw: %s toggles the water effects", wk.c_str());
  }
  // Shadows (F5.3b2): [Render] switch and strengths in percent (D162; default off, D171); tuning in tenths under [Debug].
  g_shadow.on = core::ini::get_int("Render", "Shadows", 1) != 0;
  // World shadows on characters (F5.3c2, D184): part of Shadows; [Debug] CharShadow=0 turns this part off (A/B).
  g_shadow.chars = g_shadow.on && core::ini::get_int("Debug", "CharShadow", 1) != 0;
  // Characters shade characters (F5.5, D185): part of the shadows on characters; [Debug] CharOnChar=0 for A/B.
  g_shadow.char_casters = core::ini::get_int("Debug", "CharOnChar", 1) != 0;
  // Props cast (F5.5, D203-D205): static prop layer, part of Shadows.
  g_props_on = g_shadow.on && core::ini::get_int("Render", "PropShadows", 1) != 0;
  g_shadow.props = g_props_on && core::ini::get_int("Debug", "PropLookup", 1) != 0;  // 0: layer drawn, never read
  g_static_half[0] = static_cast<float>(core::ini::get_int("Debug", "PropNearHalf", 1024));
  g_static_half[1] = static_cast<float>(core::ini::get_int("Debug", "PropFarHalf", 4096));
  g_static_half[2] = static_cast<float>(core::ini::get_int("Debug", "PropHillsHalf", 16384));
  g_hills_props = core::ini::get_int("Debug", "PropHillsProps", 0) != 0;
  // Far shadows (F5.6e, D280-D284): far characters + hills cascade, on by default (D283).
  g_far_on = g_props_on && core::ini::get_int("Render", "FarShadows", 1) != 0;
  g_far_every = static_cast<uint32_t>((std::max)(1, core::ini::get_int("Debug", "FarEvery", 8)));
  g_far_half = static_cast<float>(core::ini::get_int("Debug", "FarHalf", 160));
  g_far_margin = static_cast<float>(core::ini::get_int("Debug", "FarMargin", 600));
  g_far_receive = core::ini::get_int("Debug", "FarReceive", 1) != 0;
  g_far_group = static_cast<float>(core::ini::get_int("Debug", "FarGroup", 1500));
  g_far_lod = core::ini::get_int("Debug", "FarLod", 1) != 0;
  g_tile_seen = core::ini::get_int("Debug", "TileSeen", 1) != 0;
  g_tile_near = static_cast<float>(core::ini::get_int("Debug", "TileNear", 600));
  g_far_seen = static_cast<uint32_t>((std::max)(0, core::ini::get_int("Debug", "FarSeen", 30)));
  g_far_group_max = static_cast<size_t>((std::max)(1, core::ini::get_int("Debug", "FarGroupMax", 4)));
  g_static_dist = static_cast<float>(core::ini::get_int("Debug", "PropDistance", 4000));
  g_static_rise = static_cast<float>(core::ini::get_int("Debug", "PropRise", 1500));
  g_static_margin = static_cast<float>(core::ini::get_int("Debug", "PropMargin", 600));
  g_list_log = core::ini::get_int("Debug", "StaticListLog", 0);
  g_static_fade = core::ini::get_int("Debug", "StaticFade", 1) != 0;
  ddraw11::set_static_fade(g_static_fade);
  ddraw11::set_baked_floor(core::ini::get_int("Debug", "BakedFloor", 1) != 0);
  {
    const std::string f = core::ini::get_str("Debug", "StaticForce", "");
    unsigned p = 0;
    int c = -1;
    float sh = 0;
    if (std::sscanf(f.c_str(), "%u:%d:%f", &p, &c, &sh) == 3 && c >= 0 && c < ddraw11::kStaticCascades)
      g_force_pass = p, g_force_c = c, g_force_shift = sh;
  }
  g_prop_receive = core::ini::get_int("Debug", "PropReceive", 1) != 0;
  ddraw11::set_share_log(core::ini::get_int("Debug", "ShareLog", 0));
  ddraw11::set_hidden_every(core::ini::get_int("Debug", "HiddenEvery", 0));  // F5.5d hidden-work meter
  ddraw11::set_poly_cache(core::ini::get_int("Debug", "PolyCache", 1) != 0);
  ddraw11::set_world_normal_gpu(core::ini::get_int("Debug", "WorldNormalGpu", 1) != 0);
  if (g_shadow.chars) {
    const std::string ck = core::meters::test_key("CharShadowKey", "Num.");
    if (core::watch_hotkey(core::parse_hotkey(ck.c_str()), &on_chars_key)) {
      std::snprintf(g_chars_key, sizeof g_chars_key, "%s", ck.c_str());
      CORE_LOG("char_shadow: %s toggles shadows on characters", ck.c_str());
    }
  }
  g_model_ground = core::ini::get_int("Render", "ModelShade", 1) != 0;
  g_shadow.model_ground = g_model_ground != 0;
  ddraw11::set_bind_cache(core::ini::get_int("Debug", "BindCache", 1) != 0);
  ddraw11::set_edge_fill(core::ini::get_int("Debug", "EdgeFill", 1) != 0);
  ddraw11::set_draw_batch(core::ini::get_int("Debug", "DrawBatch", 1) != 0);  // F5.6h
  ddraw11::set_ia_cache(core::ini::get_int("Debug", "IaCache", 1) != 0);
  ddraw11::set_track_skip(core::ini::get_int("Debug", "TrackSkip", 1) != 0);
  g_regions_n = core::ini::get_int("Debug", "SunRegions", 64) <= 16 ? 16 : 64;
  g_shadow.ndl_fade = static_cast<float>(core::ini::get_int("Debug", "ShadowNdlFade", 0));  // 4 = before F5.6b1 (ShadowParams::ndl_fade)
  g_shadow.cut = core::ini::get_int("Debug", "ShadowCut", 0);  // cost test bits (ddraw11.h ShadowParams::cut)
  // Roofed casters (F5.6j1, D496): characters and props under a roof or ceiling cast no sun shadow (cut bit 8);
  // [Render] IndoorSunShadows=1 keeps the D156/D346 stand-in.
  if (!core::ini::get_int("Render", "IndoorSunShadows", 0)) g_shadow.cut |= 8;
  CORE_LOG("sun_map: roofed casters %s ([Render] IndoorSunShadows)", (g_shadow.cut & 8) ? "cast no sun shadow" : "cast (stand-in)");
  if (g_shadow.chars) {
    const std::string mk = core::meters::test_key("ModelShadeKey", "F6");
    if (core::watch_hotkey(core::parse_hotkey(mk.c_str()), &on_model_key))
      CORE_LOG("char_shadow: %s toggles models in shade like the ground (now %s)", mk.c_str(), g_model_ground ? "on" : "off");
  }
  g_strength_day = core::ini::get_int("Render", "ShadowStrength", 60) / 100.0f;
  // Night shadows 75% of the day's (D276; was 60 = day, D178).
  g_strength_night = core::ini::get_int("Render", "ShadowNight", 45) / 100.0f;
  g_strength_moon = core::ini::get_int("Render", "ShadowMoon", 30) / 100.0f;
  g_shadow.step_texels = core::ini::get_int("Debug", "ShadowStep10", 15) / 10.0f;
  g_shadow.bias = core::ini::get_int("Debug", "ShadowBias10", 15) / 10.0f;
  g_shadow.normal_offset = core::ini::get_int("Debug", "ShadowOffset10", 25) / 10.0f;
  g_view = core::ini::get_int("Debug", "ShadowView", 0) != 0;
  g_shadow.view = g_view != 0;
  const std::string vk = core::meters::test_key("ShadowViewKey", "Num-");
  if (core::watch_hotkey(core::parse_hotkey(vk.c_str()), &on_view_key))
    CORE_LOG("sun_map: %s toggles the shadow-only view (now %s)", vk.c_str(), g_view ? "on" : "off");
  ddraw11::set_shadow_params(g_shadow);
  g_meter_only = !g_shadow.on && !g_debug;
  g_ready = matches(kCreateObject, kCreateObjectBytes, sizeof kCreateObjectBytes) &&
            matches(kSetPosRot, kSetPosRotBytes, sizeof kSetPosRotBytes) &&
            matches(kSetCameraRect, kSetCameraRectBytes, sizeof kSetCameraRectBytes) &&
            matches(kSetCameraFov, kSetCameraFovBytes, sizeof kSetCameraFovBytes) &&
            matches(kRenderObjects, kRenderObjectsBytes, sizeof kRenderObjectsBytes);
  if (!g_ready) {
    CORE_LOG("sun_objects: skipped (engine functions do not match)");
    return;
  }
  core::hook::install(kRenderCamera, kRenderCameraBytes, reinterpret_cast<void*>(&render_camera_detour),
                      reinterpret_cast<void**>(&g_render_camera_orig), "render_camera (sun_objects)");
  render_attach::on_swap(nullptr, &after_swap);
  fps_drops::install();
  render_attach::on_context(&on_context);
  render_attach::on_attach(&on_flush_attach);  // object receivers (F5.3b5, shadows on) + vis_cost meter
  render_attach::on_term(&on_flush_term);
  render_attach::install();
  CORE_LOG("sun_objects: map %d, rect %d, tile distance %.0f half %.0f radius %.0f, delay %u every %u; shadows %s day %.2f "
           "night %.2f%s", kMapSize, kLogical, g_tile_dist, g_tile_half, g_radius, g_delay, g_every,
           g_shadow.on ? "on" : "off", g_strength_day, g_strength_night, g_debug ? "; debug images" : "");
  CORE_LOG("far_shadows: %s; hills cascade half %.0f (props %s), every %u passes, camera half %.0f, margin %.0f, "
           "receivers %s", g_far_on ? "on" : "off", g_static_half[2], g_hills_props ? "on" : "off", g_far_every,
           g_far_half, g_far_margin, g_far_receive ? "on" : "off");
}

}  // namespace mm9r::sun_view
