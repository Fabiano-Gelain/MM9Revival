#include "game/render_backend.h"

#include <ddraw.h>
#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "core/hotkey.h"
#include "game/char_light.h"
#include "game/sun_view.h"
#include "core/iat.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/meters.h"
#include "core/pe.h"
#include "core/stack_scan.h"
#include "ddraw11/ddraw11.h"
#include "game/char_light.h"
#include "game/frame_cap.h"
#include "game/step_timing.h"
#include "game/render_attach.h"
#include "game/window_map.h"

namespace mm9r::render_backend {
namespace {

using LoadLibraryAFn = HMODULE(WINAPI*)(LPCSTR);
LoadLibraryAFn g_load = nullptr;
// Room for every module of ours (F5.6d3: 4 dropped party_light with the test profile on, silently; now logged).
constexpr int kMaxObservers = 32;
RendererLoaded g_observers[kMaxObservers] = {};
int g_observer_count = 0;
ModuleLoaded g_module_observers[kMaxObservers] = {};
int g_module_observer_count = 0;
bool g_ours = false;
bool g_installed = false;
ddraw11::Options g_options;

// Readback meter (F3.4a): which game code makes the renderer read the screen back for the CPU. Key = first
// return address in d3d.ren, then up to 2 in lithtech.exe and 2 in cshell.dll (stack scan); counts per key.
struct ReadbackKey {
  uintptr_t ren, exe[2], cs[2];
  uint64_t n;
};
constexpr int kMaxReadbackKeys = 32;
ReadbackKey g_rb[kMaxReadbackKeys];
int g_rb_count = 0;
uint64_t g_rb_other = 0;

void module_range(const char* name, uintptr_t* lo, uintptr_t* hi) {
  HMODULE m = GetModuleHandleA(name);
  *lo = reinterpret_cast<uintptr_t>(m);
  *hi = m ? *lo + core::pe::image_size(m) : 0;
}

void on_readback() {
  ReadbackKey k = {};
  uintptr_t lo, hi;
  const void* from = _AddressOfReturnAddress();
  module_range("d3d.ren", &lo, &hi);
  if (lo) core::stack_scan::find_returns(from, 8192, lo, hi, nullptr, &k.ren, 1);
  module_range(nullptr, &lo, &hi);
  core::stack_scan::find_returns(from, 8192, lo, hi, nullptr, k.exe, 2);
  module_range("cshell.dll", &lo, &hi);
  if (lo) core::stack_scan::find_returns(from, 8192, lo, hi, nullptr, k.cs, 2);
  for (int i = 0; i < g_rb_count; ++i) {
    ReadbackKey& e = g_rb[i];
    if (e.ren == k.ren && e.exe[0] == k.exe[0] && e.exe[1] == k.exe[1] && e.cs[0] == k.cs[0] && e.cs[1] == k.cs[1]) {
      ++e.n;
      return;
    }
  }
  if (g_rb_count == kMaxReadbackKeys) {
    ++g_rb_other;
    return;
  }
  k.n = 1;
  g_rb[g_rb_count++] = k;
}

void log_readbacks() {
  for (int i = 0; i < g_rb_count; ++i) {
    const ReadbackKey& e = g_rb[i];
    char a[5][96] = {};
    const uintptr_t v[5] = {e.ren, e.exe[0], e.exe[1], e.cs[0], e.cs[1]};
    for (int j = 0; j < 5; ++j) {
      if (v[j]) core::pe::where(v[j], a[j], sizeof a[j]);
      else std::snprintf(a[j], sizeof a[j], "-");
    }
    CORE_LOG("render11 readback: %llu x ren %s exe %s %s cshell %s %s", static_cast<unsigned long long>(e.n), a[0],
             a[1], a[2], a[3], a[4]);
  }
  if (g_rb_other) CORE_LOG("render11 readback: %llu more in other paths", static_cast<unsigned long long>(g_rb_other));
}

// The renderer lists drivers and display modes (options Video tab, every renderer load) with DirectDraw v1
// objects from the system ddraw.dll: DirectDrawCreate there costs ~80-170 ms each, 4 per listing
// (docs/research/our_layer.md). With our backend the objects are kept and handed out again (AddRef), so
// only the first listing pays. [Render] CacheDDrawV1=0 turns it off.
using CreateV1Fn = HRESULT(WINAPI*)(GUID*, LPDIRECTDRAW*, IUnknown*);
CreateV1Fn g_create_v1 = nullptr;
bool g_cache_v1 = true;
struct CachedV1 {
  uintptr_t key;  // small values: the DDCREATE_* pseudo-GUID pointers (or 0 = primary)
  GUID guid;
  IDirectDraw* dd;
};
CachedV1 g_v1[8];
int g_v1_count = 0;
std::mutex g_v1_lock;

HRESULT WINAPI create_v1_cached(GUID* guid, LPDIRECTDRAW* out, IUnknown* outer) {
  if (!g_cache_v1 || outer || !out) return g_create_v1(guid, out, outer);
  const uintptr_t key = reinterpret_cast<uintptr_t>(guid) < 0x10000 ? reinterpret_cast<uintptr_t>(guid) : 0x10000;
  std::lock_guard<std::mutex> lock(g_v1_lock);
  for (int i = 0; i < g_v1_count; ++i) {
    if (g_v1[i].key == key && (key != 0x10000 || IsEqualGUID(g_v1[i].guid, *guid))) {
      g_v1[i].dd->AddRef();
      *out = g_v1[i].dd;
      return DD_OK;
    }
  }
  const HRESULT hr = g_create_v1(guid, out, outer);
  if (SUCCEEDED(hr) && *out && g_v1_count < 8) {
    CachedV1& c = g_v1[g_v1_count++];
    c.key = key;
    if (key == 0x10000) c.guid = *guid;
    c.dd = *out;
    c.dd->AddRef();  // our reference keeps it alive after the renderer releases its own
    CORE_LOG("render11: DirectDraw v1 object kept for driver listings (%d kept)", g_v1_count);
  }
  return hr;
}

bool g_sampling_ab = false;  // [Render] TextureSampling=d3d7|gog: the filter options do not apply

// Short name of a hotkey for the overlay ("Ctrl+Shift+F6" -> "F6"); "" when the key is not watched.
char g_key_filter[16] = "", g_key_light[16] = "", g_key_msaa[16] = "", g_key_overlay[16] = "";
void short_key(const std::string& key, char* out) {
  const size_t p = key.rfind('+');
  std::snprintf(out, 16, "%s", key.substr(p == std::string::npos ? 0 : p + 1).c_str());
}
// " [F6]" or "" (not watched).
std::string key_tag(const char* k) { return *k ? std::string(" [") + k + "]" : std::string(); }

// Overlay lines (D49): one per switch group, each with the key that changes it.
const char* overlay_extra() {
  static char text[448];
  bool f3d = false, fui = false;
  ddraw11::get_filters(&f3d, &fui);
  const char* lk = frame_cap::key_label();
  const std::string head = std::string("limiter ") + frame_cap::mode_label() + key_tag(lk) + "   overlay" + key_tag(g_key_overlay);
  const char* tm = step_timing::mode_label();
  const std::string lim = *tm ? head + "\ntiming " + tm + key_tag(step_timing::key_label()) : head;
  if (g_sampling_ab) {
    std::snprintf(text, sizeof text, "%s\nfilters: A/B sampling  MSAA %dx%s", lim.c_str(), ddraw11::msaa(),
                  key_tag(g_key_msaa).c_str());
    return text;
  }
  std::snprintf(text, sizeof text, "%s\nfilters 3D %s  2D %s%s\nlight %s%s   MSAA %dx%s", lim.c_str(),
                f3d ? "filtered" : "point", ddraw11::ui_filter_name(ddraw11::ui_filter()), key_tag(g_key_filter).c_str(),
                ddraw11::soft_filter() ? "filtered" : "point", key_tag(g_key_light).c_str(), ddraw11::msaa(),
                key_tag(g_key_msaa).c_str());
  return text;
}

void on_overlay_key() { ddraw11::set_overlay(!ddraw11::overlay()); }

// Lightmap pages (F3.4c, D70): d3d.ren 0x10060134 creates each 64x64 page with IDirectDraw7::CreateSurface
// (call [eax+0x18] returning to 0x10060252; "Unable to create %dx%d lightmap" on failure). Disassembly +
// decompile. A texture is a lightmap page when the innermost d3d.ren return address on the stack is that call.
constexpr uintptr_t kLightPageFnRva = 0x60134, kLightPageRetRva = 0x60252;
constexpr uint8_t kLightPageFnHead[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0xa0, 0x00, 0x00, 0x00};
constexpr uint8_t kLightPageCall[] = {0xff, 0x50, 0x18, 0x85, 0xc0};  // at the return address - 3
int g_light_state = 0;  // 0 not checked, 1 code matches, -1 differs
uintptr_t g_ren_lo = 0, g_ren_hi = 0;
uint64_t g_tex_n = 0, g_tex_ren = 0, g_light_n = 0;
// Texture creators (F3.4c): textures per innermost d3d.ren return address, with the smallest and largest size.
struct CreatorCount {
  uintptr_t ret;
  uint64_t n;
  int min_w, min_h, max_w, max_h;
};
constexpr int kMaxCreators = 24;
CreatorCount g_creators[kMaxCreators];
int g_creator_count = 0;

void count_creator(uintptr_t r, int w, int h) {
  for (int i = 0; i < g_creator_count; ++i) {
    CreatorCount& c = g_creators[i];
    if (c.ret != r) continue;
    ++c.n;
    if (w * h < c.min_w * c.min_h) c.min_w = w, c.min_h = h;
    if (w * h > c.max_w * c.max_h) c.max_w = w, c.max_h = h;
    return;
  }
  if (g_creator_count < kMaxCreators) g_creators[g_creator_count++] = {r, 1, w, h, w, h};
}

uintptr_t g_self_lo = 0, g_self_hi = 0;
bool not_ours(uintptr_t a) {
  if (!g_self_lo) {
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&not_ours), &m);
    g_self_lo = reinterpret_cast<uintptr_t>(m);
    g_self_hi = m ? g_self_lo + core::pe::image_size(m) : 0;
  }
  if (a >= g_self_lo && a < g_self_hi) return true;  // skip: inside this DLL
  // Skip values outside every loaded image (after_call reads the code bytes before the address). Images start
  // with at least a page of headers, so the 6 bytes before a code address are readable.
  HMODULE m = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(a), &m) || !m)
    return true;
  return a < reinterpret_cast<uintptr_t>(m) + 0x1000;
}

