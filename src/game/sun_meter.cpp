#include "game/sun_meter.h"

#include <windows.h>

#include <cfloat>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/ini.h"
#include "core/log.h"
#include "game/render_attach.h"

namespace mm9r::sun_meter {
namespace {

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// world_geo reads ~100 k pointers: one VirtualQuery per committed region instead of per read.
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

template <class T>
T rd(const uint8_t* p, size_t off) {
  T v{};
  std::memcpy(&v, p + off, sizeof v);
  return v;
}

// ---- sun ----
// lithtech.exe RenderStruct (g_Render, passed to RenderDLLSetup): d3d.ren 0x10078ca4 reads the sun direction at
// +0x130 and the color at +0x13c (effects.md); 0x406873 writes the direction (normalized), 0x4068e5 reads +0x148.
constexpr uintptr_t kRenderStruct = 0x49dd40;
constexpr size_t kSunDir = 0x130, kSunColor = 0x13c, kSunExtra = 0x148;
// cshell.dll clock object pointer (0x100d9f40; read at 0x100a7240), raw dwords +0x30..+0x48 (0x100549d0).
constexpr uintptr_t kClockPtrRva = 0xd9f40;
constexpr size_t kClockRaw = 0x30, kClockRawCount = 7;

// Test clock (F5.6b1, write): [Debug] ClockHour (0..23, -1 off) and ClockMinute set the game clock once at the first
// scene after each world load, as the game's own advance leaves it: raw hour +0x38, minute +0x34, second +0x30, then
// cshell 0x10054990 rebuilds total seconds +0x28 (sun_lighting.md). Only when that function's bytes match.
constexpr uintptr_t kClockTotalRva = 0x54990;
constexpr uint8_t kClockTotalHead[16] = {0x8b, 0x41, 0x44, 0x8b, 0x51, 0x40, 0x8d, 0x04,
                                         0x40, 0x8d, 0x04, 0x82, 0x8d, 0x14, 0xc5, 0x00};
int g_set_hour = -1, g_set_min = 0;

void set_clock(HMODULE cs, uint8_t* clock) {
  if (g_set_hour < 0) return;
  const uint8_t* fn = reinterpret_cast<const uint8_t*>(cs) + kClockTotalRva;
  if (!readable(fn, sizeof kClockTotalHead) || std::memcmp(fn, kClockTotalHead, sizeof kClockTotalHead) != 0) {
    CORE_LOG("sun:   test clock refused: cshell 0x10054990 bytes differ");
    g_set_hour = -1;
    return;
  }
  const int32_t h = g_set_hour, m = g_set_min, s0 = 0;
  std::memcpy(clock + 0x38, &h, 4);
  std::memcpy(clock + 0x34, &m, 4);
  std::memcpy(clock + 0x30, &s0, 4);
  reinterpret_cast<void(__fastcall*)(uint8_t*)>(const_cast<uint8_t*>(fn))(clock);
  CORE_LOG("sun:   test clock set to %02d:%02d (total %u)", h, m, rd<uint32_t>(clock, 0x28));
}

uint32_t g_every = 600;
uint32_t g_next = 0;      // scene count at which the next line is due
bool g_world_new = true;  // a context was created since the last line
uint32_t g_lines = 0;

void vec_text(char* out, size_t n, const uint8_t* p) {
  if (!readable(p, 12)) {
    std::snprintf(out, n, "?");
    return;
  }
  std::snprintf(out, n, "%.3f %.3f %.3f", rd<float>(p, 0), rd<float>(p, 4), rd<float>(p, 8));
}

void on_scene(uint8_t* sd) {
  const uint32_t scene = render_attach::scenes();
  if (!g_world_new && scene < g_next) return;
  if (g_lines >= 2000) return;
  ++g_lines;
  const bool first = g_world_new;
  g_world_new = false;
  g_next = scene + g_every;

  const auto* rs = reinterpret_cast<const uint8_t*>(kRenderStruct);
  char dir[64], col[64], s1c[64], s28[64], s38[64], s44[64], s50[64];
  vec_text(dir, sizeof dir, rs + kSunDir);
  vec_text(col, sizeof col, rs + kSunColor);
  const float extra = readable(rs + kSunExtra, 4) ? rd<float>(rs, kSunExtra) : -1.0f;
  const bool sd_ok = readable(sd, 0x5c);
  vec_text(s1c, sizeof s1c, sd_ok ? sd + 0x1c : nullptr);
  vec_text(s28, sizeof s28, sd_ok ? sd + 0x28 : nullptr);
  vec_text(s38, sizeof s38, sd_ok ? sd + 0x38 : nullptr);
  vec_text(s44, sizeof s44, sd_ok ? sd + 0x44 : nullptr);
  vec_text(s50, sizeof s50, sd_ok ? sd + 0x50 : nullptr);
  CORE_LOG("sun: scene %u%s engine dir %s color %s extra %.3f | scene light 1c %s 28 %s 38 %s 44 %s scale %s", scene,
           first ? " (world start)" : "", dir, col, extra, s1c, s28, s38, s44, s50);

  HMODULE cs = GetModuleHandleA("cshell.dll");
  const uint8_t* clock = nullptr;
  if (cs) {
    const uint8_t* slot = reinterpret_cast<const uint8_t*>(cs) + kClockPtrRva;
    if (readable(slot, 4)) clock = rd<const uint8_t*>(slot, 0);
  }
  if (!readable(clock, kClockRaw + 4 * kClockRawCount)) {
    CORE_LOG("sun:   clock not readable (cshell %p, clock %p)", static_cast<void*>(cs), static_cast<const void*>(clock));
    return;
  }
  if (first) set_clock(cs, const_cast<uint8_t*>(clock));
  int32_t v[kClockRawCount];
  std::memcpy(v, clock + kClockRaw, sizeof v);
  CORE_LOG("sun:   clock raw %d %d %d %d %d %d %d (sec min hour day month year pm?)", v[0], v[1], v[2], v[3], v[4],
           v[5], v[6]);
}

// ---- world_geo ----
// Main world (RenderContextInit +0): +0x194 world model pointers, +0x198 count; each world model +4 = BSP.
// BSP: +0xa0 polygon pointers, +0xa4 count; polygon +0x14 flags (word), +0x50 vertex count (word), +0x54 vertex
// entries of 0x18 bytes whose first dword points at the position (3 floats) (lithtech 0x422287, d3d.ren 0x100607d0).
constexpr size_t kWorldModels = 0x194, kWorldModelCount = 0x198, kBsp = 4;
constexpr size_t kPolys = 0xa0, kPolyCount = 0xa4, kPolyFlags = 0x14, kPolyVerts = 0x50, kPolyVert0 = 0x54;
constexpr size_t kVertStride = 0x18;

struct Box {
  float lo[3] = {FLT_MAX, FLT_MAX, FLT_MAX}, hi[3] = {-FLT_MAX, -FLT_MAX, -FLT_MAX};
  void add(const float* p) {
    for (int i = 0; i < 3; ++i) {
      if (p[i] < lo[i]) lo[i] = p[i];
      if (p[i] > hi[i]) hi[i] = p[i];
    }
  }
};

void on_context(uint8_t* init, uint8_t* ctx) {
  const uint8_t* world = readable(init, 4) ? rd<const uint8_t*>(init, 0) : nullptr;
  if (!readable(world, kWorldModelCount + 4)) {
    CORE_LOG("world_geo: context %p, world %p not readable", static_cast<void*>(ctx), static_cast<const void*>(world));
    return;
  }
  const uint32_t models = rd<uint32_t>(world, kWorldModelCount);
  const uint8_t* list = rd<const uint8_t*>(world, kWorldModels);
  const LARGE_INTEGER t0 = [] { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t; }();
  uint64_t polys = 0, verts = 0, tris = 0, bad = 0;
  Box all;
  RegionCache rc;
  auto readable = [&rc](const void* p, size_t n) { return rc.ok(p, n); };
  if (models > 100000 || !readable(list, models * 4)) {
    CORE_LOG("world_geo: world %p model list %p count %u not readable", static_cast<const void*>(world),
             static_cast<const void*>(list), models);
    return;
  }
  for (uint32_t m = 0; m < models; ++m) {
    const uint8_t* wm = rd<const uint8_t*>(list, m * 4);
    const uint8_t* bsp = readable(wm, kBsp + 4) ? rd<const uint8_t*>(wm, kBsp) : nullptr;
    if (!readable(bsp, kPolyCount + 4)) {
      ++bad;
      continue;
    }
    const uint32_t np = rd<uint32_t>(bsp, kPolyCount);
    const uint8_t* pl = rd<const uint8_t*>(bsp, kPolys);
    if (np > 1000000 || !readable(pl, np * 4)) {
      ++bad;
      continue;
    }
    uint64_t mv = 0, mt = 0;
    uint32_t flag_or = 0, max_n = 0;
    Box box;
    for (uint32_t i = 0; i < np; ++i) {
      const uint8_t* poly = rd<const uint8_t*>(pl, i * 4);
      if (!readable(poly, kPolyVert0)) {
        ++bad;
        continue;
      }
      const uint16_t n = rd<uint16_t>(poly, kPolyVerts);
      flag_or |= rd<uint16_t>(poly, kPolyFlags);
      if (n > max_n) max_n = n;
      if (!readable(poly + kPolyVert0, size_t(n) * kVertStride)) {
        ++bad;
        continue;
      }
      for (uint16_t k = 0; k < n; ++k) {
        const float* pos = rd<const float*>(poly, kPolyVert0 + k * kVertStride);
        if (!readable(pos, 12)) {
          ++bad;
          continue;
        }
        box.add(pos);
        all.add(pos);
      }
      mv += n;
      if (n >= 3) mt += n - 2;
    }
    polys += np;
    verts += mv;
    tris += mt;
    if (m < 64 || np >= 100)
      CORE_LOG("world_geo:   model %u bsp %p polys %u verts %llu tris %llu max_verts %u flags_or %04x box %.0f %.0f "
               "%.0f .. %.0f %.0f %.0f",
               m, static_cast<const void*>(bsp), np, static_cast<unsigned long long>(mv),
               static_cast<unsigned long long>(mt), max_n, flag_or, box.lo[0], box.lo[1], box.lo[2], box.hi[0],
               box.hi[1], box.hi[2]);
  }
  LARGE_INTEGER t1, f;
  QueryPerformanceCounter(&t1);
  QueryPerformanceFrequency(&f);
  CORE_LOG("world_geo: world %p models %u polys %llu verts %llu tris %llu unreadable %llu box %.0f %.0f %.0f .. %.0f "
           "%.0f %.0f walk %.2f ms",
           static_cast<const void*>(world), models, static_cast<unsigned long long>(polys),
           static_cast<unsigned long long>(verts), static_cast<unsigned long long>(tris),
           static_cast<unsigned long long>(bad), all.lo[0], all.lo[1], all.lo[2], all.hi[0], all.hi[1], all.hi[2],
           double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart));
}

void on_context_mark(uint8_t*, uint8_t*) { g_world_new = true; }

// ---- object_list ----
// Client manager pointer (lithtech 0x494ac0, passed to the scene builder 0x40f232 by RenderObjects 0x407e8d). Its
// object manager sits at +0x1f4 (0x40f522 -> om_CreateObject 0x44be10); per object type t (0..10) a list header at
// om + (t + 0x22) * 0x10: +0 count, +4 sentinel link (next +0, prev +4). Each object links at +0x7c (next, prev,
// data at +0x84 = the object; caster_class logs obj84 == obj). Object: +0x88 flags, +0xb8 id (word, 0xffff = local),
// +0xbc type (byte; 1 = model), +0x16c position (0x44aff4), model objects +0x1cc model data (0x41ae6d; +4 name).
constexpr uintptr_t kClientMgrPtr = 0x494ac0;
constexpr size_t kObjMgr = 0x1f4, kListBase = 0x22 * 0x10, kListStride = 0x10, kTypes = 11;
constexpr size_t kLink = 0x7c, kFlags = 0x88, kId = 0xb8, kType = 0xbc, kPos = 0x16c, kModelData = 0x1cc;
constexpr size_t kMdNodes = 0x78, kMdPieces = 0x3c, kMdVerts = 0x64, kMdAnims = 0x16c, kMdChildren = 0x1d0;

uint32_t g_obj_every = 600;
uint32_t g_obj_delay = 120;     // scenes after a world load before the first listing (objects arrive by packets)
uint32_t g_obj_due = 0;         // scene of the next listing, 0 = waiting for a world load
bool g_obj_world_new = false;
uint32_t g_obj_lines = 0;
bool g_obj_broken = false;
uint32_t g_dump_ids[8] = {};  // [Debug] ObjectDumpIds: model ids whose object bytes are dumped at each listing (G4a)
size_t g_dump_count = 0;
constexpr size_t kDumpBytes = 0x400;

void dump_object(uint32_t scene, unsigned id, const uint8_t* obj) {
  if (!readable(obj, kDumpBytes)) return;
  for (size_t off = 0; off < kDumpBytes; off += 0x40) {
    char hex[0x40 * 2 + 1];
    for (size_t i = 0; i < 0x40; ++i) std::snprintf(hex + i * 2, 3, "%02x", obj[off + i]);
    CORE_LOG("object_dump: scene %u id %u +%03x %s", scene, id, unsigned(off), hex);
  }
}

void list_objects(uint32_t scene) {
  const uint8_t* slot = reinterpret_cast<const uint8_t*>(kClientMgrPtr);
  const uint8_t* cm = readable(slot, 4) ? rd<const uint8_t*>(slot, 0) : nullptr;
  if (!readable(cm, kObjMgr + kListBase + kListStride * kTypes)) {
    CORE_LOG("object_list: scene %u client manager %p not readable", scene, static_cast<const void*>(cm));
    return;
  }
  const uint8_t* om = cm + kObjMgr;
  uint32_t counts[kTypes] = {}, walked[kTypes] = {};
  uint32_t chars = 0, props = 0, bad = 0;
  char line_counts[160];
  size_t used = 0;
  for (size_t t = 0; t < kTypes; ++t) {
    const uint8_t* head = om + kListBase + kListStride * t;
    counts[t] = rd<uint32_t>(head, 0);
    const uint8_t* sentinel = head + 4;
    const uint8_t* link = rd<const uint8_t*>(sentinel, 0);
    while (link != sentinel && walked[t] < 4096) {
      if (!readable(link, 12)) { ++bad; break; }
      const uint8_t* obj = rd<const uint8_t*>(link, 8);
      if (obj != link - kLink || !readable(obj, kModelData + 4) || rd<uint8_t>(obj, kType) != t) { ++bad; break; }
      ++walked[t];
      if (t == 1) {
        const uint8_t* md = rd<const uint8_t*>(obj, kModelData);
        const bool md_ok = readable(md, kMdChildren + 4);
        const uint32_t nodes = md_ok ? rd<uint32_t>(md, kMdNodes) : 0, anims = md_ok ? rd<uint32_t>(md, kMdAnims) : 0;
        const bool is_char = nodes >= 20 && anims >= 8;  // class rule (sun_lighting.md, run f53a2_m1)
        (is_char ? chars : props) += 1;
        const char* name = "?";
        if (md_ok && readable(rd<const char*>(md, 4), 1)) name = rd<const char*>(md, 4);
        for (size_t d = 0; d < g_dump_count; ++d)
          if (g_dump_ids[d] == rd<uint16_t>(obj, kId)) dump_object(scene, g_dump_ids[d], obj);
        if (g_obj_lines < 3000) {
          ++g_obj_lines;
          CORE_LOG("object_list:   id %u obj %p flags %08x pos %.0f %.0f %.0f \"%s\" nodes %u pieces %u verts %u anims "
                   "%u children %u class %s",
                   unsigned(rd<uint16_t>(obj, kId)), static_cast<const void*>(obj), rd<uint32_t>(obj, kFlags),
                   rd<float>(obj, kPos), rd<float>(obj, kPos + 4), rd<float>(obj, kPos + 8), name, nodes,
                   md_ok ? rd<uint32_t>(md, kMdPieces) : 0, md_ok ? rd<uint32_t>(md, kMdVerts) : 0, anims,
                   md_ok ? rd<uint32_t>(md, kMdChildren) : 0, is_char ? "char" : "prop");
        }
      }
      link = rd<const uint8_t*>(link, 0);
    }
    used += std::snprintf(line_counts + used, sizeof line_counts - used, " %u/%u", walked[t], counts[t]);
  }
  bool match = bad == 0;
  for (size_t t = 0; t < kTypes; ++t) match = match && walked[t] == counts[t];
  CORE_LOG("object_list: scene %u client manager %p walked/count per type 0..10:%s models %u chars %u props %u "
           "layout %s",
           scene, static_cast<const void*>(cm), line_counts, walked[1], chars, props, match ? "ok" : "MISMATCH");
  if (!match) g_obj_broken = true;  // stop reading memory we no longer understand
}

void on_scene_objects(uint8_t*) {
  if (g_obj_broken) return;
  const uint32_t scene = render_attach::scenes();
  if (g_obj_world_new) {
    g_obj_world_new = false;
    g_obj_due = scene + g_obj_delay;
    if (g_obj_delay) return;
  }
  if (!g_obj_due || scene < g_obj_due) return;
  g_obj_due = scene + g_obj_every;
  list_objects(scene);
}

void on_context_objects(uint8_t*, uint8_t*) { g_obj_world_new = true; }

}  // namespace

