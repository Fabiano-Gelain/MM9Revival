#include "game/load_anim.h"

#include <windows.h>

#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "game/render_attach.h"

namespace mm9r::load_anim {
namespace {

// lithtech.exe (decompile + disassembly, G4a):
// 0x456b74 ServerModelLT::SetCurAnim (thiscall; tracker, anim; ret 8) -> 0x401153, marks the object 0x4020.
// 0x456a72 ServerModelLT::SetCurAnimTime (thiscall; tracker, time; ret 8) -> tracker +0x2c = time, 0x401200
//   (places the keyframe, no key callbacks), marks the object 0x20 (the client gets the time).
// 0x401153 tracker set animation (cdecl; tracker, anim, flag): time 0.
// 0x42d7f3 the engine's object restore calls 0x401153(obj +0x1b0, saved anim, 0), then 0x401110(.., saved time, 0).
// Tracker: +8 object, +0x1c model data, +0x28 animation (word), +0x2c time. Object: +0xb8 id (word), +0xbc type,
// +0x16c position, +0x1b0 main tracker.
constexpr uintptr_t kSetAnim = 0x456b74, kSetTime = 0x456a72, kTrackerAnim = 0x401153;
constexpr uintptr_t kRestoreRet = 0x42d7f8;  // return address of the restore's 0x401153 call
constexpr uint8_t kSetAnimBytes[] = {0x55, 0x8b, 0xec, 0x53, 0x56, 0x8b, 0x75, 0x08, 0x57, 0x85, 0xf6, 0x8b, 0xf9,
                                     0x74, 0x39};
constexpr uint8_t kSetTimeBytes[] = {0x55, 0x8b, 0xec, 0x53, 0x56, 0x8b, 0x75, 0x08, 0x57, 0x85, 0xf6, 0x8b, 0xf9,
                                     0x74, 0x33};
constexpr uint8_t kTrackerAnimBytes[] = {0x8b, 0x44, 0x24, 0x08, 0x56, 0x8b, 0x74, 0x24, 0x08};
// The restore call site: push 0; push [ebp-0x1c]; lea edi,[esi+0x1b0] ...; push edi; call 0x401153.
constexpr uintptr_t kRestoreSite = 0x42d7e7;
constexpr uint8_t kRestoreSiteBytes[] = {0x6a, 0x00, 0x8d, 0xbe, 0xb0, 0x01, 0x00, 0x00, 0xff, 0x75, 0xe4,
                                         0x57, 0xe8, 0x5b, 0x39, 0xfd, 0xff};
// object.lto 0x1001f330 (RVA 0x1f330) game play-animation (thiscall animator; anim, loop byte; ret 8): animator
// +0x28 the character (game BaseClass, +8 its engine object), +0x30 the game's own tracker (not saved by the engine).
// Character vtable +0x25c = IsDead (object.lto 0x10004630 answers the script query "IsDead" with it).
constexpr uintptr_t kPlayAnimRva = 0x1f330;
constexpr uint8_t kPlayAnimBytes[] = {0x51, 0x53, 0x55, 0x56, 0x57, 0x8b, 0xf9, 0x83, 0x7f, 0x6c, 0xff};
constexpr size_t kAnimatorChar = 0x28, kAnimatorTracker = 0x30, kCharIsDead = 0x25c;
// Model data: +0x168 animation table (entry 0x20 bytes, +0 the animation), +0x16c count; animation +0xc keyframes
// (0x14 bytes, +0 time ms), +0x10 keyframe count (lithtech 0x401153, 0x401200).
constexpr size_t kTrModel = 0x1c, kMdAnims = 0x168, kMdAnimCount = 0x16c, kAnimKeys = 0x0c, kAnimKeyCount = 0x10;
constexpr size_t kKeySize = 0x14;
constexpr size_t kTrObj = 0x08, kTrAnim = 0x28, kTrTime = 0x2c;
constexpr size_t kObjId = 0xb8, kObjType = 0xbc, kObjPos = 0x16c, kObjMainTracker = 0x1b0;
constexpr uint32_t kWindowScenes = 60;

using SetFn = int(__fastcall*)(void*, void*, uint8_t*, uint32_t);
using TrackerAnimFn = int(__cdecl*)(uint8_t*, uint32_t, uint32_t);
using PlayAnimFn = uint8_t(__fastcall*)(uint8_t*, void*, uint32_t, uint32_t);
using IsDeadFn = uint8_t(__fastcall*)(void*, void*);
SetFn g_set_anim = nullptr, g_set_time = nullptr;
TrackerAnimFn g_tracker_anim = nullptr;
PlayAnimFn g_play_anim = nullptr;
std::atomic<bool> g_play_hooked{false};
std::atomic<void*> g_model_iface{nullptr};  // ServerModelLT (the `this` of SetCurAnim / SetCurAnimTime)

bool g_meter = false, g_fix = false;
std::atomic<int> g_left{0};
int g_max = 3000;

std::mutex g_mu;
std::unordered_map<const uint8_t*, uint32_t> g_restored;  // object -> animation given by the load's restore
uint32_t g_clear_scene = 0;                                // scene after which g_restored is dropped (0 = none)
uint64_t g_fixed = 0, g_restored_total = 0;

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

template <class T>
T rd(const void* base, size_t off) {
  T v{};
  std::memcpy(&v, static_cast<const uint8_t*>(base) + off, sizeof v);
  return v;
}

std::string where(uintptr_t a) {
  HMODULE m = nullptr;
  char buf[MAX_PATH] = {};
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<const char*>(a), &m) ||
      !GetModuleFileNameA(m, buf, sizeof buf))
    return std::to_string(a);
  const char* name = std::strrchr(buf, '\\');
  char out[MAX_PATH + 16];
  std::snprintf(out, sizeof out, "%s+%x", name ? name + 1 : buf, unsigned(a - reinterpret_cast<uintptr_t>(m)));
  return out;
}

