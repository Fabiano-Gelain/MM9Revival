#pragma once

// Internal classes of ddraw11 (see ddraw11.h). Every COM method takes the global lock (Guard): the client
// calls from more than one thread and the D3D11 immediate context is single-threaded.

#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

#include "ddraw11/ddraw11.h"
#include "ddraw11/format.h"

namespace ddraw11 {

using Microsoft::WRL::ComPtr;

class Gpu;
class DirectDraw;
class Direct3D;

struct Guard {
  Guard();
  ~Guard();
};

// Logs the first call of each unsupported method and counts every call.
HRESULT unsupported(const char* method);

// Counters shared by the objects (read by stats()).
struct Counters {
  uint64_t draws = 0, vertices = 0, presents = 0, uploads = 0, upload_bytes = 0, readbacks = 0, writebacks = 0;
  uint64_t unsupported_calls = 0, swap_chains = 0, swap_chain_failures = 0;
  double readback_ms = 0;
  int surfaces = 0, textures = 0;
  uint64_t present_failures = 0, overlay_updates = 0;
  double latency_wait_ms = 0;
  uint64_t states = 0, states_uncovered = 0, draws_uncovered = 0;
  int samples = 1;
  uint64_t msaa_resolves = 0, snapped_2d = 0, unsnapped_2d = 0, a2c_draws = 0;
  int output_alpha_min = -1;
  uint64_t draws_2d = 0, rects_linear = 0, rects_point = 0, rects_changed = 0, px_linear = 0, px_point = 0,
           px_changed = 0;
};
Counters& counters();

// Pixel pick meter (pick()): called by Gpu::present to end an armed pick frame.
void pick_frame_end();
// Hidden-work meter (F5.5d, set_hidden_every): called by Gpu::present before the frame's queries close.
class Gpu;
void hidden_frame_end(Gpu& gpu);
void hidden_before_depth_clear(Gpu& gpu);

enum class Role : uint8_t { plain, primary, back, depth, texture };

// Baked light floor (F5.5f, D300; surface.cpp): lowest non-black texel per channel over the live soft textures
// (lightmap pages), 0..1 in rgb; returns its generation (0 = none yet). soft_floor_gen: changes with it.
uint32_t soft_floor(float rgb[3]);
uint32_t soft_floor_gen();
// True while s is a live surface (constructed, not yet destroyed); any thread (F5.7h2b2a).
class Surface;
bool surface_alive(const Surface* s);

class Surface final : public IDirectDrawSurface7 {
 public:
  Surface(DirectDraw* dd, Role role, Fmt fmt, int width, int height, const DDSCAPS2& caps);
  ~Surface();