// Frame census call sites (F5.0): d3d.ren offsets of the innermost return addresses on the stack.
int draw_sites(uintptr_t* out, int max) {
  uintptr_t lo = 0, hi = 0;
  module_range("d3d.ren", &lo, &hi);
  if (!lo) return 0;
  const int n = core::stack_scan::find_returns(_AddressOfReturnAddress(), 65536, lo, hi, nullptr, out, max);
  for (int i = 0; i < n; ++i) out[i] -= lo;
  return n;
}

bool soft_texture(int w, int h, void** creator) {
  ++g_tex_n;
  // The engine unloads and reloads d3d.ren (menu -> world, Alt+Tab), possibly at another base: a cached range
  // would make the stack scan read the unloaded image (crash after Alt+Tab, F3.5 session). Re-check on change.
  if (reinterpret_cast<uintptr_t>(GetModuleHandleA("d3d.ren")) != g_ren_lo) g_light_state = 0;
  if (g_light_state == 0) {
    module_range("d3d.ren", &g_ren_lo, &g_ren_hi);
    if (!g_ren_lo) return false;
    const auto* fn = reinterpret_cast<const uint8_t*>(g_ren_lo + kLightPageFnRva);
    const auto* call = reinterpret_cast<const uint8_t*>(g_ren_lo + kLightPageRetRva - 3);
    const bool ok = g_ren_hi > g_ren_lo + kLightPageRetRva + 2 &&
                    std::memcmp(fn, kLightPageFnHead, sizeof kLightPageFnHead) == 0 &&
                    std::memcmp(call, kLightPageCall, sizeof kLightPageCall) == 0;
    g_light_state = ok ? 1 : -1;
    CORE_LOG("render: lightmap page code d3d.ren+%05x %s", static_cast<unsigned>(kLightPageFnRva),
             ok ? "matches: lightmaps follow LightFilter" : "differs: lightmaps follow TextureFilter");
  }
  uintptr_t r = 0;
  if (!g_ren_lo || core::stack_scan::find_returns(_AddressOfReturnAddress(), 65536, g_ren_lo, g_ren_hi, nullptr, &r, 1) != 1) {
    // No d3d.ren caller: count the first return address outside this DLL, to tell which code made it.
    uintptr_t a = 0;
    if (core::stack_scan::find_returns(_AddressOfReturnAddress(), 65536, 0x10000, 0x7fff0000, &not_ours, &a, 1) == 1)
      count_creator(a, w, h);
    return false;
  }
  ++g_tex_ren;
  *creator = reinterpret_cast<void*>(r);
  count_creator(r, w, h);
  if (g_light_state != 1 || r != g_ren_lo + kLightPageRetRva || w != 64 || h != 64) return false;
  ++g_light_n;
  return true;
}

