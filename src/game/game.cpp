#include "game/game.h"

#include <cstdio>
#include <string>

#include "core/crash.h"
#include "core/heap_shim.h"
#include "core/hid_guard.h"
#include "core/hook.h"
#include "core/hotkey.h"
#include "core/mark.h"
#include "core/ini.h"
#include "core/log.h"
#include "ddraw11/ddraw11.h"
#include "core/memory_log.h"
#include "core/meters.h"
#include "core/pe.h"
#include "game/dark_models.h"
#include "game/day_fog.h"
#include "game/loot_bags.h"
#include "game/ddraw_meter.h"
#include "game/load_anim.h"
#include "game/auto_load.h"
#include "game/frame_cap.h"
#include "game/cpu_profile.h"
#include "game/hang_meter.h"
#include "game/char_light.h"
#include "game/skin_proof.h"
#include "game/skin_tiles.h"
#include "game/doorway_fix.h"
#include "game/full_detail.h"
#include "game/model_light_meter.h"
#include "game/dyn_light_meter.h"
#include "game/sun_clock.h"
#include "game/sun_meter.h"
#include "game/world_lm.h"
#include "game/sun_view.h"
#include "game/water_mirror.h"
#include "game/world_cull.h"
#include "game/mirror_flush.h"
#include "game/occl_census.h"
#include "game/mirror_gpu.h"
#include "game/mirror_props.h"
#include "game/rain_state.h"
#include "game/item_meter.h"
#include "game/loot_identify.h"
#include "game/party_light.h"
#include "game/pace_meter.h"
#include "game/step_timing.h"
#include "game/text_table_fix.h"
#include "game/render_backend.h"
#include "game/shot_meter.h"
#include "game/save_meter.h"
#include "game/map_fog.h"
#include "game/map_screen.h"
#include "game/save_list.h"
#include "game/stall_meter.h"
#include "game/ui2d_meter.h"
#include "game/create_meter.h"
#include "game/create_fix.h"
#include "game/sound_meter.h"
#include "game/mouse_look.h"
#include "game/mouse_speed.h"
#include "game/widescreen.h"
#include "game/window_map.h"
#include "game/version.h"

namespace mm9r {
namespace {

bool g_active = false;
bool g_startup_meter = false;
bool g_hid_guard = false;
DWORD g_t_attach = 0;

// lithtech.exe of the GOG build with TELP 1.3 (docs/research/binaries.md).
constexpr uint32_t kKnownExeTimestamp = 0x3c7bfcd1;

std::wstring exe_dir() {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) *slash = 0;
  return path;
}

bool is_game_process() {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  const wchar_t* name = wcsrchr(path, L'\\');
  name = name ? name + 1 : path;
  if (_wcsicmp(name, L"lithtech.exe") == 0) return true;
  wchar_t host[16];
  return GetEnvironmentVariableW(L"MM9R_HOST", host, 16) && _wcsicmp(host, L"test") == 0;
}

// Input manager Init (docs/research/input_window.md): the function that calls DirectInputCreateA at
// 0x430701 and then the EnumDevices that crashes with the G533 dongle. Observed only: logs that our code
// is in place before it runs.
constexpr uintptr_t kInputInit = 0x4306da;
constexpr uint8_t kInputInitBytes[] = {0x56, 0xe8, 0xca, 0x9c, 0xff, 0xff, 0xbe, 0x58, 0xd0, 0x49, 0x00};
void* g_input_init_orig = nullptr;

extern "C" void __cdecl mm9r_note_input_init() {
  if (g_startup_meter) CORE_LOG("startup: input Init (0x4306da) entered %lu ms after attach", GetTickCount() - g_t_attach);
}

// Naked: the observer needs no knowledge of the function's arguments or convention.
__declspec(naked) void input_init_detour() {
  __asm {
    pushad
    pushfd
    call mm9r_note_input_init
    popfd
    popad
    jmp dword ptr [g_input_init_orig]
  }
}

void install_hooks() {
  core::hook::install(kInputInit, kInputInitBytes, reinterpret_cast<void*>(&input_init_detour), &g_input_init_orig,
                      "input_init (observer)");
}

void log_stamp(HMODULE self) {
  HMODULE exe = GetModuleHandleW(nullptr);
  char exe_name[MAX_PATH];
  core::pe::module_name(exe, exe_name, sizeof(exe_name));
  const uint32_t ts = core::pe::timestamp(exe);
  CORE_LOG("MM9Revival %s | dinput.dll stamp %08x | host %s stamp %08x size %08x (%s)", MM9R_VERSION,
           core::pe::timestamp(self), exe_name, ts, core::pe::image_size(exe),
           ts == kKnownExeTimestamp ? "known build" : "UNKNOWN build: hooks will skip");
}

}  // namespace

