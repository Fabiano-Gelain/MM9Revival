#include "game/sound_meter.h"

#include <windows.h>

#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "core/frame_stats.h"
#include "core/hook.h"
#include "core/iat.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/mark.h"
#include "core/sound_track.h"
#include "core/stack_scan.h"

namespace mm9r::sound_meter {
namespace {

// lithtech.exe client sound manager (decompile, F5.9, docs/research/audio.md):
// 0x46523f create instance (thiscall mgr = client +0x7c0; PlaySoundInfo*, file ref*, time; ret 0xc); 0 = made,
//   the new instance is the last of the live array mgr +0x324, count mgr +0xb24.
// 0x46493b kill instance (thiscall mgr; instance*; ret 4), from the server's kill message (0x45fc2c).
// 0x4629cd end loop (fastcall instance): loop count 1, from the server's message flag 0x20 (0x45fc2c).
// 0x40e8b4 client sound update (fastcall client; one stack arg, ret 4): our once-a-second scan.
// Instance: +4 type (0 local, 1 ambient, 2 3D), +8 buffer, +0x10 flags (4 = loop), +0x44 2D sample, +0x48 3D
// sample, +0x4c stream. File ref: +0x18 type byte (4 = sound), +0x1c file name.
constexpr uintptr_t kCreate = 0x46523f, kKill = 0x46493b, kEndLoop = 0x4629cd, kUpdate = 0x40e8b4;
constexpr uint8_t kCreateBytes[] = {0x55, 0x8b, 0xec, 0x53, 0x8b, 0x5d, 0x08, 0x56, 0x57};
constexpr uint8_t kKillBytes[] = {0x53, 0x56, 0x8b, 0x74, 0x24, 0x0c, 0x57, 0x8b, 0xf9};
constexpr uint8_t kEndLoopBytes[] = {0x56, 0x8b, 0xf1, 0xf6, 0x46, 0x10, 0x04, 0x75, 0x05};
constexpr uint8_t kUpdateBytes[] = {0x56, 0x8b, 0xf1, 0x83, 0xbe, 0xe4, 0x08, 0x00, 0x00, 0x00};
constexpr size_t kMgrInClient = 0x7c0, kLiveArray = 0x324, kLiveCount = 0xb24;
constexpr uint32_t kMaxLive = 0x200;
constexpr size_t kInstType = 0x04, kInstFlags = 0x10, kInst2D = 0x44, kInst3D = 0x48, kInstStream = 0x4c;
constexpr size_t kRefName = 0x1c;
// PlaySoundInfo (0x134 bytes, memset at 0x45fd43): +0 flags (2 = 3D), +0x128 position (3 floats).
constexpr size_t kInfoPos = 0x128, kInfoSize = 0x134;
constexpr uint32_t kInfo3D = 2;
constexpr uint32_t kLoopFlag = 4;
constexpr int kMilesPlaying = 4;  // SMP_PLAYING (the engine compares the status with 4)

using CreateFn = int(__fastcall*)(void*, void*, uint32_t*, int*, uint32_t);
using KillFn = int(__fastcall*)(void*, void*, int*);
using EndLoopFn = int(__fastcall*)(int*);
using UpdateFn = void(__fastcall*)(void*, void*, uint32_t);
CreateFn g_create = nullptr;
KillFn g_kill = nullptr;
EndLoopFn g_end_loop = nullptr;
UpdateFn g_update = nullptr;

// Miles (mss32.dll), stdcall.
using H1Fn = void(__stdcall*)(void*);
using H2Fn = void(__stdcall*)(void*, int32_t);
using StatusFn = uint32_t(__stdcall*)(void*);
using VoidFn = void(__stdcall*)();
H2Fn g_loop3d = nullptr, g_loop2d = nullptr;
H1Fn g_start3d = nullptr, g_resume3d = nullptr, g_resume2d = nullptr, g_stop3d = nullptr, g_stop2d = nullptr,
     g_end3d = nullptr;
StatusFn g_status3d = nullptr, g_status2d = nullptr;
VoidFn g_lock = nullptr, g_unlock = nullptr;

struct Sample {
  bool is3d = false;
  int32_t loop_count = 1;
  bool playing = false;  // started/resumed and not stopped/ended by a call
  double since_ms = 0.0;
  std::string owner;     // file name of the last live instance seen holding it
  bool orphan_reported = false;
};

std::mutex g_mu;
core::sound_track::Tracker g_track(10000.0, 2000.0, 4);
std::map<void*, Sample> g_samples;
std::map<std::string, bool> g_seen_names;
std::map<std::string, int> g_detail_left;  // starts still to log one by one after a burst
int g_burst_detail = 60;
double g_last_scan = 0.0, g_last_summary = 0.0;
int g_marks_seen = 0;
bool g_installed = false;
uint64_t g_creates = 0, g_kills = 0, g_end_loops = 0, g_updates = 0, g_orphans = 0;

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

std::string file_name(const int* ref) {
  if (!readable(ref, kRefName + 4)) return "?";
  const char* s = rd<const char*>(ref, kRefName);
  std::string out;
  for (size_t i = 0; i < 160 && readable(s + i, 1) && s[i]; ++i) out += s[i];
  return out.empty() ? "?" : out;
}

// "module+offset" for a code address.
std::string where(uintptr_t a) {
  if (!a) return "-";
  HMODULE m = nullptr;
  char buf[MAX_PATH] = {};
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<const char*>(a), &m) ||
      !GetModuleFileNameA(m, buf, sizeof buf))
    return std::to_string(a);
  const char* base = std::strrchr(buf, '\\');
  char out[MAX_PATH + 16];
  std::snprintf(out, sizeof out, "%s+%x", base ? base + 1 : buf,
                static_cast<unsigned>(a - reinterpret_cast<uintptr_t>(m)));
  return out;
}

