#include <algorithm>
#include <cstring>
#include <map>
#include <atomic>
#include <mutex>
#include <unordered_set>

#include "core/log.h"
#include "ddraw11/gpu.h"
#include "ddraw11/objects.h"

namespace ddraw11 {
namespace {

uint32_t get_px(const uint8_t* row, int x, int bpp) {
  if (bpp == 4) return reinterpret_cast<const uint32_t*>(row)[x];
  return reinterpret_cast<const uint16_t*>(row)[x];
}

void put_px(uint8_t* row, int x, int bpp, uint32_t v) {
  if (bpp == 4) reinterpret_cast<uint32_t*>(row)[x] = v;
  else reinterpret_cast<uint16_t*>(row)[x] = static_cast<uint16_t>(v);
}

bool in_key(uint32_t v, const DDCOLORKEY& k) { return v >= k.dwColorSpaceLowValue && v <= k.dwColorSpaceHighValue; }

RECT full(const Surface* s) { return RECT{0, 0, s->width(), s->height()}; }

// Baked light floor (F5.5f, D300): per live soft texture (lightmap page) the lowest texel per channel, black texels
// left out (unused page area); the floor of the world = the lowest over them (STURMFORDCITY: AmbientLight 70 -> 8 of
// 31 in 37% of the texels, world_light.md).
std::mutex g_floor_lock;
std::map<const Surface*, uint32_t> g_floor;  // 0x00RRGGBB
std::atomic<uint32_t> g_floor_gen{1};  // read once per draw: no lock (F5.6h)

void floor_note(const Surface* s, uint32_t v) {
  std::lock_guard<std::mutex> g(g_floor_lock);
  auto it = g_floor.find(s);
  if (it != g_floor.end() && it->second == v) return;
  g_floor[s] = v;
  ++g_floor_gen;
}

void floor_drop(const Surface* s) {
  std::lock_guard<std::mutex> g(g_floor_lock);
  if (g_floor.erase(s)) ++g_floor_gen;
}

}  // namespace

uint32_t soft_floor(float rgb[3]) {
  std::lock_guard<std::mutex> g(g_floor_lock);
  uint32_t lo[3] = {255, 255, 255};
  for (const auto& e : g_floor)
    for (int k = 0; k < 3; ++k) lo[k] = (std::min)(lo[k], (e.second >> (16 - 8 * k)) & 255u);
  for (int k = 0; k < 3; ++k) rgb[k] = g_floor.empty() ? 0.0f : static_cast<float>(lo[k]) / 255.0f;
  return g_floor.empty() ? 0 : g_floor_gen.load();
}

uint32_t soft_floor_gen() { return g_floor_gen.load(std::memory_order_acquire); }

// Live surfaces (F5.7h2b2a): a texture pointer kept from an earlier frame is used only while its surface exists.
namespace {
std::mutex g_live_mu;
std::unordered_set<const Surface*>& live_set() {
  static auto* s = new std::unordered_set<const Surface*>();
  return *s;
}
}  // namespace
bool surface_alive(const Surface* s) {
  if (!s) return false;
  std::lock_guard<std::mutex> l(g_live_mu);
  return live_set().count(s) != 0;
}

Surface::Surface(DirectDraw* dd, Role role, Fmt fmt, int width, int height, const DDSCAPS2& caps)
    : dd_(dd), role_(role), fmt_(fmt), w_(width), h_(height), caps_(caps) {
  pitch_ = (role == Role::back || role == Role::primary) ? width * 4 : pitch_of(fmt, width);
  if (role != Role::depth) mem_.assign(static_cast<size_t>(pitch_) * rows_of(fmt, height), 0);
  dd_->AddRef();
  ++counters().surfaces;
  std::lock_guard<std::mutex> l(g_live_mu);
  live_set().insert(this);
}

Surface::~Surface() {
  {
    std::lock_guard<std::mutex> l(g_live_mu);
    live_set().erase(this);
  }
  if (soft_) floor_drop(this);
  if (gpu_backed() && dd_->gpu().is_mirror(mem_.data())) dd_->gpu().set_mirror(nullptr, 0);
  // A chain's levels and a primary's back buffer may outlive their owner if the client still holds them.
  for (Surface* s = next_; s; s = s->next_) s->top_ = nullptr;
  if (next_) next_->Release();
  if (back_) {
    back_->front_ = nullptr;
    back_->Release();
  }
  if (z_) z_->Release();
  if (tex_) --counters().textures;
  --counters().surfaces;
  dd_->Release();
}

void Surface::make_mips(int levels) {
  levels_ = levels;
  Surface* prev = this;
  int w = w_, h = h_;
  for (int i = 1; i < levels; ++i) {
    w = w > 1 ? w / 2 : 1;
    h = h > 1 ? h / 2 : 1;
    DDSCAPS2 c = caps_;
    c.dwCaps2 |= DDSCAPS2_MIPMAPSUBLEVEL;
    Surface* s = new Surface(dd_, role_, fmt_, w, h, c);
    s->top_ = this;
    s->levels_ = levels - i;
    prev->next_ = s;
    prev = s;
  }
}

STDMETHODIMP Surface::QueryInterface(REFIID riid, void** out) {
  Guard g;
  if (!out) return E_POINTER;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirectDrawSurface7)) {
    *out = static_cast<IDirectDrawSurface7*>(this);
    AddRef();
    return S_OK;
  }
  *out = nullptr;
  unsupported("Surface::QueryInterface(other interface)");
  return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) Surface::AddRef() { return InterlockedIncrement(&ref_); }

