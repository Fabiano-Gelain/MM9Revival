#include "game/occl_census.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "core/fast_clock.h"
#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/occl_items.h"
#include "ddraw11/ddraw11.h"
#include "game/render_attach.h"
#include "game/skin_tiles.h"
#include "game/wall_cover.h"
#include "game/water_mirror.h"

namespace mm9r::occl_census {
namespace {

namespace oi = core::occl_items;

// World polygon draw of the lightmapped lists (water_gpu.md): cdecl, the polygon at [esp+4]. Also hooked by the mirror_gpu
// meter: not both in one run.
constexpr uintptr_t kPolyDrawRva = 0x66bc0;
constexpr uint8_t kPolyDrawBytes[] = {0x55, 0x8b, 0xec, 0xb8, 0x40, 0x1b, 0x00, 0x00};

enum View { kGame, kMirror, kViews };
constexpr const char* kViewNames[kViews] = {"game view", "mirror"};
constexpr const char* kKindNames[oi::kKinds] = {"characters", "props", "lightmapped polygons", "one-pass polygons", "other draws"};
enum Block { kAll, kNoModels, kNoPolys, kNoBoth, kNoBothGame, kBlocks };
constexpr const char* kBlockNames[kBlocks] = {"everything drawn", "without hidden models", "without hidden polygons", "without both",
                                              "without both, game view only"};
enum WallBlock { kWallsOff, kWallsAsked, kWallsGame, kWallBlocks };
constexpr const char* kWallBlockNames[kWallBlocks] = {"walls off", "walls asked, all drawn", "models behind walls left out, game view"};
constexpr uint32_t kBlockFrames = 60, kSettle = 20;  // settle: also until still props are known as such (core/wall_skip.h)

int g_mode = 0;
uint32_t g_start = 400, g_learn = 40;
void* g_orig = nullptr;
uintptr_t g_at = 0;

oi::Table g_table[kViews];
oi::PtrSet g_models[kViews], g_polys[kViews];
bool g_sampling = false, g_ready = false;
uint32_t g_world_frames = 0, g_scenes = 0, g_sampled = 0, g_block_frame = 0;
int g_block = -1;  // block under way, -1: none
uint64_t g_t_after = 0, g_draws0 = 0;
struct BlockStats {
  std::vector<float> ms;
  uint64_t draws = 0, models_skipped = 0, polys_skipped = 0, tiles = 0, no_pose = 0;
} g_blocks[kBlocks];
skin_tiles::Stats g_tiles0 = {};
std::vector<void*> g_list;

// Mode 3: the answer about each model of the tested frame, and what the queries said.
struct Answer {
  bool hidden = false;
  float up_to = 0;  // the largest sphere (times its radius) still called hidden
  oi::Kind kind = oi::kProp;
  uint64_t samples = 0;
  uint32_t draws = 0;
};
std::unordered_map<const void*, Answer> g_answers[kViews];
struct Check {
  uint64_t models = 0, hidden = 0, called = 0, wrong = 0, wrong_samples = 0;
} g_check[kViews][2];
uint32_t g_wrong_lines = 0;

int view() {
  if (water_mirror::in_pass()) return kMirror;
  return render_attach::private_scenes() ? -1 : kGame;
}

void sink(const void* item, uint32_t tag, uint64_t samples, uint32_t tris) {
  if (!item) return g_table[tag & 1].add_other(samples, tris);
  if (g_mode == 3 && (tag >> 1 == oi::kChar || tag >> 1 == oi::kProp)) {
    Answer& a = g_answers[tag & 1][item];
    a.samples += samples, ++a.draws, a.kind = static_cast<oi::Kind>(tag >> 1);
  }
  g_table[tag & 1].add(item, static_cast<oi::Kind>(tag >> 1), samples, tris);
}

void tag(const void* item, oi::Kind k) {
  const int v = view();
  if (g_sampling && v >= 0) ddraw11::set_hidden_item(item, static_cast<uint32_t>(k) << 1 | static_cast<uint32_t>(v));
}

void log_census(const char* why) {
  for (int v = 0; v < kViews; ++v) {
    const oi::Table& t = g_table[v];
    const double f = g_sampled ? g_sampled : 1;
    double all = 0;
    for (int k = 0; k < oi::kKinds; ++k) all += static_cast<double>(t.totals(static_cast<oi::Kind>(k)).samples);
    for (int k = 0; k < oi::kKinds; ++k) {
      const oi::Totals& s = t.totals(static_cast<oi::Kind>(k));
      if (!s.items) continue;
      CORE_LOG("occl_census: %s: %s, %s per frame: %.1f, hidden %.1f (%.1f%%); draws %.1f, of hidden ones %.1f; triangles %.0f, of hidden "
               "ones %.0f",
               why, kViewNames[v], kKindNames[k], s.items / f, s.hidden / f, 100.0 * s.hidden / s.items, s.draws / f,
               s.draws_hidden / f, s.tris / f, s.tris_hidden / f);
      if (k != oi::kOther)
        CORE_LOG("occl_census: %s: %s, %s hidden the frame before, seen now: %.3f per frame with %.4f%% of the view's samples; "
                 "hidden for %u frames and more: %.3f with %.4f%%",
                 why, kViewNames[v], kKindNames[k], s.pop / f, all ? 100.0 * s.pop_samples / all : 0.0, oi::Table::kLong,
                 s.pop_long / f, all ? 100.0 * s.pop_long_samples / all : 0.0);
    }
  }
}

void check_answers() {
  for (int v = 0; v < kViews; ++v) {
    for (const auto& i : g_answers[v]) {
      const Answer& a = i.second;
      if (!a.draws) continue;  // the renderer's own view test dropped it
      Check& c = g_check[v][a.kind == oi::kChar];
      ++c.models, c.hidden += !a.samples, c.called += a.hidden;
      if (!a.hidden || !a.samples) continue;
      ++c.wrong, c.wrong_samples += a.samples;
      if (g_wrong_lines++ < 40) {
        float p[3];
        const float r = wall_cover::sphere(static_cast<const uint8_t*>(i.first), p);
        const render_attach::Camera cam = render_attach::last_camera();
        CORE_LOG("occl_census: WRONG frame %u %s: %s %p called hidden, %llu samples; at %.1f %.1f %.1f radius %.1f (hidden up to x%.2f), camera %.1f %.1f %.1f",
                 g_world_frames, kViewNames[v], kKindNames[a.kind], i.first, static_cast<unsigned long long>(a.samples), p[0], p[1],
                 p[2], r, a.up_to, cam.pos[0], cam.pos[1], cam.pos[2]);
      }
    }
    g_answers[v].clear();
  }
}

void log_walls(const char* why) {
  for (int v = 0; v < kViews; ++v)
    for (int k = 0; k < 2; ++k) {
      const Check& c = g_check[v][k];
      if (!c.models) continue;
      const double f = g_sampled ? g_sampled : 1;
      CORE_LOG("occl_census: %s: walls: %s, %s per frame: %.1f, hidden by the queries %.1f, called hidden %.1f; WRONG %llu in all, %llu "
               "samples",
               why, kViewNames[v], k ? "characters" : "props", c.models / f, c.hidden / f, c.called / f,
               static_cast<unsigned long long>(c.wrong), static_cast<unsigned long long>(c.wrong_samples));
    }
  const wall_cover::Stats s = wall_cover::stats();
  const double n = s.views ? static_cast<double>(s.views) : 1;
  CORE_LOG("occl_census: %s: walls: views %llu (no camera %llu); per view: listed %.0f, too small %.0f, not known %.0f, see-through "
           "%.0f, picked in %.3f ms, walls drawn %.0f in %.3f ms; models asked %.1f, hidden %.1f in %.3f ms; waited for the walls %.3f ms",
           why, static_cast<unsigned long long>(s.views), static_cast<unsigned long long>(s.no_camera), s.listed / n, s.small_ / n,
           s.unknown / n, s.see_through / n, s.pick_ms / n, s.walls / n, s.walls_ms / n, s.asked / n, s.hidden / n, s.ask_ms / n, s.wait_ms / n);
}

void log_blocks(const char* why) {
  const char* const* names = g_mode == 4 ? kWallBlockNames : kBlockNames;
  for (int b = 0; b < kBlocks; ++b) {
    BlockStats& s = g_blocks[b];
    if (s.ms.empty()) continue;
    std::vector<float> v = s.ms;
    std::sort(v.begin(), v.end());
    // Mean of the middle 80%: loads and other programs' bursts are left out.
    const size_t lo = v.size() / 10, hi = v.size() - lo;
    double sum = 0;
    for (size_t i = lo; i < hi; ++i) sum += v[i];
    const double n = static_cast<double>(v.size());
    CORE_LOG("occl_census: %s: %s: %zu frames, CPU outside Present p50 %.3f ms, middle mean %.3f ms; draws %.0f; left out: models "
             "%.1f, polygons %.1f; shadow tiles by us %.1f, without a pose %.1f",
             why, names[b], v.size(), v[v.size() / 2], sum / static_cast<double>(hi - lo), s.draws / n,
             s.models_skipped / n, s.polys_skipped / n, s.tiles / n, s.no_pose / n);
  }
}

void learned() {
  log_census("tested frames");
  for (int v = 0; v < kViews; ++v) {
    std::vector<const void*> m, p;
    g_table[v].each_hidden(g_learn - g_learn / 10, [&](const void* i, oi::Kind k) {
      (k == oi::kChar || k == oi::kProp ? m : p).push_back(i);
    });
    g_models[v].build(m), g_polys[v].build(p);
    CORE_LOG("occl_census: %s: hidden in every tested frame: models %zu, polygons %zu", kViewNames[v], m.size(), p.size());
  }
  g_ready = true;
}

bool block_skips(int v, bool models) {
  if (v < 0 || g_block < 0 || g_mode == 4) return false;
  if (g_block == kNoBothGame) return v == kGame;
  return g_block == kNoBoth || g_block == (models ? kNoModels : kNoPolys);
}

void before_swap() {
  if (g_block < 0 || !g_t_after || g_block_frame < kSettle) return;
  BlockStats& s = g_blocks[g_block];
  s.ms.push_back(static_cast<float>(core::fast_clock::ms(core::fast_clock::now() - g_t_after)));
  s.draws += ddraw11::stats().draws - g_draws0;
  const skin_tiles::Stats t = skin_tiles::stats();
  s.tiles += t.tiles - g_tiles0.tiles, s.no_pose += t.no_pose - g_tiles0.no_pose;
}

void after_swap() {
  const uint32_t scenes = render_attach::scenes();
  const bool world = scenes != g_scenes;
  g_scenes = scenes;
  if (world) ++g_world_frames;
  if (g_sampling && world) {
    if (g_mode == 3) check_answers();
    for (oi::Table& t : g_table) t.end_frame();
    if (++g_sampled == g_learn) {
      if (g_mode == 1) learned();
      else log_census("moving"), g_ready = true;
    }
  }
  if (g_mode == 4) g_ready = g_world_frames >= g_start;
  g_sampling = g_mode != 4 && g_world_frames >= g_start && !g_ready;
  ddraw11::set_hidden_frame(g_sampling);
  if ((g_mode == 1 || g_mode == 4) && g_ready) {
    if (g_block < 0) g_block = 0, g_block_frame = 0;
    else if (++g_block_frame == kBlockFrames) g_block_frame = 0, g_block = (g_block + 1) % (g_mode == 4 ? static_cast<int>(kWallBlocks) : static_cast<int>(kBlocks));
  }
  if (g_mode == 4) wall_cover::set_on(g_block > kWallsOff);
  g_draws0 = ddraw11::stats().draws;
  g_tiles0 = skin_tiles::stats();
  g_t_after = core::fast_clock::now();
}

void __cdecl lightmapped_begin(const void* poly) { begin_poly(poly, false); }
void __cdecl lightmapped_end() { end_item(); }

__declspec(naked) void poly_detour() {
  __asm {
    pushad
    push dword ptr [esp + 36]
    call lightmapped_begin
    add esp, 4
    popad
    push dword ptr [esp + 4]
    call dword ptr [g_orig]
    add esp, 4
    pushad
    call lightmapped_end
    popad
    ret
  }
}

void on_attach(uint8_t*) {
  g_at = 0;
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) return CORE_LOG("occl_census: d3d.ren not loaded at attach (lightmapped polygons not known)");
  const uintptr_t at = reinterpret_cast<uintptr_t>(mod) + kPolyDrawRva;
  if (core::hook::install(at, kPolyDrawBytes, sizeof kPolyDrawBytes, reinterpret_cast<void*>(&poly_detour), &g_orig,
                          "d3d.ren world polygon draw (occl_census)"))
    g_at = at;
}

void on_term() {
  if (g_at) core::hook::remove(g_at, "d3d.ren world polygon draw (occl_census)");
  g_at = 0;
  CORE_LOG("occl_census: exit: mode %d, world frames %u, tested %u of %u", g_mode, g_world_frames, g_sampled, g_learn);
  if (!g_ready) log_census("exit");
  if (g_mode >= 3) log_walls("exit");
  log_blocks("exit");
  g_block = -1, g_sampling = false;
}

}  // namespace

