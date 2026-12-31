// GPU tiles (F5.6j2b2, D510-D513, docs/research/point_lights.md "GPU tiles"): a skinned model drawn by our own
// pipeline into a sun/lamp tile of the running offscreen pass, depth only, from one world pose per frame. The engine's
// tile draws are depth only too (no alpha test, no blend, D3D cull none), so no texture is needed.
#include <cstring>
#include <unordered_map>

#include "core/log.h"
#include "ddraw11/gpu.h"

namespace ddraw11 {
namespace {

// Node palette (column vectors, row-major as the engine's: world = node x v) and the tile's VIEW * PROJ (row vectors).
const char kSkinTileHlsl[] = R"(
cbuffer C : register(b0) { row_major float4x4 vp; row_major float4x4 nodes[128]; };
struct I { float4 v : POSITION; uint n : BLENDINDICES; };
float4 vs(I i) : SV_Position { return mul(mul(nodes[i.n], i.v), vp); }
)";

struct SkinVertex {
  float v[4];
  uint32_t node;
};

void mul4(const float* a, const float* b, float* out) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      float s = 0;
      for (int k = 0; k < 4; ++k) s += a[r * 4 + k] * b[k * 4 + c];
      out[r * 4 + c] = s;
    }
}

template <class T>
T rd(const void* p, size_t off) {
  T v;
  std::memcpy(&v, static_cast<const uint8_t*>(p) + off, sizeof v);
  return v;
}

}  // namespace

void list_skin_shaders(std::vector<ShaderReq>* out) { out->push_back({kSkinTileHlsl, "vs", "vs_4_0", {}}); }

bool Gpu::make_skin_pipeline() {
  if (skin_vs_) return true;
  if (skin_failed_) return false;
  skin_failed_ = true;  // until every part is made
  ComPtr<ID3DBlob> vs = compile(kSkinTileHlsl, "vs", "vs_4_0", nullptr);
  if (!vs || FAILED(dev_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &skin_vs_))) return false;
  const D3D11_INPUT_ELEMENT_DESC el[2] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"BLENDINDICES", 0, DXGI_FORMAT_R32_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0}};
  if (FAILED(dev_->CreateInputLayout(el, 2, vs->GetBufferPointer(), vs->GetBufferSize(), &skin_layout_))) return false;
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = sizeof(skin_k_);
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(dev_->CreateBuffer(&bd, nullptr, &skin_cb_))) return false;
  for (int c = 0; c < 3; ++c) {
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = c == 0 ? D3D11_CULL_NONE : c == 1 ? D3D11_CULL_BACK : D3D11_CULL_FRONT;
    rd.DepthClipEnable = TRUE;
    if (FAILED(dev_->CreateRasterizerState(&rd, &skin_raster_[c]))) return false;
  }
  D3D11_DEPTH_STENCIL_DESC dd = {};
  dd.DepthEnable = TRUE;
  dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;  // the engine's tile draws (Z func less-equal)
  if (FAILED(dev_->CreateDepthStencilState(&dd, &skin_depth_))) return false;
  skin_failed_ = false;
  return true;
}

