// ddcaps: dumps what a DirectDraw 7 / Direct3D 7 implementation reports (caps, identifiers, display mode,
// devices, Z-buffer and texture formats). Usage: ddcaps <path to ddraw.dll> <out.txt>
// ddcaps --enumtime <path to ddraw.dll> [runs]: times the driver/mode listing a DirectDraw renderer does for
// an options screen (DirectDrawEnumerateExA; per driver DirectDrawCreate + GetCaps; then per driver
// DirectDrawCreate + QueryInterface(IDirectDraw4) + EnumDisplayModes), printed in ms per step.
// Used to copy the answers of a working implementation into ours, and to compare implementations.
#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

FILE* g_out = nullptr;

void hex(const char* name, const void* p, size_t n) {
  std::fprintf(g_out, "%s (%u bytes):", name, static_cast<unsigned>(n));
  const auto* b = static_cast<const unsigned char*>(p);
  for (size_t i = 0; i < n; i += 4) {
    if (i % 32 == 0) std::fprintf(g_out, "\n  %04x:", static_cast<unsigned>(i));
    unsigned v = 0;
    std::memcpy(&v, b + i, n - i >= 4 ? 4 : n - i);
    std::fprintf(g_out, " %08x", v);
  }
  std::fprintf(g_out, "\n");
}

void pixel_format(const char* tag, const DDPIXELFORMAT& pf) {
  std::fprintf(g_out, "%s flags %08lx fourcc %08lx bits %lu masks %08lx %08lx %08lx %08lx\n", tag, pf.dwFlags,
               pf.dwFourCC, pf.dwRGBBitCount, pf.dwRBitMask, pf.dwGBitMask, pf.dwBBitMask, pf.dwRGBAlphaBitMask);
}

HRESULT CALLBACK zformat(DDPIXELFORMAT* pf, void*) {
  pixel_format("zformat", *pf);
  return D3DENUMRET_OK;
}

HRESULT CALLBACK texformat(DDPIXELFORMAT* pf, void*) {
  pixel_format("texformat", *pf);
  return D3DENUMRET_OK;
}

HRESULT CALLBACK device(char* desc, char* name, D3DDEVICEDESC7* dd, void*) {
  const GUID& g = dd->deviceGUID;
  std::fprintf(g_out, "device '%s' '%s' guid %08lx-%04x-%04x\n", name, desc, g.Data1, g.Data2, g.Data3);
  hex("  D3DDEVICEDESC7", dd, sizeof(*dd));
  return D3DENUMRET_OK;
}

HRESULT CALLBACK mode(DDSURFACEDESC2* sd, void*) {
  if (sd->ddpfPixelFormat.dwRGBBitCount >= 16)
    std::fprintf(g_out, "mode %lux%lu bits %lu refresh %lu\n", sd->dwWidth, sd->dwHeight,
                 sd->ddpfPixelFormat.dwRGBBitCount, sd->dwRefreshRate);
  return DDENUMRET_OK;
}

double ms_now() {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&t);
  return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

using CreateV1 = HRESULT(WINAPI*)(GUID*, IDirectDraw**, IUnknown*);
CreateV1 g_create1 = nullptr;
struct Driver {
  GUID guid;
  bool has_guid;
};
Driver g_drivers[8];
int g_driver_count = 0;
double g_create_ms = 0, g_caps_ms = 0;
int g_modes = 0;

BOOL WINAPI driver_cb(GUID* guid, LPSTR desc, LPSTR, LPVOID, HMONITOR) {
  double t = ms_now();
  IDirectDraw* dd = nullptr;
  const HRESULT hr = g_create1(guid, &dd, nullptr);
  g_create_ms += ms_now() - t;
  if (SUCCEEDED(hr) && dd) {
    t = ms_now();
    DDCAPS hal = {}, hel = {};
    hal.dwSize = hel.dwSize = sizeof(DDCAPS);
    dd->GetCaps(&hal, &hel);
    g_caps_ms += ms_now() - t;
    dd->Release();
  }
  std::printf("  driver '%s'%s\n", desc, guid ? "" : " (primary)");
  if (g_driver_count < 8) {
    g_drivers[g_driver_count].has_guid = guid != nullptr;
    if (guid) g_drivers[g_driver_count].guid = *guid;
    ++g_driver_count;
  }
  return TRUE;
}

HRESULT WINAPI count_mode(DDSURFACEDESC2*, void*) {
  ++g_modes;
  return DDENUMRET_OK;
}

