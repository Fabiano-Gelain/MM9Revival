#include "core/d3d7_meter.h"

#include <windows.h>
// GUIDs defined in this translation unit only (no dxguid.lib).
#include <initguid.h>
#include <ddraw.h>
#include <d3d.h>

#include <cstring>
#include <iterator>
#include <unordered_map>

#include "core/com_meter.h"
#include "core/d3d7_names.h"
#include "core/log.h"
#include "core/pe.h"

namespace core::d3d7_meter {
namespace {

using com_meter::Iface;

const Iface kDD7{"IDirectDraw7", d3d7::kDirectDraw7, int(std::size(d3d7::kDirectDraw7))};
const Iface kSurf7{"IDirectDrawSurface7", d3d7::kDirectDrawSurface7, int(std::size(d3d7::kDirectDrawSurface7))};
const Iface kD3D7{"IDirect3D7", d3d7::kDirect3D7, int(std::size(d3d7::kDirect3D7))};
const Iface kDev7{"IDirect3DDevice7", d3d7::kDirect3DDevice7, int(std::size(d3d7::kDirect3DDevice7))};
const Iface kVB7{"IDirect3DVertexBuffer7", d3d7::kDirect3DVertexBuffer7,
                 int(std::size(d3d7::kDirect3DVertexBuffer7))};
const Iface kClip{"IDirectDrawClipper", d3d7::kDirectDrawClipper, int(std::size(d3d7::kDirectDrawClipper))};
const Iface kPal{"IDirectDrawPalette", d3d7::kDirectDrawPalette, int(std::size(d3d7::kDirectDrawPalette))};

SRWLOCK g_lock = SRWLOCK_INIT;
struct Guard {
  Guard() { AcquireSRWLockExclusive(&g_lock); }
  ~Guard() { ReleaseSRWLockExclusive(&g_lock); }
};

// Distinct values of one state: up to kVals, then counted as "more".
constexpr int kVals = 12;
struct ValueSet {
  uint64_t calls = 0;
  uint32_t vals[kVals] = {};
  int n = 0;
  bool more = false;
  void add(uint32_t v) {
    ++calls;
    for (int i = 0; i < n; ++i)
      if (vals[i] == v) return;
    if (n < kVals) vals[n++] = v;
    else more = true;
  }
};
ValueSet g_rs[256];
ValueSet g_tss[8][32];
uint64_t g_rs_other = 0, g_tss_other = 0;

// Small keyed tallies (linear search; a few dozen keys at most).
struct Tally {
  static constexpr int kMax = 96;
  uint32_t key[kMax][4];
  uint64_t n[kMax];
  uint64_t sum[kMax];
  int count = 0;
  uint64_t dropped = 0;
  int add(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint64_t s = 0) {
    for (int i = 0; i < count; ++i)
      if (key[i][0] == a && key[i][1] == b && key[i][2] == c && key[i][3] == d) {
        ++n[i];
        sum[i] += s;
        return i;
      }
    if (count == kMax) {
      ++dropped;
      return -1;
    }
    key[count][0] = a; key[count][1] = b; key[count][2] = c; key[count][3] = d;
    n[count] = 1;
    sum[count] = s;
    return count++;
  }
};
Tally g_draw;      // api, primitive type, fvf (or 0 for VB), 0; sum = vertices
Tally g_lock_t;    // surface kind, flags
Tally g_blt;       // dst kind, src kind, flags
Tally g_bltfast;   // dst kind, src kind, trans
Tally g_flip;      // kind, flags
Tally g_clear;     // flags, rect count (0/1/more)
Tally g_xform;     // transform type
Tally g_colorkey;  // kind, flags
Tally g_tex;       // stage, null?, kind
Tally g_vblock;    // flags
Tally g_qi;        // interface, guid data1, data2, data3
Tally g_misc;      // kind (below), then up to three values
enum : uint32_t { kMiscPalette = 1, kMiscSurfaceFailed, kMiscVertexBuffer, kMiscRenderTarget, kMiscViewport };
const char* const kMiscNames[] = {"?", "CreatePalette flags", "CreateSurface failed caps/hr",
                                  "CreateVertexBuffer caps/fvf/count", "SetRenderTarget kind/flags",
                                  "SetViewport x:y w:h minz:maxz(x1000)"};

// QueryInterface source: index of the wrapped interface (0 = not wrapped).
const Iface* const kAll[] = {&kDD7, &kSurf7, &kD3D7, &kDev7, &kVB7, &kClip, &kPal};
uint32_t iface_index(const Iface* f) {
  for (uint32_t i = 0; i < std::size(kAll); ++i)
    if (kAll[i] == f) return i + 1;
  return 0;
}

// Surface kinds: caps + actual pixel format. Kind 0 = not created through a wrapped call.
struct Kind {
  DWORD caps1, caps2, pf_flags, fourcc, bits, r, g, b, a;
  uint64_t created;
  DWORD min_w, min_h, max_w, max_h, max_mips;
  DWORD req_flags;  // DDSD_* the client set in the request
};
constexpr int kMaxKinds = 64;
Kind g_kinds[kMaxKinds];
int g_kind_count = 1;  // 0 reserved
uint64_t g_kinds_dropped = 0;
std::unordered_map<const void*, uint16_t>* g_surf_kind = nullptr;

uint64_t g_frames = 0, g_draws = 0, g_surfaces = 0;
uint32_t g_period = 0;
DWORD g_next_period = 0;
uint64_t g_last_calls = 0, g_last_frames = 0, g_last_draws = 0;

int kind_of(const void* s) {
  if (!s || !g_surf_kind) return 0;
  auto it = g_surf_kind->find(s);
  return it == g_surf_kind->end() ? 0 : it->second;
}

// Reads the actual description of a new surface (through the original method, not counted) and files it.
void note_surface(IDirectDrawSurface7* s, DWORD req_flags) {
  if (!s) return;
  auto get_desc = reinterpret_cast<HRESULT(__stdcall*)(IDirectDrawSurface7*, DDSURFACEDESC2*)>(
      com_meter::original(s, 22));
  DDSURFACEDESC2 d{};
  d.dwSize = sizeof(d);
  if (!get_desc || FAILED(get_desc(s, &d))) return;
  const DDPIXELFORMAT& pf = d.ddpfPixelFormat;
  Guard g;
  ++g_surfaces;
  int k = 0;
  for (int i = 1; i < g_kind_count; ++i) {
    const Kind& x = g_kinds[i];
    if (x.caps1 == d.ddsCaps.dwCaps && x.caps2 == d.ddsCaps.dwCaps2 && x.pf_flags == pf.dwFlags &&
        x.fourcc == pf.dwFourCC && x.bits == pf.dwRGBBitCount && x.r == pf.dwRBitMask && x.g == pf.dwGBitMask &&
        x.b == pf.dwBBitMask && x.a == pf.dwRGBAlphaBitMask && x.req_flags == req_flags)
      k = i;
  }
  if (!k) {
    if (g_kind_count == kMaxKinds) {
      ++g_kinds_dropped;
      return;
    }
    k = g_kind_count++;
    Kind& x = g_kinds[k];
    x = Kind{d.ddsCaps.dwCaps, d.ddsCaps.dwCaps2, pf.dwFlags, pf.dwFourCC, pf.dwRGBBitCount, pf.dwRBitMask,
             pf.dwGBitMask, pf.dwBBitMask, pf.dwRGBAlphaBitMask, 0, d.dwWidth, d.dwHeight, d.dwWidth, d.dwHeight,
             0, req_flags};
    CORE_LOG("d3d7 surface kind %d: caps %08lx/%08lx pf flags %08lx fourcc %08lx bits %lu masks %08lx %08lx %08lx %08lx "
             "first %lux%lu mips %lu (request flags %08lx)",
             k, d.ddsCaps.dwCaps, d.ddsCaps.dwCaps2, pf.dwFlags, pf.dwFourCC, pf.dwRGBBitCount, pf.dwRBitMask,
             pf.dwGBitMask, pf.dwBBitMask, pf.dwRGBAlphaBitMask, d.dwWidth, d.dwHeight, d.dwMipMapCount, req_flags);
  }
  Kind& x = g_kinds[k];
  ++x.created;
  if (d.dwWidth < x.min_w) x.min_w = d.dwWidth;
  if (d.dwHeight < x.min_h) x.min_h = d.dwHeight;
  if (d.dwWidth > x.max_w) x.max_w = d.dwWidth;
  if (d.dwHeight > x.max_h) x.max_h = d.dwHeight;
  if (d.dwMipMapCount > x.max_mips) x.max_mips = d.dwMipMapCount;
  if (!g_surf_kind) g_surf_kind = new std::unordered_map<const void*, uint16_t>();
  (*g_surf_kind)[s] = static_cast<uint16_t>(k);
}

void follow(void* obj, const Iface* f) { com_meter::wrap(obj, f); }

template <typename Fn>
Fn orig(const void* self, int slot) {
  return reinterpret_cast<Fn>(com_meter::original(self, slot));
}

// ---- QueryInterface (every wrapped interface uses the same hook: slot 0) ----
HRESULT __stdcall qi(IUnknown* self, REFIID riid, void** out) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<HRESULT(__stdcall*)(IUnknown*, REFIID, void**)>(self, 0)(self, riid, out);
  const Iface* from = com_meter::iface_of(self);
  if (ext) {
    Guard g;
    g_qi.add(iface_index(from), riid.Data1, riid.Data2, riid.Data3);
  }
  if (SUCCEEDED(hr) && out && *out) {
    if (riid == IID_IDirect3D7) follow(*out, &kD3D7);
    else if (riid == IID_IDirectDraw7) follow(*out, &kDD7);
    else if (riid == IID_IDirectDrawSurface7) follow(*out, &kSurf7);
  }
  return hr;
}

// ---- IDirectDraw7 ----
HRESULT __stdcall dd_create_clipper(IDirectDraw7* self, DWORD f, LPDIRECTDRAWCLIPPER* out, IUnknown* u) {
  const HRESULT hr = orig<decltype(&dd_create_clipper)>(self, 4)(self, f, out, u);
  if (SUCCEEDED(hr) && out) follow(*out, &kClip);
  return hr;
}
HRESULT __stdcall dd_create_palette(IDirectDraw7* self, DWORD f, LPPALETTEENTRY e, LPDIRECTDRAWPALETTE* out,
                                    IUnknown* u) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<decltype(&dd_create_palette)>(self, 5)(self, f, e, out, u);
  if (SUCCEEDED(hr) && out) follow(*out, &kPal);
  if (ext) {
    Guard g;
    g_misc.add(kMiscPalette, f, 0, 0);
  }
  return hr;
}
HRESULT __stdcall dd_create_surface(IDirectDraw7* self, LPDDSURFACEDESC2 d, LPDIRECTDRAWSURFACE7* out, IUnknown* u) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<decltype(&dd_create_surface)>(self, 6)(self, d, out, u);
  if (SUCCEEDED(hr) && out && *out) {
    follow(*out, &kSurf7);
    if (ext) note_surface(*out, d ? d->dwFlags : 0);
  } else if (ext) {
    Guard g;
    g_misc.add(kMiscSurfaceFailed, d ? d->ddsCaps.dwCaps : 0, static_cast<uint32_t>(hr), 0);
  }
  return hr;
}
HRESULT __stdcall dd_get_gdi_surface(IDirectDraw7* self, LPDIRECTDRAWSURFACE7* out) {
  const HRESULT hr = orig<decltype(&dd_get_gdi_surface)>(self, 14)(self, out);
  if (SUCCEEDED(hr) && out) follow(*out, &kSurf7);
  return hr;
}
HRESULT __stdcall dd_set_coop(IDirectDraw7* self, HWND w, DWORD flags) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<decltype(&dd_set_coop)>(self, 20)(self, w, flags);
  if (ext) CORE_LOG("d3d7 SetCooperativeLevel(hwnd %p, flags %08lx) -> %08lx", static_cast<void*>(w), flags,
           static_cast<unsigned long>(hr));
  return hr;
}
HRESULT __stdcall dd_set_mode(IDirectDraw7* self, DWORD w, DWORD h, DWORD bpp, DWORD hz, DWORD flags) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<decltype(&dd_set_mode)>(self, 21)(self, w, h, bpp, hz, flags);
  if (ext) CORE_LOG("d3d7 SetDisplayMode(%lux%lux%lu, %lu Hz, flags %08lx) -> %08lx", w, h, bpp, hz, flags,
           static_cast<unsigned long>(hr));
  return hr;
}