STDMETHODIMP_(ULONG) Surface::Release() {
  Guard g;
  const ULONG r = InterlockedDecrement(&ref_);
  if (r == 0) delete this;
  return r;
}

STDMETHODIMP Surface::AddAttachedSurface(IDirectDrawSurface7* s) {
  Guard g;
  auto* z = static_cast<Surface*>(s);
  if (!z || z->role_ != Role::depth) return unsupported("Surface::AddAttachedSurface(non-Z)");
  if (z_ == z) return DDERR_SURFACEALREADYATTACHED;
  if (z_) z_->Release();
  z_ = z;
  z_->AddRef();
  return DD_OK;
}

STDMETHODIMP Surface::DeleteAttachedSurface(DWORD, IDirectDrawSurface7* s) {
  Guard g;
  if (z_ && (!s || s == z_)) {
    z_->Release();
    z_ = nullptr;
    return DD_OK;
  }
  return DDERR_SURFACENOTATTACHED;
}

void Surface::fill_desc(DDSURFACEDESC2* d) const {
  const DWORD size = d->dwSize;
  std::memset(d, 0, sizeof(*d));
  d->dwSize = size;
  d->dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
  d->dwWidth = static_cast<DWORD>(w_);
  d->dwHeight = static_cast<DWORD>(h_);
  if (is_block(fmt_)) {
    d->dwFlags |= DDSD_LINEARSIZE;
    d->dwLinearSize = static_cast<DWORD>(size_of(fmt_, w_, h_));
  } else if (role_ != Role::depth) {
    d->dwFlags |= DDSD_PITCH;
    d->lPitch = pitch_;
  }
  if (caps_.dwCaps & DDSCAPS_MIPMAP) {
    d->dwFlags |= DDSD_MIPMAPCOUNT;
    d->dwMipMapCount = static_cast<DWORD>(levels_);
  }
  if (role_ == Role::primary && back_) {
    d->dwFlags |= DDSD_BACKBUFFERCOUNT;
    d->dwBackBufferCount = 1;
  }
  if (ck_src_) {
    d->dwFlags |= DDSD_CKSRCBLT;
    d->ddckCKSrcBlt = key_src_;
  }
  if (ck_dst_) {
    d->dwFlags |= DDSD_CKDESTBLT;
    d->ddckCKDestBlt = key_dst_;
  }
  d->ddsCaps = caps_;
  if (role_ == Role::back || role_ == Role::primary) to_ddpf(Fmt::x8r8g8b8, &d->ddpfPixelFormat);
  else to_ddpf(fmt_, &d->ddpfPixelFormat);
}

STDMETHODIMP Surface::GetSurfaceDesc(DDSURFACEDESC2* desc) {
  Guard g;
  if (!desc || desc->dwSize != sizeof(DDSURFACEDESC2)) return DDERR_INVALIDPARAMS;
  fill_desc(desc);
  return DD_OK;
}