  // IUnknown
  STDMETHOD(QueryInterface)(REFIID riid, void** out) override;
  STDMETHOD_(ULONG, AddRef)() override;
  STDMETHOD_(ULONG, Release)() override;
  // IDirectDrawSurface7
  STDMETHOD(AddAttachedSurface)(IDirectDrawSurface7* s) override;
  STDMETHOD(AddOverlayDirtyRect)(RECT*) override { return unsupported("Surface::AddOverlayDirtyRect"); }
  STDMETHOD(Blt)(RECT* dst_rect, IDirectDrawSurface7* src, RECT* src_rect, DWORD flags, DDBLTFX* fx) override;
  STDMETHOD(BltBatch)(DDBLTBATCH*, DWORD, DWORD) override { return unsupported("Surface::BltBatch"); }
  STDMETHOD(BltFast)(DWORD x, DWORD y, IDirectDrawSurface7* src, RECT* src_rect, DWORD flags) override;
  STDMETHOD(DeleteAttachedSurface)(DWORD flags, IDirectDrawSurface7* s) override;
  STDMETHOD(EnumAttachedSurfaces)(void* ctx, LPDDENUMSURFACESCALLBACK7 cb) override;
  STDMETHOD(EnumOverlayZOrders)(DWORD, void*, LPDDENUMSURFACESCALLBACK7) override {
    return unsupported("Surface::EnumOverlayZOrders");
  }
  STDMETHOD(Flip)(IDirectDrawSurface7* target, DWORD flags) override;
  STDMETHOD(GetAttachedSurface)(DDSCAPS2* caps, IDirectDrawSurface7** out) override;
  STDMETHOD(GetBltStatus)(DWORD) override { return DD_OK; }
  STDMETHOD(GetCaps)(DDSCAPS2* caps) override;
  STDMETHOD(GetClipper)(IDirectDrawClipper**) override { return DDERR_NOCLIPPERATTACHED; }
  STDMETHOD(GetColorKey)(DWORD flags, DDCOLORKEY* key) override;
  STDMETHOD(GetDC)(HDC*) override { return unsupported("Surface::GetDC"); }
  STDMETHOD(GetFlipStatus)(DWORD) override { return DD_OK; }
  STDMETHOD(GetOverlayPosition)(LONG*, LONG*) override { return unsupported("Surface::GetOverlayPosition"); }
  STDMETHOD(GetPalette)(IDirectDrawPalette**) override { return DDERR_NOPALETTEATTACHED; }
  STDMETHOD(GetPixelFormat)(DDPIXELFORMAT* pf) override;
  STDMETHOD(GetSurfaceDesc)(DDSURFACEDESC2* desc) override;
  STDMETHOD(Initialize)(IDirectDraw*, DDSURFACEDESC2*) override { return DDERR_ALREADYINITIALIZED; }
  STDMETHOD(IsLost)() override { return DD_OK; }
  STDMETHOD(Lock)(RECT* rect, DDSURFACEDESC2* desc, DWORD flags, HANDLE) override;
  STDMETHOD(ReleaseDC)(HDC) override { return unsupported("Surface::ReleaseDC"); }
  STDMETHOD(Restore)() override { return DD_OK; }
  STDMETHOD(SetClipper)(IDirectDrawClipper*) override { return unsupported("Surface::SetClipper"); }
  STDMETHOD(SetColorKey)(DWORD flags, DDCOLORKEY* key) override;
  STDMETHOD(SetOverlayPosition)(LONG, LONG) override { return unsupported("Surface::SetOverlayPosition"); }
  STDMETHOD(SetPalette)(IDirectDrawPalette*) override { return unsupported("Surface::SetPalette"); }
  STDMETHOD(Unlock)(RECT* rect) override;
  STDMETHOD(UpdateOverlay)(RECT*, IDirectDrawSurface7*, RECT*, DWORD, DDOVERLAYFX*) override {
    return unsupported("Surface::UpdateOverlay");
  }
  STDMETHOD(UpdateOverlayDisplay)(DWORD) override { return unsupported("Surface::UpdateOverlayDisplay"); }
  STDMETHOD(UpdateOverlayZOrder)(DWORD, IDirectDrawSurface7*) override {
    return unsupported("Surface::UpdateOverlayZOrder");
  }
  STDMETHOD(GetDDInterface)(void** out) override;
  STDMETHOD(PageLock)(DWORD) override { return DD_OK; }
  STDMETHOD(PageUnlock)(DWORD) override { return DD_OK; }
  STDMETHOD(SetSurfaceDesc)(DDSURFACEDESC2*, DWORD) override { return unsupported("Surface::SetSurfaceDesc"); }
  STDMETHOD(SetPrivateData)(REFGUID, void*, DWORD, DWORD) override { return unsupported("Surface::SetPrivateData"); }
  STDMETHOD(GetPrivateData)(REFGUID, void*, DWORD*) override { return unsupported("Surface::GetPrivateData"); }
  STDMETHOD(FreePrivateData)(REFGUID) override { return unsupported("Surface::FreePrivateData"); }
  STDMETHOD(GetUniquenessValue)(DWORD* v) override;
  STDMETHOD(ChangeUniquenessValue)() override;
  STDMETHOD(SetPriority)(DWORD p) override;
  STDMETHOD(GetPriority)(DWORD* p) override;
  STDMETHOD(SetLOD)(DWORD lod) override;
  STDMETHOD(GetLOD)(DWORD* lod) override;