// ---- IDirectDrawSurface7 ----
HRESULT __stdcall sf_blt(IDirectDrawSurface7* self, LPRECT dr, LPDIRECTDRAWSURFACE7 src, LPRECT sr, DWORD flags,
                         LPDDBLTFX fx) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_blt.add(kind_of(self), src ? kind_of(src) : 0xffff, flags, 0);
  }
  return orig<decltype(&sf_blt)>(self, 5)(self, dr, src, sr, flags, fx);
}
HRESULT __stdcall sf_bltfast(IDirectDrawSurface7* self, DWORD x, DWORD y, LPDIRECTDRAWSURFACE7 src, LPRECT r,
                             DWORD trans) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_bltfast.add(kind_of(self), kind_of(src), trans, 0);
  }
  return orig<decltype(&sf_bltfast)>(self, 7)(self, x, y, src, r, trans);
}
HRESULT __stdcall sf_flip(IDirectDrawSurface7* self, LPDIRECTDRAWSURFACE7 t, DWORD flags) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_flip.add(kind_of(self), flags, t ? 1 : 0, 0);
  }
  return orig<decltype(&sf_flip)>(self, 11)(self, t, flags);
}
HRESULT __stdcall sf_get_attached(IDirectDrawSurface7* self, LPDDSCAPS2 caps, LPDIRECTDRAWSURFACE7* out) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<decltype(&sf_get_attached)>(self, 12)(self, caps, out);
  if (SUCCEEDED(hr) && out && *out) {
    follow(*out, &kSurf7);
    int k;
    {
      Guard g;
      k = kind_of(*out);
    }
    if (!k && ext) note_surface(*out, 0x80000000u);  // marks "attached, not created"
  }
  return hr;
}
HRESULT __stdcall sf_lock(IDirectDrawSurface7* self, LPRECT r, LPDDSURFACEDESC2 d, DWORD flags, HANDLE h) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_lock_t.add(kind_of(self), flags, r ? 1 : 0, 0);
  }
  return orig<decltype(&sf_lock)>(self, 25)(self, r, d, flags, h);
}
HRESULT __stdcall sf_set_color_key(IDirectDrawSurface7* self, DWORD flags, LPDDCOLORKEY key) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_colorkey.add(kind_of(self), flags, key ? key->dwColorSpaceLowValue : 0, 0);
  }
  return orig<decltype(&sf_set_color_key)>(self, 29)(self, flags, key);
}

