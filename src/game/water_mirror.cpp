#include "game/water_mirror.h"

#include "game/occl_census.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/sun_rule.h"
#include "core/water_reflect.h"
#include "ddraw11/ddraw11.h"
#include "game/mirror_props.h"
#include "game/render_attach.h"
#include "game/render_backend.h"
#include "game/shot_meter.h"
#include "game/sun_view.h"

namespace mm9r::water_mirror {
namespace {

// Game camera object (lithtech object, sun_lighting.md "Engine paths"): position +0x16c, rotation quaternion
// +0x9c..+0xa8 (x, y, z, w).
constexpr size_t kObjPos = 0x16c, kObjRot = 0x9c;

// d3d.ren per-model draw (F5.7d2b): cdecl (model list ctx, object), callback of the model lists 0x1007f440 from
// 0x10029890 (opaque) and 0x100299d0 (translucent); it does not test the object visible flag (+0x88 bit 0, run
// f57d2/planar_nochars). Object +0x1cc = model data: +0x78 nodes, +0x16c animations (effects.md, sun_view).
constexpr uintptr_t kModelDrawRva = 0x74010;
constexpr uint8_t kModelDrawBytes[] = {0x53, 0x8b, 0xdc, 0x83, 0xec, 0x08, 0x83, 0xe4, 0xf0};
constexpr size_t kObjModelData = 0x1cc, kMdNodes = 0x78, kMdAnims = 0x16c;
using ModelDrawFn = void(__cdecl*)(void* ctx, uint8_t* obj);

bool g_on = false;
bool g_chars = true;  // [Render] WaterMirrorChars (D331, D344)
volatile bool g_in_pass = false;  // volatile: the profiler thread reads it (in_pass)
bool g_census = false;  // [Debug] WaterMirrorCensus (F5.7h)
core::water_reflect::MirrorGate g_gate;
double g_min_px = 64;  // [Debug] WaterMirrorMinPx: visible water (logical pixels) under which no mirror is drawn
ModelDrawFn g_model_draw_orig = nullptr;
uintptr_t g_model_draw_addr = 0;
bool g_hook_models = false;  // characters dropped or timed, or the mirror_props meter
float g_frac = 0.5f;
uint32_t g_shot_pass = 0;
float g_pass_height = 0;
uint8_t* g_cam = nullptr;

struct Stats {
  uint64_t passes = 0, no_water = 0, hidden = 0, under = 0, refused = 0, no_target = 0, key_off = 0;
  uint64_t draws = 0, vertices = 0, clears = 0, chars_skipped = 0, props_ours = 0;
  double ms = 0, max_ms = 0, our_ms = 0;  // our_ms: our draw path inside the pass (F5.7h)
  double vis_ms = 0, cam_ms = 0;          // F5.7h: the two visible-leaf rebuilds, RenderCamera
  uint64_t model_calls[2] = {};           // F5.7h census: model draw calls in the pass, props / characters
  double model_ms[2] = {};
} g_st;
bool g_first_logged = false;

// Sky pass (F5.5ib3d, light reflection): RenderCamera from the mirrored camera with everything but the sky switched off by
// the engine's own console variables. Each is read by one `mov eax,[var]; test eax,eax` in d3d.ren (rva of its operand);
// the sky is drawn (0x10051ea0) before DrawWorld is tested (0x1007f251), decompile + disassembly, water_gpu.md.
constexpr uintptr_t kDrawVarOps[] = {0x7f252, 0x2989a, 0x502d7, 0x21447, 0x5bcc7, 0x43357, 0x28d0e, 0x57e9a, 0x26b57};
constexpr size_t kDrawVars = sizeof kDrawVarOps / sizeof kDrawVarOps[0];
int32_t* g_draw_var[kDrawVars] = {};
HMODULE g_draw_mod = nullptr;
bool g_draw_ok = false;
// ReadConsoleVariables, called at the start of every scene: writes all of them again, so they are switched off after it.
constexpr uintptr_t kReadVarsRva = 0x5ec0;
constexpr uint8_t kReadVarsBytes[] = {0x55, 0x8b, 0xec, 0x83, 0xec, 0x18, 0x89, 0x1c, 0x24, 0x8b, 0x1d};
void(__cdecl* g_read_vars_orig)() = nullptr;
uintptr_t g_read_vars_addr = 0;
// Switches off in the pass under way, one bit per kDrawVarOps entry (bit 0 = DrawWorld); 0 outside our passes.
constexpr uint32_t kAllDrawVars = (1u << kDrawVars) - 1;
uint32_t g_off_now = 0;
uint32_t g_skip = 0;  // [Debug] WaterMirrorSkip: the same bits, off in the full mirror pass (F5.5ib3e1)
void __cdecl read_vars_detour() {
  g_read_vars_orig();
  for (size_t i = 0; i < kDrawVars; ++i)
    if (g_off_now >> i & 1) *g_draw_var[i] = 0;
}
struct SkyStats {
  uint64_t passes = 0, draws = 0, empty = 0, rebuilt = 0, no_vars = 0;
  double ms = 0, max_ms = 0;
} g_sky;
ULONGLONG g_log_due = 0;

// Mirror state (F5.7e): the result of the last before_camera, logged when it changes and at each shot.
enum class Pass { none, key_off, no_water, hidden, under, no_target, refused, ok };
const char* pass_name(Pass r) {
  switch (r) {
    case Pass::key_off: return "key off";
    case Pass::no_water: return "no water";
    case Pass::hidden: return "water hidden";
    case Pass::under: return "eye under every plane";
    case Pass::no_target: return "no target";
    case Pass::refused: return "refused";
    case Pass::ok: return "mirror";
    default: return "none";
  }
}
struct Last {
  Pass r = Pass::none;
  float h = 0, eye[3] = {}, fwd_y = 0;
  int np = 0;
  float ys[8] = {};
  unsigned long long tris[8] = {};
  ddraw11::WaterStats w0 = {};
  uint64_t draws = 0;
} g_last;
uint32_t g_changes = 0;
constexpr uint32_t kMaxChanges = 400;

void planes_text(const Last& l, char* out, size_t n) {
  size_t k = 0;
  out[0] = 0;
  for (int i = 0; i < l.np && k + 32 < n; ++i)
    k += static_cast<size_t>(std::snprintf(out + k, n - k, "%s%.1f:%llu", i ? " " : "", l.ys[i], l.tris[i]));
}

void record(Pass r, float h) {
  const Pass pr = g_last.r;
  const float ph = g_last.h;
  g_last.r = r, g_last.h = h;
  if ((r != pr || (r == Pass::ok && std::fabs(h - ph) > 1.0f)) && g_changes < kMaxChanges) {
    ++g_changes;
    char pl[300];
    planes_text(g_last, pl, sizeof pl);
    CORE_LOG("water_mirror: change %u -> %s, plane %.1f, eye %.1f %.1f %.1f, forward y %.3f, planes [%s], visible %.0f px%s%s", g_changes,
             pass_name(r), h, g_last.eye[0], g_last.eye[1], g_last.eye[2], g_last.fwd_y, pl,
             g_last.w0.vis_px, g_last.w0.vis_known ? "" : " (old)", g_changes == kMaxChanges ? " (last change line)" : "");
  }
}

double now_ms() {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
  const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
  return reinterpret_cast<uintptr_t>(p) + n <= end;
}

bool bind_draw_vars() {
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (mod == g_draw_mod) return g_draw_ok;
  g_draw_mod = mod;
  g_draw_ok = false;
  if (!mod) return false;
  const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
  for (size_t i = 0; i < kDrawVars; ++i) {
    const uint8_t* op = reinterpret_cast<const uint8_t*>(base + kDrawVarOps[i]);
    uintptr_t at = 0;
    if (readable(op - 1, 7)) std::memcpy(&at, op, sizeof at);
    if (!at || op[-1] != 0xa1 || op[4] != 0x85 || op[5] != 0xc0 || at < base || at >= base + 0x100000 ||
        !readable(reinterpret_cast<const void*>(at), 4)) {
      CORE_LOG("water_mirror: sky pass off: other code at d3d.ren+%x", unsigned(kDrawVarOps[i]));
      return false;
    }
    g_draw_var[i] = reinterpret_cast<int32_t*>(at);
  }
  CORE_LOG("water_mirror: sky pass: %u draw switches found", unsigned(kDrawVars));
  return g_draw_ok = true;
}

void log_stats(const char* why) {
  if (g_sky.passes || g_sky.no_vars) {
    const double k = g_sky.passes ? double(g_sky.passes) : 1.0;
    CORE_LOG("water_mirror: %s: sky passes %llu, per pass draws %.1f, ms avg %.3f max %.3f; without sky %llu, visible list "
             "rebuilt %llu, no switches %llu", why, static_cast<unsigned long long>(g_sky.passes), double(g_sky.draws) / k,
             g_sky.ms / k, g_sky.max_ms, static_cast<unsigned long long>(g_sky.empty),
             static_cast<unsigned long long>(g_sky.rebuilt), static_cast<unsigned long long>(g_sky.no_vars));
  }
  const uint64_t n = g_st.passes ? g_st.passes : 1;
  CORE_LOG("water_mirror: %s: passes %llu, skipped key off %llu, no water %llu, water hidden %llu, eye under %llu, refused %llu, no target "
           "%llu; per pass draws %.1f vertices %.0f clears %.2f characters skipped %.1f, props drawn by us %.1f, ms avg %.3f "
           "max %.3f",
           why, static_cast<unsigned long long>(g_st.passes), static_cast<unsigned long long>(g_st.key_off),
           static_cast<unsigned long long>(g_st.no_water), static_cast<unsigned long long>(g_st.hidden),
           static_cast<unsigned long long>(g_st.under), static_cast<unsigned long long>(g_st.refused),
           static_cast<unsigned long long>(g_st.no_target), double(g_st.draws) / n, double(g_st.vertices) / n,
           double(g_st.clears) / n, double(g_st.chars_skipped) / n, double(g_st.props_ours) / n, g_st.ms / n,
           g_st.max_ms);
  CORE_LOG("water_mirror: %s: per pass our draw path %.3f ms, engine and the rest %.3f ms; visible-leaf rebuilds "
           "%.3f ms, RenderCamera %.3f ms (our draw path inside)",
           why, g_st.our_ms / n, (g_st.ms - g_st.our_ms) / n, g_st.vis_ms / n, g_st.cam_ms / n);
  if (g_census)
    CORE_LOG("water_mirror: %s: per pass model draw calls: props %.1f in %.3f ms, characters %.1f in %.3f ms "
             "(WaterMirrorCensus=1: includes stack scans of their draws)",
             why, double(g_st.model_calls[0]) / n, g_st.model_ms[0] / n, double(g_st.model_calls[1]) / n,
             g_st.model_ms[1] / n);
  const ddraw11::WaterStats w = ddraw11::water_stats();
  CORE_LOG("water_mirror: %s: visible-water count: frames counted %llu, dropped (more water draws than queries) %llu, "
           "most water draws in a frame %llu",
           why, static_cast<unsigned long long>(w.vis_counted), static_cast<unsigned long long>(w.vis_partial),
           static_cast<unsigned long long>(w.vis_max_q));
}

void __cdecl model_draw_detour(void* ctx, uint8_t* obj) {
  bool is_char = false;
  if (occl_census::skip_model(obj)) return;
  const bool props = obj && mirror_props::on(), census = occl_census::sampling();
  if ((g_in_pass || props || census) && obj) {
    const uint8_t* md = *reinterpret_cast<const uint8_t* const*>(obj + kObjModelData);
    if (md) {
      const uint32_t nodes = *reinterpret_cast<const uint32_t*>(md + kMdNodes);
      const uint32_t anims = *reinterpret_cast<const uint32_t*>(md + kMdAnims);
      if (g_in_pass && core::water_reflect::skip_in_mirror(true, g_chars, nodes, anims)) {
        ++g_st.chars_skipped;
        return;
      }
      is_char = core::sun_rule::is_character(nodes, anims);
    }
  }
  const bool in_pass = g_in_pass;
  if (props && in_pass && !census && mirror_props::draw_instead(obj, is_char)) {
    ++g_st.props_ours;
    return;
  }
  if (props) mirror_props::begin_object(obj, is_char, in_pass);
  if (census) occl_census::begin_model(obj, is_char);
  if (!g_census || !g_in_pass) {
    g_model_draw_orig(ctx, obj);
  } else {
    const double t0 = now_ms();
    g_model_draw_orig(ctx, obj);
    const double t = now_ms() - t0;
    ++g_st.model_calls[is_char], g_st.model_ms[is_char] += t;
  }
  if (census) occl_census::end_item();
  if (props) mirror_props::end_object(in_pass);
}

void on_attach(uint8_t*) {
  if (g_model_draw_addr) {  // d3d.ren went away without Term: its memory may be gone, so it is not touched
    CORE_LOG("water_mirror: renderer attached again without Term; old model draw hook at %08x left as is",
             unsigned(g_model_draw_addr));
    g_model_draw_addr = 0;
  }
  g_read_vars_addr = 0;
  g_draw_mod = nullptr;  // a renderer loaded again may sit at the same address: bind anew
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) {
    CORE_LOG("water_mirror: d3d.ren not loaded at attach (characters stay in the mirror)");
    return;
  }
  const uintptr_t vars = reinterpret_cast<uintptr_t>(mod) + kReadVarsRva;
  if (core::hook::install(vars, kReadVarsBytes, reinterpret_cast<void*>(&read_vars_detour),
                          reinterpret_cast<void**>(&g_read_vars_orig), "d3d.ren ReadConsoleVariables (sky pass)"))
    g_read_vars_addr = vars;
  if (!g_hook_models) return;
  const uintptr_t at = reinterpret_cast<uintptr_t>(mod) + kModelDrawRva;
  if (core::hook::install(at, kModelDrawBytes, sizeof kModelDrawBytes, reinterpret_cast<void*>(&model_draw_detour),
                          reinterpret_cast<void**>(&g_model_draw_orig), "d3d.ren model draw (mirror characters)"))
    g_model_draw_addr = at;
}

void save_images() {
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  if (!ddraw11::read_mirror(&px, &w, &h)) {
    CORE_LOG("water_mirror: image FAILED (no mirror image)");
    return;
  }
  uint32_t drawn = 0;
  for (uint32_t& p : px) {
    if (p & 0x00ffffffu) ++drawn;  // RGB: the engine writes alpha 0 into its scene pixels
    p |= 0xff000000u;
  }
  std::vector<uint32_t> flip(px.size());
  for (int y = 0; y < h; ++y)
    std::memcpy(flip.data() + static_cast<size_t>(y) * w, px.data() + static_cast<size_t>(h - 1 - y) * w,
                static_cast<size_t>(w) * 4);
  const bool a = shot::save_bmp("water_mirror.bmp", px, w, h);
  const bool b = shot::save_bmp("water_mirror_flip.bmp", flip, w, h);
  CORE_LOG("water_mirror: image pass %llu %dx%d, drawn pixels %u of %u, %s", static_cast<unsigned long long>(g_st.passes),
           w, h, drawn, static_cast<unsigned>(px.size()),
           a && b ? "saved shots\\water_mirror.bmp + water_mirror_flip.bmp" : "save FAILED");
}

void sky_pass(uint8_t* cam, const float pos[3], const float rot[4], int lw, int lh, float fov_x, float fov_y, float h) {
  if (!g_read_vars_addr || !bind_draw_vars()) {
    ++g_sky.no_vars;
    return;
  }
  const double t0 = now_ms();
  const uint64_t d0 = ddraw11::mirror_stats().draws;
  const int rect[4] = {0, 0, lw, lh};
  if (!ddraw11::begin_mirror(0.5f, lw, lh, g_pass_height = h, true)) {
    ++g_st.no_target;
    record(Pass::no_target, h);
    return;
  }
  sun_view::place_camera(cam, pos, rot, rect, fov_x, fov_y);
  uint32_t kept = 0;
  const bool hold = sun_view::vis_hold(&kept);
  const uint32_t held = sun_view::vis_stamp();
  if (!hold) sun_view::vis_force(), ++g_sky.rebuilt;
  int32_t was[kDrawVars];
  for (size_t i = 0; i < kDrawVars; ++i) was[i] = *g_draw_var[i];
  render_attach::set_private_scenes(true);
  g_in_pass = true, g_off_now = kAllDrawVars;
  const int r = sun_view::render_camera(cam);
  g_in_pass = false, g_off_now = 0;
  render_attach::set_private_scenes(false);
  for (size_t i = 0; i < kDrawVars; ++i) *g_draw_var[i] = was[i];
  ddraw11::end_mirror();
  if (hold) sun_view::vis_release(kept, held);
  else sun_view::vis_force();
  const uint64_t draws = ddraw11::mirror_stats().draws - d0;
  const double ms = now_ms() - t0;
  g_last.draws = draws;
  record(r != 0 ? Pass::refused : Pass::ok, h);
  if (!g_sky.passes) {
    CORE_LOG("water_mirror: first sky pass: draws %llu, RenderCamera %d, list %s, %.3f ms",
             static_cast<unsigned long long>(draws), r, hold ? "held" : "rebuilt", ms);
    g_log_due = GetTickCount64() + 60000;
  }
  ++g_sky.passes;
  g_sky.draws += draws, g_sky.empty += draws == 0;
  g_sky.ms += ms;
  if (ms > g_sky.max_ms) g_sky.max_ms = ms;
  if (g_shot_pass && g_sky.passes == g_shot_pass) save_images();
  if (GetTickCount64() >= g_log_due) {
    g_log_due = GetTickCount64() + 60000;
    log_stats("60 s");
  }
}

void before_camera(uint8_t* game_cam) {
  if (!g_on) return;
  const bool light = sun_view::reflect_mode() == 2;
  const ddraw11::WaterStats ws = ddraw11::water_stats();
  g_last.w0 = ws, g_last.np = 0, g_last.draws = 0;
  if (!sun_view::water_key_on()) {  // L: reflection off (F5.7d2), no pass
    ++g_st.key_off;
    record(Pass::key_off, 0);
    return;
  }
  if (!readable(game_cam, kObjPos + 12)) return;
  float pos[3], rot[4];
  std::memcpy(pos, game_cam + kObjPos, sizeof pos);
  std::memcpy(rot, game_cam + kObjRot, sizeof rot);
  std::memcpy(g_last.eye, pos, sizeof pos);
  g_last.fwd_y = 2 * (rot[1] * rot[2] - rot[3] * rot[0]);  // forward (local +z) y: < 0 looking down
  if (!ws.water || ws.frames > ws.plane_frame + 2) {
    ++g_st.no_water;
    record(Pass::no_water, 0);
    return;
  }
  if (!g_gate.step(ws.vis_known, ws.vis_px, g_min_px)) {  // water only behind other things (F5.5g)
    ++g_st.hidden;
    record(Pass::hidden, 0);
    return;
  }
  // The plane with the most water triangles under the eye (D342): sloped or stepped water never puts the mirror
  // above the eye.
  float ys[8];
  unsigned long long tris[8];
  const int np = ddraw11::water_planes(ys, tris, 8);
  g_last.np = np;
  std::memcpy(g_last.ys, ys, sizeof ys);
  std::memcpy(g_last.tris, tris, sizeof tris);
  float h = 0;
  if (!core::water_reflect::choose_plane(ys, tris, np, pos[1], &h)) {
    ++g_st.under;
    record(Pass::under, 0);
    return;
  }
  const render_attach::Camera lc = render_attach::last_camera();
  const int lw = lc.rect[2] - lc.rect[0], lh = lc.rect[3] - lc.rect[1];
  if (render_attach::scenes() == 0 || lw <= 0 || lh <= 0 || !(lc.out_fov_x > 0)) return;
  uint8_t* cam = sun_view::own_camera(&g_cam);
  if (!cam) {
    ++g_st.refused;
    record(Pass::refused, h);
    return;
  }
  float mpos[3], mrot[4];
  core::water_reflect::mirror_pos(pos, h, mpos);
  core::water_reflect::mirror_quat(rot, mrot);
  if (light) {
    sky_pass(cam, mpos, mrot, lw, lh, lc.out_fov_x, lc.out_fov_y, h);
    return;
  }
  // The mirror image fills the whole target: its rect is the game scene's rect moved to the origin.
  const int rect[4] = {0, 0, lw, lh};
  const ddraw11::OffscreenStats s0 = ddraw11::mirror_stats();
  const double t0 = now_ms();
  const double d0 = ddraw11::draw_cpu_ms();
  // Clip a little above the plane: the water surface itself (at the plane) is not part of its own reflection.
  if (!ddraw11::begin_mirror(g_frac, lw, lh, g_pass_height = h + 2.0f)) {
    ++g_st.no_target;
    record(Pass::no_target, h);
    return;
  }
  sun_view::place_camera(cam, mpos, mrot, rect, lc.out_fov_x, lc.out_fov_y);
  const double v0 = now_ms();
  const bool own_list = sun_view::vis_begin(sun_view::kVisMirror, mpos, mrot);
  if (!own_list) sun_view::vis_force();  // the visible-leaf list from the mirror camera
  const double v1 = now_ms();
  render_attach::set_private_scenes(true);
  g_in_pass = true;
  const bool skip = g_skip && g_read_vars_addr && bind_draw_vars();
  int32_t was[kDrawVars] = {};
  if (skip) {
    for (size_t i = 0; i < kDrawVars; ++i) was[i] = *g_draw_var[i];
    g_off_now = g_skip;
  }
  ddraw11::mirror_census_pass(true);
  const int r = sun_view::render_camera(cam);
  ddraw11::mirror_census_pass(false);
  g_off_now = 0;
  if (skip)
    for (size_t i = 0; i < kDrawVars; ++i) *g_draw_var[i] = was[i];
  g_in_pass = false;
  render_attach::set_private_scenes(false);
  const double v2 = now_ms();
  ddraw11::end_mirror();
  const double v3 = now_ms();
  if (own_list) sun_view::vis_end(sun_view::kVisMirror, mpos, mrot);
  else sun_view::vis_force();  // and again from the game camera for its own scene
  g_st.vis_ms += (v1 - v0) + (now_ms() - v3);
  g_st.cam_ms += v2 - v1;
  const double ms = now_ms() - t0;
  g_st.our_ms += ddraw11::draw_cpu_ms() - d0;
  const ddraw11::OffscreenStats s1 = ddraw11::mirror_stats();
  ++g_st.passes;
  if (r != 0) ++g_st.refused;
  g_last.draws = s1.draws - s0.draws;
  record(r != 0 ? Pass::refused : Pass::ok, h);
  g_st.draws += s1.draws - s0.draws, g_st.vertices += s1.vertices - s0.vertices, g_st.clears += s1.clears - s0.clears;
  g_st.ms += ms;
  if (ms > g_st.max_ms) g_st.max_ms = ms;
  if (!g_first_logged) {
    g_first_logged = true;
    CORE_LOG("water_mirror: first pass: plane y %.1f, eye %.1f %.1f %.1f -> mirror %.1f %.1f %.1f, rot %.3f %.3f %.3f "
             "%.3f -> %.3f %.3f %.3f %.3f, rect %dx%d, fov %.2f x %.2f deg, RenderCamera %d, draws %llu vertices %llu "
             "clears %llu, %.3f ms",
             h, pos[0], pos[1], pos[2], mpos[0], mpos[1], mpos[2], rot[0], rot[1], rot[2], rot[3], mrot[0], mrot[1],
             mrot[2], mrot[3], lw, lh, lc.out_fov_x * 57.29578f, lc.out_fov_y * 57.29578f, r,
             static_cast<unsigned long long>(s1.draws - s0.draws), static_cast<unsigned long long>(s1.vertices - s0.vertices),
             static_cast<unsigned long long>(s1.clears - s0.clears), ms);
    g_log_due = GetTickCount64() + 60000;
  }
  if (g_shot_pass && g_st.passes == g_shot_pass) save_images();
  if (GetTickCount64() >= g_log_due) {
    g_log_due = GetTickCount64() + 60000;
    log_stats("60 s");
  }
}

void on_term() {
  if (g_on) log_stats("exit");
  if (g_on) ddraw11::mirror_census_log(g_st.passes);
  if (g_read_vars_addr) {
    core::hook::remove(g_read_vars_addr, "d3d.ren ReadConsoleVariables (sky pass)");
    g_read_vars_addr = 0;
  }
  if (g_model_draw_addr) {
    core::hook::remove(g_model_draw_addr, "d3d.ren model draw (mirror characters)");
    g_model_draw_addr = 0;
    g_model_draw_orig = nullptr;
  }
}

}  // namespace