// Pick key (F3.4c): the pick meter on the crosshair (center of the 800x600 game image) and 3 pixels around it,
// for the next frame: which draws, textures (creator, soft) and samplers make what is under the crosshair.
void on_pick_key() {
  static const int xy[8] = {400, 300, 392, 300, 408, 300, 400, 308};
  ddraw11::pick(xy, 4);
  CORE_LOG("render: pick key -> pick meter on the crosshair (400,300) and around it");
  MessageBeep(MB_OK);
}

// Light key (D70): lightmaps filtered <-> point.
void on_light_key() {
  const bool f = !ddraw11::soft_filter();
  ddraw11::set_soft_filter(f);
  CORE_LOG("render: light key -> lightmaps %s", f ? "filtered" : "point");
  MessageBeep(MB_OK);
}

// World grid key (F5.2, D105): a line every [Debug] WorldGrid units on Z-tested 3D draws, on <-> off; shows
// whether world positions rebuilt from the screen stay fixed to the world while the camera moves.
float g_grid_size = 64.0f;
bool g_grid_on = false;
void on_grid_key() {
  g_grid_on = !g_grid_on;
  ddraw11::set_world_grid(g_grid_on ? g_grid_size : 0.0f);
  CORE_LOG("render: grid key -> world grid %s", g_grid_on ? "on" : "off");
  MessageBeep(MB_OK);
}