// ---- IDirect3D7 ----
HRESULT __stdcall d3_create_device(IDirect3D7* self, REFCLSID id, LPDIRECTDRAWSURFACE7 rt, LPDIRECT3DDEVICE7* out) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<decltype(&d3_create_device)>(self, 4)(self, id, rt, out);
  if (ext) CORE_LOG("d3d7 CreateDevice(guid %08lx-%04x-%04x, target kind %d) -> %08lx", id.Data1, id.Data2, id.Data3,
           kind_of(rt), static_cast<unsigned long>(hr));
  if (SUCCEEDED(hr) && out) follow(*out, &kDev7);
  return hr;
}
HRESULT __stdcall d3_create_vb(IDirect3D7* self, LPD3DVERTEXBUFFERDESC d, LPDIRECT3DVERTEXBUFFER7* out, DWORD f) {
  const bool ext = !com_meter::last_internal();
  const HRESULT hr = orig<decltype(&d3_create_vb)>(self, 5)(self, d, out, f);
  if (ext) {
    Guard g;
    g_misc.add(kMiscVertexBuffer, d ? d->dwCaps : 0, d ? d->dwFVF : 0, d ? d->dwNumVertices : 0);
  }
  if (SUCCEEDED(hr) && out) follow(*out, &kVB7);
  return hr;
}

