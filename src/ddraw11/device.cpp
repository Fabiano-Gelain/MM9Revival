// IDirect3DDevice7 on Direct3D 11. The fixed-function pipeline is one vertex shader per FVF and one pixel
// shader that reads the texture stage setup from a constant buffer (stages 0-1: color/alpha ops, arguments,
// texture coordinate index), plus alpha test, specular add and fog (vertex fog from the specular alpha,
// linear table fog from the vertex depth w). D3D7 pixel centers sit on integer coordinates: positions are
// moved half a pixel so a pre-transformed quad maps texels to pixels as on D3D7.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/byte_marks.h"
#include "core/fast_clock.h"
#include "core/lamp_light.h"
#include "core/log.h"
#include "core/poly_fan.h"
#include "core/reproject.h"
#include "core/smooth_normals.h"
#include "core/sun_rule.h"
#include "core/water_reflect.h"
#include "core/water_wave.h"
#include "core/water_rain.h"
#include "ddraw11/device_hlsl.h"
#include "ddraw11/filter2d_hlsl.h"
#include "ddraw11/gpu.h"
#include "ddraw11/objects.h"

namespace ddraw11 {
namespace {

// Position offset of the A/B wrapper mode (Options::wrapper_offset): half a pixel less than D3D7's 0.5, plus one
// 1/256 rasterizer snap step.
constexpr float kWrapperOffset = 1.0f / 256.0f;
// Logical pixels the client's screen clip leaves before the right and bottom border (F3.5b, rendering.md).
constexpr float kClientClip = 0.1f;
bool g_2d = false;  // set_2d(): the client's screen-space 2D span (render thread)
bool g_wn_gpu = true;  // set_world_normal_gpu(): world-sun smooth normals in a geometry shader (F5.5d)
bool g_poly_cache = true;  // set_poly_cache(): world-normal triangle -> polygon answers kept across frames (F5.5d)
PolyColors g_poly;      // poly_colors (F5.6g, D349)
FanStats g_fan_stats = {};
FogSource g_fog;  // set_fog_source (F5.6g, D348)
FogStats g_fog_stats = {};
// fog_check meter: world, multiply pass, water, other draws with vertex fog.
struct FogCheck {
  uint64_t draws = 0, in = 0, match = 0, edge = 0;
  double in_err = 0, edge_err = 0;
  int in_max = 0, edge_max = 0;
};
FogCheck g_fogc[4];
uint32_t g_fogc_every = 0, g_fogc_frame = 0;
bool fog_radial() { return g_fog.fn && *g_fog.fn == g_fog.radial && *g_fog.end > *g_fog.start; }
bool g_receiver_span = false;  // set_receiver_span(): opaque Z-written draws are shadow receivers (render thread)
int g_share_log = 0;
// Map lamps per pixel (F5.6d2): side vertices by draw-vertex address and this frame's light sets (client side,
// render thread); the device copies a draw holding side vertices into the kFvfLamp layout.
bool g_lamps = false;
core::lamp_light::PagedStore* g_lamp_store = nullptr;  // never freed (exit-time paths)
std::vector<core::lamp_light::Set> g_lamp_sets;
uint32_t g_lamp_frame = 0;
constexpr uint32_t kLampSetsMax = 4096;
LampStats g_lamp_stats = {};
// Party light (F5.6d3): set from the client thread, copied under the lock; draws read the copy kept per serial.
SRWLOCK g_party_lock = SRWLOCK_INIT;
PartyLight g_party = {};
volatile LONG g_party_serial = 0;
PartyStats g_party_stats = {};
// Shaded draw-vertex bytes of this frame (add_share_bytes).
core::ByteMarks g_share_bytes;
bool indices_below(const WORD* idx, DWORD n, DWORD count) {
  for (DWORD i = 0; i < n; ++i)
    if (idx[i] >= count) return false;
  return true;
}
bool share_bytes_hit(const uint8_t* v, size_t bytes) { return g_share_bytes.any(v, bytes); }           // set_share_log(): sample lines of draws with a specular RGB (F5.3c2)
bool g_spec_probe = false;     // set_spec_probe(): count marker specular colors (F5.3c1)
bool g_bind_cache = true;
bool g_edge_fill = true;  // set_edge_fill()
bool g_baked_floor = true;  // set_baked_floor (F5.5f, D300)
bool g_track_skip = true;      // set_track_skip()      // set_bind_cache(): shadow bindings and camera kept across draws (F5.5 FPS)
// cpu_cost meter (F5.5 FPS): core::fast_clock ticks spent in our draw path, read through draw_cpu_ms() (F5.5b: was
// QPC, ~14 reads per draw and itself ~7-10% of the render thread).
uint64_t g_draw_ticks = 0;
bool g_fine = true;  // set_fine_timers()
uint64_t fine_now() { return g_fine ? core::fast_clock::now() : 0; }
int g_draw_reuse = 1;      // set_draw_reuse()
bool g_lamp_pages = true;  // set_lamp_pages()
// Mirror census (F5.7h, [Debug] WaterMirrorCensus): mirror-pass draws by group, logged by mirror_census_log().
struct MirrorCensusGroup {
  uint64_t draws = 0, vertices = 0, ticks = 0, gap = 0;  // gap: client time since the previous mirror draw ended
};
struct MirrorCensus {
  bool on = false;
  uint64_t last_end = 0, tail = 0;  // tail: client time after the last draw of a pass (mirror_census_pass_end)
  std::unordered_map<std::string, MirrorCensusGroup> groups;
};
MirrorCensus g_mcensus;
void (*g_draw_probe[2])(const DrawProbe&) = {};  // set_draw_probe (F5.7h2a; slot 1 F5.7h2b1)
class Device;
void (*g_main_probe)(const DrawProbe&) = nullptr;  // set_main_probe (F5.7h2b2a): game-image pre-transformed 3D draws
Device* g_probe_dev = nullptr;  // the device inside a g_draw_probe call (probe_redraw)
Device* g_live_dev = nullptr;   // the newest device (draw_world, F5.7h2a2b)
uint64_t g_part_ticks[3] = {};  // share scan, prepare (state + shader), submit (upload + draw call)
// prepare by stage (cpu_cost, F5.5 FPS): states + targets, shadow/camera, vertex constants, pixel constants (textures,
// samplers, shadow bindings), pixel upload + binds.
uint64_t g_prep_ticks[5] = {};
// Draw-merge meter (F5.6h): game-image 3D triangle draws that changed nothing on the context since the draw before
// (they could join it in one call), the runs they form, and what broke each run (bits kChg*; several may be set).
enum : uint32_t { kChgState = 1, kChgVs = 2, kChgShadow = 4, kChgPs = 8, kChgTex = 16, kChgBind = 32, kChgOther = 64 };
MergeStats g_merge = {};
TileStateStats g_tile_state = {};  // F5.6j2b2: states of the client's draws into sun/lamp tiles
float g_game_p34 = 0;              // PROJECTION _34 (1 / far) the client last set for the game image
uint32_t g_chg = 0;          // what prepare() changed for the current draw
uint64_t g_refan_ticks = 0;  // in refan (F5.6g), part of the draw path
bool g_batch = true;         // set_draw_batch()
bool g_merge_prev = false;    // the last draw was of the counted kind
uint64_t g_slow_ticks = 0;  // 40 ms in fast_clock ticks (slow draw meter)

SpecProbeStats g_spec_stats = {};

struct VsConst {
  D3DMATRIX wvp;
  float vp[4];
  float vp2[4];
  float off[4];
  D3DMATRIX vinv;
  float rk[4];
  float lvp[16];
  float lmode[4];
};

// Hidden-work meter (F5.5d, set_hidden_every): in a sampled frame each game-view Z-tested pre-transformed triangle
// draw is kept (vertices, list or strip indices, vertex shader, layout, constants, viewport, raster state, depth
// view); at the frame's end, or before a Z clear of the game target, each is drawn again with no render target and
// no pixel shader, depth LESS_EQUAL without writes, inside an occlusion query: 0 samples = none of it is in the final
// depth. Kinds: 0 world-normal draws (smooth path), 1 model-shade share draws, 2 other. Our CPU time per draw (the
// world-normal pass) is summed so the hidden share of it is known.
struct HiddenRec {
  int kind = 2;
  UINT stride = 0;
  D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
  std::vector<uint8_t> v;
  std::vector<WORD> idx;
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11InputLayout> il;
  ComPtr<ID3D11RasterizerState> rs;
  ComPtr<ID3D11DepthStencilView> dsv;
  VsConst vc = {};
  D3D11_VIEWPORT vp = {};
  uint32_t tris = 0, verts = 0;
  uint64_t ticks = 0;
  const void* item = nullptr;  // set_hidden_item
  uint32_t tag = 0;
  uint32_t group = 0;  // zwrite | blend << 1 | zfunc << 2 | fvf << 8 (first sampled frame's group lines)
};
struct HiddenState {
  int every = 0;
  bool now = false;    // [Debug] HiddenNow: each kept draw tested right after it (replay self-check)
  bool frame = false;  // this frame is sampled
  uint64_t presents = 0;
  ComPtr<ID3D11Device> dev;  // owner of queries, cb, ds
  std::vector<HiddenRec> recs;
  std::vector<ComPtr<ID3D11Query>> queries;
  ComPtr<ID3D11Buffer> cb;
  ComPtr<ID3D11DepthStencilState> ds;
  uint64_t draws[3] = {}, hidden[3] = {}, tris[3] = {}, tris_hidden[3] = {}, verts[3] = {}, verts_hidden[3] = {};
  uint64_t ticks[3] = {}, ticks_hidden[3] = {}, samples[3] = {};
  uint64_t frames = 0, flushes = 0, failed = 0, unread = 0, zclears = 0, at_2d = 0, at_off = 0;
  std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> groups;  // group -> draws, hidden
  ComPtr<ID3D11Query> selfq;   // self-check: the original draw's own samples
  UINT64 self_orig = 0;
  uint32_t self_lines = 0;
  HiddenSink sink = nullptr;  // set_hidden_sink: draws go there, no "hidden_work:" lines
  const void* item = nullptr;
  uint32_t tag = 0;
  bool in_mirror = false;  // the kept draws are the mirror pass's
  uint64_t self_both = 0, self_orig_only = 0, self_replay_only = 0, self_none = 0;
};
HiddenState* g_hid = nullptr;  // never freed: its COM objects outlive the device at process exit

void hidden_log(const char* why) {
  const HiddenState& h = *g_hid;
  static const char* const kNames[3] = {"world-normal", "model-shade", "other"};
  CORE_LOG("hidden_work: %s: %llu sampled frames (Z clears %llu, at 2D %llu, at offscreen %llu, flushes %llu, failed %llu, "
           "unread %llu)", why,
           static_cast<unsigned long long>(h.frames), static_cast<unsigned long long>(h.zclears),
           static_cast<unsigned long long>(h.at_2d), static_cast<unsigned long long>(h.at_off),
           static_cast<unsigned long long>(h.flushes),
           static_cast<unsigned long long>(h.failed), static_cast<unsigned long long>(h.unread));
  if (h.now)
    CORE_LOG("hidden_work: %s: self-check: both %llu, original only %llu, replay only %llu, neither %llu", why,
             static_cast<unsigned long long>(h.self_both), static_cast<unsigned long long>(h.self_orig_only),
             static_cast<unsigned long long>(h.self_replay_only), static_cast<unsigned long long>(h.self_none));
  for (const auto& g : h.groups)
    CORE_LOG("hidden_work: %s: group kind %u zwrite %u blend %u zfunc %u fvf %x: draws %u hidden %u", why,
             g.first >> 28, g.first & 1, (g.first >> 1) & 1, (g.first >> 2) & 15, (g.first >> 8) & 0xfffff,
             g.second.first, g.second.second);
  for (int k = 0; k < 3; ++k) {
    const double f = h.frames ? double(h.frames) : 1.0;
    CORE_LOG("hidden_work: %s: %s per frame: draws %.0f hidden %.0f (%.1f%%), triangles %.0f hidden %.0f (%.1f%%), "
             "vertices %.0f hidden %.0f (%.1f%%), our cpu %.3f ms hidden %.3f ms, samples %.0f", why, kNames[k],
             h.draws[k] / f, h.hidden[k] / f, h.draws[k] ? 100.0 * h.hidden[k] / h.draws[k] : 0.0, h.tris[k] / f,
             h.tris_hidden[k] / f, h.tris[k] ? 100.0 * h.tris_hidden[k] / h.tris[k] : 0.0, h.verts[k] / f,
             h.verts_hidden[k] / f, h.verts[k] ? 100.0 * h.verts_hidden[k] / h.verts[k] : 0.0,
             core::fast_clock::ms(h.ticks[k]) / f, core::fast_clock::ms(h.ticks_hidden[k]) / f, h.samples[k] / f);
  }
}

// Draws the kept records again against the depth as it is now and reads their occlusion queries (blocking: a
// sampled frame waits for the GPU).
void hidden_flush(Gpu& gpu) {
  HiddenState& h = *g_hid;
  if (h.recs.empty()) return;
  ++h.flushes;
  ID3D11Device* dev = gpu.dev();
  if (h.dev.Get() != dev) h.dev = dev, h.queries.clear(), h.cb.Reset(), h.ds.Reset(), h.selfq.Reset();
  ID3D11DeviceContext1* c = gpu.ctx();
  size_t vbytes = 0, ibytes = 0;
  for (const HiddenRec& r : h.recs) vbytes += r.v.size(), ibytes += r.idx.size() * 2;
  std::vector<uint8_t> vall;
  std::vector<WORD> iall;
  vall.reserve(vbytes);
  iall.reserve(ibytes / 2);
  for (const HiddenRec& r : h.recs) {
    vall.insert(vall.end(), r.v.begin(), r.v.end());
    iall.insert(iall.end(), r.idx.begin(), r.idx.end());
  }
  ComPtr<ID3D11Buffer> vb, ib;
  D3D11_BUFFER_DESC bd = {};
  bd.Usage = D3D11_USAGE_IMMUTABLE;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  bd.ByteWidth = static_cast<UINT>(vall.size());
  D3D11_SUBRESOURCE_DATA sd = {vall.data(), 0, 0};
  bool ok = SUCCEEDED(dev->CreateBuffer(&bd, &sd, &vb));
  if (ok && !iall.empty()) {
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    bd.ByteWidth = static_cast<UINT>(iall.size() * 2);
    sd.pSysMem = iall.data();
    ok = SUCCEEDED(dev->CreateBuffer(&bd, &sd, &ib));
  }
  if (ok && !h.cb) {
    D3D11_BUFFER_DESC cd = {};
    cd.Usage = D3D11_USAGE_DYNAMIC;
    cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    cd.ByteWidth = static_cast<UINT>((sizeof(VsConst) + 15) / 16 * 16);
    ok = SUCCEEDED(dev->CreateBuffer(&cd, nullptr, &h.cb));
  }
  if (ok && !h.ds) {
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    ok = SUCCEEDED(dev->CreateDepthStencilState(&dd, &h.ds));
  }
  while (ok && h.queries.size() < h.recs.size()) {
    D3D11_QUERY_DESC qd = {D3D11_QUERY_OCCLUSION, 0};
    ComPtr<ID3D11Query> q;
    if (FAILED(dev->CreateQuery(&qd, &q))) ok = false;
    else h.queries.push_back(q);
  }
  if (!ok) {
    ++h.failed;
    h.recs.clear();
    return;
  }
  gpu.gs_reset();
  c->PSSetShader(nullptr, nullptr, 0);
  c->OMSetDepthStencilState(h.ds.Get(), 0);
  ID3D11Buffer* cbp = h.cb.Get();
  c->VSSetConstantBuffers(0, 1, &cbp);
  c->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
  ID3D11DepthStencilView* dsv_now = nullptr;
  bool vc_set = false;
  VsConst vc_last = {};
  UINT voff = 0, ioff = 0;
  for (size_t i = 0; i < h.recs.size(); ++i) {
    const HiddenRec& r = h.recs[i];
    if (r.dsv.Get() != dsv_now) {
      dsv_now = r.dsv.Get();
      c->OMSetRenderTargets(0, nullptr, dsv_now);
    }
    if (!vc_set || std::memcmp(&vc_last, &r.vc, sizeof vc_last) != 0) {
      D3D11_MAPPED_SUBRESOURCE m;
      if (SUCCEEDED(c->Map(h.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        std::memcpy(m.pData, &r.vc, sizeof r.vc);
        c->Unmap(h.cb.Get(), 0);
      }
      vc_last = r.vc, vc_set = true;
    }
    c->RSSetViewports(1, &r.vp);
    c->RSSetState(r.rs.Get());
    c->IASetInputLayout(r.il.Get());
    c->VSSetShader(r.vs.Get(), nullptr, 0);
    c->IASetPrimitiveTopology(r.topo);
    ID3D11Buffer* vbp = vb.Get();
    c->IASetVertexBuffers(0, 1, &vbp, &r.stride, &voff);
    c->Begin(h.queries[i].Get());
    if (!r.idx.empty()) c->DrawIndexed(static_cast<UINT>(r.idx.size()), ioff, 0);
    else c->Draw(r.verts, 0);
    c->End(h.queries[i].Get());
    voff += static_cast<UINT>(r.v.size());
    ioff += static_cast<UINT>(r.idx.size());
  }
  const double t_end = core::fast_clock::ms(core::fast_clock::now()) + 2000.0;
  for (size_t i = 0; i < h.recs.size(); ++i) {
    const HiddenRec& r = h.recs[i];
    UINT64 n = 0;
    HRESULT hr;
    while ((hr = c->GetData(h.queries[i].Get(), &n, sizeof n, 0)) == S_FALSE &&
           core::fast_clock::ms(core::fast_clock::now()) < t_end) {
    }
    if (hr != S_OK) {
      ++h.unread;
      continue;
    }
    if (h.sink) h.sink(r.item, r.tag, n, r.tris);
    const int k = r.kind;
    if (h.now) {
      const bool o = h.self_orig > 0, p = n > 0;
      ++(o && p ? h.self_both : o ? h.self_orig_only : p ? h.self_replay_only : h.self_none);
      if (o != p && h.self_lines < 30) {
        ++h.self_lines;
        float x[4] = {};
        std::memcpy(x, r.v.data(), sizeof x);
        CORE_LOG("hidden_work: self-check: kind %d group %x tris %u verts %u idx %zu topo %d: original %llu replay %llu; "
                 "v0 %.2f %.2f %.6f %.6g; vp %.1f %.1f %.1f %.1f; vc vp %.1f %.1f off %.2f", k, r.group, r.tris,
                 r.verts, r.idx.size(), static_cast<int>(r.topo), static_cast<unsigned long long>(h.self_orig),
                 static_cast<unsigned long long>(n), x[0], x[1], x[2], x[3], r.vp.TopLeftX, r.vp.TopLeftY, r.vp.Width,
                 r.vp.Height, r.vc.vp[0], r.vc.vp[1], r.vc.off[0]);
      }
    }
    ++h.draws[k];
    h.tris[k] += r.tris;
    h.verts[k] += r.verts;
    h.ticks[k] += r.ticks;
    h.samples[k] += n;
    {
      auto& g = h.groups[r.group | (uint32_t(k) << 28)];
      ++g.first;
      g.second += n == 0;
    }
    if (n == 0) {
      ++h.hidden[k];
      h.tris_hidden[k] += r.tris;
      h.verts_hidden[k] += r.verts;
      h.ticks_hidden[k] += r.ticks;
    }
  }
  h.recs.clear();
  gpu.touch_state();
}
// Shadow lookup constants (kPsHlsl cbuffer SHC, F5.3b2).
// Water reflection constants (kPsHlsl WTC, F5.7b1).
struct WaterConst {
  float view[16];
  float pr[4], pz[4], vp[4], box[4], sc[4], eye[4], opt[4], clr[4], mir[4], lft[4];
  float fog[4], fogc[4];  // fogged bottom: on, start, end; color (wfog, wfogc)
  float wv0[4], wv1[4], wlo0[4], wlo1[4], wsl[4];  // waves (F5.7f1)
  float shore[4];  // shore fade (D380)
  float rn0[4], rn1[4], rb[4];  // rain drops (F5.7f2)
  float wv2[4];  // relief, tint, glints, style (F5.7g)
  float wv3[4], wlo2[4];  // fine ripples, sky share; their offsets
  float avg[4];  // mean texture color, its share
  float lamp[4], lp[kWaterLamps][4], lc[kWaterLamps][4];  // lamps on the waves (D451)
};
// Distance fog of this frame's world draws (fog_px), for the water draws that come after them (wfog): the game draws
// its water without fog.
struct WaterFog {
  uint64_t frame = ~0ull;
  float start = 0, end = 0, rgb[3] = {};
} g_water_fog;
// Water classifier (ddraw11.h set_water_classifier).
bool (*g_water_fn)(const float*, size_t, WaterClass*) = nullptr;
std::vector<float> g_water_hold;  // set_water_hold(): world y ranges (low, high) of the opaque waters

struct ShConst {
  float svp[kSunTiles][16];
  float srect[kSunTiles][4];
  float sdp[4];
  float sk[4];
  float sl[4];
  float scam[4];
  float sx[4];
  float pvp[kStaticCascades][16];
  float pdp[4];
  float wsun[4];
  float wdir[4];
  float ovp[16];  // F5.5e redraw cross-fade: old vp of the fading cascade
  float ofd[4];   // fading cascade (-1 none), old weight, old depth range, 0
  float bfl[4];   // F5.5f baked light floor rgb (map ambient in the lightmaps); w 1 = shade to it (baked-sun maps)
};
// Slow draw meter (F5.3b2 hangs): a single draw call that takes >= 40 ms on the CPU is logged with the shader
// choice it used (driver work such as a shader compile shows up here).
float g_last_fltw = 0;
bool g_last_a2c = false, g_last_off = false;
uint32_t g_slow_draws = 0;
float g_world_grid = 0.0f;  // set_world_grid(): spacing in world units, 0 = off (F5.2 debug view, D105)

struct PsConst {
  int cop[2][4];
  int aop[2][4];
  float tfactor[4];
  float fogcolor[4];
  float fog[4];
  float atest[4];
  float flt[4];
  float uvc[4];
  float mclip[4];
  float feye[4];
  float plp[4];
  float plc[4];
  float plk[4];
};

void color4(DWORD c, float* out) {
  out[0] = ((c >> 16) & 255) / 255.0f;
  out[1] = ((c >> 8) & 255) / 255.0f;
  out[2] = (c & 255) / 255.0f;
  out[3] = (c >> 24) / 255.0f;
}

float as_float(DWORD v) {
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

DWORD from_float(float f) {
  DWORD v;
  std::memcpy(&v, &f, 4);
  return v;
}

D3DMATRIX multiply(const D3DMATRIX& a, const D3DMATRIX& b) {
  D3DMATRIX r;
  const float(*x)[4] = reinterpret_cast<const float(*)[4]>(&a);
  const float(*y)[4] = reinterpret_cast<const float(*)[4]>(&b);
  float(*z)[4] = reinterpret_cast<float(*)[4]>(&r);
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) z[i][j] = x[i][0] * y[0][j] + x[i][1] * y[1][j] + x[i][2] * y[2][j] + x[i][3] * y[3][j];
  return r;
}

D3DMATRIX identity() {
  D3DMATRIX m = {};
  m._11 = m._22 = m._33 = m._44 = 1;
  return m;
}

D3D11_BLEND blend(DWORD b, bool alpha) {
  switch (b) {
    case D3DBLEND_ZERO: return D3D11_BLEND_ZERO;
    case D3DBLEND_ONE: return D3D11_BLEND_ONE;
    case D3DBLEND_SRCCOLOR: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case D3DBLEND_SRCALPHA: return D3D11_BLEND_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA: return D3D11_BLEND_INV_SRC_ALPHA;
    case D3DBLEND_DESTALPHA: return D3D11_BLEND_DEST_ALPHA;
    case D3DBLEND_INVDESTALPHA: return D3D11_BLEND_INV_DEST_ALPHA;
    case D3DBLEND_DESTCOLOR: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case D3DBLEND_INVDESTCOLOR: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case D3DBLEND_SRCALPHASAT: return D3D11_BLEND_SRC_ALPHA_SAT;
    default: return D3D11_BLEND_ONE;
  }
}

D3D11_TEXTURE_ADDRESS_MODE address(DWORD a) {
  switch (a) {
    case D3DTADDRESS_MIRROR: return D3D11_TEXTURE_ADDRESS_MIRROR;
    case D3DTADDRESS_CLAMP: return D3D11_TEXTURE_ADDRESS_CLAMP;
    case D3DTADDRESS_BORDER: return D3D11_TEXTURE_ADDRESS_BORDER;
    default: return D3D11_TEXTURE_ADDRESS_WRAP;
  }
}

D3D11_COMPARISON_FUNC cmp(DWORD f) {
  return (f >= 1 && f <= 8) ? static_cast<D3D11_COMPARISON_FUNC>(f) : D3D11_COMPARISON_ALWAYS;
}

D3D11_STENCIL_OP stencil_op(DWORD o) {
  return (o >= 1 && o <= 8) ? static_cast<D3D11_STENCIL_OP>(o) : D3D11_STENCIL_OP_KEEP;
}

// MSAA, the client's 2D span (D74): a screen rectangle (every vertex on one of 2 x and 2 y values, one rhw)
// gets its edges moved to the target pixel boundaries next to the pixel centers it encloses (top-left rule:
// first pixel ceil(e - 0.5), end ceil(e - 0.5)), so each pixel takes all of its samples or none, as without
// MSAA; u/v move with the edges along the rectangle's own gradient, so every pixel center keeps its texel.
// Positions are logical: target = (x + off) * k. False (left as is) for any other shape.
bool snap_rect(uint8_t* v, DWORD count, UINT stride, UINT tex_off, int ntex, float off, float kx, float ky) {
  if (count < 3) return false;
  auto at = [&](DWORD i) { return reinterpret_cast<float*>(v + i * stride); };
  float lo[2] = {at(0)[0], at(0)[1]}, hi[2] = {lo[0], lo[1]};
  const float w = at(0)[3];
  for (DWORD i = 1; i < count; ++i) {
    const float* p = at(i);
    if (p[3] != w) return false;
    for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], p[a]), hi[a] = std::max(hi[a], p[a]);
  }
  if (!(lo[0] < hi[0]) || !(lo[1] < hi[1])) return false;
  for (DWORD i = 0; i < count; ++i)
    for (int a = 0; a < 2; ++a)
      if (at(i)[a] != lo[a] && at(i)[a] != hi[a]) return false;
  // d[a][t*2 + c]: change of texture set t coordinate c per logical pixel along axis a.
  float d[2][4] = {};
  for (int a = 0; a < 2; ++a) {
    bool found = false;
    for (DWORD i = 0; i < count && !found; ++i)
      for (DWORD j = 0; j < count && !found; ++j) {
        const float *p = at(i), *q = at(j);
        if (p[a] == lo[a] && q[a] == hi[a] && p[1 - a] == q[1 - a]) {
          const float* tp = reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(p) + tex_off);
          const float* tq = reinterpret_cast<const float*>(reinterpret_cast<const uint8_t*>(q) + tex_off);
          for (int c = 0; c < ntex * 2; ++c) d[a][c] = (tq[c] - tp[c]) / (hi[a] - lo[a]);
          found = true;
        }
      }
    if (!found) return false;
  }
  const float k[2] = {kx, ky};
  float nlo[2], nhi[2];
  for (int a = 0; a < 2; ++a) {
    nlo[a] = std::ceil((lo[a] + off) * k[a] - 0.5f) / k[a] - off;
    nhi[a] = std::ceil((hi[a] + off) * k[a] - 0.5f) / k[a] - off;
  }
  for (DWORD i = 0; i < count; ++i) {
    float* p = at(i);
    float* t = reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(p) + tex_off);
    for (int a = 0; a < 2; ++a) {
      const float np = p[a] == lo[a] ? nlo[a] : nhi[a];
      for (int c = 0; c < ntex * 2; ++c) t[c] += d[a][c] * (np - p[a]);
      p[a] = np;
    }
  }
  return true;
}

// One screen rectangle (every vertex on one of 2 x and 2 y values): its texture set 0 u/v range (u0, v0, u1, v1).
bool rect_uv(const uint8_t* v, DWORD count, UINT stride, UINT tex_off, float out[4]) {
  auto at = [&](DWORD i) { return reinterpret_cast<const float*>(v + i * stride); };
  float lo[2] = {at(0)[0], at(0)[1]}, hi[2] = {lo[0], lo[1]};
  for (DWORD i = 1; i < count; ++i)
    for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], at(i)[a]), hi[a] = std::max(hi[a], at(i)[a]);
  if (!(lo[0] < hi[0]) || !(lo[1] < hi[1])) return false;
  const float* t0 = reinterpret_cast<const float*>(v + tex_off);
  out[0] = out[2] = t0[0];
  out[1] = out[3] = t0[1];
  for (DWORD i = 0; i < count; ++i) {
    for (int a = 0; a < 2; ++a)
      if (at(i)[a] != lo[a] && at(i)[a] != hi[a]) return false;
    const float* t = reinterpret_cast<const float*>(v + i * stride + tex_off);
    out[0] = std::min(out[0], t[0]), out[2] = std::max(out[2], t[0]);
    out[1] = std::min(out[1], t[1]), out[3] = std::max(out[3], t[1]);
  }
  return true;
}