// Filter key (D84): the 2D filter point -> bilinear -> sharp -> bicubic -> lanczos -> point; 3D stays (D82).
void on_filter_key() {
  const int next = (static_cast<int>(ddraw11::ui_filter()) + 1) % ddraw11::kUiFilterCount;
  ddraw11::set_ui_filter(static_cast<ddraw11::UiFilter>(next));
  CORE_LOG("render: filter key -> 2D %s", ddraw11::ui_filter_name(ddraw11::ui_filter()));
  MessageBeep(MB_OK);
}

// MSAA key (D73): off -> 2x -> 4x -> 8x -> off (applied at the next present).
int g_msaa_key = 0;
void on_msaa_key() {
  static const int next[] = {2, 4, 8, 0};
  const int cur = g_msaa_key;
  g_msaa_key = cur <= 1 ? next[0] : cur == 2 ? next[1] : cur == 4 ? next[2] : next[3];
  ddraw11::set_msaa(g_msaa_key);
  char tag[16];
  std::snprintf(tag, sizeof tag, "msaa %dx", g_msaa_key > 1 ? g_msaa_key : 1);
  frame_cap::set_label_extra(tag);
  CORE_LOG("render: MSAA key -> %dx requested", g_msaa_key);
  MessageBeep(MB_OK);
}

bool filtered_option(const char* key) {
  // Default filtered for 3D and 2D (D82).
  const std::string v = core::ini::get_str("Render", key, "filtered");
  if (_stricmp(v.c_str(), "point") == 0) return false;
  if (_stricmp(v.c_str(), "filtered") != 0) CORE_LOG("render: [Render] %s=%s unknown, filtered used", key, v.c_str());
  return true;
}

bool ends_with(const char* s, const char* tail) {
  const size_t n = std::strlen(s), m = std::strlen(tail);
  return n >= m && _stricmp(s + n - m, tail) == 0;
}

HRESULT WINAPI create_ex(GUID* guid, LPVOID* out, REFIID iid, IUnknown* outer) {
  if (outer) return DDERR_INVALIDPARAMS;
  const HRESULT hr = ddraw11::create(g_options, iid, out);
  CORE_LOG("render11: DirectDrawCreateEx(guid %s) -> %08lx (revival, adapter '%s')", guid ? "device" : "primary",
           static_cast<unsigned long>(hr), ddraw11::adapter_name());
  return hr;
}

