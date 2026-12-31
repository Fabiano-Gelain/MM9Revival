// Sun map world layer and pass camera (F5.3b1, ddraw11.h set_sun_world, docs/research/sun_lighting.md).
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

#include "core/log.h"
#include "core/reproject.h"
#include "core/sun_rule.h"
#include "core/world_normals.h"
#include "ddraw11/gpu.h"

namespace ddraw11 {
namespace {

// World triangles into the world layer: clip = p * VIEW * PROJ (row vectors, as the client's own matrices); pixels
// above the cut height are dropped (D156: ceilings and roofs over the casters do not block the sun).
const char kSunWorldHlsl[] = R"(
cbuffer C : register(b0) { row_major float4x4 vp; float4 cut; };
struct V { float4 pos : SV_Position; float y : TEXCOORD0; };
V vs(float3 p : POSITION) { V o; o.pos = mul(float4(p, 1), vp); o.y = p.y; return o; }
void ps(V i) { clip(cut.x - i.y); }
// World behind the props (F5.6g, D346): surfaces nearer the light than the prop of this texel (or on it, cut.y) are
// dropped, so the nearest one left is the first world surface the prop's shadow falls on. No prop: nothing dropped.
Texture2DArray<float> props : register(t0);
void ps_behind(V i) {
  float p = props.Load(int4(int2(i.pos.xy), (int)cut.z, 0));
  clip(p >= 1.0 || i.pos.z > p + cut.y ? 1 : -1);
}
)";

struct SunConst {
  float vp[16];
  float cut[4];
};

// The world triangles are kept for every device (a renderer reload makes a new one): generation-checked.
std::vector<float> g_world;
uint32_t g_world_gen = 0;
// World sun normals (F5.6b2e): the polygons as given, built on first use for the asked tol / crease.
core::world_normals::World g_wn;
uint32_t g_wn_gen = 0;
bool g_wn_built = false;
float g_wn_tol = -1, g_wn_crease = -1;

void mul4(const float* a, const float* b, float* out) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      float s = 0;
      for (int k = 0; k < 4; ++k) s += a[r * 4 + k] * b[k * 4 + c];
      out[r * 4 + c] = s;
    }
}

}  // namespace

void Gpu::set_sun_world(const float* xyz, size_t vertices) {
  g_world.assign(xyz, xyz + (xyz ? vertices / 3 * 3 * 3 : 0));
  ++g_world_gen;
}

void Gpu::set_world_polys(const float* xyz, const uint16_t* counts, const uint32_t* tags, const uint32_t* flags,
                          size_t polys) {
  g_wn = core::world_normals::World();
  size_t at = 0;
  for (size_t i = 0; xyz && i < polys; ++i) {
    g_wn.add(xyz + 3 * at, counts[i], tags[i], flags[i], true);
    at += counts[i];
  }
  g_wn_built = false;
  ++g_wn_gen;
}

uint32_t Gpu::world_normals_gen() { return g_wn_gen; }

const core::world_normals::World* Gpu::world_normals(float tol, float crease_deg, uint32_t* gen, double* build_ms) {
  *gen = g_wn_gen;
  *build_ms = -1;
  if (g_wn.polys.empty()) return nullptr;
  if (!g_wn_built || tol != g_wn_tol || crease_deg != g_wn_crease) {
    const auto t0 = std::chrono::steady_clock::now();
    g_wn.build(tol, std::cos(crease_deg * 3.14159265f / 180.0f));
    *build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    g_wn_built = true, g_wn_tol = tol, g_wn_crease = crease_deg;
  }
  return &g_wn;
}

// While a redraw cross-fade runs (F5.5e) the key also changes with its weight (one step per 1/256), so the device
// rebuilds the shadow constants as the fade moves on.
uint64_t Gpu::shadow_data_key() const {
  uint64_t step = 0;
  if (st_old_c_ >= 0) step = 1 + static_cast<uint64_t>(static_fade_weight() * 255.0f);
  return (static_cast<uint64_t>(sh_data_gen_) << 32) | (step << 24) | (g_world_gen & 0xffffffu);
}

void Gpu::set_sun_tile(int index, const float rect[4]) {
  if (!off_on_ || index < 0 || index >= kSunTiles || !rect) return;
  tile_cur_ = index;
  SunTile& t = tiles_[index];
  t = {};
  std::memcpy(t.rect, rect, sizeof t.rect);
  t.top_y = -1e30f;
  if (tiles_n_ < index + 1) tiles_n_ = index + 1;
}