STDMETHODIMP Surface::GetPixelFormat(DDPIXELFORMAT* pf) {
  Guard g;
  if (!pf) return DDERR_INVALIDPARAMS;
  to_ddpf((role_ == Role::back || role_ == Role::primary) ? Fmt::x8r8g8b8 : fmt_, pf);
  return DD_OK;
}

STDMETHODIMP Surface::GetCaps(DDSCAPS2* caps) {
  Guard g;
  if (!caps) return DDERR_INVALIDPARAMS;
  *caps = caps_;
  return DD_OK;
}

STDMETHODIMP Surface::GetColorKey(DWORD flags, DDCOLORKEY* key) {
  Guard g;
  if (!key) return DDERR_INVALIDPARAMS;
  if ((flags & DDCKEY_SRCBLT) && ck_src_) *key = key_src_;
  else if ((flags & DDCKEY_DESTBLT) && ck_dst_) *key = key_dst_;
  else return DDERR_NOCOLORKEY;
  return DD_OK;
}

STDMETHODIMP Surface::SetColorKey(DWORD flags, DDCOLORKEY* key) {
  Guard g;
  DDCOLORKEY k = key ? *key : DDCOLORKEY{};
  if (!(flags & DDCKEY_COLORSPACE)) k.dwColorSpaceHighValue = k.dwColorSpaceLowValue;
  if (flags & DDCKEY_SRCBLT) {
    ck_src_ = key != nullptr;
    key_src_ = k;
  } else if (flags & DDCKEY_DESTBLT) {
    ck_dst_ = key != nullptr;
    key_dst_ = k;
  } else {
    return unsupported("Surface::SetColorKey(overlay key)");
  }
  touch();  // a texture's transparent texels can depend on the key
  return DD_OK;
}

STDMETHODIMP Surface::GetAttachedSurface(DDSCAPS2* caps, IDirectDrawSurface7** out) {
  Guard g;
  if (!caps || !out) return DDERR_INVALIDPARAMS;
  Surface* s = nullptr;
  if ((caps->dwCaps & DDSCAPS_BACKBUFFER) && back_) s = back_;
  else if ((caps->dwCaps & DDSCAPS_MIPMAP) && next_) s = next_;
  else if ((caps->dwCaps & DDSCAPS_ZBUFFER) && z_) s = z_;
  if (!s) {
    *out = nullptr;
    return DDERR_NOTFOUND;
  }
  s->AddRef();
  *out = s;
  return DD_OK;
}

STDMETHODIMP Surface::EnumAttachedSurfaces(void* ctx, LPDDENUMSURFACESCALLBACK7 cb) {
  Surface* list[3];
  int n = 0;
  {
    Guard g;
    if (!cb) return DDERR_INVALIDPARAMS;
    if (back_) list[n++] = back_;
    if (next_) list[n++] = next_;
    if (z_) list[n++] = z_;
    for (int i = 0; i < n; ++i) list[i]->AddRef();  // the callback owns one reference (DirectDraw rule)
  }
  for (int i = 0; i < n; ++i) {
    DDSURFACEDESC2 d = {};
    d.dwSize = sizeof(d);
    list[i]->fill_desc(&d);
    if (cb(list[i], &d, ctx) == DDENUMRET_CANCEL) {
      for (int j = i + 1; j < n; ++j) list[j]->Release();
      break;
    }
  }
  return DD_OK;
}

STDMETHODIMP Surface::Flip(IDirectDrawSurface7*, DWORD) {
  Guard g;
  if (role_ != Role::primary || !back_) return DDERR_NOTFLIPPABLE;
  dd_->present(back_);
  return DD_OK;
}