// First return address into the game's client code (cshell.dll) on this stack: who asked for the sound when it
// was not the server.
uintptr_t cshell_caller(const void* from) {
  HMODULE cs = GetModuleHandleA("cshell.dll");
  if (!cs) return 0;
  const auto lo = reinterpret_cast<uintptr_t>(cs);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(cs);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(lo + dos->e_lfanew);
  uintptr_t out = 0;
  return core::stack_scan::find_returns(from, 2048, lo, lo + nt->OptionalHeader.SizeOfImage, nullptr, &out, 1) ? out
                                                                                                                 : 0;
}

const char* kind(uint32_t type) { return type == 0 ? "local" : type == 1 ? "ambient" : type == 2 ? "3d" : "?"; }

int __fastcall create_detour(void* mgr, void* edx, uint32_t* info, int* ref, uint32_t time) {
  const uint32_t info_flags = readable(info, 4) ? info[0] : 0;
  const std::string name = file_name(ref);
  const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
  const uintptr_t client = cshell_caller(_AddressOfReturnAddress());
  const int r = g_create(mgr, edx, info, ref, time);
  if (r != 0 || !readable(static_cast<uint8_t*>(mgr) + kLiveCount, 4)) return r;
  const uint32_t n = rd<uint32_t>(mgr, kLiveCount);
  if (n == 0 || n > kMaxLive) return r;
  const int* inst = rd<const int*>(mgr, kLiveArray + (n - 1) * 4);
  if (!readable(inst, kInstStream + 4)) return r;
  const uint32_t flags = rd<uint32_t>(inst, kInstFlags), type = rd<uint32_t>(inst, kInstType);
  const bool loop = (flags & kLoopFlag) != 0;
  const double now = core::frame_stats::now_ms();
  std::lock_guard<std::mutex> lk(g_mu);
  ++g_creates;
  const int burst = g_track.start(reinterpret_cast<uintptr_t>(inst), name, loop, now, client ? client : caller);
  const bool first = !g_seen_names.count(name);
  g_seen_names[name] = true;
  if (loop || first)
    CORE_LOG("sound: %s %s %s (%s) flags %x info %x inst %p caller %s client %s live %u", loop ? "LOOP start" : "first",
             name.c_str(), kind(type), loop ? "loop" : "once", flags, info_flags, inst, where(caller).c_str(),
             where(client).c_str(), n);
  if (burst) {
    CORE_LOG("sound: BURST %s started %d times within 2 s (caller %s client %s); next %d starts follow", name.c_str(),
             burst, where(caller).c_str(), where(client).c_str(), g_burst_detail);
    if (!g_detail_left.count(name)) g_detail_left[name] = g_burst_detail;  // once per file per session
  }
  auto d = g_detail_left.find(name);
  if (d != g_detail_left.end() && d->second > 0) {
    --d->second;
    float pos[3] = {};
    const bool has_pos = (info_flags & kInfo3D) && readable(info, kInfoSize);
    if (has_pos) std::memcpy(pos, reinterpret_cast<const uint8_t*>(info) + kInfoPos, sizeof pos);
    CORE_LOG("sound: start %s frame %u t %.3f pos %s%.0f %.0f %.0f inst %p", name.c_str(), core::frame_stats::frames(),
             now / 1000.0, has_pos ? "" : "(none) ", pos[0], pos[1], pos[2], inst);
  }
  return r;
}

