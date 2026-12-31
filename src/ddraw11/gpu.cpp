#include "ddraw11/gpu.h"

#include "core/fit_map.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <io.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "core/log.h"
#include "core/water_reflect.h"
#include "ddraw11/filter2d_hlsl.h"
#include "ddraw11/objects.h"

namespace ddraw11 {
namespace {

// Fitted copy of the game image into the swap chain (fullscreen triangle).
const char kPresentHlsl[] = R"(
Texture2D img : register(t0);
SamplerState smp : register(s0);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
  V o;
  o.uv = float2((id << 1) & 2, id & 2);
  o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
  return o;
}
float4 ps(V i) : SV_Target { return float4(img.Sample(smp, i.uv).rgb, 1); }
)";

// Scaled target (F3.4a): a uv rectangle of a texture drawn as a quad over a rectangle of the target (in
// target pixels, edges may be fractional: the rasterizer's pixel-center rule decides, as for game draws; a
// fractional viewport would be clipped at whole pixels by some drivers, WARP included). masked drops texels
// whose alpha is below one half (pixels the CPU did not change). mode.y: filtered blit inside clampr (u/v of the
// first and last texel centers) with the 2D filter mode.z (filter2d, D83). Also the resolve to the logical size.
const char kRectHlsl[] = R"(
Texture2D img : register(t0);
SamplerState smp : register(s0);
cbuffer C : register(b0) { float4 uvr; float4 posr; float4 mode; float4 clampr; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) {
  V o;
  float2 t = float2(id & 1, id >> 1);
  o.pos = float4(posr.xy + t * posr.zw, 0, 1);
  o.uv = uvr.xy + t * uvr.zw;
  return o;
}
float4 ps(V i) : SV_Target {
  float2 fw = fwidth(i.uv);
  float4 c;
  if (mode.y > 0) {
    uint w, h;
    img.GetDimensions(w, h);
    float2 size = float2(w, h);
    c = filter2d(img, i.uv, fw, (int)mode.z, true, float4(clampr.xy * size - 0.5, clampr.zw * size - 0.5));
  } else {
    c = img.Sample(smp, i.uv);
  }
  if (mode.x > 0 && c.a < 0.5) discard;
  return float4(c.rgb, 1);
}
)";

// Side panels (ddraw11.h SidePanels): one quad per side; the pixel's logical position gives its distance from
// the image edge. a = (scale x, scale y, x0, x1), b = (side width, +1 right / -1 left, tex w, tex h),
// c = (edge_dark, shadow, shadow_px, rule_px), d = (rule rgb, rule_alpha). Fill mode (b.y = 0): the texture tiled
// across from x0 (a.z), one texture pixel per logical pixel (b.z, b.w = tex w, h).
const char kSideHlsl[] = R"(
Texture2D img : register(t0);
SamplerState smp : register(s0);
cbuffer C : register(b0) { float4 posr; float4 a; float4 b; float4 c; float4 d; };
struct V { float4 pos : SV_Position; };
V vs(uint id : SV_VertexID) {
  V o;
  float2 t = float2(id & 1, id >> 1);
  o.pos = float4(posr.xy + t * posr.zw, 0, 1);
  return o;
}
float4 ps(V i) : SV_Target {
  float lx = i.pos.x / a.x, ly = i.pos.y / a.y;
  if (b.y == 0) return float4(img.Sample(smp, float2(frac((lx - a.z) / b.z), ly / b.w)).rgb, 1);  // fill: tiled
  float dist = max(b.y > 0 ? lx - a.w : a.z - lx, 0);
  float3 col = img.Sample(smp, float2(dist, ly) / b.zw).rgb;
  col *= lerp(1.0, c.x, pow(saturate(dist / b.x), 1.2));
  float s = max(dist - c.w, 0) / c.z;
  col *= 1 - c.y * exp(-2.2 * s * s);
  if (dist < c.w) col = lerp(col, col * d.rgb * 2.2, d.a);
  return float4(saturate(col), 1);
}
)";

// Our own art (ddraw11.h draw_art): kRectHlsl's quad with the texture's alpha kept for the blend.
const char kArtHlsl[] = R"(
Texture2D img : register(t0);
cbuffer C : register(b0) { float4 uvr; float4 posr; float4 mode; float4 clampr; };
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
float4 ps(V i) : SV_Target {
  uint w, h;
  img.GetDimensions(w, h);
  if (mode.z < 1) return img.Load(int3(clamp((int2)floor(i.uv * float2(w, h)), 0, int2(w, h) - 1), 0));  // point
  return filter2d(img, i.uv, fwidth(i.uv), (int)mode.z, true, float4(0, 0, w - 1.0, h - 1.0));
}
)";

std::atomic<bool> g_overlay{false};
std::atomic<bool> g_tex3d_filtered{false};  // set_filters() (D69)
std::atomic<int> g_ui_mode{0};              // set_ui_filter() (D83): UiFilter
std::atomic<bool> g_soft_filtered{true};                            // set_soft_filter() (D70)
std::atomic<bool> g_soft_translucent{false};                        // set_soft_translucent() (D72)
std::atomic<int> g_msaa_req{-1};    // set_msaa(); -1 = none yet (Options::msaa applies)
std::atomic<int> g_msaa_active{1};  // msaa(): samples of the newest Gpu
Gpu* g_newest = nullptr;  // read_target(): the newest Gpu (layer lock held by callers)
char g_present_mode[128] = "";

double g_present_ms = 0;  // cpu_cost meter: Present calls + latency waits so far

double now_ms() {
  static LARGE_INTEGER f = [] {
    LARGE_INTEGER q;
    QueryPerformanceFrequency(&q);
    return q;
  }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart);
}

bool clip(const RECT& r, int w, int h, D3D11_BOX* box) {
  box->left = static_cast<UINT>(r.left < 0 ? 0 : r.left);
  box->top = static_cast<UINT>(r.top < 0 ? 0 : r.top);
  box->right = static_cast<UINT>(r.right > w ? w : r.right);
  box->bottom = static_cast<UINT>(r.bottom > h ? h : r.bottom);
  box->front = 0;
  box->back = 1;
  return box->right > box->left && box->bottom > box->top;
}

}  // namespace

Gpu* Gpu::newest() { return g_newest; }

Gpu::~Gpu() {
  gq_log("exit");
  if (g_newest == this) g_newest = nullptr;
  free_overlay();
  if (swap_) {
    BOOL fs = FALSE;
    if (SUCCEEDED(swap_->GetFullscreenState(&fs, nullptr)) && fs) swap_->SetFullscreenState(FALSE, nullptr);
  }
  if (ctx_) ctx_->ClearState();
  ++gs_gen_;
  ia_forget();
}

bool Gpu::init() {
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ComPtr<ID3D11DeviceContext> ctx;
  D3D_FEATURE_LEVEL got = {};
  const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  HRESULT hr = D3D11CreateDevice(nullptr, opt_.warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                 levels, 2, D3D11_SDK_VERSION, &dev_, &got, &ctx);
  if (FAILED(hr)) {
    CORE_LOG("render11: D3D11CreateDevice(%s) failed %08lx", opt_.warp ? "WARP" : "hardware", static_cast<unsigned long>(hr));
    return false;
  }
  if (FAILED(ctx.As(&ctx_.ptr()))) {
    CORE_LOG("render11: no ID3D11DeviceContext1 (D3D 11.1 runtime needed)");
    return false;
  }
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  DXGI_ADAPTER_DESC ad = {};
  if (SUCCEEDED(dev_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&ad))) {
    char name[128];
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, name, sizeof(name), nullptr, nullptr);
    adapter_ = name;
  }
  CORE_LOG("render11: device on '%s' (%s), feature level %x", adapter_.c_str(), opt_.warp ? "WARP" : "hardware",
           static_cast<unsigned>(got));

  D3D11_BUFFER_DESC bd = {};
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  bd.ByteWidth = kVbBytes;
  bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
  if (FAILED(dev_->CreateBuffer(&bd, nullptr, &vb_))) return false;
  bd.ByteWidth = kIbBytes;
  bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
  if (FAILED(dev_->CreateBuffer(&bd, nullptr, &ib_))) return false;
  ia_forget();

  std::vector<uint16_t> fan;
  fan.reserve((kMaxFan - 2) * 3);
  for (UINT i = 0; i + 2 < kMaxFan; ++i) {
    fan.push_back(0);
    fan.push_back(static_cast<uint16_t>(i + 1));
    fan.push_back(static_cast<uint16_t>(i + 2));
  }
  D3D11_BUFFER_DESC fd = {};
  fd.Usage = D3D11_USAGE_IMMUTABLE;
  fd.ByteWidth = static_cast<UINT>(fan.size() * 2);
  fd.BindFlags = D3D11_BIND_INDEX_BUFFER;
  D3D11_SUBRESOURCE_DATA init = {fan.data(), 0, 0};
  if (FAILED(dev_->CreateBuffer(&fd, &init, &fan_ib_))) return false;
  if (!make_present_pipeline()) return false;
  const int req = g_msaa_req.load();
  samples_req_ = req >= 0 ? req : opt_.msaa;
  samples_ = supported_samples(samples_req_);
  counters().samples = samples_;
  g_msaa_active.store(samples_);
  if (samples_req_ > 1)
    CORE_LOG("render11: MSAA %dx requested, %dx used", samples_req_, samples_);
  g_newest = this;
  return true;
}

int Gpu::supported_samples(int n) {
  int s = 1;
  for (int c = 2; c <= 8 && c <= n; c *= 2) {
    bool ok = true;
    for (DXGI_FORMAT f : {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D16_UNORM}) {
      UINT q = 0;
      ok = ok && SUCCEEDED(dev_->CheckMultisampleQualityLevels(f, static_cast<UINT>(c), &q)) && q > 0;
    }
    if (ok) s = c;
  }
  return s;
}

void Gpu::resolve_ms() {
  if (!ms_ || !ms_dirty_) return;
  ctx_->ResolveSubresource(rt_.Get(), 0, ms_.Get(), 0, DXGI_FORMAT_B8G8R8A8_UNORM);
  ms_dirty_ = false;
  ++counters().msaa_resolves;
}

ID3D11Texture2D* Gpu::resolved() {
  before_gpu_read();
  resolve_ms();
  return rt_.Get();
}

ID3D11DepthStencilView* Gpu::depth_view(Fmt f, int w, int h, ComPtr<ID3D11DepthStencilView>& dsv, uint32_t& gen) {
  if (!dsv || gen != ms_gen_) {
    if (!make_depth(f, w, h, std::addressof(dsv))) return nullptr;
    gen = ms_gen_;
  }
  return dsv.Get();
}

void Gpu::apply_samples(int n) {
  samples_req_ = n;
  const int s = supported_samples(n);
  CORE_LOG("render11: MSAA %dx requested, %dx used (was %dx)", n, s, samples_);
  if (s == samples_) return;
  resolved();  // rt_ holds the image; the new draw target starts from it
  samples_ = s;
  ++ms_gen_;
  counters().samples = s;
  g_msaa_active.store(s);
  if (!rt_) return;
  const int w = lw_, h = lh_;
  ComPtr<ID3D11Texture2D> keep = rt_;
  ComPtr<ID3D11ShaderResourceView> keep_srv = rt_srv_;
  rt_.Reset();  // make_target remakes every texture
  if (!make_target(w, h)) return;
  ID3D11RenderTargetView* rtv = rtv_.Get();
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  const float rect[4] = {0, 0, static_cast<float>(rt_w_), static_cast<float>(rt_h_)};
  const float uv[4] = {0, 0, 1, 1};
  draw_textured(keep_srv.Get(), rt_w_, rt_h_, rect, uv, false);
  ms_dirty_ = samples_ > 1;
}

// Compiled shaders are kept for the process (bytes only: blobs belong to the compiler DLL, which may be gone at
// exit): every device (a renderer reload, each test device) used to compile the same variants again, ~6.5 s on WARP.
// With a disk path (set_shader_cache) they also persist across runs: records [u32 key size][key][u32 size][bytes]
// after the magic, appended as compiled; a damaged tail is cut off (records appended after it would never be read).
namespace {
std::mutex g_sc_lock;
std::map<std::string, std::vector<char>> g_sc;
std::set<std::string> g_sc_used;  // keys asked for in this process (compact_shader_cache keeps only these)
std::wstring g_sc_path;
bool g_sc_loaded = false;
constexpr char kScMagic[8] = {'M', 'M', '9', 'R', 'S', 'C', '1', 0};

std::string sc_key(const char* src, const char* entry, const char* target, const D3D_SHADER_MACRO* defines) {
  std::string key = std::string(entry) + '|' + target + '|';
  for (const D3D_SHADER_MACRO* d = defines; d && d->Name; ++d) key += std::string(d->Name) + '=' + (d->Definition ? d->Definition : "") + ';';
  return key + '|' + src;
}

// A whole compiled shader: the container's mark and its own size field.
bool sc_whole(const std::vector<char>& b) {
  uint32_t size = 0;
  if (b.size() < 32 || std::memcmp(b.data(), "DXBC", 4) != 0) return false;
  std::memcpy(&size, b.data() + 24, 4);
  return size == b.size();
}

void sc_load() {  // under g_sc_lock
  g_sc_loaded = true;
  if (g_sc_path.empty()) return;
  FILE* f = _wfopen(g_sc_path.c_str(), L"rb");
  if (!f) return;
  char magic[8] = {};
  int n = 0;
  long good = 0;  // bytes up to the last whole record
  if (std::fread(magic, 1, 8, f) == 8 && std::memcmp(magic, kScMagic, 8) == 0) {
    good = 8;
    for (;;) {
      uint32_t ks = 0, bs = 0;
      if (std::fread(&ks, 4, 1, f) != 1 || ks > (1u << 24)) break;
      std::string key(ks, 'x');
      if (std::fread(&key[0], 1, ks, f) != ks || std::fread(&bs, 4, 1, f) != 1 || bs > (1u << 24)) break;
      std::vector<char> b(bs);
      if (std::fread(b.data(), 1, bs, f) != bs || !sc_whole(b)) break;
      g_sc[key] = std::move(b);
      ++n;
      good = std::ftell(f);
    }
  }
  std::fseek(f, 0, SEEK_END);
  const long size = std::ftell(f);
  std::fclose(f);
  if (size != good) {
    FILE* w = _wfopen(g_sc_path.c_str(), L"r+b");
    const bool cut = w && _chsize_s(_fileno(w), good) == 0;
    if (w) std::fclose(w);
    CORE_LOG("render11: shader cache damaged after %ld of %ld bytes, %s", good, size, cut ? "cut there" : "could not be cut");
  }
  CORE_LOG("render11: shader cache %ls: %d compiled shaders loaded", g_sc_path.c_str(), n);
}

void sc_append(const std::string& key, const char* b, size_t size) {  // under g_sc_lock
  if (g_sc_path.empty()) return;
  FILE* f = _wfopen(g_sc_path.c_str(), L"ab");
  if (!f) return;
  std::fseek(f, 0, SEEK_END);  // "ab" reports 0 until the first write
  if (std::ftell(f) == 0) std::fwrite(kScMagic, 1, 8, f);
  const uint32_t ks = static_cast<uint32_t>(key.size()), bs = static_cast<uint32_t>(size);
  std::fwrite(&ks, 4, 1, f);
  std::fwrite(key.data(), 1, ks, f);
  std::fwrite(&bs, 4, 1, f);
  std::fwrite(b, 1, bs, f);
  std::fclose(f);
}
}  // namespace

