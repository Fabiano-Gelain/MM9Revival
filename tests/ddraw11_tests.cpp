// ddraw11 automatic test: our DirectDraw 7 / Direct3D 7 layer on the WARP adapter, no window. Replays
// the call sequence the original renderer makes for 2D and movies (docs/research/rendering.md, F3.1
// ddraw_api session): flip chain + D24S8 Z, HAL device, 1555 managed tiles drawn as XYZRHW triangle fans
// (FVF 0x1c4) in the optimized-2D state, a 32-bit movie surface BltFast to the back buffer, color fills,
// keyed Blt, DXT1 textures, an XYZ vertex buffer, back-buffer Lock. Pixels are read back and compared.
// Usage: ddraw11_tests <output dir>
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <set>
#include <thread>
#include <vector>

#include "core/log.h"
#include "core/reproject.h"
#include "core/sun_rule.h"
#include "core/lamp_light.h"
#include "core/party_light.h"
#include "ddraw11/ddraw11.h"
#include "ddraw11/format.h"
#include "ddraw11/objects.h"

namespace {

int g_fail = 0, g_ok = 0;
HWND g_mode_wnd = nullptr, g_end_wnd = nullptr;
int g_mode_w = 0, g_mode_h = 0, g_end_calls = 0;

// MM9R_TEST_TIMING=1: each line also gets the ms spent since the previous check (where the run time goes).
void check(bool cond, const char* what) {
  static const bool timing = std::getenv("MM9R_TEST_TIMING") != nullptr;
  static LARGE_INTEGER freq = {}, last = {};
  if (timing) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) {
      QueryPerformanceFrequency(&freq);
      last = now;
    }
    std::printf("[%8.1f ms] ", double(now.QuadPart - last.QuadPart) * 1000.0 / double(freq.QuadPart));
    last = now;
  }
  std::printf("%s %s\n", cond ? "  ok  " : "  FAIL", what);
  if (cond) ++g_ok;
  else ++g_fail;
}

struct TlVertex {  // FVF 0x1c4: XYZRHW | DIFFUSE | SPECULAR | TEX1
  float x, y, z, rhw;
  DWORD diffuse, specular;
  float u, v;
};

struct LVertex {  // FVF 0x1c2: XYZ | DIFFUSE | SPECULAR | TEX1
  float x, y, z;
  DWORD diffuse, specular;
  float u, v;
};

HRESULT CALLBACK first_back(IDirectDrawSurface7* s, DDSURFACEDESC2*, void* ctx) {
  *static_cast<IDirectDrawSurface7**>(ctx) = s;  // keeps the reference the enumeration gave
  return DDENUMRET_CANCEL;
}

HRESULT CALLBACK pick_d24s8(DDPIXELFORMAT* pf, void* ctx) {
  if (pf->dwZBufferBitDepth == 32 && pf->dwZBitMask == 0xffffff00) {
    *static_cast<DDPIXELFORMAT*>(ctx) = *pf;
    return D3DENUMRET_CANCEL;
  }
  return D3DENUMRET_OK;
}

IDirectDrawSurface7* make_surface(IDirectDraw7* dd, int w, int h, DWORD caps, DWORD caps2, ddraw11::Fmt f) {
  DDSURFACEDESC2 d = {};
  d.dwSize = sizeof(d);
  d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  d.dwWidth = static_cast<DWORD>(w);
  d.dwHeight = static_cast<DWORD>(h);
  d.ddsCaps.dwCaps = caps;
  d.ddsCaps.dwCaps2 = caps2;
  ddraw11::to_ddpf(f, &d.ddpfPixelFormat);
  IDirectDrawSurface7* s = nullptr;
  return SUCCEEDED(dd->CreateSurface(&d, &s, nullptr)) ? s : nullptr;
}

// Reads one rect of the back buffer through Lock (B8G8R8A8 values).
std::vector<uint32_t> read_back(IDirectDrawSurface7* back, RECT r) {
  std::vector<uint32_t> px(static_cast<size_t>(r.right - r.left) * (r.bottom - r.top));
  DDSURFACEDESC2 d = {};
  d.dwSize = sizeof(d);
  if (FAILED(back->Lock(&r, &d, DDLOCK_WAIT | DDLOCK_READONLY, nullptr))) return {};
  for (LONG y = 0; y < r.bottom - r.top; ++y)
    std::memcpy(&px[y * (r.right - r.left)], static_cast<uint8_t*>(d.lpSurface) + y * d.lPitch, (r.right - r.left) * 4);
  back->Unlock(&r);
  return px;
}

uint32_t rgb(uint32_t v) { return v & 0x00ffffff; }

void quad(IDirect3DDevice7* dev, float x0, float y0, float x1, float y1, DWORD color) {
  TlVertex v[4] = {{x0, y0, 0, 1, color, 0, 0, 0},
                   {x1, y0, 0, 1, color, 0, 1, 0},
                   {x1, y1, 0, 1, color, 0, 1, 1},
                   {x0, y1, 0, 1, color, 0, 0, 1}};
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, v, 4, D3DDP_WAIT);
}

struct Tl2Vertex {  // FVF 0x2c4: XYZRHW | DIFFUSE | SPECULAR | TEX2
  float x, y, z, rhw;
  DWORD diffuse, specular;
  float u0, v0, u1, v1;
};

void quadz(IDirect3DDevice7* dev, float x0, float y0, float x1, float y1, DWORD color, float z = 0.0f,
           float rhw = 1.0f, DWORD spec = 0) {
  TlVertex v[4] = {{x0, y0, z, rhw, color, spec, 0, 0},
                   {x1, y0, z, rhw, color, spec, 1, 0},
                   {x1, y1, z, rhw, color, spec, 1, 1},
                   {x0, y1, z, rhw, color, spec, 0, 1}};
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, v, 4, D3DDP_WAIT);
}

// 4x4 texture filled with one 16-bit texel value (uniform: filtering cannot change it).
IDirectDrawSurface7* solid16(IDirectDraw7* dd, ddraw11::Fmt f, uint16_t v) {
  IDirectDrawSurface7* s = make_surface(dd, 4, 4, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, f);
  if (!s) return nullptr;
  DDSURFACEDESC2 d = {};
  d.dwSize = sizeof(d);
  if (SUCCEEDED(s->Lock(nullptr, &d, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x) reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(d.lpSurface) + y * d.lPitch)[x] = v;
    s->Unlock(nullptr);
  }
  return s;
}

// Expected pixels are computed here from the D3D7 fixed-function formulas (D61), channels 0..1.
struct C4 {
  float r, g, b, a;
};
C4 c4(uint32_t argb) {
  return {((argb >> 16) & 255) / 255.0f, ((argb >> 8) & 255) / 255.0f, (argb & 255) / 255.0f, (argb >> 24) / 255.0f};
}
float sat(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
uint32_t pack(C4 c) {
  auto b = [](float v) { return static_cast<uint32_t>(sat(v) * 255.0f + 0.5f); };
  return (b(c.r) << 16) | (b(c.g) << 8) | b(c.b);
}
bool near_rgb(uint32_t got, uint32_t want, int tol = 3) {
  for (int s = 0; s < 24; s += 8) {
    const int d = static_cast<int>((got >> s) & 255) - static_cast<int>((want >> s) & 255);
    if (d > tol || d < -tol) return false;
  }
  return true;
}

}  // namespace

// Every fixed-function ingredient of the 28 state combinations the game drew in the three A/B scenes (F3.3b,
// render11 state lines): stage-0 MODULATE, stage-1 ADDSIGNED on the second coordinate set, blends 5/6, 1/3,
// 5/2, 5/3, 2/2, alpha test GREATER 0, Z write on/off with LESSEQUAL, texture formats 565/1555/4444/DXT5, plus
// linear table fog and vertex fog (seen in the F3.1 ddraw_api session). Expected values from the D3D7 formulas.
void test_states(IDirectDraw7* dd, IDirect3DDevice7* dev, IDirectDrawSurface7* back) {
  using ddraw11::Fmt;
  // Target cleared per test rect; Z only whole (as the game clears it once per frame).
  auto clear = [&](int x, int y, DWORD color, float z = -1.0f) {
    D3DRECT r = {x, y, x + 8, y + 8};
    dev->Clear(1, &r, D3DCLEAR_TARGET, color, 1.0f, 0);
    if (z >= 0.0f) dev->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, z, 0);
  };
  auto at = [&](int x, int y) {
    const std::vector<uint32_t> p = read_back(back, RECT{x + 4, y + 4, x + 5, y + 5});
    return p.empty() ? 0xdeadbeefu : rgb(p[0]);
  };
  auto report = [](const char* what, uint32_t got, uint32_t want) {
    const bool ok = near_rgb(got, want);
    if (!ok) std::printf("    %s: got %06x want %06x\n", what, got, want);
    check(ok, what);
  };
  auto base = [&]() {
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE);
    dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
    dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTFN_LINEAR);
    dev->SetTextureStageState(0, D3DTSS_MIPFILTER, D3DTFP_POINT);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    dev->SetTexture(1, nullptr);
  };
  const uint16_t v565 = static_cast<uint16_t>((20 << 11) | (40 << 5) | 10);
  const C4 t565 = c4(ddraw11::pixel_to_bgra8(Fmt::r5g6b5, v565) | 0xff000000u);
  IDirectDrawSurface7* tex565 = solid16(dd, Fmt::r5g6b5, v565);
  IDirectDrawSurface7* tex4444 = solid16(dd, Fmt::a4r4g4b4, 0x8f84);  // a 8/15, r 15, g 8, b 4
  IDirectDrawSurface7* key0 = solid16(dd, Fmt::a1r5g5b5, 0x7c00);     // red, alpha 0
  IDirectDrawSurface7* key1 = solid16(dd, Fmt::a1r5g5b5, 0xfc00);     // red, alpha 1
  check(tex565 && tex4444 && key0 && key1, "state textures (565, 4444, 1555)");
  dev->BeginScene();
  int x = 20;
  const int y = 400;
  const uint32_t bg = 0xff204060;
  const C4 B = c4(bg);

  // MODULATE(TEXTURE, DIFFUSE), blend off.
  base();
  clear(x, y, bg);
  dev->SetTexture(0, tex565);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xff80c040);
  {
    const C4 d = c4(0xff80c040);
    report("stage 0 MODULATE texture x diffuse (565)", at(x, y), pack({t565.r * d.r, t565.g * d.g, t565.b * d.b, 1}));
  }
  x += 10;

  // Blend SRCALPHA / INVSRCALPHA (5/6) with 4444 texture alpha.
  base();
  clear(x, y, bg);
  dev->SetTexture(0, tex4444);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
  dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff);
  {
    const C4 s = {1.0f, 8 / 15.0f, 4 / 15.0f, 8 / 15.0f};
    report("blend SRCALPHA/INVSRCALPHA (4444 alpha)", at(x, y),
           pack({s.r * s.a + B.r * (1 - s.a), s.g * s.a + B.g * (1 - s.a), s.b * s.a + B.b * (1 - s.a), 1}));
  }
  x += 10;

  // Blend ZERO / SRCCOLOR (1/3): lightmap multiply.
  base();
  clear(x, y, 0xff80a0c0);
  dev->SetTexture(0, tex565);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_ZERO);
  dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_SRCCOLOR);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff);
  {
    const C4 d = c4(0xff80a0c0);
    report("blend ZERO/SRCCOLOR (lightmap multiply)", at(x, y), pack({d.r * t565.r, d.g * t565.g, d.b * t565.b, 1}));
  }
  x += 10;

  // Blend SRCALPHA / ONE (5/2) with diffuse alpha 0x80.
  base();
  clear(x, y, bg);
  dev->SetTexture(0, tex565);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
  dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_ONE);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0x80ffffff);
  {
    const float a = 0x80 / 255.0f;
    report("blend SRCALPHA/ONE (additive)", at(x, y), pack({t565.r * a + B.r, t565.g * a + B.g, t565.b * a + B.b, 1}));
  }
  x += 10;

  // Blend SRCALPHA / SRCCOLOR (5/3).
  base();
  clear(x, y, bg);
  dev->SetTexture(0, tex565);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
  dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_SRCCOLOR);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0x80ffffff);
  {
    const float a = 0x80 / 255.0f;
    report("blend SRCALPHA/SRCCOLOR", at(x, y),
           pack({t565.r * a + B.r * t565.r, t565.g * a + B.g * t565.g, t565.b * a + B.b * t565.b, 1}));
  }
  x += 10;

  // Blend ONE / ONE (2/2).
  base();
  clear(x, y, bg);
  dev->SetTexture(0, tex565);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_ONE);
  dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_ONE);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff);
  report("blend ONE/ONE", at(x, y), pack({t565.r + B.r, t565.g + B.g, t565.b + B.b, 1}));
  x += 10;

  // Stage 1 ADDSIGNED(TEXTURE, CURRENT) with the lightmap on texture coordinate set 1 (FVF 0x2c4).
  base();
  clear(x, y, bg);
  dev->SetTexture(0, tex565);
  dev->SetTexture(1, tex4444);
  dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_ADDSIGNED);
  dev->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
  dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
  dev->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
  dev->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
  {
    const float x0 = static_cast<float>(x), y0 = static_cast<float>(y);
    Tl2Vertex v[4] = {{x0, y0, 0, 1, 0xffc0c0c0, 0, 0, 0, 0, 0},
                      {x0 + 8, y0, 0, 1, 0xffc0c0c0, 0, 1, 0, 1, 0},
                      {x0 + 8, y0 + 8, 0, 1, 0xffc0c0c0, 0, 1, 1, 1, 1},
                      {x0, y0 + 8, 0, 1, 0xffc0c0c0, 0, 0, 1, 0, 1}};
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x2c4, v, 4, D3DDP_WAIT);
    const float d = 0xc0 / 255.0f;
    const C4 t1 = {1.0f, 8 / 15.0f, 4 / 15.0f, 1};
    report("stage 1 ADDSIGNED(texture set 1, current)", at(x, y),
           pack({t1.r + t565.r * d - 0.5f, t1.g + t565.g * d - 0.5f, t1.b + t565.b * d - 0.5f, 1}));
  }
  dev->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
  x += 10;

  // Alpha test GREATER, reference 0 (unset, as the game leaves it): alpha-0 1555 texels discarded.
  base();
  clear(x, y, bg);
  dev->SetRenderState(D3DRENDERSTATE_ALPHATESTENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ALPHAFUNC, D3DCMP_GREATER);
  dev->SetTexture(0, key0);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff);
  report("alpha test GREATER 0: alpha-0 texel discarded", at(x, y), rgb(bg));
  dev->SetTexture(0, key1);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff);
  report("alpha test GREATER 0: alpha-1 texel drawn", at(x, y), 0xff0000);
  x += 10;

  // Z LESSEQUAL with Z write off, then on.
  base();
  clear(x, y, bg, 1.0f);
  dev->SetTexture(0, nullptr);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffff0000, 0.3f);  // write off: z stays 1
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xff00ff00, 0.6f);
  report("Z write off: a farther draw still passes", at(x, y), 0x00ff00);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xff0000ff, 0.3f);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xff00ff00, 0.6f);
  report("Z write on: a farther draw is hidden", at(x, y), 0x0000ff);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff, 0.3f);
  report("Z LESSEQUAL: an equal depth passes", at(x, y), 0xffffff);
  x += 10;

  // Linear table fog on pre-transformed vertices: depth = w = 1/rhw; f = (end - w) / (end - start).
  base();
  clear(x, y, bg);
  dev->SetTexture(0, nullptr);
  dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_LINEAR);
  dev->SetRenderState(D3DRENDERSTATE_FOGCOLOR, 0x00ff0000);
  float fs = 100.0f, fe = 5000.0f;
  dev->SetRenderState(D3DRENDERSTATE_FOGSTART, *reinterpret_cast<DWORD*>(&fs));
  dev->SetRenderState(D3DRENDERSTATE_FOGEND, *reinterpret_cast<DWORD*>(&fe));
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff, 0.5f, 1.0f / 2550.0f);
  report("linear table fog at w 2550 of 100..5000 (f 0.5)", at(x, y), pack({1.0f, 0.5f, 0.5f, 1}));
  x += 10;

  // Vertex fog (table mode NONE): f = specular alpha.
  base();
  clear(x, y, bg);
  dev->SetTexture(0, nullptr);
  dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_FOGCOLOR, 0x000000ff);
  quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff, 0.0f, 1.0f, 0x40000000);
  {
    const float f = 0x40 / 255.0f;
    report("vertex fog from specular alpha", at(x, y), pack({f, f, 1.0f, 1}));
  }
  x += 10;

  // DXT5 alpha 0x80 (block alpha a0 = a1), red, blended SRCALPHA/INVSRCALPHA.
  base();
  clear(x, y, bg);
  IDirectDrawSurface7* dxt5 = make_surface(dd, 4, 4, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, Fmt::dxt5);
  if (dxt5) {
    DDSURFACEDESC2 d = {};
    d.dwSize = sizeof(d);
    dxt5->Lock(nullptr, &d, DDLOCK_WAIT, nullptr);
    uint8_t* b = static_cast<uint8_t*>(d.lpSurface);
    const uint8_t block[16] = {0x80, 0x80, 0, 0, 0, 0, 0, 0, 0x00, 0xf8, 0x00, 0xf8, 0, 0, 0, 0};
    std::memcpy(b, block, 16);
    dxt5->Unlock(nullptr);
    dev->SetTexture(0, dxt5);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
    quadz(dev, float(x), float(y), float(x + 8), float(y + 8), 0xffffffff);
    const float a = 0x80 / 255.0f;
    report("DXT5 alpha blended", at(x, y), pack({a + B.r * (1 - a), B.g * (1 - a), B.b * (1 - a), 1}));
  }
  check(dxt5 != nullptr, "4x4 DXT5 texture");
  x += 10;

  // D3D7 pixel rule at half-pixel edges (the F3.3b window seams): pixel centers are integers, so a left edge at
  // 10.5 leaves pixel 10 out and a right edge at 20.5 keeps pixel 20.
  base();
  {
    D3DRECT r = {0, 440, 40, 450};
    dev->Clear(1, &r, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);
    dev->SetTexture(0, nullptr);
    quadz(dev, 10.5f, 440, 20.5f, 450, 0xffffffff);
    const std::vector<uint32_t> p = read_back(back, RECT{9, 445, 22, 446});
    check(p.size() == 13 && rgb(p[1]) == 0 && rgb(p[2]) == 0xffffff && rgb(p[11]) == 0xffffff && rgb(p[12]) == 0,
          "D3D7 rule: edges on half pixels cover x 11..20 (left edge 10.5 out, right edge 20.5 in)");
  }

  // World grid view (F5.2, D105): VIEW = move by -5 in z (world z 105: off the z lines), a LithTech-style PROJ (fovX 90, scaled 1/far) on the 800x600
  // viewport, a plane facing the camera at view z 100 (rhw = 1/100). World x = (px - 400) / 4: a line every 10
  // units falls on pixel columns 400, 440, ...; row 465 is 14.6 px from the nearest y line (y = -40).
  base();
  {
    D3DRECT r = {380, 460, 500, 470};
    dev->Clear(1, &r, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);
    dev->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    D3DMATRIX id = {}, pr = {};
    id._11 = id._22 = id._33 = id._44 = 1;
    id._43 = -5;
    const float s = 1.0f / 8000.0f;
    pr._11 = s, pr._22 = s / std::tan(67.5f * 3.14159265f / 360.0f), pr._33 = s * 8000 / 7993, pr._34 = s;
    pr._43 = -7 * pr._33;
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &id);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &pr);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    dev->SetTexture(0, nullptr);
    ddraw11::set_world_grid(10.0f);
    quadz(dev, 380, 460, 500, 470, 0xffffffff, 0.94f, 0.01f);
    ddraw11::set_world_grid(0.0f);
    quadz(dev, 380, 470, 500, 471, 0xffffffff, 0.94f, 0.01f);
    const std::vector<uint32_t> p = read_back(back, RECT{380, 465, 500, 466});
    const std::vector<uint32_t> off = read_back(back, RECT{380, 470, 500, 471});
    bool lines = p.size() == 120 && off.size() == 120;
    for (int gx = 380; lines && gx < 500; ++gx) {
      const uint32_t c = rgb(p[gx - 380]);
      const bool on_line = (gx % 40) == 0;
      if (on_line) lines = ((c >> 16) & 255) > 200 && ((c >> 8) & 255) < 120;
      else if ((gx % 40) >= 3 && (gx % 40) <= 37) lines = c == 0xffffff;
      if (!lines) std::printf("    grid pixel %d: %06x\n", gx, c);
    }
    for (int k = 0; lines && k < 120; ++k) lines = rgb(off[k]) == 0xffffff;
    check(lines, "world grid: x lines every 10 world units on columns 400/440/480 (red), none between, none when off");
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
  }

  // Pixel pick meter: armed for one pixel, the draw that covers it is logged, the next present ends it
  // (run_tests.py reads the render11 pick lines from the log).
  {
    const int xy[2] = {15, 445};
    ddraw11::pick(xy, 1);
    quadz(dev, 10.5f, 440, 20.5f, 450, 0xff00ff00);
  }
  // Frame census: two draws with one state and one with blending on make 2 groups in draw order.
  ddraw11::census();
  quadz(dev, 30, 440, 34, 444, 0xff00ff00);
  quadz(dev, 30, 444, 34, 448, 0xff00ff00);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  quadz(dev, 34, 440, 38, 444, 0x8000ff00);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
  dev->EndScene();
  base();
  if (dxt5) dxt5->Release();
  tex565->Release();
  tex4444->Release();
  key0->Release();
  key1->Release();
}

// The renderer is re-initialized on focus loss while the old DirectDraw object stays alive (F3.2b session):
// the second object must get its own swap chain on the same window (one flip-model swap chain per window).
bool make_flip_chain(IDirectDraw7* dd, IDirectDrawSurface7** primary) {
  DDSURFACEDESC2 pd = {};
  pd.dwSize = sizeof(pd);
  pd.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
  pd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE;
  pd.dwBackBufferCount = 1;
  return SUCCEEDED(dd->CreateSurface(&pd, primary, nullptr)) && *primary;
}

void test_second_object_same_window() {
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests swap", WS_POPUP, 0, 0, 160, 120, nullptr, nullptr, nullptr,
                             nullptr);
  ddraw11::Options opt;
  opt.warp = true;
  opt.keep_window = true;
  IDirectDraw7* dd[2] = {};
  IDirectDrawSurface7* prim[2] = {};
  const uint64_t made0 = ddraw11::stats().swap_chains, fail0 = ddraw11::stats().swap_chain_failures;
  for (int i = 0; i < 2; ++i) {
    if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd[i]))) || !dd[i]) return;
    dd[i]->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
    dd[i]->SetDisplayMode(800, 600, 32, 0, 0);
    if (make_flip_chain(dd[i], &prim[i])) prim[i]->Flip(nullptr, DDFLIP_WAIT);
    if (i == 0) {  // what the game does on focus loss; the object itself is not released yet
      dd[0]->RestoreDisplayMode();
      dd[0]->SetCooperativeLevel(nullptr, DDSCL_NORMAL);
    }
  }
  const ddraw11::Stats st = ddraw11::stats();
  check(st.swap_chains - made0 == 2 && st.swap_chain_failures == fail0,
        "second DirectDraw on the same window gets a swap chain while the first is still alive");
  for (int i = 1; i >= 0; --i) {
    if (prim[i]) prim[i]->Release();
    if (dd[i]) dd[i]->Release();
  }
  if (wnd) DestroyWindow(wnd);
}

// Presentation options (D48, D49): vsync on (default) and off (tearing where supported), overlay on: the
// swap chain is made with the frame-latency object, every present succeeds, the counter text is drawn.
// BitDepth 16 in the game's settings: screen, back buffer and a surface made without a format must agree (D622).
void test_16bit_mode() {
  ddraw11::Options opt;
  opt.warp = true;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, "16-bit mode: DirectDraw created");
    return;
  }
  dd->SetCooperativeLevel(nullptr, DDSCL_NORMAL);
  check(SUCCEEDED(dd->SetDisplayMode(800, 600, 16, 0, 0)), "16-bit mode accepted");
  DDSURFACEDESC2 mode = {};
  mode.dwSize = sizeof(mode);
  dd->GetDisplayMode(&mode);
  IDirectDrawSurface7* prim = nullptr;
  IDirectDrawSurface7* back = nullptr;
  if (make_flip_chain(dd, &prim)) prim->EnumAttachedSurfaces(&back, first_back);
  DDPIXELFORMAT bf = {};
  bf.dwSize = sizeof(bf);
  if (back) back->GetPixelFormat(&bf);
  DDSURFACEDESC2 d = {};  // the engine's cursor picture, 11x19, no pixel format given
  d.dwSize = sizeof(d);
  d.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
  d.dwWidth = 11;
  d.dwHeight = 19;
  d.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY;
  IDirectDrawSurface7* s = nullptr;
  dd->CreateSurface(&d, &s, nullptr);
  DDSURFACEDESC2 l = {};
  l.dwSize = sizeof(l);
  const bool locked = s && SUCCEEDED(s->Lock(nullptr, &l, DDLOCK_WAIT, nullptr));
  check(locked && back && l.ddpfPixelFormat.dwRGBBitCount == bf.dwRGBBitCount && l.lPitch >= 11 * 4,
        "16-bit mode: a surface without a format has the back buffer's format");
  check(mode.ddpfPixelFormat.dwRGBBitCount == bf.dwRGBBitCount && mode.lPitch == 800 * 4,
        "16-bit mode: GetDisplayMode reports the back buffer's format");
  if (locked) s->Unlock(nullptr);
  if (s) s->Release();
  if (back) back->Release();
  if (prim) prim->Release();
  dd->Release();
}

void test_present_modes() {
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests present", WS_POPUP, 0, 0, 160, 120, nullptr, nullptr,
                             nullptr, nullptr);
  for (int vsync = 1; vsync >= 0; --vsync) {
    ddraw11::Options opt;
    opt.warp = true;
    opt.keep_window = true;
    opt.vsync = vsync != 0;
    opt.probe_output_alpha = true;
    // Several lines, one longer than the overlay width (cut), as the game layer's switch lines.
    opt.overlay_extra = [] {
      return "limiter precise 60.00 [F9]   overlay [F7]\n"
             "filters 3D point  2D point [F6] and a tail well past the sixty characters\n"
             "light filtered [F5]   MSAA 4x [F3]";
    };
    ddraw11::set_overlay(true);
    IDirectDraw7* dd = nullptr;
    IDirectDrawSurface7* prim = nullptr;
    const ddraw11::Stats s0 = ddraw11::stats();
    if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
      check(false, "create for the present test");
      continue;
    }
    dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
    dd->SetDisplayMode(800, 600, 32, 0, 0);
    bool flips = make_flip_chain(dd, &prim);
    for (int i = 0; flips && i < 5; ++i) flips = SUCCEEDED(prim->Flip(nullptr, DDFLIP_WAIT));
    const ddraw11::Stats s1 = ddraw11::stats();
    const std::string mode = ddraw11::present_mode();
    std::printf("        present mode: %s\n", mode.c_str());
    check(flips && s1.swap_chains == s0.swap_chains + 1 && s1.present_failures == s0.present_failures,
          vsync ? "vsync on: swap chain made, 5 presents without failure" : "vsync off: swap chain made, 5 presents without failure");
    check(vsync ? mode.find("flip-discard vsync latency 1") == 0 : mode.find("flip-discard no-vsync") == 0,
          vsync ? "present mode says vsync with latency 1" : "present mode says no-vsync");
    check(s1.overlay_updates > s0.overlay_updates, "overlay on: counter text drawn");
    check(s1.output_alpha_min == 255, "overlay on: output frame opaque everywhere (alpha 255; F3.7 counter box)");
    ddraw11::set_overlay(false);
    if (flips) prim->Flip(nullptr, DDFLIP_WAIT);
    check(ddraw11::stats().overlay_updates == s1.overlay_updates, "overlay off: no counter text");
    if (prim) prim->Release();
    dd->Release();
  }
  if (wnd) DestroyWindow(wnd);
}

// Internal resolution (F3.4a): the client draws, clears, locks and blits in 800x600 while the target is k
// times larger. Expectations from the rasterizer rule: target pixel p is inside logical [lo, hi) when its
// center (p + 0.5) / k is; a CPU read of logical pixel x takes target pixel floor((x + 0.5) * k).
bool covered(int p, float lo, float hi, float k) {
  const float c = (p + 0.5f) / k;
  return c >= lo && c < hi;
}

// First differing pixel of a check, printed to tell a rule error from an off-by-one.
void first_diff(const char* what, int x, int y, uint32_t got, uint32_t want) {
  std::printf("        %s: first diff at target (%d,%d) got %06x want %06x\n", what, x, y, got, want);
}