int enumtime(const char* dll, int runs) {
  double t = ms_now();
  HMODULE m = LoadLibraryA(dll);
  std::printf("LoadLibrary %.1f ms\n", ms_now() - t);
  if (!m) return 1;
  using EnumEx = HRESULT(WINAPI*)(LPDDENUMCALLBACKEXA, LPVOID, DWORD);
  auto enum_ex = reinterpret_cast<EnumEx>(GetProcAddress(m, "DirectDrawEnumerateExA"));
  g_create1 = reinterpret_cast<CreateV1>(GetProcAddress(m, "DirectDrawCreate"));
  if (!enum_ex || !g_create1) return 1;
  for (int r = 0; r < runs; ++r) {
    g_driver_count = 0;
    g_create_ms = g_caps_ms = 0;
    t = ms_now();
    enum_ex(&driver_cb, nullptr, 7);
    const double enum_ms = ms_now() - t;
    double create_ms = 0, qi_ms = 0, modes_ms = 0;
    g_modes = 0;
    for (int i = 0; i < g_driver_count; ++i) {
      IDirectDraw* dd = nullptr;
      t = ms_now();
      const HRESULT hr = g_create1(g_drivers[i].has_guid ? &g_drivers[i].guid : nullptr, &dd, nullptr);
      create_ms += ms_now() - t;
      if (FAILED(hr) || !dd) continue;
      IDirectDraw4* d4 = nullptr;
      t = ms_now();
      const HRESULT q = dd->QueryInterface(IID_IDirectDraw4, reinterpret_cast<void**>(&d4));
      qi_ms += ms_now() - t;
      if (SUCCEEDED(q) && d4) {
        t = ms_now();
        d4->EnumDisplayModes(0, nullptr, nullptr, reinterpret_cast<LPDDENUMMODESCALLBACK2>(&count_mode));
        modes_ms += ms_now() - t;
        d4->Release();
      }
      dd->Release();
    }
    std::printf("run %d: enumerate %.1f ms (create %.1f, caps %.1f), %d drivers; modes: create %.1f, QI %.1f, "
                "EnumDisplayModes %.1f ms (%d modes); total %.1f ms\n",
                r + 1, enum_ms, g_create_ms, g_caps_ms, g_driver_count, create_ms, qi_ms, modes_ms, g_modes,
                enum_ms + create_ms + qi_ms + modes_ms);
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3 && std::strcmp(argv[1], "--enumtime") == 0)
    return enumtime(argv[2], argc >= 4 ? std::atoi(argv[3]) : 3);
  if (argc < 3) return 2;
  // The output is a text file: never overwrite a binary (an old build once wrote over a ddraw.dll when
  // given new-style arguments).
  const size_t len = std::strlen(argv[2]);
  if (argv[1][0] == '-' || (len >= 4 && (_stricmp(argv[2] + len - 4, ".dll") == 0 ||
                                         _stricmp(argv[2] + len - 4, ".exe") == 0 ||
                                         _stricmp(argv[2] + len - 4, ".ren") == 0))) {
    std::fprintf(stderr, "usage: ddcaps <ddraw.dll> <out.txt> | ddcaps --enumtime <ddraw.dll> [runs]\n");
    return 2;
  }
  g_out = std::fopen(argv[2], "w");
  if (!g_out) return 2;
  HMODULE m = LoadLibraryA(argv[1]);
  if (!m) { std::fprintf(g_out, "LoadLibrary failed %lu\n", GetLastError()); return 1; }
  using CreateEx = HRESULT(WINAPI*)(GUID*, void**, REFIID, IUnknown*);
  auto create = reinterpret_cast<CreateEx>(GetProcAddress(m, "DirectDrawCreateEx"));
  if (!create) { std::fprintf(g_out, "no DirectDrawCreateEx\n"); return 1; }

  HWND wnd = CreateWindowExA(0, "STATIC", "ddcaps", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr);
  IDirectDraw7* dd = nullptr;
  HRESULT hr = create(nullptr, reinterpret_cast<void**>(&dd), IID_IDirectDraw7, nullptr);
  std::fprintf(g_out, "DirectDrawCreateEx -> %08lx\n", hr);
  if (FAILED(hr)) return 1;
  hr = dd->SetCooperativeLevel(wnd, DDSCL_NORMAL);
  std::fprintf(g_out, "SetCooperativeLevel(NORMAL) -> %08lx\n", hr);

  DDCAPS hal = {}, hel = {};
  hal.dwSize = hel.dwSize = sizeof(DDCAPS);
  hr = dd->GetCaps(&hal, &hel);
  std::fprintf(g_out, "GetCaps -> %08lx\n", hr);
  hex("DDCAPS hal", &hal, sizeof(hal));
  hex("DDCAPS hel", &hel, sizeof(hel));

  DDDEVICEIDENTIFIER2 id = {};
  hr = dd->GetDeviceIdentifier(&id, 0);
  std::fprintf(g_out, "GetDeviceIdentifier -> %08lx driver '%s' desc '%s' vendor %04lx device %04lx\n", hr,
               id.szDriver, id.szDescription, id.dwVendorId, id.dwDeviceId);
  hex("DDDEVICEIDENTIFIER2 tail (after strings)", reinterpret_cast<char*>(&id) + 2 * MAX_DDDEVICEID_STRING,
      sizeof(id) - 2 * MAX_DDDEVICEID_STRING);

  const DWORD vid_caps[] = {DDSCAPS_TEXTURE, DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM, DDSCAPS_VIDEOMEMORY,
                            DDSCAPS_TEXTURE | DDSCAPS_VIDEOMEMORY, DDSCAPS_TEXTURE | DDSCAPS_LOCALVIDMEM};
  for (DWORD c : vid_caps) {
    DDSCAPS2 caps = {c, 0, 0, {0}};
    DWORD total = 0, free = 0;
    hr = dd->GetAvailableVidMem(&caps, &total, &free);
    std::fprintf(g_out, "GetAvailableVidMem(%08lx) -> %08lx total %lu free %lu\n", c, hr, total, free);
  }

  DDSURFACEDESC2 sd = {};
  sd.dwSize = sizeof(sd);
  hr = dd->GetDisplayMode(&sd);
  std::fprintf(g_out, "GetDisplayMode -> %08lx %lux%lu pitch %ld refresh %lu flags %08lx\n", hr, sd.dwWidth,
               sd.dwHeight, sd.lPitch, sd.dwRefreshRate, sd.dwFlags);
  pixel_format("display", sd.ddpfPixelFormat);
  dd->EnumDisplayModes(0, nullptr, nullptr, mode);

  IDirect3D7* d3d = nullptr;
  hr = dd->QueryInterface(IID_IDirect3D7, reinterpret_cast<void**>(&d3d));
  std::fprintf(g_out, "QueryInterface(IDirect3D7) -> %08lx\n", hr);
  if (SUCCEEDED(hr)) {
    d3d->EnumDevices(device, nullptr);
    hr = d3d->EnumZBufferFormats(IID_IDirect3DTnLHalDevice, zformat, nullptr);
    std::fprintf(g_out, "EnumZBufferFormats(TnLHal) -> %08lx\n", hr);

    DDSURFACEDESC2 rt = {};
    rt.dwSize = sizeof(rt);
    rt.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    rt.dwWidth = 256;
    rt.dwHeight = 256;
    rt.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE | DDSCAPS_VIDEOMEMORY;
    IDirectDrawSurface7* target = nullptr;
    hr = dd->CreateSurface(&rt, &target, nullptr);
    std::fprintf(g_out, "CreateSurface(offscreen 3DDEVICE) -> %08lx\n", hr);
    if (SUCCEEDED(hr)) {
      const GUID* guids[2] = {&IID_IDirect3DHALDevice, &IID_IDirect3DTnLHalDevice};
      const char* names[2] = {"HAL", "TnLHal"};
      for (int g = 0; g < 2; ++g) {
        IDirect3DDevice7* dev = nullptr;
        hr = d3d->CreateDevice(*guids[g], target, &dev);
        std::fprintf(g_out, "CreateDevice(%s) -> %08lx\n", names[g], hr);
        if (FAILED(hr)) continue;
        D3DDEVICEDESC7 desc = {};
        hr = dev->GetCaps(&desc);
        std::fprintf(g_out, "Device %s GetCaps -> %08lx\n", names[g], hr);
        hex("device D3DDEVICEDESC7", &desc, sizeof(desc));
        if (g == 1) dev->EnumTextureFormats(texformat, nullptr);
        DWORD passes = 0;
        hr = dev->ValidateDevice(&passes);
        std::fprintf(g_out, "ValidateDevice -> %08lx passes %lu\n", hr, passes);
        dev->Release();
      }
      target->Release();
    }
    d3d->Release();
  }
  dd->Release();
  std::fclose(g_out);
  return 0;
}