int __fastcall kill_detour(void* mgr, void* edx, int* inst) {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    ++g_kills;
    core::sound_track::Gone g;
    if (g_track.stop(reinterpret_cast<uintptr_t>(inst), core::frame_stats::now_ms(), true, &g) && g.live.loop)
      CORE_LOG("sound: loop killed %s after %.1f s (inst %p)", g.live.name.c_str(), g.age_ms / 1000.0, inst);
  }
  return g_kill(mgr, edx, inst);
}

int __fastcall end_loop_detour(int* inst) {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    ++g_end_loops;
    core::sound_track::Gone g;
    if (g_track.stop(reinterpret_cast<uintptr_t>(inst), core::frame_stats::now_ms(), false, &g))
      CORE_LOG("sound: loop end asked %s after %.1f s (inst %p, loop %d)", g.live.name.c_str(), g.age_ms / 1000.0, inst,
               g.live.loop ? 1 : 0);
    else
      CORE_LOG("sound: loop end asked for an untracked instance %p", inst);
  }
  return g_end_loop(inst);
}

uint32_t miles_status(void* h, bool is3d) {
  StatusFn f = is3d ? g_status3d : g_status2d;
  if (!f) return 0;
  if (g_lock) g_lock();
  const uint32_t s = f(h);
  if (g_unlock) g_unlock();
  return s;
}