  // --- ours ---
  Role role() const { return role_; }
  Fmt fmt() const { return fmt_; }
  int width() const { return w_; }
  int height() const { return h_; }
  int pitch() const { return pitch_; }
  uint8_t* bits() { return mem_.data(); }
  bool gpu_backed() const { return role_ == Role::back || role_ == Role::primary || role_ == Role::depth; }
  Surface* top() { return top_ ? top_ : this; }
  Surface* next_level() { return next_; }
  Surface* attached_z() { return z_; }
  DWORD lod() const { return lod_; }
  int levels() const { return levels_; }
  // Return address of the CreateSurface call that made this surface (pick meter: which client code owns it).
  void* creator() const { return creator_; }
  void set_creator(void* a) { creator_ = a; }
  // Soft texture (Options::soft_texture): sampled per set_soft_filter() instead of the 3D filter option.
  bool soft() const { return soft_; }
  void set_soft(bool on) { soft_ = on; }
  ComPtr<ID3D11DepthStencilView> dsv;  // Z buffers only
  uint32_t dsv_gen = 0;                 // Gpu::samples_generation() dsv was made for

  // Builds the mip chain below this level (levels-1 more surfaces). Called once by CreateSurface.
  void make_mips(int levels);
  // Marks the content changed (the texture of the chain is uploaded again before its next use).
  void touch() { ++top()->version_; }
  // Shader view of the chain's texture, uploaded if the content changed; null on failure/unsupported.
  ID3D11ShaderResourceView* texture_view();
  // Mean color 0..1 of the chain's first level (F5.7g: water drawn without its painted texture), kept until the content
  // changes; false for block-compressed and GPU-backed surfaces.
  bool average(float rgb[3]);
  // Some texel of the first level fails an alpha test "greater than 0" (F5.5ib7: such a texture hides nothing behind it),
  // kept until the content changes. True when it cannot be told.
  bool holes();
  // Copy of the CPU memory of a GPU-backed surface for a rect (back buffer readback) and back.
  void sync_from_gpu(const RECT& r);
  void sync_to_gpu(const RECT& r);

 private:
  HRESULT blit(const RECT& dr, Surface* src, const RECT& sr, bool src_key, bool dst_key, bool fill, uint32_t fill_value,
               bool rop_fill);
  void fill_desc(DDSURFACEDESC2* d) const;

  ULONG ref_ = 1;
  DirectDraw* dd_;
  Role role_;
  Fmt fmt_;
  int w_, h_, pitch_;
  DDSCAPS2 caps_;
  std::vector<uint8_t> mem_;
  void* creator_ = nullptr;
  bool soft_ = false;
  Surface* top_ = nullptr;   // first level of the mip chain (null for the first level itself)
  Surface* next_ = nullptr;  // next mip level (owned by this level)
  int levels_ = 1;           // levels from this one down
  Surface* back_ = nullptr;  // primary: its back buffer (owned)
  Surface* z_ = nullptr;     // back buffer / render target: attached Z buffer (AddRef'd)
  Surface* front_ = nullptr; // back buffer: its primary (not owned)
  bool ck_src_ = false, ck_dst_ = false;
  DDCOLORKEY key_src_ = {}, key_dst_ = {};
  DWORD priority_ = 0, lod_ = 0, uniq_ = 1;
  uint32_t version_ = 1;
  uint32_t avg_version_ = 0;  // version_ that avg_ was made for (0 = none)
  float avg_[3] = {};
  uint32_t holes_version_ = 0;  // version_ that holes_ was made for (0 = none)
  bool holes_ = true;
  bool locked_ = false;
  RECT lock_rect_ = {};
  DWORD lock_flags_ = 0;
  // GPU texture of a chain (on the first level)
  ComPtr<ID3D11Texture2D> tex_;
  ComPtr<ID3D11ShaderResourceView> srv_;
  uint32_t gpu_version_ = 0;

  friend class DirectDraw;
};

class DirectDraw final : public IDirectDraw7 {
 public:
  explicit DirectDraw(const Options& o);
  ~DirectDraw();
  bool init();

