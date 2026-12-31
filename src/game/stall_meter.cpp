#include "game/stall_meter.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <intrin.h>

#include "core/frame_stats.h"
#include "core/hook.h"
#include "core/log.h"
#include "core/pe.h"
#include "game/render_attach.h"

namespace mm9r::stall {
namespace {

namespace fs = core::frame_stats;

bool g_detail = false;
bool g_installed = false;
DWORD g_render_tid = 0;
bool on_render_thread() { return GetCurrentThreadId() == g_render_tid; }

// Engine counters (frame_stats ids).
int c_opt_new = -1, c_opt_retile = -1, c_opt_other = -1, c_unopt = -1, c_create = -1, c_world = -1, c_client = -1,
    c_read = -1;

// ---- RenderStruct slots (docs/research/rendering.md; all cdecl, set by d3d.ren RenderDLLSetup) ----
constexpr size_t kCreateSurface = 0xc8, kGetSurfaceInfo = 0xd0, kOptimizeSurface = 0xdc,
                 kUnoptimizeSurface = 0xe0;
using CreateSurfaceFn = void*(__cdecl*)(int, int);
using GetSurfaceInfoFn = void(__cdecl*)(void*, uint32_t*, uint32_t*, int*);
using OptimizeFn = int(__cdecl*)(void*, uint32_t);
using UnoptimizeFn = void(__cdecl*)(void*);
CreateSurfaceFn g_create = nullptr;
GetSurfaceInfoFn g_info = nullptr;
OptimizeFn g_optimize = nullptr;
UnoptimizeFn g_unoptimize = nullptr;

// Return addresses of the two engine call sites of OptimizeSurface (lithtech.exe, disassembly 2026-12-04):
// 0x40b512 ILTClient::OptimizeSurface (first tiling), 0x40bdd7 re-tile of a surface written since (flag 4).
constexpr uintptr_t kRetOptimizeNew = 0x40b589, kRetOptimizeRetile = 0x40bdfc;
constexpr int kDetailPerFrame = 40;
int g_detail_left = kDetailPerFrame;

void log_callers(char* line, int len, int cap) {
  void* frames[12];
  const USHORT n = RtlCaptureStackBackTrace(2, 12, frames, nullptr);
  for (USHORT i = 0; i < n && len > 0 && len < cap - 1; ++i) {
    char at[96];
    core::pe::where(reinterpret_cast<uintptr_t>(frames[i]), at, sizeof(at));
    len += std::snprintf(line + len, cap - len, " <- %s", at);
  }
}

int __cdecl optimize_wrap(void* h, uint32_t color) {
  const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
  if (!on_render_thread()) return g_optimize(h, color);
  const double t0 = fs::now_ms();
  const int r = g_optimize(h, color);
  const double ms = fs::now_ms() - t0;
  uint32_t w = 0, hh = 0;
  int pitch = 0;
  if (g_info && h) g_info(h, &w, &hh, &pitch);
  const int id = ret == kRetOptimizeNew ? c_opt_new : ret == kRetOptimizeRetile ? c_opt_retile : c_opt_other;
  fs::add(id, ms, uint64_t(w) * hh);
  if (g_detail && g_detail_left > 0) {
    --g_detail_left;
    char line[1024];
    const int len = std::snprintf(line, sizeof(line), "stall detail: optimize %s %ux%u %.2f ms",
                                  id == c_opt_new ? "new" : id == c_opt_retile ? "retile" : "other", w, hh, ms);
    log_callers(line, len, sizeof(line));
    CORE_LOG("%s", line);
  }
  return r;
}

void __cdecl unoptimize_wrap(void* h) {
  if (!on_render_thread()) return g_unoptimize(h);
  const double t0 = fs::now_ms();
  g_unoptimize(h);
  fs::add(c_unopt, fs::now_ms() - t0);
}

void* __cdecl create_surface_wrap(int w, int h) {
  if (!on_render_thread()) return g_create(w, h);
  const double t0 = fs::now_ms();
  void* r = g_create(w, h);
  fs::add(c_create, fs::now_ms() - t0, uint64_t(w > 0 ? w : 0) * (h > 0 ? h : 0));
  return r;
}

void after_swap() {
  if (on_render_thread()) {
    fs::frame_end(fs::now_ms());
    g_detail_left = kDetailPerFrame;
  }
}

void swap(uint8_t* rs, size_t off, void* wrap, void* orig_slot, const char* name) {
  core::hook::swap_slot(reinterpret_cast<void**>(rs + off), wrap, reinterpret_cast<void**>(orig_slot), "d3d.ren",
                        name);
}

// Called by render_attach (0x40ce90) after every renderer Init, on the render thread.
void on_render_attached(uint8_t* rs) {
  g_render_tid = GetCurrentThreadId();
  g_info = *reinterpret_cast<GetSurfaceInfoFn*>(rs + kGetSurfaceInfo);
  swap(rs, kCreateSurface, reinterpret_cast<void*>(&create_surface_wrap), &g_create, "render.CreateSurface (stall)");
  swap(rs, kOptimizeSurface, reinterpret_cast<void*>(&optimize_wrap), &g_optimize, "render.OptimizeSurface (stall)");
  swap(rs, kUnoptimizeSurface, reinterpret_cast<void*>(&unoptimize_wrap), &g_unoptimize,
       "render.UnoptimizeSurface (stall)");
}

// ---- Engine: world loading (docs/research/world_streaming.md) ----
// 0x45ca61 CServerMgr world load (thiscall: name, flags, x) -> logs "Loaded world %s" on success.
constexpr uintptr_t kServerLoadWorld = 0x45ca61;
constexpr uint8_t kServerLoadWorldBytes[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x08, 0x01, 0x00, 0x00};
using ServerLoadWorldFn = int(__fastcall*)(void*, void*, const char*, uint32_t, int);
ServerLoadWorldFn g_server_load_orig = nullptr;

int __fastcall server_load_detour(void* self, void* edx, const char* name, uint32_t flags, int x) {
  const double t0 = fs::now_ms();
  const int r = g_server_load_orig(self, edx, name, flags, x);
  const double ms = fs::now_ms() - t0;
  if (on_render_thread()) fs::add(c_world, ms);
  CORE_LOG("load: server world '%.120s' %.0f ms (result %d, thread %s)", name ? name : "?", ms, r,
           on_render_thread() ? "render" : "other");
  return r;
}

// 0x411402 CClientShell::DoLoadWorld (thiscall, 2 dword args: ret 8 and call site 0x45ee39, disassembly 2026-12-04).
constexpr uintptr_t kClientLoadWorld = 0x411402;
constexpr uint8_t kClientLoadWorldBytes[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x30, 0x02, 0x00, 0x00};
using ClientLoadWorldFn = int(__fastcall*)(void*, void*, uint32_t, uint32_t);
ClientLoadWorldFn g_client_load_orig = nullptr;

int __fastcall client_load_detour(void* self, void* edx, uint32_t a, uint32_t b) {
  const double t0 = fs::now_ms();
  const int r = g_client_load_orig(self, edx, a, b);
  const double ms = fs::now_ms() - t0;
  if (on_render_thread()) fs::add(c_client, ms);
  CORE_LOG("load: client DoLoadWorld %.0f ms (result %d)", ms, r);
  return r;
}

// ---- Detail: file reads on the render thread (disk vs CPU inside a stall) ----
using ReadFileFn = BOOL(WINAPI*)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
ReadFileFn g_read_orig = nullptr;

BOOL WINAPI read_file_detour(HANDLE f, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov) {
  if (!g_render_tid || !on_render_thread()) return g_read_orig(f, buf, n, got, ov);
  const double t0 = fs::now_ms();
  const BOOL r = g_read_orig(f, buf, n, got, ov);
  fs::add(c_read, fs::now_ms() - t0, n);
  return r;
}

}  // namespace

void install(bool detail) {
  g_detail = detail;
  fs::configure(100.0);
  c_opt_new = fs::counter("optimize_new");
  c_opt_retile = fs::counter("optimize_retile");
  c_opt_other = fs::counter("optimize_other");
  c_unopt = fs::counter("unoptimize");
  c_create = fs::counter("create_surface");
  c_world = fs::counter("server_load");
  c_client = fs::counter("client_load");
  c_read = fs::counter("read_file");
  render_attach::on_attach(&on_render_attached);
  render_attach::on_swap(nullptr, &after_swap);
  render_attach::install();
  core::hook::install(kServerLoadWorld, kServerLoadWorldBytes, reinterpret_cast<void*>(&server_load_detour),
                      reinterpret_cast<void**>(&g_server_load_orig), "server_load_world (stall)");
  core::hook::install(kClientLoadWorld, kClientLoadWorldBytes, reinterpret_cast<void*>(&client_load_detour),
                      reinterpret_cast<void**>(&g_client_load_orig), "client_load_world (stall)");
  if (detail)
    core::hook::install_api(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "ReadFile")),
                            reinterpret_cast<void*>(&read_file_detour), reinterpret_cast<void**>(&g_read_orig),
                            "ReadFile (stall detail)");
  g_installed = true;
}

void finish() {
  if (g_installed) fs::log_totals();
}

}  // namespace mm9r::stall