STDMETHODIMP Surface::Lock(RECT* rect, DDSURFACEDESC2* desc, DWORD flags, HANDLE) {
  Guard g;
  if (!desc || desc->dwSize != sizeof(DDSURFACEDESC2)) return DDERR_INVALIDPARAMS;
  if (role_ == Role::depth) return unsupported("Surface::Lock(Z buffer)");
  if (locked_) CORE_LOG_RATE(60000, "render11: Lock of a surface already locked (%dx%d %s)", w_, h_, name(fmt_));
  RECT r = rect ? *rect : full(this);
  r.left = std::max<LONG>(r.left, 0);
  r.top = std::max<LONG>(r.top, 0);
  r.right = std::min<LONG>(r.right, w_);
  r.bottom = std::min<LONG>(r.bottom, h_);
  if (r.right <= r.left || r.bottom <= r.top) return DDERR_INVALIDRECT;
  Surface* src = role_ == Role::primary && back_ ? back_ : this;
  if (src->gpu_backed() && !(flags & DDLOCK_WRITEONLY)) src->sync_from_gpu(r);
  locked_ = true;
  lock_rect_ = r;
  lock_flags_ = flags;
  fill_desc(desc);
  if (src != this) desc->lPitch = src->pitch_;
  uint8_t* base = src->mem_.data();
  if (is_block(fmt_)) desc->lpSurface = base + (r.top / 4) * pitch_ + (r.left / 4) * block_bytes(fmt_);
  else desc->lpSurface = base + r.top * src->pitch_ + r.left * (src->gpu_backed() ? 4 : bytes_per_pixel(fmt_));
  return DD_OK;
}

STDMETHODIMP Surface::Unlock(RECT*) {
  Guard g;
  if (!locked_) return DDERR_NOTLOCKED;
  locked_ = false;
  Surface* dst = role_ == Role::primary && back_ ? back_ : this;
  if (dst->gpu_backed()) {
    if (!(lock_flags_ & DDLOCK_READONLY)) dst->sync_to_gpu(lock_rect_);
  } else if (!(lock_flags_ & DDLOCK_READONLY)) {
    touch();
  }
  return DD_OK;
}

void Surface::sync_from_gpu(const RECT& r) {
  if (dd_->gpu().is_mirror(mem_.data())) dd_->gpu().cpu_read();
  else dd_->gpu().read_rect(r, mem_.data() + r.top * pitch_ + r.left * 4, pitch_);
}

void Surface::sync_to_gpu(const RECT& r) {
  if (dd_->gpu().is_mirror(mem_.data())) dd_->gpu().cpu_wrote(r);
  else dd_->gpu().write_rect(r, mem_.data() + r.top * pitch_ + r.left * 4, pitch_);
}

STDMETHODIMP Surface::Blt(RECT* dst_rect, IDirectDrawSurface7* src_iface, RECT* src_rect, DWORD flags, DDBLTFX* fx) {
  Guard g;
  auto* src = static_cast<Surface*>(src_iface);
  const RECT dr = dst_rect ? *dst_rect : full(this);
  if (flags & DDBLT_COLORFILL) {
    if (!fx) return DDERR_INVALIDPARAMS;
    return blit(dr, nullptr, dr, false, false, true, fx->dwFillColor, false);
  }
  if (flags & DDBLT_DEPTHFILL) {
    if (role_ != Role::depth || !dsv || !fx) return unsupported("Surface::Blt(DEPTHFILL)");
    const float depth = static_cast<float>(fx->dwFillDepth) / (fmt_ == Fmt::d16 ? 65535.0f : 4294967040.0f);
    hidden_before_depth_clear(dd_->gpu());  // hidden-work meter: kept draws tested on the depth they saw
    dd_->gpu().ctx()->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, depth, 0);
    return DD_OK;
  }
  if (!src) return DDERR_INVALIDPARAMS;
  if (flags & (DDBLT_KEYDEST | DDBLT_KEYDESTOVERRIDE | DDBLT_ROTATIONANGLE | DDBLT_DDFX | DDBLT_ALPHADEST |
               DDBLT_ALPHASRC | DDBLT_ZBUFFER))
    unsupported("Surface::Blt(flags beyond copy/source key/fill)");
  // The back buffer shown on the primary: a present that keeps the back buffer's content.
  if (role_ == Role::primary && src->role_ == Role::back) {
    dd_->present(src);
    return DD_OK;
  }
  const RECT sr = src_rect ? *src_rect : full(src);
  bool key = (flags & (DDBLT_KEYSRC | DDBLT_KEYSRCOVERRIDE)) != 0;
  if ((flags & DDBLT_KEYSRCOVERRIDE) && fx) {
    src->key_src_ = fx->ddckSrcColorkey;
    src->ck_src_ = true;
  }
  if (key && !src->ck_src_) key = false;
  return blit(dr, src, sr, key, false, false, 0, false);
}

