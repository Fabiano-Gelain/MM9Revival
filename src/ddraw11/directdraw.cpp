#include <intrin.h>
#include <atomic>
#include <cstdio>
#include <cstring>

#include "core/log.h"
#include "ddraw11/gpu.h"
#include "ddraw11/objects.h"

namespace ddraw11 {
namespace {

CRITICAL_SECTION* lock() {
  static CRITICAL_SECTION cs = [] {
    CRITICAL_SECTION c;
    InitializeCriticalSectionAndSpinCount(&c, 4000);
    return c;
  }();
  return &cs;
}

constexpr int kMaxNames = 32;
const char* g_unsupported[kMaxNames];
int g_unsupported_count = 0;
std::string g_adapter;

bool fill_ok(const DDSURFACEDESC2* d) { return d && d->dwSize == sizeof(DDSURFACEDESC2); }

}  // namespace

// The API lock: recursive, owner = thread id. Nearly every call comes from the render thread with nobody waiting: one
// interlocked operation in and a plain store out. A waiting thread spins, then gives its time slice away.
namespace {
bool g_fast_lock = true;
std::atomic<DWORD> g_lock_owner{0};
int g_lock_depth = 0;  // written by the owner only

DWORD this_thread() {
#ifdef _M_IX86
  return __readfsdword(0x24);  // the thread id in the TEB, as GetCurrentThreadId
#else
  return GetCurrentThreadId();
#endif
}
}  // namespace

void set_fast_lock(bool on) { g_fast_lock = on; }

Guard::Guard() {
  if (!g_fast_lock) {
    EnterCriticalSection(lock());
    return;
  }
  const DWORD me = this_thread();
  if (g_lock_owner.load(std::memory_order_relaxed) != me) {
    for (uint32_t spin = 0;; ++spin) {
      DWORD none = 0;
      if (g_lock_owner.load(std::memory_order_relaxed) == 0 &&
          g_lock_owner.compare_exchange_strong(none, me, std::memory_order_acquire))
        break;
      if (spin < 4000) _mm_pause();
      else Sleep(spin < 4100 ? 0 : 1);  // Sleep(1): an owner of lower priority gets to run
    }
  }
  ++g_lock_depth;
}
Guard::~Guard() {
  if (!g_fast_lock) LeaveCriticalSection(lock());
  else if (--g_lock_depth == 0) g_lock_owner.store(0, std::memory_order_release);
}

Counters& counters() {
  static Counters c;
  return c;
}

HRESULT unsupported(const char* method) {
  Guard g;
  ++counters().unsupported_calls;
  for (int i = 0; i < g_unsupported_count; ++i)
    if (g_unsupported[i] == method) return DDERR_UNSUPPORTED;
  if (g_unsupported_count < kMaxNames) g_unsupported[g_unsupported_count++] = method;
  CORE_LOG("render11: unsupported %s (first call)", method);
  return DDERR_UNSUPPORTED;
}

int fvf_stride_any(DWORD fvf) {
  int s = 0;
  switch (fvf & D3DFVF_POSITION_MASK) {
    case D3DFVF_XYZ: s = 12; break;
    case D3DFVF_XYZRHW: s = 16; break;
    case D3DFVF_XYZB1: s = 16; break;
    case D3DFVF_XYZB2: s = 20; break;
    case D3DFVF_XYZB3: s = 24; break;
    case D3DFVF_XYZB4: s = 28; break;
    case D3DFVF_XYZB5: s = 32; break;
    default: return 0;
  }
  if (fvf & D3DFVF_NORMAL) s += 12;
  if (fvf & D3DFVF_RESERVED1) s += 4;
  if (fvf & D3DFVF_DIFFUSE) s += 4;
  if (fvf & D3DFVF_SPECULAR) s += 4;
  const int tex = static_cast<int>((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
  for (int i = 0; i < tex; ++i) {
    static const int floats[4] = {2, 3, 4, 1};
    s += 4 * floats[(fvf >> (16 + 2 * i)) & 3];
  }
  if ((fvf & kFvfLamp) && tex < 8) s += 32;  // side vertex (F5.6d2)
  return s;
}

// --- DirectDraw ---

DirectDraw::DirectDraw(const Options& o) : opt_(o) {}

DirectDraw::~DirectDraw() {
  end_display_mode();
  delete d3d_;
  delete gpu_;
}

bool DirectDraw::init() {
  gpu_ = new Gpu(opt_);
  if (!gpu_->init()) return false;
  g_adapter = gpu_->adapter();
  d3d_ = new Direct3D(this);
  return true;
}

STDMETHODIMP DirectDraw::QueryInterface(REFIID riid, void** out) {
  Guard g;
  if (!out) return E_POINTER;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirectDraw7)) {
    *out = static_cast<IDirectDraw7*>(this);
    AddRef();
    return S_OK;
  }
  if (IsEqualIID(riid, IID_IDirect3D7)) {
    *out = static_cast<IDirect3D7*>(d3d_);
    AddRef();
    return S_OK;
  }
  *out = nullptr;
  unsupported("DirectDraw::QueryInterface(other interface)");
  return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) DirectDraw::AddRef() { return InterlockedIncrement(&ref_); }

STDMETHODIMP_(ULONG) DirectDraw::Release() {
  Guard g;
  const ULONG r = InterlockedDecrement(&ref_);
  if (r == 0) {
    CORE_LOG("render11: DirectDraw released");
    delete this;
  }
  return r;
}

STDMETHODIMP DirectDraw::SetCooperativeLevel(HWND wnd, DWORD flags) {
  Guard g;
  wnd_ = wnd;
  coop_ = flags;
  CORE_LOG("render11: SetCooperativeLevel(%p, %08lx)", static_cast<void*>(wnd), flags);
  return DD_OK;
}

// A 16-bit mode is accepted (BitDepth 16 in the game's settings) but the screen stays 32-bit, and so does everything
// that takes its format from the screen: the engine writes 32-bit pixels into its surfaces once the back buffer is
// 32-bit, and a 16-bit surface was overrun at startup (D622).
STDMETHODIMP DirectDraw::SetDisplayMode(DWORD w, DWORD h, DWORD bpp, DWORD refresh, DWORD) {
  Guard g;
  if (bpp != 16 && bpp != 32) return DDERR_INVALIDMODE;
  mode_w_ = static_cast<int>(w);
  mode_h_ = static_cast<int>(h);
  CORE_LOG("render11: SetDisplayMode %lux%lux%lu %lu Hz (shown fitted in the output window)", w, h, bpp, refresh);
  if ((coop_ & DDSCL_FULLSCREEN) && wnd_) {
    gpu_->set_window(wnd_);
    display_wnd_ = wnd_;
    if (opt_.on_display_mode) opt_.on_display_mode(wnd_, mode_w_, mode_h_);
  }
  return DD_OK;
}

// The client may leave this object alive and create another one on the same window (the renderer is
// re-initialized on focus loss): a window takes one flip-model swap chain, so ours is released here.
void DirectDraw::end_display_mode() {
  if (!display_wnd_) return;
  const HWND w = display_wnd_;
  display_wnd_ = nullptr;
  gpu_->release_output();
  if (opt_.on_display_end) opt_.on_display_end(w);
}

STDMETHODIMP DirectDraw::RestoreDisplayMode() {
  Guard g;
  mode_w_ = mode_h_ = 0;
  end_display_mode();
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetDisplayMode(DDSURFACEDESC2* d) {
  Guard g;
  if (!fill_ok(d)) return DDERR_INVALIDPARAMS;
  std::memset(reinterpret_cast<char*>(d) + 4, 0, sizeof(*d) - 4);
  int w = mode_w_, h = mode_h_;
  if (!w) {
    w = GetSystemMetrics(SM_CXSCREEN);
    h = GetSystemMetrics(SM_CYSCREEN);
  }
  d->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
  d->dwWidth = static_cast<DWORD>(w);
  d->dwHeight = static_cast<DWORD>(h);
  d->lPitch = w * 4;
  to_ddpf(Fmt::x8r8g8b8, &d->ddpfPixelFormat);
  return DD_OK;
}

STDMETHODIMP DirectDraw::EnumDisplayModes(DWORD, DDSURFACEDESC2*, void* ctx, LPDDENUMMODESCALLBACK2 cb) {
  if (!cb) return DDERR_INVALIDPARAMS;
  static const int sizes[][2] = {{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 1024}, {1600, 1200}, {1920, 1080}};
  for (int bpp : {16, 32}) {
    for (const auto& s : sizes) {
      DDSURFACEDESC2 d = {};
      d.dwSize = sizeof(d);
      d.dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
      d.dwWidth = static_cast<DWORD>(s[0]);
      d.dwHeight = static_cast<DWORD>(s[1]);
      d.lPitch = s[0] * bpp / 8;
      to_ddpf(bpp == 16 ? Fmt::r5g6b5 : Fmt::x8r8g8b8, &d.ddpfPixelFormat);
      if (cb(&d, ctx) == DDENUMRET_CANCEL) return DD_OK;
    }
  }
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetCaps(DDCAPS* hal, DDCAPS* hel) {
  Guard g;
  DDCAPS ref;
  reference_ddcaps(&ref);
  for (DDCAPS* c : {hal, hel}) {
    if (!c) continue;
    const DWORD size = c->dwSize;
    if (size < 4 || size > sizeof(DDCAPS)) return DDERR_INVALIDPARAMS;
    std::memcpy(c, &ref, size);
    c->dwSize = size;
  }
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetFourCCCodes(DWORD* count, DWORD* codes) {
  if (!count) return DDERR_INVALIDPARAMS;
  static const DWORD list[] = {MAKEFOURCC('D', 'X', 'T', '1'), MAKEFOURCC('D', 'X', 'T', '2'), MAKEFOURCC('D', 'X', 'T', '3'),
                               MAKEFOURCC('D', 'X', 'T', '4'), MAKEFOURCC('D', 'X', 'T', '5')};
  if (codes) std::memcpy(codes, list, sizeof(DWORD) * (*count < 5 ? *count : 5));
  *count = 5;
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetMonitorFrequency(DWORD* hz) {
  if (!hz) return DDERR_INVALIDPARAMS;
  *hz = 60;
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetScanLine(DWORD* line) {
  if (!line) return DDERR_INVALIDPARAMS;
  *line = 0;
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetVerticalBlankStatus(BOOL* vb) {
  if (!vb) return DDERR_INVALIDPARAMS;
  *vb = TRUE;
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetAvailableVidMem(DDSCAPS2*, DWORD* total, DWORD* free) {
  // Reference value (re/captures/ddcaps_gog.txt): 256 MB for every caps query.
  if (total) *total = 0x10000000;
  if (free) *free = 0x10000000;
  return DD_OK;
}

STDMETHODIMP DirectDraw::GetDeviceIdentifier(DDDEVICEIDENTIFIER2* id, DWORD) {
  if (!id) return DDERR_INVALIDPARAMS;
  std::memset(id, 0, sizeof(*id));
  std::strcpy(id->szDriver, "Display");
  std::strcpy(id->szDescription, "Primary Display Driver");
  id->guidDeviceIdentifier = GUID{0x01020304, 0x0506, 0x0708, {0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10}};
  id->dwWHQLLevel = 1;
  return DD_OK;
}

STDMETHODIMP DirectDraw::CreateSurface(DDSURFACEDESC2* d, IDirectDrawSurface7** out, IUnknown* outer) {
  Guard g;
  if (!fill_ok(d) || !out || outer) return DDERR_INVALIDPARAMS;
  *out = nullptr;
  if (!(d->dwFlags & DDSD_CAPS)) return DDERR_INVALIDCAPS;
  DDSCAPS2 caps = d->ddsCaps;

  if (caps.dwCaps & DDSCAPS_PRIMARYSURFACE) {
    const int w = mode_w_ ? mode_w_ : GetSystemMetrics(SM_CXSCREEN);
    const int h = mode_h_ ? mode_h_ : GetSystemMetrics(SM_CYSCREEN);
    if (!gpu_->make_target(w, h)) return DDERR_OUTOFVIDEOMEMORY;
    caps.dwCaps |= DDSCAPS_FRONTBUFFER | DDSCAPS_VIDEOMEMORY;
    auto* primary = new Surface(this, Role::primary, Fmt::x8r8g8b8, w, h, caps);
    if ((caps.dwCaps & DDSCAPS_FLIP) && (d->dwFlags & DDSD_BACKBUFFERCOUNT) && d->dwBackBufferCount >= 1) {
      DDSCAPS2 bc = {};
      bc.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_FLIP | DDSCAPS_COMPLEX | DDSCAPS_VIDEOMEMORY |
                  (caps.dwCaps & DDSCAPS_3DDEVICE);
      primary->back_ = new Surface(this, Role::back, Fmt::x8r8g8b8, w, h, bc);
      primary->back_->front_ = primary;
      if (d->dwBackBufferCount > 1) CORE_LOG("render11: %lu back buffers requested, 1 used", d->dwBackBufferCount);
    }
    Surface* owner = primary->back_ ? primary->back_ : primary;
    gpu_->set_mirror(owner->bits(), owner->pitch());
    CORE_LOG("render11: primary %dx%d%s", w, h, primary->back_ ? " + back buffer" : "");
    *out = primary;
    return DD_OK;
  }

  if (caps.dwCaps & DDSCAPS_ZBUFFER) {
    if (!(d->dwFlags & DDSD_WIDTH) || !(d->dwFlags & DDSD_HEIGHT)) return DDERR_INVALIDPARAMS;
    const Fmt f = (d->dwFlags & DDSD_PIXELFORMAT) ? from_ddpf(d->ddpfPixelFormat) : Fmt::d16;
    if (!is_depth(f)) return DDERR_INVALIDPIXELFORMAT;
    caps.dwCaps |= DDSCAPS_VIDEOMEMORY;
    auto* z = new Surface(this, Role::depth, f, static_cast<int>(d->dwWidth), static_cast<int>(d->dwHeight), caps);
    if (!gpu_->depth_view(f, z->width(), z->height(), z->dsv, z->dsv_gen)) {
      z->Release();
      return DDERR_OUTOFVIDEOMEMORY;
    }
    *out = z;
    return DD_OK;
  }

  if (!(d->dwFlags & DDSD_WIDTH) || !(d->dwFlags & DDSD_HEIGHT) || !d->dwWidth || !d->dwHeight)
    return DDERR_INVALIDPARAMS;
  Fmt f = Fmt::x8r8g8b8;
  if (d->dwFlags & DDSD_PIXELFORMAT) {
    f = from_ddpf(d->ddpfPixelFormat);
    if (f == Fmt::unknown) {
      const DDPIXELFORMAT& pf = d->ddpfPixelFormat;
      CORE_LOG_RATE(10000, "render11: CreateSurface with an unsupported pixel format: flags %08lx fourcc %08lx bits %lu "
                           "masks %08lx %08lx %08lx %08lx",
                    pf.dwFlags, pf.dwFourCC, pf.dwRGBBitCount, pf.dwRBitMask, pf.dwGBitMask, pf.dwBBitMask,
                    pf.dwRGBAlphaBitMask);
      return DDERR_INVALIDPIXELFORMAT;
    }
  }
  if (caps.dwCaps & DDSCAPS_3DDEVICE) unsupported("DirectDraw::CreateSurface(offscreen 3D render target)");
  const bool managed = (caps.dwCaps2 & (DDSCAPS2_TEXTUREMANAGE | DDSCAPS2_D3DTEXTUREMANAGE)) != 0;
  if (!(caps.dwCaps & (DDSCAPS_SYSTEMMEMORY | DDSCAPS_VIDEOMEMORY)) && !managed)
    caps.dwCaps |= DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM;
  const Role role = (caps.dwCaps & DDSCAPS_TEXTURE) ? Role::texture : Role::plain;
  auto* s = new Surface(this, role, f, static_cast<int>(d->dwWidth), static_cast<int>(d->dwHeight), caps);
  if (caps.dwCaps & DDSCAPS_MIPMAP) {
    int levels = 1;
    if (d->dwFlags & DDSD_MIPMAPCOUNT) {
      levels = static_cast<int>(d->dwMipMapCount);
    } else {
      for (DWORD w = d->dwWidth, h = d->dwHeight; w > 1 || h > 1; w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1) ++levels;
    }
    if (levels > 1) s->make_mips(levels);
  }
  void* creator = _ReturnAddress();
  if (role == Role::texture && opt_.soft_texture)
    s->set_soft(opt_.soft_texture(static_cast<int>(d->dwWidth), static_cast<int>(d->dwHeight), &creator));
  s->set_creator(creator);
  *out = s;
  return DD_OK;
}

void DirectDraw::present(Surface* back) {
  if (!back) return;
  gpu_->present();
}

// --- Direct3D ---

STDMETHODIMP Direct3D::QueryInterface(REFIID riid, void** out) { return dd_->QueryInterface(riid, out); }
STDMETHODIMP_(ULONG) Direct3D::AddRef() { return dd_->AddRef(); }
STDMETHODIMP_(ULONG) Direct3D::Release() { return dd_->Release(); }

STDMETHODIMP Direct3D::EnumDevices(LPD3DENUMDEVICESCALLBACK7 cb, void* ctx) {
  if (!cb) return DDERR_INVALIDPARAMS;
  // The reference implementation lists a HAL and a T&L HAL device.
  char hal[] = "Direct3D HAL", tnl[] = "Direct3D T&L HAL";
  D3DDEVICEDESC7 d;
  reference_device_desc(&d, IID_IDirect3DHALDevice, false);
  if (cb(hal, hal, &d, ctx) == D3DENUMRET_CANCEL) return D3D_OK;
  reference_device_desc(&d, IID_IDirect3DTnLHalDevice, false);
  cb(tnl, tnl, &d, ctx);
  return D3D_OK;
}

STDMETHODIMP Direct3D::CreateDevice(REFCLSID guid, IDirectDrawSurface7* target, IDirect3DDevice7** out) {
  Guard g;
  if (!out) return DDERR_INVALIDPARAMS;
  *out = nullptr;
  if (!IsEqualGUID(guid, IID_IDirect3DHALDevice) && !IsEqualGUID(guid, IID_IDirect3DTnLHalDevice))
    return unsupported("Direct3D::CreateDevice(device other than HAL / T&L HAL)");
  auto* t = static_cast<Surface*>(target);
  if (!t || t->role() != Role::back) return unsupported("Direct3D::CreateDevice(target other than a back buffer)");
  return create_device(dd_, t, out);
}

STDMETHODIMP Direct3D::CreateVertexBuffer(D3DVERTEXBUFFERDESC* desc, IDirect3DVertexBuffer7** out, DWORD) {
  Guard g;
  if (!desc || !out) return DDERR_INVALIDPARAMS;
  if (!fvf_stride(desc->dwFVF)) return unsupported("Direct3D::CreateVertexBuffer(FVF)");
  *out = new VertexBuffer(dd_, *desc);
  return D3D_OK;
}

STDMETHODIMP Direct3D::EnumZBufferFormats(REFCLSID, LPD3DENUMPIXELFORMATSCALLBACK cb, void* ctx) {
  if (!cb) return DDERR_INVALIDPARAMS;
  DDPIXELFORMAT pf;
  to_ddpf(Fmt::d16, &pf);
  if (cb(&pf, ctx) == D3DENUMRET_CANCEL) return D3D_OK;
  to_ddpf(Fmt::d24s8, &pf);
  cb(&pf, ctx);
  return D3D_OK;
}

// --- VertexBuffer ---

VertexBuffer::VertexBuffer(DirectDraw* dd, const D3DVERTEXBUFFERDESC& desc) : dd_(dd), desc_(desc) {
  mem_.assign(static_cast<size_t>(fvf_stride(desc.dwFVF)) * desc.dwNumVertices, 0);
  dd_->AddRef();
}

VertexBuffer::~VertexBuffer() { dd_->Release(); }

STDMETHODIMP VertexBuffer::QueryInterface(REFIID riid, void** out) {
  if (!out) return E_POINTER;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirect3DVertexBuffer7)) {
    *out = static_cast<IDirect3DVertexBuffer7*>(this);
    AddRef();
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) VertexBuffer::AddRef() { return InterlockedIncrement(&ref_); }

STDMETHODIMP_(ULONG) VertexBuffer::Release() {
  Guard g;
  const ULONG r = InterlockedDecrement(&ref_);
  if (r == 0) delete this;
  return r;
}

STDMETHODIMP VertexBuffer::Lock(DWORD, void** data, DWORD* size) {
  if (!data) return DDERR_INVALIDPARAMS;
  *data = mem_.data();
  if (size) *size = static_cast<DWORD>(mem_.size());
  return D3D_OK;
}

STDMETHODIMP VertexBuffer::Unlock() { return D3D_OK; }

STDMETHODIMP VertexBuffer::GetVertexBufferDesc(D3DVERTEXBUFFERDESC* desc) {
  if (!desc) return DDERR_INVALIDPARAMS;
  *desc = desc_;
  return D3D_OK;
}

// --- public ---

HRESULT create(const Options& options, const IID& iid, void** out) {
  Guard g;
  if (!out) return DDERR_INVALIDPARAMS;
  *out = nullptr;
  if (!IsEqualIID(iid, IID_IDirectDraw7)) return unsupported("DirectDrawCreateEx(interface other than IDirectDraw7)");
  auto* dd = new DirectDraw(options);
  if (!dd->init()) {
    dd->Release();
    return DDERR_NODIRECTDRAWHW;
  }
  *out = static_cast<IDirectDraw7*>(dd);
  return DD_OK;
}

void lock_state(unsigned long* owner, long* recursion, long* lock_count) {
  const CRITICAL_SECTION* cs = lock();
  *owner = static_cast<unsigned long>(reinterpret_cast<uintptr_t>(cs->OwningThread));
  *recursion = cs->RecursionCount;
  *lock_count = cs->LockCount;
}

Stats stats_nolock() {
  const Counters& c = counters();
  return Stats{c.draws,      c.vertices,          c.presents,    c.uploads,     c.upload_bytes,        c.readbacks,
               c.writebacks, c.unsupported_calls, c.swap_chains, c.swap_chain_failures, c.readback_ms, c.surfaces,
               c.textures, c.present_failures, c.overlay_updates, c.latency_wait_ms, c.states, c.states_uncovered,
               c.draws_uncovered, c.samples, c.msaa_resolves, c.snapped_2d, c.unsnapped_2d, c.a2c_draws,
               c.output_alpha_min, c.draws_2d, c.rects_linear, c.rects_point, c.rects_changed, c.px_linear,
               c.px_point, c.px_changed};
}

Stats stats() {
  Guard g;
  return stats_nolock();
}

int unsupported_names(const char** out, int max) {
  Guard g;
  int n = 0;
  for (; n < g_unsupported_count && n < max; ++n) out[n] = g_unsupported[n];
  return n;
}

const char* adapter_name() { return g_adapter.c_str(); }

}  // namespace ddraw11