void Gpu::note_sun_draw(const D3DMATRIX& view, const D3DMATRIX& proj, const D3DVIEWPORT7& vp, DWORD fvf,
                        const uint8_t* v, DWORD count, UINT stride) {
  // No set_sun_tile in this pass: one tile over the whole logical square (F5.3b1).
  if (tile_cur_ < 0) {
    const float whole[4] = {0, 0, static_cast<float>(off_logical_), static_cast<float>(off_logical_)};
    set_sun_tile(0, whole);
    if (tile_cur_ < 0) return;
  }
  SunTile& t = tiles_[tile_cur_];
  t.camera = true;
  std::memcpy(t.view, &view, sizeof t.view);
  std::memcpy(t.proj, &proj, sizeof t.proj);
  SunPass& s = sun_pass_;
  s.camera = true;
  std::memcpy(s.view, &view, sizeof s.view);
  std::memcpy(s.proj, &proj, sizeof s.proj);
  // The client's own transform maps its camera rect, not the device viewport (left at the game's full screen
  // during the pass, run f53b1_m2): the tile's rect.
  std::memcpy(s.vp, t.rect, sizeof s.vp);
  s.dev_vp[0] = static_cast<float>(vp.dwX), s.dev_vp[1] = static_cast<float>(vp.dwY);
  s.dev_vp[2] = static_cast<float>(vp.dwWidth), s.dev_vp[3] = static_cast<float>(vp.dwHeight);
  if ((fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW || !v) return;
  if (!s.rhw_vertices) s.top_y = -1e30f;
  s.rhw_vertices += count;
  t.vertices += count;
  const core::reproject::Camera cam = core::reproject::make(t.view, t.proj, t.rect[0], t.rect[1], t.rect[2], t.rect[3]);
  if (!cam.ok) return;
  for (DWORD i = 0; i < count; ++i) {
    float p[4];
    std::memcpy(p, v + static_cast<size_t>(i) * stride, sizeof p);
    if (p[0] < t.rect[0] - 1 || p[1] < t.rect[1] - 1 || p[0] > t.rect[0] + t.rect[2] + 1 || p[1] > t.rect[1] + t.rect[3] + 1)
      ++t.spill;
    if (!(p[3] > 0)) continue;
    double w[3], x, y, z, rhw;
    core::reproject::to_world(cam, p[0], p[1], p[3], w);
    if (!core::reproject::to_screen(cam, w, &x, &y, &z, &rhw)) continue;
    ++s.rebuilt;
    s.top_y = (std::max)(s.top_y, static_cast<float>(w[1]));
    t.top_y = (std::max)(t.top_y, static_cast<float>(w[1]));
    s.z_err = (std::max)(s.z_err, static_cast<float>(std::fabs(z - p[2])));
  }
}

void list_sun_shaders(std::vector<ShaderReq>* out) {
  out->push_back({kSunWorldHlsl, "vs", "vs_4_0", {}});
  out->push_back({kSunWorldHlsl, "ps", "ps_4_0", {}});
  out->push_back({kSunWorldHlsl, "ps_behind", "ps_4_0", {}});
}

bool Gpu::make_sun_pipeline() {
  if (sun_vs_) return true;
  if (sun_pipeline_failed_) return false;
  sun_pipeline_failed_ = true;  // until every part is made
  ComPtr<ID3DBlob> vs = compile(kSunWorldHlsl, "vs", "vs_4_0", nullptr);
  ComPtr<ID3DBlob> ps = compile(kSunWorldHlsl, "ps", "ps_4_0", nullptr);
  if (!vs || !ps) return false;
  if (FAILED(dev_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &sun_vs_))) return false;
  if (FAILED(dev_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &sun_ps_))) return false;
  ComPtr<ID3DBlob> pb = compile(kSunWorldHlsl, "ps_behind", "ps_4_0", nullptr);
  if (!pb || FAILED(dev_->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &sun_ps_behind_)))
    return false;
  const D3D11_INPUT_ELEMENT_DESC el = {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
  if (FAILED(dev_->CreateInputLayout(&el, 1, vs->GetBufferPointer(), vs->GetBufferSize(), &sun_layout_))) return false;
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = sizeof(SunConst);
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(dev_->CreateBuffer(&bd, nullptr, &sun_cb_))) return false;
  D3D11_RASTERIZER_DESC rd = {};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.DepthClipEnable = TRUE;
  if (FAILED(dev_->CreateRasterizerState(&rd, &sun_raster_))) return false;
  D3D11_DEPTH_STENCIL_DESC dd = {};
  dd.DepthEnable = TRUE;
  dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  dd.DepthFunc = D3D11_COMPARISON_LESS;
  if (FAILED(dev_->CreateDepthStencilState(&dd, &sun_depth_))) return false;
  sun_pipeline_failed_ = false;
  return true;
}

bool Gpu::make_sun_depth(ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11DepthStencilView>& dsv,
                         ComPtr<ID3D11ShaderResourceView>& srv) {
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = td.Height = static_cast<UINT>(off_size_);
  td.MipLevels = td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R32_TYPELESS;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;  // shader view: shadows (F5.3b2)
  D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
  dd.Format = DXGI_FORMAT_D32_FLOAT;
  dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
  sd.Format = DXGI_FORMAT_R32_FLOAT;
  sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  sd.Texture2D.MipLevels = 1;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &tex)) || FAILED(dev_->CreateDepthStencilView(tex.Get(), &dd, &dsv)) ||
      FAILED(dev_->CreateShaderResourceView(tex.Get(), &sd, &srv))) {
    tex.Reset();
    dsv.Reset();
    srv.Reset();
    return false;
  }
  return true;
}

bool Gpu::sun_world_buffer() {
  if (sun_world_gen_ != g_world_gen) {
    sun_world_gen_ = g_world_gen;
    sun_vb_.Reset();
    sun_world_verts_ = 0;
    if (!g_world.empty()) {
      D3D11_BUFFER_DESC bd = {};
      bd.ByteWidth = static_cast<UINT>(g_world.size() * sizeof(float));
      bd.Usage = D3D11_USAGE_IMMUTABLE;
      bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      D3D11_SUBRESOURCE_DATA init = {g_world.data(), 0, 0};
      if (SUCCEEDED(dev_->CreateBuffer(&bd, &init, &sun_vb_))) sun_world_verts_ = static_cast<UINT>(g_world.size() / 3);
      else CORE_LOG("render11: sun world buffer (%u bytes) failed", bd.ByteWidth);
    }
  }
  return sun_vb_ != nullptr;
}