void log_ddraw_module() {
  HMODULE m = GetModuleHandleW(L"ddraw.dll");
  wchar_t path[MAX_PATH] = L"(not loaded)";
  if (m) GetModuleFileNameW(m, path, MAX_PATH);
  char p[MAX_PATH * 2];
  WideCharToMultiByte(CP_UTF8, 0, path, -1, p, sizeof(p), nullptr, nullptr);
  CORE_LOG("render: ddraw.dll in the process: %s", p);
}

HMODULE WINAPI load_library(LPCSTR name) {
  const bool renderer = name && ends_with(name, ".ren");
  if (renderer && g_ours) {
    // Bind the renderer's DDRAW.dll import to the system DLL (a loaded module is matched by base name).
    wchar_t sys[MAX_PATH];
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring path = std::wstring(sys, n) + L"\\ddraw.dll";
    if (!LoadLibraryW(path.c_str())) CORE_LOG("render: system ddraw.dll did not load (%lu)", GetLastError());
  }
  HMODULE m = g_load(name);
  if (m && renderer) {
    CORE_LOG("render: renderer %s loaded at %p, backend %s", name, static_cast<void*>(m), g_ours ? "revival" : "gog");
    log_ddraw_module();
    if (g_ours && !core::patch_iat(m, "DDRAW.dll", "DirectDrawCreateEx", reinterpret_cast<void*>(&create_ex)))
      CORE_LOG("render: renderer has no DDRAW.dll!DirectDrawCreateEx import: backend stays the DLL's");
    if (g_ours) {
      void* p = core::patch_iat(m, "DDRAW.dll", "DirectDrawCreate", reinterpret_cast<void*>(&create_v1_cached));
      if (p && p != reinterpret_cast<void*>(&create_v1_cached)) g_create_v1 = reinterpret_cast<CreateV1Fn>(p);
    }
    for (int i = 0; i < g_observer_count; ++i) g_observers[i](m, name);
  }
  if (m && name)
    for (int i = 0; i < g_module_observer_count; ++i) g_module_observers[i](m, name);
  return m;
}

}  // namespace

void on_module_loaded(ModuleLoaded cb) {
  if (!cb) return;
  if (g_module_observer_count < kMaxObservers) g_module_observers[g_module_observer_count++] = cb;
  else CORE_LOG("render_backend: module observer dropped (list of %d full)", kMaxObservers);
}

void on_renderer_loaded(RendererLoaded cb) {
  if (!cb) return;
  if (g_observer_count < kMaxObservers) g_observers[g_observer_count++] = cb;
  else CORE_LOG("render_backend: renderer observer dropped (list of %d full)", kMaxObservers);
}