  STDMETHOD(QueryInterface)(REFIID riid, void** out) override;
  STDMETHOD_(ULONG, AddRef)() override;
  STDMETHOD_(ULONG, Release)() override;
  STDMETHOD(Compact)() override { return DD_OK; }
  STDMETHOD(CreateClipper)(DWORD, IDirectDrawClipper**, IUnknown*) override {
    return unsupported("DirectDraw::CreateClipper");
  }
  STDMETHOD(CreatePalette)(DWORD, PALETTEENTRY*, IDirectDrawPalette**, IUnknown*) override {
    return unsupported("DirectDraw::CreatePalette");
  }
  STDMETHOD(CreateSurface)(DDSURFACEDESC2* desc, IDirectDrawSurface7** out, IUnknown* outer) override;
  STDMETHOD(DuplicateSurface)(IDirectDrawSurface7*, IDirectDrawSurface7**) override {
    return unsupported("DirectDraw::DuplicateSurface");
  }
  STDMETHOD(EnumDisplayModes)(DWORD flags, DDSURFACEDESC2* filter, void* ctx, LPDDENUMMODESCALLBACK2 cb) override;
  STDMETHOD(EnumSurfaces)(DWORD, DDSURFACEDESC2*, void*, LPDDENUMSURFACESCALLBACK7) override {
    return unsupported("DirectDraw::EnumSurfaces");
  }
  STDMETHOD(FlipToGDISurface)() override { return DD_OK; }
  STDMETHOD(GetCaps)(DDCAPS* hal, DDCAPS* hel) override;
  STDMETHOD(GetDisplayMode)(DDSURFACEDESC2* desc) override;
  STDMETHOD(GetFourCCCodes)(DWORD* count, DWORD* codes) override;
  STDMETHOD(GetGDISurface)(IDirectDrawSurface7**) override { return unsupported("DirectDraw::GetGDISurface"); }
  STDMETHOD(GetMonitorFrequency)(DWORD* hz) override;
  STDMETHOD(GetScanLine)(DWORD* line) override;
  STDMETHOD(GetVerticalBlankStatus)(BOOL* vb) override;
  STDMETHOD(Initialize)(GUID*) override { return DDERR_ALREADYINITIALIZED; }
  STDMETHOD(RestoreDisplayMode)() override;
  STDMETHOD(SetCooperativeLevel)(HWND wnd, DWORD flags) override;
  STDMETHOD(SetDisplayMode)(DWORD w, DWORD h, DWORD bpp, DWORD refresh, DWORD flags) override;
  STDMETHOD(WaitForVerticalBlank)(DWORD, HANDLE) override { return DD_OK; }
  STDMETHOD(GetAvailableVidMem)(DDSCAPS2* caps, DWORD* total, DWORD* free) override;
  STDMETHOD(GetSurfaceFromDC)(HDC, IDirectDrawSurface7**) override {
    return unsupported("DirectDraw::GetSurfaceFromDC");
  }
  STDMETHOD(RestoreAllSurfaces)() override { return DD_OK; }
  STDMETHOD(TestCooperativeLevel)() override { return DD_OK; }
  STDMETHOD(GetDeviceIdentifier)(DDDEVICEIDENTIFIER2* id, DWORD flags) override;
  STDMETHOD(StartModeTest)(SIZE*, DWORD, DWORD) override { return unsupported("DirectDraw::StartModeTest"); }
  STDMETHOD(EvaluateMode)(DWORD, DWORD*) override { return unsupported("DirectDraw::EvaluateMode"); }

  Gpu& gpu() { return *gpu_; }
  Direct3D* d3d() { return d3d_; }
  const Options& options() const { return opt_; }
  // Shows the back buffer of a flip chain (Flip, or Blt to the primary).
  void present(Surface* back);

 private:
  ULONG ref_ = 1;
  Options opt_;
  Gpu* gpu_ = nullptr;
  Direct3D* d3d_ = nullptr;
  void end_display_mode();