// FVFs drawn: XYZ or XYZRHW, optional normal (skipped), diffuse, specular, the first two texture sets 2D.
bool fvf_drawable(DWORD fvf) {
  const DWORD pos = fvf & D3DFVF_POSITION_MASK;
  if (pos != D3DFVF_XYZ && pos != D3DFVF_XYZRHW) return false;
  const int tex = static_cast<int>((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
  for (int i = 0; i < tex && i < 2; ++i)
    if ((fvf >> (16 + 2 * i)) & 3) return false;
  return fvf_stride(fvf) != 0;
}

class Device final : public IDirect3DDevice7 {
 public:
  Device(DirectDraw* dd, Surface* target);
  ~Device();
  bool init();

  STDMETHOD(QueryInterface)(REFIID riid, void** out) override;
  STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&ref_); }
  STDMETHOD_(ULONG, Release)() override;
  STDMETHOD(GetCaps)(D3DDEVICEDESC7* desc) override;
  STDMETHOD(EnumTextureFormats)(LPD3DENUMPIXELFORMATSCALLBACK cb, void* ctx) override;
  STDMETHOD(BeginScene)() override { return D3D_OK; }
  STDMETHOD(EndScene)() override {
    Guard g;
    if (held_n_ && !gpu_.offscreen()) held_flush();
    return D3D_OK;
  }
  STDMETHOD(GetDirect3D)(IDirect3D7** out) override;
  STDMETHOD(SetRenderTarget)(IDirectDrawSurface7* s, DWORD) override;
  STDMETHOD(GetRenderTarget)(IDirectDrawSurface7** out) override;
  STDMETHOD(Clear)(DWORD count, D3DRECT* rects, DWORD flags, D3DCOLOR color, D3DVALUE z, DWORD stencil) override;
  STDMETHOD(SetTransform)(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) override;
  STDMETHOD(GetTransform)(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) override;
  STDMETHOD(SetViewport)(D3DVIEWPORT7* vp) override;
  STDMETHOD(MultiplyTransform)(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) override;
  STDMETHOD(GetViewport)(D3DVIEWPORT7* vp) override;
  STDMETHOD(SetMaterial)(D3DMATERIAL7* m) override;
  STDMETHOD(GetMaterial)(D3DMATERIAL7* m) override;
  STDMETHOD(SetLight)(DWORD i, D3DLIGHT7* l) override;
  STDMETHOD(GetLight)(DWORD i, D3DLIGHT7* l) override;
  STDMETHOD(SetRenderState)(D3DRENDERSTATETYPE s, DWORD v) override;
  STDMETHOD(GetRenderState)(D3DRENDERSTATETYPE s, DWORD* v) override;
  STDMETHOD(BeginStateBlock)() override { return unsupported("Device::BeginStateBlock"); }
  STDMETHOD(EndStateBlock)(DWORD*) override { return unsupported("Device::EndStateBlock"); }
  STDMETHOD(PreLoad)(IDirectDrawSurface7*) override { return D3D_OK; }
  STDMETHOD(DrawPrimitive)(D3DPRIMITIVETYPE type, DWORD fvf, void* v, DWORD count, DWORD flags) override;
  STDMETHOD(DrawIndexedPrimitive)(D3DPRIMITIVETYPE type, DWORD fvf, void* v, DWORD count, WORD* idx, DWORD nidx,
                                  DWORD flags) override;
  STDMETHOD(SetClipStatus)(D3DCLIPSTATUS*) override { return D3D_OK; }
  STDMETHOD(GetClipStatus)(D3DCLIPSTATUS* s) override;
  STDMETHOD(DrawPrimitiveStrided)(D3DPRIMITIVETYPE, DWORD, D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, DWORD) override {
    return unsupported("Device::DrawPrimitiveStrided");
  }
  STDMETHOD(DrawIndexedPrimitiveStrided)(D3DPRIMITIVETYPE, DWORD, D3DDRAWPRIMITIVESTRIDEDDATA*, DWORD, WORD*, DWORD,
                                         DWORD) override {
    return unsupported("Device::DrawIndexedPrimitiveStrided");
  }
  STDMETHOD(DrawPrimitiveVB)(D3DPRIMITIVETYPE type, IDirect3DVertexBuffer7* vb, DWORD start, DWORD count,
                             DWORD flags) override;
  STDMETHOD(DrawIndexedPrimitiveVB)(D3DPRIMITIVETYPE type, IDirect3DVertexBuffer7* vb, DWORD start, DWORD count,
                                    WORD* idx, DWORD nidx, DWORD flags) override;
  STDMETHOD(ComputeSphereVisibility)(D3DVECTOR*, D3DVALUE*, DWORD, DWORD, DWORD*) override {
    return unsupported("Device::ComputeSphereVisibility");
  }
  STDMETHOD(GetTexture)(DWORD stage, IDirectDrawSurface7** out) override;
  STDMETHOD(SetTexture)(DWORD stage, IDirectDrawSurface7* s) override;
  STDMETHOD(GetTextureStageState)(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD* v) override;
  STDMETHOD(SetTextureStageState)(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v) override;
  STDMETHOD(ValidateDevice)(DWORD* passes) override;
  STDMETHOD(ApplyStateBlock)(DWORD) override { return unsupported("Device::ApplyStateBlock"); }
  STDMETHOD(CaptureStateBlock)(DWORD) override { return unsupported("Device::CaptureStateBlock"); }
  STDMETHOD(DeleteStateBlock)(DWORD) override { return unsupported("Device::DeleteStateBlock"); }
  STDMETHOD(CreateStateBlock)(D3DSTATEBLOCKTYPE, DWORD*) override { return unsupported("Device::CreateStateBlock"); }
  STDMETHOD(Load)(IDirectDrawSurface7* dst, POINT* at, IDirectDrawSurface7* src, RECT* rect, DWORD flags) override;
  STDMETHOD(LightEnable)(DWORD i, BOOL on) override;
  STDMETHOD(GetLightEnable)(DWORD i, BOOL* on) override;
  STDMETHOD(SetClipPlane)(DWORD i, D3DVALUE* p) override;
  STDMETHOD(GetClipPlane)(DWORD i, D3DVALUE* p) override;
  STDMETHOD(GetInfo)(DWORD, void*, DWORD) override { return S_FALSE; }
  // probe_redraw (F5.7h2a2): v drawn with the current state into mirror side image `side`; WORLD identity for XYZ.
  bool redraw_side(int side, D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count);
  // draw_world (F5.7h2a2b): XYZ world positions drawn into the mirror image with the current state, WORLD identity.
  bool draw_world(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count);
  // skin_side (F5.7h2b2a): a mirror prop piece from GPU-kept buffers into side image `side` (ddraw11.h).
  bool skin_side(int side, const SkinDraw& d);

 private:
  struct Program {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11InputLayout> layout;
    int stride = 0;
  };
  const Program* program(DWORD fvf);
  bool prepare(DWORD fvf);
  void sync_camera();
  HRESULT draw(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx);
  HRESULT draw_impl(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx);
  HRESULT draw_now(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx);
  // Pixel pick meter (pick()): logs this draw if a primitive touches a picked pixel, with the pixel after it.
  void pick_draw(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx);
  void note_tile_state(D3DPRIMITIVETYPE type, DWORD count, DWORD nidx) {
    TileStateStats& t = g_tile_state;
    ++t.draws;
    const DWORD n = nidx ? nidx : count;
    if (type == D3DPT_TRIANGLELIST) t.tris += n / 3;
    else if ((type == D3DPT_TRIANGLEFAN || type == D3DPT_TRIANGLESTRIP) && n > 2) t.tris += n - 2;
    ++t.prim[type >= 1 && type <= 6 ? type : 0];
    t.indexed += nidx != 0;
    t.blend += rs_[D3DRENDERSTATE_ALPHABLENDENABLE] != 0;
    t.zwrite_off += rs_[D3DRENDERSTATE_ZWRITEENABLE] == 0;
    ++t.cull[rs_[D3DRENDERSTATE_CULLMODE] & 3];
    ++t.zfunc[rs_[D3DRENDERSTATE_ZFUNC] & 7];
    const bool at = rs_[D3DRENDERSTATE_ALPHATESTENABLE] != 0;
    if (at) {
      ++t.atest;
      ++t.afunc[rs_[D3DRENDERSTATE_ALPHAFUNC] & 7];
      t.aref_max = (std::max)(t.aref_max, static_cast<uint32_t>(rs_[D3DRENDERSTATE_ALPHAREF] & 255));
    }
    const Surface* s = tex_[0];
    if (!s) {
      ++t.tex_none;
    } else {
      const Fmt f = s->fmt();
      const bool a = f == Fmt::a8r8g8b8 || f == Fmt::a1r5g5b5 || f == Fmt::a4r4g4b4 || f == Fmt::dxt2 ||
                     f == Fmt::dxt3 || f == Fmt::dxt4 || f == Fmt::dxt5;
      t.tex_alpha += a;
      t.atest_alpha_tex += a && at;
      t.blend_alpha_tex += a && rs_[D3DRENDERSTATE_ALPHABLENDENABLE];
    }
    t.tex_stage1 += tex_[1] != nullptr;
  }
  // Frame census (census()): adds this draw to its group.
  void census_draw(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx);
  void mirror_census_draw(D3DPRIMITIVETYPE type, DWORD fvf, DWORD count, uint64_t ticks, uint64_t start);
  void fog_check(DWORD fvf, const uint8_t* v, DWORD count);
  bool refan(const uint8_t* v, DWORD count);
  std::vector<core::poly_fan::Vert> fan_in_, fan_tri_;
  std::vector<float> fan_out_;  // 8 floats per vertex (FVF 0x1c4)
  core::reproject::Camera fan_cam_ = {};
  D3DMATRIX fan_view_ = {}, fan_proj_ = {};
  D3DVIEWPORT7 fan_vp_ = {};
  int fog_kind_ = -1;  // draws with the client's distance fog: 0 world, 1 multiply pass, 2 water, 3 other (D348)
  ID3D11BlendState* blend_state(bool late_water = false);
  ID3D11DepthStencilState* depth_state(bool has_depth, bool force_write = false, bool late_water = false);
  ID3D11RasterizerState* raster_state(bool rhw, bool no_cull = false);
  ID3D11SamplerState* sampler(int stage, Surface* tex);
  // State coverage meter: logs each new fixed-function combination once, with what the shaders miss.
  void track_state(DWORD fvf);

  ULONG ref_ = 1;
  DirectDraw* dd_;
  Gpu& gpu_;
  Surface* target_;
  DWORD rs_[256] = {};
  DWORD tss_[8][32] = {};
  Surface* tex_[8] = {};
  // track_state shortcut (F5.5b): no render state, stage state or texture set since the last tracked draw and the
  // same FVF -> same key; the hash and map lookup are skipped.
  bool state_dirty_ = true;
  bool other_dirty_ = true;  // state_dirty_ by something else than SetTexture (reuse_state)
  DWORD track_fvf_ = 0;
  bool track_covered_ = true;
  D3DMATRIX world_ = identity(), view_ = identity(), proj_ = identity();
  D3DVIEWPORT7 vp_ = {};
  // Offscreen pass (Gpu::begin_offscreen, F5.3a3): viewport and transforms as they were at the first call made
  // during it, put back by the first call after it (off_sync), so the game frame continues with its own state.
  bool off_saved_ = false;
  D3DVIEWPORT7 off_vp_ = {};
  D3DMATRIX off_world_ = identity(), off_view_ = identity(), off_proj_ = identity();
  // Bumped whenever the view, projection, world or viewport may have changed (F5.5d): the camera key compare runs
  // only then, not on every draw.
  uint32_t xf_serial_ = 1, xf_seen_ = 0;
  void off_sync() {
    const bool off = gpu_.offscreen();
    if (off != off_saved_) ++xf_serial_;
    if (off && !off_saved_) {
      off_saved_ = true;
      off_vp_ = vp_;
      off_world_ = world_;
      off_view_ = view_;
      off_proj_ = proj_;
    } else if (!off && off_saved_) {
      off_saved_ = false;
      vp_ = off_vp_;
      world_ = off_world_;
      view_ = off_view_;
      proj_ = off_proj_;
    }
  }
  D3DMATERIAL7 material_ = {};
  D3DLIGHT7 lights_[8] = {};
  BOOL light_on_[8] = {};
  D3DVALUE clip_planes_[6][4] = {};

  std::unordered_map<DWORD, Program> programs_;
  Program skin_program_;  // kVsHlsl with SKIN (F5.7h2b2a); vs null until made
  bool skin_program_failed_ = false;
  ComPtr<ID3D11PixelShader> ps_;
  ComPtr<ID3D11PixelShader> ps_a2c_;  // MSAA: alpha test per sample (D75)
  ComPtr<ID3D11PixelShader> ps_shadow_;  // shadow receivers only (F5.3b2, D170)
  ComPtr<ID3D11PixelShader> ps_char_, ps_char_a2c_;  // world shadows on characters (F5.3c2), MSAA alpha test variant
  ComPtr<ID3D11PixelShader> ps_lamp_, ps_lamp_a2c_;  // map lamps per pixel on models (F5.6d2), no sun share
  PartyLight party_ = {};  // party light copy (F5.6d3), taken again when g_party_serial changes
  LONG party_serial_ = -1;
  int last_party_ = 0;      // census (F5.6d3): the last draw's party light class, receiver span, lamp copy
  bool last_span_ = false, last_lamp_ = false;
  ComPtr<ID3D11Buffer> lamp_buf_;  // light sets (F5.6d2): kLampSetsMax x core::lamp_light::Set, structured
  ComPtr<ID3D11ShaderResourceView> lamp_srv_;
  uint32_t lamp_up_ = 0, lamp_up_frame_ = ~0u;  // sets already uploaded this frame
  std::vector<uint8_t> lamp_v_;  // the draw's vertices in the kFvfLamp layout
  // A draw whose vertices have side vertices: copied with them (fvf gains kFvfLamp), the light sets uploaded.
  const uint8_t* lamp_vertices(DWORD& fvf, const uint8_t* v, DWORD count);
  bool lamp_upload();
  ComPtr<ID3D11PixelShader> ps_water_;  // water reflection (F5.7b1)
  ComPtr<ID3D11PixelShader> ps_water_sh_;  // water that receives shadows: opaque water drawn late (F5.7b2b)
  ComPtr<ID3D11Buffer> wt_cb_;
  ComPtr<ID3D11ShaderResourceView> wave_srv_;  // wave slope map (F5.7f1), null = no waves
  ComPtr<ID3D11SamplerState> wave_smp_;
  void make_waves();
  bool water_draw_ = false;  // this draw is water (draw_now: classifier); strength and plane y
  WaterClass water_ = {};
  bool water_classify(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx,
                      bool late = false);
  void water_bind(Gpu::Ctx& c, ID3D11ShaderResourceView* const srv[2]);
  // Opaque water (F5.7b2b, ddraw11.h set_water_hold): the client draws it before its bottom, so the draw is kept with
  // its state and drawn after the opaque scene (held_due), blended and without Z write.
  struct Held {
    D3DPRIMITIVETYPE type;
    DWORD fvf, count;
    std::vector<uint8_t> v;
    std::vector<WORD> idx;
    DWORD rs[256], tss[2][32];
    Surface* tex[2];  // referenced
    D3DMATRIX world, view, proj;
    D3DVIEWPORT7 vp;
    bool span;
    WaterClass cls;
  };
  std::vector<Held> held_;  // the first held_n_ are waiting (the others keep their memory)
  size_t held_n_ = 0;
  const Held* held_now_ = nullptr;  // the kept draw being drawn
  bool held_take(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx);
  bool held_due() const;
  void held_flush();
  bool share_draw_ = false;  // this draw's vertices carry a sun share in the specular RGB (F5.3c2)
  float off_ = 0.5f;                  // pixel offset of the last prepare() (2D snap)
  // 3D drawn to every border of the game image (F3.5b); one sample per logical pixel keeps the D3D7 rule.
  bool edge_fill() const {
    return g_edge_fill && (gpu_.scaled() || gpu_.samples() > 1) && !dd_->options().wrapper_offset;
  }
  std::vector<uint8_t> snap_;         // vertices of a 2D draw snapped for MSAA
  // World sun smooth normals (F5.6b2, D244; from the world geometry since F5.6b2e, D249): this draw gets them
  // (prepare), the vertex copy with the normal in the specular RGB, per-vertex world positions and owner polygon, and
  // a meter.
  bool smooth_draw_ = false;
  // World normals on the GPU (F5.5d, kGsHlsl, [Debug] WorldNormalGpu): this smooth draw goes through the geometry
  // shader (no CPU smoothing); the world's lookup data uploaded per world generation.
  bool gs_draw_ = false;
  bool wn_gpu_bind(Gpu::Ctx& c);
  ComPtr<ID3D11GeometryShader> wn_gs_;
  ComPtr<ID3D11Buffer> wn_gs_cb_;
  ComPtr<ID3D11ShaderResourceView> wn_srv_[6];
  uint32_t wn_gpu_gen_ = 0xffffffffu;
  bool wn_gpu_failed_ = false;
  uint32_t gs_seen_gen_ = 0;
  ID3D11GeometryShader* gs_cur_ = nullptr;
  float gs_cb_last_[12] = {};
  bool gs_cb_valid_ = false;
  uint64_t sn_present_ = 0;
  uint32_t sn_gen_ = 0xffffffffu;
  std::vector<uint8_t> sn_copy_;
  std::vector<float> sn_pos_, sn_nrm_;
  std::vector<int> sn_owner_;  // polygon whose normal the vertex took (-1 flat, -2 none yet)

  struct SmoothMeter {
    uint64_t draws = 0, verts = 0, frames = 0, ticks = 0, tris = 0, matched = 0, unmatched = 0, shared_other = 0,
             no_world = 0, slivers = 0, last_hits = 0, t_proj = 0, t_tris = 0, t_look = 0, t_norm = 0, gpu_draws = 0;
    double build_ms = -1;
    uint32_t samples = 0;
    uint64_t chk_seen = 0, chk_same = 0, chk_diff = 0, chk_big = 0;  // WorldNormalCheck: repeats, > 2 deg, > 10 deg
    float chk_max = 0;                                                // largest difference (deg)
  } sn_meter_;
  std::unordered_map<uint64_t, uint32_t> sn_check_;  // world cell -> first packed normal (WorldNormalCheck)
  core::world_normals::PolyCache sn_cache_{17};       // triangle -> polygon across frames (F5.5d, [Debug] PolyCache)
  uint32_t sn_cache_gen_ = 0xffffffffu;
  const uint8_t* smooth_vertices(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx,
                                 DWORD nidx);
  void smooth_frame();
  // Hidden-work meter (F5.5d): keeps one draw of a sampled frame (hidden_flush draws it again).
  void hidden_keep(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx,
                   uint64_t ticks);
  bool uv_rect_ = false;              // this draw is one screen rectangle: uv_box_ = its u/v rectangle
  float uv_box_[4] = {};
  ComPtr<ID3D11Buffer> vs_cb_, ps_cb_, sh_cb_;
  ShConst sh_last_ = {};
  bool sh_valid_ = false, sh_bound_ = false;
  uint32_t lamp_b_gen_ = 0, lamp_b_srv_ = 0, lamp_b_ep_ = 0;  // lamp shadow binding (F5.6j2a) last made
  // Lamp shadows (F5.6j2a): b3 (counts 0 when none) and t16..t19 for receivers and lamp-lit models; bound again only
  // when the lamp data, the shadow views or the pipeline epoch changed.
  void lamp_shadow_bind(Gpu::Ctx& c) {
    if (g_bind_cache && lamp_b_gen_ == gpu_.lamp_gen() && lamp_b_srv_ == gpu_.srv_gen() && lamp_b_ep_ == gpu_.epoch())
      return;
    ID3D11ShaderResourceView* ls[4];
    ID3D11Buffer* lb;
    gpu_.lamp_bind(ls, &lb);
    if (!lb) return;
    c->PSSetConstantBuffers(3, 1, &lb);
    c->PSSetShaderResources(16, 4, ls);
    lamp_b_gen_ = gpu_.lamp_gen(), lamp_b_srv_ = gpu_.srv_gen(), lamp_b_ep_ = gpu_.epoch();
    g_chg |= kChgShadow;
  }
  ID3D11ShaderResourceView* sh_srv_last_[9] = {};  // bind cache (F5.5 FPS): valid while sh_gen_ == gpu srv_gen
  uint32_t sh_gen_ = 0;
  // Shadow lookup data as the Gpu hands it out (F5.5b): shadow_map + static_map into a zeroed ShConst, refreshed
  // only when the Gpu's shadow data key, the epoch or the shadow parameters change (was rebuilt, ~1.6 KB zeroed,
  // copied and compared, on every 3D draw).
  struct ShData {
    bool valid = false;
    uint64_t key = 0;
    uint32_t epoch = 0;
    ShadowParams shp;
    WorldSun ws;          // F5.6b2 world sun as last read
    uint32_t floor_gen = 0;  // F5.5f soft_floor_gen() as last read
    bool map = false;    // shadow_map succeeded (tile data and srv 0..1 set)
    bool uncut = false;  // ... with the uncut world layer (srv 2)
    bool stat = false;   // static prop layer (srv 3..4; 5..6 the fading cascade's old copy, F5.5e)
    uint32_t serial = 0;  // bumped on each refresh
    ID3D11ShaderResourceView* srv[9] = {};  // t2..t8, then t12, t13 (world behind the props, its old copy; F5.6g)
    ShConst base = {};
  } shd_;
  // What sh_cb_ holds: built from shd_ serial, the draw kind (1 receiver, 2 character with tiles, 3 character
  // without) and the camera serial.
  uint32_t sh_up_serial_ = 0, sh_up_cam_ = 0;
  int sh_up_kind_ = 0;
  uint32_t cam_serial_ = 0;  // bumped whenever cam_ is rebuilt
  const ShData& shadow_data(const ShadowParams& shp) {
    if (!shd_.valid || shd_.key != gpu_.shadow_data_key() || shd_.epoch != gpu_.epoch() || !g_bind_cache ||
        std::memcmp(&shd_.shp, &shp, sizeof shp) != 0 || std::memcmp(&shd_.ws, &Gpu::world_sun(), sizeof(WorldSun)) != 0 ||
        shd_.floor_gen != soft_floor_gen()) {
      shd_.valid = true;
      shd_.floor_gen = soft_floor_gen();
      shd_.ws = Gpu::world_sun();
      shd_.key = gpu_.shadow_data_key();
      shd_.epoch = gpu_.epoch();
      std::memcpy(&shd_.shp, &shp, sizeof shp);
      shd_.base = ShConst{};
      for (auto& v : shd_.srv) v = nullptr;
      shd_.map = gpu_.shadow_map(shd_.srv, shd_.base.svp, shd_.base.srect, shd_.base.sdp, &shd_.base.sl[3]);
      shd_.uncut = shd_.map && shd_.srv[2];
      shd_.stat = shp.props && gpu_.static_map(&shd_.srv[3], shd_.base.pvp, shd_.base.pdp, shd_.base.ovp,
                                                shd_.base.ofd);
      if (!shd_.stat) shd_.base.ofd[0] = -1.0f;
      const WorldSun& ws = shd_.ws;
      for (int k = 0; k < 3; ++k) shd_.base.wsun[k] = ws.rgb[k], shd_.base.wdir[k] = ws.toward[k];
      shd_.base.wsun[3] = ws.ambient;
      shd_.base.wdir[3] = ws.on ? ws.day : -1.0f;
      // Baked-sun maps (no world sun): shadows bring the baked light down to the map's floor (D300).
      shd_.base.bfl[3] = !ws.on && g_baked_floor && soft_floor(shd_.base.bfl) != 0 &&
                                 core::sun_rule::baked_floor_usable(shd_.base.bfl)
                             ? 1.0f
                             : 0.0f;
      static float logged[4] = {-1, -1, -1, -1};  // meter: the floor each time its value or use changes
      if (!ws.on && std::memcmp(logged, shd_.base.bfl, sizeof logged) != 0) {
        std::memcpy(logged, shd_.base.bfl, sizeof logged);
        CORE_LOG("sun_map: baked floor %.0f %.0f %.0f of 255 (lightmap pages), %s", shd_.base.bfl[0] * 255.0f,
                 shd_.base.bfl[1] * 255.0f, shd_.base.bfl[2] * 255.0f,
                 shd_.base.bfl[3] > 0 ? "shadows shade to it" : "not used (none, too bright or off)");
      }
      ++shd_.serial;
    }
    return shd_;
  }
  // State reuse (F5.6h): what the last full prepare() depended on besides the states and textures (state_dirty_) and
  // transforms (xf_serial_). While all of it stands still, the next small triangle draw joins the batch without one.
  struct Reuse {
    bool ok = false;
    bool blend = false;  // a draw the water classifier may take, and did not: only such draws after classification
    uint32_t epoch = 0, xf = 0, params = 0, floor = 0, srv = 0, gs = 0;
    uint64_t shadow = 0;
    DWORD fvf = 0;
    bool span = false, share = false, off = false, fog = false;
    float fog_start = 0, fog_end = 0;
    Surface* z = nullptr;
    // counters the draw adds (the same as the draw it follows)
    uint32_t receiver = 0, in_span = 0, shadowed = 0, chr = 0, a2c = 0, fog_px = 0, gs_draw = 0;
    // Water run (F5.5i): the state is the water shader's with this class; the frame, and the counters a draw adds.
    bool water = false;
    WaterClass wc;
    uint64_t frame = 0;
    uint32_t planar = 0, no_mirror = 0, unfog = 0, waves = 0, plain = 0, rain = 0;
  } reuse_;
  bool reuse_water(DWORD fvf);
  Reuse reuse_key(DWORD fvf);
  bool reuse_state(DWORD fvf, bool strict = false);
  // What prepare() and track_state() read of the states and of a texture besides its view (F5.5ib5a).
  struct TexKind {
    bool has = false, soft = false;
    int fmt = 0;
    DWORD lod = 0;
    bool operator==(const TexKind& o) const { return has == o.has && soft == o.soft && fmt == o.fmt && lod == o.lod; }
  };
  static TexKind tex_kind(Surface* t) {
    TexKind k;
    if (t) k.has = true, k.soft = t->top()->soft(), k.fmt = static_cast<int>(t->fmt()), k.lod = t->top()->lod();
    return k;
  }
  DWORD keep_rs_[256], keep_tss_[3][32];
  TexKind keep_tex_[3];
  void keep_states() {
    std::memcpy(keep_rs_, rs_, sizeof keep_rs_);
    std::memcpy(keep_tss_, tss_, sizeof keep_tss_);
    for (int s = 0; s < 3; ++s) keep_tex_[s] = tex_kind(tex_[s]);
  }
  bool reuse_tex_ = false;  // reuse_state() bound other textures for this draw
  int reuse_chk_ = 0;       // check mode: 1 = nothing may change for this draw, 2 = only the textures
  bool refan_timed(const uint8_t* v, DWORD count) {
    const uint64_t t = fine_now();
    const bool r = refan(v, count);
    g_refan_ticks += fine_now() - t;
    return r;
  }
  struct Bound {  // bound state cache (prepare, F5.5 FPS): what this device last set on the context in this epoch
    uint32_t epoch = 0;
    bool valid = false;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11DepthStencilView* dsv = nullptr;
    D3D11_VIEWPORT vp = {};
    ID3D11InputLayout* il = nullptr;
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11BlendState* bs = nullptr;
    ID3D11DepthStencilState* ds = nullptr;
    UINT sref = 0;
    ID3D11RasterizerState* rs = nullptr;
    ID3D11Buffer *vscb = nullptr, *pscb = nullptr;
    ID3D11ShaderResourceView* srv[2] = {};
    ID3D11SamplerState* smp[2] = {};
  } bound_;
  core::reproject::Camera cam_ = {};  // camera cache (F5.5 FPS): key view/projection/viewport
  D3DMATRIX cam_key_view_ = {}, cam_key_proj_ = {};
  D3DVIEWPORT7 cam_key_vp_ = {};
  bool cam_valid_ = false;
  VsConst vs_last_ = {};
  PsConst ps_last_ = {};
  bool vs_valid_ = false, ps_valid_ = false;
  std::unordered_map<uint32_t, ComPtr<ID3D11BlendState>> blends_;
  std::unordered_map<uint64_t, ComPtr<ID3D11DepthStencilState>> depths_;
  std::unordered_map<uint32_t, ComPtr<ID3D11RasterizerState>> rasters_;
  std::unordered_map<uint32_t, ComPtr<ID3D11SamplerState>> samplers_;
  uint32_t epoch_ = 0;
  bool warned_lighting_ = false;
  std::unordered_map<uint64_t, bool> states_;  // state key -> covered
};