void set_shader_cache(const wchar_t* path) {
  std::lock_guard<std::mutex> g(g_sc_lock);
  g_sc_path = path ? path : L"";
  g_sc_loaded = false;
}

int compact_shader_cache() {
  std::lock_guard<std::mutex> g(g_sc_lock);
  if (g_sc_path.empty()) return -1;
  const std::wstring tmp = g_sc_path + L".tmp";
  FILE* f = _wfopen(tmp.c_str(), L"wb");
  if (!f) return -1;
  std::fwrite(kScMagic, 1, 8, f);
  int n = 0;
  for (const std::string& key : g_sc_used) {
    const auto it = g_sc.find(key);
    if (it == g_sc.end()) continue;
    const uint32_t ks = static_cast<uint32_t>(key.size()), bs = static_cast<uint32_t>(it->second.size());
    std::fwrite(&ks, 4, 1, f);
    std::fwrite(key.data(), 1, ks, f);
    std::fwrite(&bs, 4, 1, f);
    std::fwrite(it->second.data(), 1, bs, f);
    ++n;
  }
  const bool ok = std::fclose(f) == 0;
  if (!ok || !MoveFileExW(tmp.c_str(), g_sc_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tmp.c_str());
    return -1;
  }
  return n;
}

namespace {
std::vector<ShaderReq> all_shaders() {
  std::vector<ShaderReq> v;
  list_gpu_shaders(&v);
  list_device_shaders(&v);
  list_skin_shaders(&v);
  list_sun_shaders(&v);
  list_water_shaders(&v);
  for (ShaderReq& r : v) r.macros.push_back({nullptr, nullptr});
  return v;
}

// Those not in the cache; all of them count as asked for (compact_shader_cache keeps them).
std::vector<ShaderReq> lacking(int* total) {
  std::vector<ShaderReq> v = all_shaders(), out;
  if (total) *total = static_cast<int>(v.size());
  std::lock_guard<std::mutex> g(g_sc_lock);
  if (!g_sc_loaded) sc_load();
  for (ShaderReq& r : v) {
    const std::string key = sc_key(r.src.c_str(), r.entry, r.target, r.macros.data());
    g_sc_used.insert(key);
    if (!g_sc.count(key)) out.push_back(std::move(r));
  }
  return out;
}
}  // namespace

int missing_shaders(int* total) { return static_cast<int>(lacking(total).size()); }

int prepare_shaders(ShaderProgress progress, void* ctx) {
  std::vector<ShaderReq> todo = lacking(nullptr);
  // The long sources first (seconds against milliseconds); the source length also stands for the work in the progress.
  std::stable_sort(todo.begin(), todo.end(), [](const ShaderReq& a, const ShaderReq& b) { return a.src.size() > b.src.size(); });
  size_t total = 0, done = 0;
  for (const ShaderReq& r : todo) total += r.src.size();
  std::atomic<size_t> next{0};
  std::atomic<bool> stop{false};
  std::atomic<int> left{static_cast<int>(todo.size())};
  std::mutex lock;
  auto work = [&] {
    for (size_t i; !stop && (i = next++) < todo.size();) {
      const ShaderReq& r = todo[i];
      if (Gpu::compile(r.src.c_str(), r.entry, r.target, r.macros.data())) --left;
      std::lock_guard<std::mutex> g(lock);
      done += r.src.size();
      if (progress && !progress(ctx, done, total)) stop = true;
    }
  };
  const size_t n = (std::min)(todo.size(), static_cast<size_t>((std::max)(1u, std::thread::hardware_concurrency())));
  std::vector<std::thread> pool;
  for (size_t i = 1; i < n; ++i) pool.emplace_back(work);
  work();
  for (std::thread& t : pool) t.join();
  return left;
}

void list_gpu_shaders(std::vector<ShaderReq>* out) {
  const std::string rect = std::string(kFilter2dHlsl) + kRectHlsl;
  for (const std::string& s : {std::string(kPresentHlsl), rect, std::string(kSideHlsl)}) {
    out->push_back({s, "vs", "vs_4_0", {}});
    out->push_back({s, "ps", "ps_4_0", {}});
  }
  out->push_back({std::string(kFilter2dHlsl) + kArtHlsl, "ps", "ps_4_0", {}});
}

ComPtr<ID3DBlob> Gpu::compile(const char* src, const char* entry, const char* target, const D3D_SHADER_MACRO* defines) {
  const std::string key = sc_key(src, entry, target, defines);
  {
    std::lock_guard<std::mutex> g(g_sc_lock);
    if (!g_sc_loaded) sc_load();
    g_sc_used.insert(key);
    const auto it = g_sc.find(key);
    if (it != g_sc.end()) {
      ComPtr<ID3DBlob> blob;
      if (SUCCEEDED(D3DCreateBlob(it->second.size(), &blob))) {
        std::memcpy(blob->GetBufferPointer(), it->second.data(), it->second.size());
        return blob;
      }
    }
  }
  ComPtr<ID3DBlob> code, errors;
  LARGE_INTEGER t0, t1, freq;
  QueryPerformanceCounter(&t0);
  const HRESULT hr = D3DCompile(src, std::strlen(src), "ddraw11", defines, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
  QueryPerformanceCounter(&t1);
  QueryPerformanceFrequency(&freq);
  {  // Cold compile cost per variant (a first start without the disk cache pays all of them).
    std::string defs;
    for (const D3D_SHADER_MACRO* d = defines; d && d->Name; ++d) defs += std::string(d->Name) + ' ';
    CORE_LOG("render11: shader compiled %s %s [%s] %.0f ms", entry, target, defs.c_str(),
             double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart));
  }
  if (FAILED(hr)) {
    CORE_LOG("render11: shader %s (%s) failed %08lx: %s", entry, target, static_cast<unsigned long>(hr),
             errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
    return nullptr;
  }
  const char* b = static_cast<const char*>(code->GetBufferPointer());
  std::lock_guard<std::mutex> g(g_sc_lock);
  g_sc[key].assign(b, b + code->GetBufferSize());
  sc_append(key, b, code->GetBufferSize());
  return code;
}

bool Gpu::make_present_pipeline() {
  ComPtr<ID3DBlob> vs = compile(kPresentHlsl, "vs", "vs_4_0", nullptr);
  ComPtr<ID3DBlob> ps = compile(kPresentHlsl, "ps", "ps_4_0", nullptr);
  if (!vs || !ps) return false;
  if (FAILED(dev_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &present_vs_))) return false;
  if (FAILED(dev_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &present_ps_))) return false;
  D3D11_SAMPLER_DESC sd = {};
  sd.Filter = opt_.point_present ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  if (FAILED(dev_->CreateSamplerState(&sd, &present_sampler_))) return false;
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  if (FAILED(dev_->CreateSamplerState(&sd, &point_sampler_))) return false;
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  if (FAILED(dev_->CreateSamplerState(&sd, &linear_sampler_))) return false;
  D3D11_RASTERIZER_DESC rd = {};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.DepthClipEnable = TRUE;
  if (FAILED(dev_->CreateRasterizerState(&rd, &present_raster_))) return false;
  static const std::string rect_src = std::string(kFilter2dHlsl) + kRectHlsl;
  ComPtr<ID3DBlob> rvs = compile(rect_src.c_str(), "vs", "vs_4_0", nullptr);
  ComPtr<ID3DBlob> rps = compile(rect_src.c_str(), "ps", "ps_4_0", nullptr);
  if (!rvs || !rps) return false;
  if (FAILED(dev_->CreateVertexShader(rvs->GetBufferPointer(), rvs->GetBufferSize(), nullptr, &rect_vs_))) return false;
  if (FAILED(dev_->CreatePixelShader(rps->GetBufferPointer(), rps->GetBufferSize(), nullptr, &rect_ps_))) return false;
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = 64;
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(dev_->CreateBuffer(&bd, nullptr, &rect_cb_))) return false;
  static const std::string art_src = std::string(kFilter2dHlsl) + kArtHlsl;
  ComPtr<ID3DBlob> aps = compile(art_src.c_str(), "ps", "ps_4_0", nullptr);
  if (!aps || FAILED(dev_->CreatePixelShader(aps->GetBufferPointer(), aps->GetBufferSize(), nullptr, &art_ps_)))
    return false;
  D3D11_BLEND_DESC abd = {};
  D3D11_RENDER_TARGET_BLEND_DESC& art = abd.RenderTarget[0];
  art.BlendEnable = TRUE;
  art.SrcBlend = D3D11_BLEND_SRC_ALPHA;
  art.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
  art.BlendOp = art.BlendOpAlpha = D3D11_BLEND_OP_ADD;
  art.SrcBlendAlpha = D3D11_BLEND_ZERO;
  art.DestBlendAlpha = D3D11_BLEND_ONE;
  art.RenderTargetWriteMask =
      D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
  if (FAILED(dev_->CreateBlendState(&abd, &art_blend_))) return false;
  ComPtr<ID3DBlob> svs = compile(kSideHlsl, "vs", "vs_4_0", nullptr);
  ComPtr<ID3DBlob> sps = compile(kSideHlsl, "ps", "ps_4_0", nullptr);
  if (!svs || !sps) return false;
  if (FAILED(dev_->CreateVertexShader(svs->GetBufferPointer(), svs->GetBufferSize(), nullptr, &side_vs_))) return false;
  if (FAILED(dev_->CreatePixelShader(sps->GetBufferPointer(), sps->GetBufferSize(), nullptr, &side_ps_))) return false;
  bd.ByteWidth = 80;
  if (FAILED(dev_->CreateBuffer(&bd, nullptr, &side_cb_))) return false;
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_MIRROR;
  if (FAILED(dev_->CreateSamplerState(&sd, &side_sampler_))) return false;
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
  return SUCCEEDED(dev_->CreateSamplerState(&sd, &side_point_));
}

bool Gpu::side_texture(const std::vector<uint32_t>& px, int w, int h, ComPtr<ID3D11ShaderResourceView>* srv) {
  srv->Reset();
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = static_cast<UINT>(w);
  td.Height = static_cast<UINT>(h);
  td.MipLevels = td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_IMMUTABLE;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init = {px.data(), static_cast<UINT>(w * 4), 0};
  ComPtr<ID3D11Texture2D> tex;
  return SUCCEEDED(dev_->CreateTexture2D(&td, &init, &tex)) &&
         SUCCEEDED(dev_->CreateShaderResourceView(tex.Get(), nullptr, srv->GetAddressOf()));
}

void Gpu::side_pipeline(ID3D11ShaderResourceView* srv) {
  before_gpu_write();
  ++epoch_;
  ID3D11RenderTargetView* rtv = rtv_.Get();
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(rt_w_), static_cast<float>(rt_h_), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  ctx_->RSSetState(present_raster_.Get());
  ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(nullptr, 0);
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  ia_forget();
  ctx_->VSSetShader(side_vs_.Get(), nullptr, 0);
  ctx_->PSSetShader(side_ps_.Get(), nullptr, 0);
  ID3D11Buffer* cb = side_cb_.Get();
  ctx_->VSSetConstantBuffers(0, 1, &cb);
  ctx_->PSSetConstantBuffers(0, 1, &cb);
  ctx_->PSSetShaderResources(0, 1, &srv);
  ID3D11SamplerState* smp = g_ui_mode.load() ? side_sampler_.Get() : side_point_.Get();
  ctx_->PSSetSamplers(0, 1, &smp);
}

