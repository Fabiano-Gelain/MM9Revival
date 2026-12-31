#include "game/cpu_core.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <vector>

#include "core/fast_clock.h"
#include "core/ini.h"
#include "core/log.h"

namespace mm9r::cpu_core {
namespace {

constexpr int kCpus = 64;
constexpr int kMinCores = 6;  // with fewer, the other threads would miss the core the guard takes (D571)
int g_sibling[kCpus];  // the other logical processor of the same core, -1 none
int g_cpus = 0;
std::atomic<float> g_busy[kCpus];
bool g_guard = false, g_on = false;
uint32_t g_frames = 0, g_moves = 0;
double g_sib_sum = 0;

struct CpuTimes {  // SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION (winternl.h): 100 ns units, kernel includes idle
  LARGE_INTEGER idle, kernel, user, reserved[2];
  ULONG reserved2;
};
using QuerySystem = LONG(NTAPI*)(int, void*, ULONG, ULONG*);

DWORD WINAPI sampler(void*) {
  const auto query = reinterpret_cast<QuerySystem>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
  if (!query) return 0;
  CpuTimes now[kCpus] = {}, last[kCpus] = {};
  for (bool first = true;; first = false, Sleep(50)) {
    if (query(8, now, static_cast<ULONG>(sizeof(CpuTimes) * g_cpus), nullptr) < 0) continue;  // SystemProcessorPerformanceInformation
    for (int i = 0; i < g_cpus && !first; ++i) {
      const double all = double(now[i].kernel.QuadPart - last[i].kernel.QuadPart + now[i].user.QuadPart - last[i].user.QuadPart);
      if (all > 0) g_busy[i] = float(100.0 * (1.0 - double(now[i].idle.QuadPart - last[i].idle.QuadPart) / all));
    }
    for (int i = 0; i < g_cpus; ++i) last[i] = now[i];
  }
}

void read_cores() {
  for (int& s : g_sibling) s = -1;
  DWORD n = 0;
  GetLogicalProcessorInformation(nullptr, &n);
  std::vector<SYSTEM_LOGICAL_PROCESSOR_INFORMATION> v(n / sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION));
  if (v.empty() || !GetLogicalProcessorInformation(v.data(), &n)) return;
  for (const auto& i : v) {
    if (i.Relationship != RelationProcessorCore) continue;
    int a = -1;
    for (int b = 0; b < int(8 * sizeof(ULONG_PTR)); ++b)
      if (i.ProcessorMask >> b & 1) {
        if (a >= 0) g_sibling[a] = b, g_sibling[b] = a;
        a = b;
      }
  }
}

// The last core with two halves (not the first one: interrupts often land there) for this thread alone in the process.
void guard() {
  using GetSets = BOOL(WINAPI*)(SYSTEM_CPU_SET_INFORMATION*, ULONG, ULONG*, HANDLE, ULONG);
  using ThreadSets = BOOL(WINAPI*)(HANDLE, const ULONG*, ULONG);
  const HMODULE k = GetModuleHandleW(L"kernel32.dll");
  const auto get = reinterpret_cast<GetSets>(GetProcAddress(k, "GetSystemCpuSetInformation"));
  const auto thread_sets = reinterpret_cast<ThreadSets>(GetProcAddress(k, "SetThreadSelectedCpuSets"));
  const auto process_sets = reinterpret_cast<ThreadSets>(GetProcAddress(k, "SetProcessDefaultCpuSets"));
  ULONG n = 0;
  if (get) get(nullptr, 0, &n, GetCurrentProcess(), 0);
  std::vector<uint8_t> b(n);
  int core = -1, cores = 0;
  for (int i = 0; i < g_cpus; ++i)
    if (g_sibling[i] > i) core = i, ++cores;
  if (cores < kMinCores) {
    CORE_LOG("cpu_core: CoreGuard: %d cores with two halves, %d needed: left to Windows", cores, kMinCores);
    return;
  }
  if (!thread_sets || !process_sets || !n || core <= 0 ||
      !get(reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(b.data()), n, &n, GetCurrentProcess(), 0)) {
    CORE_LOG("cpu_core: CoreGuard not possible here");
    return;
  }
  std::vector<ULONG> mine, rest;
  for (ULONG at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= n;) {
    const auto* i = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(b.data() + at);
    if (!i->Size) break;
    const int cpu = i->CpuSet.LogicalProcessorIndex;
    (cpu == core || cpu == g_sibling[core] ? mine : rest).push_back(i->CpuSet.Id);
    at += i->Size;
  }
  const bool ok = !mine.empty() && !rest.empty() &&
                  process_sets(GetCurrentProcess(), rest.data(), static_cast<ULONG>(rest.size())) &&
                  thread_sets(GetCurrentThread(), mine.data(), static_cast<ULONG>(mine.size()));
  CORE_LOG("cpu_core: CoreGuard: render thread on processors %d and %d, the process on the other %zu: %s", core,
           g_sibling[core], rest.size(), ok ? "ok" : "failed");
}

}  // namespace

void start() {
  SYSTEM_INFO si = {};
  GetSystemInfo(&si);
  g_cpus = si.dwNumberOfProcessors < kCpus ? static_cast<int>(si.dwNumberOfProcessors) : kCpus;
  read_cores();
  g_guard = core::ini::get_int("Debug", "CoreGuard", 1) != 0;
  g_on = true;
  if (HANDLE t = CreateThread(nullptr, 0, &sampler, nullptr, 0, nullptr)) CloseHandle(t);
}

void frame(float* wide_us, float* moved, float* sibling) {
  *wide_us = *moved = *sibling = 0;
  if (!g_on) return;
  if (g_guard) g_guard = false, guard();
  const uint64_t t0 = core::fast_clock::now();
  static volatile uint32_t seed = 1;
  uint32_t a = seed, b = a + 1, c = a + 2, d = a + 3, e = a + 4, f = a + 5;
  for (uint32_t i = 0; i < 1500; ++i) {  // six independent chains: more work ready than one core half can start alone
    a = (a << 5 | a >> 27) + i, b = (b << 7 | b >> 25) ^ i, c = (c << 9 | c >> 23) + i;
    d = (d << 11 | d >> 21) ^ i, e = (e << 13 | e >> 19) + i, f = (f << 3 | f >> 29) ^ i;
  }
  seed = a ^ b ^ c ^ d ^ e ^ f;
  *wide_us = float(core::fast_clock::ms(core::fast_clock::now() - t0) * 1000.0);
  static int last = -1;
  const int cpu = static_cast<int>(GetCurrentProcessorNumber());
  *moved = last >= 0 && cpu != last ? 1.0f : 0.0f;
  last = cpu;
  if (cpu < g_cpus && g_sibling[cpu] >= 0) *sibling = g_busy[g_sibling[cpu]];
  ++g_frames, g_moves += *moved > 0, g_sib_sum += *sibling;
}

void log(const char* why) {
  if (!g_frames) return;
  CORE_LOG("cpu_core: %s: %u frames, the render thread moved in %.1f%%, other half of its core busy %.1f%%", why, g_frames,
           100.0 * g_moves / g_frames, g_sib_sum / g_frames);
}

}  // namespace mm9r::cpu_core
