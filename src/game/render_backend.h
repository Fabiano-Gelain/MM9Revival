#pragma once

#include <windows.h>

namespace mm9r::render_backend {

// Which DirectDraw the original renderer (d3d.ren) talks to (D32, D40): [Render] Backend=revival (default since
// F3.3b, D63: ddraw11 on Direct3D 11) or gog (fallback: the GOG ddraw.dll wrapper in the game folder). Owns lithtech.exe's
// LoadLibraryA import: when a renderer DLL (*.ren) loads, "revival" first loads the system ddraw.dll so the
// renderer's DDRAW.dll import binds to it instead of the GOG wrapper (whose DllMain patches lithtech.exe
// imports), then points the renderer's DirectDrawCreateEx at ddraw11. Observers run after that, in
// registration order (the ddraw_api meter patches the same import and so wraps whichever backend is used).
using RendererLoaded = void (*)(HMODULE renderer, const char* name);
void on_renderer_loaded(RendererLoaded cb);

// Every module lithtech.exe loads with LoadLibraryA (cshell.dll, the renderer, ...), right after it loaded and
// before the engine calls into it. Register before install(); both backends.
using ModuleLoaded = void (*)(HMODULE module, const char* name);
void on_module_loaded(ModuleLoaded cb);

// overlay_on: the on-screen counter starts shown (test profile, D42); [Debug] OverlayKey toggles it.
// [Render] VSync=on|off and MaxLatency=1..16 set the presentation (D48). TextureFilter = filtered | point (D69,
// default filtered D82); UiFilter = point | bilinear (= filtered) | sharp | bicubic | lanczos (D83, default
// bicubic D86); filter_key:
// [Debug] FilterKey cycles the five 2D filters (test profile, D84).
void install(bool overlay_on, bool filter_key);
bool ours();
void finish();

}  // namespace mm9r::render_backend