// ---- IDirect3DDevice7 ----
void periodic();

HRESULT __stdcall dv_end_scene(IDirect3DDevice7* self) {
  const bool ext = !com_meter::last_internal();
  if (ext) ++g_frames;
  if (g_period) periodic();
  return orig<decltype(&dv_end_scene)>(self, 6)(self);
}
HRESULT __stdcall dv_get_d3d(IDirect3DDevice7* self, LPDIRECT3D7* out) {
  const HRESULT hr = orig<decltype(&dv_get_d3d)>(self, 7)(self, out);
  if (SUCCEEDED(hr) && out) follow(*out, &kD3D7);
  return hr;
}
HRESULT __stdcall dv_set_rt(IDirect3DDevice7* self, LPDIRECTDRAWSURFACE7 s, DWORD f) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_misc.add(kMiscRenderTarget, kind_of(s), f, 0);
  }
  return orig<decltype(&dv_set_rt)>(self, 8)(self, s, f);
}
HRESULT __stdcall dv_get_rt(IDirect3DDevice7* self, LPDIRECTDRAWSURFACE7* out) {
  const HRESULT hr = orig<decltype(&dv_get_rt)>(self, 9)(self, out);
  if (SUCCEEDED(hr) && out) follow(*out, &kSurf7);
  return hr;
}
HRESULT __stdcall dv_clear(IDirect3DDevice7* self, DWORD n, LPD3DRECT r, DWORD flags, D3DCOLOR c, D3DVALUE z,
                           DWORD st) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_clear.add(flags, n > 1 ? 2 : n, 0, 0);
  }
  return orig<decltype(&dv_clear)>(self, 10)(self, n, r, flags, c, z, st);
}
HRESULT __stdcall dv_set_transform(IDirect3DDevice7* self, D3DTRANSFORMSTATETYPE t, LPD3DMATRIX m) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_xform.add(t, 0, 0, 0);
  }
  return orig<decltype(&dv_set_transform)>(self, 11)(self, t, m);
}
HRESULT __stdcall dv_set_viewport(IDirect3DDevice7* self, LPD3DVIEWPORT7 v) {
  const bool ext = !com_meter::last_internal();
  if (ext && v) {
    Guard g;
    g_misc.add(kMiscViewport, (v->dwX << 16) | (v->dwY & 0xffff), (v->dwWidth << 16) | (v->dwHeight & 0xffff),
               static_cast<uint32_t>(v->dvMinZ * 1000) << 16 | static_cast<uint32_t>(v->dvMaxZ * 1000));
  }
  return orig<decltype(&dv_set_viewport)>(self, 13)(self, v);
}
HRESULT __stdcall dv_set_rs(IDirect3DDevice7* self, D3DRENDERSTATETYPE s, DWORD v) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    if (static_cast<unsigned>(s) < 256) g_rs[s].add(v);
    else ++g_rs_other;
  }
  return orig<decltype(&dv_set_rs)>(self, 20)(self, s, v);
}
void note_draw(uint32_t api, uint32_t type, uint32_t fvf, uint64_t verts) {
  Guard g;
  ++g_draws;
  g_draw.add(api, type, fvf, 0, verts);
}
HRESULT __stdcall dv_draw(IDirect3DDevice7* self, D3DPRIMITIVETYPE t, DWORD fvf, LPVOID v, DWORD n, DWORD f) {
  const bool ext = !com_meter::last_internal();
  if (ext) note_draw(25, t, fvf, n);
  return orig<decltype(&dv_draw)>(self, 25)(self, t, fvf, v, n, f);
}
HRESULT __stdcall dv_draw_indexed(IDirect3DDevice7* self, D3DPRIMITIVETYPE t, DWORD fvf, LPVOID v, DWORD n,
                                  LPWORD idx, DWORD ni, DWORD f) {
  const bool ext = !com_meter::last_internal();
  if (ext) note_draw(26, t, fvf, ni);
  return orig<decltype(&dv_draw_indexed)>(self, 26)(self, t, fvf, v, n, idx, ni, f);
}
HRESULT __stdcall dv_draw_strided(IDirect3DDevice7* self, D3DPRIMITIVETYPE t, DWORD fvf,
                                  LPD3DDRAWPRIMITIVESTRIDEDDATA d, DWORD n, DWORD f) {
  const bool ext = !com_meter::last_internal();
  if (ext) note_draw(29, t, fvf, n);
  return orig<decltype(&dv_draw_strided)>(self, 29)(self, t, fvf, d, n, f);
}
HRESULT __stdcall dv_draw_indexed_strided(IDirect3DDevice7* self, D3DPRIMITIVETYPE t, DWORD fvf,
                                          LPD3DDRAWPRIMITIVESTRIDEDDATA d, DWORD n, LPWORD idx, DWORD ni, DWORD f) {
  const bool ext = !com_meter::last_internal();
  if (ext) note_draw(30, t, fvf, ni);
  return orig<decltype(&dv_draw_indexed_strided)>(self, 30)(self, t, fvf, d, n, idx, ni, f);
}
HRESULT __stdcall dv_draw_vb(IDirect3DDevice7* self, D3DPRIMITIVETYPE t, LPDIRECT3DVERTEXBUFFER7 vb, DWORD s,
                             DWORD n, DWORD f) {
  const bool ext = !com_meter::last_internal();
  if (ext) note_draw(31, t, 0, n);
  return orig<decltype(&dv_draw_vb)>(self, 31)(self, t, vb, s, n, f);
}
HRESULT __stdcall dv_draw_indexed_vb(IDirect3DDevice7* self, D3DPRIMITIVETYPE t, LPDIRECT3DVERTEXBUFFER7 vb, DWORD s,
                                     DWORD n, LPWORD idx, DWORD ni, DWORD f) {
  const bool ext = !com_meter::last_internal();
  if (ext) note_draw(32, t, 0, ni);
  return orig<decltype(&dv_draw_indexed_vb)>(self, 32)(self, t, vb, s, n, idx, ni, f);
}
HRESULT __stdcall dv_get_texture(IDirect3DDevice7* self, DWORD stage, LPDIRECTDRAWSURFACE7* out) {
  const HRESULT hr = orig<decltype(&dv_get_texture)>(self, 34)(self, stage, out);
  if (SUCCEEDED(hr) && out && *out) follow(*out, &kSurf7);
  return hr;
}
HRESULT __stdcall dv_set_texture(IDirect3DDevice7* self, DWORD stage, LPDIRECTDRAWSURFACE7 s) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_tex.add(stage, s ? 0 : 1, kind_of(s), 0);
  }
  return orig<decltype(&dv_set_texture)>(self, 35)(self, stage, s);
}
HRESULT __stdcall dv_set_tss(IDirect3DDevice7* self, DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    if (stage < 8 && static_cast<unsigned>(t) < 32) g_tss[stage][t].add(v);
    else ++g_tss_other;
  }
  return orig<decltype(&dv_set_tss)>(self, 37)(self, stage, t, v);
}