STDMETHODIMP Surface::BltFast(DWORD x, DWORD y, IDirectDrawSurface7* src_iface, RECT* src_rect, DWORD flags) {
  Guard g;
  auto* src = static_cast<Surface*>(src_iface);
  if (!src) return DDERR_INVALIDPARAMS;
  const RECT sr = src_rect ? *src_rect : full(src);
  const RECT dr = {static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x) + (sr.right - sr.left),
                   static_cast<LONG>(y) + (sr.bottom - sr.top)};
  if (flags & DDBLTFAST_DESTCOLORKEY) unsupported("Surface::BltFast(DESTCOLORKEY)");
  const bool key = (flags & DDBLTFAST_SRCCOLORKEY) && src->ck_src_;
  return blit(dr, src, sr, key, false, false, 0, false);
}

HRESULT Surface::blit(const RECT& dr_in, Surface* src, const RECT& sr_in, bool src_key, bool, bool fill,
                      uint32_t fill_value, bool) {
  Surface* dst = role_ == Role::primary && back_ ? back_ : this;
  RECT dr = dr_in, sr = sr_in;
  const int dw0 = dr.right - dr.left, dh0 = dr.bottom - dr.top;
  if (dw0 <= 0 || dh0 <= 0) return DD_OK;
  const bool stretch = src && ((sr.right - sr.left) != dw0 || (sr.bottom - sr.top) != dh0);
  // Clip the destination; an unscaled source rect moves with it.
  if (!stretch) {
    const LONG cl = std::max<LONG>(std::max<LONG>(0 - dr.left, src ? 0 - sr.left : 0), 0);
    const LONG ct = std::max<LONG>(std::max<LONG>(0 - dr.top, src ? 0 - sr.top : 0), 0);
    dr.left += cl, sr.left += cl, dr.top += ct, sr.top += ct;
    LONG cr = std::max<LONG>(dr.right - dst->w_, 0), cb = std::max<LONG>(dr.bottom - dst->h_, 0);
    if (src) {
      cr = std::max<LONG>(cr, sr.right - src->w_);
      cb = std::max<LONG>(cb, sr.bottom - src->h_);
    }
    dr.right -= cr, sr.right -= cr, dr.bottom -= cb, sr.bottom -= cb;
  } else if (dr.left < 0 || dr.top < 0 || dr.right > dst->w_ || dr.bottom > dst->h_ || sr.left < 0 || sr.top < 0 ||
             sr.right > src->w_ || sr.bottom > src->h_) {
    CORE_LOG_RATE(60000, "render11: stretched Blt outside a surface skipped");
    return DDERR_INVALIDRECT;
  }
  const int dw = dr.right - dr.left, dh = dr.bottom - dr.top;
  if (dw <= 0 || dh <= 0) return DD_OK;

  if (fill) {
    if (dst->gpu_backed()) {
      dd_->gpu().fill_rect(dr, pixel_to_bgra8(Fmt::x8r8g8b8, fill_value));
      return DD_OK;
    }
    if (is_block(dst->fmt_)) return unsupported("Surface::Blt(COLORFILL on DXT)");
    const int bpp = bytes_per_pixel(dst->fmt_);
    for (int y = dr.top; y < dr.bottom; ++y)
      for (int x = dr.left; x < dr.right; ++x) put_px(dst->mem_.data() + y * dst->pitch_, x, bpp, fill_value);
    dst->touch();
    return DD_OK;
  }

  if (src->gpu_backed()) src->sync_from_gpu(sr);
  const Fmt sf = src->gpu_backed() ? Fmt::x8r8g8b8 : src->fmt_;
  const Fmt df = dst->gpu_backed() ? Fmt::x8r8g8b8 : dst->fmt_;
  const int sbpp = src->gpu_backed() ? 4 : bytes_per_pixel(sf);
  const int dbpp = dst->gpu_backed() ? 4 : bytes_per_pixel(df);

  if (is_block(sf) || is_block(df)) {
    if (sf != df || stretch || src_key || (sr.left | sr.top | dr.left | dr.top) & 3)
      return unsupported("Surface::Blt(DXT other than an aligned copy)");
    const int bytes = ((dw + 3) / 4) * block_bytes(sf);
    for (int by = 0; by < (dh + 3) / 4; ++by)
      std::memcpy(dst->mem_.data() + (dr.top / 4 + by) * dst->pitch_ + (dr.left / 4) * block_bytes(df),
                  src->mem_.data() + (sr.top / 4 + by) * src->pitch_ + (sr.left / 4) * block_bytes(sf), bytes);
    dst->touch();
    return DD_OK;
  }

  // Fast path into the render target: convert the source rect and write it, no readback.
  if (dst->gpu_backed() && !stretch && !src_key) {
    std::vector<uint32_t> tmp(static_cast<size_t>(dw) * dh);
    to_bgra8(sf, src->mem_.data() + sr.top * src->pitch_ + sr.left * sbpp, src->pitch_, dw, dh, tmp.data(), dw * 4);
    dd_->gpu().blit_rect(dr, tmp.data(), dw * 4, dd_->gpu().is_mirror(dst->mem_.data()));
    return DD_OK;
  }
  const int sw = sr.right - sr.left, sh = sr.bottom - sr.top;
  // Keyed or stretched into the render target (the renderer's Blt outside the optimized 2D span, F3.4d): drawn on
  // the GPU with the 2D filter when the target is scaled and that filter is on, else the CPU copy below.
  if (dst->gpu_backed() && dd_->gpu().filtered_blits()) {
    std::vector<uint32_t> tmp(static_cast<size_t>(sw) * sh);
    for (int y = 0; y < sh; ++y) {
      const uint8_t* srow = src->mem_.data() + (sr.top + y) * src->pitch_;
      for (int x = 0; x < sw; ++x) {
        const uint32_t v = get_px(srow, sr.left + x, sbpp);
        tmp[static_cast<size_t>(y) * sw + x] =
            src_key && in_key(v, src->key_src_) ? 0u : (pixel_to_bgra8(sf, v) | 0xff000000u);
      }
    }
    if (dd_->gpu().blit_src(dr, tmp.data(), sw, sh, dd_->gpu().is_mirror(dst->mem_.data()))) return DD_OK;
  }
  if (dst->gpu_backed()) dst->sync_from_gpu(dr);
  const bool same = sf == df;
  for (int y = 0; y < dh; ++y) {
    const int sy = sr.top + (stretch ? y * sh / dh : y);
    const uint8_t* srow = src->mem_.data() + sy * src->pitch_;
    uint8_t* drow = dst->mem_.data() + (dr.top + y) * dst->pitch_;
    if (same && !stretch && !src_key) {
      std::memcpy(drow + dr.left * dbpp, srow + sr.left * sbpp, static_cast<size_t>(dw) * dbpp);
      continue;
    }
    for (int x = 0; x < dw; ++x) {
      const int sx = sr.left + (stretch ? x * sw / dw : x);
      const uint32_t v = get_px(srow, sx, sbpp);
      if (src_key && in_key(v, src->key_src_)) continue;
      put_px(drow, dr.left + x, dbpp, same ? v : bgra8_to_pixel(df, pixel_to_bgra8(sf, v)));
    }
  }
  if (dst->gpu_backed()) dst->sync_to_gpu(dr);
  else dst->touch();
  return DD_OK;
}