  HWND wnd_ = nullptr;
  HWND display_wnd_ = nullptr;  // set while a fullscreen display mode is active (on_display_mode called)
  DWORD coop_ = 0;
  int mode_w_ = 0, mode_h_ = 0, mode_bpp_ = 0;
};

class Direct3D final : public IDirect3D7 {
 public:
  explicit Direct3D(DirectDraw* dd) : dd_(dd) {}
  STDMETHOD(QueryInterface)(REFIID riid, void** out) override;
  STDMETHOD_(ULONG, AddRef)() override;
  STDMETHOD_(ULONG, Release)() override;
  STDMETHOD(EnumDevices)(LPD3DENUMDEVICESCALLBACK7 cb, void* ctx) override;
  STDMETHOD(CreateDevice)(REFCLSID guid, IDirectDrawSurface7* target, IDirect3DDevice7** out) override;
  STDMETHOD(CreateVertexBuffer)(D3DVERTEXBUFFERDESC* desc, IDirect3DVertexBuffer7** out, DWORD flags) override;
  STDMETHOD(EnumZBufferFormats)(REFCLSID guid, LPD3DENUMPIXELFORMATSCALLBACK cb, void* ctx) override;
  STDMETHOD(EvictManagedTextures)() override { return D3D_OK; }

 private:
  DirectDraw* dd_;  // lifetime: shares the DirectDraw's reference count
};

class VertexBuffer final : public IDirect3DVertexBuffer7 {
 public:
  VertexBuffer(DirectDraw* dd, const D3DVERTEXBUFFERDESC& desc);
  ~VertexBuffer();
  STDMETHOD(QueryInterface)(REFIID riid, void** out) override;
  STDMETHOD_(ULONG, AddRef)() override;
  STDMETHOD_(ULONG, Release)() override;
  STDMETHOD(Lock)(DWORD flags, void** data, DWORD* size) override;
  STDMETHOD(Unlock)() override;
  STDMETHOD(ProcessVertices)(DWORD, DWORD, DWORD, IDirect3DVertexBuffer7*, DWORD, IDirect3DDevice7*, DWORD) override {
    return unsupported("VertexBuffer::ProcessVertices");
  }
  STDMETHOD(GetVertexBufferDesc)(D3DVERTEXBUFFERDESC* desc) override;
  STDMETHOD(Optimize)(IDirect3DDevice7*, DWORD) override { return D3D_OK; }
  STDMETHOD(ProcessVerticesStrided)(DWORD, DWORD, DWORD, D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, IDirect3DDevice7*,
                                    DWORD) override {
    return unsupported("VertexBuffer::ProcessVerticesStrided");
  }

  DWORD fvf() const { return desc_.dwFVF; }
  const uint8_t* data() const { return mem_.data(); }
  DWORD count() const { return desc_.dwNumVertices; }

 private:
  ULONG ref_ = 1;
  DirectDraw* dd_;
  D3DVERTEXBUFFERDESC desc_;
  std::vector<uint8_t> mem_;
};

// The Direct3D 7 device drawing into a back buffer (device.cpp).
HRESULT create_device(DirectDraw* dd, Surface* target, IDirect3DDevice7** out);

// Private FVF bit (F5.6d2, map lamps per pixel): the game vertex is followed by a 32-byte side vertex
// (core::lamp_light::Side: model-space position + light set, normal). Bit 31 is texture set 7's size, never read for
// the game's one or two texture sets. Set only by Device::draw_now on its own copy of the vertices.
constexpr DWORD kFvfLamp = 0x80000000u;

// Size in bytes of one vertex of an FVF (0 if the FVF has parts ddraw11 does not draw).
int fvf_stride_any(DWORD fvf);
// The two vertex formats of nearly every 3D draw (XYZRHW, diffuse, specular, one or two u/v sets) without the walk.
inline int fvf_stride(DWORD fvf) { return fvf == 0x1c4 ? 32 : fvf == 0x2c4 ? 40 : fvf_stride_any(fvf); }

// Reference answers (re/captures/ddcaps_gog.txt: what a working D3D7 implementation reports to the client).
void reference_ddcaps(DDCAPS* caps);
void reference_device_desc(D3DDEVICEDESC7* desc, const GUID& guid, bool from_device);
extern const DWORD kTextureFormatCount;
void reference_texture_format(DWORD i, DDPIXELFORMAT* pf);

}  // namespace ddraw11