bool Gpu::draw_side_fill(const SidePanels& p, uint32_t generation) {
  if (!rtv_ || p.fill.empty() || p.fill_w <= 0 || p.fill_h <= 0 ||
      p.fill.size() < static_cast<size_t>(p.fill_w) * p.fill_h)
    return false;
  const int x0 = std::max(0, std::min(p.x0, lw_)), x1 = std::max(x0, std::min(p.x1, lw_));
  if (x1 <= x0) return false;
  if (!fill_srv_ || fill_gen_ != generation) {
    if (!side_texture(p.fill, p.fill_w, p.fill_h, &fill_srv_)) return false;
    fill_gen_ = generation;
  }
  const D3D11_RECT r = phys(D3D11_RECT{x0, 0, x1, lh_});
  if (r.right <= r.left || r.bottom <= r.top) return false;
  side_pipeline(fill_srv_.Get());
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(ctx_->Map(side_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
    float* f = static_cast<float*>(m.pData);
    std::memset(f, 0, 80);
    f[0] = r.left * 2.0f / rt_w_ - 1.0f, f[1] = 1.0f - r.top * 2.0f / rt_h_;
    f[2] = (r.right - r.left) * 2.0f / rt_w_, f[3] = -(r.bottom - r.top) * 2.0f / rt_h_;
    f[4] = scale_x(), f[5] = scale_y(), f[6] = static_cast<float>(x0), f[7] = static_cast<float>(x1);
    f[8] = static_cast<float>(x1 - x0), f[9] = 0.0f;  // fill mode
    f[10] = static_cast<float>(p.fill_w), f[11] = static_cast<float>(p.fill_h);
    ctx_->Unmap(side_cb_.Get(), 0);
    gs_reset();
    ctx_->Draw(4, 0);
  }
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(0, 1, &none);
  return true;
}

bool Gpu::draw_art(int slot, const Art& a, const ArtRect& s, const ArtRect& d) {
  if (!rtv_ || slot < 0 || slot >= kArtSlots || a.px.empty() || d.w <= 0 || d.h <= 0) return false;
  if (!art_srv_[slot] || art_gen_[slot] != a.generation) {
    if (!side_texture(a.px, a.w, a.h, &art_srv_[slot])) return false;
    art_gen_[slot] = a.generation;
  }
  side_pipeline(art_srv_[slot].Get());
  ctx_->OMSetBlendState(art_blend_.Get(), nullptr, 0xffffffff);
  ctx_->VSSetShader(rect_vs_.Get(), nullptr, 0);
  ctx_->PSSetShader(art_ps_.Get(), nullptr, 0);
  ID3D11Buffer* cb = rect_cb_.Get();
  ctx_->VSSetConstantBuffers(0, 1, &cb);
  ctx_->PSSetConstantBuffers(0, 1, &cb);
  D3D11_MAPPED_SUBRESOURCE m;
  if (SUCCEEDED(ctx_->Map(rect_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
    float* f = static_cast<float*>(m.pData);
    std::memset(f, 0, 64);
    f[0] = s.x / a.w, f[1] = s.y / a.h, f[2] = s.w / a.w, f[3] = s.h / a.h;
    f[4] = d.x * scale_x() * 2.0f / rt_w_ - 1.0f, f[5] = 1.0f - d.y * scale_y() * 2.0f / rt_h_;
    f[6] = d.w * scale_x() * 2.0f / rt_w_, f[7] = -d.h * scale_y() * 2.0f / rt_h_;
    f[10] = static_cast<float>(g_ui_mode.load());
    ctx_->Unmap(rect_cb_.Get(), 0);
    gs_reset();
    ctx_->Draw(4, 0);
  }
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(0, 1, &none);
  ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  return true;
}

bool Gpu::draw_side_panels(const SidePanels& p, uint32_t generation, bool keep) {
  if (!rtv_ || p.tex.empty() || p.tex_w <= 0 || p.tex_h <= 0 ||
      p.tex.size() < static_cast<size_t>(p.tex_w) * p.tex_h)
    return false;
  const int x0 = std::max(0, std::min(p.x0, lw_)), x1 = std::max(x0, std::min(p.x1, lw_));
  if (x0 <= 0 && x1 >= lw_) return false;
  if (!side_srv_ || side_gen_ != generation) {
    if (!side_texture(p.tex, p.tex_w, p.tex_h, &side_srv_)) return false;
    side_gen_ = generation;
    side_tw_ = p.tex_w;
    side_th_ = p.tex_h;
  }
  side_pipeline(side_srv_.Get());
  side_l_ = RECT{0, 0, x0, lh_};
  side_r_ = RECT{x1, 0, lw_, lh_};
  for (int side = 0; side < 2; ++side) {
    const RECT lr = side ? side_r_ : side_l_;
    if (lr.right <= lr.left) continue;
    const D3D11_RECT r = phys(D3D11_RECT{lr.left, lr.top, lr.right, lr.bottom});
    if (r.right <= r.left || r.bottom <= r.top) continue;
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx_->Map(side_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) break;
    float* f = static_cast<float*>(m.pData);
    f[0] = r.left * 2.0f / rt_w_ - 1.0f, f[1] = 1.0f - r.top * 2.0f / rt_h_;
    f[2] = (r.right - r.left) * 2.0f / rt_w_, f[3] = -(r.bottom - r.top) * 2.0f / rt_h_;
    f[4] = scale_x(), f[5] = scale_y(), f[6] = static_cast<float>(x0), f[7] = static_cast<float>(x1);
    f[8] = static_cast<float>(lr.right - lr.left), f[9] = side ? 1.0f : -1.0f;
    f[10] = static_cast<float>(side_tw_), f[11] = static_cast<float>(side_th_);
    f[12] = p.edge_dark, f[13] = p.shadow, f[14] = p.shadow_px > 0.01f ? p.shadow_px : 0.01f, f[15] = p.rule_px;
    f[16] = ((p.rule_rgb >> 16) & 255) / 255.0f, f[17] = ((p.rule_rgb >> 8) & 255) / 255.0f;
    f[18] = (p.rule_rgb & 255) / 255.0f, f[19] = p.rule_alpha;
    ctx_->Unmap(side_cb_.Get(), 0);
    gs_reset();
    ctx_->Draw(4, 0);
  }
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(0, 1, &none);
  side_drawn_ = !keep;
  side_kept_ = keep;
  return true;
}

void Gpu::clear_side_panels() {
  if (!side_drawn_ && !side_kept_) return;
  side_drawn_ = side_kept_ = false;
  if (side_l_.right > side_l_.left) fill_rect(side_l_, 0);
  if (side_r_.right > side_r_.left) fill_rect(side_r_, 0);
}

D3D11_RECT Gpu::phys(const D3D11_RECT& r) const {
  // Target pixel p is covered when its center p + 0.5 lies in [l*k, r*k): p from ceil(l*k - 0.5).
  const bool off = off_on_ && off_logical_ > 0 && !mir_on_;
  const float ko = off ? static_cast<float>(off_size_) / off_logical_ : 1.0f;
  float kx = off ? ko : scale_x(), ky = off ? ko : scale_y();
  int wx = off ? off_size_ : rt_w_, hy = off ? off_size_ : rt_h_;
  if (mir_on_) {
    kx = static_cast<float>(mir_w_) / mir_lw_, ky = static_cast<float>(mir_h_) / mir_lh_;
    wx = mir_w_, hy = mir_h_;
  }
  auto edge = [](LONG v, float k, int lim) {
    LONG p = static_cast<LONG>(std::ceil(v * k - 0.5f));
    return p < 0 ? 0 : (p > lim ? lim : p);
  };
  return D3D11_RECT{edge(r.left, kx, wx), edge(r.top, ky, hy), edge(r.right, kx, wx), edge(r.bottom, ky, hy)};
}

D3D11_VIEWPORT Gpu::viewport(float x, float y, float w, float h, float zmin, float zmax) const {
  if (mir_on_) {
    const float kx = static_cast<float>(mir_w_) / mir_lw_, ky = static_cast<float>(mir_h_) / mir_lh_;
    return D3D11_VIEWPORT{x * kx, y * ky, w * kx, h * ky, zmin, zmax};
  }
  if (off_on_ && static_c_ >= 0)  // static layer: the vertex shader places every vertex in the whole cascade
    return D3D11_VIEWPORT{0.0f, 0.0f, static_cast<float>(kStaticSize), static_cast<float>(kStaticSize), 0.0f, 1.0f};
  if (off_on_ && off_logical_ > 0) {
    const float k = static_cast<float>(off_size_) / off_logical_;
    return D3D11_VIEWPORT{x * k, y * k, w * k, h * k, zmin, zmax};
  }
  const float kx = scale_x(), ky = scale_y();
  return D3D11_VIEWPORT{x * kx, y * ky, w * kx, h * ky, zmin, zmax};
}

bool Gpu::begin_offscreen(int size, int logical) {
  if (off_on_ || size <= 0 || logical <= 0 || !dev_) return false;
  gq_mark(false);
  if (!off_tex_ || off_size_ != size) {
    off_tex_.Reset();
    off_rtv_.Reset();
    off_dsv_.Reset();
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = td.Height = static_cast<UINT>(size);
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &off_tex_);
    if (SUCCEEDED(hr)) hr = dev_->CreateRenderTargetView(off_tex_.Get(), nullptr, &off_rtv_);
    // Z typeless so the sun map can read it back as its character layer (F5.3b1).
    off_z_.Reset();
    off_z_srv_.Reset();
    shadow_ready_ = false;
    ++sh_data_gen_;
    td.Format = DXGI_FORMAT_R24G8_TYPELESS;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;  // shader view: shadows (F5.3b2)
    if (SUCCEEDED(hr)) hr = dev_->CreateTexture2D(&td, nullptr, &off_z_);
    D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (SUCCEEDED(hr)) hr = dev_->CreateDepthStencilView(off_z_.Get(), &dd, &off_dsv_);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(off_z_.Get(), &sd, &off_z_srv_);
    if (FAILED(hr)) {
      CORE_LOG("render11: offscreen %dx%d failed %08lx", size, size, static_cast<unsigned long>(hr));
      off_tex_.Reset();
      off_rtv_.Reset();
      off_dsv_.Reset();
      off_z_.Reset();
      off_z_srv_.Reset();
      return false;
    }
    off_size_ = size;
    CORE_LOG("render11: offscreen target %dx%d made", size, size);
  }
  off_logical_ = logical;
  const float black[4] = {0, 0, 0, 0};
  ctx_->ClearRenderTargetView(off_rtv_.Get(), black);
  drop_shadow_srvs();
  ctx_->ClearDepthStencilView(off_dsv_.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
  off_on_ = true;
  sun_pass_ = {};
  tiles_n_ = 0, tile_cur_ = -1;
  for (SunTile& t : tiles_) t = {};
  shadow_ready_ = false;  // the character layer is being redrawn (draw_sun_world makes the map usable again)
  ++sh_data_gen_;
  ++off_stats_.passes;
  ++epoch_;  // draw state caches rebind (target and viewport change)
  return true;
}

void Gpu::end_offscreen() {
  if (!off_on_) return;
  off_on_ = false;
  ++sh_data_gen_;
  ++epoch_;
}

bool Gpu::read_offscreen(std::vector<uint32_t>* px, int* w, int* h) {
  if (!off_tex_ || off_on_) return false;
  D3D11_TEXTURE2D_DESC td = {};
  off_tex_->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> st;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return false;
  ctx_->CopyResource(st.Get(), off_tex_.Get());
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  px->resize(static_cast<size_t>(off_size_) * off_size_);
  for (int y = 0; y < off_size_; ++y)
    std::memcpy(px->data() + static_cast<size_t>(y) * off_size_,
                static_cast<const uint8_t*>(m.pData) + y * m.RowPitch, static_cast<size_t>(off_size_) * 4);
  ctx_->Unmap(st.Get(), 0);
  *w = *h = off_size_;
  return true;
}

bool Gpu::begin_mirror(float frac, int lw, int lh, float plane_y, bool sky) {
  if (off_on_ || !(frac > 0.05f && frac <= 1.0f) || lw <= 0 || lh <= 0 || !dev_) return false;
  const int w = (std::max)(16, static_cast<int>(lw * scale_x() * frac + 0.5f));
  const int h = (std::max)(16, static_cast<int>(lh * scale_y() * frac + 0.5f));
  if (!mir_tex_ || mir_w_ != w || mir_h_ != h) {
    mir_tex_.Reset(), mir_z_.Reset(), mir_rtv_.Reset(), mir_dsv_.Reset(), mir_srv_.Reset();
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = static_cast<UINT>(w);
    td.Height = static_cast<UINT>(h);
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &mir_tex_);
    if (SUCCEEDED(hr)) hr = dev_->CreateRenderTargetView(mir_tex_.Get(), nullptr, &mir_rtv_);
    if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(mir_tex_.Get(), nullptr, &mir_srv_);
    td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (SUCCEEDED(hr)) hr = dev_->CreateTexture2D(&td, nullptr, &mir_z_);
    if (SUCCEEDED(hr)) hr = dev_->CreateDepthStencilView(mir_z_.Get(), nullptr, &mir_dsv_);
    if (FAILED(hr)) {
      CORE_LOG("render11: mirror %dx%d failed %08lx", w, h, static_cast<unsigned long>(hr));
      mir_tex_.Reset(), mir_z_.Reset(), mir_rtv_.Reset(), mir_dsv_.Reset(), mir_srv_.Reset();
      return false;
    }
    mir_w_ = w, mir_h_ = h;
    CORE_LOG("render11: mirror target %dx%d made", w, h);
  }
  mir_lw_ = lw, mir_lh_ = lh, mir_plane_ = plane_y, mir_sky_ = sky;
  mir_frame_ = ~0ull;  // not readable until end_mirror
  ID3D11ShaderResourceView* none[12] = {};
  ctx_->PSSetShaderResources(0, 12, none);  // t11 may hold this image from the last water draw
  ++srv_gen_;  // the shadow layers (t2..t8) went too: the device must bind them again (F5.7d2: frame all in shade)
  const float key = sky ? 1.0f / 255.0f : 0.0f;  // sky image: texels no sky is drawn to stay (1, 0, 1), device_hlsl.h wmi_at
  const float black[4] = {key, 0, key, 0};
  ctx_->ClearRenderTargetView(mir_rtv_.Get(), black);
  ctx_->ClearDepthStencilView(mir_dsv_.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
  gpu_pass(kGpuMirror);
  mir_on_ = off_on_ = true;
  ++mir_stats_.passes;
  ++epoch_;
  return true;
}

void Gpu::end_mirror() {
  if (!mir_on_) return;
  if (mir_side_) set_mirror_side(0);
  mir_on_ = off_on_ = false;
  mir_frame_ = counters().presents;
  ++epoch_;
}

ID3D11ShaderResourceView* Gpu::mirror_image(float water_plane, int vw, int vh, int* w, int* h) const {
  if (!mir_srv_ || mir_on_ || mir_frame_ != counters().presents ||
      !core::water_reflect::mirror_fits(mir_sky_ ? water_plane : mir_plane_, water_plane, mir_lw_, mir_lh_, vw, vh)) {
    static int logged = 0;  // water_mirror meter (F5.7d2): why a water draw got no mirror image, first 12
    if (mir_srv_ && logged < 12) {
      ++logged;
      CORE_LOG("water_mirror: no image for a water draw: plane %.1f (mirror %.1f), viewport %dx%d (mirror %dx%d), "
               "frame %llu (mirror %llu)%s", water_plane, mir_plane_, vw, vh, mir_lw_, mir_lh_,
               static_cast<unsigned long long>(counters().presents), static_cast<unsigned long long>(mir_frame_),
               mir_on_ ? ", inside the pass" : "");
    }
    return nullptr;
  }
  *w = mir_w_, *h = mir_h_;
  return mir_srv_.Get();
}

bool Gpu::set_mirror_side(int side) {
  if (!mir_on_ || side < 0 || side > 2) return false;
  if (side == mir_side_) return true;
  flush_batch();  // waiting draws belong to the target bound now
  if (side) {
    const int i = side - 1;
    if (!side_tex_[i] || side_w_ != mir_w_ || side_h_ != mir_h_) {
      if (side_w_ != mir_w_ || side_h_ != mir_h_)
        for (int k = 0; k < 2; ++k) side_tex_[k].Reset(), side_z_[k].Reset(), side_rtv_[k].Reset(), side_dsv_[k].Reset();
      side_w_ = mir_w_, side_h_ = mir_h_;
      D3D11_TEXTURE2D_DESC td = {};
      td.Width = static_cast<UINT>(mir_w_);
      td.Height = static_cast<UINT>(mir_h_);
      td.MipLevels = td.ArraySize = 1;
      td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      td.SampleDesc.Count = 1;
      td.Usage = D3D11_USAGE_DEFAULT;
      td.BindFlags = D3D11_BIND_RENDER_TARGET;
      HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &side_tex_[i]);
      if (SUCCEEDED(hr)) hr = dev_->CreateRenderTargetView(side_tex_[i].Get(), nullptr, &side_rtv_[i]);
      td.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
      td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
      if (SUCCEEDED(hr)) hr = dev_->CreateTexture2D(&td, nullptr, &side_z_[i]);
      if (SUCCEEDED(hr)) hr = dev_->CreateDepthStencilView(side_z_[i].Get(), nullptr, &side_dsv_[i]);
      if (FAILED(hr)) {
        CORE_LOG("render11: mirror side %d %dx%d failed %08lx", side, mir_w_, mir_h_, static_cast<unsigned long>(hr));
        side_tex_[i].Reset(), side_z_[i].Reset(), side_rtv_[i].Reset(), side_dsv_[i].Reset();
        return false;
      }
      side_pass_[i] = 0;
    }
    if (side_pass_[i] != mir_stats_.passes) {
      side_pass_[i] = mir_stats_.passes;
      const float black[4] = {0, 0, 0, 0};
      ctx_->ClearRenderTargetView(side_rtv_[i].Get(), black);
      ctx_->ClearDepthStencilView(side_dsv_[i].Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    }
  }
  mir_side_ = side;
  ++epoch_;
  return true;
}

bool Gpu::read_mirror_side(int side, std::vector<uint32_t>* px, int* w, int* h) {
  if (side < 1 || side > 2 || !side_tex_[side - 1] || off_on_) return false;
  D3D11_TEXTURE2D_DESC td = {};
  side_tex_[side - 1]->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> st;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return false;
  ctx_->CopyResource(st.Get(), side_tex_[side - 1].Get());
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  px->resize(static_cast<size_t>(td.Width) * td.Height);
  for (UINT y = 0; y < td.Height; ++y)
    std::memcpy(px->data() + static_cast<size_t>(y) * td.Width, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch,
                static_cast<size_t>(td.Width) * 4);
  ctx_->Unmap(st.Get(), 0);
  *w = static_cast<int>(td.Width), *h = static_cast<int>(td.Height);
  return true;
}

bool Gpu::read_mirror(std::vector<uint32_t>* px, int* w, int* h) {
  if (!mir_tex_ || off_on_) return false;
  D3D11_TEXTURE2D_DESC td = {};
  mir_tex_->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> st;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return false;
  ctx_->CopyResource(st.Get(), mir_tex_.Get());
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  px->resize(static_cast<size_t>(mir_w_) * mir_h_);
  for (int y = 0; y < mir_h_; ++y)
    std::memcpy(px->data() + static_cast<size_t>(y) * mir_w_, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch,
                static_cast<size_t>(mir_w_) * 4);
  ctx_->Unmap(st.Get(), 0);
  *w = mir_w_, *h = mir_h_;
  return true;
}

bool begin_mirror(float frac, int lw, int lh, float plane_y, bool sky) {
  Guard g;
  return g_newest && g_newest->begin_mirror(frac, lw, lh, plane_y, sky);
}

void end_mirror() {
  Guard g;
  if (g_newest) g_newest->end_mirror();
}

bool read_mirror(std::vector<uint32_t>* px, int* w, int* h) {
  Guard g;
  return g_newest && px && w && h && g_newest->read_mirror(px, w, h);
}

bool read_mirror_side(int side, std::vector<uint32_t>* px, int* w, int* h) {
  Guard g;
  return g_newest && px && w && h && g_newest->read_mirror_side(side, px, w, h);
}

OffscreenStats mirror_stats() {
  Guard g;
  OffscreenStats o = {};
  if (g_newest) {
    const Gpu::OffStats& s = g_newest->mirror_stats();
    o.passes = s.passes, o.draws = s.draws, o.vertices = s.vertices, o.clears = s.clears;
  }
  return o;
}

bool begin_offscreen(int size, int logical) {
  Guard g;
  return g_newest && g_newest->begin_offscreen(size, logical);
}

void end_offscreen() {
  Guard g;
  if (g_newest) g_newest->end_offscreen();
}

bool read_offscreen(std::vector<uint32_t>* px, int* w, int* h) {
  Guard g;
  return g_newest && px && w && h && g_newest->read_offscreen(px, w, h);
}

// Sun map (sun_map.cpp), newest device.
void set_sun_world(const float* xyz, size_t vertices) {
  Guard g;
  Gpu::set_sun_world(xyz, vertices);  // kept for every device
  Gpu::set_walls(xyz, vertices / 3);
  params_changed();
}

void set_world_polys(const float* xyz, const uint16_t* counts, const uint32_t* tags, const uint32_t* flags,
                     size_t polys) {
  Guard g;
  Gpu::set_world_polys(xyz, counts, tags, flags, polys);
  params_changed();
}

SunPass sun_pass() {
  Guard g;
  return g_newest ? g_newest->sun_pass() : SunPass{};
}

bool draw_sun_world(float cut_y, uint64_t* triangles) {
  Guard g;
  return g_newest && g_newest->draw_sun_world(cut_y, triangles);
}

void set_sun_tile(int index, const float rect[4]) {
  Guard g;
  if (g_newest) g_newest->set_sun_tile(index, rect);
}

int sun_tiles() {
  Guard g;
  return g_newest ? g_newest->sun_tiles() : 0;
}

SunTile sun_tile(int index) {
  Guard g;
  return g_newest ? g_newest->sun_tile(index) : SunTile{};
}

bool draw_sun_tiles(float cut_margin, uint64_t* triangles) {
  Guard g;
  return g_newest && g_newest->draw_sun_tiles(cut_margin, triangles);
}

bool skin_tile(int tile, const float view[16], const float proj[16], const float* nodes, uint32_t node_count,
               const SkinPiece* pieces, int n, float shift, int cull, bool top) {
  Guard g;
  return g_newest && g_newest->skin_tile(tile, view, proj, nodes, node_count, pieces, n, shift, cull, top);
}

void drop_skin_geometry() {
  Guard g;
  if (g_newest) g_newest->drop_skin_geometry();
}

SkinTileStats skin_tile_stats() {
  Guard g;
  return g_newest ? g_newest->skin_tile_stats() : SkinTileStats{};
}
SkinMirrorStats skin_mirror_stats() {
  Guard g;
  return g_newest ? g_newest->skin_mirror_stats() : SkinMirrorStats{};
}

bool keep_lamp_tiles(const LampTile* info, int n, uint64_t* triangles) {
  Guard g;
  return g_newest && g_newest->keep_lamp_tiles(info, n, triangles);
}

void drop_lamp_tiles() {
  Guard g;
  if (g_newest) g_newest->drop_lamp_tiles();
}

bool keep_lamp_cubes(int slice, const LampCube cubes[2], uint64_t* triangles) {
  Guard g;
  return g_newest && g_newest->keep_lamp_cubes(slice, cubes, triangles);
}

void drop_lamp_cubes() {
  Guard g;
  if (g_newest) g_newest->drop_lamp_cubes();
}

void drop_lamp_cube(int cube) {
  Guard g;
  if (g_newest) g_newest->drop_lamp_cube(cube);
}

int lamp_cubes() {
  Guard g;
  return g_newest ? g_newest->lamp_cubes() : 0;
}

int lamp_tiles() {
  Guard g;
  return g_newest ? g_newest->lamp_tiles() : 0;
}

void set_lamp_shadow_params(const LampShadowParams& p) {
  Guard g;
  Gpu::lamp_params() = p;
  if (g_newest) g_newest->touch_lamps();
  params_changed();  // F5.5ib5a: an equal draw after this one must not keep the old constants
}

bool read_sun_depths(std::vector<float>* chars, std::vector<float>* world, int* size) {
  Guard g;
  return g_newest && g_newest->read_sun_depths(chars, world, size);
}

// Static layer (sun_map.cpp, F5.5): the newest device's.
bool begin_static_layer(int cascade, const float vp[16], float depth_range, int logical, const float rect[4]) {
  Guard g;
  return g_newest && g_newest->begin_static(cascade, vp, depth_range, logical, rect);
}

bool end_static_layer() {
  Guard g;
  return g_newest && g_newest->end_static();
}

bool begin_far_layer(int cascade, const float rect[4], int mode) {
  Guard g;
  return g_newest && g_newest->begin_far(cascade, rect, mode);
}

void swap_far_layers() {
  Guard g;
  if (g_newest) g_newest->swap_far();
}

bool end_far_layer() {
  Guard g;
  return g_newest && g_newest->end_far();
}

void drop_static_layer() {
  Guard g;
  if (g_newest) g_newest->drop_static();
}

StaticStats static_stats() {
  Guard g;
  return g_newest ? g_newest->static_stats() : StaticStats{};
}

bool read_static_depths(int cascade, std::vector<float>* props, std::vector<float>* world,
                        std::vector<float>* props_only) {
  Guard g;
  return g_newest && g_newest->read_static_depths(cascade, props, world, props_only);
}

// Character shadows (sun_map.cpp, F5.3b2): parameters for every device, map of the newest.
void set_shadow_params(const ShadowParams& p) {
  Guard g;
  if (g_newest && Gpu::shadow_params().view != p.view) g_newest->touch_lamps();
  Gpu::shadow_params() = p;
  params_changed();
}

void set_world_sun(const WorldSun& s) {
  Guard g;
  Gpu::world_sun() = s;
  params_changed();
}

void sun_shadow_drop() {
  Guard g;
  if (g_newest) g_newest->drop_shadow();
}

double present_cpu_ms() { return g_present_ms; }

float gpu_frame_ms() {
  Guard g;
  return g_newest ? g_newest->gq_last() : 0.0f;
}

void gpu_pass(GpuPass kind) {
  Guard g;
  if (g_newest) g_newest->gpu_pass(kind);
}

void gpu_pass_ms(float out[kGpuPasses]) {
  Guard g;
  for (int i = 0; i < kGpuPasses; ++i) out[i] = g_newest ? g_newest->gpu_pass_last()[i] : 0.0f;
}

void gpu_cost_log(const char* why) {
  Guard g;
  if (g_newest) g_newest->gq_log(why);
}

ShadowStats shadow_stats() {
  Guard g;
  return Gpu::shadow_counters();
}

OffscreenStats offscreen_stats() {
  Guard g;
  OffscreenStats o = {};
  if (g_newest) {
    const Gpu::OffStats& s = g_newest->off_stats();
    o.passes = s.passes;
    o.draws = s.draws;
    o.vertices = s.vertices;
    o.clears = s.clears;
  }
  return o;
}

bool Gpu::make_scaled_targets() {
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = static_cast<UINT>(lw_);
  td.Height = static_cast<UINT>(lh_);
  td.MipLevels = td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET;
  HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &lo_);
  if (SUCCEEDED(hr)) hr = dev_->CreateRenderTargetView(lo_.Get(), nullptr, &lo_rtv_);
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (SUCCEEDED(hr)) hr = dev_->CreateTexture2D(&td, nullptr, &up_);
  if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(up_.Get(), nullptr, &up_srv_);
  return SUCCEEDED(hr);
}

void Gpu::draw_textured(ID3D11ShaderResourceView* srv, int tw, int th, const float rect[4], const float uv[4],
                        bool masked, const float* clamp) {
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(rect_cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
  float* f = static_cast<float*>(m.pData);
  f[0] = uv[0], f[1] = uv[1], f[2] = uv[2], f[3] = uv[3];
  // rect (x, y, w, h in target pixels) -> clip space origin and extent.
  f[4] = rect[0] * 2.0f / tw - 1.0f, f[5] = 1.0f - rect[1] * 2.0f / th;
  f[6] = rect[2] * 2.0f / tw, f[7] = -rect[3] * 2.0f / th;
  f[8] = masked ? 1.0f : 0.0f, f[9] = clamp ? 1.0f : 0.0f, f[11] = 0.0f;
  f[10] = clamp ? static_cast<float>(g_ui_mode.load() > 0 ? g_ui_mode.load() : 1) : 0.0f;
  for (int i = 0; i < 4; ++i) f[12 + i] = clamp ? clamp[i] : 0.0f;
  ctx_->Unmap(rect_cb_.Get(), 0);
  ++epoch_;  // draw state caches rebind after this
  const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(tw), static_cast<float>(th), 0, 1};
  ctx_->RSSetViewports(1, &vp);
  ctx_->RSSetState(present_raster_.Get());
  ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(nullptr, 0);
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  ia_forget();
  ctx_->VSSetShader(rect_vs_.Get(), nullptr, 0);
  ctx_->PSSetShader(rect_ps_.Get(), nullptr, 0);
  ID3D11Buffer* cb = rect_cb_.Get();
  ctx_->VSSetConstantBuffers(0, 1, &cb);
  ctx_->PSSetConstantBuffers(0, 1, &cb);
  ctx_->PSSetShaderResources(0, 1, &srv);
  ID3D11SamplerState* smp = clamp ? linear_sampler_.Get() : point_sampler_.Get();
  ctx_->PSSetSamplers(0, 1, &smp);
  gs_reset();
  ctx_->Draw(4, 0);
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(0, 1, &none);
}

void Gpu::resolve() {
  resolve_ms();
  ID3D11RenderTargetView* rtv = lo_rtv_.Get();
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  const float rect[4] = {0, 0, static_cast<float>(lw_), static_cast<float>(lh_)};
  const float uv[4] = {0, 0, 1, 1};
  draw_textured(rt_srv_.Get(), lw_, lh_, rect, uv, false);
}

void Gpu::draw_rect(const RECT& r, const uint32_t* src, int src_pitch, bool masked, bool linear) {
  D3D11_BOX box;
  if (!rt_ || !up_ || !clip(r, lw_, lh_, &box)) return;
  ctx_->UpdateSubresource(up_.Get(), 0, &box,
                          reinterpret_cast<const uint8_t*>(src) + (box.top - r.top) * src_pitch + (box.left - r.left) * 4,
                          static_cast<UINT>(src_pitch), 0);
  ID3D11RenderTargetView* rtv = rtv_.Get();
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  const float bw = static_cast<float>(box.right - box.left), bh = static_cast<float>(box.bottom - box.top);
  float rect[4] = {box.left * scale_x(), box.top * scale_y(), bw * scale_x(), bh * scale_y()};
  float uv[4] = {box.left / static_cast<float>(lw_), box.top / static_cast<float>(lh_), bw / lw_, bh / lh_};
  if (ms_) {
    // MSAA: edges moved to the target pixel boundaries next to the pixel centers they enclose, so each pixel is
    // covered by all of its samples or none (as without MSAA), u/v moved with them (same texel per center).
    ms_dirty_ = true;
    for (int a = 0; a < 2; ++a) {
      const float e0 = rect[a], e1 = rect[a] + rect[a + 2];
      const float s0 = std::ceil(e0 - 0.5f), s1 = std::ceil(e1 - 0.5f);
      const float du = uv[a + 2] / rect[a + 2];
      uv[a] += (s0 - e0) * du;
      uv[a + 2] += ((s1 - e1) - (s0 - e0)) * du;
      rect[a] = s0;
      rect[a + 2] = s1 - s0;
    }
    if (rect[2] <= 0 || rect[3] <= 0) return;
  }
  const float cl[4] = {(box.left + 0.5f) / lw_, (box.top + 0.5f) / lh_, (box.right - 0.5f) / lw_,
                       (box.bottom - 0.5f) / lh_};
  draw_textured(up_srv_.Get(), rt_w_, rt_h_, rect, uv, masked, linear ? cl : nullptr);
  Counters& c = counters();
  ++c.writebacks;
  const uint64_t px = static_cast<uint64_t>(box.right - box.left) * (box.bottom - box.top);
  if (linear) ++c.rects_linear, c.px_linear += px;
  else if (masked) ++c.rects_changed;  // px_changed: counted per pixel by before_gpu_read
  else ++c.rects_point, c.px_point += px;
}

bool Gpu::read_whole(std::vector<uint32_t>* px, int* w, int* h) {
  if (!rt_) return false;
  before_gpu_read();
  resolve_ms();
  D3D11_TEXTURE2D_DESC td = {};
  rt_->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> st;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return false;
  ctx_->CopyResource(st.Get(), rt_.Get());
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  px->resize(static_cast<size_t>(rt_w_) * rt_h_);
  for (int y = 0; y < rt_h_; ++y)
    std::memcpy(px->data() + static_cast<size_t>(y) * rt_w_, static_cast<const uint8_t*>(m.pData) + y * m.RowPitch,
                static_cast<size_t>(rt_w_) * 4);
  ctx_->Unmap(st.Get(), 0);
  *w = rt_w_;
  *h = rt_h_;
  return true;
}

bool read_target(std::vector<uint32_t>* px, int* w, int* h) {
  Guard g;
  return g_newest && px && w && h && g_newest->read_whole(px, w, h);
}

bool bound_sampler(int slot, int* filter, int* max_anisotropy, int* address_u) {
  Guard g;
  if (!g_newest || slot < 0 || slot > 1) return false;
  ComPtr<ID3D11SamplerState> s;
  g_newest->ctx()->PSGetSamplers(static_cast<UINT>(slot), 1, &s);
  if (!s) return false;
  D3D11_SAMPLER_DESC d;
  s->GetDesc(&d);
  if (filter) *filter = static_cast<int>(d.Filter);
  if (max_anisotropy) *max_anisotropy = static_cast<int>(d.MaxAnisotropy);
  if (address_u) *address_u = static_cast<int>(d.AddressU);
  return true;
}

bool Gpu::make_target(int w, int h) {
  // Internal size (F3.4a): mode size x scale; scale 0 = the size the fitted image has on the output.
  float k = opt_.scale;
  if (k <= 0.0f) {
    k = 1.0f;
    if (!opt_.headless) {
      MONITORINFO mi = {sizeof(mi)};
      HMONITOR mon = wnd_ ? MonitorFromWindow(wnd_, MONITOR_DEFAULTTOPRIMARY)
                          : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
      if (GetMonitorInfoW(mon, &mi)) {
        const core::fit_map::Fit f =
            core::fit_map::fit(mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top, w, h);
        k = f.sx;
      }
    }
  }
  if (k < 1.0f) k = 1.0f;
  int pw = static_cast<int>(std::lround(w * static_cast<double>(k)));
  int ph = static_cast<int>(std::lround(h * static_cast<double>(k)));
  if (pw > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || ph > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) pw = w, ph = h;
  if (rt_ && lw_ == w && lh_ == h && rt_w_ == pw && rt_h_ == ph) return true;
  rt_.Reset();
  ms_.Reset();
  ms_dirty_ = false;
  rtv_.Reset();
  rt_srv_.Reset();
  staging_.Reset();
  lo_.Reset();
  lo_rtv_.Reset();
  up_.Reset();
  up_srv_.Reset();
  lw_ = w;
  lh_ = h;
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = static_cast<UINT>(pw);
  td.Height = static_cast<UINT>(ph);
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &rt_);
  if (SUCCEEDED(hr)) hr = dev_->CreateRenderTargetView(rt_.Get(), nullptr, &rtv_);
  if (SUCCEEDED(hr)) hr = dev_->CreateShaderResourceView(rt_.Get(), nullptr, &rt_srv_);
  if (SUCCEEDED(hr) && samples_ > 1) {  // draws go to a multisampled texture resolved into rt_ (F3.5)
    D3D11_TEXTURE2D_DESC md = td;
    md.SampleDesc.Count = static_cast<UINT>(samples_);
    md.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = dev_->CreateTexture2D(&md, nullptr, &ms_);
    if (SUCCEEDED(hr)) hr = dev_->CreateRenderTargetView(ms_.Get(), nullptr, rtv_.ReleaseAndGetAddressOf());
  }
  td.Width = static_cast<UINT>(w);  // the CPU side is always the logical size
  td.Height = static_cast<UINT>(h);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (SUCCEEDED(hr)) hr = dev_->CreateTexture2D(&td, nullptr, &staging_);
  rt_w_ = pw;
  rt_h_ = ph;
  // CPU pixels reach a scaled or multisampled target as drawn rectangles (upload texture).
  if (SUCCEEDED(hr) && (scaled() || samples_ > 1) && !make_scaled_targets()) hr = E_OUTOFMEMORY;
  if (FAILED(hr)) {
    CORE_LOG("render11: render target %dx%d (for %dx%d) failed %08lx", pw, ph, w, h, static_cast<unsigned long>(hr));
    rt_.Reset();
    ms_.Reset();
    rt_w_ = rt_h_ = lw_ = lh_ = 0;
    return false;
  }
  mirror_valid_ = false;
  dirty_ = RECT{0, 0, 0, 0};
  snap_.clear();
  if (scaled()) snap_.resize(static_cast<size_t>(w) * h);
  const float black[4] = {0, 0, 0, 1};
  ctx_->ClearRenderTargetView(rtv_.Get(), black);
  CORE_LOG("render11: render target %dx%d for a %dx%d image (scale %.3f x %.3f, MSAA %dx)", pw, ph, w, h, scale_x(),
           scale_y(), samples_);
  return true;
}

bool Gpu::make_depth(Fmt f, int w, int h, ComPtr<ID3D11DepthStencilView>* out) {
  D3D11_TEXTURE2D_DESC td = {};
  // The target's size when w x h is the logical target size, else w x h scaled the same way.
  const bool same = w == lw_ && h == lh_;
  td.Width = static_cast<UINT>(same ? rt_w_ : std::lround(w * static_cast<double>(scale_x())));
  td.Height = static_cast<UINT>(same ? rt_h_ : std::lround(h * static_cast<double>(scale_y())));
  td.MipLevels = 1;
  td.ArraySize = 1;
  const DXGI_FORMAT df = gpu_format(f);
  // Typeless with a shader view where the format has one (F5.7b1: the water reflection reads the Z).
  const DXGI_FORMAT tf = df == DXGI_FORMAT_D24_UNORM_S8_UINT ? DXGI_FORMAT_R24G8_TYPELESS
                         : df == DXGI_FORMAT_D16_UNORM       ? DXGI_FORMAT_R16_TYPELESS
                         : df == DXGI_FORMAT_D32_FLOAT       ? DXGI_FORMAT_R32_TYPELESS
                                                             : df;
  td.Format = tf;
  td.SampleDesc.Count = static_cast<UINT>(samples_);  // a Z buffer is bound with the draw target
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_DEPTH_STENCIL | (tf != df ? D3D11_BIND_SHADER_RESOURCE : 0u);
  ComPtr<ID3D11Texture2D> t;
  HRESULT hr = dev_->CreateTexture2D(&td, nullptr, &t);
  D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
  dd.Format = df;
  dd.ViewDimension = samples_ > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
  if (SUCCEEDED(hr)) hr = dev_->CreateDepthStencilView(t.Get(), &dd, out->ReleaseAndGetAddressOf());
  if (SUCCEEDED(hr))
    CORE_LOG("render11: depth %s %ux%u MSAA %dx%s", name(f), td.Width, td.Height, samples_,
             tf != df ? " (shader view)" : "");
  if (FAILED(hr)) {
    CORE_LOG("render11: depth %s %dx%d failed %08lx", name(f), w, h, static_cast<unsigned long>(hr));
    return false;
  }
  ctx_->ClearDepthStencilView(out->Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
  return true;
}

void Gpu::set_mirror(uint8_t* mem, int pitch) {
  if (!mem) before_gpu_read();  // keep the CPU changes of a mirror going away
  mirror_ = mem;
  mirror_pitch_ = pitch;
  mirror_valid_ = false;
  dirty_ = RECT{0, 0, 0, 0};
}

void Gpu::cpu_read() {
  if (!mirror_ || mirror_valid_) return;
  read_rect(RECT{0, 0, lw_, lh_}, mirror_, mirror_pitch_);
  mirror_valid_ = true;
  if (!snap_.empty())
    for (int y = 0; y < lh_; ++y)
      std::memcpy(snap_.data() + static_cast<size_t>(y) * lw_, mirror_ + y * mirror_pitch_, static_cast<size_t>(lw_) * 4);
  if (opt_.on_readback) opt_.on_readback();
}

void Gpu::cpu_wrote(const RECT& r) {
  if (!mirror_) return;
  if (!mirror_valid_) {  // the rest of the mirror is stale: upload this rect now
    write_rect(r, mirror_ + r.top * mirror_pitch_ + r.left * 4, mirror_pitch_);
    return;
  }
  if (dirty_.right <= dirty_.left) {
    dirty_ = r;
  } else {
    dirty_.left = std::min(dirty_.left, r.left);
    dirty_.top = std::min(dirty_.top, r.top);
    dirty_.right = std::max(dirty_.right, r.right);
    dirty_.bottom = std::max(dirty_.bottom, r.bottom);
  }
}

void Gpu::put_rect(const RECT& r, const uint32_t* src, int src_pitch) {
  if (mirror_ && mirror_valid_) {
    D3D11_BOX box;
    if (!clip(r, lw_, lh_, &box)) return;
    for (UINT y = box.top; y < box.bottom; ++y)
      std::memcpy(mirror_ + y * mirror_pitch_ + box.left * 4,
                  reinterpret_cast<const uint8_t*>(src) + (y - r.top) * src_pitch + (box.left - r.left) * 4,
                  (box.right - box.left) * 4);
    cpu_wrote(RECT{static_cast<LONG>(box.left), static_cast<LONG>(box.top), static_cast<LONG>(box.right),
                   static_cast<LONG>(box.bottom)});
    return;
  }
  write_rect(r, reinterpret_cast<const uint8_t*>(src), src_pitch);
}

void Gpu::blit_rect(const RECT& r, const uint32_t* src, int src_pitch, bool to_mirror) {
  D3D11_BOX box;
  if (!scaled() || g_ui_mode.load() == 0 || !rt_ || !clip(r, lw_, lh_, &box)) {
    if (to_mirror) put_rect(r, src, src_pitch);
    else write_rect(r, reinterpret_cast<const uint8_t*>(src), src_pitch);
    return;
  }
  before_gpu_read();  // CPU changes under the blit go first
  if (to_mirror && mirror_ && mirror_valid_) {
    for (UINT y = box.top; y < box.bottom; ++y) {
      const uint8_t* s = reinterpret_cast<const uint8_t*>(src) + (y - r.top) * src_pitch + (box.left - r.left) * 4;
      std::memcpy(mirror_ + y * mirror_pitch_ + box.left * 4, s, (box.right - box.left) * 4);
      if (!snap_.empty()) std::memcpy(snap_.data() + static_cast<size_t>(y) * lw_ + box.left, s, (box.right - box.left) * 4);
    }
  }
  const UINT w = box.right - box.left, h = box.bottom - box.top;
  std::vector<uint32_t> tmp(static_cast<size_t>(w) * h);
  for (UINT y = 0; y < h; ++y) {
    const uint32_t* s = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(src) + (box.top - r.top + y) * src_pitch) +
                        (box.left - r.left);
    for (UINT x = 0; x < w; ++x) tmp[y * w + x] = s[x] | 0xff000000u;
  }
  draw_rect(RECT{static_cast<LONG>(box.left), static_cast<LONG>(box.top), static_cast<LONG>(box.right),
                 static_cast<LONG>(box.bottom)},
            tmp.data(), static_cast<int>(w * 4), false, true);
}

bool Gpu::filtered_blits() const { return scaled() && g_ui_mode.load() != 0 && rt_ && up_; }

bool Gpu::blit_src(const RECT& r, const uint32_t* src, int sw, int sh, bool to_mirror) {
  if (!scaled() || g_ui_mode.load() == 0 || !rt_ || !up_ || sw <= 0 || sh <= 0 || sw > lw_ || sh > lh_) return false;
  const int dw = r.right - r.left, dh = r.bottom - r.top;
  if (dw <= 0 || dh <= 0 || r.left < 0 || r.top < 0 || r.right > lw_ || r.bottom > lh_) return false;
  before_gpu_read();  // CPU changes under the blit go first
  if (to_mirror && mirror_ && mirror_valid_) {
    for (int y = 0; y < dh; ++y) {
      const uint32_t* s = src + static_cast<size_t>(y * sh / dh) * sw;
      uint32_t* m = reinterpret_cast<uint32_t*>(mirror_ + (r.top + y) * mirror_pitch_) + r.left;
      uint32_t* o = snap_.empty() ? nullptr : snap_.data() + static_cast<size_t>(r.top + y) * lw_ + r.left;
      for (int x = 0; x < dw; ++x) {
        const uint32_t v = s[x * sw / dw];
        if (!(v >> 24)) continue;
        m[x] = v;
        if (o) o[x] = v;
      }
    }
  }
  const D3D11_BOX ub = {0, 0, 0, static_cast<UINT>(sw), static_cast<UINT>(sh), 1};
  ctx_->UpdateSubresource(up_.Get(), 0, &ub, src, static_cast<UINT>(sw) * 4, 0);
  ID3D11RenderTargetView* rtv = rtv_.Get();
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  float rect[4] = {r.left * scale_x(), r.top * scale_y(), dw * scale_x(), dh * scale_y()};
  float uv[4] = {0, 0, sw / static_cast<float>(lw_), sh / static_cast<float>(lh_)};
  if (ms_) {  // as draw_rect: whole target pixels, u/v moved with the edges
    ms_dirty_ = true;
    for (int a = 0; a < 2; ++a) {
      const float e0 = rect[a], e1 = rect[a] + rect[a + 2];
      const float s0 = std::ceil(e0 - 0.5f), s1 = std::ceil(e1 - 0.5f);
      const float du = uv[a + 2] / rect[a + 2];
      uv[a] += (s0 - e0) * du;
      uv[a + 2] += ((s1 - e1) - (s0 - e0)) * du;
      rect[a] = s0;
      rect[a + 2] = s1 - s0;
    }
    if (rect[2] <= 0 || rect[3] <= 0) return true;
  }
  const float cl[4] = {0.5f / lw_, 0.5f / lh_, (sw - 0.5f) / lw_, (sh - 0.5f) / lh_};
  draw_textured(up_srv_.Get(), rt_w_, rt_h_, rect, uv, true, cl);
  Counters& c = counters();
  ++c.writebacks;
  ++c.rects_linear;
  c.px_linear += static_cast<uint64_t>(dw) * dh;
  return true;
}

void Gpu::before_gpu_read() {
  if (!mirror_ || dirty_.right <= dirty_.left) return;
  const RECT d = dirty_;
  dirty_ = RECT{0, 0, 0, 0};
  if (!scaled() || snap_.empty()) {
    write_rect(d, mirror_ + d.top * mirror_pitch_ + d.left * 4, mirror_pitch_);
    return;
  }
  // Only the pixels the CPU changed since the read go to the scaled target (alpha marks them).
  D3D11_BOX box;
  if (!clip(d, lw_, lh_, &box)) return;
  const UINT w = box.right - box.left, h = box.bottom - box.top;
  std::vector<uint32_t> tmp(static_cast<size_t>(w) * h);
  bool any = false;
  uint64_t n_changed = 0;
  for (UINT y = 0; y < h; ++y) {
    uint32_t* m = reinterpret_cast<uint32_t*>(mirror_ + (box.top + y) * mirror_pitch_) + box.left;
    uint32_t* o = snap_.data() + static_cast<size_t>(box.top + y) * lw_ + box.left;
    for (UINT x = 0; x < w; ++x) {
      const bool changed = ((m[x] ^ o[x]) & 0x00ffffffu) != 0;
      tmp[y * w + x] = changed ? (m[x] | 0xff000000u) : 0u;
      any |= changed;
      n_changed += changed ? 1 : 0;
      o[x] = m[x];
    }
  }
  counters().px_changed += n_changed;
  if (any)
    draw_rect(RECT{static_cast<LONG>(box.left), static_cast<LONG>(box.top), static_cast<LONG>(box.right),
                   static_cast<LONG>(box.bottom)},
              tmp.data(), static_cast<int>(w * 4), true);
}

void Gpu::before_gpu_write() {
  before_gpu_read();
  mirror_valid_ = false;
  if (ms_) ms_dirty_ = true;
}

void Gpu::read_rect(const RECT& r, uint8_t* dst, int dst_pitch) {
  D3D11_BOX box;
  if (!rt_ || !clip(r, lw_, lh_, &box)) return;
  const double t0 = now_ms();
  if (scaled()) {
    resolve();
    ctx_->CopySubresourceRegion(staging_.Get(), 0, box.left, box.top, 0, lo_.Get(), 0, &box);
  } else {
    resolve_ms();
    ctx_->CopySubresourceRegion(staging_.Get(), 0, box.left, box.top, 0, rt_.Get(), 0, &box);
  }
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
  const UINT bytes = (box.right - box.left) * 4;
  for (UINT y = box.top; y < box.bottom; ++y)
    std::memcpy(dst + (y - r.top) * dst_pitch + (box.left - r.left) * 4,
                static_cast<const uint8_t*>(m.pData) + y * m.RowPitch + box.left * 4, bytes);
  ctx_->Unmap(staging_.Get(), 0);
  Counters& c = counters();
  ++c.readbacks;
  c.readback_ms += now_ms() - t0;
}

void Gpu::write_rect(const RECT& r, const uint8_t* src, int src_pitch) {
  D3D11_BOX box;
  if (!rt_ || !clip(r, lw_, lh_, &box)) return;
  const UINT w = box.right - box.left, h = box.bottom - box.top;
  std::vector<uint32_t> tmp(static_cast<size_t>(w) * h);
  for (UINT y = 0; y < h; ++y) {
    const uint32_t* s = reinterpret_cast<const uint32_t*>(src + (box.top - r.top + y) * src_pitch) + (box.left - r.left);
    for (UINT x = 0; x < w; ++x) tmp[y * w + x] = s[x] | 0xff000000u;
  }
  if (scaled() || ms_) {
    // The mirror is stale here, so the snapshot no longer describes the target.
    draw_rect(RECT{static_cast<LONG>(box.left), static_cast<LONG>(box.top), static_cast<LONG>(box.right),
                   static_cast<LONG>(box.bottom)},
              tmp.data(), static_cast<int>(w * 4), false);
    return;
  }
  ctx_->UpdateSubresource(rt_.Get(), 0, &box, tmp.data(), w * 4, 0);
  ++counters().writebacks;
}

void Gpu::fill_rect(const RECT& r, uint32_t bgra) {
  if (!rtv_) return;
  if (mirror_ && mirror_valid_) {  // fill the mirror: no GPU round trip
    D3D11_BOX box;
    if (!clip(r, lw_, lh_, &box)) return;
    for (UINT y = box.top; y < box.bottom; ++y) {
      uint32_t* row = reinterpret_cast<uint32_t*>(mirror_ + y * mirror_pitch_);
      for (UINT x = box.left; x < box.right; ++x) row[x] = bgra | 0xff000000u;
    }
    cpu_wrote(RECT{static_cast<LONG>(box.left), static_cast<LONG>(box.top), static_cast<LONG>(box.right),
                   static_cast<LONG>(box.bottom)});
    return;
  }
  before_gpu_write();
  const float c[4] = {((bgra >> 16) & 255) / 255.0f, ((bgra >> 8) & 255) / 255.0f, (bgra & 255) / 255.0f, 1.0f};
  D3D11_BOX box;
  if (!clip(r, lw_, lh_, &box)) return;
  const D3D11_RECT rr = phys(D3D11_RECT{static_cast<LONG>(box.left), static_cast<LONG>(box.top),
                                        static_cast<LONG>(box.right), static_cast<LONG>(box.bottom)});
  if (rr.right > rr.left && rr.bottom > rr.top) ctx_->ClearView(rtv_.Get(), c, &rr, 1);
}

void Gpu::set_window(HWND wnd) {
  wnd_ = wnd;
  if (opt_.headless || opt_.keep_window || !wnd) return;
  MONITORINFO mi = {sizeof(mi)};
  GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTOPRIMARY), &mi);
  const RECT& m = mi.rcMonitor;
  SetWindowLongW(wnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
  SetWindowLongW(wnd, GWL_EXSTYLE, 0);
  SetWindowPos(wnd, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  CORE_LOG("render11: %s window %ldx%ld at %ld,%ld", opt_.exclusive ? "exclusive fullscreen (borderless until shown)" : "borderless",
           m.right - m.left, m.bottom - m.top, m.left, m.top);
}

void Gpu::release_output() {
  if (swap_) {
    BOOL fs = FALSE;
    if (SUCCEEDED(swap_->GetFullscreenState(&fs, nullptr)) && fs) swap_->SetFullscreenState(FALSE, nullptr);
    swap_rtv_.Reset();
    if (latency_wait_) CloseHandle(latency_wait_);
    latency_wait_ = nullptr;
    swap_.Reset();
    // DXGI frees the swap chain (and its claim on the window) only once the context drops its references.
    ctx_->ClearState();
    ++gs_gen_;
    ia_forget();
    ctx_->Flush();
    ++epoch_;
    ++srv_gen_;
    CORE_LOG("render11: swap chain released (display mode ended)");
  }
  swap_w_ = swap_h_ = 0;
  wnd_ = nullptr;
}

// Exclusive fullscreen (D41, D46): entered while the window is in the foreground, left (and the window
// minimized) when another window takes the foreground, so Alt+Tab works. The output mode is the one that
// matches the buffers, i.e. the monitor's current mode, because the window covers the monitor.
void Gpu::manage_fullscreen() {
  BOOL fs = FALSE;
  if (FAILED(swap_->GetFullscreenState(&fs, nullptr))) return;
  const bool fg = GetForegroundWindow() == wnd_ && !IsIconic(wnd_);
  if (fg && !fs) {
    const DWORD now = GetTickCount();
    if (fs_retry_ && now - fs_retry_ < 1000) return;
    const HRESULT hr = swap_->SetFullscreenState(TRUE, nullptr);
    fs_retry_ = FAILED(hr) ? (now ? now : 1) : 0;
    CORE_LOG("render11: exclusive fullscreen on -> %08lx", static_cast<unsigned long>(hr));
    if (SUCCEEDED(hr)) swap_w_ = swap_h_ = 0;  // ResizeBuffers after a state change
  } else if (!fg && fs) {
    const HRESULT hr = swap_->SetFullscreenState(FALSE, nullptr);
    CORE_LOG("render11: exclusive fullscreen off (focus lost) -> %08lx", static_cast<unsigned long>(hr));
    ShowWindow(wnd_, SW_MINIMIZE);
    swap_w_ = swap_h_ = 0;
  }
}

bool Gpu::make_swapchain(int w, int h) {
  if (swap_) {
    swap_rtv_.Reset();
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    const HRESULT hr =
        swap_->ResizeBuffers(0, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_UNKNOWN, swap_flags_);
    if (FAILED(hr)) {
      CORE_LOG("render11: ResizeBuffers %dx%d failed %08lx", w, h, static_cast<unsigned long>(hr));
      return false;
    }
  } else {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(dev_.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
      return false;
    // Tearing (sync interval 0 shown at once) exists only with vsync off and where DXGI 1.5 reports it.
    tearing_ = false;
    if (!opt_.vsync) {
      ComPtr<IDXGIFactory5> f5;
      BOOL allow = FALSE;
      if (SUCCEEDED(factory.As(&f5)) &&
          SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))))
        tearing_ = allow != FALSE;
    }
    swap_flags_ = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                  (tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u);
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = static_cast<UINT>(w);
    sd.Height = static_cast<UINT>(h);
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = swap_flags_;
    const HRESULT hr = factory->CreateSwapChainForHwnd(dev_.Get(), wnd_, &sd, nullptr, nullptr, &swap_);
    if (FAILED(hr)) {
      const uint64_t n = ++counters().swap_chain_failures;
      CORE_LOG_RATE(5000, "render11: CreateSwapChainForHwnd %dx%d failed %08lx (%llu failures so far)", w, h,
                    static_cast<unsigned long>(hr), static_cast<unsigned long long>(n));
      return false;
    }
    ++counters().swap_chains;
    factory->MakeWindowAssociation(wnd_, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    // Frame latency: the CPU may queue at most max_latency frames ahead of the display (input lag).
    latency_wait_ = nullptr;
    ComPtr<IDXGISwapChain2> s2;
    const int lat = opt_.max_latency < 1 ? 1 : (opt_.max_latency > 16 ? 16 : opt_.max_latency);
    if (SUCCEEDED(swap_.As(&s2)) && SUCCEEDED(s2->SetMaximumFrameLatency(static_cast<UINT>(lat))))
      latency_wait_ = s2->GetFrameLatencyWaitableObject();
    std::snprintf(g_present_mode, sizeof g_present_mode, "flip-discard %s latency %d %s",
                  opt_.vsync ? "vsync" : (tearing_ ? "no-vsync tearing" : "no-vsync (tearing unsupported)"),
                  latency_wait_ ? lat : 0, opt_.exclusive ? "exclusive" : "borderless");
    CORE_LOG("render11: swap chain %dx%d %s", w, h, g_present_mode);
  }
  ComPtr<ID3D11Texture2D> buf;
  if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&buf))) ||
      FAILED(dev_->CreateRenderTargetView(buf.Get(), nullptr, &swap_rtv_)))
    return false;
  swap_w_ = w;
  swap_h_ = h;
  return true;
}