// Once a second on the game thread: the manager's live list against what we tracked.
void scan(void* client, double now) {
  void* mgr = static_cast<uint8_t*>(client) + kMgrInClient;
  if (!readable(static_cast<uint8_t*>(mgr) + kLiveCount, 4)) return;
  const uint32_t n = rd<uint32_t>(mgr, kLiveCount);
  if (n > kMaxLive || !readable(static_cast<uint8_t*>(mgr) + kLiveArray, n * 4)) return;
  std::vector<uintptr_t> alive;
  std::map<void*, std::string> owned;
  std::vector<const int*> insts;
  std::lock_guard<std::mutex> lk(g_mu);
  for (uint32_t i = 0; i < n; ++i) {
    const int* inst = rd<const int*>(mgr, kLiveArray + i * 4);
    if (!readable(inst, kInstStream + 4)) continue;
    alive.push_back(reinterpret_cast<uintptr_t>(inst));
    insts.push_back(inst);
    const auto it = g_track.live().find(reinterpret_cast<uintptr_t>(inst));
    const std::string name = it != g_track.live().end() ? it->second.name : "(before meter)";
    for (size_t off : {kInst2D, kInst3D})
      if (void* h = rd<void*>(inst, off)) owned[h] = name;
  }
  std::vector<core::sound_track::Gone> gone, longs;
  g_track.scan(alive, now, &gone, &longs);
  for (const auto& g : gone)
    if (g.live.loop)
      CORE_LOG("sound: loop gone %s after %.1f s (inst %p)", g.live.name.c_str(), g.age_ms / 1000.0,
               reinterpret_cast<void*>(g.live.id));
  for (const auto& g : longs)
    CORE_LOG("sound: LONG LOOP %s alive %.1f s (inst %p, started by %s)", g.live.name.c_str(), g.age_ms / 1000.0,
             reinterpret_cast<void*>(g.live.id), where(g.live.caller).c_str());
  for (auto& [h, s] : g_samples) {
    const auto o = owned.find(h);
    if (o != owned.end()) {
      s.owner = o->second;
      continue;
    }
    if (!s.playing || s.loop_count != 0 || s.orphan_reported) continue;
    const uint32_t st = miles_status(h, s.is3d);
    if (st != kMilesPlaying) continue;
    s.orphan_reported = true;
    ++g_orphans;
    CORE_LOG("sound: ORPHAN %s sample %p plays a loop with no live instance (last owner %s, playing %.1f s)",
             s.is3d ? "3d" : "2d", h, s.owner.empty() ? "?" : s.owner.c_str(), (now - s.since_ms) / 1000.0);
  }
  const int marks = core::mark::count();
  if (marks != g_marks_seen) {
    g_marks_seen = marks;
    CORE_LOG("sound: mark %d: %u live instances", marks, n);
    for (const int* inst : insts) {
      const auto it = g_track.live().find(reinterpret_cast<uintptr_t>(inst));
      void* h3 = rd<void*>(inst, kInst3D);
      void* h2 = rd<void*>(inst, kInst2D);
      CORE_LOG("sound:   %s %s flags %x age %.1f s sample %p status %u (inst %p)",
               it != g_track.live().end() ? it->second.name.c_str() : "(before meter)",
               kind(rd<uint32_t>(inst, kInstType)), rd<uint32_t>(inst, kInstFlags),
               it != g_track.live().end() ? (now - it->second.start_ms) / 1000.0 : -1.0, h3 ? h3 : h2,
               h3 ? miles_status(h3, true) : h2 ? miles_status(h2, false) : 0, inst);
    }
    for (const auto& [h, s] : g_samples)
      if (s.playing && s.loop_count == 0 && !owned.count(h))
        CORE_LOG("sound:   unowned looping sample %p %s status %u last owner %s", h, s.is3d ? "3d" : "2d",
                 miles_status(h, s.is3d), s.owner.empty() ? "?" : s.owner.c_str());
  }
  if (now - g_last_summary >= 60000.0) {
    g_last_summary = now;
    size_t loops = 0;
    for (const auto& [id, l] : g_track.live()) loops += l.loop ? 1 : 0;
    CORE_LOG("sound: live %u (loops %zu), created %llu, killed %llu, loop ends %llu, orphans %llu", n, loops,
             static_cast<unsigned long long>(g_creates), static_cast<unsigned long long>(g_kills),
             static_cast<unsigned long long>(g_end_loops), static_cast<unsigned long long>(g_orphans));
  }
}

void __fastcall update_detour(void* client, void* edx, uint32_t arg) {
  g_update(client, edx, arg);
  ++g_updates;
  const double now = core::frame_stats::now_ms();
  if (client && now - g_last_scan >= 1000.0) {
    g_last_scan = now;
    scan(client, now);
  }
}

// Miles detours: per sample handle, loop count and whether a call left it playing.
void note(void* h, bool is3d, int play) {  // play: 1 start/resume, 0 stop/end, -1 no change
  std::lock_guard<std::mutex> lk(g_mu);
  Sample& s = g_samples[h];
  s.is3d = is3d;
  if (play == 1) {
    s.playing = true;
    s.since_ms = core::frame_stats::now_ms();
    s.orphan_reported = false;
  } else if (play == 0) {
    s.playing = false;
  }
}
void note_loop(void* h, bool is3d, int32_t n) {
  std::lock_guard<std::mutex> lk(g_mu);
  Sample& s = g_samples[h];
  s.is3d = is3d;
  s.loop_count = n;
}
void __stdcall loop3d(void* h, int32_t n) { note_loop(h, true, n); g_loop3d(h, n); }
void __stdcall loop2d(void* h, int32_t n) { note_loop(h, false, n); g_loop2d(h, n); }
void __stdcall start3d(void* h) { note(h, true, 1); g_start3d(h); }
void __stdcall resume3d(void* h) { note(h, true, 1); g_resume3d(h); }
void __stdcall resume2d(void* h) { note(h, false, 1); g_resume2d(h); }
void __stdcall stop3d(void* h) { note(h, true, 0); g_stop3d(h); }
void __stdcall stop2d(void* h) { note(h, false, 0); g_stop2d(h); }
void __stdcall end3d(void* h) { note(h, true, 0); g_end3d(h); }

