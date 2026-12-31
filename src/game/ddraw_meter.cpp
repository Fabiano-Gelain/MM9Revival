#include "game/ddraw_meter.h"

#include <windows.h>
#include <unknwn.h>

#include <intrin.h>

#include <cstring>

#include "core/frame_stats.h"
#include "core/d3d7_meter.h"
#include "core/iat.h"
#include "core/log.h"
#include "core/pe.h"
#include "game/render_backend.h"

// What the original renderer (d3d.ren) and the engine ask of DirectDraw 7 / Direct3D 7
// (docs/research/rendering.md). lithtech.exe loads the renderer DLL named in autoexec.cfg with LoadLibraryA
// (0x450090, hooked by game/render_backend); d3d.ren imports DDRAW.dll DirectDrawCreateEx /
// DirectDrawCreate / DirectDrawEnumerateA, and gets DirectDrawEnumerateExA with GetProcAddress. The IDirectDraw7 it creates is wrapped by
// core/d3d7_meter, which follows every object created from it.

namespace mm9r::ddraw_meter {
namespace {

using CreateExFn = HRESULT(WINAPI*)(GUID*, LPVOID*, REFIID, IUnknown*);
using CreateFn = HRESULT(WINAPI*)(GUID*, LPVOID*, IUnknown*);
CreateExFn g_create_ex = nullptr;
CreateFn g_create = nullptr;

HRESULT WINAPI create_ex(GUID* guid, LPVOID* out, REFIID iid, IUnknown* outer) {
  const HRESULT hr = g_create_ex(guid, out, iid, outer);
  char at[160];
  core::pe::where(reinterpret_cast<uintptr_t>(_ReturnAddress()), at, sizeof(at));
  CORE_LOG("d3d7 DirectDrawCreateEx(guid %s) from %s -> %08lx", guid ? "device" : "primary", at,
           static_cast<unsigned long>(hr));
  if (SUCCEEDED(hr) && out && *out) core::d3d7_meter::wrap_directdraw7(*out);
  return hr;
}

HRESULT WINAPI create_v1(GUID* guid, LPVOID* out, IUnknown* outer) {
  const double t0 = core::frame_stats::now_ms();
  const HRESULT hr = g_create(guid, out, outer);
  CORE_LOG("d3d7 DirectDrawCreate (v1) -> %08lx in %.1f ms (object not followed)", static_cast<unsigned long>(hr),
           core::frame_stats::now_ms() - t0);
  return hr;
}

// Runs after render_backend chose the backend: wraps whatever DirectDrawCreateEx the renderer now imports.
void renderer_loaded(HMODULE m, const char*) {
  void* p = core::patch_iat(m, "DDRAW.dll", "DirectDrawCreateEx", reinterpret_cast<void*>(&create_ex));
  if (p && p != reinterpret_cast<void*>(&create_ex)) g_create_ex = reinterpret_cast<CreateExFn>(p);
  p = core::patch_iat(m, "DDRAW.dll", "DirectDrawCreate", reinterpret_cast<void*>(&create_v1));
  if (p && p != reinterpret_cast<void*>(&create_v1)) g_create = reinterpret_cast<CreateFn>(p);
}

}  // namespace

void install() {
  render_backend::on_renderer_loaded(&renderer_loaded);
  core::d3d7_meter::set_period(60000);
}

void finish() { core::d3d7_meter::report("d3d7 totals"); }

}  // namespace mm9r::ddraw_meter