void Gpu::present() {
  present_frame();
  if (side_drawn_) clear_side_panels();  // shown once: a frame that does not draw them again shows black
}

void Gpu::gq_mark(bool end) {
  if (!gq_open_) return;
  GpuFrameQ& q = gq_[gq_i_];
  if (!end && !q.a) {
    ctx_->End(q.ta.Get());
    q.a = true;
  } else if (end && q.a) {
    ctx_->End(q.tb.Get());
    q.b = true;
  }
}

void Gpu::gp_mark(int kind) {
  GpuFrameQ& q = gq_[gq_i_];
  if (q.n >= GpuFrameQ::kMarks) {
    ++gp_over_;
    return;
  }
  ComPtr<ID3D11Query>& m = q.m[q.n];
  const D3D11_QUERY_DESC ts = {D3D11_QUERY_TIMESTAMP, 0};
  if (!m && FAILED(dev_->CreateQuery(&ts, &m))) return;
  ctx_->End(m.Get());
  q.kind[q.n++] = static_cast<uint8_t>(kind);
  gp_kind_ = kind;
}

void Gpu::gp_read(GpuFrameQ& q, uint64_t t0, uint64_t t1, double ms_per_tick) {
  float ms[kGpuPasses] = {};
  uint64_t from = t0;
  int kind = kGpuOut;
  for (int i = 0; i <= q.n; ++i) {
    UINT64 t = t1;
    if (i < q.n && ctx_->GetData(q.m[i].Get(), &t, sizeof t, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
    if (t > from) ms[kind] += float(double(t - from) * ms_per_tick), from = t;
    if (i < q.n) kind = q.kind[i];
  }
  for (int i = 0; i < kGpuPasses; ++i) gp_last_[i] = ms[i], gp_sum_[i] += ms[i];
  ++gp_frames_;
  gp_marks_ += static_cast<uint64_t>(q.n);
}

// Closes the current frame's queries (before Present), reads the oldest slot if ready, opens the next frame.
void Gpu::gq_boundary() {
  if (gq_failed_ || !dev_) return;
  if (!gq_[0].dj) {
    D3D11_QUERY_DESC dj = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, ts = {D3D11_QUERY_TIMESTAMP, 0};
    for (GpuFrameQ& q : gq_)
      if (FAILED(dev_->CreateQuery(&dj, &q.dj)) || FAILED(dev_->CreateQuery(&ts, &q.t0)) ||
          FAILED(dev_->CreateQuery(&ts, &q.ta)) || FAILED(dev_->CreateQuery(&ts, &q.tb)) ||
          FAILED(dev_->CreateQuery(&ts, &q.t1))) {
        gq_failed_ = true;
        CORE_LOG("gpu_cost: queries not created (meter off)");
        return;
      }
  }
  if (gq_open_) {
    GpuFrameQ& q = gq_[gq_i_];
    ctx_->End(q.t1.Get());
    ctx_->End(q.dj.Get());
    q.used = true;
    gq_open_ = false;
    gq_i_ = (gq_i_ + 1) % kGpuQ;
  }
  GpuFrameQ& r = gq_[gq_i_];  // the oldest frame: its slot is reused now
  if (r.used) {
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d = {};
    UINT64 t0 = 0, ta = 0, tb = 0, t1 = 0;
    const UINT nf = D3D11_ASYNC_GETDATA_DONOTFLUSH;
    if (ctx_->GetData(r.dj.Get(), &d, sizeof d, nf) == S_OK && !d.Disjoint && d.Frequency &&
        ctx_->GetData(r.t0.Get(), &t0, sizeof t0, nf) == S_OK && ctx_->GetData(r.t1.Get(), &t1, sizeof t1, nf) == S_OK) {
      const double k = 1000.0 / double(d.Frequency);
      gq_last_ = float(double(t1 - t0) * k);
      gp_read(r, t0, t1, k);
      if (gq_frame_.size() < 400000) gq_frame_.push_back(float(double(t1 - t0) * k));
      if (r.a && r.b && ctx_->GetData(r.ta.Get(), &ta, sizeof ta, nf) == S_OK &&
          ctx_->GetData(r.tb.Get(), &tb, sizeof tb, nf) == S_OK && gq_sun_.size() < 400000)
        gq_sun_.push_back(float(double(tb - ta) * k));
    }
    r.used = r.a = r.b = false;
  }
  r.n = 0;
  gp_kind_ = kGpuOut;
  ctx_->Begin(r.dj.Get());
  ctx_->End(r.t0.Get());
  gq_open_ = true;
  const double now = now_ms();
  if (gq_last_log_ == 0) gq_last_log_ = now;
  if (now - gq_last_log_ >= 60000.0) {
    gq_log("60 s");
    gq_last_log_ = now;
  }
}

void Gpu::gq_log(const char* why) {
  auto line = [&](const char* what, std::vector<float>& v) {
    if (v.empty()) return;
    std::vector<float> s = v;
    std::sort(s.begin(), s.end());
    double sum = 0;
    size_t over8 = 0;
    for (float x : s) sum += x, over8 += x >= 8.0f;
    CORE_LOG("gpu_cost: %s: %s: %zu frames, avg %.3f p50 %.3f p90 %.3f p99 %.3f max %.3f ms, >= 8 ms %zu", why, what,
             s.size(), sum / double(s.size()), s[s.size() / 2], s[s.size() * 9 / 10], s[s.size() * 99 / 100],
             s.back(), over8);
  };
  line("frame", gq_frame_);
  line("sun pass", gq_sun_);
  if (gp_frames_) {
    const double n = double(gp_frames_);
    CORE_LOG("gpu_cost: %s: by pass, mean ms: sun %.3f static %.3f far %.3f lamps %.3f mirror %.3f scene %.3f water %.3f "
             "ui %.3f out %.3f idle %.3f; marks %.1f per frame, over the limit %llu", why, gp_sum_[kGpuSun] / n,
             gp_sum_[kGpuStatic] / n, gp_sum_[kGpuFar] / n, gp_sum_[kGpuLamps] / n, gp_sum_[kGpuMirror] / n,
             gp_sum_[kGpuScene] / n, gp_sum_[kGpuWater] / n, gp_sum_[kGpuUi] / n, gp_sum_[kGpuOut] / n,
             gp_sum_[kGpuIdle] / n, double(gp_marks_) / n, static_cast<unsigned long long>(gp_over_));
  }
  std::fill(std::begin(gp_sum_), std::end(gp_sum_), 0.0);
  gp_frames_ = gp_marks_ = gp_over_ = 0;
  gq_frame_.clear();
  gq_sun_.clear();
}

void Gpu::present_frame() {
  fog_check_frame();
  ++counters().presents;
  hidden_frame_end(*this);
  gq_boundary();
  pick_frame_end();
  before_gpu_read();
  const int req = g_msaa_req.load();
  if (req >= 0 && req != samples_req_) apply_samples(req);
  resolve_ms();
  if (opt_.headless || !wnd_ || !rt_) return;
  if (opt_.exclusive && swap_) manage_fullscreen();
  RECT cr;
  GetClientRect(wnd_, &cr);
  const int w = cr.right - cr.left, h = cr.bottom - cr.top;
  if (w <= 0 || h <= 0) return;
  if ((!swap_ || w != swap_w_ || h != swap_h_) && !make_swapchain(w, h)) return;

  ++epoch_;
  ID3D11RenderTargetView* rtv = swap_rtv_.Get();
  ctx_->OMSetRenderTargets(1, &rtv, nullptr);
  const float black[4] = {0, 0, 0, 1};
  ctx_->ClearRenderTargetView(rtv, black);
  // Fit: the same rectangle the input mapping uses (core/fit_map.h, D41).
  // Fitted from the logical size, so a scaled target that matches the output is copied 1:1 (F3.4a).
  const core::fit_map::Fit f = core::fit_map::fit(w, h, lw_, lh_);
  D3D11_VIEWPORT vp = {};
  vp.TopLeftX = static_cast<float>(f.ox);
  vp.TopLeftY = static_cast<float>(f.oy);
  vp.Width = static_cast<float>(lw_ * static_cast<double>(f.sx));
  vp.Height = static_cast<float>(lh_ * static_cast<double>(f.sy));
  vp.MaxDepth = 1;
  ctx_->RSSetViewports(1, &vp);
  ctx_->RSSetState(present_raster_.Get());
  ctx_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  ctx_->OMSetDepthStencilState(nullptr, 0);
  ctx_->IASetInputLayout(nullptr);
  ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ia_forget();
  ctx_->VSSetShader(present_vs_.Get(), nullptr, 0);
  ctx_->PSSetShader(present_ps_.Get(), nullptr, 0);
  ID3D11ShaderResourceView* srv = rt_srv_.Get();
  ctx_->PSSetShaderResources(0, 1, &srv);
  ID3D11SamplerState* smp = present_sampler_.Get();
  ctx_->PSSetSamplers(0, 1, &smp);
  gs_reset();
  ctx_->Draw(3, 0);
  const double t = now_ms();
  core::frame_window::add(frames_, t);
  if (g_overlay.load(std::memory_order_relaxed)) draw_overlay(t);
  ID3D11ShaderResourceView* none = nullptr;
  ctx_->PSSetShaderResources(0, 1, &none);
  // Present hooks of capture overlays (NVIDIA ShadowPlay) draw into this buffer with the state we leave: the
  // whole output as viewport, not the counter box (F3.7: shadow only with our counter on).
  D3D11_VIEWPORT full = {};
  full.Width = static_cast<float>(w);
  full.Height = static_cast<float>(h);
  full.MaxDepth = 1;
  ctx_->RSSetViewports(1, &full);
  if (opt_.probe_output_alpha) probe_output_alpha();
  // Tearing is not allowed while in exclusive fullscreen (DXGI rejects the flag there).
  BOOL fs = FALSE;
  if (opt_.exclusive) swap_->GetFullscreenState(&fs, nullptr);
  const UINT sync = opt_.vsync ? 1u : 0u;
  const UINT flags = (tearing_ && !fs) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
  gpu_pass(kGpuIdle);
  LARGE_INTEGER pt0, pt1, pfq;
  QueryPerformanceCounter(&pt0);
  const HRESULT hr = swap_->Present(sync, flags);
  QueryPerformanceCounter(&pt1);
  QueryPerformanceFrequency(&pfq);
  const double pms = double(pt1.QuadPart - pt0.QuadPart) * 1000.0 / double(pfq.QuadPart);
  g_present_ms += pms;
  static uint32_t slow_presents = 0;
  if (pms >= 40.0 && ++slow_presents <= 50) CORE_LOG("render11 slow present: %.1f ms (slow presents %u)", pms, slow_presents);
  if (FAILED(hr)) {
    ++counters().present_failures;
    CORE_LOG_RATE(10000, "render11: Present failed %08lx", static_cast<unsigned long>(hr));
  }
  // Wait until the display queue has room, so the next frame starts from fresh input.
  if (latency_wait_) {
    const double w0 = now_ms();
    WaitForSingleObjectEx(latency_wait_, 100, TRUE);
    counters().latency_wait_ms += now_ms() - w0;
    g_present_ms += now_ms() - w0;
  }
}

// The output buffer's alpha must be opaque everywhere: on a hardware overlay plane it may be honored (F3.7).
void Gpu::probe_output_alpha() {
  ComPtr<ID3D11Texture2D> buf, st;
  if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&buf)))) return;
  D3D11_TEXTURE2D_DESC td = {};
  buf->GetDesc(&td);
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  td.MiscFlags = 0;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &st))) return;
  ctx_->CopyResource(st.Get(), buf.Get());
  D3D11_MAPPED_SUBRESOURCE m = {};
  if (FAILED(ctx_->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
  int lo = 255;
  for (UINT y = 0; y < td.Height; ++y) {
    const uint8_t* row = static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch;
    for (UINT x = 0; x < td.Width; ++x) lo = std::min<int>(lo, row[x * 4 + 3]);
  }
  ctx_->Unmap(st.Get(), 0);
  counters().output_alpha_min = lo;
}

bool Gpu::make_overlay(int lines) {
  // Text height ~1.5% of the output height (22 px at 1440), at least 14 px.
  const int px = std::max(14, swap_h_ * 22 / 1440);
  if (ov_tex_ && px == ov_font_px_ && lines == ov_lines_) return true;
  free_overlay();
  ov_font_px_ = px;
  ov_lines_ = lines;
  ov_dc_ = CreateCompatibleDC(nullptr);
  if (!ov_dc_) return false;
  ov_font_ = CreateFontW(-px, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
  ov_old_font_ = static_cast<HFONT>(SelectObject(ov_dc_, ov_font_));
  TEXTMETRICW tm = {};
  GetTextMetricsW(ov_dc_, &tm);
  ov_line_ = tm.tmHeight;
  const int pad = px / 3;
  ov_w_ = kOverlayChars * tm.tmAveCharWidth + 2 * pad;
  ov_h_ = lines * ov_line_ + 2 * pad;
  BITMAPINFO bi = {};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = ov_w_;
  bi.bmiHeader.biHeight = -ov_h_;  // top-down
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  void* bits = nullptr;
  ov_bmp_ = CreateDIBSection(ov_dc_, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!ov_bmp_) return false;
  ov_bits_ = static_cast<uint32_t*>(bits);
  ov_old_bmp_ = static_cast<HBITMAP>(SelectObject(ov_dc_, ov_bmp_));
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = static_cast<UINT>(ov_w_);
  td.Height = static_cast<UINT>(ov_h_);
  td.MipLevels = td.ArraySize = 1;
  td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(dev_->CreateTexture2D(&td, nullptr, &ov_tex_)) ||
      FAILED(dev_->CreateShaderResourceView(ov_tex_.Get(), nullptr, &ov_srv_)))
    return false;
  ov_next_ms_ = 0;
  return true;
}

void Gpu::free_overlay() {
  ov_srv_.Reset();
  ov_tex_.Reset();
  if (ov_dc_) {
    if (ov_old_bmp_) SelectObject(ov_dc_, ov_old_bmp_);
    if (ov_old_font_) SelectObject(ov_dc_, ov_old_font_);
    DeleteDC(ov_dc_);
  }
  if (ov_bmp_) DeleteObject(ov_bmp_);
  if (ov_font_) DeleteObject(ov_font_);
  ov_dc_ = nullptr;
  ov_bmp_ = ov_old_bmp_ = nullptr;
  ov_font_ = ov_old_font_ = nullptr;
  ov_bits_ = nullptr;
  ov_font_px_ = 0;
}

void Gpu::draw_overlay(double now) {
  if (now >= ov_next_ms_) {
    ov_next_ms_ = now + 250.0;
    const core::frame_window::Summary s = core::frame_window::summary(frames_, now, 1000.0);
    char line[2 + kOverlayExtra][kOverlayChars + 1] = {};
    std::snprintf(line[0], sizeof line[0], "%6.1f fps %6.2f ms  p99 %6.2f  max %6.2f", s.fps, s.avg_ms, s.p99_ms,
                  s.max_ms);
    std::snprintf(line[1], sizeof line[1], "%s", g_present_mode);
    int n = 2;
    const char* extra = opt_.overlay_extra ? opt_.overlay_extra() : nullptr;
    while (extra && *extra && n < 2 + kOverlayExtra) {
      const char* end = std::strchr(extra, '\n');
      const size_t len = std::min<size_t>(end ? static_cast<size_t>(end - extra) : std::strlen(extra), kOverlayChars);
      std::memcpy(line[n++], extra, len);
      extra = end ? end + 1 : "";
    }
    if (!make_overlay(n)) return;
    for (int i = 0; i < ov_w_ * ov_h_; ++i) ov_bits_[i] = 0x00101010;
    GdiFlush();
    SetBkMode(ov_dc_, TRANSPARENT);
    const int pad = ov_font_px_ / 3;
    for (int i = 0; i < n; ++i) {
      SetTextColor(ov_dc_, i == 0 ? RGB(255, 255, 96) : RGB(220, 220, 220));
      TextOutA(ov_dc_, pad, pad + i * ov_line_, line[i], static_cast<int>(std::strlen(line[i])));
    }
    GdiFlush();
    ctx_->UpdateSubresource(ov_tex_.Get(), 0, nullptr, ov_bits_, static_cast<UINT>(ov_w_ * 4), 0);
    ++counters().overlay_updates;
  }
  if (!ov_tex_) return;
  const int m = ov_font_px_ / 2;
  D3D11_VIEWPORT vp = {};
  vp.TopLeftX = static_cast<float>(m);
  vp.TopLeftY = static_cast<float>(m);
  vp.Width = static_cast<float>(ov_w_);
  vp.Height = static_cast<float>(ov_h_);
  vp.MaxDepth = 1;
  ctx_->RSSetViewports(1, &vp);
  ID3D11ShaderResourceView* srv = ov_srv_.Get();
  ctx_->PSSetShaderResources(0, 1, &srv);
  ID3D11SamplerState* smp = point_sampler_.Get();
  ctx_->PSSetSamplers(0, 1, &smp);
  gs_reset();
  ctx_->Draw(3, 0);
}

void set_overlay(bool on) { g_overlay.store(on); }

namespace {
SidePanels g_side;          // set_side_panels (layer lock)
uint32_t g_side_gen = 0;    // bumped per set: the Gpu re-uploads the texture
Gpu::Art g_art[kArtSlots];  // set_art (layer lock)
}  // namespace

void set_side_panels(const SidePanels& p) {
  Guard g;
  g_side = p;
  ++g_side_gen;
}

bool draw_side_panels(bool keep) {
  Guard g;
  return g_newest && !g_side.tex.empty() && g_newest->draw_side_panels(g_side, g_side_gen, keep);
}

void clear_side_panels() {
  Guard g;
  if (g_newest) g_newest->clear_side_panels();
}

bool draw_side_fill() {
  Guard g;
  return g_newest && !g_side.fill.empty() && g_newest->draw_side_fill(g_side, g_side_gen);
}

void set_art(int slot, const uint32_t* px, int w, int h) {
  if (slot < 0 || slot >= kArtSlots) return;
  Guard g;
  Gpu::Art& a = g_art[slot];
  a.px.clear();
  a.w = a.h = 0;
  ++a.generation;
  if (!px || w <= 0 || h <= 0) return;
  a.px.assign(px, px + static_cast<size_t>(w) * h);
  a.w = w, a.h = h;
}

bool draw_art(int slot, const ArtRect& src, const ArtRect& dst) {
  Guard g;
  return g_newest && slot >= 0 && slot < kArtSlots && g_newest->draw_art(slot, g_art[slot], src, dst);
}

void set_filters(bool tex3d_filtered, bool ui_filtered) {
  g_tex3d_filtered.store(tex3d_filtered);
  g_ui_mode.store(ui_filtered ? static_cast<int>(UiFilter::bilinear) : 0);
  params_changed();
}
void get_filters(bool* tex3d_filtered, bool* ui_filtered) {
  if (tex3d_filtered) *tex3d_filtered = g_tex3d_filtered.load();
  if (ui_filtered) *ui_filtered = g_ui_mode.load() != 0;
}
void set_ui_filter(UiFilter f) {
  const int m = static_cast<int>(f);
  g_ui_mode.store(m >= 0 && m < kUiFilterCount ? m : 0);
  params_changed();
}
UiFilter ui_filter() { return static_cast<UiFilter>(g_ui_mode.load()); }
const char* ui_filter_name(UiFilter f) {
  static const char* const names[kUiFilterCount] = {"point", "bilinear", "sharp", "bicubic", "lanczos"};
  const int m = static_cast<int>(f);
  return m >= 0 && m < kUiFilterCount ? names[m] : "?";
}
bool parse_ui_filter(const char* s, UiFilter* out) {
  if (!s || !out) return false;
  if (_stricmp(s, "filtered") == 0) {  // F3.4b name of bilinear (D69, D82)
    *out = UiFilter::bilinear;
    return true;
  }
  for (int m = 0; m < kUiFilterCount; ++m)
    if (_stricmp(s, ui_filter_name(static_cast<UiFilter>(m))) == 0) {
      *out = static_cast<UiFilter>(m);
      return true;
    }
  return false;
}
void set_msaa(int n) { g_msaa_req.store(n < 0 ? 0 : n); }
int msaa() { return g_msaa_active.load(); }
void set_soft_filter(bool filtered) { g_soft_filtered.store(filtered), params_changed(); }
bool soft_filter() { return g_soft_filtered.load(); }
void set_soft_translucent(bool on) { g_soft_translucent.store(on), params_changed(); }
bool soft_translucent() { return g_soft_translucent.load(); }
bool overlay() { return g_overlay.load(); }
const char* present_mode() { return g_present_mode; }

namespace {
bool g_ia_cache = true;
}
bool Gpu::ia_cache_on() { return g_ia_cache; }
void set_ia_cache(bool on) { g_ia_cache = on; }

bool Gpu::push_vertices(const void* data, UINT bytes, UINT stride, UINT* first_vertex) {
  if (bytes > kVbBytes) return false;
  UINT pos = (vb_pos_ + stride - 1) / stride * stride;
  D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
  if (pos + bytes > kVbBytes) {
    pos = 0;
    mode = D3D11_MAP_WRITE_DISCARD;
  }
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(vb_.Get(), 0, mode, 0, &m))) return false;
  std::memcpy(static_cast<uint8_t*>(m.pData) + pos, data, bytes);
  ctx_->Unmap(vb_.Get(), 0);
  vb_pos_ = pos + bytes;
  if (stride != ia_stride_ || !ia_cache_on()) {
    ID3D11Buffer* b = vb_.Get();
    const UINT offset = 0;
    ctx_->IASetVertexBuffers(0, 1, &b, &stride, &offset);
    ia_stride_ = stride;
  }
  *first_vertex = pos / stride;
  return true;
}