bool on() { return g_mode != 0; }
bool sampling() { return g_sampling; }
void begin_model(const void* object, bool is_char) { tag(object, is_char ? oi::kChar : oi::kProp); }
void begin_poly(const void* poly, bool one_pass) { tag(poly, one_pass ? oi::kOnePass : oi::kLightmapped); }
void end_item() {
  if (g_sampling) tag(nullptr, oi::kOther);
}

std::vector<void*>* walls_wanted() {
  if (g_mode < 3 && (g_mode || !wall_cover::feature_on())) return nullptr;
  const int v = view();
  wall_cover::end_view();
  // The mirror's walls hide almost nothing (the shore is cut at the water): asked for in mode 3 only.
  if (v < 0 || (v == kMirror && g_mode != 3)) return nullptr;
  return wall_cover::wanted();
}

void walked() { wall_cover::begin_view(view() == kMirror ? water_mirror::pass_height() + 1.0f : -1e30f); }

bool skip_model(const void* object) {
  if (!g_mode) return wall_cover::feature_on() && object && view() == kGame && wall_cover::leave_out(static_cast<const uint8_t*>(object));
  if (g_mode == 3 && g_sampling && object) {
    const int v = view();
    if (v < 0) return false;
    Answer& a = g_answers[v][object];
    const uint8_t* const o = static_cast<const uint8_t*>(object);
    if ((a.hidden = wall_cover::hidden(o)))
      for (float s = 1.0f; s <= 3.0f && wall_cover::hidden(o, s); s += 0.25f) a.up_to = s;
    return false;
  }
  if (g_block < 0) return false;
  const int v = view();
  if (g_mode == 4) {
    if (v != kGame || g_block == kWallsOff || !object) return false;
    if (g_block == kWallsAsked) return wall_cover::hidden(static_cast<const uint8_t*>(object)), false;
    if (!wall_cover::leave_out(static_cast<const uint8_t*>(object))) return false;
    if (g_block_frame >= kSettle) ++g_blocks[g_block].models_skipped;
    return true;
  }
  if (!block_skips(v, true) || !g_models[v].has(object)) return false;
  if (g_block_frame >= kSettle) ++g_blocks[g_block].models_skipped;
  return true;
}

