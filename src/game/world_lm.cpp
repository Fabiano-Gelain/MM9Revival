#include "game/world_lm.h"

#include <windows.h>
#include <ddraw.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "core/log.h"
#include "game/render_attach.h"

namespace mm9r::world_lm {
namespace {

// Main world (CreateContext init +0): +0x100 lightmap grid size (float, d3d.ren 0x10060378), +0x194 world model
// pointers, +0x198 count; world model +4 = BSP; BSP +0xa0 polygon pointers, +0xa4 count (sun_meter world_geo).
constexpr size_t kGrid = 0x100, kWorldModels = 0x194, kWorldModelCount = 0x198, kBsp = 4;
constexpr size_t kPolys = 0xa0, kPolyCount = 0xa4;
// Polygon (lithtech 0x41ff70 loader, d3d.ren 0x10060378 / 0x1005f8a0): +0x0c light animation refs (4 bytes each),
// +0x10 their count, +0x14 flags (word), +0x28 surface, +0x34 lightmap origin (3 floats), +0x44 lightmap page,
// +0x48 width, +0x49 height, +0x4a page x, +0x4b page y (bytes), +0x50 vertex count (word), +0x54 vertices (0x18
// bytes, first dword -> position).
constexpr size_t kPolyAnims = 0x0c, kPolyAnimCount = 0x10, kPolyFlags = 0x14, kPolySurface = 0x28, kPolyO = 0x34;
constexpr size_t kPolyPage = 0x44, kPolyLmW = 0x48, kPolyVerts = 0x50, kPolyVert0 = 0x54, kVertStride = 0x18;
// Surface (0x48 bytes, vtable 0x4831a8): +0x34 plane (normal 3 floats + distance), +0x38 flags (0x80 lightmap; bits
// 29-31 lightmap axis, lithtech 0x4351bc). Lightmap page (d3d.ren 0x10060134): +0x1c IDirectDrawSurface7, 64x64.
constexpr size_t kSurfPlane = 0x34, kSurfFlags = 0x38, kPageSurface = 0x1c;
constexpr int kPage = 64;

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

std::string g_dir;
uint32_t g_count = 0;

struct PageCopy {
  bool ok = false;
  uint16_t px[kPage * kPage] = {};
};

// Reads one lightmap page back (our ddraw11 keeps the texels in system memory; the GOG wrapper locks too).
bool read_page(IDirectDrawSurface7* s, PageCopy* out) {
  DDSURFACEDESC2 d = {};
  d.dwSize = sizeof d;
  if (FAILED(s->Lock(nullptr, &d, DDLOCK_READONLY | DDLOCK_WAIT, nullptr))) return false;
  const bool fmt16 = d.ddpfPixelFormat.dwRGBBitCount == 16 && d.dwWidth == kPage && d.dwHeight == kPage;
  if (fmt16) {
    for (int y = 0; y < kPage; ++y)
      std::memcpy(out->px + y * kPage, static_cast<const uint8_t*>(d.lpSurface) + y * d.lPitch, kPage * 2);
  }
  s->Unlock(nullptr);
  out->ok = fmt16;
  return fmt16;
}

void put(std::vector<uint8_t>& b, const void* p, size_t n) {
  const auto* c = static_cast<const uint8_t*>(p);
  b.insert(b.end(), c, c + n);
}

template <class T>
void put(std::vector<uint8_t>& b, T v) {
  put(b, &v, sizeof v);
}

// File: "WLM1", u32 models, float grid; then per polygon: u16 model, u16 index, u16 poly flags, u16 vertices,
// u32 surface flags, 4 floats plane, 3 floats origin, u8 w, h, page x, page y, u32 page number (0 = none),
// u32 animation refs + that many u32, vertices x 3 floats, then w*h u16 page texels when the page was read.
void on_context(uint8_t* init, uint8_t*) {
  RegionCache rc;
  const uint8_t* world = rc.ok(init, 4) ? rd<const uint8_t*>(init, 0) : nullptr;
  if (!rc.ok(world, kWorldModelCount + 4)) {
    CORE_LOG("world_lm: world %p not readable", static_cast<const void*>(world));
    return;
  }
  const LARGE_INTEGER t0 = [] { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t; }();
  const uint32_t models = rd<uint32_t>(world, kWorldModelCount);
  const uint8_t* list = rd<const uint8_t*>(world, kWorldModels);
  const float grid = rd<float>(world, kGrid);
  std::vector<uint8_t> b;
  b.reserve(8u << 20);
  put(b, "WLM1", 4);
  put(b, models);
  put(b, grid);
  std::map<const uint8_t*, uint32_t> page_no;
  std::map<uint32_t, PageCopy> pages;
  uint32_t polys = 0, lm = 0, lm_read = 0, bad = 0, page_fail = 0;
  for (uint32_t m = 0; m < models && rc.ok(list + m * 4, 4); ++m) {
    const uint8_t* wm = rd<const uint8_t*>(list, m * 4);
    const uint8_t* bsp = rc.ok(wm, kBsp + 4) ? rd<const uint8_t*>(wm, kBsp) : nullptr;
    if (!rc.ok(bsp, kPolyCount + 4)) {
      ++bad;
      continue;
    }
    const uint32_t np = rd<uint32_t>(bsp, kPolyCount);
    const uint8_t* pl = rd<const uint8_t*>(bsp, kPolys);
    for (uint32_t i = 0; i < np; ++i) {
      const uint8_t* poly = rc.ok(pl + i * 4, 4) ? rd<const uint8_t*>(pl, i * 4) : nullptr;
      if (!rc.ok(poly, kPolyVert0)) {
        ++bad;
        continue;
      }
      const uint16_t nv = rd<uint16_t>(poly, kPolyVerts);
      const uint8_t* surf = rd<const uint8_t*>(poly, kPolySurface);
      const uint32_t nanim = rd<uint32_t>(poly, kPolyAnimCount);
      const uint8_t* anims = rd<const uint8_t*>(poly, kPolyAnims);
      const bool anims_ok = nanim <= 64 && (!nanim || rc.ok(anims, nanim * 4));
      if (!rc.ok(surf, kSurfFlags + 4) || !rc.ok(poly + kPolyVert0, size_t(nv) * kVertStride) || !anims_ok) {
        ++bad;
        continue;
      }
      const uint8_t* plane = rd<const uint8_t*>(surf, kSurfPlane);
      float pl4[4] = {};
      if (rc.ok(plane, 16)) std::memcpy(pl4, plane, 16);
      const uint32_t sflags = rd<uint32_t>(surf, kSurfFlags);
      uint8_t lmwh[4];
      std::memcpy(lmwh, poly + kPolyLmW, 4);
      const uint8_t* page = rd<const uint8_t*>(poly, kPolyPage);
      uint32_t pno = 0;
      PageCopy* pc = nullptr;
      if ((sflags & 0x80) && page && rc.ok(page, kPageSurface + 4)) {
        auto it = page_no.find(page);
        if (it == page_no.end()) {
          pno = static_cast<uint32_t>(page_no.size() + 1);
          page_no[page] = pno;
          auto* s = rd<IDirectDrawSurface7*>(page, kPageSurface);
          if (!s || !read_page(s, &pages[pno])) ++page_fail;
        } else {
          pno = it->second;
        }
        pc = &pages[pno];
      }
      put(b, static_cast<uint16_t>(m));
      put(b, static_cast<uint16_t>(i));
      put(b, rd<uint16_t>(poly, kPolyFlags));
      put(b, nv);
      put(b, sflags);
      put(b, pl4, 16);
      put(b, poly + kPolyO, 12);
      put(b, lmwh, 4);
      put(b, pno);
      put(b, nanim);
      if (nanim) put(b, anims, nanim * 4);
      for (uint16_t k = 0; k < nv; ++k) {
        const float* pos = rd<const float*>(poly, kPolyVert0 + k * kVertStride);
        float p3[3] = {};
        if (rc.ok(pos, 12)) std::memcpy(p3, pos, 12);
        put(b, p3, 12);
      }
      if (pc) {
        ++lm;
        const int w = lmwh[0], h = lmwh[1], x0 = lmwh[2], y0 = lmwh[3];
        const bool in = pc->ok && x0 + w <= kPage && y0 + h <= kPage;
        for (int y = 0; y < h; ++y)
          for (int x = 0; x < w; ++x) put(b, in ? pc->px[(y0 + y) * kPage + x0 + x] : uint16_t(0xffff));
        if (in) ++lm_read;
      }
      ++polys;
    }
  }
  char path[MAX_PATH * 2];
  std::snprintf(path, sizeof path, "%s\\world_lm_%u.bin", g_dir.c_str(), g_count++);
  bool wrote = false;
  if (FILE* f = std::fopen(path, "wb")) {
    wrote = std::fwrite(b.data(), 1, b.size(), f) == b.size();
    std::fclose(f);
  }
  LARGE_INTEGER t1, fq;
  QueryPerformanceCounter(&t1);
  QueryPerformanceFrequency(&fq);
  CORE_LOG("world_lm: %s %s (%zu bytes): grid %.1f models %u polys %u lightmapped %u texels read %u pages %zu "
           "page read failures %u unreadable %u, %.1f ms",
           wrote ? "wrote" : "FAILED to write", path, b.size(), grid, models, polys, lm, lm_read, page_no.size(),
           page_fail, bad, double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(fq.QuadPart));
}

}  // namespace

void install() {
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (wchar_t* slash = wcsrchr(exe, L'\\')) *slash = 0;
  const std::wstring wdir = std::wstring(exe) + L"\\mm9revival";
  char dir[MAX_PATH * 2];
  WideCharToMultiByte(CP_ACP, 0, wdir.c_str(), -1, dir, sizeof(dir), nullptr, nullptr);
  g_dir = dir;
  render_attach::on_context(&on_context);
  render_attach::install();
}

}  // namespace mm9r::world_lm
