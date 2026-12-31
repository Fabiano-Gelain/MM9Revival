#include "game/full_detail.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_set>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/meters.h"
#include "game/render_attach.h"

namespace mm9r::full_detail {
namespace {

// d3d.ren RVAs from image base 0x10000000 (relocated at run time: module base + RVA), decompile 0x10076154.
// Far test: `mov edx,[edi+0xc]; fld [edx+0xbc]; fld [edx+0xb4]` with the squared distance on the FPU stack. The patch
// pops the distance and jumps to the full-alpha branch (0x1007630b: alpha = object +0x97, then 0x1007637b), so
// neither the cut (0x1007831a), the fade, nor the reversed test (0x10078494) is reached. edx is not read on that path
// (next write 0x100763af).
constexpr uintptr_t kFarRva = 0x762db;
constexpr uint8_t kFarBytes[] = {0x8b, 0x57, 0x0c, 0xd9, 0x82, 0xbc, 0x00, 0x00, 0x00, 0xd9, 0x82, 0xb4};
constexpr uint8_t kFarPatch[] = {0xdd, 0xd8, 0xeb, 0x2c};  // fstp st(0); jmp +0x2c (0x762df -> 0x7630b)
// LOD picker, fastcall (ecx = model draw context): writes +0x45c level, +0x460 blend on, +0x464 blend amount.
constexpr uintptr_t kLodRva = 0x78544;
constexpr uint8_t kLodBytes[] = {0x55, 0x53, 0x83, 0xec, 0x24, 0xa1};  // push ebp; push ebx; sub esp,24; mov eax,[..]
constexpr size_t kCtxModel = 0x0c, kCtxLevel = 0x45c, kCtxBlend = 0x460, kCtxDist = 0x48c;
// Model data (lithtech model, object +0x1cc): +4 name, +0x90 LOD distance list (count +0x94), +0xa0 LOD 0
// distance, +0xb0..+0xbc far/fade values as the draw reads them (+0xb4/+0xbc squared).
constexpr size_t kMdName = 4, kMdLodList = 0x90, kMdLodCount = 0x94, kMdLod0 = 0xa0, kMdFar = 0xb0;

using LodFn = void(__fastcall*)(uint8_t* ctx);
LodFn g_lod_orig = nullptr;
uintptr_t g_lod_addr = 0;
bool g_on = false;       // [Render] FullDetail
bool g_limits = false;   // model_limits meter
bool g_patched = false;  // far patch in the loaded d3d.ren
uint64_t g_calls = 0;
std::unordered_set<const uint8_t*> g_seen;
bool g_seen_first = true;  // [Debug] SeenFirst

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

void log_model(const uint8_t* ctx) {
  const uint8_t* md = rd<const uint8_t*>(ctx, kCtxModel);
  // Seen models first: this runs for every model draw (F5.5b: a VirtualQuery each was ~2% of the render thread).
  if (g_seen_first) {
    if (g_seen.size() > 400 || g_seen.count(md) || !readable(md, kMdFar + 16)) return;
    g_seen.insert(md);
  } else if (!readable(md, kMdFar + 16) || !g_seen.insert(md).second || g_seen.size() > 400) {
    return;  // [Debug] SeenFirst=0: the F5.5 order (A/B)
  }
  char nm[64] = "?";
  const char* name = rd<const char*>(md, kMdName);
  if (name && readable(name, 1)) {
    size_t j = 0;
    for (; j + 1 < sizeof nm && readable(name + j, 1) && name[j]; ++j) nm[j] = name[j];
    nm[j] = 0;
  }
  const uint32_t lods = rd<uint32_t>(md, kMdLodCount);
  const float* list = rd<const float*>(md, kMdLodList);
  char lod[160] = "";
  int at = 0;
  for (uint32_t i = 0; i < lods && i < 6 && readable(list + i, 4) && at < 140; ++i)
    at += std::snprintf(lod + at, sizeof lod - at, " %.0f", list[i]);
  CORE_LOG("model_limits: \"%s\" far b0 %.1f b4 %.1f b8 %.1f bc %.1f (sqrt b4 %.0f bc %.0f) lod0 %.0f lods %u:%s; "
           "first seen at distance %.0f",
           nm, rd<float>(md, kMdFar), rd<float>(md, kMdFar + 4), rd<float>(md, kMdFar + 8), rd<float>(md, kMdFar + 12),
           std::sqrt((std::max)(0.0f, rd<float>(md, kMdFar + 4))), std::sqrt((std::max)(0.0f, rd<float>(md, kMdFar + 12))),
           rd<float>(md, kMdLod0), lods, lod, rd<float>(ctx, kCtxDist));
}

bool g_stock_lod = false;  // set_stock_lod: our far shadow pass (F5.6e)

void __fastcall lod_detour(uint8_t* ctx) {
  ++g_calls;
  if (g_limits) log_model(ctx);
  if (!g_on || g_stock_lod) {
    g_lod_orig(ctx);
    return;
  }
  std::memset(ctx + kCtxLevel, 0, 4);  // level 0: full detail
  std::memset(ctx + kCtxBlend, 0, 4);  // no LOD blend
}

void unhook(const char* why) {
  g_patched = false;
  if (!g_lod_addr) return;
  core::hook::remove(g_lod_addr, "d3d.ren model LOD (full_detail)");
  CORE_LOG("full_detail: LOD hook removed (%s), %llu picks, %zu models seen", why,
           static_cast<unsigned long long>(g_calls), g_seen.size());
  g_lod_addr = 0;
  g_lod_orig = nullptr;
}

void on_term() {
  unhook("renderer Term");
  g_seen.clear();
}

void on_attach(uint8_t*) {
  if (g_lod_addr) {  // d3d.ren went away without Term: its memory may be gone, so it is not touched
    CORE_LOG("full_detail: renderer attached again without Term; old hook at %08x left as is", unsigned(g_lod_addr));
    g_lod_addr = 0;
    g_patched = false;
  }
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) {
    CORE_LOG("full_detail: d3d.ren not loaded at attach");
    return;
  }
  const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
  if (g_on)
    g_patched = core::hook::patch(base + kFarRva, kFarBytes, sizeof kFarBytes, kFarPatch, sizeof kFarPatch,
                                  "d3d.ren model far cut off (full_detail)");
  if (core::hook::install(base + kLodRva, kLodBytes, reinterpret_cast<void*>(&lod_detour),
                          reinterpret_cast<void**>(&g_lod_orig), "d3d.ren model LOD (full_detail)"))
    g_lod_addr = base + kLodRva;
  CORE_LOG("full_detail: %s; far cut %s, LOD %s", g_on ? "on" : "off (observe)", g_patched ? "off" : "kept",
           g_lod_addr ? (g_on ? "forced to 0" : "observed") : "not hooked");
}

}  // namespace

bool active() { return g_patched; }

void set_stock_lod(bool on) { g_stock_lod = on; }

void install() {
  g_on = core::ini::get_int("Render", "FullDetail", 1) != 0;
  g_seen_first = core::ini::get_int("Debug", "SeenFirst", 1) != 0;
  g_limits = core::meters::add("model_limits", core::meters::Class::light,
                               "one line per model drawn: far/fade values (+0xb0..+0xbc), LOD distances, distance "
                               "when first seen (F5.3b2 full detail)") ||
             core::ini::get_int("Debug", "ModelLimits", 0) == 1;
  if (!g_on && !g_limits) return;
  render_attach::on_attach(&on_attach);
  render_attach::on_term(&on_term);
  render_attach::install();
}

}  // namespace mm9r::full_detail
