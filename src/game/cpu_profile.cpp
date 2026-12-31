#include "game/cpu_profile.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <windows.h>

#include "core/frame_stats.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/pe.h"
#include "core/thread_sample.h"
#include "game/render_attach.h"
#include "game/water_mirror.h"

namespace mm9r::cpu_profile {
namespace {

constexpr double kFlowingMs = 50;  // a sample is taken only while frames are flowing (no load, menu stall or hang)
constexpr double kMaxFrameMs = 30;  // ... and kept only if its frame ended within this (load frames left out)
constexpr uint32_t kStackBytes = 16 * 1024;
// Fewer cycles than this since the previous sample (~1 ms earlier): the thread was waiting, not running.
constexpr ULONG64 kWaitCycles = 200000;

HANDLE g_render = nullptr;
volatile double g_last_swap = 0;
volatile LONG g_frame = 0;      // swaps so far
float g_frame_ms[256] = {};     // duration of frame n at [n & 255] (written at its swap)
volatile LONG g_stop = 0;
HANDLE g_thread = nullptr;
uintptr_t g_self_lo = 0, g_self_hi = 0;

// Sampler-thread data; read by finish() after the thread stopped.
struct Data {
  uint64_t frames = 0;  // frames under kMaxFrameMs and their time (ms per frame of a share of the samples)
  double frames_ms = 0;
  uint64_t left_out = 0;  // ProfileMirror: samples outside the mirror pass (in `samples`, not in the maps)
  uint64_t samples = 0, skipped = 0, ours_eip = 0, ours_caller = 0, waiting = 0;
  std::unordered_map<uintptr_t, uint32_t> wait_caller;  // waiting samples: innermost return address in our DLL
  std::unordered_map<uintptr_t, uint32_t> eip;     // eip >> 4
  std::unordered_map<uintptr_t, uint32_t> caller;  // innermost return address in our DLL >> 4 (eip outside it)
  std::unordered_map<uintptr_t, uint32_t> module;  // allocation base of the eip's module
  // Taken while sampling: the game's renderer is unloaded before finish() runs.
  std::unordered_map<uintptr_t, uintptr_t> base;           // eip >> 4 -> module base
  std::unordered_map<uintptr_t, std::string> module_name;  // module base -> file name
  std::unordered_map<uint64_t, uint32_t> pair;     // (eip >> 4) << 32 | our caller >> 4 (running, eip outside ours)
};
Data* g_data = nullptr;
std::wstring g_csv;
bool g_mirror_only = false;  // [Debug] ProfileMirror (F5.5ib3): only samples inside the water mirror pass are named

void after_swap() {
  if (!g_render) {
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                          GetCurrentThreadId());
    if (h) {
      g_last_swap = core::frame_stats::now_ms();
      MemoryBarrier();
      g_render = h;
    }
  }
  const double now = core::frame_stats::now_ms();
  const LONG f = g_frame;
  g_frame_ms[f & 255] = static_cast<float>(now - g_last_swap);
  if (g_data && now - g_last_swap < kMaxFrameMs) ++g_data->frames, g_data->frames_ms += now - g_last_swap;
  g_last_swap = now;
  MemoryBarrier();
  g_frame = f + 1;
}

uintptr_t module_base(uintptr_t a) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof mbi) || mbi.Type != MEM_IMAGE) return 0;
  return reinterpret_cast<uintptr_t>(mbi.AllocationBase);
}

bool ours(uintptr_t a) { return a >= g_self_lo && a < g_self_hi; }

uintptr_t first_ours(const core::thread_sample::Sample& s) {
  for (int i = 0; i < s.count; ++i)
    if (ours(s.returns[i])) return s.returns[i];
  return 0;
}

// A sample waits until its frame has ended; kept only if that frame took < kMaxFrameMs.
struct Raw {
  LONG frame;
  bool waiting, named;
  uintptr_t eip, caller;
};

void commit(Data& d, const Raw& r) {
  ++d.samples;
  if (!r.named) {
    ++d.left_out;
    return;
  }
  if (r.waiting) {
    ++d.waiting;
    ++d.wait_caller[(ours(r.eip) ? r.eip : r.caller) >> 4];
    return;
  }
  ++d.eip[r.eip >> 4];
  const auto known = d.base.find(r.eip >> 4);
  const uintptr_t base = known != d.base.end() ? known->second : (d.base[r.eip >> 4] = module_base(r.eip));
  if (d.module[base]++ == 0 && base) {
    char name[160] = "";
    core::pe::module_name(reinterpret_cast<HMODULE>(base), name, sizeof name);
    d.module_name[base] = name;
  }
  if (ours(r.eip)) {
    ++d.ours_eip;
    return;
  }
  if (r.caller) {
    ++d.ours_caller;
    ++d.caller[r.caller >> 4];
    ++d.pair[(static_cast<uint64_t>(r.eip >> 4) << 32) | (r.caller >> 4)];
  }
}