// The buffers of one piece, made at its first use: one vertex per source vertex (its single weight: vector and node),
// the piece's triangle list as 16-bit indices. A piece with a vertex of more or fewer than one weight, a node past the
// palette or an index past its vertices is marked unusable (the engine draws that object).
const Gpu::SkinGeom* Gpu::skin_geom(const SkinPiece& p) {
  const SkinKey key{p.piece, p.src, p.tris, p.verts, p.ntris};
  auto it = skin_geoms_.find(key);
  if (it != skin_geoms_.end()) return &it->second;
  SkinGeom& g = skin_geoms_[key];
  ++skin_stats_.pieces_made;
  if (!p.src || !p.tris || !p.verts || !p.ntris || p.verts > 65535) return &g;
  std::vector<SkinVertex> vs(p.verts);
  for (uint32_t i = 0; i < p.verts; ++i) {
    const uint8_t* v = p.src + size_t(i) * 0x20;
    const uint8_t* w = rd<const uint8_t*>(v, 0);
    if (rd<uint16_t>(v, 4) != 1 || !w) {
      ++skin_stats_.pieces_bad;
      return &g;
    }
    std::memcpy(vs[i].v, w, 16);
    vs[i].node = rd<uint32_t>(w, 16);
    if (vs[i].node >= static_cast<uint32_t>(kSkinNodes)) {
      ++skin_stats_.pieces_bad;
      return &g;
    }
    g.max_node = (std::max)(g.max_node, vs[i].node);
  }
  std::vector<uint16_t> ix(size_t(p.ntris) * 3);
  for (uint32_t t = 0; t < p.ntris; ++t)
    for (int k = 0; k < 3; ++k) {
      const uint16_t x = rd<uint16_t>(p.tris, size_t(t) * 0x20 + size_t(k) * 2);
      if (x >= p.verts) {
        ++skin_stats_.pieces_bad;
        return &g;
      }
      ix[size_t(t) * 3 + k] = x;
    }
  D3D11_BUFFER_DESC bd = {};
  bd.Usage = D3D11_USAGE_IMMUTABLE;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  bd.ByteWidth = static_cast<UINT>(vs.size() * sizeof(SkinVertex));
  D3D11_SUBRESOURCE_DATA sd = {vs.data(), 0, 0};
  if (FAILED(dev_->CreateBuffer(&bd, &sd, &g.vb))) return &g;
  bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
  bd.ByteWidth = static_cast<UINT>(ix.size() * sizeof(uint16_t));
  sd.pSysMem = ix.data();
  if (FAILED(dev_->CreateBuffer(&bd, &sd, &g.ib))) {
    g.vb.Reset();
    return &g;
  }
  g.indices = static_cast<UINT>(ix.size());
  g.pts.resize(vs.size() * 4);
  g.pt_nodes.resize(vs.size());
  for (size_t i = 0; i < vs.size(); ++i) std::memcpy(&g.pts[i * 4], vs[i].v, 16), g.pt_nodes[i] = vs[i].node;
  g.ok = true;
  skin_stats_.bytes += bd.ByteWidth + vs.size() * sizeof(SkinVertex);
  return &g;
}

void Gpu::drop_skin_geometry() {
  skin_geoms_.clear();
  mskin_geoms_.clear();
  ++skin_stats_.drops;
}