bool active() { return g_active; }

void attach(HMODULE self) {
  if (!is_game_process()) return;
  g_active = true;
  g_t_attach = GetTickCount();
  const std::wstring dir = exe_dir() + L"\\mm9revival";
  CreateDirectoryW(dir.c_str(), nullptr);
  core::ini::set_path((dir + L"\\mm9revival.ini").c_str());
  core::ini::set_override_env(L"MM9R_INI_OVERRIDE");  // tools/ab_run.ps1
  core::log::init((dir + L"\\mm9revival.log").c_str());
  log_stamp(self);
  // AppCompat shims in this process (GOG's sdb applies EmulateHeap to lithtech.exe; docs/research/emulate_heap.md).
  CORE_LOG("startup: AcGenral.dll (AppCompat shims) %s", GetModuleHandleW(L"AcGenral.dll") ? "loaded" : "not loaded");
  // Its allocation side taken over before the exe's C runtime makes its heap. [Fixes] EmulateHeapOff: 1 (default,
  // D219) game modules keep the emulated heaps, Windows / driver / our calls go real (the F5.5 freezes were d3d11 on
  // the shim's one lock; the game needs the tolerant heap: NPC talk crash in cshell HeapFree); 2 every call real
  // (D212); 0 the shim left whole (A/B).
  const int heap_mode = core::ini::get_int("Fixes", "EmulateHeapOff", 1);
  if (heap_mode == 1 || heap_mode == 2) {
    HMODULE exe = GetModuleHandleW(nullptr);
    const bool exe_hooked = core::heap_shim::import_points_into_shim(exe, "GetProcessHeap");
    const core::heap_shim::Result hr = core::heap_shim::route_alloc_side(
        heap_mode == 1 ? core::heap_shim::Mode::by_caller : core::heap_shim::Mode::all_real);
    if (hr.shim_loaded)
      CORE_LOG("heap_shim: EmulateHeap allocation side (mode %d): %d taken over, %d not hooked, %d refused (%s); exe "
               "import of GetProcessHeap %s", heap_mode, hr.redirected, hr.not_hooked, hr.refused, hr.detail,
               exe_hooked ? "pointed into the shim" : "not into the shim");
  } else {
    CORE_LOG("heap_shim: off ([Fixes] EmulateHeapOff=%d): EmulateHeap left whole", heap_mode);
  }
  ddraw11::set_shader_cache((dir + L"\\shaders.bin").c_str());  // compiled shaders across runs (F5.5)
  if (!core::ini::override_file().empty())
    CORE_LOG("ini: override file %ls (its keys win over mm9revival.ini)", core::ini::override_file().c_str());

  core::meters::configure("Debug", "TestProfile");

  core::meters::add("hooks", core::meters::Class::light, "which hooks/patches installed or skipped, and why");
  const bool crash_on = core::meters::add("crash", core::meters::Class::light,
                                          "first fault per address (regs, stack) + minidump on fatal exceptions");
  if (crash_on) {
    core::crash::Settings cs;
    cs.dump_dir = dir;
    cs.dump_prefix = L"mm9revival_";
    cs.dump_mode = core::ini::get_int("Debug", "CrashDump", 1);
    cs.report = core::ini::get_int("Debug", "CrashReport", 1);
    cs.helper_exe = dir + L"\\crashdump.exe";
    HMODULE exe = GetModuleHandleW(nullptr);
    cs.code_lo = reinterpret_cast<uintptr_t>(exe);
    cs.code_hi = cs.code_lo + core::pe::image_size(exe);
    core::crash::install(cs);
  }
  if (core::meters::add("snapshot_key", core::meters::Class::light, "full-memory snapshot of a live state on a key"))
    core::crash::start_snapshot_key(core::parse_hotkey(core::meters::test_key("SnapshotKey", "Num/").c_str()));
  if (core::meters::add("mark_key", core::meters::Class::light,
                        "the moment the player saw something wrong, with frame number and memory"))
    core::mark::start(core::meters::test_key("MarkKey", "Num9").c_str());
  g_startup_meter = core::meters::add("startup", core::meters::Class::light,
                                      "our code runs before input Init / DirectInputCreate; their timing and callers");
  const bool mem = core::meters::add("memory", core::meters::Class::light,
                                     "address space and private memory every 60 s, session peak at exit");
  const bool mem_trace = core::meters::add("memory_trace", core::meters::Class::heavy,
                                           "the same memory sample every second (find the moment of a spike)");
  if (mem || mem_trace) core::memory_log::start(mem_trace ? 1000 : 60000);

  // Before the engine reads autoexec.cfg.
  mm9r::mouse_speed::apply(exe_dir());

  // NPC talk crash: text tables read past their buffer (F2.6); before the game modules load.
  mm9r::text_table_fix::install();

  // Startup crash with some USB devices plugged (Logitech G533 dongle): docs/research/crashes_guards.md.
  g_hid_guard = core::ini::get_bool("Fixes", "HidGuard", true);
  if (core::meters::add("hid_guard", core::meters::Class::light,
                        "HID collections rejected because they would overrun DirectInput's axis pool"))
    CORE_LOG("hid_guard: %s ([Fixes] HidGuard)", g_hid_guard ? "on" : "OFF: stock DirectInput behavior");

  // Which DirectDraw the renderer uses: GOG wrapper or ours on Direct3D 11 (D32, D40); before the ddraw_api meter.
  core::meters::add("render11", core::meters::Class::light,
                    "our D3D11 renderer ([Render] Backend=revival): device, window, unsupported calls, totals at exit");
  {
    const bool overlay = core::meters::add(
        "overlay", core::meters::Class::heavy,
        "on-screen counter at start (FPS, frame time avg/p99/max, present mode, limiter, filters); key toggles it (ours)");
    const bool filter_key = core::meters::add(
        "filter_key", core::meters::Class::heavy,
        "a key cycles the 2D filter point/bilinear/sharp/bicubic/lanczos during the game ([Debug] FilterKey, ours)");
    mm9r::render_backend::install(overlay, filter_key);
  }
  // Window and mouse as under the GOG wrapper (D44-D47); the meter logs the window-procedure chain.
  mm9r::window_map::install(mm9r::render_backend::ours(),
                            core::meters::add("wndproc", core::meters::Class::light,
                                              "who subclasses the game window and when (both backends); first "
                                              "mouse clicks mapped to game coordinates (ours)"));
  // More saves (G1b1, D409-D413): list by file with scroll, a slot of its own per save, loads by the .HDR slot.
  // Before the shot meter: its scroll bar is drawn before the swap, so shots see it.
  mm9r::save_list::install(core::meters::add("save_list", core::meters::Class::light,
                                             "save/load screen list (rows, scroll), slot given to each save and load"));
  // Explored areas per save (G2b2, D421): recorded on both backends, shown by our map screen.
  mm9r::map_fog::install(core::meters::add("map_fog", core::meters::Class::light,
                                           "explored areas: first positions after a world load, floor changes, record "
                                           "files, what each map opening reveals"));
  // Map screen with zoom and drag (G2b1, D424, D427).
  const bool map_pos = core::meters::add("map_pos", core::meters::Class::light,
                                         "map screen: our world-to-pixel result against the screen's own at each "
                                         "opening, image loaded, zoom and drag (revival)");
  const bool map_flags = core::meters::add("map_flags", core::meters::Class::light,
                                           "map flags: shown at each opening, placed, notes, deleted; game keys held "
                                           "back while a note is typed (revival)");
  if (mm9r::render_backend::ours()) mm9r::map_screen::install(map_pos, map_flags);
  if (core::meters::add("shot", core::meters::Class::light,
                        "renderer screenshots (BMP) at [Debug] ShotFrames or on ShotKey, for A/B between backends"))
    mm9r::shot::install(mm9r::render_backend::ours() ? "ours" : "gog");
  // Why the 2D filter drops while saving (F3.4d, saves_state.md): after the shot meter (internal shots).
  if (core::meters::add("save", core::meters::Class::light,
                        "save button, SaveGame and thumbnail: time, our 2D path counters (quads, filtered blits, point "
                        "rects, CPU pixels, readbacks) per span and per frame around the save; internal shots"))
    mm9r::save_meter::install();
  // Automatic A/B runs: load a save from the main menu, shots at world frames, quit (F3.3a, D53).
  mm9r::auto_load::install();

  // Menu-opening and load stalls: docs/research/performance.md.
  if (core::meters::add("stall", core::meters::Class::light,
                        "frames >= 100 ms with time in surface tiling/creation and world load; world load times"))
    mm9r::stall::install(core::meters::add("stall_detail", core::meters::Class::heavy,
                                           "each OptimizeSurface call (new/retile, size, callers) and render-thread file reads"));

  // Game time vs real time (server step clamped to >= 10 ms): docs/research/main_loop_timing.md.
  if (core::meters::add("hang", core::meters::Class::light,
                         "where the render thread is when no frame is shown for 1 s (stack samples every 250 ms)"))
    mm9r::hang::install();
  // Where the render thread spends its CPU while frames flow (F5.5b draw-path cost).
  if (core::meters::add("cpu_profile", core::meters::Class::heavy,
                        "render thread sampled every ~1 ms while frames flow: module, address and our function that led "
                        "there (top lists at exit)"))
    mm9r::cpu_profile::install();
  if (core::meters::add("pace", core::meters::Class::light,
                        "server steps per second, game time vs wall time, share of steps < 10 ms"))
    mm9r::pace::install();
  // Sounds that never stop (F5.9, audio.md): engine instances, loops, Miles samples.
  if (core::meters::add("sound", core::meters::Class::light,
                        "which sound loops or repeats and never stops: instances, loops, kills, Miles orphans"))
    mm9r::sound_meter::install();

  // Server step clamp and animation ms above 60 fps (F3.6a, D37, D76): before the cap, which reads
  // high_fps_allowed() for MaxFps=auto.
  mm9r::step_timing::install(
      core::meters::add("anim", core::meters::Class::light,
                        "real time vs whole ms handed to model animations (server per step, client per frame)"),
      core::meters::add("timing_key", core::meters::Class::heavy,
                        "a key toggles stock step timing (10 ms clamp, no carry) and the configured one ([Debug] TimingKey)"));

  // 60 fps cap with even pacing (D33, D38): docs/research/main_loop_timing.md.
  {
    const bool ft = core::meters::add("frametime", core::meters::Class::light,
                                      "frame-start intervals per limiter mode (p50/p99/max, spread), limiter overshoot");
    const bool key = core::meters::add("limiter_key", core::meters::Class::heavy,
                                       "a key cycles the limiter mode during the game ([Debug] LimiterKey)");
    mm9r::frame_cap::install(ft, key);
  }

  // HUD/menu layout and camera FOV: docs/research/hud_ui.md, camera.md (D31).
  if (core::meters::add("ui2d", core::meters::Class::light,
                        "each distinct 2D draw (surface, rects, game-code caller), scene FOV/rect, mouse clicks"))
    mm9r::ui2d::install();
  // Character creation: commands, clicks on its controls, name edit caret (F4.3b, hud_ui.md).
  if (core::meters::add("create", core::meters::Class::light,
                        "character creation: screen commands (face/keys 1-4), clicks its controls take or refuse, "
                        "name edit caret and centered text x"))
    mm9r::create_meter::install();
  mm9r::create_fix::install();

  // Widescreen projection (F4.1, D79-D81): after ui2d, whose scene/blit observers log the game's own values.
  mm9r::widescreen::install(mm9r::render_backend::ours(),
                            core::meters::add("wide", core::meters::Class::light,
                                              "widescreen: logical mode, patch, scene FOV in -> out, scene rects, "
                                              "totals; hud: edge-group controls, side clicks, cursor"));

  // Model lighting inputs per model (F5.0, effects.md): why some faces look lit by a spotlight (D101).
  {
    const bool ml = core::meters::add("model_light", core::meters::Class::heavy,
                                      "per model: grid/sun/add colors, sun visibility and each light picked (position, "
                                      "radius, color), first time and every ModelLightEvery scenes");
    // Characters vs props for the sun shadows (F5.3a, sun_lighting.md).
    const bool cc = core::meters::add("caster_class", core::meters::Class::heavy,
                                      "per model data + object flags seen: node/animation/child counts, raw object "
                                      "dwords (characters vs props)");
    mm9r::model_light::install(ml, cc);
  }
  // Dynamic light list per scene and pass (F5.6d1, point_lights.md).
  if (core::meters::add("dyn_lights", core::meters::Class::heavy,
                        "dynamic light list per rendered scene (d3d.ren 0x10026b50): game-view lists when they change, "
                        "each new light object (id, flags, position, radius, color), totals per pass at Term"))
    mm9r::dyn_light::install();
  // Engine sun, scene light scale and game clock; whole world geometry at each world load (F5.3a, sun_lighting.md).
  if (core::meters::add("sun", core::meters::Class::light,
                        "engine sun direction/color, SceneDesc light vectors and game clock at world start and every "
                        "SunEvery scenes"))
    mm9r::sun_meter::install_sun();
  // Sun by the game clock on maps with day and night but no baked sun (F5.6b1, day_night.md): after the sun meter, so
  // its world-start line shows the engine's own sun.
  mm9r::sun_clock::install();
  // Models in dark closed places stay dark (F5.6i): the engine's light grid without the lights behind walls.
  mm9r::dark_models::install();
  if (core::meters::add("world_geo", core::meters::Class::light,
                        "at each world load: world models, BSP polygons, vertices, triangles and bounds walked from "
                        "the renderer's context"))
    mm9r::sun_meter::install_world_geo();
  // Baked world lightmaps with geometry and page texels at each world load (F5.6a, world_light.md).
  if (core::meters::add("world_lm", core::meters::Class::heavy,
                        "at each world load: every world polygon with plane, vertices, lightmap origin/size/axis/page "
                        "and the page texels, to mm9revival\\world_lm_<n>.bin (tools/wlight.py --runtime)"))
    mm9r::world_lm::install();
  // Every client object (characters and props, drawn or not) from the engine's object manager (F5.3a2).
  if (core::meters::add("object_list", core::meters::Class::light,
                        "all client objects per type from the engine's object manager, each model with position, "
                        "model data counts and the character/prop rule, after each world load and every "
                        "ObjectListEvery scenes"))
    mm9r::sun_meter::install_object_list();
  // Dead monsters stand up and die again after a load (G4a): stock bug, the game restarts the restored animation;
  // the anim_set meter logs every model animation change and time set after each world load.
  mm9r::load_anim::install(core::meters::add(
      "anim_set", core::meters::Class::heavy,
      "after each world load: every model animation change and animation time set (server API and tracker), with "
      "the object, the previous animation and time, the new value and the caller"));
  // Full model detail: no per-model far cut, LOD 0 always (D167), game view and sun pass; model_limits meter.
  mm9r::full_detail::install();
  // Rooms that vanish while the camera stands in a doorway (F5.8): stock bug, portal box test of d3d.ren.
  mm9r::doorway_fix::install();
  // Model vertex lighting probe (F5.3c1): engine sun visibility, specular field of model vertices.
  mm9r::char_light::install();
  // Mirror props data (F5.7h2b1, D536-D539): before skin_tiles and water_mirror, which read whether it is on.
  mm9r::mirror_props::install(core::meters::add(
      "mirror_props", core::meters::Class::heavy,
      "mirror pass props (d3d.ren model draw 0x74010) vs the game view: pose age and world nodes, pieces, light-call "
      "colors of the frame before and the same frame, draw textures/states/types, ms per prop, every 60 s and Term"));
  // Skin proof (F5.6j2b, D507): world pose once per frame reprojected into tiles vs the engine's tile vertices.
  mm9r::skin_proof::install();
  // GPU tiles (F5.6j2b2, D510-D513): one game-view pose per frame drawn by our renderer into the lamp tiles.
  mm9r::skin_tiles::install();
  // The engine's RenderObjects of the nearby characters from our sun camera into an offscreen map (F5.3a3), the sun
  // map's world layer and the character shadows read from it (F5.3b2): on with [Render] Shadows (default 0 until the
  // per-character maps, D171) or the [Debug] SunObjects key (map images and checks, D127).
  // With Shadows off it runs only the cpu_cost / vis_cost meters (F5.5 FPS baseline).
  mm9r::sun_view::install();
  // Planar water reflection proof (F5.7d1): the scene from a camera mirrored in the water plane, [Render] WaterMirror.
  mm9r::water_mirror::install();
  mm9r::world_cull::install();
  // GPU mirror proof (F5.7h2a): the mirror pass's world polygon draws vs the vertices built from the polygon data.
  mm9r::mirror_gpu::install(core::meters::add(
      "mirror_gpu", core::meters::Class::heavy,
      "mirror pass world polygon draws (d3d.ren 0x10066bc0) vs core::mirror_geo vertices: screen px, depth, rhw, u/v, "
      "lightmap u/v errors, polygons without a texture record, every 60 s and at Term"));
  mm9r::mirror_flush::install(core::meters::add(
      "mirror_flush", core::meters::Class::heavy,
      "mirror pass world draw steps: ms of the lightmapped, one-pass and translucent steps, polygons and the groups one "
      "draw could hold (texture + lightmap page), at Term"));
  // Scenery hidden behind walls (F5.5ib6): [Debug] OcclCensus, off by default.
  mm9r::occl_census::install();
  // Rain drops on water (F5.7f2, D372): where the game rains now ([Render] WaterRain, `rain` meter).
  mm9r::rain_state::install();
  // Torchlight around the party (F5.6d3, D395-D397): spell state from the client party (`party_light` meter).
  mm9r::party_light::install();
  // Day and night fog by the clock, far distance under a clear sky ([Fixes] DayFog, [Render] DrawFar).
  mm9r::day_fog::install();
  // Loot bags stay until taken and show in half a second ([Fixes] LootBags).
  mm9r::loot_bags::install();
  // Items of the loot screen and who could identify them (G3a, docs/research/items.md): `items` meter, reads only.
  mm9r::item_meter::install();
  mm9r::loot_identify::install();

  // Every DirectDraw 7 / Direct3D 7 method, state and surface format the renderer uses (F3.1, rendering.md).
  if (core::meters::add("ddraw_api", core::meters::Class::heavy,  // ~8000 counted calls per frame in DRANGHEIMCITY
                        "each DDraw7/D3D7 method called (first caller), states and values, surface formats, draw types"))
    mm9r::ddraw_meter::install();

  mm9r::mouse_look::install(core::meters::add(
      "mouse_look", core::meters::Class::light,
      "mouse look: frames in which the view stood still in the middle of a mouse motion, total motion, at exit"));

  install_hooks();
  const core::hook::Stats& st = core::hook::stats();
  CORE_LOG("hooks: %d installed, %d skipped", st.installed, st.skipped);
  core::meters::log_all();
}