void flush(Data& d, std::vector<Raw>& pending, LONG done_before) {
  size_t keep = 0;
  for (const Raw& r : pending) {
    if (r.frame >= done_before) {
      pending[keep++] = r;
    } else if (done_before - r.frame < 200 && g_frame_ms[r.frame & 255] < kMaxFrameMs) {
      commit(d, r);
    } else {
      ++d.skipped;
    }
  }
  pending.resize(keep);
}

DWORD WINAPI sampler(void*) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  // A high-resolution waitable timer (Windows 10 1803+) wakes every ~1 ms whatever the system timer period is.
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                        TIMER_ALL_ACCESS);
  Data& d = *g_data;
  ULONG64 last_cycles = 0;
  std::vector<Raw> pending;
  while (!g_stop) {
    if (timer) {
      LARGE_INTEGER due;
      due.QuadPart = -10000;  // 1 ms, relative
      SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
      WaitForSingleObject(timer, 100);
    } else {
      Sleep(1);
    }
    if (!g_render) continue;
    flush(d, pending, g_frame);
    // Running or waiting: the render thread's own cycle count since the last look (a waiting thread gains ~none).
    ULONG64 cycles = 0;
    QueryThreadCycleTime(g_render, &cycles);
    const ULONG64 ran = cycles - last_cycles;
    const bool first = last_cycles == 0;
    last_cycles = cycles;
    if (core::frame_stats::now_ms() - g_last_swap > kFlowingMs) {
      ++d.skipped;
      continue;
    }
    if (first) continue;
    const LONG frame = g_frame;
    const bool named = !g_mirror_only || water_mirror::in_pass();
    core::thread_sample::Sample s;
    if (!core::thread_sample::take(g_render, kStackBytes, &s)) continue;
    pending.push_back(Raw{frame, ran < kWaitCycles, named, s.eip, first_ours(s)});
  }
  if (timer) CloseHandle(timer);
  return 0;
}

std::vector<std::pair<uintptr_t, uint32_t>> top(const std::unordered_map<uintptr_t, uint32_t>& m, size_t n) {
  std::vector<std::pair<uintptr_t, uint32_t>> v(m.begin(), m.end());
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  if (v.size() > n) v.resize(n);
  return v;
}

// Every sampled address, for tools/profile.py: "<module base or 'ours'>,<rva of the 16-byte bucket>,<our caller's rva
// or 0>,<samples>" after a line with the totals. The log keeps only the top lines.
void write_csv(const Data& d) {
  FILE* f = _wfopen(g_csv.c_str(), L"wb");
  if (!f) return;
  std::fprintf(f, "samples,%llu,waiting,%llu,frames,%llu,frame_ms,%.4f\n", static_cast<unsigned long long>(d.samples),
               static_cast<unsigned long long>(d.waiting), static_cast<unsigned long long>(d.frames),
               d.frames ? d.frames_ms / d.frames : 0.0);
  auto line = [&](uintptr_t eip, uintptr_t caller, uint32_t n) {
    if (ours(eip)) {
      std::fprintf(f, "ours,%zx,0,%u\n", static_cast<size_t>(eip - g_self_lo), n);
      return;
    }
    const auto it = d.base.find(eip >> 4);
    const uintptr_t b = it != d.base.end() ? it->second : 0;
    std::fprintf(f, "%zx,%zx,%zx,%u\n", static_cast<size_t>(b), static_cast<size_t>(eip - b),
                 static_cast<size_t>(caller ? caller - g_self_lo : 0), n);
  };
  for (const auto& [b, name] : d.module_name)  // which base is the game's renderer
    std::fprintf(f, "module,%zx,%s\n", static_cast<size_t>(b), name.c_str());
  std::unordered_map<uintptr_t, uint32_t> no_caller = d.eip;  // eip buckets outside us without a caller of ours
  for (const auto& [k, n] : d.pair) {
    line(static_cast<uintptr_t>(k >> 32) << 4, static_cast<uintptr_t>(k & 0xffffffffu) << 4, n);
    no_caller[static_cast<uintptr_t>(k >> 32)] -= n;
  }
  for (const auto& [b, n] : no_caller)
    if (n) line(b << 4, 0, n);
  std::fclose(f);
}

}  // namespace