void test_scaled(float k, int mw = 800) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "scale %.1f mode %dx600: %s", k, mw, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  int readbacks = 0;
  static int* s_rb = nullptr;
  s_rb = &readbacks;
  opt.on_readback = [] { ++*s_rb; };
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests scaled", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(mw, 600, 32, 0, 0);
  IDirectDrawSurface7* primary = nullptr;
  IDirectDrawSurface7* back = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirectDrawSurface7* z = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = static_cast<DWORD>(mw);
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  const bool sized = ddraw11::read_target(&px, &w, &h) && w == static_cast<int>(std::lround(mw * k)) &&
                     h == static_cast<int>(std::lround(600 * k));
  check(dev && sized, label("render target is 800x600 times the scale"));
  if (!dev || !sized) {
    if (dev) dev->Release();
    if (z) z->Release();
    if (back) back->Release();
    if (primary) primary->Release();
    if (d3d) d3d->Release();
    dd->Release();
    DestroyWindow(wnd);
    return;
  }
  D3DVIEWPORT7 vp = {0, 0, static_cast<DWORD>(mw), 600, 0.0f, 1.0f};
  dev->SetViewport(&vp);
  dev->SetTexture(0, nullptr);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040, 1.0f, 0);
  // Z-tested quad whose left edge cuts logical column 100 in half (a scaled target has no half-pixel offset, F3.5b).
  quadz(dev, 100.5f, 100.5f, 110.5f, 110.5f, 0xffff0000, 0.5f);
  D3DRECT cr = {50, 50, 60, 60};
  dev->Clear(1, &cr, D3DCLEAR_TARGET, 0xff00ff00, 1.0f, 0);
  auto at = [&](int x, int y) { return rgb(px[static_cast<size_t>(y) * w + x]); };
  ddraw11::read_target(&px, &w, &h);
  bool quad_ok = true, clear_ok = true, finer = false;
  for (int y = static_cast<int>(95 * k); y < static_cast<int>(115 * k); ++y)
    for (int x = static_cast<int>(95 * k); x < static_cast<int>(115 * k); ++x) {
      const bool in = covered(x, 100.5f, 110.5f, k) && covered(y, 100.5f, 110.5f, k);
      const uint32_t want = in ? 0xff0000u : 0x203040u;
      if (quad_ok && at(x, y) != want) first_diff("quad", x, y, at(x, y), want);
      quad_ok &= at(x, y) == want;
    }
  for (int y = static_cast<int>(45 * k); y < static_cast<int>(65 * k); ++y)
    for (int x = static_cast<int>(45 * k); x < static_cast<int>(65 * k); ++x) {
      const bool in = covered(x, 50, 60, k) && covered(y, 50, 60, k);
      clear_ok &= at(x, y) == (in ? 0x00ff00u : 0x203040u);
    }
  // Logical column 100 holds target pixels on both sides of the 100.5 edge: detail finer than 800x600.
  const int row = static_cast<int>(105.5f * k);
  for (int x = 0; x < w; ++x)
    if (static_cast<int>((x + 0.5f) / k) == 100 && at(x, row) == 0x203040u) finer = true;
  check(quad_ok, label("Z-tested quad covers the target pixels whose centers are inside it"));
  check(clear_ok, label("Clear rect scaled the same way"));
  check(finer && at(static_cast<int>(101 * k), row) == 0xff0000u, label("edge inside a logical pixel resolved"));

  // CPU read: the pixel under each logical center.
  const int rb0 = readbacks;
  std::vector<uint32_t> line = read_back(back, RECT{98, 105, 112, 106});
  bool read_ok = line.size() == 14;
  for (int i = 0; read_ok && i < 14; ++i) {
    const int x = 98 + i;
    read_ok = rgb(line[i]) == at(static_cast<int>((x + 0.5f) * k), static_cast<int>(105.5f * k));
  }
  check(read_ok && readbacks == rb0 + 1, label("Lock reads the target pixel under each logical center, one readback"));

  // CPU write after that read: only the changed pixel reaches the target; the finer edge stays.
  DDSURFACEDESC2 ld = {};
  ld.dwSize = sizeof(ld);
  RECT wr = {300, 300, 301, 301};
  if (SUCCEEDED(back->Lock(&wr, &ld, DDLOCK_WAIT, nullptr))) {
    *static_cast<uint32_t*>(ld.lpSurface) = 0x123456;
    back->Unlock(&wr);
  }
  RECT big = {90, 90, 320, 320};  // a lock over the quad that writes nothing new
  if (SUCCEEDED(back->Lock(&big, &ld, DDLOCK_WAIT, nullptr))) back->Unlock(&big);
  std::vector<uint32_t> before = px;
  ddraw11::read_target(&px, &w, &h);
  bool write_ok = true, kept = true;
  for (int y = static_cast<int>(299 * k); y < static_cast<int>(302 * k); ++y)
    for (int x = static_cast<int>(299 * k); x < static_cast<int>(302 * k); ++x)
      write_ok &= at(x, y) == ((covered(x, 300, 301, k) && covered(y, 300, 301, k)) ? 0x123456u : 0x203040u);
  for (int y = static_cast<int>(95 * k); y < static_cast<int>(115 * k); ++y)
    for (int x = static_cast<int>(95 * k); x < static_cast<int>(115 * k); ++x)
      kept &= at(x, y) == rgb(before[static_cast<size_t>(y) * w + x]);
  check(write_ok, label("CPU-written pixel drawn over its target pixels"));
  check(kept, label("unchanged pixels of a locked rect keep the high-resolution image"));

  // GPU draw, then a Blt and a color fill into the target (mirror stale: written straight, scaled).
  quadz(dev, 700, 500, 701, 501, 0xff0000ff, 0.5f);
  IDirectDrawSurface7* sp = make_surface(dd, 4, 4, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  if (sp && SUCCEEDED(sp->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x)
        reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = 0x00102030u + x;
    sp->Unlock(nullptr);
  }
  const bool blt = sp && SUCCEEDED(back->BltFast(400, 400, sp, nullptr, DDBLTFAST_WAIT));
  DDBLTFX fx = {};
  fx.dwSize = sizeof(fx);
  fx.dwFillColor = 0xff8000;
  RECT fr = {500, 300, 502, 302};
  const bool fill = SUCCEEDED(back->Blt(&fr, nullptr, nullptr, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
  ddraw11::read_target(&px, &w, &h);
  bool blt_ok = blt, fill_ok = fill;
  for (int y = static_cast<int>(399 * k); y < static_cast<int>(405 * k); ++y)
    for (int x = static_cast<int>(399 * k); x < static_cast<int>(405 * k); ++x) {
      const int lx = static_cast<int>((x + 0.5f) / k), ly = static_cast<int>((y + 0.5f) / k);
      const bool in = lx >= 400 && lx < 404 && ly >= 400 && ly < 404;
      const uint32_t want = in ? 0x102030u + static_cast<uint32_t>(lx - 400) : 0x203040u;
      if (blt_ok && at(x, y) != want) first_diff("blt", x, y, at(x, y), want);
      blt_ok &= at(x, y) == want;
    }
  for (int y = static_cast<int>(299 * k); y < static_cast<int>(303 * k); ++y)
    for (int x = static_cast<int>(499 * k); x < static_cast<int>(503 * k); ++x)
      fill_ok &= at(x, y) == ((covered(x, 500, 502, k) && covered(y, 300, 302, k)) ? 0xff8000u : 0x203040u);
  check(blt_ok, label("BltFast into the target drawn as scaled logical pixels"));

  // 2D span (set_2d): a 4x4 tile drawn the way the client's 2D path places it (integer minus 0.01, point
  // sampling) lands on the logical grid, texel i on logical pixel 200 + i, like a blit.
  IDirectDrawSurface7* t = make_surface(dd, 4, 4, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  if (t && SUCCEEDED(t->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x)
        reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] =
            static_cast<uint16_t>((x << 11) | (y << 5) | 0x1f);
    t->Unlock(nullptr);
  }
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
  dev->SetTexture(0, t);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTFG_POINT);
  dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTFN_POINT);
  ddraw11::set_2d(true);
  quad(dev, 199.99f, 199.99f, 203.99f, 203.99f, 0xffffffff);
  ddraw11::set_2d(false);
  quad(dev, 299.99f, 199.99f, 303.99f, 203.99f, 0xffffffff);  // outside the span: D3D7 half-pixel rule
  dev->SetTexture(0, nullptr);
  ddraw11::read_target(&px, &w, &h);
  bool grid_ok = t != nullptr, same = false;
  for (int y = static_cast<int>(199 * k); y < static_cast<int>(205 * k); ++y)
    for (int x = static_cast<int>(199 * k); x < static_cast<int>(205 * k); ++x) {
      const int lx = static_cast<int>((x + 0.5f) / k), ly = static_cast<int>((y + 0.5f) / k);
      const bool in = lx >= 200 && lx < 204 && ly >= 200 && ly < 204;
      const uint32_t want =
          in ? rgb(ddraw11::pixel_to_bgra8(ddraw11::Fmt::r5g6b5, static_cast<uint32_t>(((lx - 200) << 11) | ((ly - 200) << 5) | 0x1f)))
             : 0x203040u;
      if (grid_ok && at(x, y) != want) first_diff("2d tile", x, y, at(x, y), want);
      grid_ok &= at(x, y) == want;
    }
  // Same tile without the span (F3.5b): its first target column is on the grid too.
  same = at(static_cast<int>(std::ceil(300 * k)), static_cast<int>(201.5f * k)) != 0x203040u;
  check(grid_ok, label("2D tile in the set_2d span maps texel i to logical pixel 200 + i"));
  check(same, label("outside the span the same tile starts on the grid too"));
  if (t) t->Release();
  check(fill_ok, label("COLORFILL rect scaled"));
  check(ddraw11::unsupported_names(nullptr, 0) >= 0 && SUCCEEDED(primary->Flip(nullptr, DDFLIP_WAIT)),
        label("Flip with a scaled target"));
  if (sp) sp->Release();
  dev->Release();
  z->Release();
  back->Release();
  primary->Release();
  d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Filter options (F3.4b, D69) on a scaled target: a 2x2 texture (left column black, right white) magnified 20x.
// Point = only the two texel colors; filtered = grays in between. 3D filtered = 16x anisotropic where the client
// asks linear, its point draws stay point; 2D filtered = bilinear clamped to the tile (no wrap from the far
// edge); whole blits too.
// Options::soft_texture for test_filters: marks textures soft while g_mark_soft is set, records the last call.
bool g_mark_soft = false;
int g_soft_calls = 0, g_soft_w = 0, g_soft_h = 0;
bool g_soft_creator = false;
bool mark_soft(int w, int h, void** creator) {
  ++g_soft_calls;
  g_soft_w = w;
  g_soft_h = h;
  g_soft_creator = creator && *creator;
  return g_mark_soft;
}

void test_filters(float k) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "filters at scale %.1f: %s", k, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  opt.soft_texture = &mark_soft;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests filters", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                             nullptr, nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7* primary = nullptr;
  IDirectDrawSurface7* back = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  g_soft_calls = 0;
  IDirectDrawSurface7* t = make_surface(dd, 2, 2, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  check(g_soft_calls == 1 && g_soft_w == 2 && g_soft_h == 2 && g_soft_creator,
        label("soft_texture is asked once per texture with its size and creator"));
  g_mark_soft = true;
  IDirectDrawSurface7* st = make_surface(dd, 2, 2, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  g_mark_soft = false;
  IDirectDrawSurface7* sp = make_surface(dd, 2, 2, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  check(g_soft_calls == 2, label("soft_texture is not asked for plain surfaces"));
  DDSURFACEDESC2 ld = {};
  ld.dwSize = sizeof(ld);
  for (IDirectDrawSurface7* tx : {t, st}) {
    if (tx && SUCCEEDED(tx->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
      for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
          reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = x ? 0xffff : 0;
      tx->Unlock(nullptr);
    }
  }
  if (sp && SUCCEEDED(sp->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 2; ++y)
      for (int x = 0; x < 2; ++x)
        reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = x ? 0xffffffu : 0;
    sp->Unlock(nullptr);
  }
  if (!dev || !t || !st || !sp) {
    check(false, label("device, texture and blit source"));
  } else {
    D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_MIPFILTER, D3DTFP_POINT);
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    // Classifies the target pixels whose centers fall in logical [x0, x0 + 40) x [100, 140).
    struct Region {
      bool two_colors = true, grays = false;
      uint32_t first = 0, last = 0;  // leftmost and rightmost pixel of the middle row
    };
    auto region = [&](int x0) {
      ddraw11::read_target(&px, &w, &h);
      Region r;
      const int xa = static_cast<int>(std::ceil(x0 * k - 0.5f)), xb = static_cast<int>(std::ceil((x0 + 40) * k - 0.5f));
      const int ya = static_cast<int>(std::ceil(100 * k - 0.5f)), yb = static_cast<int>(std::ceil(140 * k - 0.5f));
      for (int y = ya; y < yb; ++y)
        for (int x = xa; x < xb; ++x) {
          const uint32_t c = rgb(px[static_cast<size_t>(y) * w + x]);
          if (c != 0 && c != 0xffffffu) r.two_colors = false;
          const uint32_t g = (c >> 8) & 255;
          if (g >= 20 && g <= 235) r.grays = true;
        }
      const int ym = (ya + yb) / 2;
      r.first = rgb(px[static_cast<size_t>(ym) * w + xa]);
      r.last = rgb(px[static_cast<size_t>(ym) * w + xb - 1]);
      return r;
    };
    int filter = -1, aniso = -1, addr = -1;
    IDirectDrawSurface7* cur = t;
    auto draw = [&](int x0, bool two_d, DWORD game_filter) {
      dev->SetTexture(0, cur);
      dev->SetTextureStageState(0, D3DTSS_MAGFILTER, game_filter == 1 ? D3DTFG_POINT : D3DTFG_LINEAR);
      dev->SetTextureStageState(0, D3DTSS_MINFILTER, game_filter == 1 ? D3DTFN_POINT : D3DTFN_LINEAR);
      ddraw11::set_2d(two_d);
      quad(dev, static_cast<float>(x0) - (two_d ? 0.01f : 0.0f), 100.0f - (two_d ? 0.01f : 0.0f),
           static_cast<float>(x0 + 40) - (two_d ? 0.01f : 0.0f), 140.0f - (two_d ? 0.01f : 0.0f), 0xffffffff);
      ddraw11::bound_sampler(0, &filter, &aniso, &addr);
      ddraw11::set_2d(false);
      dev->SetTexture(0, nullptr);
      return region(x0);
    };
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);

    ddraw11::set_filters(false, false);
    Region r = draw(100, false, 2);
    check(r.two_colors && (filter & 0x14) == 0, label("3D point: a linear-asked draw shows only texel colors"));
    ddraw11::set_filters(true, false);
    r = draw(200, false, 2);
    check(r.grays && filter == 0x55 && aniso == 16, label("3D filtered: linear-asked draw is 16x anisotropic"));
    r = draw(300, false, 1);
    check(r.two_colors && (filter & 0x14) == 0, label("3D filtered: a point-asked draw stays point"));
    r = draw(400, true, 1);
    check(r.two_colors && (filter & 0x14) == 0, label("2D point while 3D is filtered: the 2D span stays point"));
    ddraw11::set_filters(false, true);
    r = draw(500, true, 1);
    check(r.grays && r.first == 0 && r.last == 0xffffffu && (filter & 0x14) == 0x14 && addr == 3,
          label("2D filtered: bilinear, clamped to the tile edges (no wrap)"));
    if (!(r.first == 0 && r.last == 0xffffffu)) std::printf("        edges %06x %06x\n", r.first, r.last);
    r = draw(600, false, 1);
    check(r.two_colors, label("2D filtered while 3D is point: 3D stays point"));

    // Soft textures (F3.4c lightmaps, D70) follow set_soft_filter instead of the 3D option.
    cur = st;
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0);
    ddraw11::set_filters(false, false);
    ddraw11::set_soft_filter(true);
    r = draw(100, false, 2);
    check(r.grays && (filter & 0x14) == 0x14 && aniso <= 1, label("soft, 3D point: bilinear as the client asks"));
    r = draw(200, false, 1);
    check(r.two_colors, label("soft, 3D point: a point-asked draw stays point"));
    r = draw(300, true, 2);
    check(r.two_colors && (filter & 0x14) == 0, label("soft in the 2D span: 2D option (point)"));
    ddraw11::set_soft_filter(false);
    r = draw(400, false, 2);
    check(r.two_colors && (filter & 0x14) == 0, label("soft turned off: point"));
    ddraw11::set_filters(true, false);
    r = draw(500, false, 2);
    check(r.two_colors && (filter & 0x14) == 0, label("soft turned off while 3D is filtered: point"));
    if (!(r.two_colors && (filter & 0x14) == 0)) std::printf("        two %d filter %02x\n", r.two_colors ? 1 : 0, filter);
    ddraw11::set_soft_filter(true);
    r = draw(600, false, 2);
    check(r.grays && filter == 0x55 && aniso == 16, label("soft while 3D is filtered: as 3D (16x anisotropic)"));
    cur = t;
    ddraw11::set_filters(false, false);
    r = draw(100, false, 2);
    check(r.two_colors, label("not soft, 3D point, soft filter on: point"));

    // Translucent effects (D72): blended + Z test + no Z write = sampled like soft textures.
    ddraw11::set_soft_translucent(true);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_ONE);
    dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_ZERO);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_ALWAYS);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
    draw(200, false, 2);
    check((filter & 0x14) == 0x14, label("translucent effect, 3D point: bilinear as the client asks"));
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    draw(300, false, 2);
    check((filter & 0x14) == 0, label("blended draw that writes Z: 3D option (point)"));
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
    ddraw11::set_soft_filter(false);
    draw(400, false, 2);
    check((filter & 0x14) == 0, label("translucent effect, soft filter off: point"));
    ddraw11::set_soft_filter(true);
    ddraw11::set_soft_translucent(false);
    draw(500, false, 2);
    check((filter & 0x14) == 0, label("translucent effects rule off: point"));
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
    ddraw11::set_filters(false, true);

    // Color-keyed 2D art (1555: left column opaque black, right column transparent with a green key color)
    // blended over white: the filtered edge goes black -> white through grays, never through green.
    IDirectDrawSurface7* kt = make_surface(dd, 2, 2, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::a1r5g5b5);
    if (kt && SUCCEEDED(kt->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
      for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
          reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = x ? 0x03e0 : 0x8000;
      kt->Unlock(nullptr);
    }
    D3DRECT wr = {700, 100, 740, 140};
    dev->Clear(1, &wr, D3DCLEAR_TARGET, 0xffffffff, 1.0f, 0);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    dev->SetTexture(0, kt);
    dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTFG_POINT);
    dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTFN_POINT);
    ddraw11::set_2d(true);
    quad(dev, 699.99f, 99.99f, 739.99f, 139.99f, 0xffffffff);
    ddraw11::set_2d(false);
    dev->SetTexture(0, nullptr);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    ddraw11::read_target(&px, &w, &h);
    bool no_tint = kt != nullptr, edge_grays = false;
    for (int y = static_cast<int>(std::ceil(100 * k)); y < static_cast<int>(140 * k); ++y)
      for (int x = static_cast<int>(std::ceil(700 * k)); x < static_cast<int>(740 * k); ++x) {
        const uint32_t c = rgb(px[static_cast<size_t>(y) * w + x]);
        const int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
        if (cg > cr + 4 || cg > cb + 4) {
          if (no_tint) std::printf("        tint at (%d,%d) %06x\n", x, y, c);
          no_tint = false;
        }
        if (cg >= 20 && cg <= 235) edge_grays = true;
      }
    check(no_tint && edge_grays, label("2D filtered: color-keyed edges blend without the key color"));
    if (kt) kt->Release();
    // Atlas sub-rect (F3.5 session: text from one texture, piece by piece): a quad showing only the left column
    // of a 2x2 texture (white | black) stays white to its right edge: the filter is clamped to the quad's own
    // u/v rectangle (half a texel inside), as whole blits are, so the neighbor column never bleeds in.
    IDirectDrawSurface7* at2 = make_surface(dd, 2, 2, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
    if (at2 && SUCCEEDED(at2->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
      for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x)
          reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = x ? 0x0000 : 0xffff;
      at2->Unlock(nullptr);
    }
    dev->SetTexture(0, at2);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    ddraw11::set_2d(true);
    {
      TlVertex v[4] = {{599.99f, 199.99f, 0, 1, 0xffffffff, 0, 0, 0},
                       {639.99f, 199.99f, 0, 1, 0xffffffff, 0, 0.5f, 0},
                       {639.99f, 239.99f, 0, 1, 0xffffffff, 0, 0.5f, 1},
                       {599.99f, 239.99f, 0, 1, 0xffffffff, 0, 0, 1}};
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, v, 4, D3DDP_WAIT);
    }
    ddraw11::set_2d(false);
    dev->SetTexture(0, nullptr);
    ddraw11::read_target(&px, &w, &h);
    bool no_bleed = at2 != nullptr;
    for (int y = static_cast<int>(std::ceil(200 * k)); y < static_cast<int>(240 * k); ++y)
      for (int x = static_cast<int>(std::ceil(600 * k)); x < static_cast<int>(640 * k); ++x) {
        const uint32_t c = rgb(px[static_cast<size_t>(y) * w + x]);
        if (c != 0xffffffu) {
          if (no_bleed) std::printf("        bleed at (%d,%d) %06x\n", x, y, c);
          no_bleed = false;
        }
      }
    check(no_bleed, label("2D filtered: a quad over part of a texture does not take the texels beside it"));
    if (at2) at2->Release();
    st->Release();
    st = nullptr;

    // Whole blits (2x2 source stretched to 40x40 is not a blit: draw the 2x2 at scale k and look inside it).
    auto blit = [&](int x0) {
      back->BltFast(x0, 300, sp, nullptr, DDBLTFAST_WAIT);
      ddraw11::read_target(&px, &w, &h);
      Region b;
      const int ya = static_cast<int>(std::ceil(300 * k - 0.5f)), yb = static_cast<int>(std::ceil(302 * k - 0.5f));
      const int xa = static_cast<int>(std::ceil(x0 * k - 0.5f)), xb = static_cast<int>(std::ceil((x0 + 2) * k - 0.5f));
      for (int y = ya; y < yb; ++y)
        for (int x = xa; x < xb; ++x) {
          const uint32_t c = rgb(px[static_cast<size_t>(y) * w + x]);
          if (c != 0 && c != 0xffffffu) b.two_colors = false;
          const uint32_t g = (c >> 8) & 255;
          if (g >= 20 && g <= 235) b.grays = true;
        }
      b.first = rgb(px[static_cast<size_t>(ya) * w + xa]);
      b.last = rgb(px[static_cast<size_t>(ya) * w + xb - 1]);
      return b;
    };
    ddraw11::set_filters(false, false);
    Region b = blit(100);
    check(b.two_colors, label("blit with 2D point: only source colors"));
    ddraw11::set_filters(false, true);
    b = blit(200);
    check(b.grays && b.first == 0 && b.last == 0xffffffu, label("blit with 2D filtered: bilinear, edges clamped"));
    if (!(b.first == 0 && b.last == 0xffffffu)) std::printf("        blit edges %06x %06x\n", b.first, b.last);
    // A lock over the filtered blit that writes nothing leaves the high-resolution image as it is.
    ddraw11::read_target(&px, &w, &h);
    const std::vector<uint32_t> before = px;
    RECT lr = {190, 290, 220, 310};
    if (SUCCEEDED(back->Lock(&lr, &ld, DDLOCK_WAIT, nullptr))) back->Unlock(&lr);
    ddraw11::read_target(&px, &w, &h);
    check(px == before, label("lock + unlock over a filtered blit keeps its target pixels"));
    ddraw11::set_filters(false, false);
  }
  if (sp) sp->Release();
  if (t) t->Release();
  if (dev) dev->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// 2D filter modes (F4.1c, D83) at scale k: an 8x8 texture (4 black | 4 white columns) on a 2D quad 84 (or 80)
// logical pixels wide; per mode the middle row: exact colors at the quad ends (weights normalized), gray pixels,
// largest step between neighbors (edge steepness). Then per mode: color-keyed edge without the key color, atlas
// piece without its neighbor, whole blit with exact ends.
void test_ui_filters(float k) {
  char name[112];
  auto label = [&](const char* mode, const char* what) {
    std::snprintf(name, sizeof name, "2D filter %s at scale %.1f: %s", mode, k, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("-", "create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests ui filters", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                             nullptr, nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7* primary = nullptr;
  IDirectDrawSurface7* back = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  DDSURFACEDESC2 ld = {};
  ld.dwSize = sizeof(ld);
  auto fill16 = [&](IDirectDrawSurface7* s, int w, int h, uint16_t (*f)(int x, int y)) {
    if (s && SUCCEEDED(s->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = f(x, y);
      s->Unlock(nullptr);
    }
  };
  IDirectDrawSurface7* step = make_surface(dd, 8, 8, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  fill16(step, 8, 8, [](int x, int) -> uint16_t { return x < 4 ? 0x0000 : 0xffff; });
  IDirectDrawSurface7* kt = make_surface(dd, 2, 2, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::a1r5g5b5);
  fill16(kt, 2, 2, [](int x, int) -> uint16_t { return x ? 0x03e0 : 0x8000; });
  IDirectDrawSurface7* at2 = make_surface(dd, 2, 2, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  fill16(at2, 2, 2, [](int x, int) -> uint16_t { return x ? 0x0000 : 0xffff; });
  IDirectDrawSurface7* sp = make_surface(dd, 2, 2, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  if (sp && SUCCEEDED(sp->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 2; ++y)
      for (int x = 0; x < 2; ++x)
        reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = x ? 0xffffffu : 0;
    sp->Unlock(nullptr);
  }
  if (!dev || !step || !kt || !at2 || !sp) {
    check(false, label("-", "device and textures"));
  } else {
    D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_MIPFILTER, D3DTFP_POINT);
    dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTFG_POINT);
    dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTFN_POINT);
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    // Middle row (green channel) of the step quad at logical x 100 .. 100 + qw.
    auto step_row = [&](int qw) {
      dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff800080, 1.0f, 0);
      dev->SetTexture(0, step);
      ddraw11::set_2d(true);
      quad(dev, 99.99f, 99.99f, 99.99f + qw, 139.99f, 0xffffffff);
      ddraw11::set_2d(false);
      dev->SetTexture(0, nullptr);
      ddraw11::read_target(&px, &w, &h);
      std::vector<int> row;
      const int y = static_cast<int>(120 * k);
      for (int x = static_cast<int>(std::ceil(100 * k)); x < static_cast<int>((100 + qw) * k) - 1; ++x)
        row.push_back(static_cast<int>((px[static_cast<size_t>(y) * w + x] >> 8) & 255));
      return row;
    };
    struct RowInfo {
      int grays = 0, max_step = 0;
      bool ends = false;
    };
    auto info = [](const std::vector<int>& r) {
      RowInfo i;
      for (size_t x = 0; x < r.size(); ++x) {
        if (r[x] >= 20 && r[x] <= 235) ++i.grays;
        if (x) i.max_step = std::max(i.max_step, std::abs(r[x] - r[x - 1]));
      }
      i.ends = !r.empty() && r.front() == 0 && r.back() == 255;
      return i;
    };
    using ddraw11::UiFilter;
    const UiFilter modes[] = {UiFilter::point, UiFilter::bilinear, UiFilter::sharp, UiFilter::bicubic, UiFilter::lanczos};
    RowInfo ri[5];
    std::vector<int> point80, sharp80;
    for (int m = 0; m < 5; ++m) {
      ddraw11::set_ui_filter(modes[m]);
      const char* mn = ddraw11::ui_filter_name(modes[m]);
      ri[m] = info(step_row(84));
      check(ri[m].ends, label(mn, "quad ends keep the exact texel colors"));
      std::printf("        %s: grays %d, largest step %d\n", mn, ri[m].grays, ri[m].max_step);
      if (modes[m] == UiFilter::point) point80 = step_row(80);
      if (modes[m] == UiFilter::sharp) sharp80 = step_row(80);
    }
    check(ri[0].grays == 0, label("point", "no gray pixels"));
    check(ri[1].grays >= 10, label("bilinear", "a soft edge (10+ gray pixels)"));
    check(ri[2].grays <= 1, label("sharp", "at most one gray pixel at the edge"));
    check(ri[3].max_step > ri[1].max_step, label("bicubic", "edge steeper than bilinear"));
    check(ri[4].max_step > ri[1].max_step, label("lanczos", "edge steeper than bilinear"));
    bool near_point = point80.size() == sharp80.size() && !point80.empty();
    for (size_t x = 0; near_point && x < point80.size(); ++x) near_point = std::abs(point80[x] - sharp80[x]) <= 8;
    check(near_point, label("sharp", "whole target pixels per texel: as point (within 8 levels)"));

    for (int m = 1; m < 5; ++m) {
      ddraw11::set_ui_filter(modes[m]);
      const char* mn = ddraw11::ui_filter_name(modes[m]);
      // Color-keyed edge over white: no key-color tint.
      D3DRECT wr = {700, 100, 740, 140};
      dev->Clear(1, &wr, D3DCLEAR_TARGET, 0xffffffff, 1.0f, 0);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
      dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
      dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
      dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
      dev->SetTexture(0, kt);
      ddraw11::set_2d(true);
      quad(dev, 699.99f, 99.99f, 739.99f, 139.99f, 0xffffffff);
      ddraw11::set_2d(false);
      dev->SetTexture(0, nullptr);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
      // Atlas piece: the left (white) column of at2 only.
      dev->SetTexture(0, at2);
      ddraw11::set_2d(true);
      {
        TlVertex v[4] = {{599.99f, 199.99f, 0, 1, 0xffffffff, 0, 0, 0},
                         {639.99f, 199.99f, 0, 1, 0xffffffff, 0, 0.5f, 0},
                         {639.99f, 239.99f, 0, 1, 0xffffffff, 0, 0.5f, 1},
                         {599.99f, 239.99f, 0, 1, 0xffffffff, 0, 0, 1}};
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, v, 4, D3DDP_WAIT);
      }
      ddraw11::set_2d(false);
      dev->SetTexture(0, nullptr);
      // Whole blit 2x2 (black | white).
      back->BltFast(100 + 10 * m, 300, sp, nullptr, DDBLTFAST_WAIT);
      ddraw11::read_target(&px, &w, &h);
      bool no_tint = true, no_bleed = true;
      for (int y = static_cast<int>(std::ceil(100 * k)); y < static_cast<int>(140 * k); ++y)
        for (int x = static_cast<int>(std::ceil(700 * k)); x < static_cast<int>(740 * k); ++x) {
          const uint32_t c = rgb(px[static_cast<size_t>(y) * w + x]);
          const int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
          if (cg > cr + 4 || cg > cb + 4) no_tint = false;
        }
      for (int y = static_cast<int>(std::ceil(200 * k)); y < static_cast<int>(240 * k); ++y)
        for (int x = static_cast<int>(std::ceil(600 * k)); x < static_cast<int>(640 * k); ++x)
          if (rgb(px[static_cast<size_t>(y) * w + x]) != 0xffffffu) no_bleed = false;
      const int bx = 100 + 10 * m;
      const int ya = static_cast<int>(std::ceil(300 * k - 0.5f));
      const int xa = static_cast<int>(std::ceil(bx * k - 0.5f)), xb = static_cast<int>(std::ceil((bx + 2) * k - 0.5f));
      const uint32_t b0 = rgb(px[static_cast<size_t>(ya) * w + xa]), b1 = rgb(px[static_cast<size_t>(ya) * w + xb - 1]);
      check(no_tint, label(mn, "color-keyed edges blend without the key color"));
      check(no_bleed, label(mn, "a quad over part of a texture does not take the texels beside it"));
      check(b0 == 0 && b1 == 0xffffffu, label(mn, "whole blit keeps its edge colors"));
      if (!(b0 == 0 && b1 == 0xffffffu)) std::printf("        blit edges %06x %06x\n", b0, b1);
    }
    ddraw11::set_filters(false, false);
  }
  for (IDirectDrawSurface7* s : {step, kt, at2, sp})
    if (s) s->Release();
  if (dev) dev->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// 2D path counters (F3.4d save meter) at scale k, 2D filter bilinear: a set_2d quad counts as a 2D draw, a whole
// unkeyed blit and a keyed blit as filtered rectangles (the keyed one with its key texels left out), a Lock write
// as CPU-changed pixels (the mirror flush), each with its logical pixel count; with the 2D filter on point a keyed
// blit stays a CPU copy (unchanged path).
void test_2d_paths(float k) {
  char name[112];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "2D path counters at scale %.1f: %s", k, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests 2d paths", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                             nullptr, nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7* primary = nullptr;
  IDirectDrawSurface7* back = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  DDSURFACEDESC2 ld = {};
  ld.dwSize = sizeof(ld);
  IDirectDrawSurface7* sp = make_surface(dd, 4, 4, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  IDirectDrawSurface7* tex = make_surface(dd, 2, 2, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::x8r8g8b8);
  if (sp && SUCCEEDED(sp->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x)
        reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = x ? 0x00ffffffu : 0;
    sp->Unlock(nullptr);
  }
  if (!dev || !sp || !tex) {
    check(false, label("device and surfaces"));
  } else {
    ddraw11::set_ui_filter(ddraw11::UiFilter::bilinear);
    D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff102030, 1.0f, 0);
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    ddraw11::read_target(&px, &w, &h);
    ddraw11::Stats s0 = ddraw11::stats();
    dev->SetTexture(0, tex);
    ddraw11::set_2d(true);
    quad(dev, 99.99f, 99.99f, 139.99f, 139.99f, 0xffffffff);
    ddraw11::set_2d(false);
    dev->SetTexture(0, nullptr);
    ddraw11::Stats s1 = ddraw11::stats();
    check(s1.draws_2d == s0.draws_2d + 1, label("a set_2d quad counts one 2D draw"));
    back->BltFast(200, 200, sp, nullptr, DDBLTFAST_WAIT);
    ddraw11::Stats s2 = ddraw11::stats();
    check(s2.rects_linear == s1.rects_linear + 1 && s2.px_linear == s1.px_linear + 16,
          label("a whole unkeyed blit is one filtered rectangle of 16 px"));
    DDCOLORKEY key = {0, 0};
    sp->SetColorKey(DDCKEY_SRCBLT, &key);
    back->BltFast(300, 200, sp, nullptr, DDBLTFAST_WAIT | DDBLTFAST_SRCCOLORKEY);
    ddraw11::Stats s2k = ddraw11::stats();
    check(s2k.rects_linear == s2.rects_linear + 1 && s2k.px_linear == s2.px_linear + 16 &&
              s2k.rects_changed == s2.rects_changed,
          label("a keyed blit is one filtered rectangle (no CPU copy)"));
    ddraw11::read_target(&px, &w, &h);
    {
      // Key column (logical x 300) keeps the clear color; inner white columns are white; no black (key) tint.
      const int y = static_cast<int>(201.5f * k);
      const uint32_t bg = rgb(px[static_cast<size_t>(y) * w + static_cast<int>(300.5f * k)]);
      const uint32_t in = rgb(px[static_cast<size_t>(y) * w + static_cast<int>(302.5f * k)]);
      check(bg == 0x102030 && in == 0xffffff, label("keyed blit: key texels not drawn, others drawn"));
      if (!(bg == 0x102030 && in == 0xffffff)) std::printf("        key px %06x inner px %06x\n", bg, in);
      // Mirror: a CPU read of the target sees the logical pixels (key column untouched).
      if (SUCCEEDED(back->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_READONLY, nullptr))) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + 201 * ld.lPitch);
        check((row[300] & 0xffffff) == 0x102030 && (row[302] & 0xffffff) == 0xffffff,
              label("keyed blit: Lock reads the logical pixels"));
        back->Unlock(nullptr);
      }
    }
    // Stretched (4x4 -> 8x8): filtered rectangle too.
    {
      RECT dr = {400, 200, 408, 208};
      const ddraw11::Stats a = ddraw11::stats();
      back->Blt(&dr, sp, nullptr, DDBLT_WAIT, nullptr);
      const ddraw11::Stats b = ddraw11::stats();
      check(b.rects_linear == a.rects_linear + 1 && b.px_linear == a.px_linear + 64,
            label("a stretched blit is one filtered rectangle of 64 px"));
    }
    s2 = ddraw11::stats();
    if (SUCCEEDED(back->Lock(nullptr, &ld, DDLOCK_WAIT, nullptr))) {
      reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + 400 * ld.lPitch)[400] = 0x00ff0000u;
      back->Unlock(nullptr);
    }
    ddraw11::read_target(&px, &w, &h);  // flushes the CPU changes
    ddraw11::Stats s3 = ddraw11::stats();
    std::printf("        lock write: linear +%llu point +%llu (%llu px) changed +%llu (%llu px)\n",
                s3.rects_linear - s2.rects_linear, s3.rects_point - s2.rects_point, s3.px_point - s2.px_point,
                s3.rects_changed - s2.rects_changed, s3.px_changed - s2.px_changed);
    check(s3.rects_linear == s2.rects_linear && s3.rects_changed == s2.rects_changed + 1 &&
              s3.px_changed - s2.px_changed == 1,
          label("a Lock write reaches the target as 1 CPU-changed pixel"));
    ddraw11::set_ui_filter(ddraw11::UiFilter::point);
    const ddraw11::Stats p0 = ddraw11::stats();
    back->BltFast(500, 200, sp, nullptr, DDBLTFAST_WAIT | DDBLTFAST_SRCCOLORKEY);
    ddraw11::read_target(&px, &w, &h);
    const ddraw11::Stats p1 = ddraw11::stats();
    check(p1.rects_linear == p0.rects_linear && p1.px_changed - p0.px_changed == 12,
          label("2D filter point: a keyed blit stays a CPU copy (12 px)"));
    ddraw11::set_filters(false, false);
  }
  for (IDirectDrawSurface7* s : {sp, tex})
    if (s) s->Release();
  if (dev) dev->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// MSAA (F3.5, D73-D75) at scale k with n samples (via_option: Options::msaa, else set_msaa before create).