STDMETHODIMP Surface::GetDDInterface(void** out) {
  Guard g;
  if (!out) return DDERR_INVALIDPARAMS;
  dd_->AddRef();
  *out = static_cast<IDirectDraw7*>(dd_);
  return DD_OK;
}

STDMETHODIMP Surface::GetUniquenessValue(DWORD* v) {
  if (!v) return DDERR_INVALIDPARAMS;
  *v = uniq_;
  return DD_OK;
}

STDMETHODIMP Surface::ChangeUniquenessValue() {
  ++uniq_;
  return DD_OK;
}

STDMETHODIMP Surface::SetPriority(DWORD p) {
  priority_ = p;
  return DD_OK;
}

STDMETHODIMP Surface::GetPriority(DWORD* p) {
  if (!p) return DDERR_INVALIDPARAMS;
  *p = priority_;
  return DD_OK;
}

STDMETHODIMP Surface::SetLOD(DWORD lod) {
  Guard g;
  top()->lod_ = lod;
  return DD_OK;
}

STDMETHODIMP Surface::GetLOD(DWORD* lod) {
  if (!lod) return DDERR_INVALIDPARAMS;
  *lod = top()->lod_;
  return DD_OK;
}

bool Surface::average(float rgb[3]) {
  Surface* t = top();
  if (t != this) return t->average(rgb);
  if (gpu_backed() || fmt_ == Fmt::unknown || mem_.empty()) return false;
  if (avg_version_ != version_) {
    double m[3] = {};
    if (!mean_rgb(fmt_, mem_.data(), pitch_, w_, h_, m)) return false;
    for (int k = 0; k < 3; ++k) avg_[k] = static_cast<float>(m[k] / 255.0);
    avg_version_ = version_;
  }
  for (int k = 0; k < 3; ++k) rgb[k] = avg_[k];
  return true;
}