void install(bool overlay_on, bool filter_key) {
  if (g_installed) return;
  g_installed = true;
  const std::string backend = core::ini::get_str("Render", "Backend", "revival");
  g_ours = _stricmp(backend.c_str(), "gog") != 0;  // anything but gog is the new renderer (D63), so "ours" in older INIs works
  {
    const std::string sc = core::ini::get_str("Render", "Scale", "auto");
    g_options.scale = _stricmp(sc.c_str(), "auto") == 0 ? 0.0f : static_cast<float>(std::atof(sc.c_str()));
    if (g_options.scale < 0.0f || g_options.scale > 8.0f) g_options.scale = 0.0f;
  }
  g_options.on_readback = &on_readback;
  {  // cost per draw (F5.5ib5a): before the first create() and before the lamps are set on
    const int reuse = core::ini::get_int("Debug", "DrawReuse", 1);
    const bool pages = core::ini::get_int("Debug", "LampPages", 1) != 0, fast = core::ini::get_int("Debug", "FastLock", 1) != 0;
    const bool fine = core::ini::get_int("Debug", "FineTimers", core::meters::test_profile() ? 1 : 0) != 0;
    ddraw11::set_draw_reuse(reuse);
    ddraw11::set_lamp_pages(pages);
    ddraw11::set_fast_lock(fast);
    ddraw11::set_fine_timers(fine);
    CORE_LOG("render11 cost per draw: DrawReuse %d, LampPages %d, FastLock %d, FineTimers %d%s", reuse, pages, fast, fine,
             fine ? "" : " (cpu_cost: draw path parts read 0)");
  }
  g_options.point_present = _stricmp(core::ini::get_str("Render", "PresentFilter", "linear").c_str(), "point") == 0;
  g_options.exclusive = _stricmp(core::ini::get_str("Render", "Display", "borderless").c_str(), "exclusive") == 0;
  g_cache_v1 = core::ini::get_bool("Render", "CacheDDrawV1", true);
  g_options.vsync = core::ini::get_bool("Render", "VSync", true);
  g_options.wrapper_offset = core::ini::get_int("Render", "WrapperPixelOffset", 0);
  const std::string sampling = core::ini::get_str("Render", "TextureSampling", "options");
  g_options.wrapper_sampling = _stricmp(sampling.c_str(), "gog") == 0;
  g_options.as_asked = _stricmp(sampling.c_str(), "d3d7") == 0;
  g_sampling_ab = g_options.wrapper_sampling || g_options.as_asked;
  const bool tex3d_filtered = filtered_option("TextureFilter");
  ddraw11::UiFilter ui = ddraw11::UiFilter::bicubic;  // D86: default bicubic (Catmull-Rom)
  {
    const std::string v = core::ini::get_str("Render", "UiFilter", "bicubic");
    if (!ddraw11::parse_ui_filter(v.c_str(), &ui)) {
      ui = ddraw11::UiFilter::bicubic;
      CORE_LOG("render: [Render] UiFilter=%s unknown, bicubic used", v.c_str());
    }
  }
  ddraw11::set_filters(tex3d_filtered, ui != ddraw11::UiFilter::point);
  ddraw11::set_ui_filter(ui);
  const std::string lf = core::ini::get_str("Render", "LightFilter", "filtered");
  const bool light_filtered = _stricmp(lf.c_str(), "point") != 0;
  if (light_filtered && _stricmp(lf.c_str(), "filtered") != 0)
    CORE_LOG("render: [Render] LightFilter=%s unknown, filtered used", lf.c_str());
  ddraw11::set_soft_filter(light_filtered);
  ddraw11::set_soft_translucent(true);  // halos, glows, particles follow LightFilter too (D72)
  g_options.soft_texture = &soft_texture;
  g_options.draw_sites = &draw_sites;
  {
    const int m = core::ini::get_int("Render", "MSAA", 4);  // D73: default 4x
    g_options.msaa = (m == 2 || m == 4 || m == 8) ? m : 0;
    if (m != 0 && m != 1 && g_options.msaa == 0) CORE_LOG("render: [Render] MSAA=%d unknown, off used", m);
    g_msaa_key = g_options.msaa;
    char tag[16];
    std::snprintf(tag, sizeof tag, "msaa %dx", g_options.msaa > 1 ? g_options.msaa : 1);
    if (g_ours) frame_cap::set_label_extra(tag);
  }
  g_options.max_latency = core::ini::get_int("Render", "MaxLatency", 1);
  g_options.overlay_extra = &overlay_extra;
  g_options.on_display_mode = &window_map::on_display_mode;
  g_options.on_display_end = &window_map::on_display_end;
  CORE_LOG("render: [Render] Backend=%s -> %s; PresentFilter=%s; Display=%s", backend.c_str(),
           g_ours ? "revival (ddraw11 on Direct3D 11)" : "gog (ddraw.dll wrapper in the game folder)",
           g_options.point_present ? "point" : "linear", g_options.exclusive ? "exclusive" : "borderless");
  if (g_ours) {
    CORE_LOG("render: Scale=%s", g_options.scale > 0.0f ? core::ini::get_str("Render", "Scale", "auto").c_str() : "auto");
    CORE_LOG("render: VSync=%s MaxLatency=%d CacheDDrawV1=%d TextureSampling=%s WrapperPixelOffset=%d",
             g_options.vsync ? "on" : "off", g_options.max_latency, g_cache_v1 ? 1 : 0,
             g_sampling_ab ? sampling.c_str() : "options", g_options.wrapper_offset);
    CORE_LOG("render: TextureFilter=%s UiFilter=%s%s", tex3d_filtered ? "filtered" : "point",
             ddraw11::ui_filter_name(ui), g_sampling_ab ? " (not applied: TextureSampling A/B mode)" : "");
    CORE_LOG("render: LightFilter=%s (lightmaps and translucent effects)", light_filtered ? "filtered" : "point");
    CORE_LOG("render: MSAA=%d (samples per pixel; 2D pixel-exact, alpha test per sample)", g_options.msaa);
    // The renderer's 2D mode, read from the game's own StartOptimized2D/EndOptimized2D.
    render_attach::on_2d(&ddraw11::set_2d);
    render_attach::install();
    ddraw11::set_overlay(overlay_on);
    const std::string key = core::ini::get_str("Debug", "OverlayKey", "Num1");
    if (core::watch_hotkey(core::parse_hotkey(key.c_str()), &on_overlay_key)) {
      short_key(key, g_key_overlay);
      CORE_LOG("render: overlay %s at start; %s toggles it", overlay_on ? "on" : "off", key.c_str());
    }
    g_grid_size = static_cast<float>(std::atof(core::ini::get_str("Debug", "WorldGrid", "64").c_str()));
    if (!(g_grid_size >= 1.0f && g_grid_size <= 100000.0f)) g_grid_size = 64.0f;
    // [Debug] WorldGridOn=1: grid on from the start, with or without the test profile (automatic runs, F5.2).
    g_grid_on = core::ini::get_bool("Debug", "WorldGridOn", false);
    if (g_grid_on) ddraw11::set_world_grid(g_grid_size);
    if (filter_key) {
      const std::string fk = core::ini::get_str("Debug", "FilterKey", "Num5");
      if (core::watch_hotkey(core::parse_hotkey(fk.c_str()), &on_filter_key)) {
        short_key(fk, g_key_filter);
        CORE_LOG("render: %s cycles the 2D filter point/bilinear/sharp/bicubic/lanczos", fk.c_str());
      }
      const std::string lk = core::ini::get_str("Debug", "LightKey", "Num6");
      if (core::watch_hotkey(core::parse_hotkey(lk.c_str()), &on_light_key)) {
        short_key(lk, g_key_light);
        CORE_LOG("render: %s toggles the lightmap filter", lk.c_str());
      }
      const std::string pk = core::ini::get_str("Debug", "PickKey", "Num7");
      if (core::watch_hotkey(core::parse_hotkey(pk.c_str()), &on_pick_key))
        CORE_LOG("render: %s runs the pick meter on the crosshair", pk.c_str());
      const std::string gk = core::ini::get_str("Debug", "GridKey", "Num*");
      if (core::watch_hotkey(core::parse_hotkey(gk.c_str()), &on_grid_key))
        CORE_LOG("render: %s toggles the world grid (every %.0f units)", gk.c_str(), g_grid_size);
      const std::string mk = core::ini::get_str("Debug", "MsaaKey", "Num4");
      if (core::watch_hotkey(core::parse_hotkey(mk.c_str()), &on_msaa_key)) {
        short_key(mk, g_key_msaa);
        CORE_LOG("render: %s cycles MSAA off/2x/4x/8x", mk.c_str());
      }
    }
  }
  void* p = core::patch_iat(GetModuleHandleW(nullptr), "KERNEL32.dll", "LoadLibraryA",
                            reinterpret_cast<void*>(&load_library));
  g_load = p ? reinterpret_cast<LoadLibraryAFn>(p) : &LoadLibraryA;
}