bool Gpu::draw_sun_layer(bool per_tile, float cut, uint64_t* triangles) {
  if (triangles) *triangles = 0;
  shadow_ready_ = false;  // until this map is complete
  shadow_n_ = 0;
  ++sh_data_gen_;
  if (off_on_ || !dev_ || !off_size_ || off_logical_ <= 0 || !sun_pass_.camera || !make_sun_pipeline()) return false;
  if (!sun_z_ && !make_sun_depth(sun_z_, sun_dsv_, sun_srv_)) return false;
  const bool uncut = shadow_params().chars && !lamp_layer_;
  shadow_uncut_ = false;
  if (uncut && !sun_zu_ && !make_sun_depth(sun_zu_, sun_dsvu_, sun_srvu_)) CORE_LOG("render11: uncut world layer failed");
  sun_world_buffer();
  drop_shadow_srvs();
  ctx_->ClearDepthStencilView(sun_dsv_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
  const bool draw_uncut = uncut && sun_dsvu_;
  if (draw_uncut) ctx_->ClearDepthStencilView(sun_dsvu_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
  const float sc = static_cast<float>(off_size_) / off_logical_;
  bool bound = false;
  UINT drawn = 0;
  for (int i = 0; i < tiles_n_; ++i) {
    const SunTile& t = tiles_[i];
    // Shadow lookups (F5.3b2): the light's perspective PROJ (row vectors, may be scaled, e.g. by 1/far): clip z =
    // vz p33 + p43, w = vz p34, so stored z = k + a / vz. Every tile has the same PROJ (same fov, near, far).
    const float* P = t.proj;
    if (!t.camera || !t.vertices || P[11] == 0) continue;
    SunConst k = {};
    mul4(t.view, t.proj, k.vp);
    const int n = shadow_n_++;
    std::memcpy(shadow_vp_[n], k.vp, sizeof shadow_vp_[n]);
    for (int c = 0; c < 4; ++c) shadow_rect_[n][c] = t.rect[c] * sc;
    shadow_dp_[0] = P[10] / P[11];
    shadow_dp_[1] = P[14] / P[11];
    shadow_dp_[3] = 1.0f / P[11];
    if (!sun_vb_) continue;  // empty world layer
    if (lamp_layer_ && (lamp_skip_ >> i & 1)) continue;  // a lamp tile that takes its cube's world layer (D506)
    k.cut[0] = per_tile ? (t.top_y > -1e29f ? t.top_y + cut : FLT_MAX) : cut;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(sun_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    std::memcpy(m.pData, &k, sizeof k);
    ctx_->Unmap(sun_cb_.Get(), 0);
    if (!bound) {
      bound = true;
      ID3D11RenderTargetView* no_rtv = nullptr;
      ctx_->OMSetRenderTargets(1, &no_rtv, sun_dsv_.Get());
      ctx_->RSSetState(sun_raster_.Get());
      ctx_->OMSetDepthStencilState(sun_depth_.Get(), 0);
      ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
      ctx_->IASetInputLayout(sun_layout_.Get());
      ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      const UINT stride = 12, offset = 0;
      ID3D11Buffer* vb = sun_vb_.Get();
      ctx_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
      ia_forget();
      ctx_->VSSetShader(sun_vs_.Get(), nullptr, 0);
      ID3D11Buffer* cb = sun_cb_.Get();
      ctx_->VSSetConstantBuffers(0, 1, &cb);
      ctx_->PSSetShader(sun_ps_.Get(), nullptr, 0);
      ctx_->PSSetConstantBuffers(0, 1, &cb);
    }
    const D3D11_VIEWPORT v = {t.rect[0] * sc, t.rect[1] * sc, t.rect[2] * sc, t.rect[3] * sc, 0.0f, 1.0f};
    ctx_->RSSetViewports(1, &v);
    gs_reset();
    ctx_->Draw(sun_world_verts_, 0);
    drawn += sun_world_verts_ / 3;
    if (draw_uncut) {  // the same tile without the cut (D183), into the uncut layer
      k.cut[0] = FLT_MAX;
      if (FAILED(ctx_->Map(sun_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
      std::memcpy(m.pData, &k, sizeof k);
      ctx_->Unmap(sun_cb_.Get(), 0);
      ID3D11RenderTargetView* no_rtv = nullptr;
      ctx_->OMSetRenderTargets(1, &no_rtv, sun_dsvu_.Get());
      gs_reset();
      ctx_->Draw(sun_world_verts_, 0);
      ctx_->OMSetRenderTargets(1, &no_rtv, sun_dsv_.Get());
      drawn += sun_world_verts_ / 3;
    }
  }
  shadow_dp_[2] = static_cast<float>(shadow_n_);
  if (bound) {
    ++epoch_;  // the device's draw state caches rebind
    ID3D11RenderTargetView* no_rtv = nullptr;
    ID3D11DepthStencilView* no_dsv = nullptr;
    ctx_->OMSetRenderTargets(1, &no_rtv, no_dsv);  // the layer can be read by the next draws
  }
  if (triangles) *triangles = drawn;
  const bool usable = shadow_n_ > 0 && off_z_srv_ && sun_srv_ && !lamp_layer_;
  shadow_ready_ = usable;
  shadow_uncut_ = usable && draw_uncut;
  ++sh_data_gen_;
  shadow_counters().maps += usable;
  gq_mark(true);  // gpu_cost: sun pass end
  return true;
}

LampShadowParams& Gpu::lamp_params() {
  static LampShadowParams p;
  return p;
}

namespace {
// A copy target with the layout of src (same format and size), shader view only.
bool copy_target(ID3D11Device* dev, ID3D11Texture2D* src, DXGI_FORMAT view, ComPtr<ID3D11Texture2D>& tex,
                 ComPtr<ID3D11ShaderResourceView>& srv) {
  D3D11_TEXTURE2D_DESC sd = {};
  src->GetDesc(&sd);
  if (tex) {
    D3D11_TEXTURE2D_DESC td = {};
    tex->GetDesc(&td);
    if (td.Width == sd.Width && td.Height == sd.Height && td.Format == sd.Format) return true;
  }
  tex.Reset();
  srv.Reset();
  sd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  sd.Usage = D3D11_USAGE_DEFAULT;
  sd.CPUAccessFlags = 0;
  sd.MiscFlags = 0;
  D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
  vd.Format = view;
  vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  vd.Texture2D.MipLevels = 1;
  if (FAILED(dev->CreateTexture2D(&sd, nullptr, &tex)) || FAILED(dev->CreateShaderResourceView(tex.Get(), &vd, &srv))) {
    tex.Reset();
    srv.Reset();
    return false;
  }
  return true;
}
}  // namespace

bool Gpu::lamp_world_layer(uint64_t* triangles) {
  lamp_layer_ = true;
  const bool drawn = draw_sun_layer(false, FLT_MAX, triangles);
  lamp_layer_ = false;
  shadow_ready_ = false;  // the sun pass that follows draws the sun map
  ++sh_data_gen_;
  return drawn && off_z_ && sun_z_;
}

namespace {
// Lamp tile constants of tile t (proj P, rect in logical pixels, sc texels per logical pixel): VIEW * PROJ, rect in
// texels, depth constants and the texel size per unit of view z (ndc x = vx P0 / (vz P11), rect w texels over 2).
void lamp_tile_k(const SunTile& t, float sc, float vp[16], float rect[4], float dp[4]) {
  const float* P = t.proj;
  mul4(t.view, t.proj, vp);
  for (int c = 0; c < 4; ++c) rect[c] = t.rect[c] * sc;
  dp[0] = P[10] / P[11];
  dp[1] = P[14] / P[11];
  dp[2] = 1.0f / P[11];
  dp[3] = 2.0f * P[11] / (std::fabs(P[0]) * (std::max)(t.rect[2] * sc, 1.0f));
}
bool tile_ok(const SunTile& t) { return t.camera && t.proj[11] != 0 && t.proj[0] != 0; }
}  // namespace

bool Gpu::keep_lamp_tiles(const LampTile* info, int n, uint64_t* triangles) {
  lamp_n_ = 0;
  ++lamp_gen_;
  if (triangles) *triangles = 0;
  if (!info || n <= 0 || off_on_ || !dev_) return false;
  // A tile whose lamp has a cube with all 6 faces drawn reads that cube's world layer (D506): no world layer of its own.
  auto cube_full = [&](int c) {
    if (c < 0 || c >= kLampCubes || !(lamp_k_.cpos[c][3] > 0) || !lamp_cw_srv_) return false;
    for (int f = 0; f < 6; ++f)
      if (!(lamp_k_.crect[6 * c + f][2] > 0)) return false;
    return true;
  };
  lamp_skip_ = 0;
  for (int i = 0; i < tiles_n_ && i < n && i < 32; ++i)
    if (cube_full(info[i].lamp)) lamp_skip_ |= 1u << i;
  const bool drawn = lamp_world_layer(triangles);
  lamp_skip_ = 0;
  if (!drawn) return false;
  if (!copy_target(dev_.Get(), off_z_.Get(), DXGI_FORMAT_R24_UNORM_X8_TYPELESS, lamp_c_, lamp_c_srv_) ||
      !copy_target(dev_.Get(), sun_z_.Get(), DXGI_FORMAT_R32_FLOAT, lamp_w_, lamp_w_srv_)) {
    CORE_LOG("render11: lamp shadow layers failed");
    return false;
  }
  ctx_->CopyResource(lamp_c_.Get(), off_z_.Get());
  ctx_->CopyResource(lamp_w_.Get(), sun_z_.Get());
  const float sc = static_cast<float>(off_size_) / (off_logical_ > 0 ? off_logical_ : 1);
  int m = 0;
  lamp_k_.in[1] = 0;
  for (int i = 0; i < tiles_n_ && i < n && m < kSunTiles; ++i) {
    const SunTile& t = tiles_[i];
    if (!tile_ok(t) || !t.vertices || !(info[i].radius > 0)) continue;
    lamp_tile_k(t, sc, lamp_k_.vp[m], lamp_k_.rect[m], lamp_k_.dp[m]);
    for (int c = 0; c < 3; ++c) {
      lamp_k_.pos[m][c] = info[i].pos[c];
      lamp_k_.col[m][c] = info[i].color[c];
    }
    lamp_k_.pos[m][3] = 1.0f / info[i].radius;
    if (info[i].roofed) lamp_k_.in[1] |= 1u << m;
    // A tile naming a cube that holds nothing would never be read (lamp_cut walks kept cubes): it joins the grouped
    // tiles under a value of its own.
    const int lamp = info[i].lamp >= 0 && !(lamp_k_.cpos[info[i].lamp][3] > 0) ? -1000 - info[i].lamp : info[i].lamp;
    lamp_k_.col[m][3] = static_cast<float>(lamp);
    ++m;
  }
  lamp_n_ = m;
  ++lamp_gen_;
  return m > 0;
}

bool Gpu::keep_lamp_cubes(int slice, const LampCube cubes[2], uint64_t* triangles) {
  if (triangles) *triangles = 0;
  if (slice < 0 || slice >= kLampSlices || !cubes || off_on_ || !dev_) return false;
  for (int k = 0; k < 2; ++k) lamp_k_.cpos[2 * slice + k][3] = 0;  // empty until kept
  ++lamp_gen_;
  if (!lamp_world_layer(triangles)) return false;
  auto make_array = [&](ID3D11Texture2D* src, DXGI_FORMAT view, ComPtr<ID3D11Texture2D>& tex,
                        ComPtr<ID3D11ShaderResourceView>& srv) {
    D3D11_TEXTURE2D_DESC sd = {};
    src->GetDesc(&sd);
    if (tex) {
      D3D11_TEXTURE2D_DESC td = {};
      tex->GetDesc(&td);
      if (td.Width == sd.Width && td.Format == sd.Format) return true;
    }
    tex.Reset(), srv.Reset();
    sd.ArraySize = kLampSlices;
    sd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    sd.Usage = D3D11_USAGE_DEFAULT;
    sd.CPUAccessFlags = sd.MiscFlags = 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
    vd.Format = view;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    vd.Texture2DArray.MipLevels = 1;
    vd.Texture2DArray.ArraySize = kLampSlices;
    if (FAILED(dev_->CreateTexture2D(&sd, nullptr, &tex)) || FAILED(dev_->CreateShaderResourceView(tex.Get(), &vd, &srv))) {
      tex.Reset(), srv.Reset();
      return false;
    }
    for (int c = 0; c < kLampCubes; ++c) lamp_k_.cpos[c][3] = 0;  // a new array holds no cube yet
    return true;
  };
  if (!make_array(off_z_.Get(), DXGI_FORMAT_R24_UNORM_X8_TYPELESS, lamp_cc_, lamp_cc_srv_) ||
      !make_array(sun_z_.Get(), DXGI_FORMAT_R32_FLOAT, lamp_cw_, lamp_cw_srv_)) {
    CORE_LOG("render11: lamp cube layers failed");
    return false;
  }
  const UINT sub = D3D11CalcSubresource(0, static_cast<UINT>(slice), 1);
  ctx_->CopySubresourceRegion(lamp_cc_.Get(), sub, 0, 0, 0, off_z_.Get(), 0, nullptr);
  ctx_->CopySubresourceRegion(lamp_cw_.Get(), sub, 0, 0, 0, sun_z_.Get(), 0, nullptr);
  const float sc = static_cast<float>(off_size_) / (off_logical_ > 0 ? off_logical_ : 1);
  int kept = 0;
  for (int k = 0; k < 2; ++k) {
    const int c = 2 * slice + k;
    if (!(cubes[k].radius > 0)) continue;
    // A face without a draw (no prop in it) has no camera: it casts nothing (rect width 0).
    int ok = 0;
    for (int f = 0; f < 6; ++f) {
      const int i = 6 * k + f;
      if (i < tiles_n_ && tile_ok(tiles_[i]) && tiles_[i].vertices) {
        lamp_tile_k(tiles_[i], sc, lamp_k_.cvp[6 * c + f], lamp_k_.crect[6 * c + f], lamp_k_.cdp[c]);
        ++ok;
      } else {
        std::memset(lamp_k_.cvp[6 * c + f], 0, sizeof lamp_k_.cvp[0]);
        std::memset(lamp_k_.crect[6 * c + f], 0, sizeof lamp_k_.crect[0]);
      }
    }
    if (!ok) continue;
    for (int i = 0; i < 3; ++i) {
      lamp_k_.cpos[c][i] = cubes[k].pos[i];
      lamp_k_.ccol[c][i] = cubes[k].color[i];
    }
    lamp_k_.cpos[c][3] = 1.0f / cubes[k].radius;
    lamp_k_.in[0] = (lamp_k_.in[0] & ~(1u << c)) | (cubes[k].roofed ? 1u << c : 0u);
    lamp_k_.ccol[c][3] = static_cast<float>(slice);
    ++kept;
  }
  ++lamp_gen_;
  return kept > 0;
}

void Gpu::drop_lamp_cubes() {
  for (int c = 0; c < kLampCubes; ++c) lamp_k_.cpos[c][3] = 0;
  ++lamp_gen_;
}

void Gpu::drop_lamp_cube(int cube) {
  if (cube < 0 || cube >= kLampCubes) return;
  lamp_k_.cpos[cube][3] = 0;
  ++lamp_gen_;
}

int Gpu::lamp_cubes() const {
  int n = 0;
  for (int c = 0; c < kLampCubes; ++c) n += lamp_k_.cpos[c][3] > 0;
  return n;
}

void Gpu::drop_lamp_tiles() {
  if (lamp_n_ == 0) return;
  lamp_n_ = 0;
  ++lamp_gen_;
}

void Gpu::lamp_bind(ID3D11ShaderResourceView* srv[4], ID3D11Buffer** cb) {
  srv[0] = srv[1] = srv[2] = srv[3] = nullptr;
  *cb = nullptr;
  if (!dev_) return;
  if (!lamp_cb_) {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = sizeof(LampConst);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &lamp_cb_))) return;
    lamp_cb_gen_ = 0;
  }
  if (lamp_cb_gen_ != lamp_gen_) {
    const LampShadowParams& lp = lamp_params();
    lamp_k_.sn[0] = static_cast<float>(lamp_c_srv_ && lamp_w_srv_ ? lamp_n_ : 0);
    lamp_k_.sn[1] = lp.bias, lamp_k_.sn[2] = lp.world_bias;
    lamp_k_.view[0] = shadow_params().view ? 1.0f : 0.0f;
    lamp_k_.view[1] = lp.plane ? 1.0f : 0.0f;
    lamp_k_.view[2] = lp.near_prop;
    lamp_k_.str[0] = lp.strength, lamp_k_.str[1] = lp.roof_gain, lamp_k_.str[2] = lp.roof_floor, lamp_k_.str[3] = lp.roof_least;
    lamp_k_.sn[3] = lamp_cc_srv_ && lamp_cw_srv_ ? static_cast<float>(kLampCubes) : 0.0f;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(lamp_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    std::memcpy(m.pData, &lamp_k_, sizeof lamp_k_);
    ctx_->Unmap(lamp_cb_.Get(), 0);
    lamp_cb_gen_ = lamp_gen_;
  }
  *cb = lamp_cb_.Get();
  srv[0] = lamp_c_srv_.Get();
  srv[1] = lamp_w_srv_.Get();
  srv[2] = lamp_cc_srv_.Get();
  srv[3] = lamp_cw_srv_.Get();
}

ShadowParams& Gpu::shadow_params() {
  static ShadowParams p;
  return p;
}

WorldSun& Gpu::world_sun() {
  static WorldSun s;
  return s;
}

ShadowStats& Gpu::shadow_counters() {
  static ShadowStats s = {};
  return s;
}

bool Gpu::shadow_map(ID3D11ShaderResourceView* srv[3], float vp[][16], float rect[][4], float dp[4], float* char_shift) {
  if (!shadow_ready_ || off_on_ || !off_z_srv_ || !sun_srv_ || shadow_n_ <= 0) return false;
  srv[0] = off_z_srv_.Get();
  srv[1] = sun_srv_.Get();
  srv[2] = shadow_uncut_ ? sun_srvu_.Get() : nullptr;
  std::memcpy(vp, shadow_vp_, sizeof(float) * 16 * shadow_n_);
  std::memcpy(rect, shadow_rect_, sizeof(float) * 4 * shadow_n_);
  std::memcpy(dp, shadow_dp_, sizeof shadow_dp_);
  *char_shift = 0.5f * static_cast<float>(off_size_) / static_cast<float>(off_logical_ > 0 ? off_logical_ : 1);
  return true;
}

bool Gpu::read_depth(ID3D11Texture2D* tex, bool d24, std::vector<float>* out) {
  if (!tex) return false;
  D3D11_TEXTURE2D_DESC td = {};
  tex->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> st;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return false;
  ctx_->CopyResource(st.Get(), tex);
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  out->resize(static_cast<size_t>(td.Width) * td.Height);
  for (UINT y = 0; y < td.Height; ++y) {
    const uint8_t* row = static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch;
    for (UINT x = 0; x < td.Width; ++x) {
      uint32_t u;
      std::memcpy(&u, row + x * 4, 4);
      float f;
      if (d24) {
        f = static_cast<float>(u & 0xffffffu) / 16777215.0f;
      } else {
        std::memcpy(&f, &u, 4);
      }
      (*out)[static_cast<size_t>(y) * td.Width + x] = f;
    }
  }
  ctx_->Unmap(st.Get(), 0);
  return true;
}

bool Gpu::read_sun_depths(std::vector<float>* chars, std::vector<float>* world, int* size) {
  if (off_on_ || !off_z_ || !sun_z_) return false;
  if (chars && !read_depth(off_z_.Get(), true, chars)) return false;
  if (world && !read_depth(sun_z_.Get(), false, world)) return false;
  if (size) *size = off_size_;
  return true;
}

// Static layer (F5.5, D203; ddraw11.h begin_static_layer). Five R32 typeless arrays of kStaticCascades slices
// (props, world, two combined = props + far characters, F5.6e, world behind the props, F5.6g): DSV D32_FLOAT per slice, shader view R32_FLOAT array.
void Gpu::note_static_draw(const D3DMATRIX& view, const D3DMATRIX& proj, DWORD fvf, const uint8_t* v, DWORD count,
                           UINT stride) {
  ++st_stats_.draws, st_stats_.vertices += count;
  if ((fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW || !v) {
    st_stats_.v_bad += count;
    return;
  }
  const float* r = st_cur_rect_;
  const core::reproject::Camera cam = core::reproject::make(&view._11, &proj._11, r[0], r[1], r[2], r[3]);
  const uint64_t di = st_stats_.draws - st_pass_draw0_ - 1;
  float min_y = 1e30f;
  for (DWORD i = 0; i < count; ++i) {
    float p[4];
    std::memcpy(p, v + static_cast<size_t>(i) * stride, sizeof p);
    if (!cam.ok || !(p[3] > 0)) {
      ++st_stats_.v_bad;
      continue;
    }
    double w[3];
    core::reproject::to_world(cam, p[0], p[1], p[3], w);
    float c[3];
    for (int k = 0; k < 3; ++k)
      c[k] = static_cast<float>(w[0] * st_cur_vp_[k] + w[1] * st_cur_vp_[4 + k] + w[2] * st_cur_vp_[8 + k] + st_cur_vp_[12 + k]);
    if (c[0] < -1 || c[0] > 1 || c[1] < -1 || c[1] > 1) ++st_stats_.v_out_xy;
    else if (c[2] < 0 || c[2] > 1) ++st_stats_.v_out_z;
    else ++st_stats_.v_inside;
    for (int k = 0; k < 3; ++k) st_stats_.sample_world[k] = static_cast<float>(w[k]), st_stats_.sample_clip[k] = c[k];
    min_y = (std::min)(min_y, static_cast<float>(w[1]));
    double sx, sy, sz, rhw;
    if (core::reproject::to_screen(cam, w, &sx, &sy, &sz, &rhw))
      st_stats_.z_err = (std::max)(st_stats_.z_err, static_cast<float>(std::fabs(sz - p[2])));
  }
  if (di < 8) st_stats_.draw_min_y[di] = min_y, st_stats_.draw_verts[di] = count;
}

bool Gpu::make_static() {
  if (st_tex_[kStaticLayers - 1]) return true;
  for (int l = 0; l < kStaticLayers; ++l) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = td.Height = kStaticSize;
    td.MipLevels = 1;
    td.ArraySize = kStaticCascades;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &st_tex_[l]);
    for (int c = 0; c < kStaticCascades && SUCCEEDED(hr); ++c) {
      D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
      dd.Format = DXGI_FORMAT_D32_FLOAT;
      dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
      dd.Texture2DArray.FirstArraySlice = static_cast<UINT>(c);
      dd.Texture2DArray.ArraySize = 1;
      hr = dev_->CreateDepthStencilView(st_tex_[l].Get(), &dd, &st_dsv_[l][c]);
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = DXGI_FORMAT_R32_FLOAT;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    sd.Texture2DArray.MipLevels = 1;
    sd.Texture2DArray.ArraySize = kStaticCascades;
    if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(st_tex_[l].Get(), &sd, &st_srv_[l]);
    if (FAILED(hr)) {
      CORE_LOG("render11: static layer %d (%dx%d x %d) failed %08lx", l, kStaticSize, kStaticSize, kStaticCascades,
               static_cast<unsigned long>(hr));
      for (int k = 0; k < kStaticLayers; ++k) {
        st_tex_[k].Reset();
        st_srv_[k].Reset();
        for (int c = 0; c < kStaticCascades; ++c) st_dsv_[k][c].Reset();
      }
      return false;
    }
  }
  CORE_LOG("render11: static layer made (%dx%d, %d cascades)", kStaticSize, kStaticSize, kStaticCascades);
  return true;
}

// Redraw cross-fade (F5.5e, D294-D295): before a usable cascade 1 or 2 is redrawn, its front combined layer and its
// world layer are copied into the one old slot with its vp; receivers read both for 2 s (static_map ofd). A redraw
// while a fade runs replaces the copy: the running fade ends at once (fades_cut).
namespace {
std::atomic<bool> g_static_fade{true};
double fade_now_ms() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

void set_static_fade(bool on) { g_static_fade = on; }


bool Gpu::make_static_old() {
  if (st_old_tex_[2]) return true;
  for (int l = 0; l < 3; ++l) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = td.Height = kStaticSize;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &st_old_tex_[l]);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = DXGI_FORMAT_R32_FLOAT;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(st_old_tex_[l].Get(), &sd, &st_old_srv_[l]);
    if (FAILED(hr)) {
      CORE_LOG("render11: static fade copy %d failed %08lx", l, static_cast<unsigned long>(hr));
      for (int k = 0; k < 3; ++k) st_old_tex_[k].Reset(), st_old_srv_[k].Reset();
      return false;
    }
  }
  CORE_LOG("render11: static fade copy made (%dx%d, 3 layers)", kStaticSize, kStaticSize);
  return true;
}

void Gpu::begin_static_fade(int cascade) {
  const bool usable = st_valid_[cascade] && st_world_gen_[cascade] == g_world_gen;
  if (!g_static_fade.load() || !core::sun_rule::static_fades(cascade) || !usable || !make_static_old()) {
    if (st_old_c_ == cascade) st_old_c_ = -1;  // the copy would no longer match this cascade's square
    return;
  }
  const bool cut = st_old_c_ >= 0 && static_fade_weight() > 0;
  const UINT sub = D3D11CalcSubresource(0, static_cast<UINT>(cascade), 1);
  ctx_->CopySubresourceRegion(st_old_tex_[0].Get(), 0, 0, 0, 0, st_tex_[st_front_].Get(), sub, nullptr);
  ctx_->CopySubresourceRegion(st_old_tex_[1].Get(), 0, 0, 0, 0, st_tex_[1].Get(), sub, nullptr);
  ctx_->CopySubresourceRegion(st_old_tex_[2].Get(), 0, 0, 0, 0, st_tex_[4].Get(), sub, nullptr);
  std::memcpy(st_old_vp_, st_vp_[cascade], sizeof st_old_vp_);
  st_old_range_ = st_range_[cascade];
  st_old_c_ = cascade;
  st_old_t0_ = fade_now_ms();
  st_old_gen_ = g_world_gen;
  st_old_logq_ = -1;
  ++st_stats_.fades;
  st_stats_.fades_cut += cut;
}

float Gpu::static_fade_weight() const {
  if (st_old_c_ < 0 || st_old_gen_ != g_world_gen) return 0.0f;
  return core::sun_rule::static_old_weight(fade_now_ms() - st_old_t0_);
}

bool Gpu::begin_static(int cascade, const float vp[16], float depth_range, int logical, const float rect[4]) {
  if (off_on_ || !dev_ || cascade < 0 || cascade >= kStaticCascades || !vp || !rect || logical <= 0 ||
      !(depth_range > 0) || !make_static())
    return false;
  drop_shadow_srvs();
  begin_static_fade(cascade);  // before the layer is cleared (and before it is marked unusable)
  st_valid_[cascade] = false;
  ++sh_data_gen_;
  ctx_->ClearDepthStencilView(st_dsv_[0][cascade].Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
  std::memcpy(st_cur_vp_, vp, sizeof st_cur_vp_);
  std::memcpy(st_cur_rect_, rect, sizeof st_cur_rect_);
  std::memcpy(st_vp_[cascade], vp, sizeof st_vp_[cascade]);
  st_range_[cascade] = depth_range;
  st_pass_draw0_ = st_stats_.draws;
  st_stats_.z_err = 0;
  static_c_ = cascade;
  off_on_ = true;
  (void)logical;  // the client's camera rect is in its own square; only the rect is used (vertex rebuild)
  ++st_stats_.passes;
  ++epoch_;  // draw state caches rebind (target, viewport, vertex constants)
  return true;
}

bool Gpu::end_static() {
  if (!off_on_ || static_c_ < 0) return false;
  const int c = static_c_;
  static_c_ = -1;
  off_on_ = false;
  ++epoch_;
  // World layer of the cascade: every world triangle, roofs included (no cut), with the cascade's matrix.
  drop_shadow_srvs();
  ctx_->ClearDepthStencilView(st_dsv_[1][c].Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
  ctx_->ClearDepthStencilView(st_dsv_[4][c].Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
  if (make_sun_pipeline() && sun_world_buffer()) {
    SunConst k = {};
    std::memcpy(k.vp, st_vp_[c], sizeof k.vp);
    k.cut[0] = FLT_MAX;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(sun_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    std::memcpy(m.pData, &k, sizeof k);
    ctx_->Unmap(sun_cb_.Get(), 0);
    ID3D11RenderTargetView* no_rtv = nullptr;
    ctx_->OMSetRenderTargets(1, &no_rtv, st_dsv_[1][c].Get());
    ctx_->RSSetState(sun_raster_.Get());
    ctx_->OMSetDepthStencilState(sun_depth_.Get(), 0);
    ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ctx_->IASetInputLayout(sun_layout_.Get());
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT stride = 12, offset = 0;
    ID3D11Buffer* vb = sun_vb_.Get();
    ctx_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ia_forget();
    ctx_->VSSetShader(sun_vs_.Get(), nullptr, 0);
    ID3D11Buffer* cb = sun_cb_.Get();
    ctx_->VSSetConstantBuffers(0, 1, &cb);
    ctx_->PSSetShader(sun_ps_.Get(), nullptr, 0);
    ctx_->PSSetConstantBuffers(0, 1, &cb);
    const D3D11_VIEWPORT v = {0.0f, 0.0f, static_cast<float>(kStaticSize), static_cast<float>(kStaticSize), 0.0f, 1.0f};
    ctx_->RSSetViewports(1, &v);
    gs_reset();
    ctx_->Draw(sun_world_verts_, 0);
    // The same triangles again without those in front of the cascade's props (layer 4, D346). 1 world unit past the
    // prop: a prop's base lies on its floor, which must stay.
    k.cut[1] = -1.0f / st_range_[c];
    k.cut[2] = static_cast<float>(c);
    if (FAILED(ctx_->Map(sun_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    std::memcpy(m.pData, &k, sizeof k);
    ctx_->Unmap(sun_cb_.Get(), 0);
    ctx_->OMSetRenderTargets(1, &no_rtv, st_dsv_[4][c].Get());
    ctx_->PSSetShader(sun_ps_behind_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* ps_srv = st_srv_[0].Get();
    ctx_->PSSetShaderResources(0, 1, &ps_srv);
    ctx_->Draw(sun_world_verts_, 0);
    ps_srv = nullptr;
    ctx_->PSSetShaderResources(0, 1, &ps_srv);  // the props layer is a depth target again in the next pass
  }
  ID3D11DepthStencilView* no_dsv = nullptr;
  ID3D11RenderTargetView* no_rtv = nullptr;
  ctx_->OMSetRenderTargets(1, &no_rtv, no_dsv);  // readable by the next draws
  copy_props_to_combined(c, 2);  // far characters come back with the next far pass
  copy_props_to_combined(c, 3);
  st_world_gen_[c] = g_world_gen;
  st_valid_[c] = true;
  ++sh_data_gen_;
  return true;
}

void Gpu::copy_props_to_combined(int cascade, int layer) {
  const UINT sub = D3D11CalcSubresource(0, static_cast<UINT>(cascade), 1);
  ctx_->CopySubresourceRegion(st_tex_[layer].Get(), sub, 0, 0, 0, st_tex_[0].Get(), sub, nullptr);
}

void Gpu::swap_far() {
  st_front_ = st_front_ == 2 ? 3 : 2;
  ++sh_data_gen_;
}

bool Gpu::begin_far(int cascade, const float rect[4], int mode) {
  if (off_on_ || !dev_ || cascade < 0 || cascade >= kStaticCascades || !rect || !st_valid_[cascade] ||
      st_world_gen_[cascade] != g_world_gen || !st_tex_[2] || !st_tex_[3])
    return false;
  ++sh_data_gen_;
  drop_shadow_srvs();
  st_far_target_ = mode == kFarFront ? st_front_ : (st_front_ == 2 ? 3 : 2);
  if (mode != kFarBackMore) copy_props_to_combined(cascade, st_far_target_);
  std::memcpy(st_cur_vp_, st_vp_[cascade], sizeof st_cur_vp_);
  std::memcpy(st_cur_rect_, rect, sizeof st_cur_rect_);
  st_pass_draw0_ = st_stats_.draws;
  st_stats_.z_err = 0;
  static_c_ = cascade;
  st_far_ = true;
  off_on_ = true;
  ++st_stats_.passes;
  ++epoch_;
  return true;
}

bool Gpu::end_far() {
  if (!off_on_ || static_c_ < 0 || !st_far_) return false;
  static_c_ = -1;
  st_far_ = false;
  off_on_ = false;
  ++epoch_;
  ID3D11DepthStencilView* no_dsv = nullptr;
  ID3D11RenderTargetView* no_rtv = nullptr;
  ctx_->OMSetRenderTargets(1, &no_rtv, no_dsv);
  ++sh_data_gen_;
  return true;
}

void Gpu::drop_static() {
  for (bool& v : st_valid_) v = false;
  st_old_c_ = -1;
  ++sh_data_gen_;
}

bool Gpu::static_map(ID3D11ShaderResourceView* srv[6], float vp[][16], float dp[4], float ovp[16], float ofd[4]) {
  if (off_on_ || !st_srv_[st_front_] || !st_srv_[1]) return false;
  int n = 0;
  while (n < kStaticCascades && st_valid_[n] && st_world_gen_[n] == g_world_gen) ++n;
  if (!n) return false;
  srv[0] = st_srv_[st_front_].Get();  // combined: props + far characters (F5.6e)
  srv[1] = st_srv_[1].Get();
  srv[4] = st_srv_[4].Get();  // world behind the props (F5.6g)
  const float w = static_fade_weight();
  if (st_old_c_ >= 0) {  // meter: the weight as the receivers get it, at each quarter (F5.5e)
    const int q = static_cast<int>(w * 4.0f);
    if (q != st_old_logq_)
      CORE_LOG("static_layer: fade cascade %d weight %.2f at %.0f ms (usable %d)", st_old_c_, w,
               fade_now_ms() - st_old_t0_, n);
    st_old_logq_ = q;
  }
  if (w <= 0) st_old_c_ = -1;
  const bool fading = st_old_c_ >= 0 && st_old_c_ < n && st_old_srv_[0] && st_old_srv_[1] && st_old_srv_[2];
  srv[2] = fading ? st_old_srv_[0].Get() : nullptr;
  srv[3] = fading ? st_old_srv_[1].Get() : nullptr;
  srv[5] = fading ? st_old_srv_[2].Get() : nullptr;
  std::memcpy(ovp, st_old_vp_, sizeof(float) * 16);
  ofd[0] = fading ? static_cast<float>(st_old_c_) : -1.0f;
  ofd[1] = fading ? w : 0.0f;
  ofd[2] = st_old_range_;
  ofd[3] = 0.0f;
  std::memcpy(vp, st_vp_, sizeof(float) * 16 * n);
  dp[0] = static_cast<float>(n);
  dp[1] = st_range_[0];
  dp[2] = n > 1 ? st_range_[1] : 0.0f;
  dp[3] = n > 2 ? st_range_[2] : 0.0f;
  return true;
}

StaticStats Gpu::static_stats() const {
  StaticStats s = st_stats_;
  for (int c = 0; c < kStaticCascades; ++c) s.valid[c] = st_valid_[c] && st_world_gen_[c] == g_world_gen;
  return s;
}

bool Gpu::read_static_depths(int cascade, std::vector<float>* props, std::vector<float>* world,
                             std::vector<float>* props_only) {
  if (off_on_ || cascade < 0 || cascade >= kStaticCascades || !st_tex_[st_front_] || !st_tex_[1]) return false;
  for (int l = 0; l < 3; ++l) {
    std::vector<float>* out = l == 0 ? props_only : (l == 1 ? world : props);
    if (!out) continue;
    const int layer = l == 2 ? st_front_ : l;
    D3D11_TEXTURE2D_DESC td = {};
    st_tex_[layer]->GetDesc(&td);
    td.ArraySize = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return false;
    ctx_->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, st_tex_[layer].Get(), D3D11CalcSubresource(0, cascade, 1), nullptr);
    if (!read_depth(st.Get(), false, out)) return false;
  }
  return true;
}

}  // namespace ddraw11