const uint8_t* tracker_object(const uint8_t* tr) {
  if (!readable(tr, kTrTime + 4)) return nullptr;
  const uint8_t* obj = rd<const uint8_t*>(tr, kTrObj);
  return readable(obj, kObjMainTracker + kTrTime + 4) ? obj : nullptr;
}

void log_call(const char* what, const uint8_t* tr, uint32_t value, uintptr_t ret) {
  if (!g_meter || g_left.fetch_sub(1) <= 0) return;
  const bool tr_ok = readable(tr, kTrTime + 4);
  const uint8_t* obj = tracker_object(tr);
  const uint8_t* main = obj ? obj + kObjMainTracker : nullptr;
  CORE_LOG("anim_set: scene %u %s tracker %p%s obj %p id %u type %u pos %.0f %.0f %.0f; was anim %u time %u -> %u; "
           "main anim %u time %u; caller %s",
           render_attach::scenes(), what, static_cast<const void*>(tr), tr == main ? " (main)" : "",
           static_cast<const void*>(obj), obj ? unsigned(rd<uint16_t>(obj, kObjId)) : 0u,
           obj ? unsigned(rd<uint8_t>(obj, kObjType)) : 0u, obj ? rd<float>(obj, kObjPos) : 0.0f,
           obj ? rd<float>(obj, kObjPos + 4) : 0.0f, obj ? rd<float>(obj, kObjPos + 8) : 0.0f,
           tr_ok ? unsigned(rd<uint16_t>(tr, kTrAnim)) : 0u, tr_ok ? rd<uint32_t>(tr, kTrTime) : 0u, value,
           main ? unsigned(rd<uint16_t>(main, kTrAnim)) : 0u, main ? rd<uint32_t>(main, kTrTime) : 0u,
           where(ret).c_str());
}