bool ours() { return g_ours; }

void finish() {
  if (!g_ours) return;
  ddraw11::gpu_cost_log("exit");
  sun_view::log_costs("exit");
  char_light::log_exit();
  {
    double parts[3];
    const double d = ddraw11::draw_cpu_ms(parts);
    const double n = static_cast<double>(ddraw11::stats().presents ? ddraw11::stats().presents : 1);
    CORE_LOG("cpu_cost: exit: draw path %.1f ms over %.0f presents (%.3f ms each): share scan %.3f, prepare %.3f, "
             "submit %.3f", d, n, d / n, parts[0] / n, parts[1] / n, parts[2] / n);
    double pr[5];
    ddraw11::prepare_cpu_ms(pr);
    CORE_LOG("cpu_cost: exit: prepare per present: states %.3f, shadow/camera %.3f, vertex constants %.3f, pixel "
             "constants %.3f, pixel binds %.3f", pr[0] / n, pr[1] / n, pr[2] / n, pr[3] / n, pr[4] / n);
    const ddraw11::MergeStats m = ddraw11::merge_stats();
    CORE_LOG("draw_merge: exit: per present: 3D draws %.1f (fans %.1f, vertices %.0f), nothing changed %.1f; changed (alone): "
             "states %.1f (%.1f), vertex constants %.1f (%.1f), shadow %.1f (%.1f), pixel constants %.1f (%.1f), textures "
             "%.1f (%.1f), shader/sampler %.1f (%.1f), target/viewport/layout %.1f (%.1f)",
             m.draws / n, m.fans / n, m.verts / n, m.same / n, m.by[0] / n, m.only[0] / n, m.by[1] / n, m.only[1] / n,
             m.by[2] / n, m.only[2] / n, m.by[3] / n, m.only[3] / n, m.by[4] / n, m.only[4] / n, m.by[5] / n,
             m.only[5] / n, m.by[6] / n, m.only[6] / n);
    CORE_LOG("draw_merge: exit: per present: batched %.1f (state reused %.1f) in %.1f context draws; fixed "
             "triangles %.3f ms", m.batched / n, m.fast / n, m.calls / n, m.refan_ms / n);
    CORE_LOG("draw_reuse: exit: per present: only textures bound %.1f, prepared in full %.1f (not batchable %.1f); reuse "
             "refused: nothing kept %.1f, other states %.1f, other kind of texture %.1f, camera/shadow/format %.1f",
             m.tex_fast / n, m.prepared / n, m.not_small / n, m.no_reuse / n, m.dirty / n, m.tex_unlike / n, m.moved / n);
    if (m.checked) CORE_LOG("draw_reuse: check: %llu draws, %llu wrong", (unsigned long long)m.checked, (unsigned long long)m.wrong);
  }
  const ddraw11::Stats s = ddraw11::stats();
  CORE_LOG("render11 totals: draws %llu vertices %llu presents %llu uploads %llu (%llu MB) readbacks %llu (%.1f ms) "
           "writebacks %llu unsupported calls %llu swap chains %llu (failed %llu)",
           static_cast<unsigned long long>(s.draws), static_cast<unsigned long long>(s.vertices),
           static_cast<unsigned long long>(s.presents), static_cast<unsigned long long>(s.uploads),
           static_cast<unsigned long long>(s.upload_bytes >> 20), static_cast<unsigned long long>(s.readbacks),
           s.readback_ms, static_cast<unsigned long long>(s.writebacks),
           static_cast<unsigned long long>(s.unsupported_calls), static_cast<unsigned long long>(s.swap_chains),
           static_cast<unsigned long long>(s.swap_chain_failures));
  CORE_LOG("render11 states: %llu distinct, %llu not emulated, %llu draws with a state not emulated",
           static_cast<unsigned long long>(s.states), static_cast<unsigned long long>(s.states_uncovered),
           static_cast<unsigned long long>(s.draws_uncovered));
  CORE_LOG("render11 present: %s; present failures %llu, latency wait %.1f ms, overlay updates %llu",
           ddraw11::present_mode(), static_cast<unsigned long long>(s.present_failures), s.latency_wait_ms,
           static_cast<unsigned long long>(s.overlay_updates));
  CORE_LOG("render11 msaa: %dx at exit, resolves %llu, 2D draws snapped %llu, 2D draws not rectangles %llu, "
           "alpha-tested draws per sample %llu",
           s.samples, static_cast<unsigned long long>(s.msaa_resolves), static_cast<unsigned long long>(s.snapped_2d),
           static_cast<unsigned long long>(s.unsnapped_2d), static_cast<unsigned long long>(s.a2c_draws));
  log_readbacks();
  CORE_LOG("render11 textures: %llu created, %llu with a d3d.ren caller, %llu lightmap pages",
           static_cast<unsigned long long>(g_tex_n), static_cast<unsigned long long>(g_tex_ren),
           static_cast<unsigned long long>(g_light_n));
  for (int i = 0; i < g_creator_count; ++i) {
    const CreatorCount& c = g_creators[i];
    char by[96];
    core::pe::where(c.ret, by, sizeof by);
    CORE_LOG("render11 textures: %llu by %s, %dx%d..%dx%d", static_cast<unsigned long long>(c.n), by, c.min_w, c.min_h,
             c.max_w, c.max_h);
  }
  const char* names[32];
  const int n = ddraw11::unsupported_names(names, 32);
  for (int i = 0; i < n; ++i) CORE_LOG("render11 unsupported: %s", names[i]);
}

}  // namespace mm9r::render_backend