bool Gpu::skin_tile(int tile, const float view[16], const float proj[16], const float* nodes, uint32_t node_count,
                    const SkinPiece* pieces, int n, float shift, int cull, bool top) {
  if (!off_on_ || mir_on_ || static_c_ >= 0 || tile < 0 || tile >= kSunTiles || tile_cur_ != tile || !nodes ||
      node_count == 0 || node_count > static_cast<uint32_t>(kSkinNodes) || n <= 0 || !off_dsv_ || !make_skin_pipeline())
    return false;
  const SkinGeom* geom[64];
  if (n > 64) return false;
  uint64_t verts = 0;
  for (int i = 0; i < n; ++i) {
    geom[i] = skin_geom(pieces[i]);
    if (!geom[i]->ok || geom[i]->max_node >= node_count) {
      ++skin_stats_.refused;
      return false;
    }
    verts += pieces[i].verts;
  }
  SunTile& t = tiles_[tile];
  mul4(view, proj, skin_k_);
  std::memcpy(skin_k_ + 16, nodes, size_t(node_count) * 64);
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(skin_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memcpy(m.pData, skin_k_, 64 + size_t(node_count) * 64);
  ctx_->Unmap(skin_cb_.Get(), 0);
  ID3D11RenderTargetView* no_rtv = nullptr;
  ctx_->OMSetRenderTargets(1, &no_rtv, off_dsv_.Get());
  ctx_->RSSetState(skin_raster_[cull >= 0 && cull <= 2 ? cull : 0].Get());
  ctx_->OMSetDepthStencilState(skin_depth_.Get(), 0);
  ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  ctx_->IASetInputLayout(skin_layout_.Get());
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ia_forget();
  gs_reset();
  ctx_->VSSetShader(skin_vs_.Get(), nullptr, 0);
  ID3D11Buffer* cb = skin_cb_.Get();
  ctx_->VSSetConstantBuffers(0, 1, &cb);
  ctx_->PSSetShader(nullptr, nullptr, 0);
  // The tile's rect on the offscreen square; shift (logical pixels, right/down) = the D3D7 half-pixel rule the
  // client's own pre-transformed draws get, so a tile matches the engine's.
  const float sc = static_cast<float>(off_size_) / static_cast<float>(off_logical_ > 0 ? off_logical_ : 1);
  const D3D11_VIEWPORT v = {(t.rect[0] + shift) * sc, (t.rect[1] + shift) * sc, t.rect[2] * sc, t.rect[3] * sc, 0.0f, 1.0f};
  ctx_->RSSetViewports(1, &v);
  const UINT stride = sizeof(SkinVertex), offset = 0;
  UINT tris = 0;
  for (int i = 0; i < n; ++i) {
    ID3D11Buffer* vb = geom[i]->vb.Get();
    ctx_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx_->IASetIndexBuffer(geom[i]->ib.Get(), DXGI_FORMAT_R16_UINT, 0);
    ctx_->DrawIndexed(geom[i]->indices, 0, 0);
    tris += geom[i]->indices / 3;
  }
  ++epoch_;  // the device's draw state caches rebind
  // The tile as the client's draws would leave it (note_sun_draw): camera, vertex count, highest world y when asked.
  t.camera = true;
  std::memcpy(t.view, view, sizeof t.view);
  std::memcpy(t.proj, proj, sizeof t.proj);
  t.vertices += verts;
  if (top)
    for (int i = 0; i < n; ++i)
      for (size_t k = 0; k < geom[i]->pt_nodes.size(); ++k) {
        const float* r = nodes + size_t(geom[i]->pt_nodes[k]) * 16 + 4;  // the node's y row
        const float* pt = &geom[i]->pts[k * 4];
        t.top_y = (std::max)(t.top_y, r[0] * pt[0] + r[1] * pt[1] + r[2] * pt[2] + r[3] * pt[3]);
      }
  sun_pass_.camera = true;
  std::memcpy(sun_pass_.view, view, sizeof sun_pass_.view);
  std::memcpy(sun_pass_.proj, proj, sizeof sun_pass_.proj);
  std::memcpy(sun_pass_.vp, t.rect, sizeof sun_pass_.vp);
  ++skin_stats_.tiles;
  skin_stats_.draws += static_cast<uint64_t>(n);
  skin_stats_.tris += tris;
  return true;
}

// Mirror props (F5.7h2b2a, D538): one vertex per triangle corner (u/v are per corner, tri +8): the single weight's
// vector and node of the corner's source vertex, the corner's u/v, the source vertex index (its colors).
namespace {
struct MirrorSkinVertex {
  float v[4];
  uint32_t node;
  float uv[2];
  uint32_t src;
  float mpos[3], mnrm[3];  // source vertex +8, +0x14 (model space: the lamp side vertex)
};
static_assert(sizeof(MirrorSkinVertex) == 56, "layout of the SKIN program");
}  // namespace

const Gpu::MirrorSkinGeom* Gpu::mskin_geom(const SkinPiece& p) {
  const SkinKey key{p.piece, p.src, p.tris, p.verts, p.ntris};
  auto it = mskin_geoms_.find(key);
  if (it != mskin_geoms_.end()) return &it->second;
  MirrorSkinGeom& g = mskin_geoms_[key];
  ++mskin_stats_.pieces_made;
  if (!p.src || !p.tris || !p.verts || !p.ntris || p.verts > 65535 || p.ntris > 65535) return &g;
  std::vector<MirrorSkinVertex> vs(size_t(p.ntris) * 3);
  for (uint32_t t = 0; t < p.ntris; ++t)
    for (int k = 0; k < 3; ++k) {
      const uint8_t* tri = p.tris + size_t(t) * 0x20;
      const uint16_t x = rd<uint16_t>(tri, size_t(k) * 2);
      if (x >= p.verts) {
        ++mskin_stats_.pieces_bad;
        return &g;
      }
      const uint8_t* v = p.src + size_t(x) * 0x20;
      const uint8_t* w = rd<const uint8_t*>(v, 0);
      if (rd<uint16_t>(v, 4) != 1 || !w) {
        ++mskin_stats_.pieces_bad;
        return &g;
      }
      MirrorSkinVertex& o = vs[size_t(t) * 3 + k];
      std::memcpy(o.v, w, 16);
      o.node = rd<uint32_t>(w, 16);
      if (o.node >= static_cast<uint32_t>(kSkinNodes)) {
        ++mskin_stats_.pieces_bad;
        return &g;
      }
      std::memcpy(o.uv, tri + 8 + size_t(k) * 8, 8);
      o.src = x;
      std::memcpy(o.mpos, v + 8, 12);
      std::memcpy(o.mnrm, v + 0x14, 12);
      g.max_node = (std::max)(g.max_node, o.node);
    }
  D3D11_BUFFER_DESC bd = {};
  bd.Usage = D3D11_USAGE_IMMUTABLE;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  bd.ByteWidth = static_cast<UINT>(vs.size() * sizeof(MirrorSkinVertex));
  D3D11_SUBRESOURCE_DATA sd = {vs.data(), 0, 0};
  if (FAILED(dev_->CreateBuffer(&bd, &sd, &g.vb))) return &g;
  g.corners = static_cast<UINT>(vs.size());
  g.verts = p.verts;
  g.ok = true;
  return &g;
}

bool Gpu::skin_mirror(const SkinDraw& d, ID3D11VertexShader* vs, ID3D11InputLayout* layout) {
  if (!mir_on_ || !vs || !layout || d.node_count == 0 || d.node_count > static_cast<uint32_t>(kSkinNodes)) {
    ++mskin_stats_.refused;
    return false;
  }
  const MirrorSkinGeom* g = mskin_geom(*d.piece);
  if (!g->ok || g->max_node >= d.node_count) {
    ++mskin_stats_.refused;
    return false;
  }
  if (!mskin_cb_) {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = kSkinNodes * 64 + 32;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &mskin_cb_))) return false;
  }
  if (mskin_cols_cap_ < g->verts) {
    mskin_cols_.Reset(), mskin_cols_srv_.Reset();
    const UINT cap = (std::max)(4096u, g->verts);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = cap * 8;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format = DXGI_FORMAT_R32G32_UINT;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sv.Buffer.NumElements = cap;
    if (FAILED(dev_->CreateBuffer(&bd, nullptr, &mskin_cols_)) ||
        FAILED(dev_->CreateShaderResourceView(mskin_cols_.Get(), &sv, &mskin_cols_srv_))) {
      mskin_cols_.Reset(), mskin_cols_srv_.Reset();
      mskin_cols_cap_ = 0;
      return false;
    }
    mskin_cols_cap_ = cap;
  }
  flush_batch();
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(mskin_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  auto* k = static_cast<uint8_t*>(m.pData);
  std::memset(k, 0, kSkinNodes * 64 + 32);
  std::memcpy(k, d.nodes, size_t(d.node_count) * 64);
  std::memcpy(k + kSkinNodes * 64, d.uv_add, 8);
  const uint32_t sa = d.spec_alpha & 0xff000000u;
  std::memcpy(k + kSkinNodes * 64 + 16, &sa, 4);
  const float ls = d.lamp_set >= 0 ? static_cast<float>(d.lamp_set) : -1.0f;
  std::memcpy(k + kSkinNodes * 64 + 20, &ls, 4);
  ctx_->Unmap(mskin_cb_.Get(), 0);
  if (FAILED(ctx_->Map(mskin_cols_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memcpy(m.pData, d.colors, size_t(g->verts) * 8);
  ctx_->Unmap(mskin_cols_.Get(), 0);
  ctx_->IASetInputLayout(layout);
  ctx_->VSSetShader(vs, nullptr, 0);
  ID3D11Buffer* cb = mskin_cb_.Get();
  ctx_->VSSetConstantBuffers(1, 1, &cb);
  ID3D11ShaderResourceView* srv = mskin_cols_srv_.Get();
  ctx_->VSSetShaderResources(0, 1, &srv);
  const UINT stride = sizeof(MirrorSkinVertex), offset = 0;
  ID3D11Buffer* vb = g->vb.Get();
  ctx_->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx_->Draw(g->corners, 0);
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->VSSetShaderResources(0, 1, &none);
  ia_forget();
  ++epoch_;  // the device's draw state caches rebind
  ++mskin_stats_.draws;
  mskin_stats_.tris += g->corners / 3;
  return true;
}

}  // namespace ddraw11