// ---- IDirect3DVertexBuffer7 ----
HRESULT __stdcall vb_lock(IDirect3DVertexBuffer7* self, DWORD flags, LPVOID* p, LPDWORD n) {
  const bool ext = !com_meter::last_internal();
  if (ext) {
    Guard g;
    g_vblock.add(flags, 0, 0, 0);
  }
  return orig<decltype(&vb_lock)>(self, 3)(self, flags, p, n);
}

bool g_typed_done = false;
void register_typed() {
  if (g_typed_done) return;
  g_typed_done = true;
  auto t = [](const Iface& f, int slot, auto fn) { com_meter::set_typed(&f, slot, reinterpret_cast<void*>(fn)); };
  for (const Iface* f : {&kDD7, &kSurf7, &kD3D7, &kDev7})
    com_meter::set_typed(f, 0, reinterpret_cast<void*>(&qi));
  t(kDD7, 4, &dd_create_clipper);
  t(kDD7, 5, &dd_create_palette);
  t(kDD7, 6, &dd_create_surface);
  t(kDD7, 14, &dd_get_gdi_surface);
  t(kDD7, 20, &dd_set_coop);
  t(kDD7, 21, &dd_set_mode);
  t(kSurf7, 5, &sf_blt);
  t(kSurf7, 7, &sf_bltfast);
  t(kSurf7, 11, &sf_flip);
  t(kSurf7, 12, &sf_get_attached);
  t(kSurf7, 25, &sf_lock);
  t(kSurf7, 29, &sf_set_color_key);
  t(kD3D7, 4, &d3_create_device);
  t(kD3D7, 5, &d3_create_vb);
  t(kDev7, 6, &dv_end_scene);
  t(kDev7, 7, &dv_get_d3d);
  t(kDev7, 8, &dv_set_rt);
  t(kDev7, 9, &dv_get_rt);
  t(kDev7, 10, &dv_clear);
  t(kDev7, 11, &dv_set_transform);
  t(kDev7, 13, &dv_set_viewport);
  t(kDev7, 20, &dv_set_rs);
  t(kDev7, 25, &dv_draw);
  t(kDev7, 26, &dv_draw_indexed);
  t(kDev7, 29, &dv_draw_strided);
  t(kDev7, 30, &dv_draw_indexed_strided);
  t(kDev7, 31, &dv_draw_vb);
  t(kDev7, 32, &dv_draw_indexed_vb);
  t(kDev7, 34, &dv_get_texture);
  t(kDev7, 35, &dv_set_texture);
  t(kDev7, 37, &dv_set_tss);
  t(kVB7, 3, &vb_lock);
}