bool Surface::holes() {
  Surface* t = top();
  if (t != this) return t->holes();
  if (gpu_backed() || fmt_ == Fmt::unknown || mem_.empty()) return true;
  if (holes_version_ != version_) {
    std::vector<uint32_t> tmp(static_cast<size_t>(w_) * h_);
    to_bgra8(fmt_, mem_.data(), pitch_, w_, h_, tmp.data(), w_ * 4);
    holes_ = std::any_of(tmp.begin(), tmp.end(), [](uint32_t p) { return (p >> 24) == 0; });
    holes_version_ = version_;
  }
  return holes_;
}

ID3D11ShaderResourceView* Surface::texture_view() {
  Surface* t = top();
  if (t != this) return t->texture_view();
  if (srv_ && gpu_version_ == version_) return srv_.Get();
  if (gpu_backed() || fmt_ == Fmt::unknown) return nullptr;
  ID3D11Device* dev = dd_->gpu().dev();
  // DXT stays compressed when the first level is block-aligned; everything else becomes B8G8R8A8.
  const bool bc = is_block(fmt_) && (w_ % 4) == 0 && (h_ % 4) == 0;
  if (!tex_) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = static_cast<UINT>(w_);
    td.Height = static_cast<UINT>(h_);
    td.MipLevels = static_cast<UINT>(levels_);
    td.ArraySize = 1;
    td.Format = bc ? gpu_format(fmt_) : DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev->CreateTexture2D(&td, nullptr, &tex_);
    if (SUCCEEDED(hr)) hr = dev->CreateShaderResourceView(tex_.Get(), nullptr, &srv_);
    if (FAILED(hr)) {
      CORE_LOG_RATE(10000, "render11: texture %dx%d %s x%d failed %08lx", w_, h_, name(fmt_), levels_,
                    static_cast<unsigned long>(hr));
      tex_.Reset();
      srv_.Reset();
      return nullptr;
    }
    ++counters().textures;
  }
  std::vector<uint32_t> tmp;
  UINT level = 0;
  for (Surface* s = this; s && level < static_cast<UINT>(levels_); s = s->next_, ++level) {
    if (bc) {
      dd_->gpu().ctx()->UpdateSubresource(tex_.Get(), level, nullptr, s->mem_.data(), static_cast<UINT>(s->pitch_), 0);
      counters().upload_bytes += s->mem_.size();
    } else {
      tmp.resize(static_cast<size_t>(s->w_) * s->h_);
      to_bgra8(fmt_, s->mem_.data(), s->pitch_, s->w_, s->h_, tmp.data(), s->w_ * 4);
      if (level == 0 && soft_) {
        uint32_t lo[3] = {255, 255, 255};
        bool any = false;
        for (uint32_t p : tmp) {
          if ((p & 0xffffffu) == 0) continue;
          any = true;
          for (int k = 0; k < 3; ++k) lo[k] = (std::min)(lo[k], (p >> (16 - 8 * k)) & 255u);
        }
        if (any) floor_note(this, (lo[0] << 16) | (lo[1] << 8) | lo[2]);
      }
      dd_->gpu().ctx()->UpdateSubresource(tex_.Get(), level, nullptr, tmp.data(), static_cast<UINT>(s->w_ * 4), 0);
      counters().upload_bytes += tmp.size() * 4;
    }
  }
  ++counters().uploads;
  gpu_version_ = version_;
  return srv_.Get();
}

}  // namespace ddraw11