template <class F>
void iat(HMODULE m, const char* func, F detour, F* orig) {
  *orig = reinterpret_cast<F>(core::patch_iat(m, "mss32.dll", func, reinterpret_cast<void*>(detour)));
}

}  // namespace

void install() {
  const int long_ms = core::ini::get_int("Debug", "SoundLongLoopMs", 10000);
  const int burst = core::ini::get_int("Debug", "SoundBurst", 4);
  g_track = core::sound_track::Tracker(long_ms, 2000.0, burst);
  g_burst_detail = core::ini::get_int("Debug", "SoundBurstDetail", 60);
  bool ok = core::hook::install(kCreate, kCreateBytes, reinterpret_cast<void*>(&create_detour),
                                reinterpret_cast<void**>(&g_create), "sound_create (sound)");
  ok = core::hook::install(kKill, kKillBytes, reinterpret_cast<void*>(&kill_detour), reinterpret_cast<void**>(&g_kill),
                           "sound_kill (sound)") && ok;
  ok = core::hook::install(kEndLoop, kEndLoopBytes, reinterpret_cast<void*>(&end_loop_detour),
                           reinterpret_cast<void**>(&g_end_loop), "sound_end_loop (sound)") && ok;
  ok = core::hook::install(kUpdate, kUpdateBytes, reinterpret_cast<void*>(&update_detour),
                           reinterpret_cast<void**>(&g_update), "sound_update (sound)") && ok;
  HMODULE exe = GetModuleHandleW(nullptr);
  iat(exe, "_AIL_set_3D_sample_loop_count@8", &loop3d, &g_loop3d);
  iat(exe, "_AIL_set_sample_loop_count@8", &loop2d, &g_loop2d);
  iat(exe, "_AIL_start_3D_sample@4", &start3d, &g_start3d);
  iat(exe, "_AIL_resume_3D_sample@4", &resume3d, &g_resume3d);
  iat(exe, "_AIL_resume_sample@4", &resume2d, &g_resume2d);
  iat(exe, "_AIL_stop_3D_sample@4", &stop3d, &g_stop3d);
  iat(exe, "_AIL_stop_sample@4", &stop2d, &g_stop2d);
  iat(exe, "_AIL_end_3D_sample@4", &end3d, &g_end3d);
  if (HMODULE mss = GetModuleHandleA("mss32.dll")) {
    g_status3d = reinterpret_cast<StatusFn>(GetProcAddress(mss, "_AIL_3D_sample_status@4"));
    g_status2d = reinterpret_cast<StatusFn>(GetProcAddress(mss, "_AIL_sample_status@4"));
    g_lock = reinterpret_cast<VoidFn>(GetProcAddress(mss, "_AIL_lock@0"));
    g_unlock = reinterpret_cast<VoidFn>(GetProcAddress(mss, "_AIL_unlock@0"));
  }
  g_installed = ok;
  CORE_LOG("sound: meter %s; miles hooks loop3d %d loop2d %d start3d %d stop3d %d end3d %d; status3d %d status2d %d",
           ok ? "on" : "PARTIAL", g_loop3d != nullptr, g_loop2d != nullptr, g_start3d != nullptr, g_stop3d != nullptr,
           g_end3d != nullptr, g_status3d != nullptr, g_status2d != nullptr);
}

void finish() {
  if (!g_create) return;
  std::lock_guard<std::mutex> lk(g_mu);
  CORE_LOG("sound totals: created %llu, killed %llu, loop ends %llu, orphans %llu, updates %llu, files %zu",
           static_cast<unsigned long long>(g_creates), static_cast<unsigned long long>(g_kills),
           static_cast<unsigned long long>(g_end_loops), static_cast<unsigned long long>(g_orphans),
           static_cast<unsigned long long>(g_updates), g_track.totals().size());
  for (const auto& [name, t] : g_track.totals())
    if (t.loops || t.bursts || t.long_loops)
      CORE_LOG("sound totals: %s starts %d loops %d stops %d long %d bursts %d", name.c_str(), t.starts, t.loops,
               t.stops, t.long_loops, t.bursts);
}

}  // namespace mm9r::sound_meter