void first_seen(const Iface* f, int slot, uintptr_t ret) {
  char at[160];
  core::pe::where(ret, at, sizeof(at));
  CORE_LOG("d3d7 first call %s::%s from %s", f->name, slot < f->count ? f->methods[slot] : "?", at);
}

int distinct_methods() {
  com_meter::MethodTotal t[256];
  int n = com_meter::totals(t, 256), m = 0;
  for (int i = 0; i < n; ++i)
    if (t[i].calls) ++m;
  return m;
}

void periodic() {
  const DWORD now = GetTickCount();
  if (static_cast<int32_t>(now - g_next_period) < 0) return;
  const bool first = g_next_period == 0;
  g_next_period = now + g_period;
  if (first) return;
  const Counts c = counts();
  const uint64_t f = c.frames - g_last_frames;
  CORE_LOG("d3d7: %llu calls, %llu frames, %.1f draws/frame, %d methods used, %llu surfaces created",
           c.calls - g_last_calls, f, f ? double(c.draws - g_last_draws) / double(f) : 0.0, c.methods, c.surfaces);
  g_last_calls = c.calls;
  g_last_frames = c.frames;
  g_last_draws = c.draws;
}

void log_values(const char* what, const ValueSet& v) {
  char buf[256];
  int p = 0;
  for (int i = 0; i < v.n && p < 220; ++i) p += std::snprintf(buf + p, sizeof(buf) - p, "%s%lu", i ? "," : "", v.vals[i]);
  buf[p] = 0;
  CORE_LOG("d3d7 %s: %llu calls, values %s%s", what, v.calls, buf, v.more ? ",..." : "");
}

}  // namespace