bool in_pass() { return g_in_pass; }
float pass_height() { return g_pass_height; }

void log_state(const char* why) {
  if (!g_on) return;
  const ddraw11::WaterStats w = ddraw11::water_stats();
  const ddraw11::WaterStats& a = g_last.w0;
  char pl[300];
  planes_text(g_last, pl, sizeof pl);
  CORE_LOG("water_mirror: state (%s): %s, plane %.1f, eye %.1f %.1f %.1f, forward y %.3f, planes [%s], pass draws "
           "%llu; water draws since: offered %llu water %llu planar %llu no mirror %llu (last miss plane %.1f)",
           why, pass_name(g_last.r), g_last.h, g_last.eye[0], g_last.eye[1], g_last.eye[2], g_last.fwd_y, pl,
           static_cast<unsigned long long>(g_last.draws), static_cast<unsigned long long>(w.candidates - a.candidates),
           static_cast<unsigned long long>(w.water - a.water), static_cast<unsigned long long>(w.planar - a.planar),
           static_cast<unsigned long long>(w.no_mirror - a.no_mirror), w.miss_plane);
}

void install() {
  g_on = core::ini::get_int("Render", "WaterMirror", 0) != 0;
  // The model draw hook lives here; models hidden behind walls (wall_cover) and its meter need it without a mirror too.
  const bool models = render_backend::ours() && (core::ini::get_int("Render", "WallSkip", 1) != 0 ||
                                                 core::ini::get_int("Debug", "OcclCensus", 0) != 0);
  if (!g_on) {
    if (!models) return;
    g_hook_models = true;
    render_attach::on_attach(&on_attach);
    render_attach::on_term(&on_term);
    return;
  }
  if (!render_backend::ours()) {
    CORE_LOG("water_mirror: skipped (needs our renderer)");
    g_on = false;
    return;
  }
  const int pct = core::ini::get_int("Render", "WaterMirrorScale", 100);  // full resolution (D339)
  g_frac = (pct >= 10 && pct <= 100 ? pct : 100) / 100.0f;
  g_shot_pass = static_cast<uint32_t>(core::ini::get_int("Debug", "WaterMirrorShot", 0));
  g_min_px = core::ini::get_int("Debug", "WaterMirrorMinPx", 64);
  g_skip = static_cast<uint32_t>(core::ini::get_int("Debug", "WaterMirrorSkip", 0)) & kAllDrawVars;
  if (g_skip) CORE_LOG("water_mirror: engine draw switches off in the full pass: mask %x (WaterMirrorSkip)", g_skip);
  g_chars = core::ini::get_int("Render", "WaterMirrorChars", 1) != 0;
  // 1: draw groups + model calls timed; 2: model calls only (no stack scans in the timed calls)
  const int census = core::ini::get_int("Debug", "WaterMirrorCensus", 0);
  g_census = census != 0;
  ddraw11::set_mirror_census(census == 1);
  // The hook only when characters are dropped or timed, or for the mirror_props meter (F5.7h2b1).
  g_hook_models = !g_chars || g_census || mirror_props::on() || models;
  render_attach::on_attach(&on_attach);
  sun_view::on_before_camera(&before_camera);
  render_attach::on_term(&on_term);
  CORE_LOG("water_mirror: on (%s), scale %.0f%%, image at pass %u, characters %s",
           core::ini::get_int("Render", "WaterMirror", 0) == 2 ? "light" : "full", g_frac * 100.0f, g_shot_pass,
           g_chars ? "on" : "off");
}

}  // namespace mm9r::water_mirror
