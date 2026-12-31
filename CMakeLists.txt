cmake_minimum_required(VERSION 3.25)
project(MM9Revival LANGUAGES C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "The game is 32-bit: configure with -A Win32 (use the x86 preset).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static CRT: no VC++ redistributable on the player's machine.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_compile_options(/W4 /permissive- /utf-8)
# Release keeps symbols so crash addresses inside our DLL can be named; /OPT restores what /DEBUG turns off.
add_compile_options($<$<CONFIG:Release>:/Zi>)
add_link_options($<$<CONFIG:Release>:/DEBUG> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)

include(FetchContent)
FetchContent_Declare(minhook
  URL https://github.com/TsudaKageyu/minhook/archive/refs/tags/v1.3.3.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_GetProperties(minhook)
if(NOT minhook_POPULATED)
  FetchContent_Populate(minhook)
endif()
add_library(minhook STATIC
  ${minhook_SOURCE_DIR}/src/buffer.c
  ${minhook_SOURCE_DIR}/src/hook.c
  ${minhook_SOURCE_DIR}/src/trampoline.c
  ${minhook_SOURCE_DIR}/src/hde/hde32.c
)
set_target_properties(minhook PROPERTIES LINKER_LANGUAGE C)
target_compile_options(minhook PRIVATE /W0)
target_include_directories(minhook PUBLIC ${minhook_SOURCE_DIR}/include)

# Generic core: never names the game (checked by tools/check.ps1).
add_library(core STATIC
  src/core/log.cpp
  src/core/ini.cpp
  src/core/hook.cpp
  src/core/iat.cpp
  src/core/crash.cpp
  src/core/meters.cpp
  src/core/memory_log.cpp
  src/core/hotkey.cpp
  src/core/mark.cpp
  src/core/pe.cpp
  src/core/hid_guard.cpp
  src/core/heap_shim.cpp
  src/core/fast_clock.cpp
  src/core/frame_stats.cpp
  src/core/pace_stats.cpp
  src/core/step_carry.cpp
  src/core/frame_limiter.cpp
  src/core/frametime_stats.cpp
  src/core/first_seen.cpp
  src/core/stack_scan.cpp
  src/core/thread_sample.cpp
  src/core/com_meter.cpp
  src/core/d3d7_meter.cpp
  src/core/rez.cpp
)
target_include_directories(core PUBLIC src)
target_link_libraries(core PUBLIC minhook)

# DirectDraw 7 / Direct3D 7 on Direct3D 11 (D32): generic, never names the game (checked).
add_library(ddraw11 STATIC
  src/ddraw11/format.cpp
  src/ddraw11/caps.cpp
  src/ddraw11/gpu.cpp
  src/ddraw11/surface.cpp
  src/ddraw11/directdraw.cpp
  src/ddraw11/device.cpp
  src/ddraw11/skin_tile.cpp
  src/ddraw11/sun_map.cpp
  src/ddraw11/water.cpp
)
target_link_libraries(ddraw11 PUBLIC core d3d11 dxgi d3dcompiler dxguid gdi32)

# The entry DLL: loaded by the game exe through its DINPUT.dll import (D19).
add_library(dinput SHARED
  src/game/dllmain.cpp
  src/game/dinput_proxy.cpp
  src/game/game.cpp
  src/game/stall_meter.cpp
  src/game/pace_meter.cpp
  src/game/sound_meter.cpp
  src/game/load_anim.cpp
  src/game/rain_state.cpp
  src/game/party_light.cpp
  src/game/day_fog.cpp
  src/game/loot_bags.cpp
  src/game/item_meter.cpp
  src/game/loot_identify.cpp
  src/game/frame_cap.cpp
  src/game/step_timing.cpp
  src/game/render_attach.cpp
  src/game/ui2d_meter.cpp
  src/game/create_meter.cpp
  src/game/create_fix.cpp
  src/game/text_table_fix.cpp
  src/game/ddraw_meter.cpp
  src/game/render_backend.cpp
  src/game/widescreen.cpp
  src/game/hud_edges.cpp
  src/game/side_art.cpp
  src/game/window_map.cpp
  src/game/mouse_speed.cpp
  src/game/mouse_look.cpp
  src/game/cpu_profile.cpp
  src/game/hang_meter.cpp
  src/game/auto_load.cpp
  src/game/shot_meter.cpp
  src/game/save_list.cpp
  src/game/map_fog.cpp
  src/game/map_screen.cpp
  src/game/save_meter.cpp
  src/game/char_light.cpp
  src/game/skin_proof.cpp
  src/game/skin_tiles.cpp
  src/game/dark_models.cpp
  src/game/fps_drops.cpp
  src/game/gpu_clock.cpp
  src/game/cpu_core.cpp
  src/game/full_detail.cpp
  src/game/doorway_fix.cpp
  src/game/model_light_meter.cpp
  src/game/dyn_light_meter.cpp
  src/game/sun_clock.cpp
  src/game/sun_meter.cpp
  src/game/world_lm.cpp
  src/game/sun_view.cpp
  src/game/water_mirror.cpp
  src/game/world_cull.cpp
  src/game/mirror_gpu.cpp
  src/game/mirror_flush.cpp
  src/game/occl_census.cpp
  src/game/wall_cover.cpp
  src/game/mirror_props.cpp
  src/game/heap_new.cpp
  src/game/dinput.def
)
target_link_libraries(dinput PRIVATE core ddraw11 delayimp)
# Loaded on first use, after core::heap_shim turned the EmulateHeap allocation side off (docs/research/emulate_heap.md):
# a static import initializes before our DllMain and could keep the emulated process heap.
target_link_options(dinput PRIVATE /DELAYLOAD:d3d11.dll /DELAYLOAD:d3dcompiler_47.dll)
set_target_properties(dinput PROPERTIES OUTPUT_NAME dinput)

# Dump helper process started by the crash handler (core/dump_ipc.h); deployed to <game>\mm9revival\.
add_executable(crashdump WIN32 src/crashdump/main.cpp src/crashdump/report.cpp)
target_include_directories(crashdump PRIVATE src)
target_link_libraries(crashdump PRIVATE shell32 user32)

# The launcher (F6b, D466-D487): MM9Revival.exe, page drawn from the game's art read at run time.
add_library(launcher_lib STATIC
  src/launcher/canvas.cpp
  src/launcher/sheet_font.cpp
  src/launcher/options.cpp
  src/launcher/page.cpp
  src/launcher/install.cpp
  src/launcher/play.cpp
)
target_include_directories(launcher_lib PUBLIC src)
target_link_libraries(launcher_lib PUBLIC core ole32 shell32 uuid advapi32 user32)
add_executable(launcher WIN32 src/launcher/main.cpp)
set_target_properties(launcher PROPERTIES OUTPUT_NAME MM9Revival)
# The renderer's shader list and compiler (F6d); its DLLs load only when a shader has to be compiled.
target_link_libraries(launcher PRIVATE ddraw11 delayimp)
target_link_options(launcher PRIVATE /DELAYLOAD:d3d11.dll /DELAYLOAD:d3dcompiler_47.dll)
target_link_libraries(launcher PRIVATE launcher_lib shcore shell32 gdi32 user32 comctl32)

# The uninstaller (F6c, D479): mm9revival/Uninstall.exe.
add_executable(uninstall WIN32 src/uninstall/main.cpp)
set_target_properties(uninstall PROPERTIES OUTPUT_NAME Uninstall)
target_link_libraries(uninstall PRIVATE launcher_lib shell32 user32 comctl32)

add_executable(launcher_tests tests/launcher_tests.cpp)
target_link_libraries(launcher_tests PRIVATE launcher_lib)

# Automatic tests: in-memory core tests and a host that loads the proxy like the game does.
add_executable(core_tests tests/core_tests.cpp)
target_link_libraries(core_tests PRIVATE core)

# The game's own text table loaders over a test heap, stock and fixed (F2.6).
add_executable(text_table_tests tests/text_table_tests.cpp src/game/text_table_fix.cpp)
target_link_libraries(text_table_tests PRIVATE core)

# The Identify Item rule against the game's own function (G3a).
add_executable(item_rule_tests tests/item_rule_tests.cpp)
target_link_libraries(item_rule_tests PRIVATE core)

# Model vertex positions against the renderer's own function (F5.5ib5b).
add_executable(model_vert_tests tests/model_vert_tests.cpp)
target_link_libraries(model_vert_tests PRIVATE core)

# World polygon walk and vertex fog against the renderer's own code (F5.5ib3a).
add_executable(world_cull_tests tests/world_cull_tests.cpp)
target_link_libraries(world_cull_tests PRIVATE core)

# DirectInput probe (tools/diprobe): reproduces the game's device enumeration with any dinput.dll placed
# next to it; the dongle crash test runs it with our proxy (tests/run_tests.py).
add_executable(diprobe tools/diprobe/diprobe.c)
target_link_libraries(diprobe PRIVATE user32)

add_executable(proxy_host tests/proxy_host.cpp)
# Imports DINPUT.dll exactly like the game exe, so the loader picks our copy next to the host.
target_link_libraries(proxy_host PRIVATE dinput)
add_dependencies(proxy_host dinput)

# DDraw7/D3D7 answers of any ddraw.dll (tools/ddcaps): caps, identifiers, devices, Z and texture formats.
add_executable(ddcaps tools/ddcaps/ddcaps.cpp)
target_link_libraries(ddcaps PRIVATE user32 dxguid)

# ddraw11 on WARP without a window: the 2D/movie call sequence of the original renderer, pixels checked.
add_executable(ddraw11_tests tests/ddraw11_tests.cpp)
target_link_libraries(ddraw11_tests PRIVATE ddraw11)
