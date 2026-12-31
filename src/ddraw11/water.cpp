// Water reflection copies (F5.7b1, D303-D309; ddraw11.h set_water_classifier, core/water_reflect.h): the game image
// and its Z copied once per frame at the first water draw, for the water pixel shader (device_hlsl.h kPsHlsl WATER).
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include "core/log.h"
#include "core/ray_world.h"
#include "core/water_reflect.h"
#include "ddraw11/gpu.h"
#include "ddraw11/objects.h"

namespace ddraw11 {
namespace {

// Z copy: the game Z as a float into an R32 float target; multisample: the farthest sample of the pixel (F5.7d2c):
// an edge pixel's water samples lie over what is behind the near object, so sample 0 on a rail made them clear
// (path 0) and showed the clear color behind the water as a light line around the rails.
const char kWaterZHlsl[] = R"(
#ifdef MS
Texture2DMS<float> zin : register(t0);
#else
Texture2D<float> zin : register(t0);
#endif
float4 vs(uint id : SV_VertexID) : SV_Position {
  float2 uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float ps(float4 p : SV_Position) : SV_Target {
#ifdef MS
  uint w, h, n;
  zin.GetDimensions(w, h, n);
  float z = 0;
  for (uint i = 0; i < n; ++i) z = max(z, zin.Load(int2(p.xy), i));
  return z;
#else
  return zin.Load(int3(p.xy, 0));
#endif
}
)";

double ms_since(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

}  // namespace

void list_water_shaders(std::vector<ShaderReq>* out) {
  out->push_back({kWaterZHlsl, "vs", "vs_4_0", {}});
  out->push_back({kWaterZHlsl, "ps", "ps_4_1", {}});
  out->push_back({kWaterZHlsl, "ps", "ps_4_1", {{"MS", "1"}}});
}

WaterParams& Gpu::water_params() {
  static WaterParams p;
  return p;
}

WaterStats& Gpu::water_counters() {
  static WaterStats s = {};
  return s;
}

namespace {
struct PlaneAcc {
  float y;
  uint64_t tris;  // screen pixels of the plane's water draws (F5.7e, D365)
};
constexpr int kPlanes = 8;
PlaneAcc g_acc[kPlanes];
int g_acc_n = 0;
PlaneAcc g_last[kPlanes];  // the last finished frame's planes (water_planes)
int g_last_n = 0;
uint64_t g_acc_frame = ~0ull;
// The plane with the most triangles of the frame g_acc_frame into the counters.
void plane_publish() {
  if (!g_acc_n || g_acc_frame == ~0ull) return;
  for (int i = 0; i < g_acc_n; ++i) g_last[i] = g_acc[i];
  g_last_n = g_acc_n;
  int best = 0;
  for (int i = 1; i < g_acc_n; ++i)
    if (g_acc[i].tris > g_acc[best].tris) best = i;
  WaterStats& s = Gpu::water_counters();
  s.plane_y = g_acc[best].y, s.plane_frame = g_acc_frame;
}
}  // namespace

void Gpu::water_plane_note(float plane_y, uint64_t tris, uint64_t frame) {
  if (frame != g_acc_frame) {
    plane_publish();
    g_acc_n = 0, g_acc_frame = frame;
  }
  for (int i = 0; i < g_acc_n; ++i)
    if (std::fabs(g_acc[i].y - plane_y) <= core::water_reflect::kPlaneMerge) {
      g_acc[i].tris += tris;
      return;
    }
  if (g_acc_n < kPlanes) g_acc[g_acc_n++] = {plane_y, tris};
}

bool Gpu::water_capture(ID3D11DepthStencilView* dsv, ID3D11ShaderResourceView* srv[2]) {
  srv[0] = srv[1] = nullptr;
  if (wfailed_ || !dsv || !dev_ || !rt_ || off_on_) return false;
  const uint64_t frame = counters().presents;
  const DXGI_FORMAT none = DXGI_FORMAT_UNKNOWN;
  if (frame == wframe_ && wcol_srv_ && wz_srv_) {
    srv[0] = wcol_srv_.Get(), srv[1] = wz_srv_.Get();
    return true;
  }
  const auto t0 = std::chrono::steady_clock::now();
  ComPtr<ID3D11Resource> zres;
  dsv->GetResource(&zres);
  ComPtr<ID3D11Texture2D> ztex;
  if (!zres || FAILED(zres.As(&ztex))) return false;
  D3D11_TEXTURE2D_DESC zd = {};
  ztex->GetDesc(&zd);
  if (!(zd.BindFlags & D3D11_BIND_SHADER_RESOURCE) || zd.Width != static_cast<UINT>(rt_w_) ||
      zd.Height != static_cast<UINT>(rt_h_))
    return false;
  if (!wvs_) {
    ComPtr<ID3DBlob> b = compile(kWaterZHlsl, "vs", "vs_4_0", nullptr);
    const D3D_SHADER_MACRO ms[] = {{"MS", "1"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> p0 = compile(kWaterZHlsl, "ps", "ps_4_1", nullptr);
    ComPtr<ID3DBlob> p1 = compile(kWaterZHlsl, "ps", "ps_4_1", ms);
    if (!b || !p0 || !p1 ||
        FAILED(dev_->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &wvs_)) ||
        FAILED(dev_->CreatePixelShader(p0->GetBufferPointer(), p0->GetBufferSize(), nullptr, &wps_[0])) ||
        FAILED(dev_->CreatePixelShader(p1->GetBufferPointer(), p1->GetBufferSize(), nullptr, &wps_[1]))) {
      CORE_LOG("water: copy shaders failed; reflection off");
      wfailed_ = true;
      return false;
    }
  }
  if (ww_ != rt_w_ || wh_ != rt_h_ || !wcol_ || !wz_) {
    wcol_.Reset(), wcol_srv_.Reset(), wz_.Reset(), wz_srv_.Reset(), wz_rtv_.Reset();
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = static_cast<UINT>(rt_w_);
    td.Height = static_cast<UINT>(rt_h_);
    td.MipLevels = td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &wcol_);
    if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(wcol_.Get(), nullptr, &wcol_srv_);
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (SUCCEEDED(hr)) hr = dev_->CreateTexture2D(&td, nullptr, &wz_);
    if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(wz_.Get(), nullptr, &wz_srv_);
    if (SUCCEEDED(hr)) hr = dev_->CreateRenderTargetView(wz_.Get(), nullptr, &wz_rtv_);
    if (FAILED(hr)) {
      CORE_LOG("water: copies %dx%d failed %08lx; reflection off", rt_w_, rt_h_, static_cast<unsigned long>(hr));
      wcol_.Reset(), wcol_srv_.Reset(), wz_.Reset(), wz_srv_.Reset(), wz_rtv_.Reset();
      wfailed_ = true;
      return false;
    }
    ww_ = rt_w_, wh_ = rt_h_;
    CORE_LOG("water: copies %dx%d made", rt_w_, rt_h_);
  }
  if (wzin_res_.Get() != zres.Get() || !wzin_srv_) {
    wzin_srv_.Reset();
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = zd.Format == DXGI_FORMAT_R24G8_TYPELESS ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS
                : zd.Format == DXGI_FORMAT_R16_TYPELESS ? DXGI_FORMAT_R16_UNORM
                : zd.Format == DXGI_FORMAT_R32_TYPELESS ? DXGI_FORMAT_R32_FLOAT
                                                        : none;
    sd.ViewDimension = zd.SampleDesc.Count > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (sd.Format == none || FAILED(dev_->CreateShaderResourceView(ztex.Get(), &sd, &wzin_srv_))) return false;
    wzin_res_ = zres;
  }
  // The water views (PS t9, t10) may still be bound from the last frame: unbind before writing the copies.
  ID3D11ShaderResourceView* nil[2] = {};
  ctx_->PSSetShaderResources(9, 2, nil);
  // Color: the draws so far (MSAA resolved into the copy; the target itself stays as it is).
  if (ms_) ctx_->ResolveSubresource(wcol_.Get(), 0, ms_.Get(), 0, DXGI_FORMAT_B8G8R8A8_UNORM);
  else ctx_->CopyResource(wcol_.Get(), rt_.Get());
  // Z: a fullscreen triangle into the R32 copy, the game Z unbound meanwhile.
  ID3D11RenderTargetView* rtv = wz_rtv_.Get();
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT v = {0, 0, static_cast<float>(rt_w_), static_cast<float>(rt_h_), 0, 1};
  ctx_->RSSetViewports(1, &v);
  ctx_->RSSetState(nullptr);
  ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(nullptr, 0);
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->VSSetShader(wvs_.Get(), nullptr, 0);
  ctx_->GSSetShader(nullptr, nullptr, 0);
  ctx_->PSSetShader(wps_[zd.SampleDesc.Count > 1 ? 1 : 0].Get(), nullptr, 0);
  ID3D11ShaderResourceView* zin = wzin_srv_.Get();
  ctx_->PSSetShaderResources(0, 1, &zin);
  ctx_->Draw(3, 0);
  ID3D11ShaderResourceView* n1 = nullptr;
  ctx_->PSSetShaderResources(0, 1, &n1);
  ID3D11RenderTargetView* no_rtv = nullptr;
  ctx_->OMSetRenderTargets(1, &no_rtv, nullptr);
  ia_forget();
  ++gs_gen_;
  ++epoch_;  // the device's draw state caches rebind (target, Z, shaders, views)
  ++srv_gen_;
  wframe_ = frame;
  ++water_counters().captures;
  water_counters().capture_ms += ms_since(t0);
  srv[0] = wcol_srv_.Get(), srv[1] = wz_srv_.Get();
  return true;
}

ID3D11Query* Gpu::water_vis_begin() {
  // Queries are made on demand; 64 was too few (F5.5h: bootcamp start, ~170 one-polygon water draws of two water123
  // objects per frame, every frame dropped as unknown, so the mirror pass never stopped for hidden water).
  constexpr size_t kMax = 512;
  const uint64_t frame = counters().presents;
  if (wvis_[wvis_at_].frame != frame) {
    water_visible(nullptr);  // collects what is ready before a slot is reused
    wvis_at_ = (wvis_at_ + 1) % 6;
    WaterVis& n = wvis_[wvis_at_];
    n.used = 0, n.frame = frame, n.partial = false;
    n.per_px = double(scale_x()) * scale_y() * samples();
  }
  WaterVis& v = wvis_[wvis_at_];
  if (v.used + 1 > water_counters().vis_max_q) water_counters().vis_max_q = v.used + 1;
  if (v.used == v.q.size()) {
    ComPtr<ID3D11Query> q;
    const D3D11_QUERY_DESC qd = {D3D11_QUERY_OCCLUSION, 0};
    if (v.q.size() >= kMax || FAILED(dev_->CreateQuery(&qd, &q))) {
      v.partial = true;
      return nullptr;
    }
    v.q.push_back(q);
  }
  ID3D11Query* q = v.q[v.used++].Get();
  ctx_->Begin(q);
  return q;
}

bool Gpu::water_visible(double* px) {
  const uint64_t now = counters().presents;
  for (WaterVis& v : wvis_) {
    if (v.frame == ~0ull || v.frame >= now) continue;  // empty or still being drawn
    if (v.partial || (wvis_frame_ != ~0ull && v.frame < wvis_frame_)) {
      if (v.partial) ++water_counters().vis_partial;
      v.frame = ~0ull;
      continue;
    }
    UINT64 sum = 0;
    bool ready = true;
    for (size_t i = v.used; i-- > 0 && ready;) {  // the last one first: ready last
      UINT64 n = 0;
      ready = ctx_->GetData(v.q[i].Get(), &n, sizeof n, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
      sum += n;
    }
    if (!ready) continue;
    wvis_px_ = v.per_px > 0 ? double(sum) / v.per_px : double(sum);
    wvis_frame_ = v.frame;
    ++water_counters().vis_counted;
    v.frame = ~0ull;
  }
  if (wvis_frame_ == ~0ull || wvis_frame_ + core::water_reflect::kVisFresh < now) return false;
  if (px) *px = wvis_px_;
  return true;
}

int water_planes(float* y, unsigned long long* tris, int max) {
  Guard g;
  if (g_acc_frame != counters().presents) plane_publish();
  int n = 0;
  for (; n < g_last_n && n < max; ++n) y[n] = g_last[n].y, tris[n] = g_last[n].tris;
  return n;
}

void set_water_mode(bool planar, bool sky) {
  Guard g;
  Gpu::water_params().planar = planar, Gpu::water_params().sky = sky;
  params_changed();
}

void set_water_params(const WaterParams& p) {
  Guard g;
  Gpu::water_params() = p;
  params_changed();
}

namespace {
RainState g_rain;
std::chrono::steady_clock::time_point g_rain_at;
bool g_rain_set = false;
}  // namespace

// No params_changed(): the rain constants go up with each water draw's own constants.
void set_rain(const RainState& r) {
  Guard g;
  g_rain = r;
  g_rain_at = std::chrono::steady_clock::now();
  g_rain_set = true;
}

bool Gpu::rain_now(RainState* out) {
  if (!g_rain_set || !(g_rain.density > 0) || ms_since(g_rain_at) > kRainStaleMs) return false;
  *out = g_rain;
  return true;
}

namespace {
struct WaterLamp {
  float pos[3], radius, rgb[3];
  float seen;   // 0..1: fades in while the eye sees the lamp, out while a wall hides it
  bool clear;   // last wall test
};
std::vector<WaterLamp> g_water_lamps;
core::RayWorld g_walls;
// Every lamp around is tested, some per frame: only those in sight count against kWaterLamps. A limit on the nearest
// ones of all, hidden ones too, made a torch in plain view light up one step closer (D455).
constexpr size_t kLampsTested = 512, kLampRays = 8;
constexpr double kLampFadeMs = 300;
std::vector<size_t> g_lamp_near;  // of this frame, nearest first
size_t g_lamp_turn = 0;
uint64_t g_lamp_frame = ~0ull;
std::chrono::steady_clock::time_point g_lamp_at;
}  // namespace

void water_lamp(const float pos[3], float radius, const float rgb[3]) {
  Guard g;
  if (g_water_lamps.size() >= size_t(kWaterLampsMax)) return;
  WaterLamp l = {};
  std::memcpy(l.pos, pos, sizeof l.pos), std::memcpy(l.rgb, rgb, sizeof l.rgb);
  l.radius = radius;
  g_water_lamps.push_back(l);
}

void water_lamps_clear() {
  Guard g;
  g_water_lamps.clear(), g_lamp_near.clear();
}

size_t water_lamps() {
  Guard g;
  return g_water_lamps.size();
}

static unsigned g_walls_gen = 0;
void Gpu::set_walls(const float* xyz, size_t tris) { g_walls.build(xyz, tris), ++g_walls_gen; }

bool world_blocked(const float a[3], const float b[3]) {
  Guard g;
  return g_walls.blocked(a, b);
}

unsigned world_walls() {
  Guard g;
  return g_walls.triangles() ? (std::max)(g_walls_gen, 1u) : 0;
}

int Gpu::lamps_near(const float eye[3], int n, float (*pos)[4], float (*rgb)[4]) {
  if (g_lamp_frame != counters().presents) {
    g_lamp_frame = counters().presents;
    const double ms = (std::min)(ms_since(g_lamp_at), 100.0);
    g_lamp_at = std::chrono::steady_clock::now();
    std::vector<std::pair<float, size_t>> d;
    for (size_t i = 0; i < g_water_lamps.size(); ++i) {
      const float* p = g_water_lamps[i].pos;
      const float x = p[0] - eye[0], y = p[1] - eye[1], z = p[2] - eye[2];
      d.emplace_back(x * x + y * y + z * z, i);
    }
    const size_t m = (std::min)(d.size(), kLampsTested);
    std::partial_sort(d.begin(), d.begin() + static_cast<ptrdiff_t>(m), d.end());
    g_lamp_near.clear();
    for (size_t i = 0; i < m; ++i) g_lamp_near.push_back(d[i].second);
    for (size_t k = 0; k < kLampRays && k < m; ++k) {
      WaterLamp& l = g_water_lamps[g_lamp_near[g_lamp_turn++ % m]];
      // Stop 12 units before the lamp: it may sit in its bracket or wall.
      const float v[3] = {l.pos[0] - eye[0], l.pos[1] - eye[1], l.pos[2] - eye[2]};
      const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), f = len > 24 ? (len - 12) / len : 0.5f;
      const float end[3] = {eye[0] + v[0] * f, eye[1] + v[1] * f, eye[2] + v[2] * f};
      l.clear = !g_walls.blocked(eye, end);
    }
    const float step = float(ms / kLampFadeMs);
    int in_sight = 0;
    for (size_t i : g_lamp_near) {
      WaterLamp& l = g_water_lamps[i];
      const bool want = l.clear && in_sight++ < n;  // past the n nearest in sight: fade out, not a cut
      l.seen = (std::min)((std::max)(l.seen + (want ? step : -step), 0.0f), 1.0f);
    }
  }
  int m = 0;
  for (size_t i : g_lamp_near) {
    const WaterLamp& l = g_water_lamps[i];
    if (m >= n) break;
    if (l.seen <= 0) continue;
    for (int k = 0; k < 3; ++k) pos[m][k] = l.pos[k], rgb[m][k] = l.rgb[k] * l.seen;
    pos[m][3] = l.radius, rgb[m][3] = 0, ++m;
  }
  return m;
}

WaterStats water_stats() {
  Guard g;
  if (g_acc_frame != counters().presents) plane_publish();  // the last finished frame's main plane
  WaterStats s = Gpu::water_counters();
  s.frames = counters().presents;
  Gpu* gpu = Gpu::newest();
  s.vis_px = 0;
  s.vis_known = gpu && gpu->water_visible(&s.vis_px);
  return s;
}

}  // namespace ddraw11