void detach(bool process_terminating) {
  if (!g_active) return;
  core::memory_log::stop();
  stall::finish();
  pace::finish();
  sound_meter::finish();
  step_timing::finish();
  frame_cap::finish();
  ui2d::finish();
  create_meter::finish();
  widescreen::finish();
  mouse_look::finish();
  ddraw_meter::finish();
  render_backend::finish();
  cpu_profile::finish();
  {
    const core::heap_shim::Counts hc = core::heap_shim::counts();
    if (hc.shim || hc.real)
      CORE_LOG("heap_shim: by caller: %ld calls to the shim (game), %ld real, %ld module ranges", hc.shim, hc.real,
               hc.ranges);
  }
  CORE_LOG("session end (%s)", process_terminating ? "process exit" : "dll unload");
  core::log::shutdown();
}

void before_dinput() {
  if (g_active && g_hid_guard) core::hid_guard::install();
}

void note_dinput_call(const char* func, unsigned version, void* caller, long hr) {
  if (!g_active || !g_startup_meter) return;
  char at[160];
  core::pe::where(reinterpret_cast<uintptr_t>(caller), at, sizeof(at));
  CORE_LOG("startup: %s(version %#x) from %s -> hr %08lx, %lu ms after attach", func, version, at,
           static_cast<unsigned long>(hr), GetTickCount() - g_t_attach);
}

}  // namespace mm9r