int __fastcall set_anim_detour(void* self, void* edx, uint8_t* tr, uint32_t anim) {
  log_call("server SetCurAnim", tr, anim, reinterpret_cast<uintptr_t>(_ReturnAddress()));
  g_model_iface.store(self);
  return g_set_anim(self, edx, tr, anim);
}

// The game's IsDead of a character; -1 when it cannot be asked.
int is_dead(void* character) {
  if (!readable(character, 4)) return -1;
  const uint8_t* vt = rd<const uint8_t*>(character, 0);
  if (!readable(vt + kCharIsDead, 4)) return -1;
  const auto fn = rd<IsDeadFn>(vt, kCharIsDead);
  __try {
    return fn(character, nullptr) ? 1 : 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}

// Time of the animation's last keyframe (its end); 0 when unknown.
uint32_t anim_end(const uint8_t* tr, uint32_t anim) {
  const uint8_t* md = rd<const uint8_t*>(tr, kTrModel);
  if (!readable(md, kMdAnimCount + 4) || anim >= rd<uint32_t>(md, kMdAnimCount)) return 0;
  const uint8_t* table = rd<const uint8_t*>(md, kMdAnims);
  if (!readable(table + anim * 0x20, 4)) return 0;
  const uint8_t* a = rd<const uint8_t*>(table, anim * 0x20);
  if (!readable(a, kAnimKeyCount + 4)) return 0;
  const uint32_t n = rd<uint32_t>(a, kAnimKeyCount);
  const uint8_t* keys = rd<const uint8_t*>(a, kAnimKeys);
  if (n == 0 || !readable(keys + (n - 1) * kKeySize, 4)) return 0;
  return rd<uint32_t>(keys, (n - 1) * kKeySize);
}

uint8_t __fastcall play_anim_detour(uint8_t* animator, void* edx, uint32_t anim, uint32_t loop) {
  const uint8_t r = g_play_anim(animator, edx, anim, loop);
  if (!g_fix || !readable(animator, kAnimatorTracker + kTrTime + 4)) return r;
  uint8_t* tr = animator + kAnimatorTracker;
  uint8_t* obj = const_cast<uint8_t*>(tracker_object(tr));
  if (!obj) return r;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_restored.find(obj);
    if (it == g_restored.end()) return r;
    g_restored.erase(it);  // only the first request after the load
  }
  const int dead = is_dead(rd<void*>(animator, kAnimatorChar));
  const uint16_t id = rd<uint16_t>(obj, kObjId);
  if (g_meter)
    CORE_LOG("anim_set: first play after the load: id %u anim %u loop %u dead %d", unsigned(id), anim & 0xffff,
             loop & 0xff, dead);
  if (dead != 1 || (loop & 0xff) || rd<uint16_t>(tr, kTrAnim) != (anim & 0xffff)) return r;
  const uint32_t end = anim_end(tr, anim & 0xffff);
  void* iface = g_model_iface.load();
  if (!end || !iface) return r;
  // A dead character: its death has long been played; put both trackers at the end (no keys, client told).
  g_set_time(iface, nullptr, tr, end);
  uint8_t* main = obj + kObjMainTracker;
  if (rd<uint16_t>(main, kTrAnim) == (anim & 0xffff)) g_set_time(iface, nullptr, main, end);
  ++g_fixed;
  CORE_LOG("load_anim: id %u dead, anim %u set to its end %u ms (the game restarted it at 0)", unsigned(id),
           anim & 0xffff, end);
  return r;
}

void hook_play_anim() {
  if (g_play_hooked.exchange(true)) return;
  HMODULE lto = GetModuleHandleA("object.lto");
  if (!lto) {
    CORE_LOG("load_anim: object.lto not loaded at the first restore, fix off");
    g_fix = false;
    return;
  }
  if (!core::hook::install(reinterpret_cast<uintptr_t>(lto) + kPlayAnimRva, kPlayAnimBytes,
                           reinterpret_cast<void*>(&play_anim_detour), reinterpret_cast<void**>(&g_play_anim),
                           "object.lto play animation (load_anim)"))
    g_fix = false;
}