void install_sun() {
  g_every = static_cast<uint32_t>(core::ini::get_int("Debug", "SunEvery", 600));
  if (!g_every) g_every = 1;
  g_set_hour = core::ini::get_int("Debug", "ClockHour", -1);
  g_set_min = core::ini::get_int("Debug", "ClockMinute", 0);
  if (g_set_hour > 23) g_set_hour = -1;
  if (g_set_min < 0 || g_set_min > 59) g_set_min = 0;
  render_attach::on_scene(&on_scene);
  render_attach::on_context(&on_context_mark);
  render_attach::install();
}

void install_object_list() {
  g_obj_every = static_cast<uint32_t>(core::ini::get_int("Debug", "ObjectListEvery", 600));
  if (!g_obj_every) g_obj_every = 1;
  // Scenes after a world load before the first listing; 0 lists the first scene (dead monsters on load, G4a).
  const int delay = core::ini::get_int("Debug", "ObjectListDelay", 120);
  g_obj_delay = delay < 0 ? 0u : static_cast<uint32_t>(delay);
  const std::string ids = core::ini::get_str("Debug", "ObjectDumpIds", "");
  for (const char* c = ids.c_str(); *c && g_dump_count < 8;) {
    char* end = nullptr;
    const unsigned long v = std::strtoul(c, &end, 10);
    if (end == c) { ++c; continue; }
    g_dump_ids[g_dump_count++] = static_cast<uint32_t>(v);
    c = end;
  }
  render_attach::on_scene(&on_scene_objects);
  render_attach::on_context(&on_context_objects);
  render_attach::install();
}

void install_world_geo() {
  render_attach::on_context(&on_context);
  render_attach::install();
}

}  // namespace mm9r::sun_meter