void wrap_directdraw7(void* ddraw7) {
  if (!ddraw7) return;
  register_typed();
  com_meter::set_first_seen(&first_seen);
  follow(ddraw7, &kDD7);
}

void set_period(uint32_t period_ms) { g_period = period_ms; }

Counts counts() {
  Counts c{};
  c.calls = com_meter::summary().calls;
  c.frames = g_frames;
  c.draws = g_draws;
  c.surfaces = g_surfaces;
  c.methods = distinct_methods();
  return c;
}

void report(const char* tag) {
  const com_meter::Summary s = com_meter::summary();
  Guard g;
  CORE_LOG("%s: %d vtables, %llu calls, %llu frames, %llu draws, %llu surfaces, %d threads", tag, s.vtables, s.calls,
           g_frames, g_draws, g_surfaces, s.threads);
  for (int i = 0; i < s.threads; ++i) CORE_LOG("d3d7 thread %lu: %llu calls", s.thread_id[i], s.thread_calls[i]);
  com_meter::MethodTotal t[256];
  const int n = com_meter::totals(t, 256);
  for (int i = 0; i < n; ++i)
    CORE_LOG("d3d7 method %s::%s: %llu calls (internal %llu)", t[i].iface->name, t[i].iface->methods[t[i].slot],
             t[i].calls, t[i].internal);
  char what[64];
  for (int st = 0; st < 256; ++st)
    if (g_rs[st].calls) {
      std::snprintf(what, sizeof(what), "renderstate %d", st);
      log_values(what, g_rs[st]);
    }
  for (int sg = 0; sg < 8; ++sg)
    for (int ty = 0; ty < 32; ++ty)
      if (g_tss[sg][ty].calls) {
        std::snprintf(what, sizeof(what), "stagestate %d/%d", sg, ty);
        log_values(what, g_tss[sg][ty]);
      }
  if (g_rs_other || g_tss_other) CORE_LOG("d3d7 states out of range: render %llu, stage %llu", g_rs_other, g_tss_other);
  for (int k = 1; k < g_kind_count; ++k) {
    const Kind& x = g_kinds[k];
    CORE_LOG("d3d7 surface kind %d: %llu created, caps %08lx/%08lx pf %08lx fourcc %08lx bits %lu masks %08lx %08lx "
             "%08lx %08lx, %lux%lu..%lux%lu, mips <= %lu, request flags %08lx",
             k, x.created, x.caps1, x.caps2, x.pf_flags, x.fourcc, x.bits, x.r, x.g, x.b, x.a, x.min_w, x.min_h,
             x.max_w, x.max_h, x.max_mips, x.req_flags);
  }
  auto dump = [](const char* name, const Tally& t, const char* fmt) {
    for (int i = 0; i < t.count; ++i) {
      char k[128];
      std::snprintf(k, sizeof(k), fmt, t.key[i][0], t.key[i][1], t.key[i][2], t.key[i][3]);
      CORE_LOG("d3d7 %s %s: %llu (sum %llu)", name, k, t.n[i], t.sum[i]);
    }
    if (t.dropped) CORE_LOG("d3d7 %s: %llu not listed (table full)", name, t.dropped);
  };
  dump("draw", g_draw, "slot %u type %u fvf %08x");
  dump("lock", g_lock_t, "kind %u flags %08x rect %u");
  dump("blt", g_blt, "dst %u src %u flags %08x");
  dump("bltfast", g_bltfast, "dst %u src %u trans %08x");
  dump("flip", g_flip, "kind %u flags %08x target %u");
  dump("clear", g_clear, "flags %08x rects %u");
  dump("transform", g_xform, "type %u");
  dump("colorkey", g_colorkey, "kind %u flags %08x low %08x");
  dump("texture", g_tex, "stage %u null %u kind %u");
  dump("vblock", g_vblock, "flags %08x");
  dump("qi", g_qi, "from %u iid %08x-%04x-%04x");
  for (int i = 0; i < g_misc.count; ++i) {
    const uint32_t* k = g_misc.key[i];
    CORE_LOG("d3d7 misc %s: %08x %08x %08x: %llu", k[0] < std::size(kMiscNames) ? kMiscNames[k[0]] : "?", k[1], k[2],
             k[3], g_misc.n[i]);
  }
  if (g_kinds_dropped) CORE_LOG("d3d7 surfaces of unlisted kinds: %llu", g_kinds_dropped);
}

void reset_for_test() {
  Guard g;
  for (auto& v : g_rs) v = ValueSet{};
  for (auto& row : g_tss)
    for (auto& v : row) v = ValueSet{};
  g_rs_other = g_tss_other = 0;
  for (Tally* t : {&g_draw, &g_lock_t, &g_blt, &g_bltfast, &g_flip, &g_clear, &g_xform, &g_colorkey, &g_tex,
                   &g_vblock, &g_qi, &g_misc})
    t->count = 0, t->dropped = 0;
  g_kind_count = 1;
  g_kinds_dropped = 0;
  if (g_surf_kind) g_surf_kind->clear();
  g_frames = g_draws = g_surfaces = 0;
  g_next_period = 0;
  g_last_calls = g_last_frames = g_last_draws = 0;
  g_typed_done = false;
}

}  // namespace core::d3d7_meter