void install() {
  g_mirror_only = core::ini::get_int("Debug", "ProfileMirror", 0) != 0;
  g_csv = core::ini::path();
  const size_t sl = g_csv.find_last_of(L"\\/");
  g_csv.resize(sl == std::wstring::npos ? 0 : sl + 1);
  g_csv += L"cpu_profile.csv";
  HMODULE self = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&install), &self) && self) {
    g_self_lo = reinterpret_cast<uintptr_t>(self);
    g_self_hi = g_self_lo + core::pe::image_size(self);
  }
  g_data = new Data();
  render_attach::on_swap(nullptr, &after_swap);
  g_thread = CreateThread(nullptr, 0, &sampler, nullptr, 0, nullptr);
  CORE_LOG("cpu_profile: sampling the render thread every ~1 ms while frames flow (last swap < %.0f ms)%s", kFlowingMs,
           g_mirror_only ? ", mirror pass only" : "");
}

void finish() {
  if (!g_thread || !g_data) return;
  g_stop = 1;
  WaitForSingleObject(g_thread, 2000);
  CloseHandle(g_thread);
  g_thread = nullptr;
  const Data& d = *g_data;
  if (!d.samples) {
    CORE_LOG("cpu_profile: no samples");
    return;
  }
  const uint64_t running = d.samples - d.left_out - d.waiting;
  if (g_mirror_only)
    CORE_LOG("cpu_profile: outside the mirror pass, left out: %llu samples", static_cast<unsigned long long>(d.left_out));
  CORE_LOG("cpu_profile: %llu samples (%llu skipped: no frame for > %.0f ms or frame >= %.0f ms): waiting %llu, "
           "running %llu",
           static_cast<unsigned long long>(d.samples), static_cast<unsigned long long>(d.skipped), kFlowingMs, kMaxFrameMs,
           static_cast<unsigned long long>(d.waiting), static_cast<unsigned long long>(running));
  if (!running) return;
  write_csv(d);
  const double k = 100.0 / static_cast<double>(running);  // shares below: of the running samples
  CORE_LOG("cpu_profile: running: eip in our DLL %.1f%%, outside it with our function on the stack %.1f%%",
           d.ours_eip * k, d.ours_caller * k);
  char a[160];
  for (const auto& [base, n] : top(d.module, 16)) {
    a[0] = 0;
    if (base) std::snprintf(a, sizeof a, "%s", d.module_name.at(base).c_str());
    if (!base) std::snprintf(a, sizeof a, "(not an image)");
    CORE_LOG("cpu_profile: module %s (base %08zx) %.2f%%", a, static_cast<size_t>(base), n * k);
  }
  for (const auto& [b, n] : top(d.eip, 60)) {
    core::pe::where(b << 4, a, sizeof a);
    CORE_LOG("cpu_profile: at %s %.2f%%", a, n * k);
  }
  for (const auto& [b, n] : top(d.caller, 40)) {
    core::pe::where(b << 4, a, sizeof a);
    CORE_LOG("cpu_profile: our caller %s %.2f%%", a, n * k);
  }
  {
    std::vector<std::pair<uint64_t, uint32_t>> v(d.pair.begin(), d.pair.end());
    std::sort(v.begin(), v.end(), [](const auto& x, const auto& y) { return x.second > y.second; });
    char b[160];
    for (size_t i = 0; i < v.size() && i < 60; ++i) {
      core::pe::where(static_cast<uintptr_t>(v[i].first >> 32) << 4, a, sizeof a);
      core::pe::where(static_cast<uintptr_t>(v[i].first & 0xffffffffu) << 4, b, sizeof b);
      CORE_LOG("cpu_profile: pair %s under %s %.2f%%", a, b, v[i].second * k);
    }
  }
  const double kw = 100.0 / static_cast<double>(d.samples);
  for (const auto& [b, n] : top(d.wait_caller, 12)) {
    if (b) core::pe::where(b << 4, a, sizeof a);
    else std::snprintf(a, sizeof a, "(none of ours)");
    CORE_LOG("cpu_profile: waiting under %s %.2f%% of all samples", a, n * kw);
  }
}

}  // namespace mm9r::cpu_profile