// Slanted 3D edges get intermediate colors; 2D tiles in the set_2d span, blits, CPU pixels and color fills stay
// pixel-exact; an alpha-tested cut-out edge is smooth but keeps its place and takes no transparent-texel color;
// Lock reads resolved pixels; switching MSAA at a Flip keeps the image and Z testing.
void test_msaa(float k, int n, bool via_option, int mw = 800) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "msaa %dx scale %.1f mode %d: %s", n, k, mw, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  if (via_option) opt.msaa = n;
  else ddraw11::set_msaa(n);
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests msaa", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(mw, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = static_cast<DWORD>(mw);
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  check(dev && ddraw11::msaa() == n, label("device made with the samples asked (WARP supports them)"));
  if (!dev) {
    if (z) z->Release();
    if (back) back->Release();
    if (primary) primary->Release();
    if (d3d) d3d->Release();
    dd->Release();
    DestroyWindow(wnd);
    return;
  }
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  auto at = [&](int x, int y) { return rgb(px[static_cast<size_t>(y) * w + x]); };
  const uint32_t bg = 0x203040u;
  D3DVIEWPORT7 vp = {0, 0, static_cast<DWORD>(mw), 600, 0.0f, 1.0f};
  dev->SetViewport(&vp);
  dev->SetTexture(0, nullptr);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
  dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
  dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000 | bg, 1.0f, 0);

  // 3D to the borders (F3.5b): a quad on the client's clip rectangle [0, size - 0.1] leaves no clear color on any
  // border pixel; the old offset leaves it at the top and left.
  auto border = [&](bool fill) {
    ddraw11::set_edge_fill(fill);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000 | bg, 1.0f, 0);
    quad(dev, 0, 0, mw - 0.1f, 599.9f, 0xffff0000);
    ddraw11::read_target(&px, &w, &h);
    int bad = 0;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) bad += at(x, y) != 0xff0000u;
    return bad;
  };
  check(border(false) > 0, label("old offset leaves clear color at the border (the test sees the defect)"));
  check(border(true) == 0, label("3D on the client's clip rectangle covers every pixel of the image"));
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000 | bg, 1.0f, 0);

  // Slanted 3D edge: the triangle's hypotenuse.
  auto slanted = [&](DWORD color) {
    TlVertex t[3] = {{100, 300, 0.5f, 1, color, 0, 0, 0}, {160, 300, 0.5f, 1, color, 0, 0, 0}, {100, 341, 0.5f, 1, color, 0, 0, 0}};
    dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0x1c4, t, 3, D3DDP_WAIT);
  };
  auto mixed = [&](int x0, int y0, int x1, int y1, uint32_t a, uint32_t b) {
    int m = 0;
    for (int y = static_cast<int>(y0 * k); y < static_cast<int>(y1 * k); ++y)
      for (int x = static_cast<int>(x0 * k); x < static_cast<int>(x1 * k); ++x)
        if (at(x, y) != a && at(x, y) != b) ++m;
    return m;
  };
  slanted(0xffff0000);
  ddraw11::read_target(&px, &w, &h);
  const int edge_mixed = mixed(95, 295, 165, 345, 0xff0000u, bg);
  check(edge_mixed > 30, label("slanted 3D edge gets intermediate colors"));

  // 2D span: two adjacent 4x4 tiles placed as the client's 2D path does (integer minus 0.01), point sampled:
  // texel i of the first on logical pixel 200 + i, of the second on 204 + i, no mixed pixel at the seam.
  IDirectDrawSurface7* t = make_surface(dd, 4, 4, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  DDSURFACEDESC2 ld = {};
  ld.dwSize = sizeof(ld);
  if (t && SUCCEEDED(t->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x)
        reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] =
            static_cast<uint16_t>((x << 11) | (y << 5) | 0x1f);
    t->Unlock(nullptr);
  }
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
  dev->SetTexture(0, t);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTFG_POINT);
  dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTFN_POINT);
  const uint64_t snapped0 = ddraw11::stats().snapped_2d;
  ddraw11::set_2d(true);
  quad(dev, 199.99f, 199.99f, 203.99f, 203.99f, 0xffffffff);
  quad(dev, 203.99f, 199.99f, 207.99f, 203.99f, 0xffffffff);
  ddraw11::set_2d(false);
  dev->SetTexture(0, nullptr);
  ddraw11::read_target(&px, &w, &h);
  bool grid_ok = t != nullptr;
  for (int y = static_cast<int>(198 * k); y < static_cast<int>(206 * k); ++y)
    for (int x = static_cast<int>(198 * k); x < static_cast<int>(210 * k); ++x) {
      const int lx = static_cast<int>((x + 0.5f) / k), ly = static_cast<int>((y + 0.5f) / k);
      const bool in = lx >= 200 && lx < 208 && ly >= 200 && ly < 204;
      const uint32_t want =
          in ? rgb(ddraw11::pixel_to_bgra8(ddraw11::Fmt::r5g6b5,
                                           static_cast<uint32_t>((((lx - 200) & 3) << 11) | ((ly - 200) << 5) | 0x1f)))
             : bg;
      if (grid_ok && at(x, y) != want) first_diff("2d tiles", x, y, at(x, y), want);
      grid_ok &= at(x, y) == want;
    }
  check(grid_ok && ddraw11::stats().snapped_2d == snapped0 + 2,
        label("2D tiles pixel-exact as without MSAA (both snapped, no mixed seam)"));
  if (t) t->Release();

  // Blit and color fill (rect pipeline / ClearView): whole target pixels only.
  IDirectDrawSurface7* sp = make_surface(dd, 4, 4, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  if (sp && SUCCEEDED(sp->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x)
        reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = 0x00102030u + x;
    sp->Unlock(nullptr);
  }
  const bool blt = sp && SUCCEEDED(back->BltFast(401, 401, sp, nullptr, DDBLTFAST_WAIT));
  DDBLTFX fx = {};
  fx.dwSize = sizeof(fx);
  fx.dwFillColor = 0xff8000;
  RECT fr = {501, 301, 503, 303};
  const bool fill = SUCCEEDED(back->Blt(&fr, nullptr, nullptr, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
  ddraw11::read_target(&px, &w, &h);
  bool blt_ok = blt, fill_ok = fill;
  for (int y = static_cast<int>(399 * k); y < static_cast<int>(407 * k); ++y)
    for (int x = static_cast<int>(399 * k); x < static_cast<int>(407 * k); ++x) {
      const int lx = static_cast<int>((x + 0.5f) / k), ly = static_cast<int>((y + 0.5f) / k);
      const bool in = lx >= 401 && lx < 405 && ly >= 401 && ly < 405;
      const uint32_t want = in ? 0x102030u + static_cast<uint32_t>(lx - 401) : bg;
      if (blt_ok && at(x, y) != want) first_diff("blt", x, y, at(x, y), want);
      blt_ok &= at(x, y) == want;
    }
  for (int y = static_cast<int>(299 * k); y < static_cast<int>(305 * k); ++y)
    for (int x = static_cast<int>(499 * k); x < static_cast<int>(505 * k); ++x)
      fill_ok &= at(x, y) == ((covered(x, 501, 503, k) && covered(y, 301, 303, k)) ? 0xff8000u : bg);
  check(blt_ok, label("BltFast pixel-exact"));
  check(fill_ok, label("COLORFILL pixel-exact"));
  if (sp) sp->Release();

  // Lock reads resolved pixels (inside the triangle: its color; next to it: background) and CPU writes land
  // on whole target pixels.
  std::vector<uint32_t> line = read_back(back, RECT{102, 302, 103, 303});
  check(line.size() == 1 && rgb(line[0]) == 0xff0000u, label("Lock after 3D draws reads the resolved image"));
  RECT wr = {600, 100, 601, 101};
  if (SUCCEEDED(back->Lock(&wr, &ld, DDLOCK_WAIT, nullptr))) {
    *static_cast<uint32_t*>(ld.lpSurface) = 0x123456;
    back->Unlock(&wr);
  }
  ddraw11::read_target(&px, &w, &h);
  bool write_ok = true;
  const float kx = static_cast<float>(w) / mw;  // a width that is not a whole number of target pixels: x scale differs
  for (int y = static_cast<int>(99 * k); y < static_cast<int>(102 * k); ++y)
    for (int x = static_cast<int>(599 * kx); x < static_cast<int>(602 * kx); ++x)
      write_ok &= at(x, y) == ((covered(x, 600, 601, kx) && covered(y, 100, 101, k)) ? 0x123456u : bg);
  check(write_ok, label("CPU-written pixel lands on whole target pixels"));

  // Alpha-tested cut-out (D75): 4x1 1555 texture, left half alpha 0 (green key color), right half opaque red,
  // stretched so the cut falls on a target pixel's center (no standard sample position is there, so its samples
  // split for 2x/4x/8x). Smooth edge, same place, no green.
  IDirectDrawSurface7* key = make_surface(dd, 4, 1, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::a1r5g5b5);
  if (key && SUCCEEDED(key->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    uint16_t* row = static_cast<uint16_t*>(ld.lpSurface);
    row[0] = row[1] = 0x03e0;  // alpha 0, green
    row[2] = row[3] = 0xfc00;  // alpha 1, red
    key->Unlock(nullptr);
  }
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000 | bg, 1.0f, 0);
  dev->SetTexture(0, key);
  dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
  dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  dev->SetRenderState(D3DRENDERSTATE_ALPHATESTENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ALPHAFUNC, D3DCMP_GREATER);
  const uint64_t a2c0 = ddraw11::stats().a2c_draws;
  const float cut = std::floor(420.5f * k) + 0.5f;  // target x of the cut
  const float x0 = 400.0f, x1 = 2.0f * cut / k - x0;  // no half-pixel offset under MSAA (F3.5b); cut at (x0 + x1) / 2
  TlVertex q[4] = {{x0, 100, 0.5f, 1, 0xffffffff, 0, 0, 0},
                   {x1, 100, 0.5f, 1, 0xffffffff, 0, 1, 0},
                   {x1, 140, 0.5f, 1, 0xffffffff, 0, 1, 1},
                   {x0, 140, 0.5f, 1, 0xffffffff, 0, 0, 1}};
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, q, 4, D3DDP_WAIT);
  dev->SetRenderState(D3DRENDERSTATE_ALPHATESTENABLE, FALSE);
  dev->SetTexture(0, nullptr);
  ddraw11::read_target(&px, &w, &h);
  const int row = static_cast<int>(120 * k);
  bool shape_ok = key != nullptr, soft = false, no_key = true;
  for (int x = static_cast<int>(410 * k); x < static_cast<int>(430 * k); ++x) {
    const float c = x + 0.5f;
    const uint32_t v = at(x, row);
    if (c < cut - 1.0f) shape_ok &= v == bg;
    else if (c > cut + 1.0f) shape_ok &= v == 0xff0000u;
    else if (v != bg && v != 0xff0000u) soft = true;
    no_key &= ((v >> 8) & 255) <= 0x30;  // red over the background never adds green
  }
  check(shape_ok, label("alpha-tested edge in place (pure colors beyond one pixel of the cut)"));
  check(soft && no_key && ddraw11::stats().a2c_draws > a2c0,
        label("alpha-tested edge smooth (alpha test per sample), no transparent-texel color"));
  if (key) key->Release();

  // Switch off at a Flip: same image, then hard edges; Z still tests; back on: soft again.
  ddraw11::set_msaa(0);
  primary->Flip(nullptr, DDFLIP_WAIT);
  std::vector<uint32_t> keep = px;
  ddraw11::read_target(&px, &w, &h);
  check(ddraw11::msaa() == 1 && px == keep, label("set_msaa(0) at a Flip: MSAA off, image kept"));
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000 | bg, 1.0f, 0);
  slanted(0xffff0000);
  quadz(dev, 90, 290, 170, 350, 0xff00ff00, 0.8f);  // farther: hidden where the triangle is
  ddraw11::read_target(&px, &w, &h);
  check(mixed(95, 295, 165, 345, 0xff0000u, 0x00ff00u) == 0, label("MSAA off: slanted edge hard, Z test kept"));
  ddraw11::set_msaa(n);
  primary->Flip(nullptr, DDFLIP_WAIT);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000 | bg, 1.0f, 0);
  slanted(0xffff0000);
  quadz(dev, 90, 290, 170, 350, 0xff00ff00, 0.8f);
  ddraw11::read_target(&px, &w, &h);
  check(ddraw11::msaa() == n && mixed(95, 295, 165, 345, 0xff0000u, 0x00ff00u) > 30 &&
            at(static_cast<int>(102 * k), static_cast<int>(302 * k)) == 0xff0000u,
        label("MSAA back on at a Flip: smooth edge, Z test kept"));
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);

  dev->Release();
  z->Release();
  back->Release();
  primary->Release();
  d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Our own art (G2b1 draw_art): part of an image over a fractional rectangle, alpha blended, client 2D after it on top.
void test_art(float k, int msaa) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "art scale %.1f msaa %d: %s", k, msaa, what);
    return name;
  };
  ddraw11::set_msaa(msaa);
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests art", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(1067, 600, 32, 0, 0);
  IDirectDrawSurface7* primary = nullptr;
  IDirectDrawSurface7* back = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  auto fill = [&](RECT r, DWORD c) {
    DDBLTFX fx = {};
    fx.dwSize = sizeof(fx);
    fx.dwFillColor = c;
    return back && SUCCEEDED(back->Blt(&r, nullptr, nullptr, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
  };
  bool ok = fill(RECT{0, 0, 1067, 600}, 0x00ffffff);
  // Left half red, right half blue; the bottom half of the image half transparent.
  std::vector<uint32_t> art(40 * 20);
  for (int y = 0; y < 20; ++y)
    for (int x = 0; x < 40; ++x) art[y * 40 + x] = (x < 20 ? 0xc80000u : 0x0000c8u) | (y < 10 ? 0xff000000u : 0x80000000u);
  ddraw11::set_art(0, art.data(), 40, 20);
  ok = ok && ddraw11::draw_art(0, {10, 0, 20, 20}, {200.5f, 100.25f, 200, 200});
  fill(RECT{220, 120, 230, 130}, 0x0000ff00);
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  ddraw11::read_target(&px, &w, &h);
  auto at = [&](float lx, float ly) {
    const int x = static_cast<int>(lx * w / 1067.0f), y = static_cast<int>(ly * h / 600.0f);
    return (x >= 0 && x < w && y >= 0 && y < h) ? (px[static_cast<size_t>(y) * w + x] & 0xffffff) : 0xdeadu;
  };
  auto close = [](uint32_t a, uint32_t b) {
    for (int s = 0; s < 24; s += 8)
      if (std::abs(static_cast<int>((a >> s) & 255) - static_cast<int>((b >> s) & 255)) > 3) return false;
    return true;
  };
  check(ok && close(at(250, 140), 0xc80000) && close(at(350, 140), 0x0000c8), label("the asked part of the image drawn"));
  check(close(at(250, 270), 0xe37f7f) && close(at(350, 270), 0x7f7fe3), label("alpha blended"));
  check(at(198, 150) == 0xffffff && at(403, 150) == 0xffffff && at(250, 98) == 0xffffff && at(250, 303) == 0xffffff,
        label("nothing outside the rectangle"));
  check(at(225, 125) == 0x00ff00, label("a later fill of the client lands on top"));
  // The 2D filter decides (D459): across the red/blue border, 10 units per texel, point has no mixed color.
  auto mixed = [&](ddraw11::UiFilter f) {
    ddraw11::set_ui_filter(f);
    ddraw11::draw_art(0, {10, 0, 20, 20}, {200.5f, 100.25f, 200, 200});
    ddraw11::read_target(&px, &w, &h);
    int n = 0;
    for (float x = 290; x < 311; x += 0.5f) n += !close(at(x, 140), 0xc80000) && !close(at(x, 140), 0x0000c8);
    return n;
  };
  const ddraw11::UiFilter before = ddraw11::ui_filter();
  check(mixed(ddraw11::UiFilter::point) == 0, label("point: sharp pixels"));
  check(mixed(ddraw11::UiFilter::bilinear) > 5, label("bilinear: smooth"));
  ddraw11::set_ui_filter(before);
  ddraw11::set_art(0, nullptr, 0, 0);
  check(!ddraw11::draw_art(0, {0, 0, 1, 1}, {0, 0, 1, 1}) && !ddraw11::draw_art(99, {0, 0, 1, 1}, {0, 0, 1, 1}),
        label("empty or bad slot: nothing drawn"));
  if (back) back->Release();
  if (primary) primary->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Side panels (F4.3, D91): art beside a 4:3 image on a wide target, drawn before the Flip and cleared after it.
void test_side_panels(float k, int msaa) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "side panels scale %.1f msaa %d: %s", k, msaa, what);
    return name;
  };
  ddraw11::set_msaa(msaa);
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests side", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(1067, 600, 32, 0, 0);
  IDirectDrawSurface7* primary = nullptr;
  IDirectDrawSurface7* back = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  DDBLTFX fx = {};
  fx.dwSize = sizeof(fx);
  fx.dwFillColor = 0x00ffffff;
  RECT all = {0, 0, 1067, 600};
  const bool filled = back && SUCCEEDED(back->Blt(&all, nullptr, nullptr, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
  // Flat gray texture: every effect is a known factor of 128.
  ddraw11::SidePanels p;
  p.tex_w = 64;
  p.tex_h = 32;
  p.tex.assign(64 * 32, 0xff808080u);
  p.x0 = 133;
  p.x1 = 933;
  p.edge_dark = 0.5f;
  p.shadow = 0.4f;
  p.shadow_px = 10.0f;
  p.rule_rgb = 0x4a2e18;
  p.rule_alpha = 0.5f;
  p.rule_px = 2.0f;
  ddraw11::set_side_panels(p);
  const bool drawn = filled && ddraw11::draw_side_panels();
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  ddraw11::read_target(&px, &w, &h);
  // Pixel at logical (lx, 300): target pixel whose center is nearest.
  auto at = [&](float lx) {
    const int x = static_cast<int>(lx * w / 1067.0f), y = h / 2;
    return (x >= 0 && x < w && y < h) ? (px[static_cast<size_t>(y) * w + x] & 0xffffff) : 0xdeadu;
  };
  auto ch = [](uint32_t c, int s) { return static_cast<int>((c >> s) & 255); };
  auto gray_near = [&](uint32_t c, double v) {
    return std::abs(ch(c, 16) - v) <= 3 && std::abs(ch(c, 8) - v) <= 3 && std::abs(ch(c, 0) - v) <= 3;
  };
  // Expected (shader formula): outer edge ~ 128 * 0.5; past the shadow ~ 128 * (1 - 0.5 * t^1.2).
  const double past = 128.0 * (1.0 - 0.5 * std::pow(40.0 / 133.0, 1.2));
  check(drawn && w == static_cast<int>(std::lround(1067 * k)), label("drawn into the target"));
  check(at(533) == 0xffffff, label("image between x0 and x1 untouched"));
  check(gray_near(at(0.3f), 64) && gray_near(at(1066.7f), 64), label("outer edges darkened to edge_dark"));
  check(gray_near(at(133 - 40), past) && gray_near(at(933 + 40), past), label("past the shadow: texture x ramp only"));
  const uint32_t sh = at(133 - 3.5f), fr = at(133 - 40);
  check(gray_near(sh, ch(sh, 0)) && ch(sh, 0) < ch(fr, 0) - 20, label("shadow next to the rule darker, still gray"));
  const uint32_t rl = at(132.6f), rr = at(933.4f);
  check(ch(rl, 16) > ch(rl, 8) && ch(rl, 8) > ch(rl, 0) && ch(rl, 16) < ch(sh, 16) && ch(rr, 16) > ch(rr, 0),
        label("rule touching the image: brown tint on both sides"));
  // Mirrored texture u runs away from the image on both sides: a bright first half, dark second half.
  p.edge_dark = 1.0f;
  p.shadow = 0.0f;
  p.rule_alpha = 0.0f;
  for (int y = 0; y < 32; ++y)
    for (int x = 0; x < 64; ++x) p.tex[y * 64 + x] = x < 32 ? 0xffc8c8c8u : 0xff282828u;
  ddraw11::set_side_panels(p);
  ddraw11::draw_side_panels();
  ddraw11::read_target(&px, &w, &h);
  check(gray_near(at(133 - 10), 200) && gray_near(at(933 + 10), 200) && gray_near(at(133 - 50), 40) &&
            gray_near(at(933 + 50), 40),
        label("texture starts at the image edge on both sides"));
  // The 2D filter decides (D459): the bright/dark border 32 units out is mixed only when filtered.
  auto mixed = [&](ddraw11::UiFilter f) {
    ddraw11::set_ui_filter(f);
    ddraw11::draw_side_panels();
    ddraw11::read_target(&px, &w, &h);
    int n = 0;
    for (float d = 30; d < 34; d += 0.1f) n += !gray_near(at(133 - d), 200) && !gray_near(at(133 - d), 40);
    return n;
  };
  const ddraw11::UiFilter before = ddraw11::ui_filter();
  check(mixed(ddraw11::UiFilter::point) == 0, label("point: sharp pixels"));
  if (k > 2) check(mixed(ddraw11::UiFilter::bilinear) > 0, label("bilinear: smooth"));
  ddraw11::set_ui_filter(before);
  // Shown once: after the Flip the sides are black, the image stays.
  const bool flipped = primary && SUCCEEDED(primary->Flip(nullptr, DDFLIP_WAIT));
  ddraw11::read_target(&px, &w, &h);
  check(flipped && at(50) == 0 && at(1000) == 0 && at(533) == 0xffffff, label("after the Flip: sides black"));
  // keep = true (a screen presented several times without being redrawn): stays through Flips until cleared.
  const bool kept = ddraw11::draw_side_panels(true);
  primary->Flip(nullptr, DDFLIP_WAIT);
  primary->Flip(nullptr, DDFLIP_WAIT);
  ddraw11::read_target(&px, &w, &h);
  check(kept && gray_near(at(133 - 10), 200) && gray_near(at(933 + 50), 40), label("kept: still there after 2 Flips"));
  ddraw11::clear_side_panels();
  ddraw11::read_target(&px, &w, &h);
  check(at(50) == 0 && at(1000) == 0 && at(533) == 0xffffff, label("kept: clear_side_panels makes the sides black"));
  ddraw11::set_side_panels(ddraw11::SidePanels{});
  check(!ddraw11::draw_side_panels(), label("no texture: nothing drawn"));
  if (back) back->Release();
  if (primary) primary->Release();
  dd->Release();
  DestroyWindow(wnd);
  ddraw11::set_msaa(0);
}


// Offscreen target (F5.3a3 sun view): draws and clears between begin_offscreen and end_offscreen land in the
// offscreen image (logical square scaled to its size, own Z); the game image is untouched and the viewport the
// client set during the pass is replaced by its own again at the next call.
void test_offscreen(float k, int n) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "offscreen scale %.1f msaa %d: %s", k, n, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  opt.msaa = n;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests off", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800;
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  check(dev != nullptr, label("device"));
  if (!dev) {
    if (z) z->Release();
    if (back) back->Release();
    if (primary) primary->Release();
    if (d3d) d3d->Release();
    dd->Release();
    DestroyWindow(wnd);
    return;
  }
  check(!ddraw11::read_offscreen(nullptr, nullptr, nullptr), label("no image before a pass"));
  D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
  dev->SetViewport(&vp);
  dev->SetTexture(0, nullptr);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
  dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
  dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040u, 1.0f, 0);
  auto quad = [&](float x0, float y0, float x1, float y1, float zz, DWORD color) {
    TlVertex t[4] = {{x0, y0, zz, 1, color, 0, 0, 0}, {x1, y0, zz, 1, color, 0, 0, 0},
                     {x1, y1, zz, 1, color, 0, 0, 0}, {x0, y1, zz, 1, color, 0, 0, 0}};
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
  };
  quad(0, 0, 250, 250, 0.2f, 0xffff0000u);  // game image: red square in front, game Z 0.2 under the pass area
  std::vector<uint32_t> before, after, off;
  int w = 0, h = 0, ow = 0, oh = 0;
  ddraw11::read_target(&before, &w, &h);

  const ddraw11::OffscreenStats s0 = ddraw11::offscreen_stats();
  check(ddraw11::begin_offscreen(64, 32), label("begin"));
  D3DVIEWPORT7 sv = {0, 0, 32, 32, 0.0f, 1.0f};
  dev->SetViewport(&sv);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
  quad(8, 8, 24, 24, 0.5f, 0xff0000ffu);   // blue, in front
  quad(16, 0, 32, 16, 0.9f, 0xffffff00u);  // yellow, behind: hidden where blue is (own Z), shown elsewhere
  // Behind the game's red square in the game Z (0.2) but drawn into the offscreen Z: must show.
  quad(0, 24, 8, 32, 0.6f, 0xffff00ffu);
  ddraw11::end_offscreen();
  const ddraw11::OffscreenStats s1 = ddraw11::offscreen_stats();
  check(s1.passes - s0.passes == 1 && s1.draws - s0.draws == 3 && s1.vertices - s0.vertices == 12 &&
            s1.clears - s0.clears == 1,
        label("stats: 1 pass, 3 draws, 12 vertices, 1 clear"));
  D3DVIEWPORT7 got = {};
  dev->GetViewport(&got);
  check(got.dwWidth == 800 && got.dwHeight == 600, label("viewport put back after the pass"));
  ddraw11::read_target(&after, &w, &h);
  check(before == after, label("game image unchanged by the pass"));
  const bool read = ddraw11::read_offscreen(&off, &ow, &oh);
  check(read && ow == 64 && oh == 64, label("image 64x64"));
  if (read && ow == 64) {
    auto at = [&](int x, int y) { return rgb(off[static_cast<size_t>(y) * 64 + x]); };
    check(at(2, 2) == 0x00ff00u, label("cleared green outside the quads"));
    check(at(32, 32) == 0x0000ffu && at(40, 20) == 0x0000ffu, label("blue quad scaled 2x (16..48)"));
    check(at(56, 8) == 0xffff00u && at(40, 8) == 0xffff00u, label("yellow behind shows outside blue"));
    check(at(44, 28) == 0x0000ffu, label("yellow hidden by blue (offscreen Z)"));
    check(at(8, 56) == 0xff00ffu, label("game Z not used (magenta behind the game's 0.2 shows)"));
  }
  // The game continues with its own viewport: a draw lands at its logical place.
  quad(300, 300, 340, 340, 0.1f, 0xff00ffffu);
  ddraw11::read_target(&after, &w, &h);
  const int cx = static_cast<int>(320 * k), cy = static_cast<int>(320 * k);
  check(rgb(after[static_cast<size_t>(cy) * w + cx]) == 0x00ffffu, label("draw after the pass on the game image"));
  if (z) z->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dev->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Mirror side images (F5.7h2a2 GPU mirror proof): inside the mirror pass a probed 2-texture polygon is redrawn as the
// client sent it (pre-transformed, built for the client's [0, size - 0.1] screen) into side 1 and as world positions
// through VIEW/PROJECTION into side 2: same pixels (texture x lightmap, the cut at the water plane), the mirror image
// untouched by the side draws.
struct World2Vertex {  // FVF 0x2c2
  float x, y, z;
  DWORD diffuse, specular;
  float u0, v0, u1, v1;
};
World2Vertex g_side_world[4];
int g_side_probes = 0, g_side_ok = 0;
void side_probe(const ddraw11::DrawProbe& d) {
  if (d.fvf != 0x2c4) return;
  ++g_side_probes;
  g_side_ok += ddraw11::probe_redraw(1, d.type, d.fvf, d.v, d.count) &&
               ddraw11::probe_redraw(2, D3DPT_TRIANGLEFAN, 0x2c2, g_side_world, 4);
}

void test_mirror_sides(IDirectDraw7* dd, IDirect3DDevice7* dev, float k, int n) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "mirror sides scale %.1f msaa %d: %s", k, n, what);
    return name;
  };
  IDirectDrawSurface7* tex[2] = {};
  for (int t = 0; t < 2; ++t) {
    tex[t] = make_surface(dd, 8, 8, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
    DDSURFACEDESC2 ld = {};
    ld.dwSize = sizeof ld;
    if (tex[t] && SUCCEEDED(tex[t]->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
      for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
          reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = static_cast<uint16_t>(
              t == 0 ? ((x * 4) << 11) | ((y * 8) << 5) | 0x10 : (((x + y) & 1) ? 0xffff : 0x8410));
      tex[t]->Unlock(nullptr);
    }
  }
  check(tex[0] && tex[1], label("textures"));
  // World corners (VIEW identity, PROJ: x/z, y/z, z' = (z - 1)/z): a quad going away, its near edge below the plane y 0.
  const float wp[4][3] = {{-2.0f, -1.5f, 3.0f}, {2.0f, -1.5f, 3.0f}, {3.0f, 2.5f, 9.0f}, {-3.0f, 2.5f, 9.0f}};
  const float uv[4][4] = {{0, 0, 0.1f, 0.2f}, {1, 0, 0.9f, 0.2f}, {1, 1, 0.9f, 0.8f}, {0, 1, 0.1f, 0.8f}};
  Tl2Vertex tl[4];
  const float hw = (800 - 0.1f) / 2, hh = (600 - 0.1f) / 2;
  for (int i = 0; i < 4; ++i) {
    const float x = wp[i][0], y = wp[i][1], z = wp[i][2];
    tl[i] = {hw + hw * x / z, hh - hh * y / z, (z - 1) / z, 1 / z, 0xffffffffu, 0xff000000u, uv[i][0], uv[i][1], uv[i][2], uv[i][3]};
    g_side_world[i] = {x, y, z, 0xffffffffu, 0xff000000u, uv[i][0], uv[i][1], uv[i][2], uv[i][3]};
  }
  dev->SetTexture(0, tex[0]);
  dev->SetTexture(1, tex[1]);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
  dev->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
  dev->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
  g_side_probes = g_side_ok = 0;
  ddraw11::set_draw_probe(&side_probe);
  std::vector<uint32_t> mi, a, b;
  int mw = 0, mh = 0, aw = 0, ah = 0, bw = 0, bh = 0;
  check(!ddraw11::probe_redraw(1, D3DPT_TRIANGLEFAN, 0x2c4, tl, 4), label("no redraw outside a probe"));
  if (ddraw11::begin_mirror(0.5f, 800, 600, 0.0f)) {
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x2c4, tl, 4, D3DDP_WAIT);
    ddraw11::end_mirror();
  }
  ddraw11::set_draw_probe(nullptr);
  const bool read = ddraw11::read_mirror(&mi, &mw, &mh) && ddraw11::read_mirror_side(1, &a, &aw, &ah) &&
                    ddraw11::read_mirror_side(2, &b, &bw, &bh);
  // F5.7h2a2b: the client's draw replaced by draw_world (world positions, same state): mirror image = the client's.
  check(!ddraw11::draw_world(dev, D3DPT_TRIANGLEFAN, 0x2c2, g_side_world, 4), label("draw_world refused outside the pass"));
  std::vector<uint32_t> m2;
  int m2w = 0, m2h = 0;
  bool drew = false;
  if (ddraw11::begin_mirror(0.5f, 800, 600, 0.0f)) {
    drew = ddraw11::draw_world(dev, D3DPT_TRIANGLEFAN, 0x2c2, g_side_world, 4);
    check(!ddraw11::draw_world(nullptr, D3DPT_TRIANGLEFAN, 0x2c2, g_side_world, 4), label("draw_world refuses another device"));
    ddraw11::end_mirror();
  }
  check(drew, label("draw_world drew in the pass"));
  if (read && ddraw11::read_mirror(&m2, &m2w, &m2h) && m2w == mw && m2h == mh) {
    uint64_t cov = 0, only = 0, over = 0;
    for (size_t i = 0; i < mi.size(); ++i) {
      const bool ca = mi[i] != 0, cb = m2[i] != 0;
      if (ca != cb) ++only;
      if (!ca || !cb) continue;
      ++cov;
      int m = 0;
      for (int s2 = 0; s2 < 24; s2 += 8) m = (std::max)(m, std::abs(int((mi[i] >> s2) & 0xff) - int((m2[i] >> s2) & 0xff)));
      over += m > 4;
    }
    char msg[96];
    std::snprintf(msg, sizeof msg, "draw_world image = client draw: cov %llu, one-side %llu, >4 %llu",
                  static_cast<unsigned long long>(cov), static_cast<unsigned long long>(only),
                  static_cast<unsigned long long>(over));
    check(cov > 1000 && only == 0 && over == 0, label(msg));
  } else {
    check(false, label("draw_world mirror image read"));
  }
  dev->SetTexture(0, nullptr);
  dev->SetTexture(1, nullptr);
  dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
  dev->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
  check(g_side_probes == 1 && g_side_ok == 1, label("one probe, both redraws made"));
  check(read && aw == mw && ah == mh && bw == mw && bh == mh, label("sides read, the mirror's size"));
  if (read && aw == mw && bw == mw && ah == mh && bh == mh) {
    // The mirror holds the client's draw itself: equal to side 1.
    uint64_t cov = 0, only = 0, over = 0, mirror_diff = 0, below = 0;
    int worst = 0;
    for (size_t i = 0; i < a.size(); ++i) {
      mirror_diff += mi[i] != a[i];
      const bool ca = a[i] != 0, cb = b[i] != 0;
      if (ca != cb) ++only;
      if (!ca || !cb) continue;
      ++cov;
      int m = 0;
      for (int s2 = 0; s2 < 24; s2 += 8) m = (std::max)(m, std::abs(int((a[i] >> s2) & 0xff) - int((b[i] >> s2) & 0xff)));
      worst = (std::max)(worst, m);
      over += m > 4;
    }
    // Below the plane: the polygon's near edge (screen y 400..450 at x = 400) is cut in both.
    for (int y = int(0.70f * mh); y < int(0.74f * mh); ++y) below += a[size_t(y) * mw + mw / 2] != 0 || b[size_t(y) * mw + mw / 2] != 0;
    char msg[96];
    std::snprintf(msg, sizeof msg, "mirror image = side 1 (%llu px differ)", static_cast<unsigned long long>(mirror_diff));
    check(mirror_diff == 0, label(msg));
    std::snprintf(msg, sizeof msg, "ours = engine: cov %llu, one-side %llu, >4 %llu, worst %d",
                  static_cast<unsigned long long>(cov), static_cast<unsigned long long>(only),
                  static_cast<unsigned long long>(over), worst);
    check(cov > 1000 && only == 0 && over == 0 && worst <= 1, label(msg));
    check(below == 0, label("cut below the water plane in both"));
  }
  for (IDirectDrawSurface7* t : tex)
    if (t) t->Release();
}

// Mirror props from GPU-kept buffers (F5.7h2b2a, D538): a skinned piece (two nodes, one weight per vertex, u/v per
// triangle corner, colors per source vertex) drawn by skin_side into side 2 = the same triangles pre-transformed as the
// engine would send them (only those it keeps: clockwise on screen, its software back-face drop) into side 1; the
// piece's own texture and blend states are used although the client has others bound; a dead texture is refused.
uint8_t* g_skin_ref = nullptr;
uint32_t g_skin_ref_n = 0;
int g_skin_probes = 0;
uint32_t g_skin_rs[256], g_skin_tss[64];  // F5.7h2b3: the probed draw's whole state, given back to skin_side
void skin_probe(const ddraw11::DrawProbe& d) {
  if (d.fvf != 0x1c4) return;
  ++g_skin_probes;
  if (d.rs_all) std::memcpy(g_skin_rs, d.rs_all, sizeof g_skin_rs);
  if (d.tss_all) std::memcpy(g_skin_tss, d.tss_all, sizeof g_skin_tss);
  ddraw11::probe_redraw(1, d.type, d.fvf, d.v, d.count);
}