void* const* filter(void* const* list, uint32_t* n) {
  if (g_block < 0) return list;
  const int v = view();
  if (!block_skips(v, false)) return list;
  g_list.clear();
  for (uint32_t i = 0; i < *n; ++i)
    if (!g_polys[v].has(list[i])) g_list.push_back(list[i]);
  if (g_block_frame >= kSettle) g_blocks[g_block].polys_skipped += *n - g_list.size();
  *n = static_cast<uint32_t>(g_list.size());
  return g_list.data();
}

void install() {
  wall_cover::feature();
  g_mode = core::ini::get_int("Debug", "OcclCensus", 0);
  if (g_mode < 1 || g_mode > 4) return void(g_mode = 0);
  g_start = static_cast<uint32_t>(std::max(1, core::ini::get_int("Debug", "OcclStart", 400)));
  g_learn = static_cast<uint32_t>(std::max(1, core::ini::get_int("Debug", "OcclLearn", 40)));
  ddraw11::set_hidden_sink(&sink);
  if (g_mode >= 3) wall_cover::install();
  render_attach::on_attach(&on_attach);
  render_attach::on_swap(&before_swap, &after_swap);
  render_attach::on_term(&on_term);
  CORE_LOG("occl_census: on, mode %d, from world frame %u, %u tested frames", g_mode, g_start, g_learn);
}

}  // namespace mm9r::occl_census