Device::Device(DirectDraw* dd, Surface* target) : dd_(dd), gpu_(dd->gpu()), target_(target) {
  g_live_dev = this;
  dd_->AddRef();
  target_->AddRef();
  rs_[D3DRENDERSTATE_TEXTUREPERSPECTIVE] = TRUE;
  rs_[D3DRENDERSTATE_ZENABLE] = target->attached_z() ? D3DZB_TRUE : D3DZB_FALSE;
  rs_[D3DRENDERSTATE_FILLMODE] = D3DFILL_SOLID;
  rs_[D3DRENDERSTATE_SHADEMODE] = D3DSHADE_GOURAUD;
  rs_[D3DRENDERSTATE_ZWRITEENABLE] = TRUE;
  rs_[D3DRENDERSTATE_LASTPIXEL] = TRUE;
  rs_[D3DRENDERSTATE_SRCBLEND] = D3DBLEND_ONE;
  rs_[D3DRENDERSTATE_DESTBLEND] = D3DBLEND_ZERO;
  rs_[D3DRENDERSTATE_CULLMODE] = D3DCULL_CCW;
  rs_[D3DRENDERSTATE_ZFUNC] = D3DCMP_LESSEQUAL;
  rs_[D3DRENDERSTATE_ALPHAFUNC] = D3DCMP_ALWAYS;
  rs_[D3DRENDERSTATE_FOGEND] = from_float(1.0f);
  rs_[D3DRENDERSTATE_FOGDENSITY] = from_float(1.0f);
  rs_[D3DRENDERSTATE_STENCILFAIL] = D3DSTENCILOP_KEEP;
  rs_[D3DRENDERSTATE_STENCILZFAIL] = D3DSTENCILOP_KEEP;
  rs_[D3DRENDERSTATE_STENCILPASS] = D3DSTENCILOP_KEEP;
  rs_[D3DRENDERSTATE_STENCILFUNC] = D3DCMP_ALWAYS;
  rs_[D3DRENDERSTATE_STENCILMASK] = 0xffffffff;
  rs_[D3DRENDERSTATE_STENCILWRITEMASK] = 0xffffffff;
  rs_[D3DRENDERSTATE_TEXTUREFACTOR] = 0xffffffff;
  rs_[D3DRENDERSTATE_CLIPPING] = TRUE;
  rs_[D3DRENDERSTATE_LIGHTING] = TRUE;
  rs_[D3DRENDERSTATE_COLORVERTEX] = TRUE;
  rs_[D3DRENDERSTATE_LOCALVIEWER] = TRUE;
  rs_[D3DRENDERSTATE_DIFFUSEMATERIALSOURCE] = D3DMCS_COLOR1;
  rs_[D3DRENDERSTATE_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
  for (DWORD s = 0; s < 8; ++s) {
    DWORD* t = tss_[s];
    t[D3DTSS_COLOROP] = s == 0 ? D3DTOP_MODULATE : D3DTOP_DISABLE;
    t[D3DTSS_COLORARG1] = D3DTA_TEXTURE;
    t[D3DTSS_COLORARG2] = D3DTA_CURRENT;
    t[D3DTSS_ALPHAOP] = s == 0 ? D3DTOP_SELECTARG1 : D3DTOP_DISABLE;
    t[D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
    t[D3DTSS_ALPHAARG2] = D3DTA_CURRENT;
    t[D3DTSS_TEXCOORDINDEX] = s;
    t[D3DTSS_ADDRESS] = t[D3DTSS_ADDRESSU] = t[D3DTSS_ADDRESSV] = D3DTADDRESS_WRAP;
    t[D3DTSS_MAGFILTER] = D3DTFG_POINT;
    t[D3DTSS_MINFILTER] = D3DTFN_POINT;
    t[D3DTSS_MIPFILTER] = D3DTFP_NONE;
    t[D3DTSS_MAXANISOTROPY] = 1;
  }
  vp_.dwWidth = static_cast<DWORD>(target->width());
  vp_.dwHeight = static_cast<DWORD>(target->height());
  vp_.dvMaxZ = 1;
}

Device::~Device() {
  if (g_live_dev == this) g_live_dev = nullptr;
  for (Surface*& t : tex_)
    if (t) t->Release();
  for (size_t i = 0; i < held_n_; ++i)
    for (Surface* t : held_[i].tex)
      if (t) t->Release();
  target_->Release();
  dd_->Release();
}

bool Device::init() {
  static const std::string src = std::string(kFilter2dHlsl) + kPsHlsl;
  ComPtr<ID3DBlob> ps = gpu_.compile(src.c_str(), "ps", "ps_4_0", nullptr);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_))) return false;
  const D3D_SHADER_MACRO a2c[] = {{"A2C", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_1", a2c);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_a2c_)))
    return false;
  const D3D_SHADER_MACRO sh[] = {{"SHADOW", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_0", sh);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_shadow_)))
    return false;
  const D3D_SHADER_MACRO ch[] = {{"SHADOW", "1"}, {"CHAR", "1"}, {"LAMP", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_0", ch);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_char_)))
    return false;
  const D3D_SHADER_MACRO cha[] = {{"SHADOW", "1"}, {"CHAR", "1"}, {"LAMP", "1"}, {"A2C", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_1", cha);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_char_a2c_)))
    return false;
  const D3D_SHADER_MACRO lm[] = {{"LAMP", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_0", lm);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_lamp_)))
    return false;
  const D3D_SHADER_MACRO lma[] = {{"LAMP", "1"}, {"A2C", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_1", lma);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_lamp_a2c_)))
    return false;
  const D3D_SHADER_MACRO wt[] = {{"WATER", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_0", wt);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_water_)))
    return false;
  const D3D_SHADER_MACRO wts[] = {{"WATER", "1"}, {"SHADOW", "1"}, {nullptr, nullptr}};
  ps = gpu_.compile(src.c_str(), "ps", "ps_4_0", wts);
  if (!ps || FAILED(gpu_.dev()->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_water_sh_)))
    return false;
  D3D11_BUFFER_DESC bd = {};
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.ByteWidth = (sizeof(WaterConst) + 15) & ~15u;
  if (FAILED(gpu_.dev()->CreateBuffer(&bd, nullptr, &wt_cb_))) return false;
  make_waves();
  bd.ByteWidth = (sizeof(VsConst) + 15) & ~15u;
  if (FAILED(gpu_.dev()->CreateBuffer(&bd, nullptr, &vs_cb_))) return false;
  bd.ByteWidth = (sizeof(ShConst) + 15) & ~15u;
  if (FAILED(gpu_.dev()->CreateBuffer(&bd, nullptr, &sh_cb_))) return false;
  bd.ByteWidth = (sizeof(PsConst) + 15) & ~15u;
  return SUCCEEDED(gpu_.dev()->CreateBuffer(&bd, nullptr, &ps_cb_));
}

STDMETHODIMP Device::QueryInterface(REFIID riid, void** out) {
  if (!out) return E_POINTER;
  if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirect3DDevice7)) {
    *out = static_cast<IDirect3DDevice7*>(this);
    AddRef();
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) Device::Release() {
  Guard g;
  const ULONG r = InterlockedDecrement(&ref_);
  if (r == 0) delete this;
  return r;
}

STDMETHODIMP Device::GetCaps(D3DDEVICEDESC7* desc) {
  if (!desc) return DDERR_INVALIDPARAMS;
  // The reference returns its T&L HAL description for any device (re/captures/ddcaps_gog.txt).
  reference_device_desc(desc, IID_IDirect3DTnLHalDevice, true);
  return D3D_OK;
}

STDMETHODIMP Device::EnumTextureFormats(LPD3DENUMPIXELFORMATSCALLBACK cb, void* ctx) {
  if (!cb) return DDERR_INVALIDPARAMS;
  for (DWORD i = 0; i < kTextureFormatCount; ++i) {
    DDPIXELFORMAT pf;
    reference_texture_format(i, &pf);
    if (cb(&pf, ctx) == D3DENUMRET_CANCEL) break;
  }
  return D3D_OK;
}

STDMETHODIMP Device::GetDirect3D(IDirect3D7** out) {
  if (!out) return DDERR_INVALIDPARAMS;
  dd_->AddRef();
  *out = dd_->d3d();
  return D3D_OK;
}

STDMETHODIMP Device::SetRenderTarget(IDirectDrawSurface7* s, DWORD) {
  if (s == target_) return D3D_OK;
  return unsupported("Device::SetRenderTarget(other surface)");
}

STDMETHODIMP Device::GetRenderTarget(IDirectDrawSurface7** out) {
  if (!out) return DDERR_INVALIDPARAMS;
  target_->AddRef();
  *out = target_;
  return D3D_OK;
}

STDMETHODIMP Device::Clear(DWORD count, D3DRECT* rects, DWORD flags, D3DCOLOR color, D3DVALUE z, DWORD stencil) {
  Guard g;
  off_sync();
  if (held_n_ && !gpu_.offscreen()) held_flush();
  if (gpu_.static_pass() >= 0) {  // static layer (F5.5): cleared once at its begin, the client's clears ignored
    gpu_.note_static_clear();
    return D3D_OK;
  }
  if (gpu_.offscreen()) {
    // Offscreen pass: the whole offscreen image and its Z (the client clears its own viewport square).
    ++(gpu_.mirror() ? gpu_.mirror_stats() : gpu_.off_stats()).clears;
    if (flags & D3DCLEAR_TARGET) {
      float c[4];
      color4(color, c);
      c[3] = 0;
      gpu_.ctx()->ClearRenderTargetView(gpu_.rtv(), c);
    }
    UINT f = 0;
    if (flags & D3DCLEAR_ZBUFFER) f |= D3D11_CLEAR_DEPTH;
    if (flags & D3DCLEAR_STENCIL) f |= D3D11_CLEAR_STENCIL;
    if (f && gpu_.offscreen_dsv()) gpu_.ctx()->ClearDepthStencilView(gpu_.offscreen_dsv(), f, z, static_cast<UINT8>(stencil));
    return D3D_OK;
  }
  const LONG vx = static_cast<LONG>(vp_.dwX), vy = static_cast<LONG>(vp_.dwY);
  const D3D11_RECT vr = {vx, vy, vx + static_cast<LONG>(vp_.dwWidth), vy + static_cast<LONG>(vp_.dwHeight)};
  D3D11_RECT list[16];
  UINT n = 0;
  if (!rects || !count) {
    list[n++] = vr;
  } else {
    for (DWORD i = 0; i < count && n < 16; ++i) {
      D3D11_RECT r = {rects[i].x1 > vr.left ? rects[i].x1 : vr.left, rects[i].y1 > vr.top ? rects[i].y1 : vr.top,
                      rects[i].x2 < vr.right ? rects[i].x2 : vr.right, rects[i].y2 < vr.bottom ? rects[i].y2 : vr.bottom};
      if (r.right > r.left && r.bottom > r.top) list[n++] = r;
    }
  }
  if ((flags & D3DCLEAR_TARGET) && n) {
    float c[4];
    color4(color, c);
    c[3] = 1;
    gpu_.before_gpu_write();
    D3D11_RECT pl[16];
    UINT pn = 0;
    for (UINT i = 0; i < n; ++i) {
      pl[pn] = gpu_.phys(list[i]);
      if (pl[pn].right > pl[pn].left && pl[pn].bottom > pl[pn].top) ++pn;
    }
    if (pn) gpu_.ctx()->ClearView(gpu_.rtv(), c, pl, pn);
  }
  Surface* zs = target_->attached_z();
  if ((flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) && zs && zs->dsv &&
      gpu_.depth_view(zs->fmt(), zs->width(), zs->height(), zs->dsv, zs->dsv_gen)) {
    const bool whole = n == 1 && list[0].left == 0 && list[0].top == 0 && list[0].right >= zs->width() &&
                       list[0].bottom >= zs->height();
    if (!whole) unsupported("Device::Clear(Z/stencil of part of the target): whole buffer cleared");
    UINT f = 0;
    if (flags & D3DCLEAR_ZBUFFER) f |= D3D11_CLEAR_DEPTH;
    if (flags & D3DCLEAR_STENCIL) f |= D3D11_CLEAR_STENCIL;
    hidden_before_depth_clear(gpu_);  // the kept draws are tested before their depth goes
    gpu_.ctx()->ClearDepthStencilView(zs->dsv.Get(), f, z, static_cast<UINT8>(stencil));
  }
  return D3D_OK;
}

STDMETHODIMP Device::SetTransform(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) {
  Guard g;
  if (!m) return DDERR_INVALIDPARAMS;
  off_sync();
  ++xf_serial_;
  switch (t) {
    case D3DTRANSFORMSTATE_WORLD: world_ = *m; break;
    case D3DTRANSFORMSTATE_VIEW: view_ = *m; break;
    case D3DTRANSFORMSTATE_PROJECTION:
      proj_ = *m;
      if (!gpu_.offscreen() && m->_34 > 0) g_game_p34 = m->_34;
      break;
    default: return unsupported("Device::SetTransform(other than world/view/projection)");
  }
  return D3D_OK;
}

STDMETHODIMP Device::GetTransform(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) {
  Guard g;
  if (!m) return DDERR_INVALIDPARAMS;
  off_sync();
  switch (t) {
    case D3DTRANSFORMSTATE_WORLD: *m = world_; break;
    case D3DTRANSFORMSTATE_VIEW: *m = view_; break;
    case D3DTRANSFORMSTATE_PROJECTION: *m = proj_; break;
    default: *m = identity(); break;
  }
  return D3D_OK;
}

STDMETHODIMP Device::MultiplyTransform(D3DTRANSFORMSTATETYPE t, D3DMATRIX* m) {
  Guard g;
  if (!m) return DDERR_INVALIDPARAMS;
  D3DMATRIX cur;
  GetTransform(t, &cur);
  D3DMATRIX r = multiply(*m, cur);
  return SetTransform(t, &r);
}

STDMETHODIMP Device::SetViewport(D3DVIEWPORT7* vp) {
  Guard g;
  if (!vp) return DDERR_INVALIDPARAMS;
  off_sync();
  ++xf_serial_;
  vp_ = *vp;
  return D3D_OK;
}

STDMETHODIMP Device::GetViewport(D3DVIEWPORT7* vp) {
  Guard g;
  if (!vp) return DDERR_INVALIDPARAMS;
  off_sync();
  *vp = vp_;
  return D3D_OK;
}

STDMETHODIMP Device::SetMaterial(D3DMATERIAL7* m) {
  if (!m) return DDERR_INVALIDPARAMS;
  material_ = *m;
  return D3D_OK;
}

STDMETHODIMP Device::GetMaterial(D3DMATERIAL7* m) {
  if (!m) return DDERR_INVALIDPARAMS;
  *m = material_;
  return D3D_OK;
}

STDMETHODIMP Device::SetLight(DWORD i, D3DLIGHT7* l) {
  if (!l || i >= 8) return DDERR_INVALIDPARAMS;
  lights_[i] = *l;
  return D3D_OK;
}

STDMETHODIMP Device::GetLight(DWORD i, D3DLIGHT7* l) {
  if (!l || i >= 8) return DDERR_INVALIDPARAMS;
  *l = lights_[i];
  return D3D_OK;
}

STDMETHODIMP Device::LightEnable(DWORD i, BOOL on) {
  if (i >= 8) return DDERR_INVALIDPARAMS;
  light_on_[i] = on;
  return D3D_OK;
}

STDMETHODIMP Device::GetLightEnable(DWORD i, BOOL* on) {
  if (!on || i >= 8) return DDERR_INVALIDPARAMS;
  *on = light_on_[i];
  return D3D_OK;
}

STDMETHODIMP Device::SetClipPlane(DWORD i, D3DVALUE* p) {
  if (!p || i >= 6) return DDERR_INVALIDPARAMS;
  std::memcpy(clip_planes_[i], p, sizeof(clip_planes_[i]));
  return D3D_OK;
}

STDMETHODIMP Device::GetClipPlane(DWORD i, D3DVALUE* p) {
  if (!p || i >= 6) return DDERR_INVALIDPARAMS;
  std::memcpy(p, clip_planes_[i], sizeof(clip_planes_[i]));
  return D3D_OK;
}

STDMETHODIMP Device::GetClipStatus(D3DCLIPSTATUS* s) {
  if (!s) return DDERR_INVALIDPARAMS;
  std::memset(s, 0, sizeof(*s));
  return D3D_OK;
}

STDMETHODIMP Device::SetRenderState(D3DRENDERSTATETYPE s, DWORD v) {
  Guard g;
  if (static_cast<DWORD>(s) >= 256) return DDERR_INVALIDPARAMS;
  if (rs_[s] != v) rs_[s] = v, state_dirty_ = other_dirty_ = true;
  if (s == D3DRENDERSTATE_COLORKEYENABLE && v) unsupported("Device::SetRenderState(COLORKEYENABLE on)");
  return D3D_OK;
}

STDMETHODIMP Device::GetRenderState(D3DRENDERSTATETYPE s, DWORD* v) {
  Guard g;
  if (!v || static_cast<DWORD>(s) >= 256) return DDERR_INVALIDPARAMS;
  *v = rs_[s];
  return D3D_OK;
}

STDMETHODIMP Device::GetTexture(DWORD stage, IDirectDrawSurface7** out) {
  Guard g;
  if (!out || stage >= 8) return DDERR_INVALIDPARAMS;
  *out = tex_[stage];
  if (tex_[stage]) tex_[stage]->AddRef();
  return D3D_OK;
}

STDMETHODIMP Device::SetTexture(DWORD stage, IDirectDrawSurface7* s) {
  Guard g;
  if (stage >= 8) return DDERR_INVALIDPARAMS;
  auto* t = static_cast<Surface*>(s);
  if (t == tex_[stage]) return D3D_OK;
  if (t) t->AddRef();
  if (tex_[stage]) tex_[stage]->Release();
  tex_[stage] = t;
  state_dirty_ = true;
  return D3D_OK;
}

STDMETHODIMP Device::GetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD* v) {
  Guard g;
  if (!v || stage >= 8 || static_cast<DWORD>(t) >= 32) return DDERR_INVALIDPARAMS;
  *v = tss_[stage][t];
  return D3D_OK;
}

STDMETHODIMP Device::SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE t, DWORD v) {
  Guard g;
  if (stage >= 8 || static_cast<DWORD>(t) >= 32) return DDERR_INVALIDPARAMS;
  if (tss_[stage][t] != v) tss_[stage][t] = v, state_dirty_ = other_dirty_ = true;
  if (t == D3DTSS_ADDRESS && (tss_[stage][D3DTSS_ADDRESSU] != v || tss_[stage][D3DTSS_ADDRESSV] != v)) {
    tss_[stage][D3DTSS_ADDRESSU] = tss_[stage][D3DTSS_ADDRESSV] = v;
    state_dirty_ = other_dirty_ = true;
  }
  return D3D_OK;
}

STDMETHODIMP Device::ValidateDevice(DWORD* passes) {
  if (passes) *passes = 1;
  return D3D_OK;
}

STDMETHODIMP Device::Load(IDirectDrawSurface7* dst_iface, POINT* at, IDirectDrawSurface7* src_iface, RECT* rect, DWORD) {
  Guard g;
  auto* dst = static_cast<Surface*>(dst_iface);
  auto* src = static_cast<Surface*>(src_iface);
  if (!dst || !src) return DDERR_INVALIDPARAMS;
  RECT r = rect ? *rect : RECT{0, 0, src->width(), src->height()};
  POINT p = at ? *at : POINT{0, 0};
  for (Surface *d = dst, *s = src; d && s; d = d->next_level(), s = s->next_level()) {
    RECT lr = r;
    if (lr.right <= lr.left) lr.right = lr.left + 1;
    if (lr.bottom <= lr.top) lr.bottom = lr.top + 1;
    const HRESULT hr = d->BltFast(static_cast<DWORD>(p.x), static_cast<DWORD>(p.y), s, &lr, 0);
    if (FAILED(hr)) return hr;
    r = RECT{r.left / 2, r.top / 2, r.right / 2, r.bottom / 2};
    p = POINT{p.x / 2, p.y / 2};
  }
  return D3D_OK;
}

const Device::Program* Device::program(DWORD fvf) {
  auto it = programs_.find(fvf);
  if (it != programs_.end()) return it->second.vs ? &it->second : nullptr;
  Program& p = programs_[fvf];
  const bool rhw = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW;
  const int tex = static_cast<int>((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
  char texcount[4];
  std::snprintf(texcount, sizeof(texcount), "%d", tex < 2 ? tex : 2);
  D3D_SHADER_MACRO defs[6] = {};
  int nd = 0;
  if (rhw) defs[nd++] = {"RHW", "1"};
  if (fvf & D3DFVF_DIFFUSE) defs[nd++] = {"DIFFUSE", "1"};
  if (fvf & D3DFVF_SPECULAR) defs[nd++] = {"SPECULAR", "1"};
  defs[nd++] = {"TEXCOUNT", texcount};
  if (fvf & kFvfLamp) defs[nd++] = {"LAMP", "1"};
  D3D11_INPUT_ELEMENT_DESC el[7];
  UINT n = 0, off = 0;
  el[n++] = {"POSITION", 0, rhw ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
             D3D11_INPUT_PER_VERTEX_DATA, 0};
  off = rhw ? 16 : 12;
  if (fvf & D3DFVF_NORMAL) off += 12;
  if (fvf & D3DFVF_RESERVED1) off += 4;
  if (fvf & D3DFVF_DIFFUSE) {
    el[n++] = {"COLOR", 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0, off, D3D11_INPUT_PER_VERTEX_DATA, 0};
    off += 4;
  }
  if (fvf & D3DFVF_SPECULAR) {
    el[n++] = {"COLOR", 1, DXGI_FORMAT_B8G8R8A8_UNORM, 0, off, D3D11_INPUT_PER_VERTEX_DATA, 0};
    off += 4;
  }
  for (int i = 0; i < tex && i < 2; ++i) {
    el[n++] = {"TEXCOORD", static_cast<UINT>(i), DXGI_FORMAT_R32G32_FLOAT, 0, off, D3D11_INPUT_PER_VERTEX_DATA, 0};
    off += 8;
  }
  if (fvf & kFvfLamp) {  // side vertex after the game's own fields (F5.6d2)
    const UINT at = static_cast<UINT>(fvf_stride(fvf & ~kFvfLamp));
    el[n++] = {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, at, D3D11_INPUT_PER_VERTEX_DATA, 0};
    el[n++] = {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, at + 16, D3D11_INPUT_PER_VERTEX_DATA, 0};
  }
  ComPtr<ID3DBlob> code = gpu_.compile(kVsHlsl, "vs", "vs_4_0", defs);
  if (!code) return nullptr;
  if (FAILED(gpu_.dev()->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &p.vs)) ||
      FAILED(gpu_.dev()->CreateInputLayout(el, n, code->GetBufferPointer(), code->GetBufferSize(), &p.layout))) {
    p.vs.Reset();
    CORE_LOG("render11: vertex program for FVF %08lx failed", fvf);
    return nullptr;
  }
  p.stride = fvf_stride(fvf);
  CORE_LOG("render11: vertex program for FVF %08lx (stride %d)", fvf, p.stride);
  return &p;
}

ID3D11BlendState* Device::blend_state(bool late_water) {
  const bool on = late_water || rs_[D3DRENDERSTATE_ALPHABLENDENABLE] != 0;
  DWORD src = rs_[D3DRENDERSTATE_SRCBLEND], dst = rs_[D3DRENDERSTATE_DESTBLEND];
  if (late_water) src = D3DBLEND_SRCALPHA, dst = D3DBLEND_INVSRCALPHA;
  if (src == D3DBLEND_BOTHSRCALPHA) src = D3DBLEND_SRCALPHA, dst = D3DBLEND_INVSRCALPHA;
  else if (src == D3DBLEND_BOTHINVSRCALPHA) src = D3DBLEND_INVSRCALPHA, dst = D3DBLEND_SRCALPHA;
  const uint32_t key = on ? (1u | ((src & 31) << 1) | ((dst & 31) << 6)) : 0;
  auto& slot = blends_[key];
  if (!slot) {
    D3D11_BLEND_DESC bd = {};
    D3D11_RENDER_TARGET_BLEND_DESC& rt = bd.RenderTarget[0];
    rt.BlendEnable = on;
    rt.SrcBlend = blend(src, false);
    rt.DestBlend = blend(dst, false);
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = blend(src, true);
    rt.DestBlendAlpha = blend(dst, true);
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    // The back buffer is X8R8G8B8: its alpha stays 1.
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    gpu_.dev()->CreateBlendState(&bd, &slot);
  }
  return slot.Get();
}

ID3D11DepthStencilState* Device::depth_state(bool has_depth, bool force_write, bool late_water) {
  const bool z = has_depth && rs_[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE;
  const bool zw = z && !late_water && (force_write || rs_[D3DRENDERSTATE_ZWRITEENABLE] != 0);
  const bool st = has_depth && rs_[D3DRENDERSTATE_STENCILENABLE] != 0;
  uint64_t key = (z ? 1 : 0) | (zw ? 2 : 0) | (st ? 4 : 0) | (static_cast<uint64_t>(rs_[D3DRENDERSTATE_ZFUNC] & 15) << 3);
  if (st) {
    key |= static_cast<uint64_t>(rs_[D3DRENDERSTATE_STENCILFUNC] & 15) << 7;
    key |= static_cast<uint64_t>(rs_[D3DRENDERSTATE_STENCILFAIL] & 15) << 11;
    key |= static_cast<uint64_t>(rs_[D3DRENDERSTATE_STENCILZFAIL] & 15) << 15;
    key |= static_cast<uint64_t>(rs_[D3DRENDERSTATE_STENCILPASS] & 15) << 19;
    key |= static_cast<uint64_t>(rs_[D3DRENDERSTATE_STENCILMASK] & 255) << 23;
    key |= static_cast<uint64_t>(rs_[D3DRENDERSTATE_STENCILWRITEMASK] & 255) << 31;
  }
  auto& slot = depths_[key];
  if (!slot) {
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = z;
    dd.DepthWriteMask = zw ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = cmp(rs_[D3DRENDERSTATE_ZFUNC]);
    dd.StencilEnable = st;
    dd.StencilReadMask = static_cast<UINT8>(rs_[D3DRENDERSTATE_STENCILMASK]);
    dd.StencilWriteMask = static_cast<UINT8>(rs_[D3DRENDERSTATE_STENCILWRITEMASK]);
    dd.FrontFace.StencilFunc = cmp(rs_[D3DRENDERSTATE_STENCILFUNC]);
    dd.FrontFace.StencilFailOp = stencil_op(rs_[D3DRENDERSTATE_STENCILFAIL]);
    dd.FrontFace.StencilDepthFailOp = stencil_op(rs_[D3DRENDERSTATE_STENCILZFAIL]);
    dd.FrontFace.StencilPassOp = stencil_op(rs_[D3DRENDERSTATE_STENCILPASS]);
    dd.BackFace = dd.FrontFace;
    gpu_.dev()->CreateDepthStencilState(&dd, &slot);
  }
  return slot.Get();
}

ID3D11RasterizerState* Device::raster_state(bool rhw, bool no_cull) {
  const DWORD cull = no_cull ? D3DCULL_NONE : rs_[D3DRENDERSTATE_CULLMODE];
  const bool wire = rs_[D3DRENDERSTATE_FILLMODE] == D3DFILL_WIREFRAME;
  const uint32_t key = (cull & 3) | (wire ? 4 : 0) | (rhw ? 8 : 0);
  auto& slot = rasters_[key];
  if (!slot) {
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = wire ? D3D11_FILL_WIREFRAME : D3D11_FILL_SOLID;
    // D3D7 CCW culls counter-clockwise triangles; D3D11 front faces are clockwise here.
    rd.CullMode = cull == D3DCULL_CCW ? D3D11_CULL_BACK : cull == D3DCULL_CW ? D3D11_CULL_FRONT : D3D11_CULL_NONE;
    rd.DepthClipEnable = !rhw;
    gpu_.dev()->CreateRasterizerState(&rd, &slot);
  }
  return slot.Get();
}

ID3D11SamplerState* Device::sampler(int stage, Surface* tex) {
  const DWORD* t = tss_[stage];
  bool mag = t[D3DTSS_MAGFILTER] != D3DTFG_POINT;
  bool min = t[D3DTSS_MINFILTER] != D3DTFN_POINT;
  const DWORD mip = t[D3DTSS_MIPFILTER];
  DWORD lod = t[D3DTSS_MAXMIPLEVEL];
  if (tex && tex->top()->lod() > lod) lod = tex->top()->lod();
  const Options& o = dd_->options();
  const bool wrapper = o.wrapper_sampling;
  if (wrapper) lod = 0;
  // Filter options (D69) unless an A/B mode asks for the client's or the wrapper's sampling.
  enum { kAsked, kPoint, kAniso, kUiLinear } mode = kAsked;
  if (!o.as_asked && !wrapper) {
    bool f3d = false, fui = false;
    get_filters(&f3d, &fui);
    if (g_2d) mode = fui ? kUiLinear : kPoint;
    else mode = !f3d ? kPoint : (min ? kAniso : kAsked);
    // Soft textures (lightmaps, D70): as the client asks while 3D is point, or point when turned off.
    // Translucent effects (D72): blended, Z tested, no Z write.
    const bool effect = soft_translucent() && rs_[D3DRENDERSTATE_ALPHABLENDENABLE] && rs_[D3DRENDERSTATE_ZENABLE] &&
                        !rs_[D3DRENDERSTATE_ZWRITEENABLE];
    if (!g_2d && ((tex && tex->top()->soft()) || effect))
      mode = !soft_filter() ? kPoint : (mode == kPoint ? kAsked : mode);
  }
  if (mode == kPoint) mag = min = false;
  if (mode == kUiLinear) mag = min = true;
  const uint32_t key = (mag ? 1 : 0) | (min ? 2 : 0) | ((mip & 3) << 2) | ((t[D3DTSS_ADDRESSU] & 7) << 4) |
                       ((t[D3DTSS_ADDRESSV] & 7) << 7) | ((lod & 15) << 10) | (wrapper ? 1u << 14 : 0) |
                       (static_cast<uint32_t>(mode) << 15);
  auto& slot = samplers_[key];
  if (!slot) {
    D3D11_SAMPLER_DESC sd = {};
    const bool mip_linear = mip == D3DTFP_LINEAR;
    sd.Filter = static_cast<D3D11_FILTER>((min ? 0x10 : 0) | (mag ? 0x4 : 0) | (mip_linear ? 0x1 : 0));
    sd.AddressU = address(t[D3DTSS_ADDRESSU]);
    sd.AddressV = address(t[D3DTSS_ADDRESSV]);
    sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxAnisotropy = 1;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MinLOD = static_cast<float>(lod);
    sd.MaxLOD = (mip == D3DTFP_NONE || mip == 0) ? static_cast<float>(lod) : D3D11_FLOAT32_MAX;
    if (mode == kAniso) {
      // Anisotropic implies linear mips; a client that asks for no mip filter still gets only its top level.
      sd.Filter = D3D11_FILTER_ANISOTROPIC;
      sd.MaxAnisotropy = 16;
    }
    if (mode == kUiLinear) {
      // 2D art is drawn as separate tiles: wrapping would pull the opposite edge into each tile's border.
      sd.AddressU = sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    }
    if (wrapper) {
      // GOG wrapper (trace s1): MINFILTER ANISOTROPIC + MAXANISOTROPY 16 when minification is linear,
      // MIPFILTER NONE always: only the top level is sampled.
      if (min) {
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.MaxAnisotropy = 16;
      }
      sd.MinLOD = sd.MaxLOD = 0.0f;
    }
    gpu_.dev()->CreateSamplerState(&sd, &slot);
  }
  return slot.Get();
}

// cam_ = the camera of the current view, projection and viewport (made again only when one of them changed).
void Device::sync_camera() {
  const bool xf_new = xf_seen_ != xf_serial_;
  xf_seen_ = xf_serial_;
  if (cam_valid_ && !(xf_new && (std::memcmp(&view_, &cam_key_view_, sizeof view_) != 0 ||
                                 std::memcmp(&proj_, &cam_key_proj_, sizeof proj_) != 0 ||
                                 std::memcmp(&vp_, &cam_key_vp_, sizeof vp_) != 0)))
    return;
  cam_ = core::reproject::make(&view_._11, &proj_._11, vp_.dwX, vp_.dwY, vp_.dwWidth, vp_.dwHeight);
  cam_key_view_ = view_, cam_key_proj_ = proj_, cam_key_vp_ = vp_;
  cam_valid_ = g_bind_cache;
  ++cam_serial_;
}

// The lamp set table on the GPU holds this frame's rows (appended rows only: draws waiting in a batch read rows already
// there, unchanged); false: no buffer (lamps per pixel off).
bool Device::lamp_upload() {
  if (!lamp_buf_) {
    D3D11_BUFFER_DESC bd = {};
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = sizeof(core::lamp_light::Set);
    bd.ByteWidth = bd.StructureByteStride * kLampSetsMax;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
    vd.Format = DXGI_FORMAT_UNKNOWN;
    vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    vd.Buffer.NumElements = kLampSetsMax;
    if (FAILED(gpu_.dev()->CreateBuffer(&bd, nullptr, &lamp_buf_)) ||
        FAILED(gpu_.dev()->CreateShaderResourceView(lamp_buf_.Get(), &vd, &lamp_srv_))) {
      lamp_buf_.Reset(), lamp_srv_.Reset();
      g_lamps = false;
      CORE_LOG("render11: lamp set buffer not created: map lamps per pixel off");
      return false;
    }
  }
  if (lamp_up_frame_ != g_lamp_frame) lamp_up_frame_ = g_lamp_frame, lamp_up_ = 0;
  const uint32_t n = static_cast<uint32_t>(g_lamp_sets.size());
  if (n > lamp_up_) {
    const UINT sz = sizeof(core::lamp_light::Set);
    D3D11_BOX box = {lamp_up_ * sz, 0, 0, n * sz, 1, 1};
    gpu_.ctx()->UpdateSubresource(lamp_buf_.Get(), 0, &box, g_lamp_sets.data() + lamp_up_, 0, 0);
    ++g_lamp_stats.uploads;
    lamp_up_ = n;
  }
  return true;
}

const uint8_t* Device::lamp_vertices(DWORD& fvf, const uint8_t* v, DWORD count) {
  const size_t st = static_cast<size_t>(fvf_stride(fvf));
  DWORD found = 0;
  for (DWORD i = 0; i < count && !found; ++i) found += g_lamp_store->get(v + st * i) != nullptr;
  if (!found) return v;
  if (!lamp_upload()) return v;
  lamp_upload();
  const size_t ost = st + sizeof(core::lamp_light::Side);
  lamp_v_.resize(ost * count);
  DWORD with = 0;
  static const core::lamp_light::Side none = {{0, 0, 0}, -1.0f, {0, 0, 0}, 0};  // weight 0
  for (DWORD i = 0; i < count; ++i) {
    const uint8_t* src = v + st * i;
    uint8_t* d = lamp_v_.data() + ost * i;
    std::memcpy(d, src, st);
    const core::lamp_light::Side* sd = g_lamp_store->get(src);
    if (sd && !(sd->set >= 0 && sd->set < static_cast<float>(lamp_up_))) sd = nullptr;
    std::memcpy(d + st, sd ? sd : &none, sizeof none);
    with += sd != nullptr;
  }
  ++g_lamp_stats.draws;
  g_lamp_stats.verts += with;
  g_lamp_stats.plain_verts += count - with;
  fvf |= kFvfLamp;
  return lamp_v_.data();
}

bool Device::prepare(DWORD fvf) {
  uint64_t pt = fine_now();
  auto stage = [&pt](int i) {
    const uint64_t n = fine_now();
    g_prep_ticks[i] += n - pt;
    pt = n;
  };
  const Program* p = program(fvf);
  if (!p) return false;
  Gpu::Ctx& c = gpu_.ctx_ref();  // sends the waiting batch at the first change, not before (F5.6h)
  const bool rhw = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW;
  if (!rhw && rs_[D3DRENDERSTATE_LIGHTING] && !warned_lighting_) {
    warned_lighting_ = true;
    unsupported("Device draw with LIGHTING on (vertex colors used unlit)");
  }
  if (epoch_ != gpu_.epoch()) {
    epoch_ = gpu_.epoch();
    vs_valid_ = ps_valid_ = false;
  }
  off_sync();
  const bool off = gpu_.offscreen();
  Surface* zs = target_->attached_z();
  ID3D11DepthStencilView* dsv = nullptr;
  if (off) {
    dsv = zs ? gpu_.offscreen_dsv() : nullptr;  // own Z when the game target has one
  } else {
    dsv = zs ? gpu_.depth_view(zs->fmt(), zs->width(), zs->height(), zs->dsv, zs->dsv_gen) : nullptr;
    gpu_.before_gpu_write();
  }
  // Water (F5.7b1): the frame copy before this frame's first water draw; its own passes bump the epoch (below).
  ID3D11ShaderResourceView* wsrv[2] = {};
  if (water_draw_ && (off || !dsv || !gpu_.water_capture(dsv, wsrv))) {
    water_draw_ = false;
    ++Gpu::water_counters().no_camera;
  }
  // Opaque water drawn late (F5.7b2b): blended, no Z write; the rest of its state (receiver, light) is the client's.
  const bool late_water = held_now_ && water_draw_;
  // Bound state cache (F5.5 FPS, [Debug] BindCache): a context call is skipped when it would set what is bound
  // already. Every Gpu path that sets context state bumps its epoch, which empties the cache.
  if (!g_bind_cache || bound_.epoch != gpu_.epoch()) {
    bound_ = Bound{};
    bound_.epoch = gpu_.epoch();
  }
  ID3D11RenderTargetView* rtv = gpu_.rtv();
  if (!bound_.valid || rtv != bound_.rtv || dsv != bound_.dsv) {
    c->OMSetRenderTargets(1, &rtv, dsv);
    g_chg |= kChgOther;
    bound_.rtv = rtv, bound_.dsv = dsv;
  }
  // Logical viewport scaled to the render target (F3.4a); the vertex shader keeps logical coordinates.
  const D3D11_VIEWPORT v = gpu_.viewport(static_cast<float>(vp_.dwX), static_cast<float>(vp_.dwY),
                                         static_cast<float>(vp_.dwWidth), static_cast<float>(vp_.dwHeight), 0.0f, 1.0f);
  if (!bound_.valid || std::memcmp(&v, &bound_.vp, sizeof v) != 0) {
    c->RSSetViewports(1, &v);
    g_chg |= kChgOther;
    bound_.vp = v;
  }
  if (!bound_.valid || p->layout.Get() != bound_.il) c->IASetInputLayout(bound_.il = p->layout.Get()), g_chg |= kChgOther;
  if (!bound_.valid || p->vs.Get() != bound_.vs) c->VSSetShader(bound_.vs = p->vs.Get(), nullptr, 0);
  // MSAA: alpha-tested 3D draws test every sample (D75); the 2D span stays pixel-exact (D74).
  const bool a2c = !off && gpu_.samples() > 1 && rs_[D3DRENDERSTATE_ALPHATESTENABLE] && !(rhw && g_2d);
  if (a2c) ++counters().a2c_draws;
  ID3D11PixelShader* ps_main = a2c ? ps_a2c_.Get() : ps_.Get();  // set below (receivers and characters differ)
  if ((fvf & kFvfLamp) && lamp_srv_) {  // map lamps per pixel (F5.6d2); a character draw takes ps_char_ (LAMP too)
    ps_main = a2c ? ps_lamp_a2c_.Get() : ps_lamp_.Get();
    ID3D11ShaderResourceView* ls = lamp_srv_.Get();
    gpu_.ctx()->PSSetShaderResources(15, 1, &ls);
    lamp_shadow_bind(c);  // lamp shadows on models (F5.6j2a)
  }
  g_last_a2c = a2c, g_last_off = off;
  ID3D11BlendState* bs = blend_state(late_water);
  if (!bound_.valid || bs != bound_.bs) c->OMSetBlendState(bound_.bs = bs, nullptr, 0xffffffff), g_chg |= kChgState;
  // Static layer (F5.5): every draw writes depth; blended ones (tree leaves, lamp glass: Z write off, run f55_view9)
  // are cut at half alpha below instead of blended.
  ID3D11DepthStencilState* dss = depth_state(dsv != nullptr, gpu_.static_pass() >= 0, late_water);
  const UINT sref = rs_[D3DRENDERSTATE_STENCILREF] & 255;
  if (!bound_.valid || dss != bound_.ds || sref != bound_.sref) {
    c->OMSetDepthStencilState(dss, sref);
    g_chg |= kChgState;
    bound_.ds = dss, bound_.sref = sref;
  }
  ID3D11RasterizerState* rst = raster_state(rhw, gpu_.static_pass() >= 0);
  if (!bound_.valid || rst != bound_.rs) c->RSSetState(bound_.rs = rst), g_chg |= kChgState;

  VsConst vc = {};
  vc.wvp = rhw ? identity() : multiply(multiply(world_, view_), proj_);
  const float w = vp_.dwWidth ? static_cast<float>(vp_.dwWidth) : 1.0f;
  const float h = vp_.dwHeight ? static_cast<float>(vp_.dwHeight) : 1.0f;
  vc.vp[0] = static_cast<float>(vp_.dwX);
  vc.vp[1] = static_cast<float>(vp_.dwY);
  vc.vp[2] = 2.0f / w;
  vc.vp[3] = 2.0f / h;
  vc.vp2[0] = 1.0f / w;
  vc.vp2[1] = 1.0f / h;
  vc.vp2[2] = vp_.dvMinZ;
  vc.vp2[3] = vp_.dvMaxZ;
  // D3D7 puts pixel centers on integer coordinates: +0.5 on D3D11. The GOG wrapper shows Z-tested geometry
  // half a pixel up-left of that (F3.3a A/B); wrapper_offset copies it for comparisons. Its edges that fall
  // exactly on a sample point go to the polygon down-right of them: one 1/256 snap step (D3D11 rasterizer
  // precision) more than half a pixel reproduces that (F3.3b pick meter).
  const bool z_on = rs_[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && dsv != nullptr;
  vc.off[0] = vc.off[1] = (dd_->options().wrapper_offset && z_on) ? kWrapperOffset : 0.5f;
  // Scaled target: the client's 2D (set_2d) goes on the logical pixel grid; clients place 2D tiles at
  // integer positions (minus a small bias), which the half-pixel rule would move k/2 target pixels.
  if (rhw && g_2d && gpu_.scaled()) vc.off[0] = vc.off[1] = 0.0f;
  // The client clips its 3D to [0, size - 0.1]. With more than one sample per logical pixel the half-pixel rule left
  // a strip of clear color along the top and left: no offset, and the last 0.1 is stretched to the border (F3.5b).
  vc.off[2] = vc.off[3] = 1.0f;
  if (rhw && !g_2d && (!off || gpu_.mirror()) && edge_fill()) {
    vc.off[0] = vc.off[1] = 0.0f;
    if (w > 1.0f && h > 1.0f) vc.off[2] = w / (w - kClientClip), vc.off[3] = h / (h - kClientClip);
  }
  // World-space draws in the mirror pass (F5.7h2a2 GPU mirror) land where the client's pre-transformed vertices would:
  // its 3D fills [0, size - 0.1] (vertex shader: ndc scaled by off.zw from the -1 / +1 corner), then the same offset
  // or stretch as above (edge fill: offset 0, stretched back to the full size = scale 1).
  if (!rhw && !g_2d && gpu_.mirror() && w > 1.0f && h > 1.0f) {
    if (edge_fill()) {
      vc.off[0] = vc.off[1] = 0.0f;
    } else {
      vc.off[2] = (w - kClientClip) / w, vc.off[3] = (h - kClientClip) / h;
    }
  }
  off_ = vc.off[0];
  bool grid = false;
  // Shadow receiver (F5.3b2, D161): the lightmap pass of the game image (a soft texture bound, opaque, Z written);
  // inside the client's receiver span (F5.3b5, D173) any opaque Z-written draw.
  stage(0);
  const ShadowParams& shp = Gpu::shadow_params();
  bool receiver = false, light_pass = false;
  smooth_draw_ = false;
  ID3D11ShaderResourceView* shsrv[9] = {};  // character, world, uncut world (tiles); static props, static world; old copy
  int sh_kind = 0;                           // 1 receiver, 2 character with tiles, 3 character without (ShData)
  float view_flag = 0;  // shadow-only view: flt.w for draws that are not receivers with a map
  if (shp.on && rhw && z_on && !g_2d && !off && rs_[D3DRENDERSTATE_ZWRITEENABLE] &&
      !rs_[D3DRENDERSTATE_ALPHABLENDENABLE] &&
      (g_receiver_span || (tex_[0] && tex_[0]->top()->soft()) || (tex_[1] && tex_[1]->top()->soft()))) {
    ++Gpu::shadow_counters().receiver_draws;
    if (g_receiver_span) ++Gpu::shadow_counters().span_draws;
    const ShData& d = shadow_data(shp);
    std::memcpy(shsrv, d.srv, sizeof shsrv);
    receiver = d.map || d.stat || d.ws.on || gpu_.lamp_tiles() > 0 || gpu_.lamp_cubes() > 0;  // world sun (F5.6b2): every receiver; lamps (F5.6j2a)
    smooth_draw_ = d.ws.on && d.ws.smooth && (fvf & D3DFVF_SPECULAR) && !share_draw_;
    light_pass = core::sun_rule::sun_light_pass(tex_[0] && tex_[0]->top()->soft(), tex_[1] && tex_[1]->top()->soft());
    if (receiver) sh_kind = 1;
    if (!receiver && shp.view) view_flag = -2;
  }
  // World shadows on characters (F5.3c2): any game-image 3D draw whose vertices carry a sun share, when the map has
  // its uncut layer.
  bool chr = false;
  if (shp.on && shp.chars && share_draw_ && rhw && !g_2d && !off && !receiver) {
    const ShData& d = shadow_data(shp);
    std::memcpy(shsrv, d.srv, sizeof shsrv);
    const bool tiles = d.uncut;
    if (!tiles) shsrv[0] = shsrv[1] = shsrv[2] = nullptr;  // and sdp[2] = 0 (kind 3)
    chr = tiles || d.stat;
    if (chr) sh_kind = tiles ? 2 : 3;
    if (chr) ++Gpu::shadow_counters().char_draws;
  }
  if (shp.on && shp.view && rhw && z_on && !g_2d && !off && rs_[D3DRENDERSTATE_ALPHABLENDENABLE] &&
      rs_[D3DRENDERSTATE_SRCBLEND] == D3DBLEND_ZERO && rs_[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_SRCCOLOR)
    view_flag = -1;  // the world's color multiply pass (rendering.md): left out
  // Bind cache (F5.5 FPS): with shadows on, every game-image 3D draw gets the camera (cached per view/projection/
  // viewport), so the vertex constants stay the same between receivers and other draws (o.world is read only by the
  // receiver and grid shaders).
  const bool all_cam = g_bind_cache && shp.on && rhw && !g_2d && !off && z_on;
  fog_kind_ = -1;
  if (fog_radial() && rhw && z_on && !g_2d && !off && (fvf & D3DFVF_SPECULAR) && rs_[D3DRENDERSTATE_FOGENABLE] &&
      rs_[D3DRENDERSTATE_FOGTABLEMODE] == D3DFOG_NONE) {
    const bool mult = rs_[D3DRENDERSTATE_ALPHABLENDENABLE] && rs_[D3DRENDERSTATE_SRCBLEND] == D3DBLEND_ZERO &&
                      rs_[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_SRCCOLOR;
    fog_kind_ = water_draw_ ? 2
                : mult      ? 1
                : g_receiver_span || (tex_[0] && tex_[0]->top()->soft()) || (tex_[1] && tex_[1]->top()->soft()) ? 0
                                                                                                                : 3;
  }
  bool fog_px = fog_kind_ >= 0 && fog_kind_ < 3;
  // Party light (F5.6d3): the world's light pass and one-pass surfaces (opaque, Z written, a soft texture bound or in
  // the receiver span), as the shadow receivers but with shadows on or off.
  int party_kind = 0;
  if (rhw && z_on && !g_2d && !off && gpu_.static_pass() < 0 && rs_[D3DRENDERSTATE_ZWRITEENABLE] &&
      !rs_[D3DRENDERSTATE_ALPHABLENDENABLE]) {
    const bool s0 = tex_[0] && tex_[0]->top()->soft(), s1 = tex_[1] && tex_[1]->top()->soft();
    // Vertex-lit world polygons (no lightmap: the object renderer draws them with the vertex color, sun_indoor.md;
    // the cave's VisBSP, F5.6d3 session 2) are lit too, as one-pass surfaces (class 3); models are not (their lamp
    // copies carry the party light already).
    const bool vlit = !(g_receiver_span || s0 || s1) && (fvf & D3DFVF_DIFFUSE) && !(fvf & kFvfLamp);
    if (g_receiver_span || s0 || s1 || vlit) {
      const LONG ser = g_party_serial;
      if (ser != party_serial_) {
        AcquireSRWLockShared(&g_party_lock);
        party_ = g_party;
        ReleaseSRWLockShared(&g_party_lock);
        party_serial_ = ser;
      }
      if (party_.on && party_.radius > 0) party_kind = vlit ? 3 : core::sun_rule::sun_light_pass(s0, s1) ? 1 : 2;
    }
  }
  last_party_ = party_kind, last_span_ = g_receiver_span, last_lamp_ = (fvf & kFvfLamp) != 0;
  const bool mir = gpu_.mirror() && rhw && !g_2d && z_on;  // sky (Z off) is never clipped
  bool mir_cam = false;
  if ((g_world_grid > 0 || receiver || chr || all_cam || water_draw_ || mir || fog_px || party_kind > 0 ||
       (g_fogc_every && fog_kind_ >= 0)) && rhw && !g_2d &&
      (z_on || chr || mir)) {
    sync_camera();
    const core::reproject::Camera& cam = cam_;
    receiver = receiver && cam.ok;
    smooth_draw_ = smooth_draw_ && receiver;
    chr = chr && cam.ok;
    fog_px = fog_px && cam.ok;
    if (!cam.ok) party_kind = 0;
    if (cam.ok) {
      float* m = &vc.vinv._11;
      for (int k = 0; k < 16; ++k) m[k] = static_cast<float>(cam.inv_view[k]);
      vc.rk[0] = static_cast<float>(core::reproject::kx(cam));
      vc.rk[1] = static_cast<float>(cam.p31 / cam.p11);
      vc.rk[2] = static_cast<float>(core::reproject::ky(cam));
      vc.rk[3] = static_cast<float>(cam.p32 / cam.p22);
      grid = g_world_grid > 0;
      mir_cam = mir;
    }
  }
  // World-space draws in the mirror pass (F5.7h2a2 GPU mirror): o.world is the vertex itself, no camera needed.
  if (!rhw && gpu_.mirror() && !g_2d && z_on) mir_cam = true;
  if (gpu_.static_pass() >= 0 && rhw) {
    // Static layer (F5.5, D203): the client's transform maps its camera rect; every vertex is rebuilt in world
    // space with that camera and placed by the cascade's orthographic matrix.
    const float* r = gpu_.static_draw_rect();
    const core::reproject::Camera cam = core::reproject::make(&view_._11, &proj_._11, r[0], r[1], r[2], r[3]);
    if (cam.ok) {
      vc.vp[0] = r[0], vc.vp[1] = r[1];
      vc.vp[2] = 2.0f / r[2], vc.vp[3] = 2.0f / r[3];
      float* m = &vc.vinv._11;
      for (int k = 0; k < 16; ++k) m[k] = static_cast<float>(cam.inv_view[k]);
      vc.rk[0] = static_cast<float>(core::reproject::kx(cam));
      vc.rk[1] = static_cast<float>(cam.p31 / cam.p11);
      vc.rk[2] = static_cast<float>(core::reproject::ky(cam));
      vc.rk[3] = static_cast<float>(cam.p32 / cam.p22);
      std::memcpy(vc.lvp, gpu_.static_draw_vp(), sizeof vc.lvp);
      vc.lmode[0] = 1.0f;
    } else {
      vc.lmode[0] = 1.0f;  // no usable camera: nothing lands in the layer (all vertices outside the clip box)
      vc.lvp[15] = 1.0f, vc.lvp[12] = 4.0f;
    }
  }
  // World normals on the GPU: while the world sun is smooth the geometry shader stays bound for every draw (it passes
  // through all but the smooth ones, flt.y = 2), so only Gpu paths of its own unbind it (gs_gen).
  const WorldSun& gws = Gpu::world_sun();
  const bool gs_on = g_wn_gpu && shp.on && gws.on && gws.smooth && wn_gpu_bind(c);
  gs_draw_ = smooth_draw_ && gs_on;
  if (!gs_on && gs_cur_) {
    if (gs_seen_gen_ == gpu_.gs_gen()) c->GSSetShader(nullptr, nullptr, 0);
    gs_cur_ = nullptr;
  }
  stage(1);
  if (!vs_valid_ || std::memcmp(&vc, &vs_last_, sizeof(vc)) != 0) {
    g_chg |= kChgVs;
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(c->Map(vs_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
      std::memcpy(m.pData, &vc, sizeof(vc));
      c->Unmap(vs_cb_.Get(), 0);
      vs_last_ = vc;
      vs_valid_ = true;
    }
  }
  ID3D11Buffer* vb = vs_cb_.Get();
  if (!bound_.valid || vb != bound_.vscb) c->VSSetConstantBuffers(0, 1, &(bound_.vscb = vb));

  stage(2);
  PsConst pc = {};
  ID3D11ShaderResourceView* srv[2] = {};
  ID3D11SamplerState* smp[2] = {};
  for (int s = 0; s < 2; ++s) {
    const DWORD* t = tss_[s];
    pc.cop[s][0] = static_cast<int>(t[D3DTSS_COLOROP]);
    pc.cop[s][1] = static_cast<int>(t[D3DTSS_COLORARG1]);
    pc.cop[s][2] = static_cast<int>(t[D3DTSS_COLORARG2]);
    pc.cop[s][3] = static_cast<int>(t[D3DTSS_TEXCOORDINDEX] & 1);
    pc.aop[s][0] = static_cast<int>(t[D3DTSS_ALPHAOP]);
    pc.aop[s][1] = static_cast<int>(t[D3DTSS_ALPHAARG1]);
    pc.aop[s][2] = static_cast<int>(t[D3DTSS_ALPHAARG2]);
    if (tex_[s] && t[D3DTSS_COLOROP] != D3DTOP_DISABLE) srv[s] = tex_[s]->texture_view();
    pc.aop[s][3] = srv[s] ? 1 : 0;
    smp[s] = sampler(s, tex_[s]);
  }
  if (g_2d && srv[0] && !dd_->options().as_asked && !dd_->options().wrapper_sampling) {
    const int ui = static_cast<int>(ui_filter());
    if (ui != 0) pc.flt[0] = static_cast<float>(ui);
    if (ui != 0 && uv_rect_) {
      pc.flt[1] = 1.0f;
      std::memcpy(pc.uvc, uv_box_, sizeof uv_box_);
    }
  }
  if (grid) pc.flt[2] = g_world_grid;
  if (mir_cam) pc.mclip[0] = 1.0f, pc.mclip[1] = gpu_.mirror_plane();
  if (party_kind > 0) {
    for (int k = 0; k < 3; ++k) pc.plp[k] = static_cast<float>(cam_.inv_view[12 + k]), pc.plc[k] = party_.color[k];
    pc.plp[1] -= party_.drop;
    pc.plp[3] = 1.0f / (party_.radius * party_.radius);
    pc.plc[3] = party_.atten;
    pc.plk[0] = static_cast<float>(party_kind == 3 ? 2 : party_kind);
    pc.plk[1] = party_.nshare;
    ++(party_kind == 1 ? g_party_stats.draws_light_pass
       : party_kind == 2 ? g_party_stats.draws_one_pass : g_party_stats.draws_vertex_lit);
  }
  if (!receiver) pc.flt[3] = view_flag;
  g_last_fltw = receiver ? 1.0f : view_flag;
  if (receiver || chr) {
    if (receiver) {
      pc.flt[3] = light_pass ? 1.0f : 2.0f;  // 2: one-pass surface (world sun adds under the texture, F5.6b2)
      if (smooth_draw_) pc.flt[1] = 2.0f;     // smooth normal in the vertex specular RGB (D244)
      ps_main = ps_shadow_.Get();  // receivers: opaque (condition above); alpha test per pixel
      ++Gpu::shadow_counters().shadowed_draws;
    } else {
      ps_main = g_last_a2c ? ps_char_a2c_.Get() : ps_char_.Get();
    }
    // Shadow constants: shadow data (ShData) + draw kind + parameters + camera; rebuilt and uploaded only when one
    // of them changed since the last upload (ShData's serial covers the parameters).
    if (!sh_valid_ || !g_bind_cache || sh_up_serial_ != shd_.serial || sh_up_kind_ != sh_kind ||
        sh_up_cam_ != cam_serial_) {
      g_chg |= kChgShadow;
      ShConst& shc = sh_last_;
      shc = shd_.base;
      if (sh_kind == 3) shc.sdp[2] = 0;
      shc.sk[0] = shp.strength, shc.sk[1] = shp.normal_offset, shc.sk[2] = shp.step_texels, shc.sk[3] = shp.bias;
      shc.scam[3] = shp.view ? 1.0f : 0.0f;
      shc.sx[0] = shp.char_casters ? 1.0f : 0.0f;
      shc.sx[1] = shp.model_ground ? 1.0f : 0.0f;
      shc.sx[2] = static_cast<float>(shp.cut);
      shc.sx[3] = shp.ndl_fade;
      for (int k = 0; k < 3; ++k) {
        shc.sl[k] = shp.light[k];
        shc.scam[k] = static_cast<float>(cam_.inv_view[12 + k]);
      }
      D3D11_MAPPED_SUBRESOURCE m;
      sh_valid_ = false;
      if (SUCCEEDED(c->Map(sh_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        std::memcpy(m.pData, &shc, sizeof(shc));
        c->Unmap(sh_cb_.Get(), 0);
        sh_valid_ = true;
        sh_up_serial_ = shd_.serial, sh_up_kind_ = sh_kind, sh_up_cam_ = cam_serial_;
      }
    }
    const bool cached = g_bind_cache && sh_bound_ && sh_gen_ == gpu_.srv_gen() &&
                        std::memcmp(shsrv, sh_srv_last_, sizeof shsrv) == 0;
    if (!cached) {
      g_chg |= kChgShadow;
      ID3D11Buffer* sb = sh_cb_.Get();
      c->PSSetConstantBuffers(1, 1, &sb);
      c->PSSetShaderResources(2, 7, shsrv);
      c->PSSetShaderResources(12, 2, shsrv + 7);
      std::memcpy(sh_srv_last_, shsrv, sizeof shsrv);
      sh_gen_ = gpu_.srv_gen();
    }
    sh_bound_ = true;
    if (sh_kind == 1) lamp_shadow_bind(c);  // receivers: lamp shadows (F5.6j2a)
  } else if (sh_bound_ && !g_bind_cache) {
    ID3D11ShaderResourceView* none[7] = {};
    c->PSSetShaderResources(12, 2, none);
    c->PSSetShaderResources(2, 7, none);  // the layers may be drawn into by the next sun pass
    sh_bound_ = false;
  }
  if (water_draw_) {
    if (cam_.ok && z_on && !a2c && (!receiver || late_water) && !chr) {
      ps_main = receiver ? ps_water_sh_.Get() : ps_water_.Get();
      water_bind(c, wsrv);
    } else {
      water_draw_ = false;
      ++Gpu::water_counters().no_camera;
    }
  }
  stage(3);
  color4(rs_[D3DRENDERSTATE_TEXTUREFACTOR], pc.tfactor);
  color4(rs_[D3DRENDERSTATE_FOGCOLOR], pc.fogcolor);
  if (rs_[D3DRENDERSTATE_FOGENABLE]) {
    const DWORD table = rs_[D3DRENDERSTATE_FOGTABLEMODE];
    if (table == D3DFOG_LINEAR) pc.fog[0] = 2;
    else if (table == D3DFOG_NONE) pc.fog[0] = 1;
    else unsupported("Device fog table mode EXP/EXP2");
    pc.fog[1] = as_float(rs_[D3DRENDERSTATE_FOGSTART]);
    pc.fog[2] = as_float(rs_[D3DRENDERSTATE_FOGEND]);
    if (fog_px) {
      pc.fog[0] = 3, pc.fog[1] = *g_fog.start, pc.fog[2] = *g_fog.end;
      for (int k = 0; k < 3; ++k) pc.feye[k] = static_cast<float>(cam_.inv_view[12 + k]);
      if (!gpu_.offscreen()) {
        g_water_fog.frame = counters().presents, g_water_fog.start = pc.fog[1], g_water_fog.end = pc.fog[2];
        for (int k = 0; k < 3; ++k) g_water_fog.rgb[k] = pc.fogcolor[k];
      }
      ++g_fog_stats.draws;
    }
  }
  pc.fog[3] = rs_[D3DRENDERSTATE_SPECULARENABLE] ? 1.0f : 0.0f;
  if (rs_[D3DRENDERSTATE_ALPHATESTENABLE]) {
    pc.atest[0] = static_cast<float>(rs_[D3DRENDERSTATE_ALPHAFUNC]);
    pc.atest[1] = static_cast<float>(rs_[D3DRENDERSTATE_ALPHAREF] & 255);
  }
  if (gpu_.static_pass() >= 0 && rs_[D3DRENDERSTATE_ALPHABLENDENABLE] && !rs_[D3DRENDERSTATE_ALPHATESTENABLE]) {
    pc.atest[0] = static_cast<float>(D3DCMP_GREATEREQUAL);
    pc.atest[1] = 128.0f;
  }
  if (!ps_valid_ || std::memcmp(&pc, &ps_last_, sizeof(pc)) != 0) {
    g_chg |= kChgPs;
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(c->Map(ps_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
      std::memcpy(m.pData, &pc, sizeof(pc));
      c->Unmap(ps_cb_.Get(), 0);
      ps_last_ = pc;
      ps_valid_ = true;
    }
  }
  if (!bound_.valid || ps_main != bound_.ps) c->PSSetShader(bound_.ps = ps_main, nullptr, 0), g_chg |= kChgBind;
  ID3D11Buffer* pb = ps_cb_.Get();
  if (!bound_.valid || pb != bound_.pscb) c->PSSetConstantBuffers(0, 1, &(bound_.pscb = pb));
  if (!bound_.valid || std::memcmp(srv, bound_.srv, sizeof srv) != 0) {
    c->PSSetShaderResources(0, 2, srv);
    g_chg |= kChgTex;
    std::memcpy(bound_.srv, srv, sizeof srv);
  }
  if (!bound_.valid || std::memcmp(smp, bound_.smp, sizeof smp) != 0) {
    c->PSSetSamplers(0, 2, smp);
    g_chg |= kChgBind;
    std::memcpy(bound_.smp, smp, sizeof smp);
  }
  if (!bound_.valid) g_chg |= kChgOther;
  bound_.valid = g_bind_cache;
  stage(4);
  return true;
}

namespace {

// What the pixel shader emulates (kPsHlsl): ops 1-16, arguments diffuse/current/texture/tfactor/specular with
// complement and alpha-replicate, texture coordinate sets 0-1 without generation or transforms.
bool op_covered(DWORD op) { return op >= D3DTOP_DISABLE && op <= D3DTOP_BLENDCURRENTALPHA; }
bool arg_covered(DWORD a) { return (a & ~0x3fu) == 0 && (a & 15) <= D3DTA_SPECULAR; }

void add_reason(char* out, size_t n, const char* r) {
  const size_t len = std::strlen(out);
  std::snprintf(out + len, n - len, "%s%s", len ? ", " : "", r);
}

}  // namespace

void Device::track_state(DWORD fvf) {
  if (g_track_skip && !state_dirty_ && fvf == track_fvf_) {
    if (!track_covered_) ++counters().draws_uncovered;
    return;
  }
  state_dirty_ = other_dirty_ = false;
  track_fvf_ = fvf;
  // Key: every state the shaders and fixed D3D11 states read, plus the texture formats.
  DWORD k[48] = {};
  int n = 0;
  k[n++] = fvf;
  for (int s = 0; s < 3; ++s) {
    const DWORD* t = tss_[s];
    k[n++] = t[D3DTSS_COLOROP] | (t[D3DTSS_COLORARG1] << 8) | (t[D3DTSS_COLORARG2] << 16);
    k[n++] = t[D3DTSS_ALPHAOP] | (t[D3DTSS_ALPHAARG1] << 8) | (t[D3DTSS_ALPHAARG2] << 16);
    k[n++] = t[D3DTSS_TEXCOORDINDEX] | (t[D3DTSS_TEXTURETRANSFORMFLAGS] << 20);
    k[n++] = t[D3DTSS_MAGFILTER] | (t[D3DTSS_MINFILTER] << 4) | (t[D3DTSS_MIPFILTER] << 8) |
             (t[D3DTSS_ADDRESSU] << 12) | (t[D3DTSS_ADDRESSV] << 16);
    k[n++] = tex_[s] ? static_cast<DWORD>(tex_[s]->fmt()) + 1 : 0;
  }
  k[n++] = rs_[D3DRENDERSTATE_ALPHABLENDENABLE] | (rs_[D3DRENDERSTATE_SRCBLEND] << 4) |
           (rs_[D3DRENDERSTATE_DESTBLEND] << 12);
  k[n++] = rs_[D3DRENDERSTATE_ALPHATESTENABLE] | (rs_[D3DRENDERSTATE_ALPHAFUNC] << 4);
  k[n++] = rs_[D3DRENDERSTATE_FOGENABLE] | (rs_[D3DRENDERSTATE_FOGTABLEMODE] << 4) |
           (rs_[D3DRENDERSTATE_FOGVERTEXMODE] << 8) | (rs_[D3DRENDERSTATE_SPECULARENABLE] << 12) |
           (rs_[D3DRENDERSTATE_COLORKEYENABLE] << 16) | (rs_[D3DRENDERSTATE_LIGHTING] << 20) |
           (rs_[D3DRENDERSTATE_SHADEMODE] << 24);
  k[n++] = rs_[D3DRENDERSTATE_ZENABLE] | (rs_[D3DRENDERSTATE_ZWRITEENABLE] << 4) | (rs_[D3DRENDERSTATE_ZFUNC] << 8) |
           (rs_[D3DRENDERSTATE_CULLMODE] << 12) | (rs_[D3DRENDERSTATE_STENCILENABLE] << 16) |
           (rs_[D3DRENDERSTATE_FILLMODE] << 20);
  uint64_t h = 1469598103934665603ull;
  for (int i = 0; i < n; ++i) {
    h ^= k[i];
    h *= 1099511628211ull;
  }
  Counters& c = counters();
  auto it = states_.find(h);
  if (it != states_.end()) {
    track_covered_ = it->second;
    if (!it->second) ++c.draws_uncovered;
    return;
  }
  char why[256] = "";
  const bool rhw = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW;
  for (int s = 0; s < 2; ++s) {
    const DWORD* t = tss_[s];
    if (t[D3DTSS_COLOROP] == D3DTOP_DISABLE) break;
    char r[64];
    if (!op_covered(t[D3DTSS_COLOROP]) || !op_covered(t[D3DTSS_ALPHAOP])) {
      std::snprintf(r, sizeof(r), "stage %d op", s);
      add_reason(why, sizeof(why), r);
    }
    if (!arg_covered(t[D3DTSS_COLORARG1]) || !arg_covered(t[D3DTSS_COLORARG2]) ||
        !arg_covered(t[D3DTSS_ALPHAARG1]) || !arg_covered(t[D3DTSS_ALPHAARG2])) {
      std::snprintf(r, sizeof(r), "stage %d argument", s);
      add_reason(why, sizeof(why), r);
    }
    if (t[D3DTSS_TEXCOORDINDEX] > 1 || t[D3DTSS_TEXTURETRANSFORMFLAGS]) {
      std::snprintf(r, sizeof(r), "stage %d texcoord generation/transform", s);
      add_reason(why, sizeof(why), r);
    }
    if (s == 1 && tss_[2][D3DTSS_COLOROP] != D3DTOP_DISABLE) add_reason(why, sizeof(why), "stage 2 enabled");
  }
  if (rs_[D3DRENDERSTATE_FOGENABLE] && rs_[D3DRENDERSTATE_FOGTABLEMODE] != D3DFOG_NONE &&
      rs_[D3DRENDERSTATE_FOGTABLEMODE] != D3DFOG_LINEAR)
    add_reason(why, sizeof(why), "fog table EXP/EXP2");
  if (rs_[D3DRENDERSTATE_COLORKEYENABLE]) add_reason(why, sizeof(why), "color key");
  if (!rhw && rs_[D3DRENDERSTATE_LIGHTING]) add_reason(why, sizeof(why), "lighting");
  if (rs_[D3DRENDERSTATE_SHADEMODE] == D3DSHADE_FLAT) add_reason(why, sizeof(why), "flat shading");
  const bool covered = why[0] == 0;
  track_covered_ = covered;
  states_.emplace(h, covered);
  ++c.states;
  if (!covered) {
    ++c.states_uncovered;
    ++c.draws_uncovered;
  }
  if (c.states > 400) return;
  char st[2][160];
  for (int s = 0; s < 2; ++s) {
    const DWORD* t = tss_[s];
    std::snprintf(st[s], sizeof(st[s]), "s%d col %lu(%lx,%lx) alp %lu(%lx,%lx) tci %lu tex %s filt %lu/%lu/%lu addr %lu/%lu", s,
                  t[D3DTSS_COLOROP], t[D3DTSS_COLORARG1], t[D3DTSS_COLORARG2], t[D3DTSS_ALPHAOP], t[D3DTSS_ALPHAARG1],
                  t[D3DTSS_ALPHAARG2], t[D3DTSS_TEXCOORDINDEX], tex_[s] ? name(tex_[s]->fmt()) : "-",
                  t[D3DTSS_MAGFILTER], t[D3DTSS_MINFILTER], t[D3DTSS_MIPFILTER], t[D3DTSS_ADDRESSU],
                  t[D3DTSS_ADDRESSV]);
  }
  CORE_LOG("render11 state: #%llu fvf %lx; %s; %s; blend %lu %lu/%lu atest %lu f%lu ref %lu fog %lu t%lu v%lu "
           "(%.0f..%.0f) col %08lx spec %lu z %lu/%lu f%lu cull %lu stencil %lu%s%s",
           static_cast<unsigned long long>(c.states), fvf, st[0], st[1], rs_[D3DRENDERSTATE_ALPHABLENDENABLE],
           rs_[D3DRENDERSTATE_SRCBLEND], rs_[D3DRENDERSTATE_DESTBLEND], rs_[D3DRENDERSTATE_ALPHATESTENABLE],
           rs_[D3DRENDERSTATE_ALPHAFUNC], rs_[D3DRENDERSTATE_ALPHAREF], rs_[D3DRENDERSTATE_FOGENABLE],
           rs_[D3DRENDERSTATE_FOGTABLEMODE], rs_[D3DRENDERSTATE_FOGVERTEXMODE],
           as_float(rs_[D3DRENDERSTATE_FOGSTART]), as_float(rs_[D3DRENDERSTATE_FOGEND]), rs_[D3DRENDERSTATE_FOGCOLOR],
           rs_[D3DRENDERSTATE_SPECULARENABLE], rs_[D3DRENDERSTATE_ZENABLE], rs_[D3DRENDERSTATE_ZWRITEENABLE],
           rs_[D3DRENDERSTATE_ZFUNC], rs_[D3DRENDERSTATE_CULLMODE], rs_[D3DRENDERSTATE_STENCILENABLE],
           covered ? "" : "; NOT EMULATED: ", why);
}

namespace {

// Pixel pick meter state (pick(); render thread under the layer lock).
struct PickState {
  bool armed = false;
  int n = 0;
  int xy[8] = {};
  uint32_t draw_index = 0;  // draws since the pick was armed
  uint32_t logged = 0;
};
PickState g_pick;
constexpr uint32_t kPickMaxLines = 400;

// Distance from point p to segment ab (0 inside nothing: plain segment distance).
float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
  const float dx = bx - ax, dy = by - ay;
  const float l2 = dx * dx + dy * dy;
  float t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0.0f;
  t = t < 0 ? 0 : (t > 1 ? 1 : t);
  const float ex = ax + t * dx - px, ey = ay + t * dy - py;
  return std::sqrt(ex * ex + ey * ey);
}

// Signed distance-like test: 0 when p is inside triangle abc (either winding), else distance to its edges.
float tri_dist(float px, float py, const float* a, const float* b, const float* c) {
  const float d1 = (px - b[0]) * (a[1] - b[1]) - (a[0] - b[0]) * (py - b[1]);
  const float d2 = (px - c[0]) * (b[1] - c[1]) - (b[0] - c[0]) * (py - c[1]);
  const float d3 = (px - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (py - a[1]);
  const bool neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
  if (!(neg && pos)) return 0.0f;
  float d = seg_dist(px, py, a[0], a[1], b[0], b[1]);
  d = (std::min)(d, seg_dist(px, py, b[0], b[1], c[0], c[1]));
  return (std::min)(d, seg_dist(px, py, c[0], c[1], a[0], a[1]));
}

}  // namespace

namespace {
// "module+offset" of a code address (pick meter).
void where(const void* a, char* out, size_t n) {
  HMODULE m = nullptr;
  char path[MAX_PATH] = "?";
  if (a && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<const char*>(a), &m))
    GetModuleFileNameA(m, path, MAX_PATH);
  const char* base = std::strrchr(path, '\\');
  std::snprintf(out, n, "%s+%lx", base ? base + 1 : path,
                static_cast<unsigned long>(reinterpret_cast<uintptr_t>(a) - reinterpret_cast<uintptr_t>(m)));
}
}  // namespace

void Device::pick_draw(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx,
                       DWORD nidx) {
  const uint32_t di = g_pick.draw_index++;
  if (g_pick.logged >= kPickMaxLines) return;
  const bool rhw = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW;
  const int stride = fvf_stride(fvf);
  // Screen positions as D3D7 sees them (integer pixel centers): rhw as given; XYZ through world*view*proj and
  // the viewport. z_on decides the A/B wrapper offset, so the sample point of pixel p is p + 0.5 - off.
  const D3DMATRIX m = multiply(multiply(world_, view_), proj_);
  const float(*mm)[4] = reinterpret_cast<const float(*)[4]>(&m);
  auto screen = [&](DWORD i, float* o) {
    const float* f = reinterpret_cast<const float*>(v + static_cast<size_t>(i) * stride);
    if (rhw) {
      o[0] = f[0], o[1] = f[1], o[2] = f[2], o[3] = f[3];
      return;
    }
    float c[4];
    for (int j = 0; j < 4; ++j) c[j] = f[0] * mm[0][j] + f[1] * mm[1][j] + f[2] * mm[2][j] + mm[3][j];
    const float w = c[3] != 0 ? c[3] : 1.0f;
    o[0] = vp_.dwX + (c[0] / w + 1.0f) * 0.5f * vp_.dwWidth;
    o[1] = vp_.dwY + (1.0f - c[1] / w) * 0.5f * vp_.dwHeight;
    o[2] = c[2] / w;
    o[3] = 1.0f / w;
  };
  const bool z_on = rs_[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && target_->attached_z() != nullptr;
  const float off = (dd_->options().wrapper_offset && z_on)                         ? kWrapperOffset
                    : rhw && (g_2d ? gpu_.scaled() : edge_fill()) ? 0.0f
                                                                  : 0.5f;
  // Primitive list as vertex index triples (lines: pairs, third = second).
  std::vector<DWORD> prim;
  const DWORD n = (idx && nidx) ? nidx : count;
  auto at = [&](DWORD i) -> DWORD { return (idx && nidx) ? idx[i] : i; };
  switch (type) {
    case D3DPT_TRIANGLELIST:
      for (DWORD i = 0; i + 2 < n; i += 3) prim.insert(prim.end(), {at(i), at(i + 1), at(i + 2)});
      break;
    case D3DPT_TRIANGLESTRIP:
      for (DWORD i = 0; i + 2 < n; ++i) prim.insert(prim.end(), {at(i), at(i + 1), at(i + 2)});
      break;
    case D3DPT_TRIANGLEFAN:
      for (DWORD i = 1; i + 1 < n; ++i) prim.insert(prim.end(), {at(0), at(i), at(i + 1)});
      break;
    case D3DPT_LINELIST:
      for (DWORD i = 0; i + 1 < n; i += 2) prim.insert(prim.end(), {at(i), at(i + 1), at(i + 1)});
      break;
    case D3DPT_LINESTRIP:
      for (DWORD i = 0; i + 1 < n; ++i) prim.insert(prim.end(), {at(i), at(i + 1), at(i + 1)});
      break;
    default: return;
  }
  const bool line = type == D3DPT_LINELIST || type == D3DPT_LINESTRIP;
  for (int p = 0; p < g_pick.n; ++p) {
    const float sx = g_pick.xy[p * 2] + 0.5f - off, sy = g_pick.xy[p * 2 + 1] + 0.5f - off;
    float best = 1e9f;
    size_t best_i = 0;
    for (size_t i = 0; i + 2 < prim.size(); i += 3) {
      float a[4], b[4], c[4];
      screen(prim[i], a), screen(prim[i + 1], b), screen(prim[i + 2], c);
      const float d = line ? seg_dist(sx, sy, a[0], a[1], b[0], b[1]) : tri_dist(sx, sy, a, b, c);
      if (d < best) best = d, best_i = i;
    }
    if (best > 1.5f) continue;
    float a[4], b[4], c[4];
    screen(prim[best_i], a), screen(prim[best_i + 1], b), screen(prim[best_i + 2], c);
    // Render-target pixel after the draw (one-pixel copy to a staging texture; one frame only).
    uint32_t px = 0;
    ID3D11Texture2D* rt = gpu_.resolved();  // single-sample image (MSAA resolved)
    D3D11_TEXTURE2D_DESC td = {};
    if (rt) rt->GetDesc(&td);
    // The target pixel under the logical pixel's center (scaled target, F3.4a).
    const UINT tx = static_cast<UINT>((g_pick.xy[p * 2] + 0.5f) * gpu_.scale_x());
    const UINT ty = static_cast<UINT>((g_pick.xy[p * 2 + 1] + 0.5f) * gpu_.scale_y());
    if (rt && tx < td.Width && ty < td.Height) {
      D3D11_TEXTURE2D_DESC sd = td;
      sd.Width = sd.Height = 1;
      sd.MipLevels = sd.ArraySize = 1;
      sd.SampleDesc = {1, 0};
      sd.Usage = D3D11_USAGE_STAGING;
      sd.BindFlags = 0;
      sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      sd.MiscFlags = 0;
      ComPtr<ID3D11Texture2D> st;
      if (SUCCEEDED(gpu_.dev()->CreateTexture2D(&sd, nullptr, &st))) {
        D3D11_BOX box = {tx, ty, 0, tx + 1, ty + 1, 1};
        gpu_.ctx()->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, rt, 0, &box);
        D3D11_MAPPED_SUBRESOURCE mp;
        if (SUCCEEDED(gpu_.ctx()->Map(st.Get(), 0, D3D11_MAP_READ, 0, &mp))) {
          std::memcpy(&px, mp.pData, 4);
          gpu_.ctx()->Unmap(st.Get(), 0);
        }
      }
    }
    ++g_pick.logged;
    CORE_LOG("render11 pick: (%d,%d) draw %u type %d fvf %08lx n %lu prim %zu %s d %.3f off %.1f "
             "v (%.6f,%.6f z %.5f) (%.6f,%.6f z %.5f) (%.6f,%.6f z %.5f) z %lu/%lu/%lu blend %lu %lu/%lu atest %lu "
             "fog %lu cull %lu tex %d -> pixel %08x",
             g_pick.xy[p * 2], g_pick.xy[p * 2 + 1], di, static_cast<int>(type), fvf, static_cast<unsigned long>(n),
             best_i / 3, best == 0.0f ? "in" : "near", best, off, a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2],
             rs_[D3DRENDERSTATE_ZENABLE], rs_[D3DRENDERSTATE_ZWRITEENABLE], rs_[D3DRENDERSTATE_ZFUNC],
             rs_[D3DRENDERSTATE_ALPHABLENDENABLE], rs_[D3DRENDERSTATE_SRCBLEND], rs_[D3DRENDERSTATE_DESTBLEND],
             rs_[D3DRENDERSTATE_ALPHATESTENABLE], rs_[D3DRENDERSTATE_FOGENABLE], rs_[D3DRENDERSTATE_CULLMODE],
             tex_[0] ? 1 : 0, px);
    // Vertex colors of the picked primitive (ARGB) and stage-0 alpha op: a translucent draw's alpha (F5.2b).
    if (fvf & D3DFVF_DIFFUSE) {
      const size_t st = static_cast<size_t>(fvf_stride(fvf));
      const size_t pos = ((fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW ? 16 : 12) + ((fvf & D3DFVF_NORMAL) ? 12 : 0);
      DWORD dc[3] = {};
      for (int k = 0; k < 3; ++k) std::memcpy(&dc[k], v + st * prim[best_i + k] + pos, 4);
      CORE_LOG("render11 pick:   diffuse %08lx %08lx %08lx alphaop %lu arg %lu/%lu tfactor %08lx", dc[0], dc[1], dc[2],
               tss_[0][D3DTSS_ALPHAOP], tss_[0][D3DTSS_ALPHAARG1], tss_[0][D3DTSS_ALPHAARG2],
               rs_[D3DRENDERSTATE_TEXTUREFACTOR]);
      // Specular of the picked primitive and of the whole draw (sun share in the RGB, F5.3c2; F5.5c podium wedge).
      if (fvf & D3DFVF_SPECULAR) {
        DWORD sc[3] = {}, with = 0;
        for (int k = 0; k < 3; ++k) std::memcpy(&sc[k], v + st * prim[best_i + k] + pos + 4, 4);
        for (DWORD i = 0; i < n; ++i) {
          uint32_t sp;
          std::memcpy(&sp, v + st * i + pos + 4, 4);
          with += (sp & 0x00ffffffu) != 0;
        }
        CORE_LOG("render11 pick:   specular %08lx %08lx %08lx; draw verts with specular RGB %lu of %lu, share draw %d",
                 sc[0], sc[1], sc[2], with, static_cast<unsigned long>(n), share_draw_ ? 1 : 0);
        // Which of the draw's vertices lie in this frame's shaded bytes (F5.6b2f: clipped pieces were never named).
        DWORD named = 0;
        for (DWORD i = 0; i < count; ++i) named += share_bytes_hit(v + st * i, st) ? 1 : 0;
        CORE_LOG("render11 pick:   share bytes: draw %p..%p, vertices named %lu of %lu, named runs %zu",
                 static_cast<const void*>(v), static_cast<const void*>(v + st * count), named,
                 static_cast<unsigned long>(count), g_share_bytes.pages());
        int shown = 0;
        for (DWORD i = 0; i < n && shown < 12; ++i) {
          uint32_t sp, df;
          std::memcpy(&sp, v + st * i + pos + 4, 4);
          if (!(sp & 0x00ffffffu)) continue;
          ++shown;
          float xyz[3];
          std::memcpy(xyz, v + st * i, sizeof xyz);
          std::memcpy(&df, v + st * i + pos, 4);
          CORE_LOG("render11 pick:     vertex %lu (%.1f,%.1f z %.5f) diffuse %08x specular %08x", i, xyz[0], xyz[1],
                   xyz[2], df, sp);
        }
      }
    }
    for (int s = 0; s < 2; ++s) {
      Surface* t = tex_[s] ? tex_[s]->top() : nullptr;
      if (!t) continue;
      char by[96];
      where(t->creator(), by, sizeof by);
      D3D11_SAMPLER_DESC sd = {};
      if (ID3D11SamplerState* ss = sampler(s, tex_[s])) ss->GetDesc(&sd);
      CORE_LOG("render11 pick:   stage %d tex %s %dx%d levels %d lod %lu filter %lu/%lu/%lu made by %s%s sampler %02x "
               "aniso %u", s, name(t->fmt()), t->width(), t->height(), t->levels(), static_cast<unsigned long>(t->lod()),
               tss_[s][D3DTSS_MAGFILTER], tss_[s][D3DTSS_MINFILTER], tss_[s][D3DTSS_MIPFILTER], by,
               t->soft() ? " (soft)" : "", static_cast<unsigned>(sd.Filter), sd.MaxAnisotropy);
      double tm[3];
      if (mean_rgb(t->fmt(), t->bits(), t->pitch(), t->width(), t->height(), tm))
        CORE_LOG("render11 pick:   stage %d texel mean %.1f %.1f %.1f", s, tm[0], tm[1], tm[2]);
    }
  }
}

namespace {
// Frame census state (census(); render thread under the layer lock).
struct CensusGroup {
  uint32_t first = 0, draws = 0, vertices = 0;
  float zmin = 1e9f, zmax = -1e9f;
  std::string key;
  float sample[4][4] = {};  // first draw's first vertices: x, y, z, rhw (XYZRHW only; F5.2 reprojection)
  uint32_t sample_diffuse[4] = {};  // their diffuse (F5.6b1: where the day/night light scale goes)
  double tsum[3] = {};              // t0 texel R, G, B (0..255) summed over its draws' textures (16-bit RGB only)
  uint64_t ntex = 0;
  double dsum[3] = {};              // diffuse R, G, B summed over every vertex of the group (XYZRHW | DIFFUSE)
  uint64_t ndiffuse = 0;
  int nsample = 0;
  // World positions rebuilt from x, y, rhw with the draw's VIEW/PROJECTION/viewport (core::reproject, F5.2),
  // Z-tested XYZRHW draws only: count, sum, box, worst screen round trip (pixels).
  uint32_t nworld = 0;
  double wsum[3] = {}, wmin[3] = {1e30, 1e30, 1e30}, wmax[3] = {-1e30, -1e30, -1e30}, rt_px = 0;
};
struct CensusState {
  bool armed = false;
  bool have_xf = false;  // transforms and viewport at the frame's first draw (F5.2)
  D3DMATRIX world = {}, view = {}, proj = {};
  D3DVIEWPORT7 vp = {};
  uint32_t draw_index = 0;
  std::unordered_map<std::string, size_t> index;
  std::vector<CensusGroup> groups;
  std::vector<float> points;  // set_census_points(): x, y, z, class, group per triangle
  std::unordered_map<const void*, std::array<double, 3>> means;  // texel mean per texture this frame (DXT decode)
};
CensusState g_census;
void (*g_census_points)(const float*, size_t) = nullptr;
constexpr size_t kCensusMaxPoints = 200000;
constexpr size_t kCensusMaxGroups = 400;
}  // namespace

namespace {
// Mean texel of a color surface (census, F5.6b1; block formats too since F5.7b2c: the seabed is DXT1).
bool texel_mean(Surface* t, double out[3]) {
  return mean_rgb(t->fmt(), t->bits(), t->pitch(), t->width(), t->height(), out);
}
}  // namespace

// Clipped fan of the polygon in poly_colors() -> triangles along the polygon's own diagonals in fan_out_ (D349).
bool Device::refan(const uint8_t* v, DWORD count) {
  if (std::memcmp(&view_, &fan_view_, sizeof view_) != 0 || std::memcmp(&proj_, &fan_proj_, sizeof proj_) != 0 ||
      std::memcmp(&vp_, &fan_vp_, sizeof vp_) != 0) {
    fan_view_ = view_, fan_proj_ = proj_, fan_vp_ = vp_;
    fan_cam_ = core::reproject::make(&view_._11, &proj_._11, vp_.dwX, vp_.dwY, vp_.dwWidth, vp_.dwHeight);
  }
  if (!fan_cam_.ok || g_poly.n > PolyColors::kMax) return false;
  fan_in_.resize(count);
  for (DWORD i = 0; i < count; ++i) {
    float f[8];
    std::memcpy(f, v + size_t(32) * i, 32);
    core::poly_fan::Vert& q = fan_in_[i];
    q.x = f[0], q.y = f[1], q.z = f[2], q.rhw = f[3], q.u = f[6], q.v = f[7];
    std::memcpy(&q.diffuse, &f[4], 4);
    std::memcpy(&q.spec, &f[5], 4);
    if (!(q.rhw > 0)) return ++g_fan_stats.refused, false;
    core::reproject::to_world(fan_cam_, q.x, q.y, q.rhw, q.w);
  }
  const auto r = core::poly_fan::refan(g_poly.p, g_poly.c, g_poly.n, fan_in_.data(), int(count), &fan_tri_);
  if (r == core::poly_fan::Result::same) return ++g_fan_stats.same, false;
  if (r == core::poly_fan::Result::refused) return ++g_fan_stats.refused, false;
  ++g_fan_stats.cut;
  fan_out_.resize(fan_tri_.size() * 8);
  float* o = fan_out_.data();
  for (const core::poly_fan::Vert& q : fan_tri_) {
    o[0] = float(q.x), o[1] = float(q.y), o[2] = float(q.z), o[3] = float(q.rhw), o[6] = float(q.u), o[7] = float(q.v);
    std::memcpy(&o[4], &q.diffuse, 4);
    std::memcpy(&o[5], &q.spec, 4);
    o += 8;
  }
  return true;
}

// fog_check meter (F5.6g): the client's fog (specular alpha) against the formula at the same vertex. Vertices on the
// screen's border were made by its clipper, which interpolates the fog: their error is the fault per-pixel fog removes.
void Device::fog_check(DWORD fvf, const uint8_t* v, DWORD count) {
  const size_t st = static_cast<size_t>(fvf_stride(fvf)), so = 16 + ((fvf & D3DFVF_DIFFUSE) ? 4 : 0);
  const double s = *g_fog.start, e = *g_fog.end;
  FogCheck& f = g_fogc[fog_kind_];
  ++f.draws;
  for (DWORD i = 0; i < count; ++i) {
    float p[4];
    uint32_t sp;
    std::memcpy(p, v + st * i, 16);
    std::memcpy(&sp, v + st * i + so, 4);
    if (!(p[3] > 0)) continue;
    double q[3];
    core::reproject::to_view(cam_, p[0], p[1], p[3], q);
    const double d = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
    const double want = 255.0 * (std::min)(1.0, (std::max)(0.0, (e - d) / (e - s)));
    const int err = static_cast<int>(std::fabs(want - double(sp >> 24)) + 0.5);
    const float x0 = float(vp_.dwX) + 1, y0 = float(vp_.dwY) + 1;
    const bool in = p[0] > x0 && p[1] > y0 && p[0] < x0 + float(vp_.dwWidth) - 2 &&
                    p[1] < y0 + float(vp_.dwHeight) - 2 && p[2] > 0.001f;
    if (in) {
      ++f.in, f.match += err <= 2, f.in_err += err, f.in_max = (std::max)(f.in_max, err);
      if (fog_kind_ < 3) ++g_fog_stats.verts, g_fog_stats.match += err <= 2;
    } else {
      ++f.edge, f.edge_err += err, f.edge_max = (std::max)(f.edge_max, err);
    }
  }
}

void Device::census_draw(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx,
                         DWORD nidx) {
  const uint32_t di = g_census.draw_index++;
  if (!g_census.have_xf) {
    g_census.have_xf = true;
    g_census.world = world_, g_census.view = view_, g_census.proj = proj_, g_census.vp = vp_;
  }
  char key[512];
  int len = 0;
  uintptr_t sites[3] = {};
  const int ns = dd_->options().draw_sites ? dd_->options().draw_sites(sites, 3) : 0;
  len += std::snprintf(key + len, sizeof key - len, "sites");
  for (int i = 0; i < ns; ++i) len += std::snprintf(key + len, sizeof key - len, " %lx", static_cast<unsigned long>(sites[i]));
  len += std::snprintf(key + len, sizeof key - len,
                       " | type %d fvf %03lx z %lu/%lu blend %lu %lu/%lu atest %lu fog %lu", static_cast<int>(type),
                       fvf, rs_[D3DRENDERSTATE_ZENABLE], rs_[D3DRENDERSTATE_ZWRITEENABLE],
                       rs_[D3DRENDERSTATE_ALPHABLENDENABLE], rs_[D3DRENDERSTATE_SRCBLEND],
                       rs_[D3DRENDERSTATE_DESTBLEND], rs_[D3DRENDERSTATE_ALPHATESTENABLE], rs_[D3DRENDERSTATE_FOGENABLE]);
  len += std::snprintf(key + len, sizeof key - len, " party %d span %d lamp %d", last_party_, last_span_ ? 1 : 0,
                       last_lamp_ ? 1 : 0);
  for (int s = 0; s < 2 && len < static_cast<int>(sizeof key) - 1; ++s) {
    Surface* t = tex_[s] ? tex_[s]->top() : nullptr;
    if (!t) {
      len += std::snprintf(key + len, sizeof key - len, " | t%d -", s);
      continue;
    }
    char by[96];
    where(t->creator(), by, sizeof by);
    len += std::snprintf(key + len, sizeof key - len, " | t%d %s %dx%d op %lu by %s", s, name(t->fmt()), t->width(),
                         t->height(), tss_[s][D3DTSS_COLOROP], by);
  }
  auto it = g_census.index.find(key);
  size_t gi;
  if (it == g_census.index.end()) {
    if (g_census.groups.size() >= kCensusMaxGroups) return;
    gi = g_census.groups.size();
    g_census.index.emplace(key, gi);
    CensusGroup g;
    g.first = di;
    g.key = key;
    g_census.groups.push_back(std::move(g));
  } else {
    gi = it->second;
  }
  CensusGroup& g = g_census.groups[gi];
  ++g.draws;
  if (Surface* t0 = tex_[0] ? tex_[0]->top() : nullptr) {
    auto tm = g_census.means.find(t0);
    if (tm == g_census.means.end()) {
      std::array<double, 3> m = {-1, -1, -1};
      if (!texel_mean(t0, m.data())) m[0] = -1;
      tm = g_census.means.emplace(t0, m).first;
    }
    if (tm->second[0] >= 0) {
      for (int k = 0; k < 3; ++k) g.tsum[k] += tm->second[k];
      ++g.ntex;
    }
  }
  g.vertices += count;
  if ((fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW) {
    const int stride = fvf_stride(fvf);
    const bool has_diffuse = (fvf & D3DFVF_DIFFUSE) != 0;
    for (DWORD i = 0; g.nsample == 0 && i < count && i < 4; ++i) {
      std::memcpy(g.sample[i], v + static_cast<size_t>(i) * stride, 16);
      if (has_diffuse) std::memcpy(&g.sample_diffuse[i], v + static_cast<size_t>(i) * stride + 16, 4);
    }
    for (DWORD i = 0; has_diffuse && i < count; ++i) {
      uint32_t d;
      std::memcpy(&d, v + static_cast<size_t>(i) * stride + 16, 4);
      g.dsum[0] += (d >> 16) & 0xff;
      g.dsum[1] += (d >> 8) & 0xff;
      g.dsum[2] += d & 0xff;
      ++g.ndiffuse;
    }
    if (g.nsample == 0) g.nsample = static_cast<int>((std::min)(count, DWORD(4)));
    const core::reproject::Camera cam = core::reproject::make(&view_._11, &proj_._11, vp_.dwX, vp_.dwY, vp_.dwWidth,
                                                              vp_.dwHeight);
    const bool rebuild = cam.ok && rs_[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && !g_2d;
    for (DWORD i = 0; rebuild && i < count; ++i) {
      float q[4];
      std::memcpy(q, v + static_cast<size_t>(i) * stride, 16);
      if (!(q[3] > 0)) continue;
      double w[3], x, y, z, r;
      core::reproject::to_world(cam, q[0], q[1], q[3], w);
      if (core::reproject::to_screen(cam, w, &x, &y, &z, &r))
        g.rt_px = (std::max)(g.rt_px, (std::max)(std::fabs(x - q[0]), std::fabs(y - q[1])));
      for (int k = 0; k < 3; ++k) {
        g.wsum[k] += w[k];
        g.wmin[k] = (std::min)(g.wmin[k], w[k]);
        g.wmax[k] = (std::max)(g.wmax[k], w[k]);
      }
      ++g.nworld;
    }
    if (g_census_points && rebuild && g_census.points.size() < kCensusMaxPoints * 5) {
      const bool zw = rs_[D3DRENDERSTATE_ZWRITEENABLE] != 0, blend = rs_[D3DRENDERSTATE_ALPHABLENDENABLE] != 0;
      const bool soft = (tex_[0] && tex_[0]->top()->soft()) || (tex_[1] && tex_[1]->top()->soft());
      float cls = 3;
      if (zw && !blend && soft) cls = 0;
      else if (blend && rs_[D3DRENDERSTATE_SRCBLEND] == D3DBLEND_ZERO && rs_[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_SRCCOLOR)
        cls = 1;
      else if (zw && !blend) cls = 2;
      const DWORD n = idx ? nidx : count;
      auto vert = [&](DWORD k) { return idx ? DWORD(idx[k]) : k; };
      auto add = [&](DWORD a, DWORD b, DWORD c) {
        double sum[3] = {};
        for (DWORD k : {a, b, c}) {
          if (k >= count) return;
          float q[4];
          std::memcpy(q, v + static_cast<size_t>(k) * stride, 16);
          if (!(q[3] > 0)) return;
          double w[3];
          core::reproject::to_world(cam, q[0], q[1], q[3], w);
          for (int j = 0; j < 3; ++j) sum[j] += w[j];
        }
        g_census.points.insert(g_census.points.end(), {float(sum[0] / 3), float(sum[1] / 3), float(sum[2] / 3), cls, float(gi)});
      };
      if (type == D3DPT_TRIANGLELIST)
        for (DWORD k = 0; k + 2 < n; k += 3) add(vert(k), vert(k + 1), vert(k + 2));
      else if (type == D3DPT_TRIANGLESTRIP)
        for (DWORD k = 0; k + 2 < n; ++k) add(vert(k), vert(k + 1), vert(k + 2));
      else if (type == D3DPT_TRIANGLEFAN)
        for (DWORD k = 1; k + 1 < n; ++k) add(vert(0), vert(k), vert(k + 1));
    }
    for (DWORD i = 0; i < count; ++i) {
      float z;
      std::memcpy(&z, v + static_cast<size_t>(i) * stride + 8, 4);
      g.zmin = (std::min)(g.zmin, z);
      g.zmax = (std::max)(g.zmax, z);
    }
  }
}

// World sun smooth normals (F5.6b2e, D249; core/world_normals.h). Each vertex of a receiver draw is rebuilt in
// world space (the draw's camera); each triangle finds the world polygon that holds its center (plane, outline,
// normal within kCosMatch of the drawn face); its vertices not yet set take that polygon's barycentric corner normal,
// turned to the drawn side. A triangle on no world polygon keeps its flat normal (user, F5.6b2e open). A vertex
// shared by triangles of two polygons keeps the first (counted: shared_other). Nothing depends on earlier frames or
// on the view. The normal goes into a copy of the vertices' specular RGB (alpha = vertex fog kept; the pixel shader
// reads it when flt.y = 2 and takes the specular RGB as 0).
void Device::smooth_frame() {
  const uint64_t p = counters().presents;
  if (p == sn_present_) return;
  sn_present_ = p;
  ++sn_meter_.frames;
  if (sn_meter_.frames % 300 == 0) {
    const SmoothMeter& m = sn_meter_;
    CORE_LOG("render11 world normals: %llu frames, per frame draws %.0f triangles %.0f vertices %.0f; triangles on a "
             "world polygon %.2f%% (off %llu, slivers skipped %llu), vertices shared with another polygon %llu, draws with no world %llu; "
             "last-polygon hits %.1f%%; draws in the geometry shader %llu; cpu %.3f ms per frame (rebuild %.3f, triangles %.3f: lookup %.3f, vertex normals %.3f); "
             "built in %.1f ms",
             static_cast<unsigned long long>(m.frames), double(m.draws) / m.frames, double(m.tris) / m.frames,
             double(m.verts) / m.frames, m.matched + m.unmatched ? 100.0 * m.matched / double(m.matched + m.unmatched) : 0.0,
             static_cast<unsigned long long>(m.unmatched), static_cast<unsigned long long>(m.slivers), static_cast<unsigned long long>(m.shared_other),
             static_cast<unsigned long long>(m.no_world), m.matched ? 100.0 * m.last_hits / m.matched : 0.0,
             static_cast<unsigned long long>(m.gpu_draws),
             core::fast_clock::ms(m.ticks) / m.frames, core::fast_clock::ms(m.t_proj) / m.frames,
             core::fast_clock::ms(m.t_tris) / m.frames, core::fast_clock::ms(m.t_look) / m.frames,
             core::fast_clock::ms(m.t_norm) / m.frames, m.build_ms);
    uint32_t g = 0;
    double b = 0;
    if (const core::world_normals::World* w = Gpu::world_normals(shd_.ws.tol, shd_.ws.crease_deg, &g, &b))
      CORE_LOG("render11 world normals: lookups %llu, polygons tested per lookup %.1f; polygon cache %s: hits %llu, "
               "misses %llu; vertex normals %llu", static_cast<unsigned long long>(w->lookups),
               w->lookups ? double(w->scanned) / w->lookups : 0.0, g_poly_cache ? "on" : "off",
               static_cast<unsigned long long>(sn_cache_.hits), static_cast<unsigned long long>(sn_cache_.misses),
               static_cast<unsigned long long>(w->normal_calls));
    if (shd_.ws.check)
      CORE_LOG("render11 world normals check: positions %zu, repeats %llu: same %llu, differ > 2 deg %llu (> 10 deg "
               "%llu), largest %.1f deg", sn_check_.size(), static_cast<unsigned long long>(m.chk_seen),
               static_cast<unsigned long long>(m.chk_same), static_cast<unsigned long long>(m.chk_diff),
               static_cast<unsigned long long>(m.chk_big), m.chk_max);
    sn_meter_.samples = 0;
  }
}

void Device::hidden_keep(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx,
                         uint64_t ticks) {
  const Program* p = program(fvf);
  if (!p || g_hid->recs.size() >= 20000) return;
  HiddenRec r;
  r.kind = smooth_draw_ || gs_draw_ ? 0 : share_draw_ ? 1 : 2;
  r.stride = static_cast<UINT>(fvf_stride(fvf));
  r.v.assign(v, v + static_cast<size_t>(r.stride) * count);
  r.verts = count;
  const DWORD n = idx && nidx ? nidx : count;
  if (type == D3DPT_TRIANGLEFAN) {
    if (n < 3) return;
    r.idx.reserve((n - 2) * 3);
    for (DWORD i = 1; i + 1 < n; ++i)
      r.idx.insert(r.idx.end(), {static_cast<WORD>(idx && nidx ? idx[0] : 0), static_cast<WORD>(idx && nidx ? idx[i] : i),
                                 static_cast<WORD>(idx && nidx ? idx[i + 1] : i + 1)});
    r.tris = n - 2;
  } else {
    if (idx && nidx) r.idx.assign(idx, idx + nidx);
    r.topo = type == D3DPT_TRIANGLESTRIP ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    r.tris = type == D3DPT_TRIANGLESTRIP ? (n >= 3 ? n - 2 : 0) : n / 3;
  }
  r.vs = p->vs;
  r.il = p->layout;
  r.rs = bound_.rs;
  r.dsv = bound_.dsv;
  r.vc = vs_last_;
  r.vp = bound_.vp;
  r.ticks = ticks;
  r.item = g_hid->item, r.tag = g_hid->tag;
  g_hid->in_mirror = gpu_.mirror();
  r.group = (rs_[D3DRENDERSTATE_ZWRITEENABLE] ? 1u : 0u) | (rs_[D3DRENDERSTATE_ALPHABLENDENABLE] ? 2u : 0u) |
            ((rs_[D3DRENDERSTATE_ZFUNC] & 15u) << 2) | ((fvf & 0xfffffu) << 8);
  g_hid->recs.push_back(std::move(r));
}

bool Device::wn_gpu_bind(Gpu::Ctx& c) {
  if (wn_gpu_failed_) return false;
  smooth_frame();  // the meter's frame count and lines
  // Fast path (every draw while the world sun is smooth): bound, same world, same eye.
  if (gs_cur_ && gs_cur_ == wn_gs_.Get() && gs_seen_gen_ == gpu_.gs_gen() && wn_gpu_gen_ == Gpu::world_normals_gen() &&
      gs_cb_valid_ && gs_cb_last_[8] == static_cast<float>(cam_.inv_view[12]) &&
      gs_cb_last_[9] == static_cast<float>(cam_.inv_view[13]) && gs_cb_last_[10] == static_cast<float>(cam_.inv_view[14]))
    return true;
  const WorldSun& ws = Gpu::world_sun();
  uint32_t gen = 0;
  double build_ms = -1;
  const core::world_normals::World* wn = Gpu::world_normals(ws.tol, ws.crease_deg, &gen, &build_ms);
  if (!wn) return false;
  if (build_ms >= 0) {
    sn_meter_.build_ms = build_ms;
    CORE_LOG("render11 world normals: built %zu polygons, %zu welded vertices, grid cell %.0f items %zu, tol %.1f "
             "crease %.0f deg, %.1f ms (GPU lookup)", wn->polys.size(), wn->welded(), wn->cell(), wn->grid_items(),
             ws.tol, ws.crease_deg, build_ms);
  }
  ID3D11Device* dev = gpu_.dev();
  if (!wn_gs_) {
    ComPtr<ID3DBlob> code = gpu_.compile(kGsHlsl, "gs", "gs_5_0", nullptr);
    if (!code || FAILED(dev->CreateGeometryShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &wn_gs_))) {
      wn_gpu_failed_ = true;
      CORE_LOG("render11 world normals: geometry shader not made (CPU path kept)");
      return false;
    }
    D3D11_BUFFER_DESC cd = {};
    cd.Usage = D3D11_USAGE_DYNAMIC;
    cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    cd.ByteWidth = 48;
    if (FAILED(dev->CreateBuffer(&cd, nullptr, &wn_gs_cb_))) {
      wn_gpu_failed_ = true;
      return false;
    }
  }
  if (gen != wn_gpu_gen_) {
    const auto t0 = core::fast_clock::now();
    for (auto& s : wn_srv_) s.Reset();
    auto make = [&](const void* data, size_t count, UINT stride, ComPtr<ID3D11ShaderResourceView>& out) {
      if (!count) count = 1, data = nullptr;
      std::vector<uint8_t> zero;
      if (!data) zero.assign(stride, 0), data = zero.data();
      D3D11_BUFFER_DESC bd = {};
      bd.Usage = D3D11_USAGE_IMMUTABLE;
      bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
      bd.StructureByteStride = stride;
      bd.ByteWidth = static_cast<UINT>(count * stride);
      D3D11_SUBRESOURCE_DATA sd = {data, 0, 0};
      ComPtr<ID3D11Buffer> b;
      if (FAILED(dev->CreateBuffer(&bd, &sd, &b))) return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC vd = {};
      vd.Format = DXGI_FORMAT_UNKNOWN;
      vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      vd.Buffer.NumElements = static_cast<UINT>(count);
      return SUCCEEDED(dev->CreateShaderResourceView(b.Get(), &vd, &out));
    };
    std::vector<float> polys(wn->polys.size() * 16);
    for (size_t i = 0; i < wn->polys.size(); ++i) {
      const core::world_normals::Poly& p = wn->polys[i];
      float* o = &polys[16 * i];
      o[0] = p.n[0], o[1] = p.n[1], o[2] = p.n[2], o[3] = p.d;
      o[4] = p.lo[0], o[5] = p.lo[1], o[6] = p.lo[2];
      std::memcpy(&o[7], &p.first, 4);
      o[8] = p.hi[0], o[9] = p.hi[1], o[10] = p.hi[2];
      std::memcpy(&o[11], &p.count, 4);
      std::memcpy(&o[12], &wn->verts[3 * size_t(p.first)], 12);
      o[15] = 0;
    }
    const size_t nv = wn->verts.size() / 3;
    std::vector<float> nrm(nv * 4);
    for (size_t i = 0; i < nv; ++i) std::memcpy(&nrm[4 * i], &wn->normals[3 * i], 12);
    const bool ok = make(polys.data(), wn->polys.size(), 64, wn_srv_[0]) &&
                    make(wn->edges().data(), wn->edges().size() / 4, 16, wn_srv_[1]) &&
                    make(wn->fan().data(), wn->fan().size() / 4, 16, wn_srv_[2]) && make(nrm.data(), nv, 16, wn_srv_[3]) &&
                    make(wn->grid_start().data(), wn->grid_start().size(), 4, wn_srv_[4]) &&
                    make(wn->grid_items_list().data(), wn->grid_items_list().size(), 4, wn_srv_[5]);
    if (!ok) {
      wn_gpu_failed_ = true;
      CORE_LOG("render11 world normals: GPU lookup buffers not made (CPU path kept)");
      return false;
    }
    wn_gpu_gen_ = gen;
    gs_seen_gen_ = 0;  // bind the new views
    CORE_LOG("render11 world normals: GPU lookup data %zu polygons, %zu vertices, %zu grid items, %.1f ms",
             wn->polys.size(), nv, wn->grid_items_list().size(), core::fast_clock::ms(core::fast_clock::now() - t0));
  }
  const float tol = (std::max)(2.0f * ws.tol, 1.0f);
  float cbv[12] = {wn->grid_ox(), wn->grid_oz(), wn->cell(), tol, 0, 0, 0, 0,
                   static_cast<float>(cam_.inv_view[12]), static_cast<float>(cam_.inv_view[13]),
                   static_cast<float>(cam_.inv_view[14]), 0.98f};
  const uint32_t gx = static_cast<uint32_t>(wn->grid_gx()), gz = static_cast<uint32_t>(wn->grid_gz());
  std::memcpy(&cbv[4], &gx, 4);
  std::memcpy(&cbv[5], &gz, 4);
  if (!gs_cb_valid_ || std::memcmp(cbv, gs_cb_last_, sizeof cbv) != 0) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(c->Map(wn_gs_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
    std::memcpy(m.pData, cbv, sizeof cbv);
    c->Unmap(wn_gs_cb_.Get(), 0);
    std::memcpy(gs_cb_last_, cbv, sizeof cbv);
    gs_cb_valid_ = true;
  }
  if (gs_seen_gen_ != gpu_.gs_gen() || gs_cur_ != wn_gs_.Get()) {
    c->GSSetShader(wn_gs_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* v[6];
    for (int i = 0; i < 6; ++i) v[i] = wn_srv_[i].Get();
    c->GSSetShaderResources(0, 6, v);
    ID3D11Buffer* b[2] = {wn_gs_cb_.Get(), ps_cb_.Get()};
    c->GSSetConstantBuffers(0, 2, b);
    gs_seen_gen_ = gpu_.gs_gen();
    gs_cur_ = wn_gs_.Get();
  }
  return true;
}

const uint8_t* Device::smooth_vertices(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count,
                                       const WORD* idx, DWORD nidx) {
  namespace sn = core::smooth_normals;
  constexpr float kCosMatch = 0.98f;  // drawn face vs world polygon (~11 deg; reprojection noise on small triangles)
  const uint64_t t0 = core::fast_clock::now();
  smooth_frame();
  const WorldSun& ws = shd_.ws;
  uint32_t gen = 0;
  double build_ms = -1;
  const core::world_normals::World* wn = Gpu::world_normals(ws.tol, ws.crease_deg, &gen, &build_ms);
  if (build_ms >= 0) {
    sn_meter_.build_ms = build_ms;
    CORE_LOG("render11 world normals: built %zu polygons, %zu welded vertices, grid cell %.0f items %zu, tol %.1f "
             "crease %.0f deg, %.1f ms", wn->polys.size(), wn->welded(), wn->cell(), wn->grid_items(), ws.tol,
             ws.crease_deg, build_ms);
  }
  if (!wn) ++sn_meter_.no_world;
  if (wn && gen != sn_cache_gen_) sn_cache_.clear(), sn_cache_gen_ = gen;  // a new world: old answers go
  const UINT st = static_cast<UINT>(fvf_stride(fvf)), so = 16 + ((fvf & D3DFVF_DIFFUSE) ? 4 : 0);
  sn_copy_.assign(v, v + static_cast<size_t>(st) * count);
  sn_pos_.resize(size_t(count) * 3);
  sn_nrm_.resize(size_t(count) * 3);
  sn_owner_.assign(count, -2);
  const uint64_t tp = core::fast_clock::now();
  for (DWORD i = 0; i < count; ++i) {
    float s[4];
    std::memcpy(s, v + static_cast<size_t>(st) * i, sizeof s);  // x, y, z, rhw
    double w[3];
    core::reproject::to_world(cam_, s[0], s[1], s[3] > 0 ? s[3] : 1e-6, w);
    for (int k = 0; k < 3; ++k) sn_pos_[size_t(i) * 3 + k] = static_cast<float>(w[k]);
  }
  const float eye[3] = {static_cast<float>(cam_.inv_view[12]), static_cast<float>(cam_.inv_view[13]),
                        static_cast<float>(cam_.inv_view[14])};
  const DWORD n = idx && nidx ? nidx : count;
  auto at = [&](DWORD k) -> DWORD { return idx && nidx ? idx[k] : k; };
  const DWORD tris = type == D3DPT_TRIANGLELIST ? n / 3
                     : (type == D3DPT_TRIANGLESTRIP || type == D3DPT_TRIANGLEFAN) && n >= 3 ? n - 2 : 0;
  const float tol = (std::max)(2.0f * ws.tol, 1.0f);
  int last = -1;
  const uint64_t tt = core::fast_clock::now();
  sn_meter_.t_proj += tt - tp;
  for (DWORD t = 0; t < tris; ++t) {
    DWORD c[3];
    if (type == D3DPT_TRIANGLELIST) c[0] = at(3 * t), c[1] = at(3 * t + 1), c[2] = at(3 * t + 2);
    else if (type == D3DPT_TRIANGLESTRIP) c[0] = at(t), c[1] = at(t + 1), c[2] = at(t + 2);
    else c[0] = at(0), c[1] = at(t + 1), c[2] = at(t + 2);
    if (c[0] >= count || c[1] >= count || c[2] >= count) continue;
    const float* p0 = &sn_pos_[size_t(c[0]) * 3];
    const float* p1 = &sn_pos_[size_t(c[1]) * 3];
    const float* p2 = &sn_pos_[size_t(c[2]) * 3];
    float fn[3];
    if (!sn::Grid::face_normal(p0, p1, p2, eye, fn)) continue;
    const float l = std::sqrt(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
    // Slivers (T-junction fillers, far edge-on faces): their rebuilt normal is noise and may match a polygon upside
    // down; they set no vertex (run f56b2e_check3: a +Y floor got -Y). 2 x area / longest edge^2 < 0.01.
    float e2 = 0;
    for (int a = 0; a < 3; ++a) {
      const float* x = &sn_pos_[size_t(c[a]) * 3];
      const float* y = &sn_pos_[size_t(c[(a + 1) % 3]) * 3];
      e2 = (std::max)(e2, (x[0] - y[0]) * (x[0] - y[0]) + (x[1] - y[1]) * (x[1] - y[1]) + (x[2] - y[2]) * (x[2] - y[2]));
    }
    if (l < 0.01f * e2) {
      ++sn_meter_.slivers;
      continue;
    }
    const float u[3] = {fn[0] / l, fn[1] / l, fn[2] / l};
    const float mid[3] = {(p0[0] + p1[0] + p2[0]) / 3, (p0[1] + p1[1] + p2[1]) / 3, (p0[2] + p1[2] + p2[2]) / 3};
    // Neighbor triangles of a draw are mostly on the same polygon: the last hit first.
    int poly = -1;
    const uint64_t tl0 = core::fast_clock::now();
    if (wn && wn->holds(last, mid, u, tol, kCosMatch)) poly = last, ++sn_meter_.last_hits;
    else if (wn && g_poly_cache) poly = sn_cache_.find(*wn, mid, u, tol, kCosMatch);
    else if (wn) poly = wn->locate(mid, u, tol, kCosMatch);
    if (poly >= 0) last = poly;
    const uint64_t tl1 = core::fast_clock::now();
    sn_meter_.t_look += tl1 - tl0;
    if (wn) {
      if (poly >= 0) ++sn_meter_.matched;
      else {
        ++sn_meter_.unmatched;
        if (sn_meter_.samples < 3) {
          ++sn_meter_.samples;
          CORE_LOG("render11 world normals: off a world polygon: center (%.1f, %.1f, %.1f) normal (%.3f, %.3f, %.3f), "
                   "%lu vertices", mid[0], mid[1], mid[2], u[0], u[1], u[2], static_cast<unsigned long>(count));
        }
      }
    }
    // The side the eye is on, by the world polygon's own plane (not the drawn triangle's noisy normal).
    float side = 1;
    if (poly >= 0) {
      const core::world_normals::Poly& wp = wn->polys[size_t(poly)];
      side = wp.n[0] * eye[0] + wp.n[1] * eye[1] + wp.n[2] * eye[2] - wp.d < 0 ? -1.0f : 1.0f;
    }
    for (DWORD j : c) {
      int& o = sn_owner_[j];
      if (o != -2) {
        if (o != poly) ++sn_meter_.shared_other;
        continue;
      }
      o = poly;
      float* nj = &sn_nrm_[size_t(j) * 3];
      if (poly >= 0) {
        wn->normal_at(poly, &sn_pos_[size_t(j) * 3], nj);
        for (int k = 0; k < 3; ++k) nj[k] *= side;
      } else {
        std::memcpy(nj, u, sizeof u);
      }
      ++sn_meter_.verts;
    }
    sn_meter_.t_norm += core::fast_clock::now() - tl1;
  }
  sn_meter_.tris += tris;
  sn_meter_.t_tris += core::fast_clock::now() - tt;
  if (ws.check) {
    if (gen != sn_gen_) sn_check_.clear(), sn_gen_ = gen;
    for (DWORD i = 0; i < count; ++i) {
      if (sn_owner_[i] < 0) continue;  // flat or unused: not from the world
      const float* p = &sn_pos_[size_t(i) * 3];
      const float* q = &sn_nrm_[size_t(i) * 3];
      uint64_t key = 0;
      for (int k = 0; k < 3; ++k) key = key << 21 | (static_cast<uint64_t>(static_cast<int64_t>(std::floor(p[k] * 0.5f)) + (1 << 20)) & 0x1fffff);
      // Per polygon (a crease corner has one normal per face) and per side: seen from behind its plane a face takes the
      // other side (and is shade anyway, D248).
      const core::world_normals::Poly& op = wn->polys[size_t(sn_owner_[i])];
      const bool back = op.n[0] * eye[0] + op.n[1] * eye[1] + op.n[2] * eye[2] - op.d < 0;
      key ^= (static_cast<uint64_t>(sn_owner_[i] + 1) * 2 + (back ? 1 : 0)) * 0x9e3779b97f4a7c15ull;
      const uint32_t packed = sn::pack_normal(q, 0);
      auto r = sn_check_.emplace(key, packed);
      if (r.second) continue;
      ++sn_meter_.chk_seen;
      float a[3], b[3];
      for (int k = 0; k < 3; ++k) {
        a[k] = static_cast<float>((r.first->second >> (16 - 8 * k)) & 0xff) / 127.5f - 1;
        b[k] = static_cast<float>((packed >> (16 - 8 * k)) & 0xff) / 127.5f - 1;
      }
      const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
      const float c = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
      const float deg = std::acos((std::max)(-1.0f, (std::min)(1.0f, c))) * 57.2958f;
      if (deg > 2) ++sn_meter_.chk_diff;
      else ++sn_meter_.chk_same;
      if (deg > 10) {
        ++sn_meter_.chk_big;
        if (sn_meter_.chk_big <= 8) {
          const float* pn = wn->polys[size_t(sn_owner_[i])].n;
          CORE_LOG("render11 world normals check: differ %.0f deg at (%.1f, %.1f, %.1f) polygon %d flags %x n (%.2f, "
                   "%.2f, %.2f) first (%.2f, %.2f, %.2f) now (%.2f, %.2f, %.2f) eye (%.0f, %.0f, %.0f)", deg, p[0], p[1],
                   p[2], sn_owner_[i], wn->polys[size_t(sn_owner_[i])].flags, pn[0], pn[1], pn[2], a[0], a[1], a[2],
                   b[0], b[1], b[2], eye[0], eye[1], eye[2]);
        }
      }
      sn_meter_.chk_max = (std::max)(sn_meter_.chk_max, deg);
    }
  }
  static const float kUp[3] = {0, 1, 0};
  for (DWORD i = 0; i < count; ++i) {
    uint8_t* sp = sn_copy_.data() + static_cast<size_t>(st) * i + so;
    uint32_t spec;
    std::memcpy(&spec, sp, 4);
    spec = sn::pack_normal(sn_owner_[i] != -2 ? &sn_nrm_[size_t(i) * 3] : kUp, spec);
    std::memcpy(sp, &spec, 4);
  }
  ++sn_meter_.draws;
  sn_meter_.ticks += core::fast_clock::now() - t0;
  (void)gen;
  return sn_copy_.data();
}

// Water (F5.7b1): up to kWaterSamples triangle centers of a blended, Z-tested, no-Z-write pre-transformed draw go to
// the classifier (world positions rebuilt as for the census, core/reproject.h).
bool Device::water_classify(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx,
                            DWORD nidx, bool late) {
  water_draw_ = false;
  const WaterParams& wp = Gpu::water_params();
  if (!wp.on || !g_water_fn || gpu_.offscreen() || g_2d || (fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW ||
      rs_[D3DRENDERSTATE_ZENABLE] == D3DZB_FALSE || !target_->attached_z())
    return false;
  // Blended without Z write, or (held_take, F5.7b2b) opaque with Z write.
  if (late ? (rs_[D3DRENDERSTATE_ALPHABLENDENABLE] || !rs_[D3DRENDERSTATE_ZWRITEENABLE])
           : (!rs_[D3DRENDERSTATE_ALPHABLENDENABLE] || rs_[D3DRENDERSTATE_ZWRITEENABLE]))
    return false;
  const DWORD n = idx ? nidx : count;
  DWORD tris = 0;
  if (type == D3DPT_TRIANGLELIST) tris = n / 3;
  else if (type == D3DPT_TRIANGLESTRIP || type == D3DPT_TRIANGLEFAN) tris = n >= 3 ? n - 2 : 0;
  if (!tris) return false;
  const uint64_t t0 = core::fast_clock::now();
  WaterStats& ws = Gpu::water_counters();
  ++ws.candidates;
  sync_camera();
  const core::reproject::Camera& cam = cam_;
  float pts[kWaterSamples * 3];
  size_t np = 0;
  if (cam.ok) {
    const UINT stride = static_cast<UINT>(fvf_stride(fvf));
    const DWORD want = (std::min)(tris, DWORD(kWaterSamples));
    for (DWORD k = 0; k < want; ++k) {
      const DWORD t = static_cast<DWORD>((uint64_t(k) * 2 + 1) * tris / (uint64_t(want) * 2));  // spread evenly
      DWORD a, b, c;
      if (type == D3DPT_TRIANGLELIST) a = t * 3, b = a + 1, c = a + 2;
      else if (type == D3DPT_TRIANGLESTRIP) a = t, b = t + 1, c = t + 2;
      else a = 0, b = t + 1, c = t + 2;
      double sum[3] = {};
      bool ok = true;
      for (DWORD e : {a, b, c}) {
        const DWORD vi = idx ? DWORD(idx[e]) : e;
        if (vi >= count) { ok = false; break; }
        float q[4];
        std::memcpy(q, v + static_cast<size_t>(vi) * stride, 16);
        if (!(q[3] > 0)) { ok = false; break; }
        double w[3];
        core::reproject::to_world(cam, q[0], q[1], q[3], w);
        for (int j = 0; j < 3; ++j) sum[j] += w[j];
      }
      if (!ok) continue;
      for (int j = 0; j < 3; ++j) pts[np * 3 + j] = static_cast<float>(sum[j] / 3.0);
      ++np;
    }
  }
  WaterClass wc;
  RainState rain_any;
  const bool rain_live = wp.rain_on && Gpu::rain_now(&rain_any);
  const bool is_water = np && g_water_fn(pts, np, &wc) &&
                        (wc.reflect > 0 || wc.clear > 0 || wp.depth_view || (wp.wave_on && wc.wave > 0) ||
                         wp.shore > 0 || rain_live) &&
                        (!late || wc.hold);
  ws.classify_ms += core::fast_clock::ms(core::fast_clock::now() - t0);
  if (!is_water) return false;
  ++ws.water;
  // Mirror plane weight: the draw's screen pixels (F5.7e, D365), all its triangles.
  double area = 0;
  {
    const UINT stride = static_cast<UINT>(fvf_stride(fvf));
    auto at = [&](DWORD e, float* xy) {
      const DWORD vi = idx ? DWORD(idx[e]) : e;
      if (vi >= count) return false;
      std::memcpy(xy, v + static_cast<size_t>(vi) * stride, 8);
      return true;
    };
    for (DWORD t = 0; t < tris; ++t) {
      DWORD a, b, c;
      if (type == D3DPT_TRIANGLELIST) a = t * 3, b = a + 1, c = a + 2;
      else if (type == D3DPT_TRIANGLESTRIP) a = t, b = t + 1, c = t + 2;
      else a = 0, b = t + 1, c = t + 2;
      float pa[2], pb[2], pc[2];
      if (at(a, pa) && at(b, pb) && at(c, pc))
        area += core::water_reflect::tri_area(pa[0], pa[1], pb[0], pb[1], pc[0], pc[1]);
    }
  }
  Gpu::water_plane_note(wc.plane_y, static_cast<uint64_t>(area + 0.5), counters().presents);
  if (wc.clear > 0) ++ws.clear;
  water_draw_ = true, water_ = wc;
  return true;
}

// Opaque water (F5.7b2b): true = the draw is kept for held_flush. Cheap test first: its first vertex lies in the y range
// of an opaque water (set_water_hold). One-pass surfaces only: a lightmap alone (stage 0) is followed by its color pass.
bool Device::held_take(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx) {
  if (g_water_hold.empty() || held_now_ || g_2d || share_draw_ || (fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZRHW ||
      rs_[D3DRENDERSTATE_ZENABLE] == D3DZB_FALSE || !rs_[D3DRENDERSTATE_ZWRITEENABLE] ||
      rs_[D3DRENDERSTATE_ALPHABLENDENABLE] || rs_[D3DRENDERSTATE_ALPHATESTENABLE] || gpu_.offscreen() ||
      (tex_[0] && tex_[0]->top()->soft()))
    return false;
  off_sync();
  sync_camera();
  float q[4];
  std::memcpy(q, v, sizeof q);
  if (!cam_.ok || !(q[3] > 0)) return false;
  double w[3];
  core::reproject::to_world(cam_, q[0], q[1], q[3], w);
  bool in = false;
  for (size_t i = 0; i + 1 < g_water_hold.size() && !in; i += 2) in = w[1] >= g_water_hold[i] && w[1] <= g_water_hold[i + 1];
  if (!in || !water_classify(type, fvf, v, count, idx, nidx, true)) return false;
  water_draw_ = false;
  if (held_.size() == held_n_) held_.emplace_back();
  Held& h = held_[held_n_++];
  h.type = type, h.fvf = fvf, h.count = count;
  h.v.assign(v, v + static_cast<size_t>(fvf_stride(fvf)) * count);
  if (idx) h.idx.assign(idx, idx + nidx);
  else h.idx.clear();
  std::memcpy(h.rs, rs_, sizeof h.rs);
  std::memcpy(h.tss, tss_, sizeof h.tss);
  for (int s = 0; s < 2; ++s) {
    h.tex[s] = tex_[s];
    if (h.tex[s]) h.tex[s]->AddRef();
  }
  h.world = world_, h.view = view_, h.proj = proj_, h.vp = vp_;
  h.span = g_receiver_span, h.cls = water_;
  ++Gpu::water_counters().held;
  return true;
}

// The opaque scene is done: the client draws its first translucent surface (blended, Z test on, no Z write; not the
// color multiply pass) or 2D. The translucent waters start here too, so one Z copy holds the bottom of all of them.
bool Device::held_due() const {
  if (gpu_.offscreen()) return false;
  if (g_2d) return true;
  return rs_[D3DRENDERSTATE_ALPHABLENDENABLE] && rs_[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE &&
         !rs_[D3DRENDERSTATE_ZWRITEENABLE] &&
         !(rs_[D3DRENDERSTATE_SRCBLEND] == D3DBLEND_ZERO && rs_[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_SRCCOLOR);
}

void Device::held_flush() {
  off_sync();
  const size_t n = held_n_;
  held_n_ = 0;
  // Lower planes first: a fountain's upper basin is seen over its lower one.
  std::stable_sort(held_.begin(), held_.begin() + static_cast<ptrdiff_t>(n),
                   [](const Held& a, const Held& b) { return a.cls.plane_y < b.cls.plane_y; });
  const bool was_2d = g_2d;
  g_2d = false;
  auto swap_state = [this](Held& h) {
    for (int i = 0; i < 256; ++i) std::swap(h.rs[i], rs_[i]);
    for (int st = 0; st < 2; ++st) {
      for (int i = 0; i < 32; ++i) std::swap(h.tss[st][i], tss_[st][i]);
      std::swap(h.tex[st], tex_[st]);
    }
    std::swap(h.world, world_), std::swap(h.view, view_), std::swap(h.proj, proj_), std::swap(h.vp, vp_);
    std::swap(h.span, g_receiver_span);
    ++xf_serial_;
    state_dirty_ = other_dirty_ = true;
    reuse_.ok = false;
  };
  for (size_t i = 0; i < n; ++i) {
    Held& h = held_[i];
    held_now_ = &h;
    swap_state(h);
    draw_now(h.type, h.fvf, h.v.data(), h.count, h.idx.empty() ? nullptr : h.idx.data(), static_cast<DWORD>(h.idx.size()));
    swap_state(h);
    held_now_ = nullptr;
    for (Surface*& t : h.tex) {
      if (t) t->Release();
      t = nullptr;
    }
  }
  g_2d = was_2d;
}

// Wave slope map (F5.7f1, core::water_wave): R8G8 signed, full mip chain, wrap sampler; built once (~10 ms). A
// failure leaves the waves off (wave_srv_ null).
void Device::make_waves() {
  namespace ww = core::water_wave;
  std::vector<float> sx, sz, sh;
  ww::make_slopes(ww::kSize, 0x5eed, &sx, &sz, &sh);
  std::vector<std::vector<int16_t>> lv;
  int n = ww::kSize;
  for (;;) {
    std::vector<int16_t> t(size_t(n) * n * 4);
    for (size_t i = 0; i < size_t(n) * n; ++i)
      t[4 * i] = ww::encode16(sx[i], ww::kRange), t[4 * i + 1] = ww::encode16(sz[i], ww::kRange),
      t[4 * i + 2] = ww::encode16(sh[i], ww::kHeightRange);
    lv.push_back(std::move(t));
    if (n == 1) break;
    std::vector<float> hx, hz, hy;
    ww::half(n, sx, &hx), ww::half(n, sz, &hz), ww::half(n, sh, &hy);
    sx.swap(hx), sz.swap(hz), sh.swap(hy);
    n /= 2;
  }
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = td.Height = ww::kSize;
  td.MipLevels = static_cast<UINT>(lv.size());
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R16G16B16A16_SNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_IMMUTABLE;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  std::vector<D3D11_SUBRESOURCE_DATA> sd(lv.size());
  for (size_t i = 0; i < lv.size(); ++i) sd[i].pSysMem = lv[i].data(), sd[i].SysMemPitch = UINT((ww::kSize >> i) * 8);
  ComPtr<ID3D11Texture2D> tex;
  if (FAILED(gpu_.dev()->CreateTexture2D(&td, sd.data(), &tex)) ||
      FAILED(gpu_.dev()->CreateShaderResourceView(tex.Get(), nullptr, &wave_srv_))) {
    wave_srv_.Reset();
    return;
  }
  D3D11_SAMPLER_DESC smp = {};
  smp.Filter = D3D11_FILTER_ANISOTROPIC;
  smp.MaxAnisotropy = 8;
  smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
  smp.MaxLOD = D3D11_FLOAT32_MAX;
  if (FAILED(gpu_.dev()->CreateSamplerState(&smp, &wave_smp_))) wave_srv_.Reset();
}

void Device::water_bind(Gpu::Ctx& c, ID3D11ShaderResourceView* const srv[2]) {
  const core::reproject::Camera& cam = cam_;
  const WaterParams& wp = Gpu::water_params();
  WaterConst k = {};
  for (int i = 0; i < 16; ++i) k.view[i] = static_cast<float>(cam.view[i]);
  k.pr[0] = float(cam.p11), k.pr[1] = float(cam.p22), k.pr[2] = float(cam.p31), k.pr[3] = float(cam.p32);
  k.pz[0] = float(cam.p33 / cam.p34), k.pz[1] = float(cam.p43 / cam.p34), k.pz[2] = float(cam.p34), k.pz[3] = water_.plane_y;
  k.vp[0] = float(cam.cx), k.vp[1] = float(cam.cy), k.vp[2] = float(cam.hw), k.vp[3] = float(cam.hh);
  k.box[0] = float(vp_.dwX), k.box[1] = float(vp_.dwY), k.box[2] = float(vp_.dwX + vp_.dwWidth),
  k.box[3] = float(vp_.dwY + vp_.dwHeight);
  k.sc[0] = gpu_.scale_x(), k.sc[1] = gpu_.scale_y(), k.sc[2] = float(gpu_.texture_width()),
  k.sc[3] = float(gpu_.texture_height());
  for (int i = 0; i < 3; ++i) k.eye[i] = static_cast<float>(cam.inv_view[12 + i]);
  k.eye[3] = water_.reflect;
  k.opt[0] = wp.f0, k.opt[2] = wp.fresnel ? 1.0f : 0.0f, k.opt[3] = wp.planar ? 1.0f : 0.0f;
  k.clr[0] = water_.clear, k.clr[1] = water_.depth, k.clr[2] = wp.depth_view ? 1.0f : 0.0f;
  k.clr[3] = held_now_ ? 1.0f : 0.0f;
  k.lft[0] = wp.depth_view ? 0.0f : water_.lift, k.lft[1] = water_.lift_limit;
  k.lft[2] = wp.depth_view || water_.bright == 1.0f ? 0.0f : water_.bright;
  if (wp.unfog && !wp.depth_view && g_water_fog.frame == counters().presents && g_water_fog.end > g_water_fog.start) {
    k.fog[0] = 1.0f, k.fog[1] = g_water_fog.start, k.fog[2] = g_water_fog.end;
    for (int i = 0; i < 3; ++i) k.fogc[i] = g_water_fog.rgb[i];
    ++Gpu::water_counters().unfog;
    k.lamp[3] = wp.haze;
  }
  // Planar (F5.7d2): the mirror image of this frame when it fits this water's plane and viewport (D337).
  ID3D11ShaderResourceView* mi = nullptr;
  if ((wp.planar || wp.sky) && water_.reflect > 0) {
    int mw = 0, mh = 0;
    mi = gpu_.mirror_image(water_.plane_y, static_cast<int>(vp_.dwWidth), static_cast<int>(vp_.dwHeight), &mw, &mh);
    ++(mi ? Gpu::water_counters().planar : Gpu::water_counters().no_mirror);
    if (!mi) Gpu::water_counters().miss_plane = water_.plane_y;
    if (mi) k.mir[0] = 1.0f, k.mir[1] = float(mw), k.mir[2] = float(mh), k.mir[3] = gpu_.mirror_sky() ? 1.0f : 0.0f;
    if (mi && wp.planar && gpu_.mirror_sky()) mi = nullptr, k.mir[0] = 0;  // the mode changed inside this frame
  }
  // Not on opaque waters drawn late (fountains, wells): walled basins, shallow enough to fade out whole (D448).
  k.shore[0] = wp.depth_view || held_now_ ? 0.0f : wp.shore;
  // Waves (F5.7f1, D370): this water's strength and size, layer offsets by the clock, the sun for the highlight.
  // Rain drops (F5.7f2) bend the same normal: with drops and no waves the slope strength stays 0 and the rest (bend,
  // shade, highlight, sun) is still set.
  const double t = core::fast_clock::ms(core::fast_clock::now()) * 0.001;
  const bool waves = wave_srv_ && wp.wave_on && water_.wave > 0 && !wp.depth_view;
  RainState rain;
  const bool drops = wp.rain_on && !wp.depth_view && Gpu::rain_now(&rain);
  if (waves) {
    k.wv0[0] = water_.wave, k.wv1[0] = water_.wave_size, k.wv1[1] = wp.wave_fade;
    float* lo[2] = {k.wlo0, k.wlo1};
    for (int i = 0; i < 4; ++i) {
      double u = 0, v = 0;
      core::water_wave::layer_offset(i, t, water_.wave_size, wp.wave_speed, &u, &v);
      lo[i / 2][(i % 2) * 2] = float(u), lo[i / 2][(i % 2) * 2 + 1] = float(v);
    }
    if (wp.wave_style) {
      if (water_.wave_plain > 0 && tex_[0] && tex_[0]->average(k.avg)) {
        k.avg[3] = water_.wave_plain;
        ++Gpu::water_counters().plain;
      }
      k.wv3[0] = wp.wave_ripple, k.wv3[1] = wp.wave_sky, k.wv3[2] = wp.wave_cell, k.wv3[3] = wp.wave_crisp ? 1.0f : 0.0f;
      for (int i = 0; i < 2; ++i) {
        double u = 0, v = 0;
        core::water_wave::fine_offset(i, t, water_.wave_size, wp.wave_speed, &u, &v);
        k.wlo2[i * 2] = float(u), k.wlo2[i * 2 + 1] = float(v);
      }
    }
    ++Gpu::water_counters().waves;
  }
  if (drops) {
    core::water_rain::Params rp;
    rp.cell = (std::max)(wp.rain_cell, 8.0f), rp.life = (std::max)(wp.rain_life, 0.1f);
    rp.width = (std::max)(wp.rain_width, 0.25f);
    k.rn0[0] = rain.density * wp.rain_density;
    k.rn0[1] = float(std::fmod(t, 4096.0 * rp.life));  // float time: wrapped on a whole number of lives
    k.rn0[2] = wp.rain_strength, k.rn0[3] = rp.cell;
    k.rn1[0] = rp.life, k.rn1[1] = core::water_rain::speed(rp), k.rn1[2] = rp.width, k.rn1[3] = rain.view_dist;
    for (int i = 0; i < 4; ++i) k.rb[i] = rain.box[i];
    if (k.rn0[0] > 0) ++Gpu::water_counters().rain;
  }
  if (waves || (drops && k.rn0[0] > 0)) {
    k.wv0[1] = wp.wave_bend, k.wv0[2] = wp.wave_shade, k.wv0[3] = wp.wave_spec, k.wv1[2] = wp.wave_sharp;
    k.wv2[0] = wp.wave_relief, k.wv2[1] = wp.wave_tint, k.wv2[2] = wp.wave_glow, k.wv2[3] = wp.wave_style ? 1.0f : 0.0f;
    const WorldSun& ws = Gpu::world_sun();
    const ShadowParams& shp = Gpu::shadow_params();
    if (ws.on || shp.on) {
      for (int i = 0; i < 3; ++i) k.wsl[i] = ws.on ? ws.toward[i] : shp.light[i];
      k.wsl[3] = ws.on ? ws.day : (ws.none ? 0.0f : 1.0f);
    }
    if (!ws.on && ws.none && wp.wave_style) {
      k.lamp[0] = float(Gpu::lamps_near(k.eye, kWaterLamps, k.lp, k.lc));
      k.lamp[1] = wp.lamp, k.lamp[2] = (std::max)(wp.sheen, 0.001f);
    }
  }
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(c->Map(wt_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
    std::memcpy(m.pData, &k, sizeof k);
    c->Unmap(wt_cb_.Get(), 0);
  }
  ID3D11Buffer* b = wt_cb_.Get();
  c->PSSetConstantBuffers(2, 1, &b);
  c->PSSetShaderResources(9, 2, srv);
  c->PSSetShaderResources(11, 1, &mi);
  ID3D11ShaderResourceView* wv = wave_srv_.Get();
  ID3D11SamplerState* ws = wave_smp_.Get();
  c->PSSetShaderResources(14, 1, &wv);
  c->PSSetSamplers(2, 1, &ws);
}

HRESULT Device::draw(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx, DWORD nidx) {
  const uint64_t a = core::fast_clock::now();
  if (held_n_ && held_due()) held_flush();
  const bool main_probe = g_main_probe && !gpu_.offscreen() && !g_2d && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW;
  if (main_probe || ((g_draw_probe[0] || g_draw_probe[1]) && gpu_.mirror() && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW)) {
    DrawProbe p;
    p.type = static_cast<uint32_t>(type), p.fvf = fvf, p.count = count, p.v = v;
    std::memcpy(p.view, &view_._11, sizeof p.view);
    std::memcpy(p.proj, &proj_._11, sizeof p.proj);
    p.vp[0] = float(vp_.dwX), p.vp[1] = float(vp_.dwY), p.vp[2] = float(vp_.dwWidth), p.vp[3] = float(vp_.dwHeight);
    p.tex[0] = static_cast<IDirectDrawSurface7*>(tex_[0]), p.tex[1] = static_cast<IDirectDrawSurface7*>(tex_[1]);
    p.idx = idx, p.nidx = idx ? nidx : 0;
    p.rs[kPsCull] = rs_[D3DRENDERSTATE_CULLMODE], p.rs[kPsBlend] = rs_[D3DRENDERSTATE_ALPHABLENDENABLE];
    p.rs[kPsSrcBlend] = rs_[D3DRENDERSTATE_SRCBLEND], p.rs[kPsDestBlend] = rs_[D3DRENDERSTATE_DESTBLEND];
    p.rs[kPsAlphaTest] = rs_[D3DRENDERSTATE_ALPHATESTENABLE], p.rs[kPsAlphaRef] = rs_[D3DRENDERSTATE_ALPHAREF];
    p.rs[kPsZWrite] = rs_[D3DRENDERSTATE_ZWRITEENABLE], p.rs[kPsZEnable] = rs_[D3DRENDERSTATE_ZENABLE];
    static_assert(sizeof(DWORD) == sizeof(uint32_t), "state arrays");
    p.rs_all = reinterpret_cast<const uint32_t*>(rs_);
    p.tss_all = reinterpret_cast<const uint32_t*>(tss_[0]);
    if (main_probe) {
      g_main_probe(p);
    } else {
      g_probe_dev = this;
      for (int k = 0; k < 2; ++k)  // slot 0 (world polygons) never had indexed draws
        if (g_draw_probe[k] && (k == 1 || !idx)) g_draw_probe[k](p);
      g_probe_dev = nullptr;
    }
  }
  const HRESULT hr = draw_impl(type, fvf, v, count, idx, nidx);
  const uint64_t t = core::fast_clock::now() - a;
  g_draw_ticks += t;
  if (g_mcensus.on && gpu_.mirror()) mirror_census_draw(type, fvf, count, t, a);
  return hr;
}

// Mirror census (F5.7h): mirror-pass draws grouped by the client's call sites, FVF, textures and blend.
void Device::mirror_census_draw(D3DPRIMITIVETYPE type, DWORD fvf, DWORD count, uint64_t ticks, uint64_t start) {
  uintptr_t sites[2] = {};
  const int ns = dd_->options().draw_sites ? dd_->options().draw_sites(sites, 2) : 0;
  char key[160];
  std::snprintf(key, sizeof key, "sites %lx %lx | type %d fvf %03lx tex %d%d blend %lu atest %lu zw %lu",
                static_cast<unsigned long>(ns > 0 ? sites[0] : 0), static_cast<unsigned long>(ns > 1 ? sites[1] : 0),
                static_cast<int>(type), fvf, tex_[0] ? 1 : 0, tex_[1] ? 1 : 0, rs_[D3DRENDERSTATE_ALPHABLENDENABLE],
                rs_[D3DRENDERSTATE_ALPHATESTENABLE], rs_[D3DRENDERSTATE_ZWRITEENABLE]);
  MirrorCensusGroup& g = g_mcensus.groups[key];
  ++g.draws, g.vertices += count, g.ticks += ticks;
  if (g_mcensus.last_end && start > g_mcensus.last_end) g.gap += start - g_mcensus.last_end;
  g_mcensus.last_end = core::fast_clock::now();
}

bool Device::redraw_side(int side, D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count) {
  if (!gpu_.mirror() || !gpu_.set_mirror_side(side)) return false;
  const bool xyz = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZ;
  const D3DMATRIX keep = world_;
  if (xyz) world_ = identity(), ++xf_serial_;
  const HRESULT hr = draw_impl(type, fvf, v, count, nullptr, 0);
  if (xyz) world_ = keep, ++xf_serial_;
  gpu_.set_mirror_side(0);
  return hr == D3D_OK;
}

bool Device::draw_world(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count) {
  if (!gpu_.mirror() || (fvf & D3DFVF_POSITION_MASK) != D3DFVF_XYZ) return false;
  // WORLD set to identity only when it is not (each change re-sends the transforms on the next draw).
  static const D3DMATRIX kId = identity();
  const bool swap = std::memcmp(&world_, &kId, sizeof kId) != 0;
  const D3DMATRIX keep = world_;
  if (swap) world_ = kId, ++xf_serial_;
  const HRESULT hr = draw(type, fvf, v, count, nullptr, 0);
  if (swap) world_ = keep, ++xf_serial_;
  return hr == D3D_OK;
}

// Mirror prop piece from GPU-kept buffers (F5.7h2b2a, D538): the client's state with the piece's own texture and
// render states, WORLD identity, drawn by the world-space (XYZ, diffuse, specular, one u/v) program's pixel path; the
// vertex stage is the SKIN variant (node palette, colors per source vertex, u/v adds).
bool Device::skin_side(int side, const SkinDraw& d) {
  if (!gpu_.mirror() || !d.piece || !d.nodes || !d.colors) return false;
  if (!skin_program_.vs) {
    if (skin_program_failed_) return false;
    skin_program_failed_ = true;
    const D3D_SHADER_MACRO defs[] = {{"SKIN", "1"}, {"TEXCOUNT", "1"}, {nullptr, nullptr}};
    const D3D11_INPUT_ELEMENT_DESC el[6] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"BLENDINDICES", 0, DXGI_FORMAT_R32_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32_UINT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32_FLOAT, 0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    ComPtr<ID3DBlob> code = gpu_.compile(kVsHlsl, "vs", "vs_4_0", defs);
    if (!code ||
        FAILED(gpu_.dev()->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                              &skin_program_.vs)) ||
        FAILED(gpu_.dev()->CreateInputLayout(el, 6, code->GetBufferPointer(), code->GetBufferSize(),
                                             &skin_program_.layout))) {
      skin_program_.vs.Reset();
      CORE_LOG("render11: skinned mirror prop program failed");
      return false;
    }
    skin_program_failed_ = false;
    skin_program_.stride = 56;
    CORE_LOG("render11: skinned mirror prop program made");
  }
  Surface* tex = static_cast<Surface*>(const_cast<IDirectDrawSurface7*>(static_cast<const IDirectDrawSurface7*>(d.tex)));
  if (tex && !surface_alive(tex)) return false;
  if (!gpu_.set_mirror_side(side)) return false;
  // The piece's texture and states in place of the client's for this draw, then back.
  static const D3DMATRIX kId = identity();
  const D3DMATRIX keep_world = world_;
  Surface* keep_tex[2] = {tex_[0], tex_[1]};
  const D3DRENDERSTATETYPE st[] = {D3DRENDERSTATE_CULLMODE,       D3DRENDERSTATE_ALPHABLENDENABLE,
                                   D3DRENDERSTATE_SRCBLEND,       D3DRENDERSTATE_DESTBLEND,
                                   D3DRENDERSTATE_ALPHATESTENABLE, D3DRENDERSTATE_ALPHAREF,
                                   D3DRENDERSTATE_ZWRITEENABLE,   D3DRENDERSTATE_ZENABLE};
  static_assert(sizeof st / sizeof st[0] == kProbeStates, "ProbeState order");
  DWORD keep_all[256], keep_tss[2][32];
  if (d.rs_all) std::memcpy(keep_all, rs_, sizeof keep_all), std::memcpy(rs_, d.rs_all, sizeof rs_);
  if (d.tss_all) std::memcpy(keep_tss, tss_, sizeof keep_tss), std::memcpy(tss_, d.tss_all, sizeof keep_tss);
  DWORD keep_rs[kProbeStates];
  for (int i = 0; i < kProbeStates; ++i) keep_rs[i] = rs_[st[i]], rs_[st[i]] = d.rs[i];
  world_ = kId, ++xf_serial_;
  tex_[0] = tex;
  tex_[1] = nullptr;
  state_dirty_ = other_dirty_ = true;
  reuse_.ok = false;
  share_draw_ = false, water_draw_ = false, smooth_draw_ = false;
  fog_kind_ = -1;
  DWORD fvf = D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1;
  SkinDraw dl = d;
  // Map lamps per pixel (F5.6d2): the lamp pixel shader reads this frame's set table.
  if (d.lamp_set >= 0 && g_lamps && lamp_upload() && static_cast<uint32_t>(d.lamp_set) < lamp_up_) fvf |= kFvfLamp;
  else dl.lamp_set = -1;
  bool ok = prepare(fvf);
  if (ok) ok = gpu_.skin_mirror(dl, skin_program_.vs.Get(), skin_program_.layout.Get());
  for (int i = 0; i < kProbeStates; ++i) rs_[st[i]] = keep_rs[i];
  if (d.rs_all) std::memcpy(rs_, keep_all, sizeof keep_all);
  if (d.tss_all) std::memcpy(tss_, keep_tss, sizeof keep_tss);
  tex_[0] = keep_tex[0], tex_[1] = keep_tex[1];
  world_ = keep_world, ++xf_serial_;
  state_dirty_ = other_dirty_ = true;
  reuse_.ok = false;
  gpu_.set_mirror_side(0);
  return ok;
}

HRESULT Device::draw_impl(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx,
                          DWORD nidx) {
  fog_kind_ = -1;
  if (g_poly.n > 3 && type == D3DPT_TRIANGLEFAN && fvf == 0x1c4 && !idx && v && count >= 3 && !g_2d &&
      (!gpu_.offscreen() || gpu_.mirror()) && refan_timed(v, count)) {
    type = D3DPT_TRIANGLELIST;
    v = reinterpret_cast<const uint8_t*>(fan_out_.data());
    count = static_cast<DWORD>(fan_out_.size() / 8);
  }
  const HRESULT hr = draw_now(type, fvf, v, count, idx, nidx);
  if (g_fogc_every && fog_kind_ >= 0 && cam_.ok && hr == D3D_OK && v) fog_check(fvf, v, count);
  if (gpu_.offscreen()) {  // not the game image: no pick or census
    if (hr == D3D_OK && v && count) {
      if (gpu_.static_pass() >= 0) {
        gpu_.note_static_state(rs_[D3DRENDERSTATE_ALPHABLENDENABLE] != 0, rs_[D3DRENDERSTATE_ZWRITEENABLE] != 0,
                               rs_[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE, rs_[D3DRENDERSTATE_ALPHATESTENABLE] != 0);
        gpu_.note_static_draw(view_, proj_, fvf, v, count, static_cast<UINT>(fvf_stride(fvf)));
      } else if (gpu_.mirror()) {
        ++gpu_.mirror_stats().draws, gpu_.mirror_stats().vertices += count;
      } else {
        ++gpu_.off_stats().draws, gpu_.off_stats().vertices += count;
        note_tile_state(type, count, nidx);
        gpu_.note_sun_draw(view_, proj_, vp_, fvf, v, count, static_cast<UINT>(fvf_stride(fvf)));
      }
    }
    return hr;
  }
  if (g_pick.armed && hr == D3D_OK && v && count) pick_draw(type, fvf, v, count, idx, nidx);
  if (g_census.armed && hr == D3D_OK && v && count) census_draw(type, fvf, v, count, idx, nidx);
  return hr;
}

Device::Reuse Device::reuse_key(DWORD fvf) {
  Reuse k;
  k.epoch = gpu_.epoch(), k.xf = xf_serial_, k.params = g_param_serial.load(std::memory_order_relaxed);
  k.floor = soft_floor_gen(), k.srv = gpu_.srv_gen(), k.gs = gpu_.gs_gen();
  k.shadow = gpu_.shadow_data_key();
  k.fvf = fvf;
  k.span = g_receiver_span, k.share = share_draw_, k.off = gpu_.offscreen(), k.fog = fog_radial();
  if (k.fog) k.fog_start = *g_fog.start, k.fog_end = *g_fog.end;
  k.z = target_->attached_z();
  return k;
}

// True when the state bound by the last prepare() is what this draw needs; adds the draw to the meters.
bool Device::reuse_state(DWORD fvf, bool strict) {
  const Reuse& r = reuse_;
  reuse_tex_ = false, reuse_chk_ = 0;
  if (!r.ok) return ++g_merge.no_reuse, false;
  if (fvf != r.fvf || xf_serial_ != r.xf) return ++g_merge.moved, false;
  const bool set = state_dirty_;
  if (set) {
    // Something was set since: still the same state when every value is back (F5.5ib5a). Textures may differ in what
    // they show, not in kind (format, soft, first level): the shader constants and samplers depend on it.
    if (strict || !g_draw_reuse) return ++g_merge.dirty, false;
    if (other_dirty_ && (std::memcmp(keep_rs_, rs_, sizeof keep_rs_) != 0 || std::memcmp(keep_tss_, tss_, sizeof keep_tss_) != 0))
      return ++g_merge.dirty, false;
    for (int s = 0; s < 3; ++s)
      if (!(tex_kind(tex_[s]) == keep_tex_[s])) return ++g_merge.tex_unlike, false;
  }
  const Reuse k = reuse_key(fvf);
  if (k.epoch != r.epoch || k.params != r.params || k.floor != r.floor || k.srv != r.srv || k.gs != r.gs ||
      k.shadow != r.shadow || k.span != r.span || k.share != r.share || k.off != r.off || k.fog != r.fog ||
      k.fog_start != r.fog_start || k.fog_end != r.fog_end || k.z != r.z)
    return ++g_merge.moved, false;
  // What prepare() does besides binding: pending CPU writes to the target, uploads of textures written since.
  if (!k.off) gpu_.before_gpu_write();
  ID3D11ShaderResourceView* srv[2] = {};
  for (int s = 0; s < 2; ++s) {
    if (tex_[s] && tss_[s][D3DTSS_COLOROP] != D3DTOP_DISABLE) srv[s] = tex_[s]->texture_view();
    if (!srv[s] != !bound_.srv[s]) return ++g_merge.tex_unlike, false;
    reuse_tex_ = reuse_tex_ || srv[s] != bound_.srv[s];
  }
  if (gpu_.epoch() != r.epoch || (reuse_tex_ && !set)) return ++g_merge.moved, false;
  if (set && g_draw_reuse == 2) {
    reuse_chk_ = reuse_tex_ ? 2 : 1;
    return false;
  }
  if (reuse_tex_) {
    gpu_.ctx_ref()->PSSetShaderResources(0, 2, srv);  // sends the waiting batch first
    std::memcpy(bound_.srv, srv, sizeof srv);
    ++g_merge.tex_fast;
  }
  state_dirty_ = other_dirty_ = false;
  ShadowStats& sc = Gpu::shadow_counters();
  sc.receiver_draws += r.receiver, sc.span_draws += r.in_span, sc.shadowed_draws += r.shadowed, sc.char_draws += r.chr;
  counters().a2c_draws += r.a2c;
  g_fog_stats.draws += r.fog_px;
  sn_meter_.gpu_draws += r.gs_draw;
  return true;
}

// True when this water draw (water_) can go out with the water draw before it: same bound state, same class, the same
// plane but for the noise of rebuilding it from the screen (it feeds the shore fade and the reflection).
bool Device::reuse_water(DWORD fvf) {
  constexpr float kPlaneSame = 0.05f;  // world units
  const Reuse& r = reuse_;
  if (!r.ok || !r.water || r.frame != counters().presents) return false;
  const WaterClass &a = r.wc, &b = water_;
  if (std::fabs(a.plane_y - b.plane_y) > kPlaneSame || a.reflect != b.reflect || a.clear != b.clear ||
      a.depth != b.depth || a.lift != b.lift || a.lift_limit != b.lift_limit || a.bright != b.bright ||
      a.wave != b.wave || a.wave_size != b.wave_size || a.wave_plain != b.wave_plain || !reuse_state(fvf, true))
    return false;
  WaterStats& s = Gpu::water_counters();
  s.planar += r.planar, s.no_mirror += r.no_mirror, s.unfog += r.unfog, s.waves += r.waves, s.plain += r.plain;
  s.rain += r.rain, ++s.merged;
  return true;
}

HRESULT Device::draw_now(D3DPRIMITIVETYPE type, DWORD fvf, const uint8_t* v, DWORD count, const WORD* idx,
                         DWORD nidx) {
  if (!fvf_drawable(fvf)) return unsupported("Device draw with an FVF ddraw11 does not draw");
  if (!v || !count) return D3D_OK;
  // 2D span: the u/v rectangle of a one-rectangle draw (its own part of the texture) for the 2D filter clamp.
  uv_rect_ = false;
  if (g_2d && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW && (fvf & D3DFVF_TEXCOUNT_MASK) && count >= 3 && count <= 6) {
    const UINT st = static_cast<UINT>(fvf_stride(fvf));
    const UINT tex_off = 16 + ((fvf & D3DFVF_DIFFUSE) ? 4 : 0) + ((fvf & D3DFVF_SPECULAR) ? 4 : 0);
    uv_rect_ = rect_uv(v, count, st, tex_off, uv_box_);
  }
  // Sun share in the specular RGB (F5.3c2): with shadows on, every game-image 3D pre-transformed draw with a
  // specular field is scanned; draws with a share use the character shader (prepare).
  share_draw_ = false;
  const uint64_t pa = fine_now();
  if (Gpu::shadow_params().on && !gpu_.offscreen() && !g_2d && (fvf & D3DFVF_SPECULAR) &&
      (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW) {
    const UINT st = static_cast<UINT>(fvf_stride(fvf)), so = 16 + ((fvf & D3DFVF_DIFFUSE) ? 4 : 0);
    DWORD shared = 0;
    for (DWORD i = 0; i < count; ++i) {
      uint32_t sp;
      std::memcpy(&sp, v + static_cast<size_t>(st) * i + so, 4);
      shared += (sp & 0x00ffffffu) != 0;
    }
    if (shared && g_share_log > 0) {
      --g_share_log;
      uint32_t sp = 0, df = 0;
      for (DWORD i = 0; i < count && !(sp & 0xffffff); ++i) {
        std::memcpy(&sp, v + static_cast<size_t>(st) * i + so, 4);
        if (fvf & D3DFVF_DIFFUSE) std::memcpy(&df, v + static_cast<size_t>(st) * i + 16, 4);
      }
      uintptr_t sites[3] = {};
      const int ns = dd_->options().draw_sites ? dd_->options().draw_sites(sites, 3) : 0;
      CORE_LOG("render11 share draw: fvf %lx verts %lu with share %lu, first spec %08x diffuse %08x; tex0 %dx%d fmt %d "
               "tex1 %d; blend %lu (%lu/%lu) zwrite %lu atest %lu span %d; sites %lx %lx %lx",
               static_cast<unsigned long>(fvf), static_cast<unsigned long>(count), static_cast<unsigned long>(shared), sp,
               df, tex_[0] ? tex_[0]->width() : 0, tex_[0] ? tex_[0]->height() : 0,
               tex_[0] ? static_cast<int>(tex_[0]->fmt()) : -1, tex_[1] ? 1 : 0,
               static_cast<unsigned long>(rs_[D3DRENDERSTATE_ALPHABLENDENABLE]),
               static_cast<unsigned long>(rs_[D3DRENDERSTATE_SRCBLEND]), static_cast<unsigned long>(rs_[D3DRENDERSTATE_DESTBLEND]),
               static_cast<unsigned long>(rs_[D3DRENDERSTATE_ZWRITEENABLE]),
               static_cast<unsigned long>(rs_[D3DRENDERSTATE_ALPHATESTENABLE]), g_receiver_span ? 1 : 0,
               ns > 0 ? static_cast<unsigned long>(sites[0]) : 0ul, ns > 1 ? static_cast<unsigned long>(sites[1]) : 0ul,
               ns > 2 ? static_cast<unsigned long>(sites[2]) : 0ul);
    }
    if (shared) {
      ++Gpu::shadow_counters().share_draws;
      Gpu::shadow_counters().share_verts += shared;
      share_draw_ = share_bytes_hit(v, static_cast<size_t>(st) * count);
      if (share_draw_) ++Gpu::shadow_counters().ours_draws;
    }
  }
  // Map lamps per pixel (F5.6d2): a game-image draw holding side vertices is drawn from a copy that carries them.
  if (g_lamps && g_lamp_store && (!gpu_.offscreen() || gpu_.mirror()) && !g_2d && !(fvf & kFvfLamp) &&
      (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW &&
      g_lamp_store->any_in(v, static_cast<size_t>(fvf_stride(fvf)) * count))
    v = lamp_vertices(fvf, v, count);
  const bool tri = type == D3DPT_TRIANGLELIST || (type == D3DPT_TRIANGLEFAN && !idx);
  const bool counted = tri && !g_2d && !gpu_.offscreen() && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW;
  // Batch (F5.6h): the state stays bound, so the draw waits in the Gpu and goes out with its neighbours.
  const bool small_draw = g_batch && g_bind_cache && g_track_skip && tri && count <= Gpu::kBatchVerts && nidx <= 3 * Gpu::kBatchVerts &&
                     !g_2d && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW && !g_spec_probe && !g_fogc_every &&
                     !(g_hid && (g_hid->frame || g_hid->now)) && (!idx || indices_below(idx, nidx, count));
  if (held_take(type, fvf, v, count, idx, nidx)) return D3D_OK;
  auto send_same = [&](bool water) {  // the state is bound: this draw joins the batch
    if (counted) ++g_merge.draws, g_merge.verts += count, g_merge.fans += type == D3DPT_TRIANGLEFAN;
    if (counted && reuse_tex_) ++g_merge.by[4], ++g_merge.only[4];
    else if (counted) ++g_merge.same;
    ++g_merge.fast, ++g_merge.batched;
    Counters& k = counters();
    ++k.draws, k.vertices += count;
    if (!track_covered_) ++k.draws_uncovered;
    gpu_.batch_add(this, v, count, static_cast<UINT>(fvf_stride(fvf)), type == D3DPT_TRIANGLEFAN, idx, nidx,
                   water && Gpu::water_params().planar);
    g_part_ticks[0] += fine_now() - pa;
    return D3D_OK;
  };
  reuse_chk_ = 0;
  if (small_draw && !reuse_.water && !reuse_.blend && reuse_state(fvf)) return send_same(false);
  if (held_now_) water_draw_ = true, water_ = held_now_->cls;
  else water_classify(type, fvf, v, count, idx, nidx);  // F5.7b1: sets water_draw_
  const bool water_run = small_draw && water_draw_ && !held_now_ && Gpu::water_params().merge;
  if (water_run && reuse_water(fvf)) return send_same(true);
  if (small_draw && reuse_.blend && !water_draw_ && !held_now_ && reuse_state(fvf)) return send_same(false);
  ++g_merge.prepared, g_merge.not_small += !small_draw;
  const bool cls_water = water_draw_;
  const WaterStats ws0 = Gpu::water_counters();
  const uint64_t pb = fine_now();
  g_part_ticks[0] += pb - pa;
  g_chg = 0;
  reuse_.ok = reuse_.water = false;
  const ShadowStats ss = Gpu::shadow_counters();
  const uint64_t a2c0 = counters().a2c_draws, fog0 = g_fog_stats.draws;
  const uint32_t floor0 = soft_floor_gen();  // a page uploaded by this very draw counts from the next one on
  if (!gpu_.offscreen()) gpu_.gpu_pass(water_draw_ ? kGpuWater : g_2d ? kGpuUi : kGpuScene);
  if (!prepare(fvf)) return DDERR_GENERIC;
  if (reuse_chk_) {
    ++g_merge.checked;
    if ((g_chg & ~(reuse_chk_ == 2 ? uint32_t(kChgTex) : 0u)) && ++g_merge.wrong <= 8)
      CORE_LOG("render11: draw reuse check: changes %x, expected %s, fvf %lx", g_chg,
               reuse_chk_ == 2 ? "textures" : "none", static_cast<unsigned long>(fvf));
    reuse_chk_ = 0;
  }
  {
    if (counted) {
      ++g_merge.draws;
      g_merge.verts += count;
      if (type == D3DPT_TRIANGLEFAN) ++g_merge.fans;
      if (g_chg == 0 && !water_draw_ && g_merge_prev) {
        ++g_merge.same;
      } else {
        for (int b = 0; b < 7; ++b) {
          if (g_chg & (1u << b)) ++g_merge.by[b];
          if (g_chg == (1u << b)) ++g_merge.only[b];
        }
      }
    }
    g_merge_prev = counted && !water_draw_;
  }
  track_state(fvf);
  if (g_hid && g_hid->frame && !g_hid->recs.empty() &&
      (g_2d || (g_hid->in_mirror ? !gpu_.mirror() : gpu_.offscreen()))) {
    ++(g_2d ? g_hid->at_2d : g_hid->at_off);
    hidden_flush(gpu_);  // the game image's 3D is done for now: test it before 2D or an offscreen pass
  }
  const uint64_t ps0 = fine_now();
  if (smooth_draw_ && !gs_draw_) v = smooth_vertices(type, fvf, v, count, idx, nidx);
  if (gs_draw_) ++sn_meter_.gpu_draws;
  const bool water_batch = water_run && water_draw_;  // prepare() clears water_draw_ when it cannot draw it
  if (small_draw && (!water_draw_ || water_batch) && (!smooth_draw_ || gs_draw_)) {
    // Draws the water classifier may take (blended, no Z write) are classified every time; only water follows water.
    const bool may_water = rs_[D3DRENDERSTATE_ALPHABLENDENABLE] && !rs_[D3DRENDERSTATE_ZWRITEENABLE];
    if (water_batch || !may_water || (g_draw_reuse && !cls_water && !held_now_)) {
      reuse_ = reuse_key(fvf);
      reuse_.floor = floor0;  // the floor these constants were made with
      reuse_.ok = true;
      reuse_.blend = may_water && !water_batch;
      if (g_draw_reuse) keep_states();
      const ShadowStats& sn = Gpu::shadow_counters();
      reuse_.receiver = uint32_t(sn.receiver_draws - ss.receiver_draws), reuse_.in_span = uint32_t(sn.span_draws - ss.span_draws);
      reuse_.shadowed = uint32_t(sn.shadowed_draws - ss.shadowed_draws), reuse_.chr = uint32_t(sn.char_draws - ss.char_draws);
      reuse_.a2c = uint32_t(counters().a2c_draws - a2c0), reuse_.fog_px = uint32_t(g_fog_stats.draws - fog0);
      reuse_.gs_draw = gs_draw_;
      if (water_batch) {
        const WaterStats& w = Gpu::water_counters();
        reuse_.water = true, reuse_.wc = water_, reuse_.frame = counters().presents;
        reuse_.planar = uint32_t(w.planar - ws0.planar), reuse_.no_mirror = uint32_t(w.no_mirror - ws0.no_mirror);
        reuse_.unfog = uint32_t(w.unfog - ws0.unfog), reuse_.waves = uint32_t(w.waves - ws0.waves);
        reuse_.plain = uint32_t(w.plain - ws0.plain), reuse_.rain = uint32_t(w.rain - ws0.rain);
      }
    }
    Counters& k = counters();
    ++k.draws, k.vertices += count;
    ++g_merge.batched;
    gpu_.batch_add(this, v, count, static_cast<UINT>(fvf_stride(fvf)), type == D3DPT_TRIANGLEFAN, idx, nidx,
                   water_batch && Gpu::water_params().planar);
    g_part_ticks[1] += fine_now() - pb;
    return D3D_OK;
  }
  const uint64_t pc = fine_now();
  if (g_hid && g_hid->frame && (!gpu_.offscreen() || (g_hid->sink && gpu_.mirror())) && !g_2d && bound_.dsv &&
      (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW && rs_[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE &&
      (type == D3DPT_TRIANGLELIST || type == D3DPT_TRIANGLESTRIP || type == D3DPT_TRIANGLEFAN))
    hidden_keep(type, fvf, v, count, idx, nidx, smooth_draw_ ? pc - ps0 : 0);
  g_part_ticks[1] += pc - pb;
  struct SubmitTime {
    uint64_t t;
    ~SubmitTime() { g_part_ticks[2] += fine_now() - t; }
  } submit_time{pc};
  ID3D11DeviceContext1* c = gpu_.ctx();
  const UINT stride = static_cast<UINT>(fvf_stride(fvf));
  if (!gpu_.offscreen() && gpu_.samples() > 1 && g_2d && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW) {
    snap_.assign(v, v + static_cast<size_t>(stride) * count);
    const UINT tex_off = 16 + ((fvf & D3DFVF_DIFFUSE) ? 4 : 0) + ((fvf & D3DFVF_SPECULAR) ? 4 : 0);
    const int ntex = std::min(2, static_cast<int>((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT));
    if (snap_rect(snap_.data(), count, stride, tex_off, ntex, off_, gpu_.scale_x(), gpu_.scale_y())) {
      v = snap_.data();
      ++counters().snapped_2d;
    } else {
      ++counters().unsnapped_2d;
    }
  }
  if (g_spec_probe && !gpu_.offscreen() && !g_2d && (fvf & D3DFVF_SPECULAR)) {
    const bool xyzrhw = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW;
    if (!xyzrhw) ++g_spec_stats.xyz_draws;
    const UINT spec_off = (xyzrhw ? 16 : 12) + ((fvf & D3DFVF_NORMAL) ? 12 : 0) + ((fvf & D3DFVF_DIFFUSE) ? 4 : 0);
    DWORD marked = 0;
    for (DWORD i = 0; i < count; ++i) {
      uint32_t s;
      std::memcpy(&s, v + static_cast<size_t>(stride) * i + spec_off, 4);
      if ((s & 0x00ffffff) == kSpecMarker) ++marked;
    }
    ++g_spec_stats.spec_draws;
    if (marked) {
      ++g_spec_stats.marked_draws;
      g_spec_stats.marked_verts += marked;
      if (marked != count) ++g_spec_stats.mixed_draws;
    }
  }
  UINT first = 0;
  if (!gpu_.push_vertices(v, stride * count, stride, &first)) return DDERR_GENERIC;
  Counters& k = counters();
  ++k.draws;
  if (g_2d) ++k.draws_2d;
  k.vertices += count;

  D3D11_PRIMITIVE_TOPOLOGY topo;
  switch (type) {
    case D3DPT_POINTLIST: topo = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; break;
    case D3DPT_LINELIST: topo = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;
    case D3DPT_LINESTRIP: topo = D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
    case D3DPT_TRIANGLELIST: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    case D3DPT_TRIANGLESTRIP: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
    case D3DPT_TRIANGLEFAN: topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    default: return unsupported("Device draw with an unknown primitive type");
  }
  gpu_.set_topology(topo);
  if (gs_cur_ && type != D3DPT_TRIANGLELIST && type != D3DPT_TRIANGLESTRIP && type != D3DPT_TRIANGLEFAN) {
    // The world-normal geometry shader takes triangles: points and lines go without it (bound again by prepare).
    if (gs_seen_gen_ == gpu_.gs_gen()) c->GSSetShader(nullptr, nullptr, 0);
    gs_cur_ = nullptr;
  }
  if (!g_slow_ticks) g_slow_ticks = static_cast<uint64_t>(40.0 * core::fast_clock::ticks_per_ms());
  const uint64_t t0 = core::fast_clock::now();
  struct SlowCheck {
    const uint64_t* t0;
    DWORD count;
    ~SlowCheck() {
      const uint64_t dt = core::fast_clock::now() - *t0;
      if (dt < g_slow_ticks) return;
      const double ms = core::fast_clock::ms(dt);
      if (++g_slow_draws <= 50)
        CORE_LOG("render11 slow draw: %.1f ms, %lu vertices, shader %s, receiver flag %.0f, offscreen %d (slow draws %u)",
                 ms, static_cast<unsigned long>(count), g_last_a2c ? "a2c" : "main", g_last_fltw, g_last_off ? 1 : 0,
                 g_slow_draws);
    }
  } slow_check{&t0, count};
  ID3D11Query* selfq = nullptr;
  if (g_hid && g_hid->now && !g_hid->recs.empty()) {
    if (!g_hid->selfq) {
      D3D11_QUERY_DESC qd = {D3D11_QUERY_OCCLUSION, 0};
      gpu_.dev()->CreateQuery(&qd, &g_hid->selfq);
    }
    selfq = g_hid->selfq.Get();
    if (selfq) c->Begin(selfq);
  }
  struct VisQuery {  // ends on every way out
    Gpu* gpu;
    ID3D11Query* q;
    ~VisQuery() { gpu->water_vis_end(q); }
  } vis{&gpu_, water_draw_ && Gpu::water_params().planar ? gpu_.water_vis_begin() : nullptr};
  if (idx && nidx) {
    if (type == D3DPT_TRIANGLEFAN) {
      if (nidx < 3) return D3D_OK;
      std::vector<WORD> list;
      list.reserve((nidx - 2) * 3);
      for (DWORD i = 1; i + 1 < nidx; ++i) list.insert(list.end(), {idx[0], idx[i], idx[i + 1]});
      UINT fi = 0;
      if (!gpu_.push_indices(list.data(), static_cast<UINT>(list.size()), &fi)) return DDERR_GENERIC;
      c->DrawIndexed(static_cast<UINT>(list.size()), fi, static_cast<INT>(first));
    } else {
      UINT fi = 0;
      if (!gpu_.push_indices(idx, nidx, &fi)) return DDERR_GENERIC;
      c->DrawIndexed(nidx, fi, static_cast<INT>(first));
    }
  } else if (type == D3DPT_TRIANGLEFAN) {
    if (count < 3) return D3D_OK;
    if (count > Gpu::kMaxFan) return unsupported("Device draw: triangle fan longer than 4096 vertices");
    gpu_.bind_fan_indices();
    c->DrawIndexed((count - 2) * 3, 0, static_cast<INT>(first));
  } else {
    c->Draw(count, first);
  }
  if (selfq) {
    c->End(selfq);
    UINT64 orig = 0;
    while (c->GetData(selfq, &orig, sizeof orig, 0) == S_FALSE) {
    }
    g_hid->self_orig = orig;
  }
  if (g_hid && g_hid->now && !g_hid->recs.empty()) hidden_flush(gpu_);
  return D3D_OK;
}

STDMETHODIMP Device::DrawPrimitive(D3DPRIMITIVETYPE type, DWORD fvf, void* v, DWORD count, DWORD) {
  Guard g;
  return draw(type, fvf, static_cast<const uint8_t*>(v), count, nullptr, 0);
}

STDMETHODIMP Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE type, DWORD fvf, void* v, DWORD count, WORD* idx, DWORD nidx,
                                          DWORD) {
  Guard g;
  return draw(type, fvf, static_cast<const uint8_t*>(v), count, idx, nidx);
}

STDMETHODIMP Device::DrawPrimitiveVB(D3DPRIMITIVETYPE type, IDirect3DVertexBuffer7* vb_iface, DWORD start, DWORD count,
                                     DWORD) {
  Guard g;
  auto* vb = static_cast<VertexBuffer*>(vb_iface);
  if (!vb || start + count > vb->count()) return DDERR_INVALIDPARAMS;
  return draw(type, vb->fvf(), vb->data() + start * fvf_stride(vb->fvf()), count, nullptr, 0);
}

STDMETHODIMP Device::DrawIndexedPrimitiveVB(D3DPRIMITIVETYPE type, IDirect3DVertexBuffer7* vb_iface, DWORD start,
                                            DWORD count, WORD* idx, DWORD nidx, DWORD) {
  Guard g;
  auto* vb = static_cast<VertexBuffer*>(vb_iface);
  if (!vb || start + count > vb->count()) return DDERR_INVALIDPARAMS;
  return draw(type, vb->fvf(), vb->data() + start * fvf_stride(vb->fvf()), count, idx, nidx);
}

}  // namespace

void set_2d(bool on) { g_2d = on; }
TileStateStats tile_state_stats() { return g_tile_state; }
float game_far() { return g_game_p34 > 0 ? 1.0f / g_game_p34 : 0.0f; }

MergeStats merge_stats() {
  MergeStats m = g_merge;
  m.calls = Gpu::batch_calls_total();
  m.refan_ms = core::fast_clock::ms(g_refan_ticks);
  return m;
}

void prepare_cpu_ms(double out[5]) {
  for (int i = 0; i < 5; ++i) out[i] = core::fast_clock::ms(g_prep_ticks[i]);
}

void set_mirror_census(bool on) { g_mcensus.on = on; }
void set_draw_probe(void (*fn)(const DrawProbe&), int slot) {
  if (slot == 0 || slot == 1) g_draw_probe[slot] = fn;
}
bool probe_redraw(int side, uint32_t type, uint32_t fvf, const void* v, uint32_t count) {
  return g_probe_dev && v && count &&
         g_probe_dev->redraw_side(side, static_cast<D3DPRIMITIVETYPE>(type), fvf, static_cast<const uint8_t*>(v), count);
}
bool draw_world(const void* dev, uint32_t type, uint32_t fvf, const void* v, uint32_t count) {
  Guard g;
  Device* d = g_live_dev;
  return d && v && count && static_cast<const IDirect3DDevice7*>(d) == dev &&
         d->draw_world(static_cast<D3DPRIMITIVETYPE>(type), fvf, static_cast<const uint8_t*>(v), count);
}
bool skin_side(int side, const SkinDraw& d) {
  Guard g;
  Device* dev = g_live_dev;
  return dev && dev->skin_side(side, d);
}
void set_main_probe(void (*fn)(const DrawProbe&)) { g_main_probe = fn; }
bool texture_alive(const void* tex) {
  return tex && surface_alive(static_cast<const Surface*>(static_cast<const IDirectDrawSurface7*>(tex)));
}
bool texture_holes(void* tex) {
  if (!texture_alive(tex)) return true;
  return static_cast<Surface*>(static_cast<IDirectDrawSurface7*>(tex))->holes();
}
void mirror_census_pass(bool begin) {
  if (!g_mcensus.on) return;
  const uint64_t now = core::fast_clock::now();
  if (begin) {
    g_mcensus.last_end = now;
    return;
  }
  if (g_mcensus.last_end) g_mcensus.tail += now - g_mcensus.last_end;
  g_mcensus.last_end = 0;
}
void mirror_census_log(uint64_t passes) {
  if (!g_mcensus.on || g_mcensus.groups.empty()) return;
  std::vector<std::pair<std::string, MirrorCensusGroup>> v(g_mcensus.groups.begin(), g_mcensus.groups.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.ticks > b.second.ticks; });
  uint64_t d = 0, t = 0, gp = 0;
  for (const auto& e : v) d += e.second.draws, t += e.second.ticks, gp += e.second.gap;
  const double n = passes ? static_cast<double>(passes) : 1.0;
  CORE_LOG("mirror_census: %zu groups, %.1f draws/pass, our draw path %.3f ms/pass, client before draws %.3f ms/pass, "
           "client after the last draw %.3f ms/pass (census stack scans excluded)",
           v.size(), d / n, core::fast_clock::ms(t) / n, core::fast_clock::ms(gp) / n,
           core::fast_clock::ms(g_mcensus.tail) / n);
  for (size_t i = 0; i < v.size() && i < 40; ++i)
    CORE_LOG("mirror_census: %7.1f draws %8.0f vertices %.4f ms ours %.4f ms client before /pass | %s",
             v[i].second.draws / n, v[i].second.vertices / n, core::fast_clock::ms(v[i].second.ticks) / n,
             core::fast_clock::ms(v[i].second.gap) / n, v[i].first.c_str());
}
double draw_cpu_ms(double parts[3]) {
  if (parts)
    for (int i = 0; i < 3; ++i) parts[i] = core::fast_clock::ms(g_part_ticks[i]);
  return core::fast_clock::ms(g_draw_ticks);
}
void set_receiver_span(bool on) { g_receiver_span = on; }
PolyColors& poly_colors() { return g_poly; }
FanStats fan_stats() { return g_fan_stats; }
void set_fog_source(const FogSource& s) { g_fog = s.fn && s.start && s.end ? s : FogSource(), params_changed(); }
void set_fog_check(uint32_t frames) { g_fogc_every = frames; }
FogStats fog_stats() { return g_fog_stats; }
void fog_check_frame() {
  if (!g_fogc_every || ++g_fogc_frame < g_fogc_every) return;
  g_fogc_frame = 0;
  static const char* const kind[4] = {"world", "multiply", "water", "other (vertex fog kept)"};
  for (int k = 0; k < 4; ++k) {
    const FogCheck& f = g_fogc[k];
    if (!f.draws) continue;
    CORE_LOG("fog_check: %s: %llu draws, %llu vertices inside the screen, %llu match (%.2f%%), error mean %.2f max %d; "
             "%llu clipped at the edge, error mean %.2f max %d (of 255); fog %.0f..%.0f",
             kind[k], f.draws, f.in, f.match, f.in ? 100.0 * double(f.match) / double(f.in) : 0.0,
             f.in ? f.in_err / double(f.in) : 0.0, f.in_max, f.edge, f.edge ? f.edge_err / double(f.edge) : 0.0, f.edge_max,
             g_fog.start ? *g_fog.start : 0.0f, g_fog.end ? *g_fog.end : 0.0f);
    g_fogc[k] = FogCheck();
  }
}
void set_spec_probe(bool on) { g_spec_probe = on; }
void set_edge_fill(bool on) { g_edge_fill = on, params_changed(); }
void set_bind_cache(bool on) { g_bind_cache = on, params_changed(); }
void set_baked_floor(bool on) { g_baked_floor = on, params_changed(); }
void set_poly_cache(bool on) { g_poly_cache = on; }
void set_world_normal_gpu(bool on) { g_wn_gpu = on, params_changed(); }
void set_hidden_every(int frames) {
  if (frames == 0) return;
  g_fine = true;  // it reads the draw path timers
  if (!g_hid) g_hid = new HiddenState();
  g_hid->now = frames < 0;  // negative: self-check (each draw tested at once)
  g_hid->every = frames < 0 ? -frames : frames;
  CORE_LOG("hidden_work: on, every %d frames", frames);
}
void set_hidden_sink(HiddenSink fn) {
  if (!g_hid) g_hid = new HiddenState();
  g_hid->sink = fn;
}
void set_hidden_frame(bool on) {
  if (g_hid) g_hid->frame = on;
}
void set_hidden_item(const void* item, uint32_t tag) {
  if (g_hid) g_hid->item = item, g_hid->tag = tag;
}
void hidden_before_depth_clear(Gpu& gpu) {
  if (!g_hid || !g_hid->frame) return;
  ++g_hid->zclears;
  hidden_flush(gpu);
}
void hidden_frame_end(Gpu& gpu) {
  if (!g_hid) return;
  HiddenState& h = *g_hid;
  if (h.frame) {
    hidden_flush(gpu);
    ++h.frames;
    if (h.frames % 10 == 0 && !h.sink) hidden_log("so far");
  }
  ++h.presents;
  h.frame = h.every > 0 && h.presents % static_cast<uint64_t>(h.every) == 0;
}
void set_track_skip(bool on) { g_track_skip = on; }
void set_draw_batch(bool on) { g_batch = on; }
void set_draw_reuse(int mode) { g_draw_reuse = mode, params_changed(); }
void set_lamp_pages(bool on) { g_lamp_pages = on; }
void set_fine_timers(bool on) { g_fine = on; }
void set_share_log(int lines) { g_share_log = lines; }
void add_share_bytes(const void* p, size_t bytes) { g_share_bytes.add(p, bytes); }
void clear_share_bytes() { g_share_bytes.clear(); }
void set_lamps(bool on) {
  if (on && !g_lamp_store) g_lamp_store = new core::lamp_light::PagedStore(g_lamp_pages);
  g_lamps = on;
}
bool lamps_on() { return g_lamps; }
int lamp_add_set(const core::lamp_light::Set& set) {
  if (!g_lamps) return -1;
  if (g_lamp_sets.size() >= kLampSetsMax) {
    ++g_lamp_stats.sets_full;
    return -1;
  }
  g_lamp_sets.push_back(set);
  ++g_lamp_stats.sets;
  return static_cast<int>(g_lamp_sets.size() - 1);
}
void lamp_put(const void* draw_vertex, const core::lamp_light::Side& side) {
  if (!g_lamps || !g_lamp_store) return;
  ++g_lamp_stats.puts;
  if (!g_lamp_store->put(draw_vertex, side)) ++g_lamp_stats.full;
}
const core::lamp_light::Side* lamp_get(const void* draw_vertex) {
  return g_lamps && g_lamp_store ? g_lamp_store->get(draw_vertex) : nullptr;
}
void lamp_new_frame() {
  if (g_lamp_sets.size() > g_lamp_stats.max_sets) g_lamp_stats.max_sets = static_cast<uint32_t>(g_lamp_sets.size());
  if (g_lamp_store && g_lamp_store->used() > g_lamp_stats.max_used) g_lamp_stats.max_used = g_lamp_store->used();
  g_lamp_sets.clear();
  if (g_lamp_store) g_lamp_store->new_frame();
  ++g_lamp_frame;
  ++g_lamp_stats.frames;
}
bool lamp_set_of(int index, core::lamp_light::Set* out) {
  if (index < 0 || static_cast<size_t>(index) >= g_lamp_sets.size()) return false;
  *out = g_lamp_sets[static_cast<size_t>(index)];
  return true;
}
LampStats lamp_stats() { return g_lamp_stats; }

void set_party_light(const PartyLight& pl) {
  AcquireSRWLockExclusive(&g_party_lock);
  g_party = pl;
  ReleaseSRWLockExclusive(&g_party_lock);
  InterlockedIncrement(&g_party_serial);
}

PartyLight party_light() {
  AcquireSRWLockShared(&g_party_lock);
  const PartyLight pl = g_party;
  ReleaseSRWLockShared(&g_party_lock);
  return pl;
}

PartyStats party_stats() { return g_party_stats; }
int lamp_probe(const void* draw_vertex, float xyzw[4]) {
  return g_lamp_store ? g_lamp_store->probe(draw_vertex, xyzw) : 0;
}
bool share_bytes_overlap(const void* p, size_t bytes) { return share_bytes_hit(static_cast<const uint8_t*>(p), bytes); }
SpecProbeStats spec_probe_stats() { return g_spec_stats; }

void pick(const int* xy, int n) {
  Guard g;
  g_pick = PickState();
  g_pick.n = n < 0 ? 0 : (n > 4 ? 4 : n);
  for (int i = 0; i < g_pick.n * 2; ++i) g_pick.xy[i] = xy[i];
  g_pick.armed = g_pick.n > 0;
  if (g_pick.armed) CORE_LOG("render11 pick: armed for %d pixel(s), first (%d,%d)", g_pick.n, xy[0], xy[1]);
}

void set_world_grid(float spacing) {
  Guard g;
  g_world_grid = spacing > 0 ? spacing : 0.0f;
  params_changed();
  CORE_LOG("render11: world grid %s (spacing %.0f)", g_world_grid > 0 ? "on" : "off", g_world_grid);
}

void set_water_classifier(bool (*fn)(const float* xyz, size_t n, WaterClass* out)) {
  Guard g;
  g_water_fn = fn;
  params_changed();
}

void set_water_hold(const float* lo_hi, size_t ranges) {
  Guard g;
  g_water_hold.assign(lo_hi, lo_hi + 2 * ranges);
}

void set_census_points(void (*fn)(const float* xyzc, size_t n)) {
  Guard g;
  g_census_points = fn;
}

void census() {
  Guard g;
  g_census = CensusState();
  g_census.armed = true;
  CORE_LOG("render11 census: armed for the next frame");
}

void pick_frame_end() {
  if (g_census.armed) {
    g_census.armed = false;
    CORE_LOG("render11 census: frame end, %u draws, %zu groups", g_census.draw_index, g_census.groups.size());
    if (g_census.have_xf) {
      const D3DVIEWPORT7& vp = g_census.vp;
      CORE_LOG("render11 census: viewport %lu %lu %lux%lu z %.3f..%.3f", vp.dwX, vp.dwY, vp.dwWidth, vp.dwHeight,
               vp.dvMinZ, vp.dvMaxZ);
      const D3DMATRIX* ms[3] = {&g_census.world, &g_census.view, &g_census.proj};
      const char* names[3] = {"world", "view", "proj"};
      for (int m = 0; m < 3; ++m) {
        const float* f = &ms[m]->_11;
        CORE_LOG("render11 census: %s %.6g %.6g %.6g %.6g | %.6g %.6g %.6g %.6g | %.6g %.6g %.6g %.6g | %.6g %.6g %.6g %.6g",
                 names[m], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[13],
                 f[14], f[15]);
      }
    }
    for (size_t i = 0; i < g_census.groups.size(); ++i) {
      const CensusGroup& c = g_census.groups[i];
      CORE_LOG("render11 census: g%zu first %u draws %u verts %u z %.4f..%.4f %s", i, c.first, c.draws, c.vertices,
               c.zmin, c.zmax, c.key.c_str());
      if (c.nworld)
        CORE_LOG("render11 census: g%zu world center %.1f %.1f %.1f box %.1f %.1f %.1f .. %.1f %.1f %.1f "
                 "(%u vertices) round trip %.4f px", i, c.wsum[0] / c.nworld, c.wsum[1] / c.nworld,
                 c.wsum[2] / c.nworld, c.wmin[0], c.wmin[1], c.wmin[2], c.wmax[0], c.wmax[1], c.wmax[2], c.nworld,
                 c.rt_px);
      if (c.ntex)
        CORE_LOG("render11 census: g%zu t0 texel mean %.1f %.1f %.1f over %llu draws", i, c.tsum[0] / c.ntex,
                 c.tsum[1] / c.ntex, c.tsum[2] / c.ntex, static_cast<unsigned long long>(c.ntex));
      if (c.ndiffuse)
        CORE_LOG("render11 census: g%zu diffuse mean %.1f %.1f %.1f over %llu vertices", i, c.dsum[0] / c.ndiffuse,
                 c.dsum[1] / c.ndiffuse, c.dsum[2] / c.ndiffuse, static_cast<unsigned long long>(c.ndiffuse));
      for (int k = 0; k < c.nsample; ++k)
        CORE_LOG("render11 census: g%zu v%d xyzw %.3f %.3f %.6f %.8g diffuse %08x", i, k, c.sample[k][0],
                 c.sample[k][1], c.sample[k][2], c.sample[k][3], c.sample_diffuse[k]);
    }
    if (g_census_points) {
      CORE_LOG("render11 census: %zu points handed out", g_census.points.size() / 5);
      g_census_points(g_census.points.data(), g_census.points.size() / 5);
    }
    g_census = CensusState();
  }
  if (!g_pick.armed) return;
  CORE_LOG("render11 pick: frame end, %u draws, %u lines", g_pick.draw_index, g_pick.logged);
  g_pick.armed = false;
}

HRESULT create_device(DirectDraw* dd, Surface* target, IDirect3DDevice7** out) {
  auto* d = new Device(dd, target);
  if (!d->init()) {
    d->Release();
    return DDERR_GENERIC;
  }
  CORE_LOG("render11: Direct3D device on the %dx%d back buffer%s", target->width(), target->height(),
           target->attached_z() ? " + Z" : "");
  *out = d;
  return D3D_OK;
}

void list_device_shaders(std::vector<ShaderReq>* out) {
  const std::string ps = std::string(kFilter2dHlsl) + kPsHlsl;
  const D3D_SHADER_MACRO a2c = {"A2C", "1"}, shadow = {"SHADOW", "1"}, chr = {"CHAR", "1"}, lamp = {"LAMP", "1"},
                         water = {"WATER", "1"}, tex1 = {"TEXCOUNT", "1"}, tex2 = {"TEXCOUNT", "2"};
  out->push_back({ps, "ps", "ps_4_0", {}});  // Device::init
  out->push_back({ps, "ps", "ps_4_1", {a2c}});
  out->push_back({ps, "ps", "ps_4_0", {shadow}});
  out->push_back({ps, "ps", "ps_4_0", {shadow, chr, lamp}});
  out->push_back({ps, "ps", "ps_4_1", {shadow, chr, lamp, a2c}});
  out->push_back({ps, "ps", "ps_4_0", {lamp}});
  out->push_back({ps, "ps", "ps_4_1", {lamp, a2c}});
  out->push_back({ps, "ps", "ps_4_0", {water}});
  out->push_back({ps, "ps", "ps_4_0", {water, shadow}});
  // Device::program: the vertex formats the game draws with (every log so far: FVF 1c2 1c4 2c2 2c4, 1c2 1c4 + lamp).
  for (const bool rhw : {false, true}) {
    std::vector<D3D_SHADER_MACRO> m;
    if (rhw) m.push_back({"RHW", "1"});
    m.push_back({"DIFFUSE", "1"});
    m.push_back({"SPECULAR", "1"});
    m.push_back(tex2);
    out->push_back({kVsHlsl, "vs", "vs_4_0", m});
    m.back() = tex1;
    out->push_back({kVsHlsl, "vs", "vs_4_0", m});
    m.push_back(lamp);
    out->push_back({kVsHlsl, "vs", "vs_4_0", m});
  }
  out->push_back({kVsHlsl, "vs", "vs_4_0", {{"SKIN", "1"}, tex1}});  // skin_side
  out->push_back({kGsHlsl, "gs", "gs_5_0", {}});  // world normals
}

}  // namespace ddraw11