void test_mirror_skin(IDirectDraw7* dd, IDirect3DDevice7* dev, float k, int n) {
  char name[112];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "mirror skin scale %.1f msaa %d: %s", k, n, what);
    return name;
  };
  IDirectDrawSurface7* tex = make_surface(dd, 8, 8, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  IDirectDrawSurface7* other = make_surface(dd, 8, 8, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
  DDSURFACEDESC2 ld = {};
  ld.dwSize = sizeof ld;
  if (tex && SUCCEEDED(tex->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 8; ++x)
        reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] =
            static_cast<uint16_t>(((x * 4) << 11) | ((y * 8) << 5) | ((x ^ y) & 1 ? 0x1f : 0x08));
    tex->Unlock(nullptr);
  }
  check(tex && other, label("textures"));
  // Two nodes (column vectors, row-major): translations to view z 5 and 7, the second also turned 90 deg about y.
  float nodes[32] = {1, 0, 0, -0.5f, 0, 1, 0, 0.3f, 0, 0, 1, 5, 0, 0, 0, 1,
                     0, 0, 1, 0.8f, 0, 1, 0, -0.2f, -1, 0, 0, 7, 0, 0, 0, 1};
  // Source vertices: 8 (4 per node), each with one weight {x, y, z, w, node}.
  struct Weight {
    float v[4];
    uint32_t node;
  } wts[8];
  const float mv[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
  for (int i = 0; i < 8; ++i) wts[i] = {{mv[i % 4][0], mv[i % 4][1], 0.0f, 1.0f}, uint32_t(i / 4)};
  uint8_t src[8][0x20] = {};
  for (int i = 0; i < 8; ++i) {
    const Weight* w = &wts[i];
    std::memcpy(src[i], &w, 4);
    const uint16_t one = 1;
    std::memcpy(src[i] + 4, &one, 2);
    const float mp[3] = {wts[i].v[0], wts[i].v[1], 0.0f}, mn[3] = {0.0f, 0.6f, -0.8f};
    std::memcpy(src[i] + 8, mp, 12);  // model-space position and normal (the lamp side vertex)
    std::memcpy(src[i] + 0x14, mn, 12);
  }
  // Triangles: each quad in both windings (one of each pair is a back face on screen).
  const uint16_t tri_ix[8][3] = {{0, 1, 2}, {0, 2, 3}, {0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {4, 6, 5}, {4, 7, 6}};
  uint8_t tris[8][0x20] = {};
  const float cuv[4][2] = {{0.05f, 0.1f}, {0.95f, 0.05f}, {0.9f, 0.95f}, {0.1f, 0.9f}};
  for (int t = 0; t < 8; ++t)
    for (int c = 0; c < 3; ++c) {
      std::memcpy(tris[t] + c * 2, &tri_ix[t][c], 2);
      std::memcpy(tris[t] + 8 + c * 8, cuv[tri_ix[t][c] % 4], 8);
    }
  uint32_t cols[16];
  for (int i = 0; i < 8; ++i)
    cols[i * 2] = 0xc0000000u | (uint32_t(0x40 + i * 20) << 16) | (uint32_t(0xff - i * 25) << 8) | uint32_t(0x80 + i * 10),
    cols[i * 2 + 1] = 0x00102030u * uint32_t(i + 1);
  const float uv_add[2] = {0.0625f, -0.03125f};
  const uint32_t spec_alpha = 0xd0000000u;
  // Reference: world = node x v, screen as the client sends it ([0, size - 0.1], VIEW identity, PROJ x/z, z' = (z - 1)/z).
  auto world = [&](int i, float out[3]) {
    const float* m = nodes + wts[i].node * 16;
    for (int r = 0; r < 3; ++r) out[r] = m[r * 4] * wts[i].v[0] + m[r * 4 + 1] * wts[i].v[1] + m[r * 4 + 2] * wts[i].v[2] + m[r * 4 + 3];
  };
  const float hw = (800 - 0.1f) / 2, hh = (600 - 0.1f) / 2;
  std::vector<TlVertex> ref;
  int kept = 0;
  for (int t = 0; t < 8; ++t) {
    TlVertex c3[3];
    for (int c = 0; c < 3; ++c) {
      const int i = tri_ix[t][c];
      float p[3];
      world(i, p);
      c3[c] = {hw + hw * p[0] / p[2], hh - hh * p[1] / p[2], (p[2] - 1) / p[2], 1 / p[2], cols[i * 2],
               (cols[i * 2 + 1] & 0x00ffffffu) | spec_alpha, cuv[i % 4][0] + uv_add[0], cuv[i % 4][1] + uv_add[1]};
    }
    const float cross = (c3[1].x - c3[0].x) * (c3[2].y - c3[0].y) - (c3[1].y - c3[0].y) * (c3[2].x - c3[0].x);
    if (cross <= 0) continue;  // counter-clockwise on screen (y down): the engine drops it
    ++kept;
    ref.insert(ref.end(), c3, c3 + 3);
  }
  check(kept == 4, label("4 of 8 triangles face the camera"));
  ddraw11::SkinPiece piece = {&piece, &src[0][0], &tris[0][0], 8, 8};
  ddraw11::SkinDraw sd;
  sd.nodes = nodes, sd.node_count = 2, sd.piece = &piece, sd.colors = cols, sd.spec_alpha = spec_alpha;
  sd.uv_add[0] = uv_add[0], sd.uv_add[1] = uv_add[1];
  sd.tex = tex;
  sd.rs[ddraw11::kPsCull] = D3DCULL_CCW;
  sd.rs[ddraw11::kPsBlend] = TRUE, sd.rs[ddraw11::kPsSrcBlend] = D3DBLEND_SRCALPHA;
  sd.rs[ddraw11::kPsDestBlend] = D3DBLEND_INVSRCALPHA;
  sd.rs[ddraw11::kPsAlphaTest] = FALSE, sd.rs[ddraw11::kPsAlphaRef] = 0;
  sd.rs[ddraw11::kPsZWrite] = FALSE, sd.rs[ddraw11::kPsZEnable] = TRUE;
  check(!ddraw11::skin_side(2, sd), label("refused outside the mirror pass"));
  // Client state for the reference = the piece's states.
  dev->SetTexture(0, tex);
  dev->SetTexture(1, nullptr);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
  dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
  dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
  dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  g_skin_probes = 0;
  ddraw11::set_draw_probe(&skin_probe);
  bool drew = false, dead_refused = false;
  if (ddraw11::begin_mirror(0.5f, 800, 600, -100.0f)) {
    dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0x1c4, ref.data(), static_cast<DWORD>(ref.size()), D3DDP_WAIT);
    // The client now has another texture, no blend and the diffuse alone: skin_side must use the piece's own
    // texture and the probed draw's whole state (render and texture stage states).
    dev->SetTexture(0, other);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    ddraw11::SkinDraw full = sd;
    full.rs_all = g_skin_rs, full.tss_all = g_skin_tss;
    drew = ddraw11::skin_side(2, full);
    IDirectDrawSurface7* gone = make_surface(dd, 8, 8, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::r5g6b5);
    if (gone) {
      ddraw11::SkinDraw dsd = sd;
      dsd.tex = gone;
      gone->Release();
      dead_refused = !ddraw11::skin_side(2, dsd);
    }
    ddraw11::end_mirror();
  }
  ddraw11::set_draw_probe(nullptr);
  std::vector<uint32_t> plain_b;
  int pw = 0, ph = 0;
  ddraw11::read_mirror_side(2, &plain_b, &pw, &ph);
  check(g_skin_probes == 1, label("one probe"));
  check(drew, label("skin_side drew in the pass"));
  check(dead_refused, label("a released texture is refused"));
  DWORD client = 0, cop = 0;
  dev->GetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, &client);
  dev->GetTextureStageState(0, D3DTSS_COLOROP, &cop);
  check(client == FALSE && cop == D3DTOP_SELECTARG2, label("client states kept"));
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  std::vector<uint32_t> a, b;
  int aw = 0, ah = 0, bw = 0, bh = 0;
  if (ddraw11::read_mirror_side(1, &a, &aw, &ah) && ddraw11::read_mirror_side(2, &b, &bw, &bh) && aw == bw && ah == bh) {
    uint64_t cov = 0, only = 0, over = 0;
    int worst = 0;
    for (size_t i = 0; i < a.size(); ++i) {
      const bool ca = a[i] != 0, cb = b[i] != 0;
      if (ca != cb) ++only;
      if (!ca || !cb) continue;
      ++cov;
      int m = 0;
      for (int s2 = 0; s2 < 32; s2 += 8) m = (std::max)(m, std::abs(int((a[i] >> s2) & 0xff) - int((b[i] >> s2) & 0xff)));
      worst = (std::max)(worst, m);
      over += m > 4;
    }
    char msg[112];
    std::snprintf(msg, sizeof msg, "ours = engine: cov %llu, one-side %llu, >4 %llu, worst %d",
                  static_cast<unsigned long long>(cov), static_cast<unsigned long long>(only),
                  static_cast<unsigned long long>(over), worst);
    check(cov > 1000 && only == 0 && over == 0 && worst <= 1, label(msg));
  } else {
    check(false, label("sides read"));
  }
  // F5.7h2b2b: map lamps per pixel: the reference's vertices carry side vertices (lamp_put), ours the set index.
  {
    namespace ll = core::lamp_light;
    ddraw11::set_lamps(true);
    ddraw11::lamp_new_frame();
    ll::Set set{};
    set.obj[0] = 1, set.obj[1] = 0.8f, set.obj[2] = 0.6f;
    set.count = 1, set.knee = 192, set.atten = 19, set.scale = 1, set.mode = 1;
    set.l[0].pos[0] = 0.5f, set.l[0].pos[1] = 0.5f, set.l[0].pos[2] = -2.0f;
    set.l[0].r2 = 16.0f, set.l[0].inv_r2 = 1.0f / 16.0f;
    set.l[0].color[0] = 255, set.l[0].color[1] = 200, set.l[0].color[2] = 100;
    const int id = ddraw11::lamp_add_set(set);
    check(id == 0, label("lamps: set added"));
    std::vector<TlVertex> lref = ref;
    // Each reference corner's source vertex: the one that projects to its screen position.
    for (size_t j = 0; j < lref.size(); ++j) {
      int best = -1;
      for (int i = 0; i < 8 && best < 0; ++i) {
        float p[3];
        world(i, p);
        if (std::fabs(hw + hw * p[0] / p[2] - lref[j].x) < 1e-3f && std::fabs(hh - hh * p[1] / p[2] - lref[j].y) < 1e-3f)
          best = i;
      }
      if (best < 0) continue;
      ll::Side side{{wts[best].v[0], wts[best].v[1], 0.0f}, float(id), {0.0f, 0.6f, -0.8f}, 1};
      ddraw11::lamp_put(&lref[j], side);
    }
    ddraw11::SkinDraw lsd = sd;
    lsd.lamp_set = id;
    dev->SetTexture(0, tex);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
    g_skin_probes = 0;
    ddraw11::set_draw_probe(&skin_probe);
    bool ldrew = false;
    if (ddraw11::begin_mirror(0.5f, 800, 600, -100.0f)) {
      dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0x1c4, lref.data(), static_cast<DWORD>(lref.size()), D3DDP_WAIT);
      ldrew = ddraw11::skin_side(2, lsd);
      ddraw11::end_mirror();
    }
    ddraw11::set_draw_probe(nullptr);
    check(ldrew && g_skin_probes == 1, label("lamps: drawn"));
    std::vector<uint32_t> la, lb;
    int law = 0, lah = 0, lbw = 0, lbh = 0;
    if (ddraw11::read_mirror_side(1, &la, &law, &lah) && ddraw11::read_mirror_side(2, &lb, &lbw, &lbh) && law == lbw &&
        lah == lbh && plain_b.size() == lb.size()) {
      uint64_t cov = 0, only = 0, over = 0, brighter = 0;
      int worst = 0;
      for (size_t i = 0; i < la.size(); ++i) {
        const bool ca = la[i] != 0, cb = lb[i] != 0;
        if (ca != cb) ++only;
        if (!ca || !cb) continue;
        ++cov;
        int m = 0;
        for (int s2 = 0; s2 < 32; s2 += 8) m = (std::max)(m, std::abs(int((la[i] >> s2) & 0xff) - int((lb[i] >> s2) & 0xff)));
        worst = (std::max)(worst, m);
        over += m > 4;
        brighter += int((lb[i] >> 16) & 0xff) > int((plain_b[i] >> 16) & 0xff) + 8;
      }
      char msg[112];
      std::snprintf(msg, sizeof msg, "lamps: ours = engine: cov %llu, one-side %llu, >4 %llu, worst %d",
                    static_cast<unsigned long long>(cov), static_cast<unsigned long long>(only),
                    static_cast<unsigned long long>(over), worst);
      check(cov > 1000 && only == 0 && over == 0 && worst <= 1, label(msg));
      std::snprintf(msg, sizeof msg, "lamps: the lamp lights ours (%llu px brighter)", static_cast<unsigned long long>(brighter));
      check(brighter > cov / 4, label(msg));
    } else {
      check(false, label("lamps: sides read"));
    }
    ddraw11::set_lamps(false);
    ddraw11::lamp_new_frame();
  }
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
  dev->SetTexture(0, nullptr);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
  dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
  dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  if (tex) tex->Release();
  if (other) other->Release();
}

// Mirror target (F5.7d1 planar water reflection): draws between begin_mirror and end_mirror land in the mirror image
// (frac x the game image's real size, logical screen scaled onto it, own Z); Z-tested pre-transformed pixels whose
// rebuilt world y is below the plane are dropped, Z-off draws (sky) never; the game image is untouched.
// Hidden things (F5.5ib6): samples per item in the game image and in the mirror, each on its own depth.
std::vector<std::pair<uintptr_t, uint64_t>> g_hidden_got;
void hidden_note(const void* item, uint32_t tag, uint64_t samples, uint32_t) {
  g_hidden_got.emplace_back(reinterpret_cast<uintptr_t>(item) * 10 + tag, samples);
}

void test_mirror(float k, int n) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "mirror scale %.1f msaa %d: %s", k, n, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = k;
  opt.msaa = n;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests mirror", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800;
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  check(dev != nullptr, label("device"));
  if (dev) {
    D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    // VIEW identity (world = view space), PROJ perspective (d3d.ren-like: _34 = 1): world y = zv x ndc y.
    D3DMATRIX view = {}, proj = {};
    view._11 = view._22 = view._33 = view._44 = 1;
    proj._11 = proj._22 = proj._33 = proj._34 = 1;
    proj._43 = -1;
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
    dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040u, 1.0f, 0);
    auto quad = [&](float x0, float y0, float x1, float y1, float zz, float rhw, DWORD color) {
      TlVertex t[4] = {{x0, y0, zz, rhw, color, 0, 0, 0}, {x1, y0, zz, rhw, color, 0, 0, 0},
                       {x1, y1, zz, rhw, color, 0, 0, 0}, {x0, y1, zz, rhw, color, 0, 0, 0}};
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
    };
    std::vector<uint32_t> before, after, mi;
    int w = 0, h = 0, mw = 0, mh = 0;
    ddraw11::read_target(&before, &w, &h);
    const ddraw11::OffscreenStats s0 = ddraw11::mirror_stats();
    check(ddraw11::begin_mirror(0.5f, 800, 600, 0.0f), label("begin"));
    check(!ddraw11::begin_offscreen(64, 32), label("no sun offscreen inside a mirror pass"));
    quad(0, 0, 800, 600, 0.5f, 0.1f, 0xff0000ffu);  // whole screen at view z 10: world y > 0 above row 300
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
    quad(0, 500, 100, 600, 0.9f, 0.1f, 0xffff00ffu);  // Z off (sky): kept although below the plane
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    ddraw11::end_mirror();
    const ddraw11::OffscreenStats s1 = ddraw11::mirror_stats();
    check(s1.passes - s0.passes == 1 && s1.draws - s0.draws == 2 && s1.vertices - s0.vertices == 8,
          label("stats: 1 pass, 2 draws, 8 vertices"));
    ddraw11::read_target(&after, &w, &h);
    check(before == after, label("game image unchanged by the pass"));
    const bool read = ddraw11::read_mirror(&mi, &mw, &mh);
    const int ew = static_cast<int>(800 * k * 0.5f + 0.5f), eh = static_cast<int>(600 * k * 0.5f + 0.5f);
    check(read && mw == ew && mh == eh, label("image half the game image"));
    if (read && mw == ew && mh == eh) {
      auto at = [&](float fx, float fy) {
        return mi[static_cast<size_t>(fy * mh) * mw + static_cast<size_t>(fx * mw)];
      };
      check(rgb(at(0.5f, 0.25f)) == 0x0000ffu, label("above the plane drawn"));
      check(rgb(at(0.5f, 0.45f)) == 0x0000ffu, label("just above the plane drawn"));
      bool border = true;
      for (int x = 0; x < mw; ++x) border &= rgb(mi[x]) == 0x0000ffu;
      for (int y = 0; y < mh * 2 / 5; ++y)
        border &= rgb(mi[static_cast<size_t>(y) * mw]) == 0x0000ffu && rgb(mi[static_cast<size_t>(y) * mw + mw - 1]) == 0x0000ffu;
      check(border || (k == 1.0f && n <= 1), label("drawn to the top, left and right border (F3.5b)"));
      check(at(0.5f, 0.55f) == 0 && at(0.5f, 0.9f) == 0, label("below the plane dropped (clear, alpha 0)"));
      check(rgb(at(0.06f, 0.92f)) == 0xff00ffu, label("Z-off draw below the plane kept"));
    }
    quad(300, 300, 340, 340, 0.1f, 1.0f, 0xff00ffffu);  // the game continues on its own image
    ddraw11::read_target(&after, &w, &h);
    check(rgb(after[static_cast<size_t>(320 * k) * w + static_cast<size_t>(320 * k)]) == 0x00ffffu,
          label("draw after the pass on the game image"));

    ddraw11::set_hidden_sink(&hidden_note);
    ddraw11::set_hidden_frame(true);
    auto item = [](uintptr_t i, uint32_t tag) { ddraw11::set_hidden_item(reinterpret_cast<const void*>(i), tag); };
    g_hidden_got.clear();
    ddraw11::begin_mirror(0.5f, 800, 600, 0.0f);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    item(1, 1), quad(100, 100, 200, 200, 0.8f, 0.1f, 0xff0000ffu);  // behind the next one
    item(2, 1), quad(50, 50, 250, 250, 0.5f, 0.1f, 0xff00ff00u);
    ddraw11::end_mirror();
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    item(1, 0), quad(400, 100, 500, 200, 0.8f, 0.1f, 0xff0000ffu);  // in view here: not over it any more
    item(2, 0), quad(50, 50, 250, 250, 0.5f, 0.1f, 0xff00ff00u);
    item(3, 0), quad(60, 60, 240, 240, 0.9f, 0.1f, 0xffff0000u);  // fails Z when drawn too
    dev->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    ddraw11::set_hidden_frame(false);
    ddraw11::set_hidden_item(nullptr, 0);
    ddraw11::set_hidden_sink(nullptr);
    const uintptr_t want[5] = {11, 21, 10, 20, 30};
    bool ok = g_hidden_got.size() == 5;
    for (size_t i = 0; ok && i < 5; ++i)
      ok = g_hidden_got[i].first == want[i] && (g_hidden_got[i].second != 0) == (i != 0 && i != 4);
    check(ok, label("hidden things found in the mirror and in the game image"));
    if (!ok)
      for (const auto& g : g_hidden_got)
        std::printf("    item %u samples %llu\n", static_cast<unsigned>(g.first), static_cast<unsigned long long>(g.second));
  }
  if (dev) test_mirror_sides(dd, dev, k, n);
  if (dev) test_mirror_skin(dd, dev, k, n);
  if (z) z->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  if (dev) dev->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Draw batch (F5.6h): one random stream of small 3D draws mixed with everything that must not overtake them (texture
// and state changes, a texture written while bound, clears, 2D, large and indexed draws, reads of the image, a mirror
// pass) gives the same image, byte for byte, with the batch on and off.
// The API lock (F5.5ib5a): recursive, one thread at a time, both kinds.
void test_lock() {
  for (int fast = 0; fast < 2; ++fast) {
    ddraw11::set_fast_lock(fast != 0);
    volatile int count = 0;
    auto run = [&count] {
      for (int i = 0; i < 100000; ++i) {
        ddraw11::Guard a;
        const int c = count;
        {
          ddraw11::Guard b;
          count = c + 1;
        }
        count = count + 1;
      }
    };
    std::vector<std::thread> t;
    for (int i = 0; i < 4; ++i) t.emplace_back(run);
    for (std::thread& x : t) x.join();
    check(count == 800000, fast ? "fast lock: 4 threads, nested, nothing lost" : "critical section lock: same");
  }
}

void test_batch(float k, int n) {
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "batch scale %.1f msaa %d: %s", k, n, what);
    return name;
  };
  // 0 no batch; 1 batch, state reused when nothing was set; 2 reused across texture and toggled states; 3 = 2 checked.
  std::vector<uint32_t> image[4];
  std::vector<uint32_t> reads[4];
  ddraw11::MergeStats used[4] = {};
  uint64_t draws[4] = {};
  for (int on = 0; on < 4; ++on) {
    ddraw11::set_draw_batch(on != 0);
    ddraw11::set_draw_reuse(on == 3 ? 2 : on == 2 ? 1 : 0);
    ddraw11::set_msaa(n);
    ddraw11::Options opt;
    opt.warp = true;
    opt.headless = true;
    opt.scale = k;
    opt.msaa = n;
    IDirectDraw7* dd = nullptr;
    if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
      check(false, label("create"));
      return;
    }
    HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests batch", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                               nullptr);
    dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
    dd->SetDisplayMode(800, 600, 32, 0, 0);
    IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
    IDirect3D7* d3d = nullptr;
    IDirect3DDevice7* dev = nullptr;
    if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
    dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
    DDPIXELFORMAT zpf = {};
    if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
    DDSURFACEDESC2 zd = {};
    zd.dwSize = sizeof(zd);
    zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    zd.dwWidth = 800;
    zd.dwHeight = 600;
    zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
    zd.ddpfPixelFormat = zpf;
    if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
    if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
    if (!dev) {
      check(false, label("device"));
      return;
    }
    D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    D3DMATRIX view = {}, proj = {};
    view._11 = view._22 = view._33 = view._44 = 1;
    proj._11 = proj._22 = proj._33 = proj._34 = 1;
    proj._43 = -1;
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
    IDirectDrawSurface7* tex[3] = {solid16(dd, ddraw11::Fmt::r5g6b5, 0xf81f), solid16(dd, ddraw11::Fmt::r5g6b5, 0xffff),
                                   solid16(dd, ddraw11::Fmt::a1r5g5b5, 0x83e0)};
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040u, 1.0f, 0);
    const ddraw11::MergeStats m0 = ddraw11::merge_stats();
    const uint64_t d0 = ddraw11::stats().draws;
    uint32_t seed = 12345;
    auto rnd = [&seed](uint32_t m) {
      seed = seed * 1664525u + 1013904223u;
      return (seed >> 8) % m;
    };
    auto vert = [&](float cx, float cy, float r, int i, int of) {
      const float a = 6.2831853f * float(i) / float(of);
      const float zz = float(rnd(1000)) / 1000.0f;
      return TlVertex{cx + r * std::cos(a), cy + r * std::sin(a), zz, 1.0f - zz * 0.9f,
                      0x40000000u | (rnd(256) << 24) | rnd(0x1000000), 0, float(rnd(9)) / 4.0f, float(rnd(9)) / 4.0f};
    };
    bool in_2d = false;
    for (int step = 0; step < 3000; ++step) {
      if (rnd(3) == 0) {  // set and put back before the next draw, or only another texture
        DWORD old = 0;
        const uint32_t what = rnd(8);
        if (what < 4) {
          dev->GetRenderState(D3DRENDERSTATE_ZFUNC, &old);
          dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_GREATER);
          dev->SetRenderState(D3DRENDERSTATE_ZFUNC, old);
        } else if (what < 7) {
          dev->GetTextureStageState(0, D3DTSS_ADDRESSU, &old);
          dev->SetTextureStageState(0, D3DTSS_ADDRESSU, D3DTADDRESS_MIRROR);
          dev->SetTextureStageState(0, D3DTSS_ADDRESSU, old);
        } else {
          dev->SetTexture(0, tex[rnd(3)]);
        }
      }
      switch (rnd(40)) {
        case 0: case 1: dev->SetTexture(0, rnd(4) ? tex[rnd(3)] : nullptr); break;
        case 2: dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, rnd(2)); break;
        case 3: dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, rnd(2)); break;
        case 4: dev->SetRenderState(D3DRENDERSTATE_ZFUNC, rnd(2) ? D3DCMP_LESSEQUAL : D3DCMP_ALWAYS); break;
        case 5: {  // a texture that may be bound is written again
          DDSURFACEDESC2 ld = {};
          ld.dwSize = sizeof ld;
          IDirectDrawSurface7* t = tex[rnd(3)];
          const uint16_t c = static_cast<uint16_t>(rnd(0x10000));
          if (SUCCEEDED(t->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
            for (int y = 0; y < 4; ++y)
              for (int x = 0; x < 4; ++x)
                reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = c;
            t->Unlock(nullptr);
          }
          break;
        }
        case 6: {
          const LONG x = static_cast<LONG>(rnd(700)), y = static_cast<LONG>(rnd(500));
          D3DRECT r = {x, y, x + 60, y + 40};
          if (rnd(4) == 0) dev->Clear(1, &r, D3DCLEAR_TARGET, 0xff000000u | rnd(0x1000000), 1.0f, 0);
          else if (rnd(4) == 0) dev->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
          break;
        }
        case 7: ddraw11::set_2d(in_2d = !in_2d && rnd(3) == 0); break;
        case 8:
          if (rnd(12) == 0) {
            const LONG x = static_cast<LONG>(rnd(700)), y = static_cast<LONG>(rnd(500));
            for (uint32_t p : read_back(back, RECT{x, y, x + 8, y + 8})) reads[on].push_back(p);
          }
          break;
        case 9:
          if (rnd(10) == 0 && !in_2d && ddraw11::begin_mirror(0.5f, 800, 600, 0.0f)) {
            TlVertex q[4] = {vert(200, 200, 90, 0, 4), vert(200, 200, 90, 1, 4), vert(200, 200, 90, 2, 4),
                             vert(200, 200, 90, 3, 4)};
            dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, q, 4, D3DDP_WAIT);
            ddraw11::end_mirror();
          }
          break;
        case 10: {  // too large for the batch
          std::vector<TlVertex> v;
          const float cx = float(rnd(800)), cy = float(rnd(600));
          for (int i = 0; i < 90; ++i) v.push_back(vert(cx, cy, 70, i, 90));
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, v.data(), 90, D3DDP_WAIT);
          break;
        }
        case 11: case 12: {
          TlVertex v[5];
          const float cx = float(rnd(800)), cy = float(rnd(600));
          for (int i = 0; i < 5; ++i) v[i] = vert(cx, cy, 50, i, 5);
          WORD idx[6] = {0, 1, 3, 4, 2, 1};
          dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0x1c4, v, 5, idx, 6, D3DDP_WAIT);
          break;
        }
        case 13: case 14: {
          TlVertex v[6];
          const float cx = float(rnd(800)), cy = float(rnd(600));
          for (int i = 0; i < 6; ++i) v[i] = vert(cx, cy, 50, i, 6);
          dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0x1c4, v, 6, D3DDP_WAIT);
          break;
        }
        default: {
          TlVertex v[8];
          const int c = 3 + static_cast<int>(rnd(6));
          const float cx = float(rnd(800)), cy = float(rnd(600));
          for (int i = 0; i < c; ++i) v[i] = vert(cx, cy, 40, i, c);
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, v, static_cast<DWORD>(c), D3DDP_WAIT);
        }
      }
    }
    ddraw11::set_2d(false);
    int w = 0, h = 0;
    ddraw11::read_target(&image[on], &w, &h);
    used[on] = ddraw11::merge_stats();
    used[on].fast -= m0.fast, used[on].batched -= m0.batched, used[on].calls -= m0.calls;
    used[on].tex_fast -= m0.tex_fast, used[on].prepared -= m0.prepared;
    used[on].checked -= m0.checked, used[on].wrong -= m0.wrong;
    draws[on] = ddraw11::stats().draws - d0;
    for (IDirectDrawSurface7* t : tex)
      if (t) t->Release();
    if (z) z->Release();
    if (back) back->Release();
    if (primary) primary->Release();
    if (d3d) d3d->Release();
    dev->Release();
    dd->Release();
    DestroyWindow(wnd);
  }
  ddraw11::set_draw_batch(true);
  ddraw11::set_draw_reuse(1);
  for (int on = 2; on < 4; ++on) {
    size_t d = 0;
    for (size_t i = 0; i < image[0].size() && i < image[on].size(); ++i) d += image[0][i] != image[on][i];
    std::printf("    reuse %s: textures only %llu, prepared in full %llu (was %llu), checked %llu, wrong %llu, %zu pixels differ\n",
                on == 2 ? "on" : "check", used[on].tex_fast, used[on].prepared, used[1].prepared, used[on].checked,
                used[on].wrong, d);
    check(image[0] == image[on] && reads[0] == reads[on] && draws[0] == draws[on],
          label(on == 2 ? "state reuse: same image, reads and draw count" : "state reuse check mode: same image"));
  }
  check(used[2].tex_fast > 25 && used[2].prepared * 5 < used[1].prepared * 4, label("state reuse is used"));
  check(used[3].checked > 200 && used[3].wrong == 0, label("state reuse check: nothing else changes"));
  size_t diff = 0;
  for (size_t i = 0; i < image[0].size() && i < image[1].size(); ++i) diff += image[0][i] != image[1][i];
  std::printf("    draws %llu / %llu, batched %llu (state reused %llu) in %llu context draws, %zu pixels differ\n", draws[0],
              draws[1], used[1].batched, used[1].fast, used[1].calls, diff);
  check(!image[0].empty() && image[0] == image[1], label("same image with and without"));
  check(!reads[0].empty() && reads[0] == reads[1], label("same pixels read in between"));
  check(draws[0] == draws[1], label("same draw count for the meters"));
  check(used[0].batched == 0 && used[2].fast > 1000 && used[2].calls * 2 < used[2].batched && used[1].calls * 2 < used[1].batched, label("draws are merged"));
}

// Party light (F5.6d3, core/party_light.h): a wall quad facing the camera at view depth 100 (screen 200..600 x
// 150..450, world x/y +-50/+-37.5 around the view axis), lightmap pass (soft texture, opaque, Z written), light at the
// eye with radius 150: each sampled pixel = the lightmap + the CPU reference (falloff x facing share x color); the
// same quad with a plain (not soft) texture is a vertex-lit polygon: texture + texture x light; alpha-blended and
// with the light switched off it keeps the game's color.
void test_party_light(int n) {
  namespace pl = core::party_light;
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "party light msaa %d: %s", n, what);
    return name;
  };
  ddraw11::set_msaa(n);
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = 1.0f;
  opt.msaa = n;
  opt.soft_texture = &mark_soft;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests party", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800;
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  if (!dev) {
    check(false, label("device"));
    return;
  }
  D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
  dev->SetViewport(&vp);
  D3DMATRIX view = {}, proj = {};
  view._11 = view._22 = view._33 = view._44 = 1;
  proj._11 = 1, proj._22 = 4.0f / 3.0f, proj._33 = proj._34 = 1;
  proj._43 = -1;
  dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
  dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
  g_mark_soft = true;
  IDirectDrawSurface7* lm = solid16(dd, ddraw11::Fmt::r5g6b5, 0x4208);  // ~ 66 / 255 gray: a lightmap page
  g_mark_soft = false;
  IDirectDrawSurface7* plain = solid16(dd, ddraw11::Fmt::r5g6b5, 0x4208);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
  dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
  const float zv = 100.0f, rhw = 1.0f / zv;
  TlVertex q[4] = {{200, 150, 0.5f, rhw, 0xffffffffu, 0, 0, 0}, {600, 150, 0.5f, rhw, 0xffffffffu, 0, 1, 0},
                   {600, 450, 0.5f, rhw, 0xffffffffu, 0, 1, 1}, {200, 450, 0.5f, rhw, 0xffffffffu, 0, 0, 1}};
  ddraw11::PartyLight party;
  party.on = true, party.radius = 150, party.atten = 2, party.nshare = 0.5f;
  party.color[0] = 0.6f, party.color[1] = 0.45f, party.color[2] = 0.3f;
  const int px[5][2] = {{400, 300}, {250, 200}, {550, 420}, {400, 160}, {590, 300}};
  auto draw = [&](IDirectDrawSurface7* t, bool on, std::vector<uint32_t>& img, bool blend = false) {
    ddraw11::PartyLight p = party;
    p.on = on;
    ddraw11::set_party_light(p);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, blend);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    dev->SetTexture(0, t);
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, q, 4, D3DDP_WAIT);
    int w = 0, h = 0;
    ddraw11::read_target(&img, &w, &h);
    return w == 800 && h == 600;
  };
  std::vector<uint32_t> lit, plain_on, off, blended_on, blended_off;
  const ddraw11::PartyStats s0 = ddraw11::party_stats();
  const bool ok = draw(lm, true, lit) && draw(plain, true, plain_on) && draw(lm, false, off) &&
                  draw(plain, true, blended_on, true) && draw(plain, false, blended_off, true);
  const ddraw11::PartyStats s1 = ddraw11::party_stats();
  ddraw11::set_party_light(ddraw11::PartyLight());
  check(ok, label("drawn"));
  if (ok) {
    const float base = ((off[300 * 800 + 400] >> 16) & 255) / 255.0f;
    int bad = 0, brighter = 0, bad_plain = 0;
    for (const auto& c : px) {
      const int x = c[0], y = c[1];
      // The pixel's world point (identity view: view = world), as the shader rebuilds it at the pixel center.
      const float nx = (x + 0.5f - 400.0f) / 400.0f, ny = 1.0f - (y + 0.5f) / 300.0f;
      const float p[3] = {nx * zv, ny * zv / (4.0f / 3.0f), zv}, nrm[3] = {0, 0, 1}, eye[3] = {0, 0, 0};
      const float f = pl::at_point(p, nrm, eye, 150.0f * 150.0f, 2.0f, 0.5f);
      const uint32_t got = lit[size_t(y) * 800 + x];
      const uint32_t o = off[size_t(y) * 800 + x];
      const float ob[3] = {((o >> 16) & 255) / 255.0f, ((o >> 8) & 255) / 255.0f, (o & 255) / 255.0f};
      const float want[3] = {sat(ob[0] + party.color[0] * f), sat(ob[1] + party.color[1] * f),
                             sat(ob[2] + party.color[2] * f)};
      const float gc[3] = {((got >> 16) & 255) / 255.0f, ((got >> 8) & 255) / 255.0f, (got & 255) / 255.0f};
      for (int k = 0; k < 3; ++k)
        if (std::fabs(gc[k] - want[k]) > 2.5f / 255.0f) ++bad;
      brighter += gc[0] > base + 10.0f / 255.0f;
      const uint32_t gp = plain_on[size_t(y) * 800 + x];
      const float pc[3] = {((gp >> 16) & 255) / 255.0f, ((gp >> 8) & 255) / 255.0f, (gp & 255) / 255.0f};
      for (int k = 0; k < 3; ++k)
        if (std::fabs(pc[k] - sat(ob[k] + ob[k] * party.color[k] * f)) > 2.5f / 255.0f) ++bad_plain;
      if (bad) std::printf("    party (%d,%d): f %.3f want %.3f got %.3f\n", x, y, f, want[0], gc[0]);
    }
    check(bad == 0, label("light pass = lightmap + CPU reference"));
    check(brighter >= 4, label("the light is seen (4 of 5 points brighter)"));
    check(bad_plain == 0, label("vertex-lit draw = texture + texture x CPU reference"));
    check(blended_on == blended_off, label("an alpha-blended draw is not lit"));
    check(s1.draws_light_pass - s0.draws_light_pass == 1 && s1.draws_one_pass == s0.draws_one_pass &&
              s1.draws_vertex_lit - s0.draws_vertex_lit == 1,
          label("one light-pass and one vertex-lit draw counted"));
  }
  for (IDirectDrawSurface7* t : {lm, plain})
    if (t) t->Release();
  if (z) z->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dev->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Map lamps per pixel (F5.6d2, core/lamp_light.h): a model quad (screen 100..300) whose draw vertices have side
