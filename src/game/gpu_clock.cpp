#include "game/gpu_clock.h"

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "core/log.h"

namespace mm9r::gpu_clock {
namespace {

// Function ids and structures: NVIDIA's public nvapi_interface.h and nvapi.h (github.com/NVIDIA/nvapi).
constexpr uint32_t kInitialize = 0x0150e828, kEnumPhysicalGpus = 0xe5ac921f, kGetAllClocks = 0xdcb616c3,
                   kGetPstate = 0x927da4f6, kGetDynamicPstates = 0x60ded2ed;
struct Clocks {
  uint32_t version, type;  // type 0 = current
  struct {
    uint32_t present, khz;
  } domain[32];  // 0 graphics, 4 memory
};
struct Load {
  uint32_t version, flags;
  struct {
    uint32_t present, percent;
  } domain[8];  // 0 graphics
};
using Query = void*(__cdecl*)(uint32_t);
using Init = int(__cdecl*)();
using Enum = int(__cdecl*)(void**, uint32_t*);
using GetClocks = int(__cdecl*)(void*, Clocks*);
using GetPstate = int(__cdecl*)(void*, int*);
using GetLoad = int(__cdecl*)(void*, Load*);

std::atomic<float> g_now[4];
std::atomic<uint32_t> g_samples{0}, g_mhz_min{0}, g_mhz_max{0}, g_slow_states{0};
std::atomic<bool> g_started{false};

DWORD WINAPI sampler(void*) {
  HMODULE m = LoadLibraryExW(L"nvapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  const Query q = m ? reinterpret_cast<Query>(GetProcAddress(m, "nvapi_QueryInterface")) : nullptr;
  const Init init = q ? reinterpret_cast<Init>(q(kInitialize)) : nullptr;
  const Enum gpus = q ? reinterpret_cast<Enum>(q(kEnumPhysicalGpus)) : nullptr;
  const GetClocks clocks = q ? reinterpret_cast<GetClocks>(q(kGetAllClocks)) : nullptr;
  const GetPstate pstate = q ? reinterpret_cast<GetPstate>(q(kGetPstate)) : nullptr;
  const GetLoad load = q ? reinterpret_cast<GetLoad>(q(kGetDynamicPstates)) : nullptr;
  void* gpu[64] = {};
  uint32_t n = 0;
  if (!init || !gpus || !clocks || init() != 0 || gpus(gpu, &n) != 0 || !n) {
    CORE_LOG("gpu_clock: no NVIDIA driver interface (meter off)");
    return 0;
  }
  CORE_LOG("gpu_clock: %u GPU(s), sampling the first every 250 ms", n);
  for (;; Sleep(250)) {
    Clocks c = {};
    c.version = uint32_t(sizeof c) | (2u << 16);
    if (clocks(gpu[0], &c) == 0) {
      const uint32_t mhz = c.domain[0].khz / 1000;
      g_now[0] = float(mhz);
      g_now[1] = float(c.domain[4].khz / 1000);
      if (!g_samples || mhz < g_mhz_min) g_mhz_min = mhz;
      if (mhz > g_mhz_max) g_mhz_max = mhz;
      ++g_samples;
    }
    int p = 0;
    if (pstate && pstate(gpu[0], &p) == 0) {
      g_now[2] = float(p);
      if (p > 0) ++g_slow_states;
    }
    Load l = {};
    l.version = uint32_t(sizeof l) | (1u << 16);
    if (load && load(gpu[0], &l) == 0 && (l.domain[0].present & 1)) g_now[3] = float(l.domain[0].percent);
  }
}

}  // namespace

void start() {
  if (g_started.exchange(true)) return;
  if (HANDLE t = CreateThread(nullptr, 0, &sampler, nullptr, 0, nullptr)) CloseHandle(t);
}

void read(float out[4]) {
  for (int i = 0; i < 4; ++i) out[i] = g_now[i];
}

void log(const char* why) {
  if (!g_samples) return;
  CORE_LOG("gpu_clock: %s: %u samples, core %u..%u MHz, below the fastest state in %u", why, g_samples.load(),
           g_mhz_min.load(), g_mhz_max.load(), g_slow_states.load());
}

}  // namespace mm9r::gpu_clock