bool Gpu::push_indices(const uint16_t* data, UINT count, UINT* first_index) {
  const UINT bytes = count * 2;
  if (bytes > kIbBytes) return false;
  UINT pos = ib_pos_;
  D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
  if (pos + bytes > kIbBytes) {
    pos = 0;
    mode = D3D11_MAP_WRITE_DISCARD;
  }
  D3D11_MAPPED_SUBRESOURCE m;
  if (FAILED(ctx_->Map(ib_.Get(), 0, mode, 0, &m))) return false;
  std::memcpy(static_cast<uint8_t*>(m.pData) + pos, data, bytes);
  ctx_->Unmap(ib_.Get(), 0);
  ib_pos_ = (pos + bytes + 3) & ~3u;
  if (ia_ib_ != 1 || !ia_cache_on()) ctx_->IASetIndexBuffer(ib_.Get(), DXGI_FORMAT_R16_UINT, 0), ia_ib_ = 1;
  *first_index = pos / 2;
  return true;
}

namespace {
uint64_t g_batch_calls = 0;
}
uint64_t Gpu::batch_calls_total() { return g_batch_calls; }

void Gpu::batch_add(const void* owner, const uint8_t* v, UINT count, UINT stride, bool fan, const uint16_t* idx,
                    UINT nidx, bool vis) {
  Batch& b = batch_;
  if (b.draws && (b.owner != owner || b.vis != vis || b.stride != stride || b.verts + count > 0xffffu || b.idx.size() > 60000)) send_batch();
  if (!b.draws) b.owner = owner, b.stride = stride, b.vis = vis, b.verts = 0, b.v.clear(), b.idx.clear();
  const uint16_t base = static_cast<uint16_t>(b.verts);
  b.v.insert(b.v.end(), v, v + static_cast<size_t>(stride) * count);
  const size_t at = b.idx.size();
  const UINT n = idx ? nidx / 3 * 3 : fan ? (count > 2 ? (count - 2) * 3 : 0) : count / 3 * 3;
  b.idx.resize(at + n);
  uint16_t* p = b.idx.data() + at;
  if (idx) {
    for (UINT i = 0; i < n; ++i) p[i] = static_cast<uint16_t>(base + idx[i]);
  } else if (fan) {
    for (UINT i = 1; i + 1 < count; ++i, p += 3)
      p[0] = base, p[1] = static_cast<uint16_t>(base + i), p[2] = static_cast<uint16_t>(base + i + 1);
  } else {
    for (UINT i = 0; i < n; ++i) p[i] = static_cast<uint16_t>(base + i);
  }
  b.verts += count;
  ++b.draws;
}

void Gpu::send_batch() {
  Batch& b = batch_;
  b.draws = 0;  // first: the calls below use ctx_, which would send again
  if (b.idx.empty()) return;
  UINT first = 0, fi = 0;
  if (!push_vertices(b.v.data(), b.stride * b.verts, b.stride, &first) ||
      !push_indices(b.idx.data(), static_cast<UINT>(b.idx.size()), &fi)) {
    CORE_LOG_RATE(10000, "render11: draw batch of %u vertices lost (no buffer)", b.verts);
    return;
  }
  set_topology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ID3D11Query* q = b.vis ? water_vis_begin() : nullptr;
  ctx_->DrawIndexed(static_cast<UINT>(b.idx.size()), fi, static_cast<INT>(first));
  water_vis_end(q);
  ++g_batch_calls;
}

bool Gpu::bind_fan_indices() {
  if (ia_ib_ != 2 || !ia_cache_on()) ctx_->IASetIndexBuffer(fan_ib_.Get(), DXGI_FORMAT_R16_UINT, 0), ia_ib_ = 2;
  return true;
}

}  // namespace ddraw11
