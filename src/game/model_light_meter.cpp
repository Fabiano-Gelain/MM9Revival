#include "game/model_light_meter.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "game/render_attach.h"
#include "game/sun_view.h"
#include "game/water_mirror.h"

namespace mm9r::model_light {
namespace {

// d3d.ren model light setup, thiscall (ecx = model draw context); RVA from image base 0x10000000.
constexpr uintptr_t kSetupRva = 0x78ca4;
constexpr uint8_t kSetupBytes[] = {0x55, 0x8b, 0xec, 0x81, 0xec, 0x60, 0x04, 0x00, 0x00};

// Draw context fields (effects.md, decompile 0x10078ca4 / 0x1003d720).
constexpr size_t kModel = 0x0c, kObject = 0x10, kLights = 0x48, kLightSize = 0x2c, kLightCount = 0x308;
constexpr size_t kAdd = 0x624, kScale = 0x630, kSunColor = 0x63c, kSunDir = 0x648, kSunVis = 0x654;
constexpr size_t kGrid = 0x658, kPos = 0x420, kModelShadow = 0xd4;
// Engine object fields.
constexpr size_t kObjFlags = 0x88, kObjColor = 0x94;

using SetupFn = void(__fastcall*)(uint8_t* ctx, void* edx);
SetupFn g_orig = nullptr;
uintptr_t g_addr = 0;

bool g_log_on = false;
uint32_t g_every = 300, g_max = 4000, g_lines = 0, g_calls = 0;
std::unordered_map<uintptr_t, uint32_t> g_last;  // object -> scene of its last line

// caster_class (F5.3a, sun_lighting.md): one line per (model data, object flags) seen. Model data counts as the
// engine's model loader fills them (lithtech 0x442f39..0x43d557): +0x78 nodes (flat array +0x70, sized by the node
// tree count 0x43ce1f), +0x3c pieces (+0x38), +0x64 vertices (0x43d9c3), +0x16c animations (+0x164), +0x1d0 child
// models. Object dwords +0x84/+0x8c/+0x90 raw
// (user flags candidates). Values are measurements, not a decided layout.
bool g_class_on = false;
std::unordered_map<uint64_t, bool> g_class_seen;
constexpr size_t kModelNodes = 0x78, kModelPieces = 0x3c, kModelVerts = 0x64, kModelAnims = 0x16c, kModelChildren = 0x1d0;

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

float f32(const uint8_t* p, size_t off) {
  float v;
  std::memcpy(&v, p + off, 4);
  return v;
}

const char* model_name(const uint8_t* ctx) {
  uint8_t* model = nullptr;
  std::memcpy(&model, ctx + kModel, 4);
  if (!readable(model, 8)) return "?";
  const char* name = nullptr;
  std::memcpy(&name, model + 4, 4);
  return readable(name, 1) ? name : "?";
}

void record_class(const uint8_t* ctx) {
  uint8_t* obj = nullptr;
  uint8_t* model = nullptr;
  std::memcpy(&obj, ctx + kObject, 4);
  std::memcpy(&model, ctx + kModel, 4);
  if (!readable(obj, kObjColor + 4) || !readable(model, kModelChildren + 4)) return;
  uint32_t flags = 0;
  std::memcpy(&flags, obj + kObjFlags, 4);
  const uint64_t key = (uint64_t(reinterpret_cast<uintptr_t>(model)) << 32) | flags;
  if (g_class_seen.size() >= 512 || !g_class_seen.emplace(key, true).second) return;
  uint32_t nodes = 0, pieces = 0, verts = 0, anims = 0, children = 0, o84 = 0, o8c = 0, o90 = 0;
  std::memcpy(&nodes, model + kModelNodes, 4);
  std::memcpy(&pieces, model + kModelPieces, 4);
  std::memcpy(&verts, model + kModelVerts, 4);
  std::memcpy(&anims, model + kModelAnims, 4);
  std::memcpy(&children, model + kModelChildren, 4);
  std::memcpy(&o84, obj + 0x84, 4);
  std::memcpy(&o8c, obj + 0x8c, 4);
  std::memcpy(&o90, obj + 0x90, 4);
  CORE_LOG("caster_class: \"%s\" model %08x obj %08x flags %08x nodes %u pieces %u verts %u anims %u children %u obj84 %08x obj8c %08x "
           "obj90 %08x",
           model_name(ctx), unsigned(reinterpret_cast<uintptr_t>(model)), unsigned(reinterpret_cast<uintptr_t>(obj)),
           flags, nodes, pieces, verts, anims, children, o84, o8c, o90);
}

void record(const uint8_t* ctx) {
  ++g_calls;
  if (g_lines >= g_max || !readable(ctx, kGrid + 12)) return;
  uint8_t* obj = nullptr;
  std::memcpy(&obj, ctx + kObject, 4);
  if (!readable(obj, kObjColor + 4)) return;
  const uint32_t scene = render_attach::scenes();
  const auto key = reinterpret_cast<uintptr_t>(obj);
  auto it = g_last.find(key);
  if (it != g_last.end() && scene - it->second < g_every) return;
  g_last[key] = scene;
  ++g_lines;

  const render_attach::Camera cam = render_attach::last_camera();
  const float px = f32(ctx, kPos), py = f32(ctx, kPos + 4), pz = f32(ctx, kPos + 8);
  const float dx = px - cam.pos[0], dy = py - cam.pos[1], dz = pz - cam.pos[2];
  uint32_t flags = 0;
  std::memcpy(&flags, obj + kObjFlags, 4);
  uint32_t n = 0;
  std::memcpy(&n, ctx + kLightCount, 4);
  // Model data +0xd4: the switch the model shadow entry (0x1002e2f0) requires (effects.md).
  uint8_t* model = nullptr;
  std::memcpy(&model, ctx + kModel, 4);
  uint32_t shadow = 0xffffffffu;
  if (readable(model, kModelShadow + 4)) std::memcpy(&shadow, model + kModelShadow, 4);
  CORE_LOG("model_light: scene %u obj %08x \"%s\" pos %.0f %.0f %.0f cam_dist %.0f flags %08x color %u %u %u a %u "
           "scale %.3f %.3f %.3f add %.0f %.0f %.0f grid %.0f %.0f %.0f sun %.0f %.0f %.0f dir %.2f %.2f %.2f "
           "vis %.2f lights %u model_shadow %x pass %s",
           scene, unsigned(key), model_name(ctx), px, py, pz, std::sqrt(dx * dx + dy * dy + dz * dz), flags,
           obj[kObjColor], obj[kObjColor + 1], obj[kObjColor + 2], obj[kObjColor + 3], f32(ctx, kScale), f32(ctx, kScale + 4),
           f32(ctx, kScale + 8), f32(ctx, kAdd), f32(ctx, kAdd + 4), f32(ctx, kAdd + 8), f32(ctx, kGrid),
           f32(ctx, kGrid + 4), f32(ctx, kGrid + 8), f32(ctx, kSunColor), f32(ctx, kSunColor + 4),
           f32(ctx, kSunColor + 8), f32(ctx, kSunDir), f32(ctx, kSunDir + 4), f32(ctx, kSunDir + 8),
           f32(ctx, kSunVis), n, shadow,
           sun_view::in_pass() ? "sun" : water_mirror::in_pass() ? "mirror" : "game");
  if (n > 16) n = 16;
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t* l = ctx + kLights + i * kLightSize;
    const float lx = f32(l, 0), ly = f32(l, 4), lz = f32(l, 8);
    // Entry: +0 model-space position, +0x0c direction, +0x18 r^2, +0x1c 1/r^2, +0x20 color.
    CORE_LOG("model_light:   light %u pos %.0f %.0f %.0f dist %.0f radius %.0f color %.0f %.0f %.0f", i, lx, ly, lz,
             std::sqrt(lx * lx + ly * ly + lz * lz), std::sqrt(f32(l, 0x18)), f32(l, 0x20), f32(l, 0x24),
             f32(l, 0x28));
  }
}

void __fastcall setup_detour(uint8_t* ctx, void* edx) {
  g_orig(ctx, edx);
  if (g_log_on) record(ctx);
  if (g_class_on && readable(ctx, kGrid + 12)) record_class(ctx);
}

void unhook(const char* why) {
  if (!g_addr) return;
  core::hook::remove(g_addr, "d3d.ren model light setup (model_light)");
  CORE_LOG("model_light: hook removed (%s), %u setups, %u lines", why, g_calls, g_lines);
  g_addr = 0;
  g_orig = nullptr;
}

void on_term() {
  unhook("renderer Term");
  g_last.clear();
  g_class_seen.clear();
}

void on_attach(uint8_t*) {
  // A hook still recorded means d3d.ren went away without Term: its memory may be gone, so it is not touched.
  if (g_addr) {
    CORE_LOG("model_light: renderer attached again without Term; old hook at %08x left as is", unsigned(g_addr));
    g_addr = 0;
  }
  HMODULE mod = GetModuleHandleA("d3d.ren");
  if (!mod) {
    CORE_LOG("model_light: d3d.ren not loaded at attach");
    return;
  }
  const uintptr_t addr = reinterpret_cast<uintptr_t>(mod) + kSetupRva;
  if (core::hook::install(addr, kSetupBytes, reinterpret_cast<void*>(&setup_detour), reinterpret_cast<void**>(&g_orig),
                          "d3d.ren model light setup (model_light)"))
    g_addr = addr;
}

}  // namespace

void install(bool model_light_lines, bool caster_class) {
  g_log_on = model_light_lines;
  g_class_on = caster_class;
  if (!g_log_on && !g_class_on) return;
  g_every = static_cast<uint32_t>(core::ini::get_int("Debug", "ModelLightEvery", 300));
  g_max = static_cast<uint32_t>(core::ini::get_int("Debug", "ModelLightMax", 4000));
  if (!g_every) g_every = 1;
  render_attach::on_attach(&on_attach);
  render_attach::on_term(&on_term);
  render_attach::install();
}

}  // namespace mm9r::model_light