int __fastcall set_time_detour(void* self, void* edx, uint8_t* tr, uint32_t time) {
  log_call("server SetCurAnimTime", tr, time, reinterpret_cast<uintptr_t>(_ReturnAddress()));
  return g_set_time(self, edx, tr, time);
}

int __cdecl tracker_anim_detour(uint8_t* tr, uint32_t anim, uint32_t flag) {
  const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
  log_call("tracker anim", tr, anim, ret);
  const int r = g_tracker_anim(tr, anim, flag);
  if (g_fix && ret == kRestoreRet) {
    hook_play_anim();
    if (const uint8_t* obj = tracker_object(tr)) {
      std::lock_guard<std::mutex> lk(g_mu);
      g_restored[obj] = anim & 0xffff;
      ++g_restored_total;
    }
  }
  return r;
}

void on_context(uint8_t*, uint8_t*) {
  g_left.store(g_max);
  if (g_meter) CORE_LOG("anim_set: world load, next %d calls logged", g_max);
  std::lock_guard<std::mutex> lk(g_mu);
  g_clear_scene = render_attach::scenes() + kWindowScenes;
}

void on_scene(uint8_t*) {
  std::lock_guard<std::mutex> lk(g_mu);
  if (!g_clear_scene || render_attach::scenes() < g_clear_scene) return;
  g_clear_scene = 0;
  CORE_LOG("load_anim: world load done: restored %llu, dead set to their end %llu, %zu not asked again",
           static_cast<unsigned long long>(g_restored_total), static_cast<unsigned long long>(g_fixed),
           g_restored.size());
  g_restored.clear();
  g_restored_total = 0;
  g_fixed = 0;
}

}  // namespace

void install(bool meter) {
  g_meter = meter;
  g_fix = core::ini::get_bool("Fixes", "LoadAnimTime", true);
  g_max = core::ini::get_int("Debug", "AnimSetMax", 3000);
  g_left.store(g_max);  // the first world load's server side runs before the renderer context exists
  CORE_LOG("load_anim: %s ([Fixes] LoadAnimTime); anim_set meter %s", g_fix ? "on" : "OFF: stock (dead monsters "
           "stand up and die again after a load)", meter ? "on" : "off");
  if (!g_fix && !meter) return;
  const uint8_t* site = reinterpret_cast<const uint8_t*>(kRestoreSite);
  if (g_fix && (!readable(site, sizeof kRestoreSiteBytes) ||
                std::memcmp(site, kRestoreSiteBytes, sizeof kRestoreSiteBytes) != 0)) {
    CORE_LOG("load_anim: restore call site at %08x differs, fix off", unsigned(kRestoreSite));
    g_fix = false;
    if (!meter) return;
  }
  bool ok = core::hook::install(kSetAnim, kSetAnimBytes, reinterpret_cast<void*>(&set_anim_detour),
                                reinterpret_cast<void**>(&g_set_anim), "server_set_anim (load_anim)");
  ok = core::hook::install(kSetTime, kSetTimeBytes, reinterpret_cast<void*>(&set_time_detour),
                           reinterpret_cast<void**>(&g_set_time), "server_set_anim_time (load_anim)") && ok;
  ok = core::hook::install(kTrackerAnim, kTrackerAnimBytes, reinterpret_cast<void*>(&tracker_anim_detour),
                           reinterpret_cast<void**>(&g_tracker_anim), "tracker_anim (load_anim)") && ok;
  if (!ok) {
    CORE_LOG("load_anim: hooks incomplete, fix off");
    g_fix = false;
  }
  render_attach::on_context(&on_context);
  render_attach::on_scene(&on_scene);
  render_attach::install();
}

}  // namespace mm9r::load_anim