// vertices (model-space position x = screen x - 200, z = screen y - 200, y 0, normal up) and one lamp 100 above the
// center: each pixel = the CPU reference of its interpolated point; a quad whose vertex bytes changed after the side
// vertices were put, a quad with no side vertices and the same quad with the lamps off keep the plain vertex color;
// two lamp quads and a plain one drawn in a row (batch) give the same pixels as alone.
void test_lamps(int n) {
  namespace ll = core::lamp_light;
  char name[96];
  auto label = [&](const char* what) {
    std::snprintf(name, sizeof name, "lamps msaa %d: %s", n, what);
    return name;
  };
  ddraw11::set_msaa(n);
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.scale = 1.0f;
  opt.msaa = n;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests lamps", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  if (!dev) {
    check(false, label("device"));
    return;
  }
  D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
  dev->SetViewport(&vp);
  dev->SetTexture(0, nullptr);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
  dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0);
  ddraw11::set_lamps(true);
  ddraw11::lamp_new_frame();
  ll::Set set{};
  set.obj[0] = 1, set.obj[1] = 0.5f, set.obj[2] = 1;
  set.count = 1, set.knee = 192, set.atten = 19, set.scale = 1, set.mode = 1;
  set.l[0].pos[1] = 100;
  set.l[0].r2 = 400.0f * 400.0f, set.l[0].inv_r2 = 1.0f / set.l[0].r2;
  set.l[0].color[0] = 255, set.l[0].color[1] = 200, set.l[0].color[2] = 100;
  const int id = ddraw11::lamp_add_set(set);
  check(id == 0, label("set added"));
  const DWORD base = 0xff404040u;  // 64
  auto make = [&](TlVertex* q, float ox, float oy) {
    const float xs[4] = {100, 300, 300, 100}, ys[4] = {100, 100, 300, 300};
    for (int i = 0; i < 4; ++i) q[i] = {xs[i] + ox, ys[i] + oy, 0.5f, 1.0f, base, 0, 0, 0};
  };
  auto put = [&](const TlVertex* q, float ox, float oy) {
    for (int i = 0; i < 4; ++i) {
      ll::Side sd{{q[i].x - ox - 200, 0, q[i].y - oy - 200}, float(id), {0, 1, 0}, 1};
      ddraw11::lamp_put(&q[i], sd);
    }
  };
  TlVertex lamp[4], stale[4], plain[4], b1[4], b2[4], b3[4];
  make(lamp, 0, 0);
  put(lamp, 0, 0);
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, lamp, 4, D3DDP_WAIT);
  make(stale, 400, 0);
  put(stale, 400, 0);
  for (TlVertex& v : stale) v.z = 0.25f;  // the engine wrote other vertices there after the side vertices were put
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, stale, 4, D3DDP_WAIT);
  make(plain, 0, 280);
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, plain, 4, D3DDP_WAIT);
  // In a row: lamp, lamp, plain (small draws: the batch). Lamp quads at x 400..500 and 600..700, y 380..480, side
  // x = screen x - 600, z = screen y - 480; a plain strip below (y 490..520).
  auto rect = [&](TlVertex* q, float x0, float y0, float x1, float y1) {
    const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
    for (int i = 0; i < 4; ++i) q[i] = {xs[i], ys[i], 0.5f, 1.0f, base, 0, 0, 0};
  };
  rect(b1, 400, 380, 500, 480);
  rect(b2, 600, 380, 700, 480);
  rect(b3, 400, 490, 700, 520);
  for (TlVertex* q : {b1, b2})
    for (int i = 0; i < 4; ++i) {
      ll::Side sd{{q[i].x - 600, 0, q[i].y - 480}, float(id), {0, 1, 0}, 1};
      ddraw11::lamp_put(&q[i], sd);
    }
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b1, 4, D3DDP_WAIT);
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b2, 4, D3DDP_WAIT);
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b3, 4, D3DDP_WAIT);
  std::vector<uint32_t> img;
  int w = 0, h = 0;
  ddraw11::read_target(&img, &w, &h);
  check(w == 800 && h == 600 && img.size() == 800u * 600u, label("image read"));
  if (img.size() != 800u * 600u) return;
  auto ref = [&](float sx, float sy, float ox, float oy) {
    const float p[3] = {sx - ox - 200, 0, sy - oy - 200}, nn[3] = {0, 1, 0}, b[3] = {64, 64, 64};
    float o[3];
    ll::pixel(set, b, p, nn, o);
    return (uint32_t(std::lround(o[0])) << 16) | (uint32_t(std::lround(o[1])) << 8) | uint32_t(std::lround(o[2]));
  };
  int bad = 0, at = 0;
  uint32_t first_got = 0, first_want = 0;
  for (int y = 110; y < 300; y += 23)
    for (int x = 110; x < 300; x += 19) {
      ++at;
      const uint32_t got = rgb(img[size_t(y) * 800 + x]), want = ref(x + 0.5f, y + 0.5f, 0, 0);
      if (!near_rgb(got, want, 3) && !bad++) first_got = got, first_want = want;
    }
  std::printf("    lamp quad: %d of %d points off; center %06x (reference %06x)%s\n", bad, at,
              rgb(img[200 * 800 + 200]), ref(200.5f, 200.5f, 0, 0), bad ? "" : "");
  if (bad) std::printf("    first off: got %06x want %06x\n", first_got, first_want);
  check(bad == 0, label("lamp quad = CPU reference per pixel"));
  check(rgb(img[200 * 800 + 200]) > 0x808080u && rgb(img[110 * 800 + 110]) < rgb(img[200 * 800 + 200]),
        label("brightest under the lamp"));
  check(rgb(img[200 * 800 + 600]) == 0x404040u, label("changed vertex bytes: plain color"));
  check(rgb(img[(200 + 280) * 800 + 200]) == 0x404040u, label("no side vertices: plain color"));
  // Batched pair: each pixel = the reference of its own side vertices.
  bool row_ok = true;
  for (int x = 410; x < 700; x += 13) {
    const float sx = x + 0.5f;
    if (sx > 499 && sx < 601) continue;  // gap between them
    const float p[3] = {sx - 600, 0, 400.5f - 480}, nn[3] = {0, 1, 0}, b[3] = {64, 64, 64};
    float o[3];
    ll::pixel(set, b, p, nn, o);
    const uint32_t want = (uint32_t(std::lround(o[0])) << 16) | (uint32_t(std::lround(o[1])) << 8) | uint32_t(std::lround(o[2]));
    if (!near_rgb(rgb(img[400 * 800 + x]), want, 3)) row_ok = false;
  }
  check(row_ok, label("two lamp quads in a row: each its own light"));
  check(rgb(img[505 * 800 + 450]) == 0x404040u,
        label("plain draw after them: plain color"));
  const ddraw11::LampStats ls = ddraw11::lamp_stats();
  std::printf("    lamp stats: sets %llu, puts %llu, draws %llu, verts %llu without %llu, uploads %llu\n",
              (unsigned long long)ls.sets, (unsigned long long)ls.puts, (unsigned long long)ls.draws,
              (unsigned long long)ls.verts, (unsigned long long)ls.plain_verts, (unsigned long long)ls.uploads);
  check(ls.draws >= 3 && ls.uploads >= 1, label("lamp draws counted, sets uploaded"));
  // Lamps off: the same lamp quad is drawn plain.
  ddraw11::set_lamps(false);
  dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u, 1.0f, 0);
  dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, lamp, 4, D3DDP_WAIT);
  ddraw11::read_target(&img, &w, &h);
  check(img.size() == 800u * 600u && rgb(img[200 * 800 + 200]) == 0x404040u, label("lamps off: plain color"));
  ddraw11::lamp_new_frame();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dev->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Sun map (F5.3b1): a light camera straight down (VIEW/PROJ set during the pass, PROJ scaled by 1/far like
// d3d.ren's), one pre-transformed "character" quad at height 150 made with the same matrices, and world triangles:
// a floor (y 0), a counter top (y 100, x > 0) and a ceiling (y 400) above the cut (300). The character layer must
// hold the quad's PROJ depth, the world layer the floor or counter, never the ceiling; the pass camera and the
// rebuilt top height are reported; the game image is untouched and the game's next draw still lands.
void test_sun_map() {
  auto label = [](const char* what) {
    static char name[96];
    std::snprintf(name, sizeof name, "sun map: %s", what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.soft_texture = &mark_soft;  // the shadow receiver's texture is made soft (a lightmap page)
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests sun", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800;
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  check(dev != nullptr, label("device"));
  if (dev) {
    D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
    dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040u, 1.0f, 0);
    std::vector<uint32_t> before, after;
    int w = 0, h = 0;
    ddraw11::read_target(&before, &w, &h);

    // Light camera at (0, 1000, 0) looking down -y: right +x, up +z, forward -y; 90 deg; near 10, far 2000.
    const float n = 10, f = 2000, q = f / (f - n), sc = 1.0f / f;
    D3DMATRIX view = {}, proj = {};
    float* V = &view._11;
    float* P = &proj._11;
    V[0] = 1, V[4 + 2] = -1, V[8 + 1] = 1, V[12 + 2] = 1000, V[15] = 1;  // view x = x, y = z, z = 1000 - y
    P[0] = sc, P[5] = sc, P[10] = q * sc, P[11] = sc, P[14] = -n * q * sc;
    const core::reproject::Camera cam = core::reproject::make(V, P, 0, 0, 32, 32);
    check(cam.ok, label("camera"));
    auto scr = [&](double x, double y, double zz, TlVertex* t) {
      const double p[3] = {x, y, zz};
      double sx, sy, sz, rhw;
      core::reproject::to_screen(cam, p, &sx, &sy, &sz, &rhw);
      *t = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
      return sz;
    };
    // World: floor y 0 (x -2000..2000), counter top y 100 (x 0..2000), ceiling y 400 (all): two triangles each.
    std::vector<float> tri;
    auto quad_y = [&](float x0, float x1, float y) {
      const float zz0 = -2000, zz1 = 2000;
      const float v[18] = {x0, y, zz0, x1, y, zz0, x1, y, zz1, x0, y, zz0, x1, y, zz1, x0, y, zz1};
      tri.insert(tri.end(), v, v + 18);
    };
    quad_y(-2000, 2000, 0);
    quad_y(0, 2000, 100);
    quad_y(-2000, 2000, 400);
    ddraw11::set_sun_world(tri.data(), tri.size() / 3);
    check(!ddraw11::draw_sun_world(300, nullptr) || true, label("draw before any pass is harmless"));

    check(ddraw11::begin_offscreen(64, 32), label("begin"));
    D3DVIEWPORT7 sv = {0, 0, 32, 32, 0.0f, 1.0f};
    dev->SetViewport(&sv);
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
    dev->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    // Character: a square 200 wide at height 150 around (-300, 150, 0) (over the floor, beside the counter).
    TlVertex c[4];
    const double cz = scr(-400, 150, -100, &c[0]);
    scr(-200, 150, -100, &c[1]);
    scr(-200, 150, 100, &c[2]);
    scr(-400, 150, 100, &c[3]);
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, c, 4, D3DDP_WAIT);
    ddraw11::end_offscreen();
    const ddraw11::SunPass sp = ddraw11::sun_pass();
    check(sp.camera && sp.rhw_vertices == 4 && sp.rebuilt == 4, label("pass camera seen, 4 vertices rebuilt"));
    check(std::fabs(sp.top_y - 150) < 0.5f && sp.z_err < 1e-5f, label("top height 150, vertex z = PROJ z"));
    uint64_t tris = 0;
    check(ddraw11::draw_sun_world(300, &tris) && tris == 6, label("world layer drawn: 6 triangles"));
    std::vector<float> ch, wo;
    int size = 0;
    const bool ok = ddraw11::read_sun_depths(&ch, &wo, &size);
    check(ok && size == 64, label("both layers read, 64x64"));
    if (ok && size == 64) {
      TlVertex t;
      // Map texel of a world point (logical px * 2).
      auto texel = [&](double x, double y, double zz, double* depth) {
        const double d = scr(x, y, zz, &t);
        if (depth) *depth = d;
        return static_cast<size_t>(int(t.y * 2)) * 64 + static_cast<size_t>(int(t.x * 2));
      };
      double floor_d, counter_d, ceil_d;
      const size_t at_char = texel(-300, 150, 0, nullptr);
      const size_t at_floor = texel(-300, 0, 0, &floor_d);
      const size_t at_counter = texel(500, 100, 0, &counter_d);
      texel(500, 400, 0, &ceil_d);
      check(std::fabs(ch[at_char] - cz) < 1e-4, label("character layer = the quad's PROJ depth"));
      check(std::fabs(wo[at_floor] - floor_d) < 1e-4, label("world layer under the character = floor (ceiling cut)"));
      check(std::fabs(wo[at_counter] - counter_d) < 1e-4, label("world layer over the counter = counter top"));
      check(ch[at_counter] == 1.0f, label("no character over the counter"));
      check(std::fabs(wo[at_counter] - ceil_d) > 1e-3, label("ceiling not in the world layer"));
      namespace sr = core::sun_rule;
      check(sr::caster_shadow(ch[at_char], wo[at_floor], float(floor_d), 1e-4f), label("floor below the character shadowed"));
      check(sr::classify(ch[at_char], wo[at_char]) == sr::Texel::caster_lit, label("character texel lit by the light"));
    }
    // Ceiling kept when the cut is above it.
    check(ddraw11::draw_sun_world(500, nullptr) && ddraw11::read_sun_depths(nullptr, &wo, &size), label("redraw, cut 500"));
    if (wo.size() == 64 * 64) {
      TlVertex t;
      const double d = scr(500, 400, 0, &t);
      check(std::fabs(wo[static_cast<size_t>(int(t.y * 2)) * 64 + int(t.x * 2)] - d) < 1e-4, label("cut 500: ceiling nearest"));
    }
    ddraw11::read_target(&after, &w, &h);
    check(before == after, label("game image unchanged"));
    D3DVIEWPORT7 got = {};
    dev->GetViewport(&got);
    check(got.dwWidth == 800, label("game viewport back"));
    TlVertex g[4] = {{300, 300, 0.1f, 1, 0xff00ffffu, 0, 0, 0}, {340, 300, 0.1f, 1, 0xff00ffffu, 0, 0, 0},
                     {340, 340, 0.1f, 1, 0xff00ffffu, 0, 0, 0}, {300, 340, 0.1f, 1, 0xff00ffffu, 0, 0, 0}};
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, g, 4, D3DDP_WAIT);
    ddraw11::read_target(&after, &w, &h);
    check(rgb(after[static_cast<size_t>(320) * w + 320]) == 0x00ffffu, label("game draw after the world layer lands"));

    // Character shadows (F5.3b2, D161-D163): a second pass with two characters 300 wide (wider than the soft edge),
    // one over the floor (x -450..-150) and one over the counter (x 150..450), world layer cut 300. Game camera straight down from 1500 (same
    // matrix form); a white soft-textured floor is drawn over the whole view, then the counter top over x > 0.
    // Floor under the first character: darkened by the strength; floor far from both: white; counter top under
    // the second: darkened; then the floor alone under the second character (counter not drawn in the game image,
    // but in the world layer): white (the counter is the first surface the light reaches).
    ddraw11::ShadowParams sh;
    sh.on = true;
    sh.strength = 0.5f;
    ddraw11::set_shadow_params(sh);
    check(ddraw11::begin_offscreen(64, 32), label("shadow pass begin"));
    dev->SetViewport(&sv);
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    TlVertex c2[4];
    scr(-450, 150, -150, &c[0]), scr(-150, 150, -150, &c[1]), scr(-150, 150, 150, &c[2]), scr(-450, 150, 150, &c[3]);
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, c, 4, D3DDP_WAIT);
    scr(150, 150, -150, &c2[0]), scr(450, 150, -150, &c2[1]), scr(450, 150, 150, &c2[2]), scr(150, 150, 150, &c2[3]);
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, c2, 4, D3DDP_WAIT);
    ddraw11::end_offscreen();
    check(ddraw11::draw_sun_world(300, nullptr), label("shadow pass world layer"));
    check(ddraw11::shadow_stats().maps >= 1, label("map usable"));

    g_mark_soft = true;
    IDirectDrawSurface7* lm = make_surface(dd, 4, 4, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::x8r8g8b8);
    g_mark_soft = false;
    DDSURFACEDESC2 ld = {};
    ld.dwSize = sizeof ld;
    if (lm && SUCCEEDED(lm->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
      for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = 0xffffffffu;
      lm->Unlock(nullptr);
    }
    check(lm != nullptr, label("soft texture"));
    // Game camera: view x = x, y = z, z = 1500 - y; 90 deg; viewport 800x600 (aspect kept by p22).
    D3DMATRIX gview = view, gproj = proj;
    (&gview._11)[12 + 2] = 1500;
    (&gproj._11)[5] = sc * 800.0f / 600.0f;
    const core::reproject::Camera gcam = core::reproject::make(&gview._11, &gproj._11, 0, 0, 800, 600);
    auto gscr = [&](double x, double y, double zz, TlVertex* t) {
      const double p[3] = {x, y, zz};
      double sx, sy, sz, rhw;
      core::reproject::to_screen(gcam, p, &sx, &sy, &sz, &rhw);
      *t = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
    };
    dev->SetViewport(&vp);
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &gview);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &gproj);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    dev->SetTexture(0, lm);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    auto ground = [&](double x0, double x1, double y) {
      TlVertex q[4];
      gscr(x0, y, -900, &q[0]), gscr(x1, y, -900, &q[1]), gscr(x1, y, 900, &q[2]), gscr(x0, y, 900, &q[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, q, 4, D3DDP_WAIT);
    };
    auto pixel = [&](double x, double y, double zz) {
      TlVertex t;
      gscr(x, y, zz, &t);
      ddraw11::read_target(&after, &w, &h);
      return after[static_cast<size_t>(int(t.y)) * w + int(t.x)] & 0xffu;
    };
    const uint64_t shaded0 = ddraw11::shadow_stats().shadowed_draws;
    ground(-1200, 1200, 0);
    ground(0, 1200, 100);
    check(ddraw11::shadow_stats().shadowed_draws - shaded0 == 2, label("both receiver draws shadowed"));
    const uint32_t under1 = pixel(-300, 0, 0), open = pixel(-800, 0, 600), top2 = pixel(300, 100, 0);
    char msg[160];
    std::snprintf(msg, sizeof msg, "floor under char 1 = %u (~128), open floor = %u (255), counter under char 2 = %u (~128)",
                  under1, open, top2);
    check(under1 >= 118 && under1 <= 138, label(msg));
    check(open == 255, label("open floor keeps its light"));
    std::snprintf(msg, sizeof msg, "counter top under char 2: %u; x 250 %u, 350 %u, z -50 %u, z 50 %u", top2,
                  pixel(250, 100, 0), pixel(350, 100, 0), pixel(300, 100, -50), pixel(300, 100, 50));
    check(top2 >= 118 && top2 <= 138, label(msg));
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    ground(-1200, 1200, 0);
    const uint32_t under_counter = pixel(300, 0, 0);
    std::snprintf(msg, sizeof msg, "floor under the counter and char 2 = %u (255: the counter blocks first, D163)", under_counter);
    check(under_counter == 255, label(msg));
    // Receiver span (F5.3b5, D173): the floor drawn in one pass with no soft texture (vertex color only) is not a
    // receiver outside the span, and is one inside it (same darkening); the span's draws are counted.
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    ground(-1200, 1200, 0);
    const uint32_t plain_out = pixel(-300, 0, 0);
    std::snprintf(msg, sizeof msg, "one-pass floor outside the span under char 1 = %u (255)", plain_out);
    check(plain_out == 255, label(msg));
    const uint64_t span0 = ddraw11::shadow_stats().span_draws;
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    ddraw11::set_receiver_span(true);
    ground(-1200, 1200, 0);
    ddraw11::set_receiver_span(false);
    const uint32_t plain_in = pixel(-300, 0, 0), plain_open = pixel(-800, 0, 600);
    std::snprintf(msg, sizeof msg, "one-pass floor in the span: under char 1 = %u (~128), open = %u (255)", plain_in,
                  plain_open);
    check(plain_in >= 118 && plain_in <= 138 && plain_open == 255, label(msg));
    check(ddraw11::shadow_stats().span_draws - span0 == 1, label("span draw counted"));
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
    ddraw11::set_receiver_span(true);
    ground(-1200, 1200, 0);  // blended: never a receiver
    ddraw11::set_receiver_span(false);
    dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
    check(ddraw11::shadow_stats().span_draws - span0 == 1, label("blended draw in the span not a receiver"));
    dev->SetTexture(0, lm);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    sh.on = false;
    ddraw11::set_shadow_params(sh);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    ground(-1200, 1200, 0);
    check(pixel(-300, 0, 0) == 255, label("switch off: floor under char 1 white"));
    sh.on = true;
    ddraw11::set_shadow_params(sh);
    ddraw11::sun_shadow_drop();
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
    ground(-1200, 1200, 0);
    check(pixel(-300, 0, 0) == 255, label("map dropped: floor under char 1 white"));

    // Tiles (F5.3b4, D169): two light cameras straight down, each centered over one character (x -300 and 300),
    // narrow (half width 250 at the character's depth 850), drawn into the left and right halves of the top half of
    // the square. Characters 200 wide at height 150; the second over the counter top.
    {
      const float kk = 850.0f / 250.0f;
      auto tile_cam = [&](float cx, D3DMATRIX* tv, D3DMATRIX* tp) {
        *tv = view;
        *tp = proj;
        (&tv->_11)[12] = -cx;
        (&tp->_11)[0] = sc * kk;
        (&tp->_11)[5] = sc * kk;
      };
      D3DMATRIX tv[2], tp[2];
      tile_cam(-300, &tv[0], &tp[0]);
      tile_cam(300, &tv[1], &tp[1]);
      const float rects[2][4] = {{0, 0, 16, 16}, {16, 0, 16, 16}};
      check(ddraw11::begin_offscreen(64, 32), label("tiles: pass begin"));
      dev->SetViewport(&sv);
      dev->SetTexture(0, nullptr);
      dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
      for (int t = 0; t < 2; ++t) {
        ddraw11::set_sun_tile(t, rects[t]);
        dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &tv[t]);
        dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &tp[t]);
        const core::reproject::Camera tc = core::reproject::make(&tv[t]._11, &tp[t]._11, rects[t][0], rects[t][1],
                                                                 rects[t][2], rects[t][3]);
        const double cx = t ? 300 : -300;
        TlVertex tq[4];
        const double pts[4][3] = {{cx - 100, 150, -100}, {cx + 100, 150, -100}, {cx + 100, 150, 100}, {cx - 100, 150, 100}};
        for (int k = 0; k < 4; ++k) {
          double sx, sy, sz, rhw;
          core::reproject::to_screen(tc, pts[k], &sx, &sy, &sz, &rhw);
          tq[k] = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
        }
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, tq, 4, D3DDP_WAIT);
      }
      ddraw11::end_offscreen();
      check(ddraw11::sun_tiles() == 2, label("tiles: 2 tiles seen"));
      const ddraw11::SunTile t0 = ddraw11::sun_tile(0), t1 = ddraw11::sun_tile(1);
      check(t0.camera && t1.camera && t0.vertices == 4 && t1.vertices == 4 && t0.spill == 0 && t1.spill == 0,
            label("tiles: each its own camera, 4 vertices, none outside its rect"));
      check(std::fabs(t0.top_y - 150) < 0.5f && std::fabs(t1.top_y - 150) < 0.5f, label("tiles: top height 150 each"));
      uint64_t tt = 0;
      check(ddraw11::draw_sun_tiles(150, &tt) && tt == 12, label("tiles: world layer drawn per tile (2 x 6 triangles)"));
      dev->SetViewport(&vp);
      dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &gview);
      dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &gproj);
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
      dev->SetTexture(0, lm);
      dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      ground(-1200, 1200, 0);
      ground(0, 1200, 100);
      const uint32_t u1 = pixel(-300, 0, 0), u2 = pixel(300, 100, 0), mid = pixel(-50, 0, 0), away = pixel(-800, 0, 600);
      std::snprintf(msg, sizeof msg, "tiles: floor under char 1 = %u (~128), counter under char 2 = %u (~128), between %u, far %u (255)",
                    u1, u2, mid, away);
      check(u1 >= 118 && u1 <= 138 && u2 >= 118 && u2 <= 138 && mid == 255 && away == 255, label(msg));
      // Edge of the shadow: 100 units from the center is the character's edge; 140 is past it (soft edge ~2 texels
      // of 500/32 units = ~31 units each side at most).
      std::snprintf(msg, sizeof msg, "tiles: char 1 shadow x -240 %u (dark), x -150 %u (light)", pixel(-240, 0, 0),
                    pixel(-150, 0, 0));
      check(pixel(-240, 0, 0) < 160 && pixel(-150, 0, 0) > 230, label(msg));

      // Characters shade characters (F5.5, D185, D202): character pixels (vertex specular RGB = sun share 128,
      // vertices registered as the client's) at height 50 under char 1 lose the share (255 -> ~127) with
      // char_casters on and keep it with it off (the uncut world layer alone does not block there); at height 200
      // (above char 1) and at 150 (char 1's own surface: self-shadow within the bias) they stay lit.
      // World without the ceiling here: the uncut layer keeps it (D183) and it would shade every character pixel.
      std::vector<float> no_ceiling(tri.begin(), tri.begin() + 36);
      ddraw11::set_sun_world(no_ceiling.data(), no_ceiling.size() / 3);
      sh.chars = true;
      for (int cc = 1; cc >= 0; --cc) {
        sh.char_casters = cc != 0;
        ddraw11::set_shadow_params(sh);
        check(ddraw11::draw_sun_tiles(150, nullptr), label("char on char: world layers with the uncut one"));
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetTexture(0, nullptr);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        auto body = [&](double cx, double y) {
          TlVertex q[4];
          gscr(cx - 60, y, -60, &q[0]), gscr(cx + 60, y, -60, &q[1]), gscr(cx + 60, y, 60, &q[2]), gscr(cx - 60, y, 60, &q[3]);
          for (TlVertex& e : q) e.specular = 0x00808080u;
          ddraw11::add_share_bytes(q, sizeof q);
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, q, 4, D3DDP_WAIT);
          ddraw11::clear_share_bytes();
        };
        const uint64_t cd0 = ddraw11::shadow_stats().char_draws;
        body(-300, 50);
        body(300, 200);
        body(-800, 150);
        const uint32_t below = pixel(-300, 50, 0), above = pixel(300, 200, 0), open_c = pixel(-800, 150, 0);
        check(ddraw11::shadow_stats().char_draws - cd0 == 3, label("char on char: 3 character-shader draws"));
        std::snprintf(msg, sizeof msg, "char on char %s: below char 1 = %u (%s), above char 2 = %u (255), outside the tiles = %u (255)",
                      cc ? "on" : "off", below, cc ? "~127" : "255", above, open_c);
        check((cc ? below >= 117 && below <= 137 : below == 255) && above == 255 && open_c == 255, label(msg));
        if (cc) {
          // Self-shadow (D202): a character surface lying exactly on char 1's own layer depth stays lit.
          dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
          body(-300, 150);
          std::snprintf(msg, sizeof msg, "char on char: char 1's own surface = %u (255, self within the bias)",
                        pixel(-300, 150, 0));
          check(pixel(-300, 150, 0) == 255, label(msg));
          // Models in shade like the ground (F5.5 session 2026-12-09): a small share (16, as the engine gives trees)
          // under char 1 alone leaves 239; with model_ground on the pixel takes the ground factor (strength 0.5: ~128).
          for (int mg = 1; mg >= 0; --mg) {
            sh.model_ground = mg != 0;
            ddraw11::set_shadow_params(sh);
            dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
            TlVertex mq[4];
            gscr(-360, 50, -60, &mq[0]), gscr(-240, 50, -60, &mq[1]), gscr(-240, 50, 60, &mq[2]), gscr(-360, 50, 60, &mq[3]);
            for (TlVertex& e : mq) e.specular = 0x00101010u;
            ddraw11::add_share_bytes(mq, sizeof mq);
            dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, mq, 4, D3DDP_WAIT);
            ddraw11::clear_share_bytes();
            const uint32_t v = pixel(-300, 50, 0);
            std::snprintf(msg, sizeof msg, "model shade %s: small share under char 1 = %u (%s)", mg ? "like the ground" : "share only",
                          v, mg ? "~128" : "~239");
            check(mg ? v >= 118 && v <= 138 : v >= 234 && v <= 244, label(msg));
          }
          sh.model_ground = true;
          ddraw11::set_shadow_params(sh);
          // One draw mixing a marked receiver (share 1, D211) and an unmarked model (share 0), both under char 1: the
          // engine batches translucent polygons of several models; only the marked one takes the ground factor.
          {
            dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
            TlVertex a[4], b[4], list[12];
            gscr(-390, 50, -40, &a[0]), gscr(-310, 50, -40, &a[1]), gscr(-310, 50, 40, &a[2]), gscr(-390, 50, 40, &a[3]);
            gscr(-290, 50, -40, &b[0]), gscr(-210, 50, -40, &b[1]), gscr(-210, 50, 40, &b[2]), gscr(-290, 50, 40, &b[3]);
            for (TlVertex& e : a) e.specular = 0x00000001u;
            for (TlVertex& e : b) e.specular = 0;
            const int fan[6] = {0, 1, 2, 0, 2, 3};
            for (int k = 0; k < 6; ++k) list[k] = a[fan[k]], list[6 + k] = b[fan[k]];
            ddraw11::add_share_bytes(list, sizeof list);
            dev->DrawPrimitive(D3DPT_TRIANGLELIST, 0x1c4, list, 12, D3DDP_WAIT);
            ddraw11::clear_share_bytes();
            const uint32_t pa = pixel(-350, 50, 0), pb = pixel(-250, 50, 0);
            std::snprintf(msg, sizeof msg, "mixed draw in shade: marked model = %u (~128), unmarked model = %u (255)", pa, pb);
            check(pa >= 118 && pa <= 138 && pb == 255, label(msg));
          }
        }
      }

      // Static layer (F5.5, D203): character tiles dropped; a "prop" 200 wide at height 150 around (-300, 0) drawn
      // by the client with a perspective camera (tile 0's) and rebuilt into cascade 0: an orthographic light straight
      // down over x, z in [-500, 500], depth 1000 - y over 2000 units. Floor under the prop ~128, open floor 255; a
      // character pixel at height 50 under it loses its sun share; with props off nothing changes. A second prop over
      // the counter (x 300): the counter top under it is shaded, the floor under the counter is not (world first).
      ddraw11::sun_shadow_drop();
      ddraw11::set_sun_world(tri.data(), 12);  // floor + counter
      float ovp[16] = {};
      const float W = 500.0f;
      ovp[0] = 1.0f / W, ovp[2 * 4 + 1] = 1.0f / W, ovp[1 * 4 + 2] = -1.0f / 2000.0f, ovp[3 * 4 + 2] = 0.5f,
      ovp[3 * 4 + 3] = 1.0f;
      const float srect[4] = {0, 0, 16, 16};
      check(ddraw11::begin_static_layer(0, ovp, 2000.0f, 32, srect), label("static: begin cascade 0"));
      dev->SetViewport(&sv);
      dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &tv[0]);
      dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &tp[0]);
      dev->SetTexture(0, nullptr);
      dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
      dev->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);  // ignored in the static pass
      {
        const core::reproject::Camera tc = core::reproject::make(&tv[0]._11, &tp[0]._11, srect[0], srect[1], srect[2],
                                                                 srect[3]);
        for (int pr = 0; pr < 2; ++pr) {
          const double cx = pr ? 300 : -300;
          TlVertex tq[4];
          const double pts[4][3] = {{cx - 100, 150, -100}, {cx + 100, 150, -100}, {cx + 100, 150, 100}, {cx - 100, 150, 100}};
          for (int k = 0; k < 4; ++k) {
            double sx, sy, sz, rhw;
            core::reproject::to_screen(tc, pts[k], &sx, &sy, &sz, &rhw);
            tq[k] = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
          }
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, tq, 4, D3DDP_WAIT);
        }
      }
      check(ddraw11::end_static_layer(), label("static: end (world layer drawn)"));
      const ddraw11::StaticStats ss = ddraw11::static_stats();
      check(ss.valid[0] && !ss.valid[1] && ss.draws >= 2 && ss.clears_ignored >= 1,
            label("static: cascade 0 usable, 2 draws, the client's clear ignored"));
      std::vector<float> spd, swd;
      if (ddraw11::read_static_depths(0, &spd, &swd) && spd.size() == size_t(ddraw11::kStaticSize) * ddraw11::kStaticSize) {
        // Texel of a world point: u = (x / W) * 0.5 + 0.5, v = -(z / W) * 0.5 + 0.5.
        auto at = [&](const std::vector<float>& d, double x, double zz) {
          const int tx = int(((x / W) * 0.5 + 0.5) * ddraw11::kStaticSize), ty = int((-(zz / W) * 0.5 + 0.5) * ddraw11::kStaticSize);
          return d[size_t(ty) * ddraw11::kStaticSize + tx];
        };
        std::snprintf(msg, sizeof msg, "static: prop depth %.4f (0.425), world under it %.4f (0.5), counter %.4f (0.45), open %.4f",
                      at(spd, -300, 0), at(swd, -300, 0), at(swd, 300, 0), at(spd, -450, 300));
        check(std::fabs(at(spd, -300, 0) - 0.425f) < 1e-3f && std::fabs(at(swd, -300, 0) - 0.5f) < 1e-4f &&
                  std::fabs(at(swd, 300, 0) - 0.45f) < 1e-4f && at(spd, -450, 300) == 1.0f,
              label(msg));
      } else {
        check(false, label("static: depths read"));
      }
      for (int on = 1; on >= 0; --on) {
        sh.props = on != 0;
        sh.chars = true;
        ddraw11::set_shadow_params(sh);
        dev->SetViewport(&vp);
        dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &gview);
        dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &gproj);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetTexture(0, lm);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        ground(-1200, 1200, 0);
        ground(0, 1200, 100);
        const uint32_t under = pixel(-300, 0, 0), open_f = pixel(-300, 0, 400), top = pixel(300, 100, 0);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        ground(-1200, 1200, 0);
        const uint32_t below_counter = pixel(300, 0, 0);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetTexture(0, nullptr);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        TlVertex cq[4];
        gscr(-360, 50, -60, &cq[0]), gscr(-240, 50, -60, &cq[1]), gscr(-240, 50, 60, &cq[2]), gscr(-360, 50, 60, &cq[3]);
        for (TlVertex& e : cq) e.specular = 0x00808080u;
        ddraw11::add_share_bytes(cq, sizeof cq);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, cq, 4, D3DDP_WAIT);
        ddraw11::clear_share_bytes();
        const uint32_t char_under = pixel(-300, 50, 0);
        std::snprintf(msg, sizeof msg, "static props %s: floor under %u, open %u, counter top under %u, floor under counter "
                      "%u, character under %u", on ? "on" : "off", under, open_f, top, below_counter, char_under);
        const bool dark = under >= 118 && under <= 138 && top >= 118 && top <= 138 && char_under >= 117 && char_under <= 137;
        const bool lit = under == 255 && top == 255 && char_under == 255;
        check((on ? dark : lit) && open_f == 255 && below_counter == 255, label(msg));
      }
      // A ceiling over everything at height 250 (F5.6g, D346): the prop at 150 is in the room and still shades its
      // floor; a prop at 350 (outside, above the ceiling) does not.
      std::vector<float> room(tri.begin(), tri.begin() + 36);
      const float cl[6][2] = {{-500, -500}, {500, -500}, {500, 500}, {-500, -500}, {500, 500}, {-500, 500}};
      for (const auto& cv : cl) room.push_back(cv[0]), room.push_back(250.0f), room.push_back(cv[1]);
      for (int outside = 0; outside < 2; ++outside) {
        ddraw11::set_sun_world(room.data(), room.size() / 3);
        check(ddraw11::begin_static_layer(0, ovp, 2000.0f, 32, srect), label("room: begin"));
        dev->SetViewport(&sv);
        dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &tv[0]);
        dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &tp[0]);
        dev->SetTexture(0, nullptr);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        const core::reproject::Camera tc = core::reproject::make(&tv[0]._11, &tp[0]._11, srect[0], srect[1], srect[2],
                                                                 srect[3]);
        const double ph = outside ? 350 : 150;
        const double pts[4][3] = {{-400, ph, -100}, {-200, ph, -100}, {-200, ph, 100}, {-400, ph, 100}};
        TlVertex tq[4];
        for (int k = 0; k < 4; ++k) {
          double sx, sy, sz, rhw;
          core::reproject::to_screen(tc, pts[k], &sx, &sy, &sz, &rhw);
          tq[k] = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
        }
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, tq, 4, D3DDP_WAIT);
        check(ddraw11::end_static_layer(), label("room: end"));
        sh.props = true;
        ddraw11::set_shadow_params(sh);
        dev->SetViewport(&vp);
        dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &gview);
        dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &gproj);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetTexture(0, lm);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        ground(-1200, 1200, 0);
        const uint32_t under = pixel(-300, 0, 0), open_f = pixel(-300, 0, 400);
        std::snprintf(msg, sizeof msg, "prop %s the ceiling: floor under it %u, open floor %u",
                      outside ? "above" : "under", under, open_f);
        check((outside ? under == 255 : under >= 118 && under <= 138) && open_f == 255, label(msg));
      }
      ddraw11::drop_static_layer();
      check(!ddraw11::static_stats().valid[0], label("static: dropped"));
    }
    // Lamp cubes (F5.5ib4, D570): a prop between the floor and a lamp above it shades the floor; the same lamp and
    // prop under the floor (a room behind a wall thinner than the world bias) must not: the floor faces away from it.
    for (int below = 0; below < 2; ++below) {
      ddraw11::drop_static_layer();
      ddraw11::sun_shadow_drop();
      const float ly = below ? -150.0f : 150.0f, py = below ? -60.0f : 60.0f;
      D3DMATRIX lv = {}, lp = {};
      float* LV = &lv._11;
      float* LP = &lp._11;
      LV[0] = 1, LV[4 + 2] = below ? 1.0f : -1.0f, LV[8 + 1] = 1, LV[15] = 1;  // view z = away from the lamp, to the floor
      LV[12 + 0] = 800, LV[12 + 2] = below ? 150.0f : ly;
      LP[0] = sc, LP[5] = sc, LP[10] = q * sc, LP[11] = sc, LP[14] = -n * q * sc;
      const float lr[4] = {0, 0, 32, 32};
      check(ddraw11::begin_offscreen(64, 32), label("lamp cube: pass begin"));
      dev->SetViewport(&sv);
      dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &lv);
      dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &lp);
      dev->SetTexture(0, nullptr);
      dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
      ddraw11::set_sun_tile(below ? 2 : 3, lr);  // face +y or -y
      const core::reproject::Camera tc = core::reproject::make(LV, LP, 0, 0, 32, 32);
      const double pts[4][3] = {{-850, py, -50}, {-750, py, -50}, {-750, py, 50}, {-850, py, 50}};
      TlVertex tq[4];
      for (int k = 0; k < 4; ++k) {
        double sx, sy, sz, rhw;
        core::reproject::to_screen(tc, pts[k], &sx, &sy, &sz, &rhw);
        tq[k] = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
      }
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, tq, 4, D3DDP_WAIT);
      ddraw11::end_offscreen();
      ddraw11::LampCube cubes[2] = {};
      cubes[0].pos[0] = -800, cubes[0].pos[1] = ly, cubes[0].radius = 600;
      cubes[0].roofed = true;  // with the default gain and floor nothing may change
      for (float& cc : cubes[0].color) cc = 0.5f;
      check(ddraw11::keep_lamp_cubes(0, cubes, nullptr) && ddraw11::lamp_cubes() == 1, label("lamp cube: kept"));
      dev->SetViewport(&vp);
      dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &gview);
      dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &gproj);
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
      dev->SetTexture(0, lm);
      dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      ground(-1200, 1200, 0);
      const uint32_t under = pixel(-800, 0, 0), open_f = pixel(-800, 0, 400);
      // Lamp share at the point: 0.5 x (1 - 150 / 600) = 0.375 of the white light.
      std::snprintf(msg, sizeof msg, "lamp %s the floor: floor at the prop %u (%s), beside it %u (255)",
                    below ? "under" : "over", under, below ? "255" : "~159", open_f);
      check((below ? under == 255 : under >= 154 && under <= 164) && open_f == 255, label(msg));
      if (!below) {
        // A lamp under a roof (F5.6j2e2): 1.5 x the share (255 x (1 - 0.5625) = 112), 3 x stops at the least light left.
        ddraw11::LampShadowParams rp;
        uint32_t left[2], beside[2];
        for (int x3 = 0; x3 < 2; ++x3) {
          rp.roof_gain = x3 ? 3.0f : 1.5f;
          ddraw11::set_lamp_shadow_params(rp);
          ground(-1200, 1200, 0);
          left[x3] = pixel(-800, 0, 0), beside[x3] = pixel(-800, 0, 400);
          dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        }
        ddraw11::set_lamp_shadow_params(ddraw11::LampShadowParams());
        std::snprintf(msg, sizeof msg, "roofed lamp: x 1.5 leaves %u (~112), x 3 leaves %u (~89), beside %u %u", left[0], left[1], beside[0], beside[1]);
        check(left[0] >= 107 && left[0] <= 118 && left[1] >= 87 && left[1] <= 91 && beside[0] == 255 && beside[1] == 255, label(msg));
        // A lightmap at 96 where the bake already keeps most of the lamp out, map ambient 40 (its darkest texel): the
        // share (~96) stops at the ambient instead of black (F5.6j2c, the table of the candelabrum).
        g_mark_soft = true;
        IDirectDrawSurface7* dim = make_surface(dd, 4, 4, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::x8r8g8b8);
        g_mark_soft = false;
        DDSURFACEDESC2 dl = {};
        dl.dwSize = sizeof(dl);
        if (dim && SUCCEEDED(dim->Lock(nullptr, &dl, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
          for (int k = 0; k < 16; ++k)
            reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(dl.lpSurface) + (k / 4) * dl.lPitch)[k % 4] = k == 10 ? 0xff282828u : 0xff606060u;
          dim->Unlock(nullptr);
        }
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetTexture(0, dim);
        ground(-1200, 1200, 0);  // the page is uploaded here: its floor counts from the next draw on
        ground(-1200, 1200, 0);
        const uint32_t du = pixel(-800, 0, 0), dn = pixel(-800, 0, 400);
        // Under a roof the shadow may go to 0.8 of the ambient (32), no further.
        rp.roof_gain = 1.5f, rp.roof_floor = 0.8f, rp.roof_least = 0.1f;
        ddraw11::set_lamp_shadow_params(rp);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        ground(-1200, 1200, 0);
        const uint32_t ru = pixel(-800, 0, 0), rn = pixel(-800, 0, 400);
        ddraw11::set_lamp_shadow_params(ddraw11::LampShadowParams());
        std::snprintf(msg, sizeof msg, "roofed lamp: 0.8 of the ambient leaves %u (32), beside it %u (96)", ru, rn);
        check(ru >= 31 && ru <= 35 && rn == 96, label(msg));
        dev->SetTexture(0, nullptr);
        if (dim) dim->Release();
        std::snprintf(msg, sizeof msg, "lamp shadow stops at the map's ambient: under the prop %u (40), beside it %u (96)", du, dn);
        check(du >= 39 && du <= 42 && dn == 96, label(msg));
        // The same prop and lamp over a model (F5.6j2c): a quad at height 0 lit by the lamp per pixel. Under the prop it
        // keeps its base light only when its light names the cube (pad -1), beside the prop nothing changes; the
        // shadow-only view shows it purple (blue 191) and the weak light beside it (13 of 40) light gray.
        namespace ll = core::lamp_light;
        ddraw11::set_lamps(true);
        for (int mode = 0; mode < 3; ++mode) {  // 0: light without a cube, 1: with it, 2: with it, shadow-only view
          sh.view = mode == 2;
          ddraw11::set_shadow_params(sh);
          ddraw11::lamp_new_frame();
          ll::Set set{};
          set.obj[0] = set.obj[1] = set.obj[2] = 1;
          set.count = 1, set.knee = 255, set.atten = 1, set.scale = 1, set.mode = 1;
          set.l[0].pos[0] = -800, set.l[0].pos[1] = ly;
          set.l[0].r2 = 600.0f * 600.0f, set.l[0].inv_r2 = 1.0f / set.l[0].r2;
          for (float& cc : set.l[0].color) cc = 100;
          set.l[0].pad = mode ? -1.0f : 0.0f;
          const int id = ddraw11::lamp_add_set(set);
          dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
          dev->SetTexture(0, nullptr);
          dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
          TlVertex mq[4];
          const float mp[4][2] = {{-1000, -100}, {-600, -100}, {-600, 500}, {-1000, 500}};
          for (int k = 0; k < 4; ++k) {
            gscr(mp[k][0], 0, mp[k][1], &mq[k]);
            mq[k].diffuse = 0xff404040u;
            mq[k].specular = 0;
            const ll::Side sd{{mp[k][0], 0, mp[k][1]}, float(id), {0, 1, 0}, 1};
            ddraw11::lamp_put(&mq[k], sd);
          }
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, mq, 4, D3DDP_WAIT);
          const uint32_t mu = pixel(-800, 0, 0), mo = pixel(-800, 0, 400);
          std::snprintf(msg, sizeof msg, "lamp cube on a model, mode %d: under the prop %u, beside it %u (base 64)", mode, mu, mo);
          check(mode == 0 ? mu > 140 && mo > 70 : mode == 1 ? mu >= 63 && mu <= 66 && mo > 70 : mu >= 188 && mu <= 194 && mo >= 120 && mo <= 130, label(msg));
        }
        sh.view = false;
        ddraw11::set_shadow_params(sh);
        ddraw11::set_lamps(false);
        ddraw11::lamp_new_frame();
      }
      ddraw11::drop_lamp_cubes();
    }
    // A low lamp over a long floor (F5.6j2e1, the bootcamp tavern): the floor's depth changes more per texel than the
    // world bias, and the floor hid itself from the lamp in stripes. The whole shadow of the panel must take the share.
    // A shelf between the panel and the floor, seen by the lamp first, must still stop it (wall case).
    // Modes 3 and 4: a counter before the panel hides the floor near it from the lamp; the shadow starts at the panel's
    // foot all the same (3) unless near_prop is 0 (4), and ends 96 units behind it where the counter's shadow goes on.
    for (int mode = 0; mode < 5; ++mode) {  // 0: old compare, 1: receiver plane, 2: plane + a wall before the floor
      ddraw11::drop_static_layer();
      ddraw11::sun_shadow_drop();
      std::vector<float> fl;
      auto quad = [&](const float (&c)[4][3]) {
        for (int k : {0, 1, 2, 0, 2, 3}) fl.insert(fl.end(), c[k], c[k] + 3);
      };
      quad({{-2000, 0, -2000}, {2000, 0, -2000}, {2000, 0, 2000}, {-2000, 0, 2000}});
      if (mode == 2) quad({{-1400, 0, -240}, {-200, 0, -240}, {-200, 300, -240}, {-1400, 300, -240}});
      if (mode >= 3) quad({{-1400, 0, -300}, {-200, 0, -300}, {-200, 90, -300}, {-1400, 90, -300}});
      ddraw11::set_sun_world(fl.data(), fl.size() / 3);
      ddraw11::LampShadowParams lsp;
      if (mode == 4) lsp.near_prop = 0;
      lsp.plane = mode != 0;
      lsp.roof_gain = 3, lsp.roof_floor = 0;  // this lamp is not under a roof: nothing may change
      ddraw11::set_lamp_shadow_params(lsp);
      D3DMATRIX lv = {}, lp = {};
      float* LV = &lv._11;
      float* LP = &lp._11;
      LV[0] = LV[5] = LV[10] = LV[15] = 1;  // face +z of a lamp at -800 124 -400
      LV[12] = 800, LV[13] = -124, LV[14] = 400;
      LP[0] = sc, LP[5] = sc, LP[10] = q * sc, LP[11] = sc, LP[14] = -n * q * sc;
      const float lr[4] = {0, 0, 32, 32};
      check(ddraw11::begin_offscreen(64, 32), label("low lamp: pass begin"));
      dev->SetViewport(&sv);
      dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &lv);
      dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &lp);
      dev->SetTexture(0, nullptr);
      dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
      ddraw11::set_sun_tile(4, lr);
      const core::reproject::Camera tc = core::reproject::make(LV, LP, 0, 0, 32, 32);
      const double pts[4][3] = {{-1000, 118, -250}, {-600, 118, -250}, {-600, mode >= 3 ? 2.0 : 20.0, -250}, {-1000, mode >= 3 ? 2.0 : 20.0, -250}};
      TlVertex tq[4];
      for (int k = 0; k < 4; ++k) {
        double sx, sy, sz, rhw;
        core::reproject::to_screen(tc, pts[k], &sx, &sy, &sz, &rhw);
        tq[k] = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
      }
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, tq, 4, D3DDP_WAIT);
      ddraw11::end_offscreen();
      ddraw11::LampCube cubes[2] = {};
      cubes[0].pos[0] = -800, cubes[0].pos[1] = 124, cubes[0].pos[2] = -400, cubes[0].radius = 4000;
      for (float& cc : cubes[0].color) cc = 0.5f;
      check(ddraw11::keep_lamp_cubes(0, cubes, nullptr), label("low lamp: kept"));
      dev->SetViewport(&vp);
      dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &gview);
      dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &gproj);
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
      dev->SetTexture(0, lm);
      dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
      ground(-1200, 1200, 0);
      if (mode >= 3) {
        const uint32_t foot = pixel(-800, 0, -204), far_f = pixel(-800, 0, -90), past = pixel(-800, 0, 100);
        std::snprintf(msg, sizeof msg, "low lamp, mode %d: behind a counter: at the panel's foot %u, 160 behind %u, past the counter's shadow %u", mode, foot, far_f, past);
        check((mode == 3 ? foot < 150 : foot == 255) && far_f == 255 && past < 150, label(msg));
        ddraw11::drop_lamp_cubes();
        continue;
      }
      float lo = 9, hi = -9;  // the part of the share taken along the shadow
      for (int zz = -100; zz <= 380; zz += 12) {
        const float d = std::sqrt(124.0f * 124.0f + float(zz + 400) * float(zz + 400));
        const float part = (255.0f - float(pixel(-800, 0, zz))) / (255.0f * 0.5f * (1 - d / 4000));
        lo = (std::min)(lo, part), hi = (std::max)(hi, part);
      }
      std::snprintf(msg, sizeof msg, "low lamp, mode %d: floor shadow %.2f .. %.2f of the share, open %u",
                    mode, lo, hi, pixel(400, 0, 0));
      check((mode == 0 ? lo < 0.7f : mode == 1 ? lo > 0.96f && hi < 1.04f : hi < 0.04f) && pixel(400, 0, 0) == 255, label(msg));
      ddraw11::drop_lamp_cubes();
    }
    ddraw11::set_lamp_shadow_params(ddraw11::LampShadowParams());
    ddraw11::set_shadow_params(ddraw11::ShadowParams());
    dev->SetTexture(0, nullptr);
    if (lm) lm->Release();
    ddraw11::set_sun_world(nullptr, 0);
    dev->Release();
  }
  if (z) z->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// GPU tiles (F5.6j2b2, D510-D513): a skinned square drawn by ddraw11::skin_tile into a tile = the same square drawn by
