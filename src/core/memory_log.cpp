#include "core/memory_log.h"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>

#include "core/log.h"

namespace core::memory_log {
namespace {
std::atomic<uint32_t> g_peak_virtual{0}, g_peak_private{0}, g_min_free{0xffffffff};
HANDLE g_thread = nullptr;
uint32_t g_interval = 0;

DWORD WINAPI run(void*) {
  for (;;) {
    const Sample s = sample();
    CORE_LOG("mem: private=%u MB virtual=%u MB largest_free=%u MB", s.private_mb, s.virtual_used_mb, s.largest_free_mb);
    Sleep(g_interval);
  }
}
}  // namespace

Sample sample() {
  Sample s{};
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  pmc.cb = sizeof(pmc);
  if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
    s.private_mb = uint32_t(pmc.PrivateUsage >> 20);
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  uintptr_t p = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
  const uintptr_t end = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);
  uint64_t used = 0, largest = 0;
  MEMORY_BASIC_INFORMATION mbi;
  while (p < end && VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof(mbi))) {
    if (mbi.State == MEM_FREE) largest = std::max<uint64_t>(largest, mbi.RegionSize);
    else used += mbi.RegionSize;
    p = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
  }
  s.virtual_used_mb = uint32_t(used >> 20);
  s.largest_free_mb = uint32_t(largest >> 20);
  uint32_t cur = g_peak_virtual.load();
  while (s.virtual_used_mb > cur && !g_peak_virtual.compare_exchange_weak(cur, s.virtual_used_mb)) {}
  cur = g_peak_private.load();
  while (s.private_mb > cur && !g_peak_private.compare_exchange_weak(cur, s.private_mb)) {}
  cur = g_min_free.load();
  while (s.largest_free_mb < cur && !g_min_free.compare_exchange_weak(cur, s.largest_free_mb)) {}
  return s;
}

void start(uint32_t interval_ms) {
  if (g_thread) return;
  g_interval = interval_ms;
  g_thread = CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
}

void stop() {
  sample();
  CORE_LOG("mem peak: private=%u MB virtual=%u MB smallest largest_free=%u MB", g_peak_private.load(),
           g_peak_virtual.load(), g_min_free.load());
}

}  // namespace core::memory_log
