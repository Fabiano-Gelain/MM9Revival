#include "game/world_cull.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/world_cull.h"
#include "game/occl_census.h"
#include "game/render_attach.h"

namespace mm9r::world_cull {
namespace {

namespace wc = core::world_cull;

// d3d.ren 0x1007f27d: `mov edi,[count]; mov ecx,[list]; test edi,edi; je`, the walk at the end of 0x1007f0c0; the
// function's exit is 0x1007f318 (registers back from its frame). 0x10009220: fog of a vertex (ecx position, edx specular),
// called through a pointer; it leaves ecx and edx alone, so the detour does too.
constexpr uintptr_t kWalkRva = 0x7f27d, kWalkEndRva = 0x7f318, kFogRva = 0x9220;
constexpr uint8_t kWalkBytes[] = {0x8b, 0x3d}, kWalkTest[] = {0x85, 0xff, 0x0f, 0x84, 0x87, 0, 0, 0};
constexpr uint8_t kWalkEndBytes[] = {0x8b, 0x1c, 0x24, 0x8b, 0x74, 0x24, 0x04, 0x8b, 0x7c, 0x24, 0x08, 0x8b, 0xe5, 0x5d, 0xc3};
constexpr uint8_t kFogBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x14, 0x89, 0x1c, 0x24, 0xd9, 0x41, 0x08, 0xd8, 0x25};

int g_mode = 1;
uintptr_t g_walk_at = 0, g_fog_at = 0;
void *g_walk_orig = nullptr, *g_walk_end = nullptr, *g_fog_orig = nullptr;
void* const** g_list = nullptr;
const uint32_t* g_count = nullptr;
wc::WalkVars g_walk = {};
wc::FogVars g_fog = {};
struct Stats {
  uint64_t walks, listed, kept_engine, walks_checked, polys_checked, walks_bad, fog_checked, fog_bad;
} g_st = {};

// 0: float arithmetic, 1: double, -1: the engine's code (extended precision or another rounding mode).
__forceinline int x87_mode() {
  uint16_t cw;
  __asm fnstcw cw
  const int m = cw & 0xf00;  // bits 8-9 precision, 10-11 rounding
  return m == 0 ? 0 : m == 0x200 ? 1 : -1;
}

// Check mode: ours into g_ours without drawing, then the engine's walk with its four draw functions recorded.
using Seen = std::pair<void*, uint32_t>;  // polygon, clip mask << 2 | kind
std::vector<Seen> g_ours, g_theirs;
void(__cdecl* g_draw_real[4])(void*) = {};
bool g_recording = false;
template <int K>
void __cdecl note_ours(void* poly) { g_ours.emplace_back(poly, *g_walk.clip_mask << 2 | K); }
template <int K>
void __cdecl note_theirs(void* poly) {
  g_theirs.emplace_back(poly, *g_walk.clip_mask << 2 | K);
  g_draw_real[K](poly);
}
constexpr void(__cdecl* kNoteOurs[4])(void*) = {&note_ours<0>, &note_ours<1>, &note_ours<2>, &note_ours<3>};
constexpr void(__cdecl* kNoteTheirs[4])(void*) = {&note_theirs<0>, &note_theirs<1>, &note_theirs<2>, &note_theirs<3>};

void run(int pc, const wc::WalkVars& v) {
  uint32_t n = *g_count;
  void* const* const list = occl_census::filter(*g_list, &n);
  std::vector<void*>* const seen = occl_census::walls_wanted();
  if (!seen) {
    if (pc == 0) wc::walk<float>(list, n, v);
    else wc::walk<double>(list, n, v);
    return;
  }
  const auto note = [seen](void* poly) { seen->push_back(poly); };
  if (pc == 0) wc::walk<float>(list, n, v, note);
  else wc::walk<double>(list, n, v, note);
  occl_census::walked();
}

void compare() {
  if (!g_recording) return;
  g_recording = false;
  std::memcpy(const_cast<void*>(static_cast<const void*>(g_walk.draw)), g_draw_real, sizeof g_draw_real);
  ++g_st.walks_checked, g_st.polys_checked += g_theirs.size();
  if (g_ours != g_theirs && g_st.walks_bad++ < 10)
    CORE_LOG("world_cull: walk differs: ours %zu polygons, engine %zu", g_ours.size(), g_theirs.size());
}

// 1: walked by us; 0: the engine's code goes on.
int __cdecl walk_ours() {
  const int pc = x87_mode();
  if (pc < 0) return ++g_st.kept_engine, 0;
  if (g_mode == 1) {
    ++g_st.walks, g_st.listed += *g_count;
    run(pc, g_walk);
    return 1;
  }
  compare();  // the walk before this one is over
  g_ours.clear(), g_theirs.clear();
  uint32_t drawn = 0;
  wc::WalkVars v = g_walk;
  v.drawn = &drawn, v.draw = kNoteOurs;
  run(pc, v);
  std::memcpy(g_draw_real, g_walk.draw, sizeof g_draw_real);
  std::memcpy(const_cast<void*>(static_cast<const void*>(g_walk.draw)), kNoteTheirs, sizeof kNoteTheirs);
  g_recording = true;
  return 0;
}

__declspec(naked) void walk_detour() {
  __asm {
    call walk_ours
    test eax, eax
    jz engine
    jmp dword ptr [g_walk_end]
  engine:
    jmp dword ptr [g_walk_orig]
  }
}

using FogFn = void(__fastcall*)(const float*, uint8_t*);
void __fastcall fog_ours(const float* pos, uint8_t* specular) {
  const int pc = x87_mode();
  if (pc < 0) return reinterpret_cast<FogFn>(g_fog_orig)(pos, specular);
  if (g_mode == 2) {
    uint32_t a;
    std::memcpy(&a, specular, 4);
    if (pc == 0) wc::fog<float>(pos, reinterpret_cast<uint8_t*>(&a), g_fog);
    else wc::fog<double>(pos, reinterpret_cast<uint8_t*>(&a), g_fog);
    reinterpret_cast<FogFn>(g_fog_orig)(pos, specular);
    ++g_st.fog_checked;
    if (std::memcmp(&a, specular, 4) && g_st.fog_bad++ < 10)
      CORE_LOG("world_cull: fog differs at %.9g %.9g %.9g: ours %08x", pos[0], pos[1], pos[2], a);
    return;
  }
  if (pc == 0) wc::fog<float>(pos, specular, g_fog);
  else wc::fog<double>(pos, specular, g_fog);
}

__declspec(naked) void fog_detour() {
  __asm {
    push ecx
    push edx
    call fog_ours
    pop edx
    pop ecx
    ret
  }
}

void on_attach(uint8_t*) {
  g_walk_at = g_fog_at = 0;  // d3d.ren gone without Term: its memory is not touched
  g_recording = false;
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) return CORE_LOG("world_cull: d3d.ren not loaded at attach (engine's code)");
  const auto base = reinterpret_cast<uintptr_t>(mod);
  const auto* at = reinterpret_cast<const uint8_t*>(base + kWalkRva);
  const auto var = [&](uintptr_t rva) { return reinterpret_cast<float*>(base + rva); };
  // The operands of the walk's first two instructions must be the variables used here (another build = the engine's code).
  const bool same = !std::memcmp(at + 12, kWalkTest, sizeof kWalkTest) && wc::rd<uintptr_t>(at, 2) == base + 0x9a988 &&
                    wc::rd<uintptr_t>(at, 8) == base + 0x9a978 &&
                    !std::memcmp(reinterpret_cast<const void*>(base + kWalkEndRva), kWalkEndBytes, sizeof kWalkEndBytes);
  if (same) {
    g_count = reinterpret_cast<const uint32_t*>(base + 0x9a988);
    g_list = reinterpret_cast<void* const**>(base + 0x9a978);
    g_walk = {var(0x94024), var(0x93f40), var(0xb51b0), reinterpret_cast<uint32_t*>(base + 0x93b64),
              reinterpret_cast<uint32_t*>(base + 0x94148), reinterpret_cast<void(__cdecl* const*)(void*)>(base + 0x95288)};
    g_walk_end = reinterpret_cast<void*>(base + kWalkEndRva);
    if (core::hook::install(base + kWalkRva, kWalkBytes, reinterpret_cast<void*>(&walk_detour), &g_walk_orig,
                            "d3d.ren world polygon walk (world_cull)"))
      g_walk_at = base + kWalkRva;
  } else {
    CORE_LOG("world_cull: polygon walk skipped: other code at d3d.ren+%x", unsigned(kWalkRva));
  }
  g_fog = {var(0x94054), var(0x94f0c), var(0x902b8), var(0x94ef0)};
  if (core::hook::install(base + kFogRva, kFogBytes, reinterpret_cast<void*>(&fog_detour), &g_fog_orig,
                          "d3d.ren vertex fog (world_cull)"))
    g_fog_at = base + kFogRva;
}

void on_term() {
  compare();
  if (g_walk_at) core::hook::remove(g_walk_at, "d3d.ren world polygon walk (world_cull)");
  if (g_fog_at) core::hook::remove(g_fog_at, "d3d.ren vertex fog (world_cull)");
  g_walk_at = g_fog_at = 0;
  const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
  CORE_LOG("world_cull: exit: mode %d: walks ours %llu, polygons listed %llu, left to the engine %llu (x87 mode); checked: walks "
           "%llu, polygons %llu, walks that differ %llu; fog vertices %llu, differ %llu",
           g_mode, u(g_st.walks), u(g_st.listed), u(g_st.kept_engine), u(g_st.walks_checked), u(g_st.polys_checked),
           u(g_st.walks_bad), u(g_st.fog_checked), u(g_st.fog_bad));
}

}  // namespace

void install() {
  g_mode = core::ini::get_int("Debug", "WorldCull", 1);
  if (g_mode != 1 && g_mode != 2) return CORE_LOG("world_cull: off (the engine's code)");
  render_attach::on_attach(&on_attach);
  render_attach::on_term(&on_term);
}

}  // namespace mm9r::world_cull