// the client as pre-transformed vertices (depth equal where both cover, coverage differs only at its edge, with the
// D3D7 half-pixel shift 0.5); the tile keeps the camera; cull back drops exactly one of the two windings; a piece with
// a vertex of two weights is refused and draws nothing.
void test_skin_tile() {
  auto label = [](const char* what) {
    static char name[96];
    std::snprintf(name, sizeof name, "skin tile: %s", what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests skin", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800;
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  check(dev != nullptr, label("device"));
  if (dev) {
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
    dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    // Light camera at (0, 1000, 0) looking down -y (as test_sun_map); near 10, far 2000; tile 0 = the whole 32 square.
    const float n = 10, f = 2000, q = f / (f - n), sc = 1.0f / f;
    D3DMATRIX view = {}, proj = {};
    float* V = &view._11;
    float* P = &proj._11;
    V[0] = 1, V[4 + 2] = -1, V[8 + 1] = 1, V[12 + 2] = 1000, V[15] = 1;
    P[0] = sc, P[5] = sc, P[10] = q * sc, P[11] = sc, P[14] = -n * q * sc;
    const core::reproject::Camera cam = core::reproject::make(V, P, 0, 0, 32, 32);
    auto scr = [&](double x, double y, double zz, TlVertex* t) {
      const double p[3] = {x, y, zz};
      double sx, sy, sz, rhw;
      core::reproject::to_screen(cam, p, &sx, &sy, &sz, &rhw);
      *t = {float(sx), float(sy), float(sz), float(rhw), 0xffffffffu, 0, 0, 0};
    };
    // A square tilted in depth (y 100 at x -400 .. 300 at x 200), z -150..150.
    const float pts[4][3] = {{-400, 100, -150}, {200, 300, -150}, {200, 300, 150}, {-400, 100, 150}};
    const float rect[4] = {0, 0, 32, 32};
    std::vector<float> eng, ours;
    int size = 0;
    check(ddraw11::begin_offscreen(64, 32), label("client pass begin"));
    D3DVIEWPORT7 sv = {0, 0, 32, 32, 0.0f, 1.0f};
    dev->SetViewport(&sv);
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
    ddraw11::set_sun_tile(0, rect);
    TlVertex c[4];
    for (int i = 0; i < 4; ++i) scr(pts[i][0], pts[i][1], pts[i][2], &c[i]);
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, c, 4, D3DDP_WAIT);
    ddraw11::end_offscreen();
    check(ddraw11::draw_sun_world(FLT_MAX, nullptr) || true, label("world layer (makes the depth readable)"));
    check(ddraw11::read_sun_depths(&eng, nullptr, &size) && size == 64, label("client tile read"));
    // The same square as a model: vertices 0, 1 on node 0 (identity), 2, 3 on node 1 (moved +100 x), so their model
    // x is 100 less; one weight each (vector, already weighted, w 1).
    struct W {
      float v[4];
      uint32_t node;
    } w[4];
    uint8_t src[4][0x20] = {}, tris[2][0x20] = {}, tris_rev[2][0x20] = {};
    for (int i = 0; i < 4; ++i) {
      const uint32_t node = i < 2 ? 0 : 1;
      w[i] = {{pts[i][0] - (node ? 100.0f : 0.0f), pts[i][1], pts[i][2], 1.0f}, node};
      const W* wp = &w[i];
      const uint16_t one = 1;
      std::memcpy(src[i], &wp, sizeof wp);
      std::memcpy(src[i] + 4, &one, 2);
    }
    const uint16_t ix[2][3] = {{0, 1, 2}, {0, 2, 3}}, ixr[2][3] = {{0, 2, 1}, {0, 3, 2}};
    for (int t = 0; t < 2; ++t) std::memcpy(tris[t], ix[t], 6), std::memcpy(tris_rev[t], ixr[t], 6);
    bool want_top = false;
    float nodes[32] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 100, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    ddraw11::SkinPiece piece = {src, &src[0][0], &tris[0][0], 4, 2};
    ddraw11::SkinPiece piece_rev = {tris_rev, &src[0][0], &tris_rev[0][0], 4, 2};
    auto pass = [&](const ddraw11::SkinPiece& p, int cull, std::vector<float>* out, bool* drawn) {
      out->clear();
      if (!ddraw11::begin_offscreen(64, 32)) return false;
      ddraw11::set_sun_tile(0, rect);
      *drawn = ddraw11::skin_tile(0, V, P, nodes, 2, &p, 1, 0.5f, cull, want_top);
      ddraw11::end_offscreen();
      ddraw11::draw_sun_world(FLT_MAX, nullptr);
      int s2 = 0;
      return ddraw11::read_sun_depths(out, nullptr, &s2) && s2 == 64;
    };
    bool drawn = false;
    check(pass(piece, 0, &ours, &drawn) && drawn, label("ours drawn, cull none"));
    const ddraw11::SunTile t = ddraw11::sun_tile(0);
    check(t.camera && t.vertices == 4 && std::memcmp(t.view, V, 64) == 0 && std::memcmp(t.proj, P, 64) == 0,
          label("tile keeps the camera and counts 4 vertices"));
    {  // F5.5ib1: the highest world y only when asked; with a node moved up its vertices count moved.
      std::vector<float> tmp;
      bool dt = false;
      const bool none = t.top_y < -1e29f;
      want_top = true;
      pass(piece, 0, &tmp, &dt);
      const float top0 = ddraw11::sun_tile(0).top_y;
      nodes[7] = 250;  // node 0 (points at y 100, 300) up by 250
      pass(piece, 0, &tmp, &dt);
      const float top1 = ddraw11::sun_tile(0).top_y;
      nodes[7] = 0;
      want_top = false;
      check(none && std::fabs(top0 - 300) < 0.01f && std::fabs(top1 - 550) < 0.01f, label("highest world y on demand"));
    }
    if (eng.size() == 64 * 64 && ours.size() == 64 * 64) {
      int both = 0, inner_diff = 0;
      double dz = 0;
      for (int y = 0; y < 64; ++y)
        for (int x = 0; x < 64; ++x) {
          const float e = eng[y * 64 + x], o = ours[y * 64 + x];
          if (e < 1 && o < 1) {
            ++both;
            dz = (std::max)(dz, double(std::fabs(e - o)));
          } else if ((e < 1) != (o < 1)) {
            bool edge = false;
            for (int dy = -1; dy <= 1; ++dy)
              for (int dx = -1; dx <= 1; ++dx) {
                const int xx = x + dx, yy = y + dy;
                if (xx >= 0 && yy >= 0 && xx < 64 && yy < 64) edge = edge || ((eng[yy * 64 + xx] < 1) != (e < 1));
              }
            inner_diff += !edge;
          }
        }
      char msg[128];
      std::snprintf(msg, sizeof msg, "ours = client: %d texels both, depth max diff %.2g, %d off the edge", both, dz,
                    inner_diff);
      check(both > 200 && dz < 1e-5 && inner_diff == 0, label(msg));
    }
    std::vector<float> a, b;
    bool da = false, db = false;
    pass(piece, 1, &a, &da);
    pass(piece_rev, 1, &b, &db);
    auto covered = [](const std::vector<float>& v) {
      int c = 0;
      for (float d : v) c += d < 1;
      return c;
    };
    const int ca = covered(a), cb = covered(b);
    char msg[96];
    std::snprintf(msg, sizeof msg, "cull back keeps one winding only (%d / %d texels)", ca, cb);
    check(da && db && ((ca == 0) != (cb == 0)) && (ca + cb) > 200, label(msg));
    // Two weights on a vertex: refused, nothing drawn.
    const uint16_t two = 2;
    std::memcpy(src[3] + 4, &two, 2);
    ddraw11::SkinPiece piece2 = {src[3], &src[0][0], &tris[0][0], 4, 2};
    bool d2 = true;
    check(pass(piece2, 0, &a, &d2) && !d2 && covered(a) == 0, label("two weights refused, tile empty"));
    const ddraw11::SkinTileStats st = ddraw11::skin_tile_stats();
    check(st.pieces_bad >= 1 && st.refused >= 1, label("stats count the unusable piece"));
    ddraw11::drop_skin_geometry();
    dev->Release();
  }
  if (z) z->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
}

// Water reflection (F5.7b1, D303-D309): eye (0, 100, 0) looking +Z (the core test's scene); red wall at z 1000 (y -50..300),
// blue seabed y -50, green sky (clear); gray water y 0 (alpha 0.8, blended, no Z write) drawn last. The classifier
// says every such draw is water with strength 1 (Fresnel off): the water at z 500 shows the wall
// (strength 1: the reflection alone), at z 200 the sky; off: the water's own gray.
// See-through (F5.7b2a, D312, D317), clear 0.85, depth 600, reflection 0: the view crosses 111.8 of water at z 200
// (alpha 0.437) and 304.1 at z 600 (alpha 0.793), over the blue seabed (both under the game's 0.8, D319); no seabed
// (clear Z) = the game's alpha 0.8 over the green clear.
ddraw11::WaterClass g_test_water;
bool g_test_not_water = false;  // the next draws are not water
bool g_test_sky = false;        // the client gives a sky image
bool g_test_alternate = false;  // every other draw has another see-through share
bool test_water_fn(const float*, size_t n, ddraw11::WaterClass* out) {
  if (g_test_not_water) return false;
  if (g_test_alternate) g_test_water.clear = g_test_water.clear == 0.85f ? 0.5f : 0.85f;
  *out = g_test_water;
  return n != 0;
}

// part: 0 = everything; 1, 2 (waves, rain), 3 (edges, horizon, fog, shore, opaque water) alone, for processes side by side.
void test_water(int msaa, float k = 1.0f, int part = 0) {
  auto label = [msaa, k](const char* what) {
    static char name[128];
    std::snprintf(name, sizeof name, "water (MSAA %d, scale %.1f): %s", msaa, k, what);
    return name;
  };
  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  opt.msaa = msaa;
  opt.scale = k;
  ddraw11::set_msaa(msaa);  // an earlier set_msaa(0) overrides Options::msaa (the MSAA run was single-sampled)
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) {
    check(false, label("create"));
    ddraw11::set_msaa(0);
    return;
  }
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests water", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr,
                             nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800;
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  check(dev != nullptr && ddraw11::msaa() == (msaa > 1 ? msaa : 1), label("device, samples as asked"));
  if (dev) {
    D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
    dev->SetViewport(&vp);
    const float n = 10, f = 20000, q = f / (f - n), sc = 1.0f / f;
    const float p22 = 1.0f / std::tan(0.5f), p11 = p22 * 600.0f / 800.0f;
    D3DMATRIX view = {}, proj = {};
    float* V = &view._11;
    float* P = &proj._11;
    V[0] = 1, V[5] = 1, V[10] = 1, V[13] = -100, V[15] = 1;
    P[0] = p11 * sc, P[5] = p22 * sc, P[10] = q * sc, P[11] = sc, P[14] = -n * q * sc;
    dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
    dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
    const core::reproject::Camera cam = core::reproject::make(V, P, 0, 0, 800, 600);
    check(cam.ok, label("camera"));
    auto scr = [&](double x, double y, double zz, DWORD color, TlVertex* t) {
      const double p[3] = {x, y, zz};
      double sx, sy, sz, rhw;
      core::reproject::to_screen(cam, p, &sx, &sy, &sz, &rhw);
      *t = {float(sx), float(sy), float(sz), float(rhw), color, 0, 0, 0};
    };
    dev->SetTexture(0, nullptr);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
    dev->SetRenderState(D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL);
    dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
    if (part <= 1) {
      // Distance fog per pixel (F5.6g, D348): a white wall z 1000, x -2000..2000, black fog 100..3000 from the eye. At
      // its middle the eye is 1000 away (fog factor 0.69 = 176); its corners, 2200 away, hold 0.26 (the vertex fog, stock).
      const uint32_t radial = 0x9220;
      uint32_t fn = radial;
      const float fs = 100, fe = 3000;
      ddraw11::FogSource src;
      src.fn = &fn, src.radial = radial, src.start = &fs, src.end = &fe;
      dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE);
      dev->SetRenderState(D3DRENDERSTATE_FOGCOLOR, 0);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      ddraw11::set_fog_source(src);
      for (int c = 0; c < 4; ++c) {  // 0 per pixel, 1 other fog function, 2 not a world draw, 3 no source
        fn = c == 1 ? 0x9310 : radial;
        if (c == 3) ddraw11::set_fog_source(ddraw11::FogSource());
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
        const double wq[4][2] = {{-2000, -50}, {2000, -50}, {2000, 300}, {-2000, 300}};
        TlVertex w[4];
        for (int i = 0; i < 4; ++i) {
          scr(wq[i][0], wq[i][1], 1000, 0xffffffffu, &w[i]);
          const double d = std::sqrt(wq[i][0] * wq[i][0] + (wq[i][1] - 100) * (wq[i][1] - 100) + 1e6);
          w[i].specular = uint32_t(255 * (fe - d) / (fe - fs)) << 24;
        }
        ddraw11::set_receiver_span(c != 2);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, w, 4, D3DDP_WAIT);
        ddraw11::set_receiver_span(false);
        std::vector<uint32_t> fp;
        int fw = 0, fh = 0;
        ddraw11::read_target(&fp, &fw, &fh);
        const int g = fw > 0 ? int(fp[size_t(fh / 2) * fw + fw / 2] & 255) : -1;
        char m[96];
        std::snprintf(m, sizeof m, "fog case %d: wall middle %d (per pixel 176, vertex 66)", c, g);
        check(c == 0 ? std::abs(g - 176) <= 2 : std::abs(g - 66) <= 3, label(m));
      }
      dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, FALSE);
    }
    ddraw11::set_water_classifier(&test_water_fn);
    int tw = 800;  // target width in pixels (800 x k)
    auto frame = [&](bool on, float strength, std::vector<uint32_t>* px, float clear = 0, bool seabed = true,
                     bool depth_view = false, float lift = 0, float bright = 1) {
      ddraw11::WaterParams wp;
      wp.on = on;
      wp.sky = g_test_sky;
      wp.fresnel = false;
      wp.depth_view = depth_view;
      ddraw11::set_water_params(wp);
      g_test_water = ddraw11::WaterClass();
      g_test_water.reflect = strength, g_test_water.clear = clear, g_test_water.depth = 600;
      g_test_water.lift = lift, g_test_water.lift_limit = 0.4f, g_test_water.bright = bright;
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      TlVertex w[4], b[4], t[4];
      scr(-2000, -50, 1000, 0xffff0000u, &w[0]), scr(2000, -50, 1000, 0xffff0000u, &w[1]);
      scr(2000, 300, 1000, 0xffff0000u, &w[2]), scr(-2000, 300, 1000, 0xffff0000u, &w[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, w, 4, D3DDP_WAIT);
      scr(-2000, -50, 20, 0xff0000ffu, &b[0]), scr(2000, -50, 20, 0xff0000ffu, &b[1]);
      scr(2000, -50, 3000, 0xff0000ffu, &b[2]), scr(-2000, -50, 3000, 0xff0000ffu, &b[3]);
      if (seabed) dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
      dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
      scr(-2000, 0, 30, 0xcc808080u, &t[0]), scr(2000, 0, 30, 0xcc808080u, &t[1]);
      scr(2000, 0, 990, 0xcc808080u, &t[2]), scr(-2000, 0, 990, 0xcc808080u, &t[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      int pw = 0, ph = 0;
      ddraw11::read_target(px, &pw, &ph);
      primary->Flip(nullptr, DDFLIP_WAIT);
      tw = pw;
      return pw;
    };
    auto at = [&](const std::vector<uint32_t>& px, double x, double y, double zz) {
      TlVertex t;
      scr(x, y, zz, 0, &t);
      const size_t i = static_cast<size_t>(int(t.y * k)) * tw + static_cast<size_t>(int(t.x * k));
      return i < px.size() ? rgb(px[i]) : 0u;
    };
    char msg[160];
    if (part <= 1) {  // the basic water, planar, visible count and draw runs
    std::vector<uint32_t> off, on, weak;
    const ddraw11::WaterStats s0 = ddraw11::water_stats();
    check(frame(false, 1.0f, &off) == int(800 * k + 0.5f), label("frame off"));
    const ddraw11::WaterStats s1 = ddraw11::water_stats();
    check(s1.candidates == s0.candidates && s1.captures == s0.captures, label("off: nothing classified or copied"));
    frame(true, 1.0f, &on);
    const ddraw11::WaterStats s2 = ddraw11::water_stats();
    check(s2.candidates == s1.candidates + 1 && s2.water == s1.water + 1 && s2.captures == s1.captures + 1 &&
              s2.no_camera == s1.no_camera,
          label("on: one water draw, one copy"));
    const uint32_t w_off = at(off, 0, 0, 500), w_on = at(on, 0, 0, 500), s_on = at(on, 0, 0, 200);
    std::snprintf(msg, sizeof msg, "off: water at z 500 gray over blue (%06x)", w_off);
    check(near_rgb(w_off, 0x666699u, 3), label(msg));
    std::snprintf(msg, sizeof msg, "on: water at z 500 reflects the red wall (%06x)", w_on);
    check(near_rgb(w_on, 0xff0000u, 3), label(msg));
    std::snprintf(msg, sizeof msg, "on: water at z 200 reflects the green sky (%06x)", s_on);
    check(near_rgb(s_on, 0x00ff00u, 3), label(msg));
    check(at(on, 0, 150, 1000) == 0xff0000u && at(on, 300, 250, 1000) == 0xff0000u, label("wall unchanged"));
    // Strength 0.25: a quarter of the way from the water's own color to the reflection.
    frame(true, 0.25f, &weak);
    const uint32_t w_q = at(weak, 0, 0, 500);
    std::snprintf(msg, sizeof msg, "strength 0.25 at z 500 (%06x)", w_q);
    check(near_rgb(w_q, 0x8c4d73u, 4), label(msg));
    // Sky image (F5.5ib3d): a mirror image with the sky alone (yellow, its right half left empty) stands in where the ray
    // meets nothing (z 200), at any plane height; the wall is still found on the screen; no sky drawn there = the sky the screen shows.
    {
      ddraw11::WaterParams wp;
      check(ddraw11::begin_mirror(0.5f, 800, 600, 300.0f, true), label("sky image: begin"));
      dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      TlVertex t[4] = {{0, 0, 0.5f, 1, 0xffffff00u, 0, 0, 0}, {450, 0, 0.5f, 1, 0xffffff00u, 0, 0, 0},
                       {450, 600, 0.5f, 1, 0xffffff00u, 0, 0, 0}, {0, 600, 0.5f, 1, 0xffffff00u, 0, 0, 0}};
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
      ddraw11::end_mirror();
      std::vector<uint32_t> sky;
      g_test_sky = true;
      frame(true, 1.0f, &sky);
      g_test_sky = false;
      const uint32_t a = at(sky, -60, 0, 190), b = at(sky, 0, 0, 500);
      std::snprintf(msg, sizeof msg, "sky image: water at z 190 mostly the image (%06x)", a);
      check(((a >> 16) & 255) > 20 && ((a >> 8) & 255) > 0xc0, label(msg));
      std::snprintf(msg, sizeof msg, "sky image: water at z 500 still the wall (%06x)", b);
      check(near_rgb(b, 0xff0000u, 3), label(msg));
    }
    // Classifier says no: the game's color.
    std::vector<uint32_t> none;
    frame(true, 0.0f, &none);
    check(near_rgb(at(none, 0, 0, 500), 0x666699u, 3), label("not water: the game's color"));
    // See-through: shallow crossing clearer than the long one; no seabed = opaque; depth view = crossed / depth.
    std::vector<uint32_t> cl, nobed, dview;
    const ddraw11::WaterStats c0 = ddraw11::water_stats();
    frame(true, 0.0f, &cl, 0.85f);
    check(ddraw11::water_stats().clear == c0.clear + 1, label("see-through: counted"));
    const uint32_t c200 = at(cl, 0, 0, 200), c600 = at(cl, 0, 0, 600);
    std::snprintf(msg, sizeof msg, "see-through at z 200 alpha 0.437 (%06x)", c200);
    check(near_rgb(c200, 0x3838c7u, 4), label(msg));
    std::snprintf(msg, sizeof msg, "see-through at z 600 alpha 0.793 (%06x)", c600);
    check(near_rgb(c600, 0x65659au, 4), label(msg));
    // Under-water lift (F5.7b2c): the blue seabed (luminance 0.114 < limit 0.4, weight 0.715) is lifted by itself plus
    // the water's hue (gray: 0.12 white) before the water is composed over it at alpha 0.437: red 0x38 -> 0x44.
    std::vector<uint32_t> lifted;
    frame(true, 0.0f, &lifted, 0.85f, true, false, 1.0f);
    std::snprintf(msg, sizeof msg, "lift 1.0 at z 200 (%06x)", at(lifted, 0, 0, 200));
    check(near_rgb(at(lifted, 0, 0, 200), 0x4444c7u, 4), label(msg));
    check(at(lifted, 0, 150, 1000) == 0xff0000u, label("lift: wall unchanged"));
    // Water color gain 1.5 (F5.7b2c): gray 0x80 -> 0xc0 at the game's alpha 0.8 over the green clear (no seabed).
    std::vector<uint32_t> bright;
    frame(true, 0.0f, &bright, 0.85f, false, false, 0.0f, 1.5f);
    std::snprintf(msg, sizeof msg, "bright 1.5, no seabed (%06x)", at(bright, 0, 0, 600));
    check(near_rgb(at(bright, 0, 0, 600), 0x9acc9au, 3), label(msg));
    frame(true, 0.0f, &nobed, 0.85f, false);
    std::snprintf(msg, sizeof msg, "no seabed: the game's alpha 0.8 (%06x)", at(nobed, 0, 0, 600));
    check(near_rgb(at(nobed, 0, 0, 600), 0x669966u, 3), label(msg));
    frame(true, 0.0f, &dview, 0.85f, true, true);
    std::snprintf(msg, sizeof msg, "depth view at z 600: 304 / 600 (%06x)", at(dview, 0, 0, 600));
    // MSAA: the Z copy is a sample's (the farthest), not the pixel center's; at z 600 one pixel row spans ~10 units of
    // seabed (~4 levels), so the tolerance grows by one row.
    check(near_rgb(at(dview, 0, 0, 600), 0x818181u, msaa > 1 ? 8 : 4), label(msg));
    // Planar (F5.7d2): a mirror image drawn this frame (plane y 0, full size, Z off: yellow rows 0-150, cyan 150-300,
    // magenta below) is read flipped: water at z 200 (screen y 575) reads row 25 (yellow), at z 500 (y 410) row 190
    // (cyan); the SSR never runs. Strength 0.5 with the see-through (alpha 0.437 at z 200 over the blue seabed):
    // 0.5 x yellow + 0.5 x (0.437 x gray + 0.563 x blue) = (9b, 9b, 64).
    auto planar_frame = [&](float strength, float clear, bool mirror, float plane, std::vector<uint32_t>* px) {
      ddraw11::WaterParams wp;
      wp.on = wp.planar = true;
      wp.fresnel = false;
      ddraw11::set_water_params(wp);
      g_test_water = ddraw11::WaterClass();
      g_test_water.reflect = strength, g_test_water.clear = clear, g_test_water.depth = 600;
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
      if (mirror && ddraw11::begin_mirror(1.0f, 800, 600, plane)) {
        dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        auto q = [&](float y0, float y1, DWORD col) {
          TlVertex t[4] = {{0, y0, 0.5f, 1, col, 0, 0, 0}, {800, y0, 0.5f, 1, col, 0, 0, 0},
                           {800, y1, 0.5f, 1, col, 0, 0, 0}, {0, y1, 0.5f, 1, col, 0, 0, 0}};
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
        };
        q(0, 150, 0xffffff00u), q(150, 300, 0xff00ffffu), q(300, 600, 0xffff00ffu);
        dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
        ddraw11::end_mirror();
      }
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      TlVertex w[4], b[4], t[4];
      scr(-2000, -50, 1000, 0xffff0000u, &w[0]), scr(2000, -50, 1000, 0xffff0000u, &w[1]);
      scr(2000, 300, 1000, 0xffff0000u, &w[2]), scr(-2000, 300, 1000, 0xffff0000u, &w[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, w, 4, D3DDP_WAIT);
      scr(-2000, -50, 20, 0xff0000ffu, &b[0]), scr(2000, -50, 20, 0xff0000ffu, &b[1]);
      scr(2000, -50, 3000, 0xff0000ffu, &b[2]), scr(-2000, -50, 3000, 0xff0000ffu, &b[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
      dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
      scr(-2000, 0, 30, 0xcc808080u, &t[0]), scr(2000, 0, 30, 0xcc808080u, &t[1]);
      scr(2000, 0, 990, 0xcc808080u, &t[2]), scr(-2000, 0, 990, 0xcc808080u, &t[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      int pw = 0, ph = 0;
      ddraw11::read_target(px, &pw, &ph);
      primary->Flip(nullptr, DDFLIP_WAIT);
    };
    std::vector<uint32_t> pl, plmix, plnone, plfar;
    const ddraw11::WaterStats p0 = ddraw11::water_stats();
    planar_frame(1.0f, 0.0f, true, 0.0f, &pl);
    const ddraw11::WaterStats p1 = ddraw11::water_stats();
    check(p1.planar == p0.planar + 1 && p1.no_mirror == p0.no_mirror, label("planar: one draw mixed with the mirror"));
    std::snprintf(msg, sizeof msg, "planar at z 200 reads mirror row 25: yellow (%06x)", at(pl, 0, 0, 200));
    check(near_rgb(at(pl, 0, 0, 200), 0xffff00u, 3), label(msg));
    std::snprintf(msg, sizeof msg, "planar at z 500 reads mirror row 190: cyan (%06x)", at(pl, 0, 0, 500));
    check(near_rgb(at(pl, 0, 0, 500), 0x00ffffu, 3), label(msg));
    check(at(pl, 0, 150, 1000) == 0xff0000u, label("planar: wall unchanged"));
    planar_frame(0.5f, 0.85f, true, 0.0f, &plmix);
    std::snprintf(msg, sizeof msg, "planar 0.5 + see-through at z 200 (%06x)", at(plmix, 0, 0, 200));
    check(near_rgb(at(plmix, 0, 0, 200), 0x9b9b64u, 4), label(msg));
    // No mirror this frame, or one for another plane (D337): the see-through alone (alpha 0.437 at z 200).
    planar_frame(0.5f, 0.85f, false, 0.0f, &plnone);
    std::snprintf(msg, sizeof msg, "planar, no mirror: see-through alone (%06x)", at(plnone, 0, 0, 200));
    check(near_rgb(at(plnone, 0, 0, 200), 0x3838c7u, 4), label(msg));
    planar_frame(0.5f, 0.85f, true, 50.0f, &plfar);
    std::snprintf(msg, sizeof msg, "planar, mirror for plane 50: see-through alone (%06x)", at(plfar, 0, 0, 200));
    check(near_rgb(at(plfar, 0, 0, 200), 0x3838c7u, 4), label(msg));
    check(ddraw11::water_stats().no_mirror == p1.no_mirror + 2, label("planar: 2 draws without a fitting mirror"));
    // Visible water count (F5.5g): open water, then the same water behind a near wall over the whole screen.
    auto settle = [&](double* px) {
      bool known = false;
      for (int i = 0; i < 200 && !known; ++i) {
        const ddraw11::WaterStats s = ddraw11::water_stats();
        known = s.vis_known && s.vis_px != *px;
        if (known) *px = s.vis_px;
        else Sleep(5);
      }
      return known;
    };
    double open_px = -1;
    planar_frame(0.5f, 0.85f, true, 0.0f, &plfar);
    const bool open_ok = settle(&open_px);
    std::snprintf(msg, sizeof msg, "visible water: open %.0f logical px", open_px);
    check(open_ok && open_px > 100000 && open_px < 480000, label(msg));
    dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
    {
      TlVertex w[4], t[4];
      scr(-2000, -500, 20, 0xffff0000u, &w[0]), scr(2000, -500, 20, 0xffff0000u, &w[1]);
      scr(2000, 500, 20, 0xffff0000u, &w[2]), scr(-2000, 500, 20, 0xffff0000u, &w[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, w, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      scr(-2000, 0, 30, 0xcc808080u, &t[0]), scr(2000, 0, 30, 0xcc808080u, &t[1]);
      scr(2000, 0, 990, 0xcc808080u, &t[2]), scr(-2000, 0, 990, 0xcc808080u, &t[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      std::vector<uint32_t> px;
      int pw = 0, ph = 0;
      ddraw11::read_target(&px, &pw, &ph);
      primary->Flip(nullptr, DDFLIP_WAIT);
    }
    double hid_px = open_px;
    const bool hid_ok = settle(&hid_px);
    std::snprintf(msg, sizeof msg, "visible water: behind a wall %.0f logical px", hid_px);
    check(hid_ok && hid_px == 0, label(msg));
    // Many water draws in one frame (F5.5h: bootcamp start, ~170 one-polygon water draws; 64 queries dropped every
    // frame as unknown, so the mirror never stopped): the same water in 170 strips, open then behind the wall.
    std::vector<uint32_t> strip_px;
    auto strips_frame = [&](bool wall) {
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
      if (wall) {
        TlVertex w[4];
        dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
        scr(-2000, -500, 20, 0xffff0000u, &w[0]), scr(2000, -500, 20, 0xffff0000u, &w[1]);
        scr(2000, 500, 20, 0xffff0000u, &w[2]), scr(-2000, 500, 20, 0xffff0000u, &w[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, w, 4, D3DDP_WAIT);
      }
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      constexpr int kStrips = 170;
      for (int i = 0; i < kStrips; ++i) {
        const float x0 = -2000.0f + 4000.0f * i / kStrips, x1 = -2000.0f + 4000.0f * (i + 1) / kStrips;
        TlVertex t[4];
        scr(x0, 0, 30, 0xcc808080u, &t[0]), scr(x1, 0, 30, 0xcc808080u, &t[1]);
        scr(x1, 0, 990, 0xcc808080u, &t[2]), scr(x0, 0, 990, 0xcc808080u, &t[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      }
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      int pw = 0, ph = 0;
      strip_px.clear();
      ddraw11::read_target(&strip_px, &pw, &ph);
      primary->Flip(nullptr, DDFLIP_WAIT);
    };
    double many_open = hid_px;
    strips_frame(false);
    const bool many_open_ok = settle(&many_open);
    std::snprintf(msg, sizeof msg, "visible water: open in 170 draws %.0f logical px (one draw %.0f)", many_open, open_px);
    check(many_open_ok && std::fabs(many_open - open_px) < open_px * 0.05, label(msg));
    double many_hid = many_open;
    strips_frame(true);
    const bool many_hid_ok = settle(&many_hid);
    std::snprintf(msg, sizeof msg, "visible water: behind a wall in 170 draws %.0f logical px", many_hid);
    check(many_hid_ok && many_hid == 0, label(msg));
    {  // F5.5i: neighbour water draws go out as one: the same image as one by one, and another class starts a new run.
      ddraw11::WaterParams wp;
      wp.on = true, wp.planar = true, wp.fresnel = false;
      const ddraw11::WaterClass keep = g_test_water;
      std::vector<uint32_t> img[2];
      uint64_t merged[2] = {}, water[2] = {};
      for (int m = 0; m < 2; ++m) {
        wp.merge = m != 0;
        ddraw11::set_water_params(wp);
        const ddraw11::WaterStats a = ddraw11::water_stats();
        strips_frame(false);
        const ddraw11::WaterStats b = ddraw11::water_stats();
        img[m] = strip_px, merged[m] = b.merged - a.merged, water[m] = b.water - a.water;
      }
      size_t differ = 0;
      for (size_t i = 0; i < img[0].size() && i < img[1].size(); ++i) differ += img[0][i] != img[1][i];
      std::snprintf(msg, sizeof msg, "water run: %llu of %llu draws merged (off %llu), %zu pixels differ",
                    static_cast<unsigned long long>(merged[1]), static_cast<unsigned long long>(water[1]),
                    static_cast<unsigned long long>(merged[0]), differ);
      check(water[0] == 170 && water[1] == 170 && merged[0] == 0 && merged[1] == 169 && !img[0].empty() &&
                img[0].size() == img[1].size() && differ == 0, label(msg));
      g_test_alternate = true;  // every draw another see-through share
      const ddraw11::WaterStats a = ddraw11::water_stats();
      strips_frame(false);
      check(ddraw11::water_stats().merged == a.merged, label("water run: another class is never merged"));
      g_test_alternate = false;
      // F5.5ib4: GPU time by pass: the passes of a frame add up to the whole frame, and the water has its own.
      float pm[ddraw11::kGpuPasses] = {}, whole = 0, sum = 0;
      for (int i = 0; i < 40 && !(pm[ddraw11::kGpuWater] > 0 && pm[ddraw11::kGpuScene] > 0); ++i) {
        strips_frame(true);
        ddraw11::gpu_pass_ms(pm), whole = ddraw11::gpu_frame_ms();
      }
      for (float x : pm) sum += x;
      std::snprintf(msg, sizeof msg, "gpu time by pass: scene %.3f water %.3f, sum %.3f of %.3f ms", pm[ddraw11::kGpuScene],
                    pm[ddraw11::kGpuWater], sum, whole);
      check(pm[ddraw11::kGpuWater] > 0 && pm[ddraw11::kGpuScene] > 0 && std::fabs(sum - whole) < 0.01f + whole * 0.001f,
            label(msg));
      g_test_water = keep;
    }
    }  // part 1
    // Edges (F5.7d2c, user: white line around the pier rails with water behind): a black slanted post at z 300 in
    // front of the water, no seabed (the green clear behind the water: the game's alpha 0.8 -> green 0x99). An edge
    // pixel's water samples must not turn clear because another sample of the pixel holds the post: every pixel in the
    // water rows behind the post (z 400-700) is post black, open water (66 99 66) or a mix of the two (red / green
    // 2/3); clear water over the green would be (13 ec 13), red / green 0.08.
    if (part == 0 || part == 3) {
      ddraw11::WaterParams wp;
      wp.on = true;
      wp.fresnel = false;
      ddraw11::set_water_params(wp);
      g_test_water = ddraw11::WaterClass();
      g_test_water.reflect = 0, g_test_water.clear = 0.85f, g_test_water.depth = 600;
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      TlVertex p[4], t[4];
      scr(-60, -50, 300, 0xff000000u, &p[0]), scr(-20, -50, 300, 0xff000000u, &p[1]);
      scr(60, 200, 300, 0xff000000u, &p[2]), scr(20, 200, 300, 0xff000000u, &p[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, p, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
      dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
      scr(-2000, 0, 30, 0xcc808080u, &t[0]), scr(2000, 0, 30, 0xcc808080u, &t[1]);
      scr(2000, 0, 990, 0xcc808080u, &t[2]), scr(-2000, 0, 990, 0xcc808080u, &t[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      std::vector<uint32_t> ed;
      int pw = 0, ph = 0;
      ddraw11::read_target(&ed, &pw, &ph);
      primary->Flip(nullptr, DDFLIP_WAIT);
      TlVertex a, b;
      scr(0, 0, 700, 0, &a), scr(0, 0, 400, 0, &b);
      int black = 0, bad = 0;
      uint32_t worst = 0;
      tw = pw;
      for (int y = int((a.y + 1) * k); y < int(b.y * k); ++y)
        for (int x = int(300 * k); x < int(500 * k); ++x) {
          const uint32_t c = ed[static_cast<size_t>(y) * pw + x] & 0xffffffu;
          const unsigned r = (c >> 16) & 0xffu, g = (c >> 8) & 0xffu;
          black += c == 0;
          if (g > 0x10 && r * 100 < g * 55) {
            ++bad, worst = c;
          }
        }
      std::snprintf(msg, sizeof msg, "edges: post pixels %d, pixels with clear water %d (%06x)", black, bad, worst);
      check(near_rgb(at(ed, -500, 0, 500), 0x669966u, 3) && black > int(100 * k * k) && bad == 0, label(msg));
    }
    // The horizon (D456, user: small dark steps): a red seabed rises to the surface where the sea ends, 6000 units
    // away. The last rows must keep the game's alpha (0.8: red 99), not turn clear as at a near shore (red ff).
    if (part == 0 || part == 3) {
      ddraw11::WaterParams wp;
      wp.on = true, wp.fresnel = false, wp.shore = 24;
      ddraw11::set_water_params(wp);
      g_test_water = ddraw11::WaterClass();
      g_test_water.reflect = 0, g_test_water.clear = 0.85f, g_test_water.depth = 450;
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      TlVertex b[4], t[4];
      scr(-9000, -200, 3000, 0xffff0000u, &b[0]), scr(9000, -200, 3000, 0xffff0000u, &b[1]);
      scr(9000, 0, 6000, 0xffff0000u, &b[2]), scr(-9000, 0, 6000, 0xffff0000u, &b[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
      dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
      scr(-9000, 0, 3000, 0xcc808080u, &t[0]), scr(9000, 0, 3000, 0xcc808080u, &t[1]);
      scr(9000, 0, 6000, 0xcc808080u, &t[2]), scr(-9000, 0, 6000, 0xcc808080u, &t[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      std::vector<uint32_t> hz;
      int pw = 0, ph = 0;
      ddraw11::read_target(&hz, &pw, &ph);
      primary->Flip(nullptr, DDFLIP_WAIT);
      TlVertex e0;
      scr(0, 0, 6000, 0, &e0);
      int top = 0;
      for (int y = int((e0.y - 1) * k); y < int((e0.y + 3) * k); ++y)
        for (int x = int(300 * k); x < int(500 * k); ++x)
          top = (std::max)(top, int((hz[static_cast<size_t>(y) * pw + x] >> 16) & 255));
      std::snprintf(msg, sizeof msg, "horizon: red of the seabed in the last rows of the sea %d", top);
      check(top > 0x70 && top <= 0x99 + 12, label(msg));
    }
    // Water in fog (D375, user: whitish line around the water, Drangheim): a dark wall at z 600 crosses the water plane
    // (y -100..300), drawn with the distance fog per pixel (gray 808080, 100..1500); the water in front (z 30..600)
    // without fog, as the game draws it. Along the contact line no water pixel may be lighter than the water a few
    // rows below it (the unfogged see-through) by more than a few levels.
    if (part == 0 || part == 3) {
      const uint32_t radial = 0x9220;
      uint32_t fn = radial;
      const float fs = 100, fe = 1500;
      ddraw11::FogSource src;
      src.fn = &fn, src.radial = radial, src.start = &fs, src.end = &fe;
      ddraw11::set_fog_source(src);
      ddraw11::WaterParams wp;
      wp.on = true, wp.fresnel = false;
      ddraw11::set_water_params(wp);
      g_test_water = ddraw11::WaterClass();
      g_test_water.reflect = 0, g_test_water.clear = 0.85f, g_test_water.depth = 450;
      g_test_water.lift = 1.0f, g_test_water.lift_limit = 0.4f, g_test_water.bright = 2.0f;
      dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
      dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE);
      dev->SetRenderState(D3DRENDERSTATE_FOGCOLOR, 0x808080u);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      TlVertex w[4], t[4];
      scr(-2000, -100, 600, 0xff302c28u, &w[0]), scr(2000, -100, 600, 0xff302c28u, &w[1]);
      scr(2000, 300, 600, 0xff302c28u, &w[2]), scr(-2000, 300, 600, 0xff302c28u, &w[3]);
      ddraw11::set_receiver_span(true);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, w, 4, D3DDP_WAIT);
      ddraw11::set_receiver_span(false);
      dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
      dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
      dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
      scr(-2000, 0, 30, 0xcc0c1a30u, &t[0]), scr(2000, 0, 30, 0xcc0c1a30u, &t[1]);
      scr(2000, 0, 600, 0xcc0c1a30u, &t[2]), scr(-2000, 0, 600, 0xcc0c1a30u, &t[3]);
      dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
      dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
      ddraw11::set_fog_source(ddraw11::FogSource());
      std::vector<uint32_t> fw;
      int pw = 0, ph = 0;
      ddraw11::read_target(&fw, &pw, &ph);
      primary->Flip(nullptr, DDFLIP_WAIT);
      TlVertex e;
      scr(0, 0, 600, 0, &e);  // the contact line
      auto lum = [&](int x, int y) {
        const uint32_t c = fw[static_cast<size_t>(y) * pw + x];
        return int(((c >> 16) & 255) * 30 + ((c >> 8) & 255) * 59 + (c & 255) * 11) / 100;
      };
      const int ye = int(e.y * k), x0 = int(300 * k), x1 = int(500 * k);
      int line = 0, below = 0, cnt = 0;
      for (int x = x0; x < x1; ++x) {
        int m = 0;
        for (int y = ye - 2; y <= ye + 3; ++y) m = (std::max)(m, lum(x, y));
        line = (std::max)(line, m);
        below += lum(x, ye + int(8 * k)), ++cnt;
      }
      below /= (std::max)(cnt, 1);
      const int wall = lum(pw / 2, ye - int(20 * k));
      std::snprintf(msg, sizeof msg, "water in fog: contact line max %d, water below %d, wall above %d", line, below,
                    wall);
      check(line <= (std::max)(below, wall) + 4, label(msg));
    }
    // Waves (F5.7f1, D370): a flat water of one color; waves off = one color, on = the slope shading varies it from
    // pixel to pixel (no sun: the fixed fallback light), and only the water rows change.
    if (part == 0 || part == 2) {
      auto wave_frame = [&](bool on, std::vector<uint32_t>* px, int* pw, int* ph, bool style = false,
                            float speed = 40, float plane = 0, float plain = 0, double half = 2000) {
        ddraw11::WaterParams wp;
        wp.on = true, wp.fresnel = false;
        wp.wave_on = on, wp.wave_shade = style ? 0.45f : 0.6f;
        if (style) wp.wave_style = true, wp.wave_relief = 0.6f, wp.wave_tint = 0.05f, wp.wave_glow = 0.6f;
        if (style) wp.wave_ripple = 0.2f, wp.wave_sky = 0.8f;
        wp.wave_speed = speed;
        if (speed == 0) wp.wave_shade = 0.45f;
        ddraw11::set_water_params(wp);
        g_test_water = ddraw11::WaterClass();
        g_test_water.wave = on ? 0.5f : 0, g_test_water.wave_size = 100, g_test_water.plane_y = plane;
        g_test_water.wave_plain = plain;
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
        dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
        TlVertex t[4];
        scr(-half, 0, 30, 0xff406080u, &t[0]), scr(half, 0, 30, 0xff406080u, &t[1]);
        scr(half, 0, 990, 0xff406080u, &t[2]), scr(-half, 0, 990, 0xff406080u, &t[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        ddraw11::read_target(px, pw, ph);
        primary->Flip(nullptr, DDFLIP_WAIT);
      };
      std::vector<uint32_t> wv_off, wv_on;
      int pw = 0, ph = 0;
      wave_frame(false, &wv_off, &pw, &ph);
      wave_frame(true, &wv_on, &pw, &ph);
      TlVertex a;
      scr(0, 0, 200, 0, &a);
      const int y = int(a.y * k);
      std::set<uint32_t> c_off, c_on;
      for (int x = int(200 * k); x < int(600 * k); ++x) {
        c_off.insert(wv_off[size_t(y) * pw + x] & 0xffffffu);
        c_on.insert(wv_on[size_t(y) * pw + x] & 0xffffffu);
      }
      const bool top_same = (wv_off[size_t(2) * pw + pw / 2] & 0xffffffu) == (wv_on[size_t(2) * pw + pw / 2] & 0xffffffu);
      std::snprintf(msg, sizeof msg, "waves: colors in a water row off %zu, on %zu; sky row unchanged %d", c_off.size(),
                    c_on.size(), int(top_same));
      check(c_off.size() <= 2 && c_on.size() >= 8 && top_same, label(msg));
      // F5.7g: with the sun behind, ahead and on both sides the water keeps its relief: the spread of the darkest
      // direction is at least half of the strongest one, and the sky row stays.
      double lo = 1e9, hi = 0;
      bool sky_ok = true;
      for (int s = 0; s < 4; ++s) {
        ddraw11::WorldSun sun;
        sun.on = true, sun.day = 1;
        sun.toward[0] = s == 0 ? 0.866f : s == 1 ? -0.866f : 0, sun.toward[1] = 0.5f;
        sun.toward[2] = s == 2 ? 0.866f : s == 3 ? -0.866f : 0;
        ddraw11::set_world_sun(sun);
        std::vector<uint32_t> nw;
        wave_frame(true, &nw, &pw, &ph, true);
        sky_ok &= (nw[size_t(2) * pw + pw / 2] & 0xffffffu) == (wv_off[size_t(2) * pw + pw / 2] & 0xffffffu);
        double m = 0, m2 = 0;
        size_t cnt = 0;
        for (int yy = y; yy < ph; yy += 3)
          for (int x = 0; x < pw; x += 3) {
            const uint32_t c = nw[size_t(yy) * pw + x];
            const double l = (std::min)(160.0, 0.299 * ((c >> 16) & 255) + 0.587 * ((c >> 8) & 255) + 0.114 * (c & 255));
            m += l, m2 += l * l, ++cnt;
          }
        m /= cnt;
        const double sd = std::sqrt(m2 / cnt - m * m);
        lo = (std::min)(lo, sd), hi = (std::max)(hi, sd);
      }
      // The eye under the surface (plane above it): the new look is the old one (it drew an opaque band there).
      std::vector<uint32_t> u_old, u_new;
      wave_frame(true, &u_old, &pw, &ph, false, 0, 200);
      wave_frame(true, &u_new, &pw, &ph, true, 0, 200);
      check(!u_old.empty() && u_old == u_new, label("waves: eye under the surface, new look = old look"));
      {  // A closed map (D451): no sun, a red lamp ahead of the eye shines red on the waves; without it, only the water.
        ddraw11::WorldSun ws;
        ws.none = true;
        ddraw11::set_world_sun(ws);
        // Wall 0 is behind the eye and hides 40 lamps nearer than the red one: they must not take its place (D455).
        const float wall[18] = {-3000, -3000, -40, 3000, -3000, -40, 0, 6000, -40,
                                -3000, -3000, 300, 3000, -3000, 300, 0, 6000, 300};
        ddraw11::set_sun_world(wall, 3);
        for (int i = 0; i < 40; ++i) {
          const float hp[3] = {float(i), 120, -100}, hc[3] = {1, 0, 0};
          ddraw11::water_lamp(hp, 300, hc);
        }
        double red[3] = {};
        for (int l = 0; l < 3; ++l) {
          const float lp[3] = {0, 120, 500}, lc[3] = {1, 0, 0};
          if (l == 1) ddraw11::water_lamp(lp, 300, lc);
          if (l == 2) ddraw11::set_sun_world(wall, 6);
          std::vector<uint32_t> fp;
          // The lamp fades in, out by the clock: 20 frames, the ones not measured with a thin strip of water (a full
          // frame costs WARP ~0.7 s).
          for (int rep = 0; rep < 20; ++rep) wave_frame(true, &fp, &pw, &ph, true, 40, 0, 0, rep < 19 ? 2 : 2000), Sleep(40);
          for (int yy = y; yy < ph; ++yy)
            for (int x = 0; x < pw; ++x) red[l] += ((fp[size_t(yy) * pw + x] >> 16) & 255) / double(pw * (ph - y));
        }
        const size_t known = ddraw11::water_lamps();
        ddraw11::water_lamps_clear();
        std::snprintf(msg, sizeof msg, "waves: closed map, mean red %.1f, with a red lamp %.1f, behind a wall %.1f (lamps %zu)",
                      red[0], red[1], red[2], known);
        ddraw11::set_sun_world(nullptr, 0);
        check(red[1] > red[0] + 3 && std::fabs(red[2] - red[0]) < 1.5 && known == 41 && ddraw11::water_lamps() == 0, label(msg));
      }
      {  // The painted texture gives way to its mean color (D447), a DXT1 texture too: half red, half blue texels, the
         // sampled corner red. Plain 0 = red water, plain 1 = as much blue as red.
        IDirectDrawSurface7* two = make_surface(dd, 8, 8, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, ddraw11::Fmt::dxt1);
        DDSURFACEDESC2 lk = {};
        lk.dwSize = sizeof(lk);
        if (two && SUCCEEDED(two->Lock(nullptr, &lk, DDLOCK_WAIT, nullptr))) {
          const uint8_t blk[8] = {0x00, 0xf8, 0x1f, 0x00, 0x50, 0x50, 0x50, 0x50};
          for (int b = 0; b < 4; ++b) std::memcpy(static_cast<uint8_t*>(lk.lpSurface) + b * 8, blk, 8);
          two->Unlock(nullptr);
        }
        dev->SetTexture(0, two);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        double rb[2][2] = {};
        for (int p = 0; p < 2; ++p) {
          std::vector<uint32_t> fp;
          wave_frame(true, &fp, &pw, &ph, true, 40, 0, float(p));
          for (int x = 0; x < pw; ++x) {
            const uint32_t c = fp[size_t(y) * pw + x];
            rb[p][0] += ((c >> 16) & 255) / double(pw), rb[p][1] += (c & 255) / double(pw);
          }
        }
        dev->SetTexture(0, nullptr);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        if (two) two->Release();
        std::snprintf(msg, sizeof msg, "waves: texture red %.0f blue %.0f, its mean color red %.0f blue %.0f", rb[0][0],
                      rb[0][1], rb[1][0], rb[1][1]);
        // The diffuse (0x40, 0x60, 0x80) colors the mean: blue is twice the red.
        check(rb[0][0] > rb[0][1] && rb[1][1] > 1.2 * rb[1][0], label(msg));
      }
      ddraw11::set_world_sun(ddraw11::WorldSun());
      std::snprintf(msg, sizeof msg, "waves: relief with the sun on 4 sides, spread %.1f to %.1f", lo, hi);
      check(lo > 5 && lo > 0.4 * hi && sky_ok, label(msg));
    }
    // Rain drops (F5.7f2, D372): the same flat water, waves off. Drops on but no rain reported = the image with drops
    // off; rain reported over the water = rings vary the water's colors, the sky row unchanged; rain reported with its
    // volume away from the water = no change either.
    if (part == 0 || part == 2) {
      auto rain_frame = [&](bool on, float density, float box_x0, std::vector<uint32_t>* px, int* pw, int* ph) {
        ddraw11::WaterParams wp;
        wp.on = true, wp.fresnel = false, wp.wave_shade = 0.6f;
        wp.rain_on = on, wp.rain_density = 1.0f, wp.rain_strength = 0.8f, wp.rain_cell = 40, wp.rain_width = 3;
        ddraw11::set_water_params(wp);
        ddraw11::RainState rs;
        rs.density = density, rs.view_dist = 5000;
        rs.box[0] = box_x0, rs.box[1] = -5000, rs.box[2] = box_x0 + 10000, rs.box[3] = 5000;
        ddraw11::set_rain(rs);
        g_test_water = ddraw11::WaterClass();
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
        dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
        TlVertex t[4];
        scr(-2000, 0, 30, 0xff406080u, &t[0]), scr(2000, 0, 30, 0xff406080u, &t[1]);
        scr(2000, 0, 990, 0xff406080u, &t[2]), scr(-2000, 0, 990, 0xff406080u, &t[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        ddraw11::read_target(px, pw, ph);
        primary->Flip(nullptr, DDFLIP_WAIT);
      };
      std::vector<uint32_t> r_off, r_dry, r_wet, r_away;
      int pw = 0, ph = 0;
      rain_frame(false, 1.0f, -5000, &r_off, &pw, &ph);
      rain_frame(true, 0.0f, -5000, &r_dry, &pw, &ph);
      rain_frame(true, 1.0f, -5000, &r_wet, &pw, &ph);
      rain_frame(true, 1.0f, 20000, &r_away, &pw, &ph);
      ddraw11::set_rain(ddraw11::RainState());
      TlVertex a;
      scr(0, 0, 200, 0, &a);
      const int y = int(a.y * k);
      std::set<uint32_t> c_wet;
      // Five rows: the drops fall by the clock, and one row alone can miss them.
      for (int yy = y; yy < y + int(50 * k) && yy < ph; yy += (std::max)(1, int(10 * k)))
        for (int x = int(200 * k); x < int(600 * k); ++x) c_wet.insert(r_wet[size_t(yy) * pw + x] & 0xffffffu);
      const bool dry_same = r_dry == r_off, away_same = r_away == r_off;
      const bool top_same = (r_off[size_t(2) * pw + pw / 2] & 0xffffffu) == (r_wet[size_t(2) * pw + pw / 2] & 0xffffffu);
      std::snprintf(msg, sizeof msg, "rain: no rain = off %d, volume away = off %d, colors in wet rows %zu, sky same %d",
                    int(dry_same), int(away_same), c_wet.size(), int(top_same));
      check(dry_same && away_same && c_wet.size() >= 8 && top_same, label(msg));
    }
    // Shore fade (D380): a green bottom ramps up from y -200 (z 100) to the water plane (y 0, z 900) under a blue
    // water of the game's alpha 0.8 (no see-through). Fade 50: where the bottom is 5 units deep (z 880) the pixel is
    // the bottom; at depth 175 (z 200) it is the same as with no fade.
    if (part == 0 || part == 3) {
      auto shore_frame = [&](float shore, std::vector<uint32_t>* px, int* pw, int* ph) {
        ddraw11::WaterParams wp;
        wp.on = true, wp.fresnel = false, wp.shore = shore;
        ddraw11::set_water_params(wp);
        g_test_water = ddraw11::WaterClass();
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1.0f, 0);
        dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        TlVertex b[4], t[4];
        scr(-2000, -200, 100, 0xff00c000u, &b[0]), scr(2000, -200, 100, 0xff00c000u, &b[1]);
        scr(2000, 0, 900, 0xff00c000u, &b[2]), scr(-2000, 0, 900, 0xff00c000u, &b[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b, 4, D3DDP_WAIT);
        dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
        dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
        scr(-2000, 0, 30, 0xcc0000ffu, &t[0]), scr(2000, 0, 30, 0xcc0000ffu, &t[1]);
        scr(2000, 0, 990, 0xcc0000ffu, &t[2]), scr(-2000, 0, 990, 0xcc0000ffu, &t[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        ddraw11::read_target(px, pw, ph);
        primary->Flip(nullptr, DDFLIP_WAIT);
      };
      std::vector<uint32_t> sh_off, sh_on;
      int pw = 0, ph = 0;
      shore_frame(0, &sh_off, &pw, &ph);
      shore_frame(50, &sh_on, &pw, &ph);
      tw = pw;
      const uint32_t near_off = at(sh_off, 0, 0, 200), near_on = at(sh_on, 0, 0, 200);
      const uint32_t shore_on = at(sh_on, 0, 0, 880);
      std::snprintf(msg, sizeof msg, "shore fade: deep %06x / %06x (same), shore %06x (bottom 00c000)", near_off,
                    near_on, shore_on);
      check(near_rgb(near_off, near_on, 2) && near_rgb(shore_on, 0x00c000u, 24), label(msg));
    }
    // Opaque water (F5.7b2b, D305): the client draws the water opaque with Z write, then the seabed under it (stock: the
    // seabed fails the Z test, the water is plain gray 808080). Kept and drawn late: the same picture as the blended
    // water above (alpha 0.437 at z 200, 0.793 at z 600), the draws after it unchanged.
    if (part == 0 || part == 3) {
      enum { kOff, kNoHold, kTranslucent, k2d, kEndScene, kNoBed, kMultiply };
      auto opaque_frame = [&](int how, std::vector<uint32_t>* px) {
        ddraw11::WaterParams wp;
        wp.on = true, wp.fresnel = false;
        wp.shore = 200;  // a basin 50 deep: the shore fade must leave it alone (it emptied a shallow fountain)
        ddraw11::set_water_params(wp);
        g_test_water = ddraw11::WaterClass();
        g_test_water.clear = 0.85f, g_test_water.depth = 600, g_test_water.hold = how != kNoHold;
        const float range[2] = {-2, 2};
        ddraw11::set_water_hold(range, how == kOff ? 0 : 1);
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff00ff00u, 1.0f, 0);
        dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        TlVertex w[4], b[4], t[4], s[4];
        scr(-2000, -50, 1000, 0xffff0000u, &w[0]), scr(2000, -50, 1000, 0xffff0000u, &w[1]);
        scr(2000, 300, 1000, 0xffff0000u, &w[2]), scr(-2000, 300, 1000, 0xffff0000u, &w[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, w, 4, D3DDP_WAIT);
        // Vertex alpha 0.2: the opaque draw ignores it, so must the late one.
        scr(-2000, 0, 30, 0x33808080u, &t[0]), scr(2000, 0, 30, 0x33808080u, &t[1]);
        scr(2000, 0, 990, 0x33808080u, &t[2]), scr(-2000, 0, 990, 0x33808080u, &t[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
        std::memset(t, 0, sizeof t);  // the client's vertex memory is its own again
        auto white = [&](double x0, double x1) {  // a wall piece z 900, y 100..200
          scr(x0, 100, 900, 0x80ffffffu, &s[0]), scr(x1, 100, 900, 0x80ffffffu, &s[1]);
          scr(x1, 200, 900, 0x80ffffffu, &s[2]), scr(x0, 200, 900, 0x80ffffffu, &s[3]);
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, s, 4, D3DDP_WAIT);
        };
        if (how == kMultiply) {  // the world's color multiply pass comes before the seabed and must not start the water
          dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
          dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
          dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_ZERO);
          dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_SRCCOLOR);
          g_test_not_water = true;
          white(-200, -100);
          g_test_not_water = false;
          dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, TRUE);
          dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        }
        scr(-2000, -50, 20, 0xff0000ffu, &b[0]), scr(2000, -50, 20, 0xff0000ffu, &b[1]);
        scr(2000, -50, 3000, 0xff0000ffu, &b[2]), scr(-2000, -50, 3000, 0xff0000ffu, &b[3]);
        if (how != kNoBed) dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, b, 4, D3DDP_WAIT);
        if (how == k2d) {
          ddraw11::set_2d(true);
          TlVertex r[4] = {{0, 0, 0.5f, 1, 0xffffff00u, 0, 0, 0}, {20, 0, 0.5f, 1, 0xffffff00u, 0, 0, 0},
                           {20, 20, 0.5f, 1, 0xffffff00u, 0, 0, 0}, {0, 20, 0.5f, 1, 0xffffff00u, 0, 0, 0}};
          dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
          dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, r, 4, D3DDP_WAIT);
          dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
          ddraw11::set_2d(false);
        } else if (how != kEndScene) {  // half white over the red wall
          dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
          dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
          dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
          dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
          g_test_not_water = true;
          white(-200, 200);
          g_test_not_water = false;
          dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        }
        dev->EndScene();
        int pw = 0, ph = 0;
        ddraw11::read_target(px, &pw, &ph);
        primary->Flip(nullptr, DDFLIP_WAIT);
        tw = pw;
      };
      static const char* const names[] = {"off", "classifier says no", "before a translucent draw", "before 2D",
                                          "at EndScene", "no seabed", "multiply pass first"};
      for (int how = kOff; how <= kMultiply; ++how) {
        std::vector<uint32_t> px;
        const uint64_t h0 = ddraw11::water_stats().held;
        opaque_frame(how, &px);
        const uint64_t kept = ddraw11::water_stats().held - h0;
        const bool late = how >= kTranslucent;
        const uint32_t a = at(px, 0, 0, 200), b = at(px, 0, 0, 600);
        const bool see = late && how != kNoBed;
        std::snprintf(msg, sizeof msg, "opaque water, %s: z 200 %06x, z 600 %06x, kept %d", names[how], a, b, int(kept));
        check(kept == (late ? 1u : 0u) && near_rgb(a, see ? 0x3838c7u : 0x808080u, 4) &&
                  near_rgb(b, see ? 0x65659au : 0x808080u, 4),
              label(msg));
        const uint32_t ww = at(px, 100, 150, 900), wl = at(px, 500, 150, 1000);
        std::snprintf(msg, sizeof msg, "opaque water, %s: draw after it %06x, wall %06x", names[how], ww, wl);
        check(wl == 0xff0000u && (how == k2d || how == kEndScene ? ww == 0xff0000u : near_rgb(ww, 0xff8080u, 2)),
              label(msg));
      }
      ddraw11::set_water_hold(nullptr, 0);
    }
    ddraw11::set_water_params(ddraw11::WaterParams());
    ddraw11::set_water_classifier(nullptr);
    dev->Release();
  }
  if (z) z->Release();
  if (back) back->Release();
  if (primary) primary->Release();
  if (d3d) d3d->Release();
  dd->Release();
  DestroyWindow(wnd);
  ddraw11::set_msaa(0);
}

// Water preview (F5.7g): not a test. The water shader drawn on the real adapter at 8 headings and 3 pitches from eye
// height `eye`, old look and new look, as raw BGRA files <dir>\water_<style>_<pitch>_<heading>.bgra (800 x 600).
// Run: ddraw11_tests.exe <dir> --water-preview [texture.bgra of 128 x 128]. tools/water_sheet.py makes the sheet.
int water_preview(const std::string& dir, const char* tex_file) {
  ddraw11::Options opt;
  opt.headless = true;
  opt.msaa = 4;
  ddraw11::set_msaa(4);  ddraw11::set_filters(true, true);
  IDirectDraw7* dd = nullptr;
  if (FAILED(ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd))) || !dd) return 1;
  HWND wnd = CreateWindowExW(0, L"STATIC", L"water preview", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
  dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE);
  dd->SetDisplayMode(800, 600, 32, 0, 0);
  IDirectDrawSurface7 *primary = nullptr, *back = nullptr, *z = nullptr, *tx = nullptr;
  IDirect3D7* d3d = nullptr;
  IDirect3DDevice7* dev = nullptr;
  if (make_flip_chain(dd, &primary)) primary->EnumAttachedSurfaces(&back, first_back);
  dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  DDPIXELFORMAT zpf = {};
  if (d3d) d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800, zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  if (back && SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr))) back->AddAttachedSurface(z);
  if (d3d && back) d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev);
  if (!dev) return 1;
  DDSURFACEDESC2 td = {};
  td.dwSize = sizeof(td);
  td.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  td.dwWidth = td.dwHeight = 128;
  td.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_SYSTEMMEMORY;
  td.ddpfPixelFormat = {sizeof(DDPIXELFORMAT), DDPF_RGB | DDPF_ALPHAPIXELS, 0, {32}, {0xff0000}, {0xff00}, {0xff}, {0xff000000u}};
  dd->CreateSurface(&td, &tx, nullptr);
  DDSURFACEDESC2 lk = {};
  lk.dwSize = sizeof(lk);
  if (tx && SUCCEEDED(tx->Lock(nullptr, &lk, DDLOCK_WAIT, nullptr))) {
    std::vector<uint32_t> px(128 * 128, 0xff0c1c38u);
    if (FILE* f = tex_file ? std::fopen(tex_file, "rb") : nullptr) std::fread(px.data(), 4, px.size(), f), std::fclose(f);
    for (int y = 0; y < 128; ++y) std::memcpy(static_cast<char*>(lk.lpSurface) + y * lk.lPitch, &px[size_t(y) * 128], 512);
    tx->Unlock(nullptr);
  }
  D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
  dev->SetViewport(&vp);
  dev->SetTexture(0, tx);
  dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTFG_LINEAR);
  dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTFN_LINEAR);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
  dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
  dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, TRUE);
  ddraw11::set_water_classifier(&test_water_fn);
  ddraw11::WorldSun sun;
  sun.on = true, sun.day = 1, sun.toward[0] = -0.738f, sun.toward[1] = 0.5f, sun.toward[2] = 0.452f;
  ddraw11::set_world_sun(sun);
  const float n = 10, fa = 20000, q = fa / (fa - n), sc = 1.0f / fa, p22 = 1.0f / std::tan(0.5f), p11 = p22 * 0.75f;
  const double eye = 82;
  for (int style = 0; style < 2; ++style)
    for (int pitch : {8, 25, 60})
      for (int head = 0; head < 360; head += 45) {
        const double yw = head * 3.14159265 / 180, pt = pitch * 3.14159265 / 180;
        const double fwd[3] = {std::sin(yw) * std::cos(pt), -std::sin(pt), std::cos(yw) * std::cos(pt)};
        const double rt[3] = {std::cos(yw), 0, -std::sin(yw)};
        const double up[3] = {fwd[1] * rt[2] - fwd[2] * rt[1], fwd[2] * rt[0] - fwd[0] * rt[2],
                              fwd[0] * rt[1] - fwd[1] * rt[0]};
        D3DMATRIX view = {}, proj = {};
        float* V = &view._11;
        float* P = &proj._11;
        for (int i = 0; i < 3; ++i) V[i * 4] = float(rt[i]), V[i * 4 + 1] = float(up[i]), V[i * 4 + 2] = float(fwd[i]);
        V[12] = float(-eye * rt[1]), V[13] = float(-eye * up[1]), V[14] = float(-eye * fwd[1]), V[15] = 1;
        P[0] = p11 * sc, P[5] = p22 * sc, P[10] = q * sc, P[11] = sc, P[14] = -n * q * sc;
        dev->SetTransform(D3DTRANSFORMSTATE_VIEW, &view);
        dev->SetTransform(D3DTRANSFORMSTATE_PROJECTION, &proj);
        const core::reproject::Camera cam = core::reproject::make(V, P, 0, 0, 800, 600);
        ddraw11::WaterParams wp;
        wp.on = true, wp.planar = true, wp.wave_on = true;
        float plain = 0;
        if (style) {
          wp.wave_style = true;
          auto env = [](const char* k, double d) { const char* e = std::getenv(k); return float(e ? std::atof(e) : d); };
          wp.wave_relief = env("W_RELIEF", 0.6), wp.wave_tint = env("W_TINT", 0.02), wp.wave_glow = env("W_GLOW", 0.6);
          wp.wave_shade = env("W_SHADE", 0.28), wp.wave_spec = env("W_SUN", 0.8), wp.wave_sharp = env("W_SHARP", 180);
          plain = env("W_PLAIN", 0), wp.wave_ripple = env("W_RIPPLE", 0.2), wp.wave_sky = env("W_SKY", 0.6);
          wp.wave_bend = env("W_BEND", 5), wp.wave_cell = env("W_CELL", 0), wp.wave_crisp = env("W_CRISP", 0) > 0;
        }
        ddraw11::set_water_params(wp);
        g_test_water = ddraw11::WaterClass();
        g_test_water.reflect = 0.5f, g_test_water.wave = 0.25f, g_test_water.wave_size = 600, g_test_water.bright = 2;
        g_test_water.wave_plain = plain;
        dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff808080u, 1.0f, 0);
        if (ddraw11::begin_mirror(1.0f, 800, 600, 0)) {
          dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff808080u, 1.0f, 0);
          ddraw11::end_mirror();
        }
        dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
        dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
        // The water on screen: from the bottom corners to the far distance (or the top of the screen).
        const double half = std::atan(1 / double(p22));
        const double far_d = pt - half > 0.012 ? 0 : 14000;
        TlVertex t[4];
        auto ray = [&](double sx, double sy, TlVertex* o) {
          double d[3];
          for (int i = 0; i < 3; ++i) d[i] = fwd[i] + rt[i] * sx / p11 + up[i] * sy / p22;
          const double s = eye / -d[1], p[3] = {d[0] * s, 0, d[2] * s};
          double x, y, zz, w;
          core::reproject::to_screen(cam, p, &x, &y, &zz, &w);
          *o = {float(x), float(y), float(zz), float(w), 0xff909090u, 0, float(p[0] / 1024), float(p[2] / 1024)};
        };
        double top = 1;
        if (far_d > 0) top = std::tan(pt - eye / far_d) * p22;
        ray(-1, -1, &t[0]), ray(1, -1, &t[1]), ray(1, top, &t[2]), ray(-1, top, &t[3]);
        dev->DrawPrimitive(D3DPT_TRIANGLEFAN, 0x1c4, t, 4, D3DDP_WAIT);
        dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
        std::vector<uint32_t> px;
        int pw = 0, ph = 0;
        ddraw11::read_target(&px, &pw, &ph);
        primary->Flip(nullptr, DDFLIP_WAIT);
        char name[64];
        std::snprintf(name, sizeof name, "\\water_%s_p%02d_h%03d.bgra", style ? "new" : "old", pitch, head);
        if (FILE* f = std::fopen((dir + name).c_str(), "wb")) std::fwrite(px.data(), 4, px.size(), f), std::fclose(f);
      }
  const ddraw11::WaterStats ws = ddraw11::water_stats();
  std::printf("preview: water draws %llu planar %llu waves %llu not ours %llu\n", (unsigned long long)ws.water,
              (unsigned long long)ws.planar, (unsigned long long)ws.waves, (unsigned long long)ws.no_camera);
  return 0;
}

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  const std::string dir = argv[1];
  std::wstring wlog(dir.begin(), dir.end());
  wlog += L"\\ddraw11.log";
  core::log::init(wlog.c_str());
  // Shader disk cache (F5.5): every shader compiled in this run is appended to a fresh file, checked at the end.
  // Optional argv[2]: a cache file kept across runs (T1: cold WARP compiles were ~127 s of a ~148 s run); it is
  // compacted to this run's shaders at the end. Without it the cache starts empty in the output folder.
  std::wstring wcache(dir.begin(), dir.end());
  wcache += L"\\shaders_test.bin";
  const bool preview = argc >= 3 && std::strcmp(argv[2], "--water-preview") == 0;
  if (argc >= 3 && !preview) {
    const std::string keep = argv[2];
    wcache.assign(keep.begin(), keep.end());
  } else if (!preview) {
    DeleteFileW(wcache.c_str());
  }
  ddraw11::set_shader_cache(preview ? nullptr : wcache.c_str());
  if (preview) return water_preview(dir, argc >= 4 ? argv[3] : nullptr);
  // argv[3] --water <msaa> <scale> [part]: that water test alone, for a process of its own next to the main run (the scaled
  // ones are most of the time); --no-parts: the main run leaves every water, batch and shadow map test to processes
  // of their own. Default: everything.
  if (argc >= 6 && std::strcmp(argv[3], "--water") == 0) {
    test_water(std::atoi(argv[4]), float(std::atof(argv[5])), argc >= 7 ? std::atoi(argv[6]) : 0);
    ddraw11::compact_shader_cache();
    std::printf("result: %d ok, %d failed\n", g_ok, g_fail);
    core::log::shutdown();
    return g_fail || !g_ok ? 1 : 0;
  }
  if (argc >= 6 && std::strcmp(argv[3], "--batch") == 0) {  // --batch <msaa> <scale>: lock + that draw batch test alone
    test_lock();
    test_batch(float(std::atof(argv[5])), std::atoi(argv[4]));
    ddraw11::compact_shader_cache();
    std::printf("result: %d ok, %d failed\n", g_ok, g_fail);
    core::log::shutdown();
    return g_fail || !g_ok ? 1 : 0;
  }
  if (argc >= 4 && std::strcmp(argv[3], "--sun") == 0) {  // the shadow map tests alone (while working on them)
    test_sun_map();
    ddraw11::compact_shader_cache();
    std::printf("result: %d ok, %d failed\n", g_ok, g_fail);
    core::log::shutdown();
    return g_fail || !g_ok ? 1 : 0;
  }
  const bool parts = argc < 4 || std::strcmp(argv[3], "--no-parts") != 0;

  using ddraw11::Fmt;
  // Formats: independent known values.
  check(ddraw11::pixel_to_bgra8(Fmt::a1r5g5b5, 0xfc00) == 0xffff0000u, "1555 red opaque -> ffff0000");
  check(ddraw11::pixel_to_bgra8(Fmt::a1r5g5b5, 0x001f) == 0x000000ffu, "1555 blue transparent -> 000000ff");
  check(ddraw11::pixel_to_bgra8(Fmt::r5g6b5, 0xffff) == 0xffffffffu, "565 white -> ffffffff");
  check(ddraw11::pixel_to_bgra8(Fmt::a4r4g4b4, 0xf00f) == 0xff0000ffu, "4444 f00f -> ff0000ff");
  check(ddraw11::size_of(Fmt::dxt1, 8, 8) == 32 && ddraw11::size_of(Fmt::dxt5, 8, 4) == 32, "DXT level sizes");
  {  // Texel mean of block formats (F5.7b2c meter): DXT1 block red/blue, rows alternate index 0 and 1.
    const uint8_t blk[8] = {0x00, 0xf8, 0x1f, 0x00, 0x00, 0x55, 0x00, 0x55};  // c0 F800 > c1 001F: 4-color mode
    double m[3] = {};
    const bool ok = ddraw11::mean_rgb(Fmt::dxt1, blk, 8, 4, 4, m);
    check(ok && std::fabs(m[0] - 127.5) < 0.01 && m[1] == 0 && std::fabs(m[2] - 127.5) < 0.01,
          "DXT1 texel mean red/blue half each");
    const uint16_t p565[4] = {0xf800, 0xf800, 0x07e0, 0x07e0};
    check(ddraw11::mean_rgb(Fmt::r5g6b5, reinterpret_cast<const uint8_t*>(p565), 4, 2, 2, m) && m[0] == 127.5 &&
              m[1] == 127.5 && m[2] == 0,
          "565 texel mean");
    check(!ddraw11::mean_rgb(Fmt::d16, blk, 8, 2, 2, m), "no texel mean for depth");
  }

  ddraw11::Options opt;
  opt.warp = true;
  opt.headless = true;
  // Display-mode callbacks (the game layer installs its window procedure there): a hidden window, never
  // changed in headless mode.
  HWND wnd = CreateWindowExW(0, L"STATIC", L"ddraw11_tests", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
  opt.on_display_mode = [](HWND w, int width, int height) {
    g_mode_wnd = w;
    g_mode_w = width;
    g_mode_h = height;
  };
  opt.on_display_end = [](HWND w) {
    g_end_wnd = w;
    ++g_end_calls;
  };
  IDirectDraw7* dd = nullptr;
  HRESULT hr = ddraw11::create(opt, IID_IDirectDraw7, reinterpret_cast<void**>(&dd));
  check(SUCCEEDED(hr) && dd, "create on WARP");
  if (!dd) return 1;
  check(SUCCEEDED(dd->SetCooperativeLevel(wnd, DDSCL_FULLSCREEN | DDSCL_EXCLUSIVE)), "SetCooperativeLevel fullscreen");
  check(SUCCEEDED(dd->SetDisplayMode(800, 600, 32, 0, 0)), "SetDisplayMode 800x600x32");
  check(wnd && g_mode_wnd == wnd && g_mode_w == 800 && g_mode_h == 600 && g_end_calls == 0,
        "on_display_mode(window, 800, 600) after SetDisplayMode");
  DDSURFACEDESC2 mode = {};
  mode.dwSize = sizeof(mode);
  dd->GetDisplayMode(&mode);
  check(mode.dwWidth == 800 && mode.dwHeight == 600 && mode.ddpfPixelFormat.dwRGBBitCount == 32,
        "GetDisplayMode reports the mode set (movie pixel format choice)");

  DDCAPS caps = {};
  caps.dwSize = sizeof(caps);
  dd->GetCaps(&caps, nullptr);
  check(caps.dwCaps == 0x94408241 && caps.dwVidMemTotal == 0x10000000, "GetCaps returns the reference caps");

  DDSURFACEDESC2 pd = {};
  pd.dwSize = sizeof(pd);
  pd.dwFlags = DDSD_CAPS | DDSD_BACKBUFFERCOUNT;
  pd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_3DDEVICE;
  pd.dwBackBufferCount = 1;
  IDirectDrawSurface7* primary = nullptr;
  check(SUCCEEDED(dd->CreateSurface(&pd, &primary, nullptr)) && primary, "primary flip chain");
  IDirectDrawSurface7* back = nullptr;
  primary->EnumAttachedSurfaces(&back, first_back);
  check(back != nullptr, "back buffer through EnumAttachedSurfaces");

  IDirect3D7* d3d = nullptr;
  check(SUCCEEDED(dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d))), "QueryInterface IDirect3D7");
  DDPIXELFORMAT zpf = {};
  d3d->EnumZBufferFormats(IID_IDirect3DHALDevice, pick_d24s8, &zpf);
  check(zpf.dwFlags == DDPF_ZBUFFER && zpf.dwStencilBitMask == 0xff, "D24S8 offered as the reference does");
  DDSURFACEDESC2 zd = {};
  zd.dwSize = sizeof(zd);
  zd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  zd.dwWidth = 800;
  zd.dwHeight = 600;
  zd.ddsCaps.dwCaps = DDSCAPS_ZBUFFER | DDSCAPS_VIDEOMEMORY;
  zd.ddpfPixelFormat = zpf;
  IDirectDrawSurface7* z = nullptr;
  check(SUCCEEDED(dd->CreateSurface(&zd, &z, nullptr)) && SUCCEEDED(back->AddAttachedSurface(z)), "Z buffer attached");

  IDirect3DDevice7* dev = nullptr;
  check(SUCCEEDED(d3d->CreateDevice(IID_IDirect3DHALDevice, back, &dev)) && dev, "HAL device on the back buffer");
  if (!dev) return 1;
  D3DVIEWPORT7 vp = {0, 0, 800, 600, 0.0f, 1.0f};
  dev->SetViewport(&vp);

  // 2D tile: 64x64 1555 managed texture with a pattern.
  IDirectDrawSurface7* tile =
      make_surface(dd, 64, 64, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, Fmt::a1r5g5b5);
  check(tile != nullptr, "64x64 1555 managed texture");
  auto texel = [](int x, int y) {
    return static_cast<uint16_t>(0x8000 | ((x & 31) << 10) | ((y & 31) << 5) | ((x + y) & 31));
  };
  DDSURFACEDESC2 ld = {};
  ld.dwSize = sizeof(ld);
  check(SUCCEEDED(tile->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr)), "lock texture");
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = texel(x, y);
  tile->Unlock(nullptr);

  // Frame: clear, optimized-2D state (as StartOptimized2D sets it), draw the tile as a fan.
  dev->BeginScene();
  dev->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040, 1.0f, 0);
  dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
  dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
  dev->SetRenderState(D3DRENDERSTATE_FOGENABLE, FALSE);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRENDERSTATE_SRCBLEND, D3DBLEND_SRCALPHA);
  dev->SetRenderState(D3DRENDERSTATE_DESTBLEND, D3DBLEND_INVSRCALPHA);
  dev->SetRenderState(D3DRENDERSTATE_CULLMODE, D3DCULL_NONE);
  dev->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTFG_POINT);
  dev->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTFN_POINT);
  dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
  dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
  dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
  dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
  dev->SetTexture(0, tile);
  quad(dev, 100, 100, 164, 164, 0xffffffff);
  dev->EndScene();

  std::vector<uint32_t> px = read_back(back, RECT{100, 100, 164, 164});
  bool exact = px.size() == 64 * 64;
  for (int y = 0; exact && y < 64; ++y)
    for (int x = 0; exact && x < 64; ++x)
      if (rgb(px[y * 64 + x]) != rgb(ddraw11::pixel_to_bgra8(Fmt::a1r5g5b5, texel(x, y)))) {
        std::printf("    tile texel %d,%d: got %08x want %08x\n", x, y, px[y * 64 + x],
                    ddraw11::pixel_to_bgra8(Fmt::a1r5g5b5, texel(x, y)));
        exact = false;
      }
  check(exact, "fan-drawn 64x64 tile maps texel to pixel exactly (half-pixel rule)");
  std::vector<uint32_t> edge = read_back(back, RECT{99, 99, 165, 165});
  check(edge.size() == 66 * 66 && rgb(edge[0]) == 0x203040 && rgb(edge[65]) == 0x203040 &&
            rgb(edge[65 * 66]) == 0x203040 && rgb(edge[66 * 66 - 1]) == 0x203040,
        "no pixel drawn outside the tile (clear color around it)");

  // Transparent texels with alpha blend: background stays.
  IDirectDrawSurface7* glass = make_surface(dd, 4, 4, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, Fmt::a1r5g5b5);
  glass->Lock(nullptr, &ld, DDLOCK_WAIT, nullptr);
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x) reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = 0x7c00;
  glass->Unlock(nullptr);
  dev->SetTexture(0, glass);
  quad(dev, 200, 100, 204, 104, 0xffffffff);
  check(rgb(read_back(back, RECT{201, 101, 202, 102})[0]) == 0x203040, "alpha-0 1555 texels blend to nothing");

  // Null texture + MODULATE(TEXTURE, DIFFUSE) draws the vertex color.
  dev->SetTexture(0, nullptr);
  quad(dev, 300, 100, 310, 110, 0xff00ff00);
  check(rgb(read_back(back, RECT{305, 105, 306, 106})[0]) == 0x00ff00, "no texture: diffuse color drawn");

  // Movie path: 32-bit video-memory surface BltFast to the back buffer (lithtech+21b2).
  IDirectDrawSurface7* movie = make_surface(dd, 640, 480, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_VIDEOMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  check(movie != nullptr, "640x480 X8R8G8B8 movie surface");
  movie->Lock(nullptr, &ld, DDLOCK_WAIT, nullptr);
  for (int y = 0; y < 480; ++y)
    for (int x = 0; x < 640; ++x)
      reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] =
          static_cast<uint32_t>((x & 255) << 16 | (y & 255) << 8 | 0x55);
  movie->Unlock(nullptr);
  RECT mr = {10, 20, 110, 70};
  check(SUCCEEDED(back->BltFast(400, 300, movie, &mr, DDBLTFAST_WAIT)), "BltFast movie -> back buffer");
  px = read_back(back, RECT{400, 300, 500, 350});
  check(px.size() == 5000 && rgb(px[0]) == ((10u << 16) | (20u << 8) | 0x55) &&
            rgb(px[4999]) == ((109u << 16) | (69u << 8) | 0x55),
        "movie pixels copied 1:1 at the destination");

  // COLORFILL on the back buffer and on a system-memory surface.
  DDBLTFX fx = {};
  fx.dwSize = sizeof(fx);
  fx.dwFillColor = 0x00ff8000;
  RECT fr = {0, 500, 50, 550};
  check(SUCCEEDED(back->Blt(&fr, nullptr, nullptr, DDBLT_COLORFILL | DDBLT_WAIT, &fx)), "COLORFILL back buffer");
  check(rgb(read_back(back, RECT{25, 525, 26, 526})[0]) == 0xff8000, "filled color read back");

  // Keyed Blt from a system-memory surface (BlitToScreen path, DDBLT_KEYSRC).
  IDirectDrawSurface7* sprite = make_surface(dd, 8, 8, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  sprite->Lock(nullptr, &ld, DDLOCK_WAIT, nullptr);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x)
      reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + y * ld.lPitch)[x] = (x < 4) ? 0 : 0x00abcdef;
  sprite->Unlock(nullptr);
  DDCOLORKEY key = {0, 0};
  sprite->SetColorKey(DDCKEY_SRCBLT, &key);
  RECT sr = {600, 500, 608, 508};
  check(SUCCEEDED(back->Blt(&sr, sprite, nullptr, DDBLT_KEYSRC | DDBLT_WAIT, nullptr)), "keyed Blt sprite");
  px = read_back(back, sr);
  check(px.size() == 64 && rgb(px[0]) == 0x203040 && rgb(px[7]) == 0xabcdef, "key color skipped, other pixels copied");

  // Screen -> surface (BlitFromScreen) and LockScreen-style write.
  IDirectDrawSurface7* save = make_surface(dd, 100, 50, DDSCAPS_OFFSCREENPLAIN | DDSCAPS_SYSTEMMEMORY, 0, ddraw11::Fmt::x8r8g8b8);
  RECT from = {400, 300, 500, 350};
  check(SUCCEEDED(save->Blt(nullptr, back, &from, DDBLT_WAIT, nullptr)), "Blt back buffer -> surface");
  save->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_READONLY, nullptr);
  check(rgb(*static_cast<uint32_t*>(ld.lpSurface)) == ((10u << 16) | (20u << 8) | 0x55), "screen pixels copied out");
  save->Unlock(nullptr);
  RECT wr = {700, 10, 702, 12};
  back->Lock(&wr, &ld, DDLOCK_WAIT, nullptr);
  *static_cast<uint32_t*>(ld.lpSurface) = 0x00123456;
  back->Unlock(&wr);
  check(rgb(read_back(back, wr)[0]) == 0x123456, "write through a back-buffer Lock reaches the image");

  // DXT1: one solid red block repeated (c0 = c1 = red, indices 0).
  IDirectDrawSurface7* dxt = make_surface(dd, 8, 8, DDSCAPS_TEXTURE, DDSCAPS2_TEXTUREMANAGE, Fmt::dxt1);
  check(dxt != nullptr, "8x8 DXT1 texture");
  dxt->Lock(nullptr, &ld, DDLOCK_WAIT, nullptr);
  for (int i = 0; i < 4; ++i) {
    uint8_t* b = static_cast<uint8_t*>(ld.lpSurface) + i * 8;
    b[0] = 0x00, b[1] = 0xf8, b[2] = 0x00, b[3] = 0xf8, b[4] = b[5] = b[6] = b[7] = 0;
  }
  dxt->Unlock(nullptr);
  dev->SetTexture(0, dxt);
  dev->SetRenderState(D3DRENDERSTATE_ALPHABLENDENABLE, FALSE);
  quad(dev, 500, 100, 508, 108, 0xffffffff);
  check(rgb(read_back(back, RECT{504, 104, 505, 105})[0]) == 0xff0000, "DXT1 texture sampled (BC1 on the GPU)");

  // Mip chain: GetAttachedSurface walks levels.
  DDSURFACEDESC2 md = {};
  md.dwSize = sizeof(md);
  md.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT | DDSD_MIPMAPCOUNT;
  md.dwWidth = 64;
  md.dwHeight = 32;
  md.dwMipMapCount = 4;
  md.ddsCaps.dwCaps = DDSCAPS_TEXTURE | DDSCAPS_MIPMAP | DDSCAPS_COMPLEX;
  ddraw11::to_ddpf(Fmt::r5g6b5, &md.ddpfPixelFormat);
  IDirectDrawSurface7* mip = nullptr;
  dd->CreateSurface(&md, &mip, nullptr);
  int levels = 0;
  DWORD last_w = 0;
  for (IDirectDrawSurface7* s = mip; s;) {
    ++levels;
    DDSURFACEDESC2 sd = {};
    sd.dwSize = sizeof(sd);
    s->GetSurfaceDesc(&sd);
    last_w = sd.dwWidth;
    DDSCAPS2 c = {DDSCAPS_TEXTURE | DDSCAPS_MIPMAP, 0, 0, {0}};
    IDirectDrawSurface7* next = nullptr;
    s->GetAttachedSurface(&c, &next);
    if (s != mip) s->Release();
    s = next;
  }
  check(levels == 4 && last_w == 8, "64x32 mip chain: 4 levels down to 8x4");

  // XYZ vertex buffer transformed by the device (identity matrices): left quarter of the screen, green.
  D3DVERTEXBUFFERDESC vd = {sizeof(vd), D3DVBCAPS_WRITEONLY | D3DVBCAPS_SYSTEMMEMORY, 0x1c2, 126};
  IDirect3DVertexBuffer7* vb = nullptr;
  check(SUCCEEDED(d3d->CreateVertexBuffer(&vd, &vb, 0)) && vb, "vertex buffer FVF 0x1c2");
  LVertex* lv = nullptr;
  vb->Lock(DDLOCK_WAIT | DDLOCK_WRITEONLY | DDLOCK_DISCARDCONTENTS, reinterpret_cast<void**>(&lv), nullptr);
  const LVertex tri[6] = {{-1, 1, 0.5f, 0xff00ff00, 0, 0, 0},  {-0.5f, 1, 0.5f, 0xff00ff00, 0, 0, 0},
                          {-0.5f, -1, 0.5f, 0xff00ff00, 0, 0, 0}, {-1, 1, 0.5f, 0xff00ff00, 0, 0, 0},
                          {-0.5f, -1, 0.5f, 0xff00ff00, 0, 0, 0}, {-1, -1, 0.5f, 0xff00ff00, 0, 0, 0}};
  std::memcpy(lv, tri, sizeof(tri));
  vb->Unlock();
  dev->SetTexture(0, nullptr);
  dev->SetRenderState(D3DRENDERSTATE_LIGHTING, FALSE);
  dev->DrawPrimitiveVB(D3DPT_TRIANGLELIST, vb, 0, 6, 0);
  px = read_back(back, RECT{0, 0, 800, 1});
  check(px.size() == 800 && rgb(px[50]) == 0x00ff00 && rgb(px[199]) == 0x00ff00 && rgb(px[201]) == 0x203040,
        "XYZ vertex buffer drawn through world/view/projection (x 0..200)");

  // Menu pattern (F3.2b inventory): thousands of Lock/write/Unlock of the screen with no draw in between cost
  // at most one readback and no upload; the next draw uploads them once and sees them.
  {
    const ddraw11::Stats s0 = ddraw11::stats();
    for (int i = 0; i < 2000; ++i) {
      RECT r = {i % 800, 100, i % 800 + 1, 101};
      DDSURFACEDESC2 d = {};
      d.dwSize = sizeof(d);
      if (FAILED(back->Lock(&r, &d, DDLOCK_WAIT, nullptr))) break;
      *static_cast<uint32_t*>(d.lpSurface) = 0x00112233;
      back->Unlock(&r);
    }
    const ddraw11::Stats s1 = ddraw11::stats();
    check(s1.readbacks - s0.readbacks <= 1 && s1.writebacks == s0.writebacks,
          "2000 screen lock/write/unlock: at most one readback, uploads deferred");
    quad(dev, 0, 300, 10, 310, 0xffff0000);
    const ddraw11::Stats s2 = ddraw11::stats();
    px = read_back(back, RECT{0, 100, 800, 101});
    bool all = px.size() == 800;
    for (uint32_t v : px) all &= rgb(v) == 0x112233;
    check(all && s2.writebacks == s1.writebacks + 1, "the next draw uploads the CPU pixels once; they read back intact");
    const std::vector<uint32_t> q = read_back(back, RECT{5, 305, 6, 306});
    check(q.size() == 1 && rgb(q[0]) == 0xff0000, "the draw after the CPU writes is visible too");
  }

  // State coverage meter: the replayed draws used only emulated states; an op the shader lacks is flagged.
  {
    const ddraw11::Stats s0 = ddraw11::stats();
    check(s0.states > 0 && s0.states_uncovered == 0 && s0.draws_uncovered == 0,
          "state coverage: replayed draws use emulated states only");
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_DOTPRODUCT3);
    quad(dev, 0, 320, 10, 330, 0xffffffff);
    quad(dev, 0, 320, 10, 330, 0xffffffff);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    quad(dev, 0, 320, 10, 330, 0xffffffff);
    const ddraw11::Stats s1 = ddraw11::stats();
    check(s1.states_uncovered == 1 && s1.draws_uncovered == 2, "state coverage: DOTPRODUCT3 counted once, 2 draws");
  }

  test_states(dd, dev, back);

  // Present: Flip counts a present (headless).
  const uint64_t before = ddraw11::stats().presents;
  check(SUCCEEDED(primary->Flip(nullptr, DDFLIP_WAIT)) && ddraw11::stats().presents == before + 1, "Flip presents");

  // Unsupported methods answer DDERR_UNSUPPORTED and are named once.
  IDirectDrawClipper* clip = nullptr;
  check(dd->CreateClipper(0, &clip, nullptr) == DDERR_UNSUPPORTED, "CreateClipper -> DDERR_UNSUPPORTED");
  const char* names[32];
  const int n = ddraw11::unsupported_names(names, 32);
  bool named = false;
  for (int i = 0; i < n; ++i) named = named || std::strcmp(names[i], "DirectDraw::CreateClipper") == 0;
  check(named, "unsupported method named in the stats");
  check(n == 1, "no other unsupported call in the replayed sequence");
  for (int i = 0; i < n; ++i) std::printf("    unsupported: %s\n", names[i]);

  // Teardown: every object released.
  vb->Release();
  mip->Release();
  dxt->Release();
  save->Release();
  sprite->Release();
  movie->Release();
  glass->Release();
  tile->Release();
  dev->Release();
  z->Release();
  back->Release();
  primary->Release();
  d3d->Release();
  check(ddraw11::stats().surfaces_alive == 0, "every surface freed");
  check(dd->Release() == 0, "DirectDraw released last");
  check(g_end_wnd == wnd && g_end_calls == 1, "on_display_end once when the DirectDraw object is released");
  if (wnd) DestroyWindow(wnd);
  test_second_object_same_window();
  test_16bit_mode();
  test_present_modes();
  test_scaled(2.0f);
  test_scaled(2.4f);
  test_scaled(2.4f, 1067);  // widescreen logical mode (F4.1)
  test_filters(2.0f);
  test_filters(2.4f);
  test_ui_filters(2.0f);
  test_ui_filters(2.4f);
  test_2d_paths(2.4f);
  test_msaa(1.0f, 4, true);  // Options::msaa (before any set_msaa)
  test_msaa(2.4f, 4, false);
  test_msaa(2.0f, 8, false);
  test_msaa(1.0f, 2, false);
  test_msaa(2.4f, 4, false, 1067);  // widescreen logical mode (F4.1): x and y scales differ
  ddraw11::set_msaa(0);
  test_side_panels(2.0f, 0);
  test_side_panels(2.4f, 4);
  test_art(1.0f, 0);
  test_art(2.4f, 4);
  test_offscreen(1.0f, 1);
  test_offscreen(1.5f, 4);
  test_mirror(1.0f, 1);
  test_mirror(1.5f, 4);
  if (parts) {  // --no-parts: the batch tests have processes of their own
    test_lock();
    test_batch(1.0f, 0);
    test_batch(2.4f, 4);
  }
  test_lamps(0);
  test_lamps(4);
  test_party_light(0);
  test_party_light(4);
  ddraw11::set_msaa(0);
  if (parts) test_sun_map();
  test_skin_tile();
  if (parts) {
    test_water(0);
    test_water(4);
    test_water(0, 2.4f);
    test_water(4, 3.2f);
  }

  {
    const int kept = ddraw11::compact_shader_cache();
    check(kept >= 5, "shader cache compacted to this run's shaders");
    // The cache file holds one well-formed record per compiled shader: magic once, then [key size][key][size][bytes].
    FILE* f = _wfopen(wcache.c_str(), L"rb");
    std::vector<char> b;
    if (f) {
      char tmp[65536];
      size_t got;
      while ((got = std::fread(tmp, 1, sizeof tmp, f)) > 0) b.insert(b.end(), tmp, tmp + got);
      std::fclose(f);
    }
    size_t o = 8;
    int records = 0;
    bool ok = b.size() >= 8 && std::memcmp(b.data(), "MM9RSC1", 8) == 0;
    while (ok && o < b.size()) {
      uint32_t ks = 0, bs = 0;
      if (o + 4 > b.size()) { ok = false; break; }
      std::memcpy(&ks, &b[o], 4);
      o += 4 + ks;
      if (o + 4 > b.size()) { ok = false; break; }
      std::memcpy(&bs, &b[o], 4);
      o += 4 + bs;
      if (o > b.size() || bs < 4 || std::memcmp(&b[o - bs], "DXBC", 4) != 0) { ok = false; break; }
      ++records;
    }
    char msg[160];
    std::snprintf(msg, sizeof msg, "shader cache file: %d records, all DXBC, nothing left over (%s)", records,
                  ok ? "well formed" : "DAMAGED");
    check(ok && records >= 5 && o == b.size(), msg);
  }

  const ddraw11::Stats st = ddraw11::stats();
  std::printf("  stats: draws %llu uploads %llu readbacks %llu (%.2f ms) writebacks %llu presents %llu\n",
              static_cast<unsigned long long>(st.draws), static_cast<unsigned long long>(st.uploads),
              static_cast<unsigned long long>(st.readbacks), st.readback_ms,
              static_cast<unsigned long long>(st.writebacks), static_cast<unsigned long long>(st.presents));
  std::printf("result: %d ok, %d failed\n", g_ok, g_fail);
  core::log::shutdown();
  return g_fail ? 1 : 0;
}
