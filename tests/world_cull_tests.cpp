// core/world_cull.h against the renderer's own code (F5.5ib3a): the visible polygon walk (d3d.ren 0x1007f27d) with the
// polygons, order, draw function, clip mask and counters it gives, and the vertex fog (0x10009220), at both x87 precisions.
// world_cull_tests <d3d.ren>. Exit 0 = everything equal.
#include <windows.h>

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/world_cull.h"

namespace wc = core::world_cull;

namespace {

uint32_t g_seed = 4321;
float rnd(float lo, float hi) {
  g_seed = g_seed * 1664525u + 1013904223u;
  return lo + (hi - lo) * float(g_seed >> 8) / float(1u << 24);
}

uint8_t* g_base = nullptr;
template <class T>
T& var(uintptr_t rva) { return *reinterpret_cast<T*>(g_base + rva); }

struct Seen {
  void* poly;
  uint32_t mask, kind;
  bool operator==(const Seen& o) const { return poly == o.poly && mask == o.mask && kind == o.kind; }
};
std::vector<Seen>* g_out = nullptr;
template <uint32_t K>
void __cdecl note(void* poly) {
  g_out->push_back({poly, var<uint32_t>(0x93b64), K});
}

// The engine's function from the walk on, inside a frame like its own.
void* g_walk = nullptr;
__declspec(naked) void stock_walk() {
  __asm {
    push ebp
    mov ebp, esp
    sub esp, 0x68
    mov dword ptr [esp + 8], edi
    mov dword ptr [esp + 4], esi
    mov dword ptr [esp], ebx
    jmp dword ptr [g_walk]
  }
}

double now_us() {
  LARGE_INTEGER f, t;
  QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t);
  return 1e6 * double(t.QuadPart) / double(f.QuadPart);
}

using FogFn = void(__fastcall*)(const float*, uint8_t*);

}  // namespace

int wmain(int argc, wchar_t** argv) {
  HMODULE m = argc > 1 ? LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES) : nullptr;
  if (!m) return std::printf("FAIL d3d.ren not mapped\n"), 1;
  g_base = reinterpret_cast<uint8_t*>(m);
  g_walk = g_base + 0x7f27d;
  DWORD old;
  VirtualProtect(g_base + 0x90000, 0x26000, PAGE_READWRITE, &old);  // variables and the constant 0x100b51b0

  constexpr uint32_t kPolys = 4000;
  struct Poly { uint8_t b[0x44]; };
  struct Surf { uint8_t b[0x44]; };
  std::vector<Poly> polys(kPolys);
  std::vector<Surf> surfs(kPolys);
  std::vector<float> planes(kPolys * 4);
  std::vector<void*> list(kPolys);
  void(__cdecl* const fns[4])(void*) = {&note<0>, &note<1>, &note<2>, &note<3>};
  std::memcpy(g_base + 0x95288, fns, sizeof fns);
  var<void**>(0x9a978) = list.data();
  const wc::WalkVars v = {&var<float>(0x94024), &var<float>(0x93f40), &var<float>(0xb51b0), &var<uint32_t>(0x93b64),
                          &var<uint32_t>(0x94148), reinterpret_cast<void(__cdecl* const*)(void*)>(g_base + 0x95288)};
  uint64_t walked = 0, passed = 0, walk_bad = 0, fogged = 0, middle = 0, fog_bad = 0;
  double us[2][4] = {};
  std::vector<Seen> a, b;
  a.reserve(kPolys), b.reserve(kPolys);
  const auto fog_stock = reinterpret_cast<FogFn>(g_base + 0x9220);
  const wc::FogVars fv = {&var<float>(0x94054), &var<float>(0x94f0c), &var<float>(0x902b8), &var<float>(0x94ef0)};
  constexpr uint32_t kFog = 2000;
  std::vector<float> pos(kFog * 3);
  std::vector<uint32_t> fa(kFog), fb(kFog);
  for (int p = 0; p < 2; ++p)
    for (int it = 0; it < 300; ++it) {
      for (int k = 0; k < 3; ++k) (&var<float>(0x94024))[k] = rnd(-4000, 4000);
      for (int k = 0; k < 6; ++k) {
        float* q = &var<float>(0x93f40) + 4 * k;
        float l = 0;
        for (int j = 0; j < 3; ++j) q[j] = rnd(-1, 1), l += q[j] * q[j];
        for (int j = 0; j < 3; ++j) q[j] /= std::sqrt(l);
        q[3] = rnd(-6000, 500);
      }
      for (uint32_t i = 0; i < kPolys; ++i) {
        uint8_t *po = polys[i].b, *su = surfs[i].b;
        float s[4] = {rnd(-4000, 4000), rnd(-4000, 4000), rnd(-4000, 4000), rnd(1, 900)};
        // One polygon in eight touches a plane almost exactly (the comparisons at their edge).
        if (i % 8 == 0) {
          const float* q = &var<float>(0x93f40) + 4 * (i / 8 % 6);
          const float d = q[0] * s[0] + q[1] * s[1] + q[2] * s[2] - q[3];
          s[3] = std::fabs(d);
        }
        std::memcpy(po + wc::kPolyCenter, s, sizeof s);
        void* sp = su;
        std::memcpy(po + wc::kPolySurface, &sp, 4);
        float* pl = &planes[i * 4];
        for (int k = 0; k < 3; ++k) pl[k] = rnd(-1, 1);
        const float* e = v.eye;
        pl[3] = i % 5 == 0 ? pl[0] * e[0] + pl[1] * e[1] + pl[2] * e[2] - rnd(-0.01f, 0.01f) : rnd(-4000, 4000);
        const uint32_t tex = i % 11 ? 1 : 0;
        const uint32_t flags = (i % 13 == 0 ? 4u : 0u) | (i % 7 == 0 ? 0x80u : 0u) | (i % 6 == 0 ? 0x8000u : 0u) | 0x10u;
        std::memcpy(su + wc::kSurfTexture, &tex, 4), std::memcpy(su + wc::kSurfPlane, &pl, 4);
        std::memcpy(su + wc::kSurfFlags, &flags, 4);
        list[i] = po;
      }
      for (uint32_t i = kPolys - 1; i; --i) std::swap(list[i], list[uint32_t(rnd(0, float(i)))]);
      const uint32_t n = it % 50 ? kPolys - uint32_t(it) : uint32_t(it) / 50;  // short lists too
      var<uint32_t>(0x9a988) = n;
      unsigned cw;
      _controlfp_s(&cw, p ? _PC_53 : _PC_24, _MCW_PC);
      a.clear(), b.clear();
      uint32_t mask[2], drawn[2];
      for (int turn = 0; turn < 2; ++turn) {
        const bool ours = (turn ^ it) & 1;  // who goes first (and pays for cold memory) alternates
        g_out = ours ? &b : &a;
        var<uint32_t>(0x93b64) = 0x55, var<uint32_t>(0x94148) = 7;
        const double t = now_us();
        if (!ours) stock_walk();
        else if (p) wc::walk<double>(list.data(), n, v);
        else wc::walk<float>(list.data(), n, v);
        us[p][ours] += now_us() - t;
        mask[ours] = var<uint32_t>(0x93b64), drawn[ours] = var<uint32_t>(0x94148);
      }
      walked += n, passed += a.size();
      if (!(a == b) || mask[0] != mask[1] || drawn[0] != drawn[1]) {
        if (++walk_bad <= 5)
          std::printf("  walk differs (%s, case %d): engine %zu ours %zu, mask %x %x, count %u %u\n", p ? "double" : "single", it,
                      a.size(), b.size(), mask[0], mask[1], drawn[0], drawn[1]);
      }
      // Fog
      for (int k = 0; k < 3; ++k) (&var<float>(0x94054))[k] = rnd(-4000, 4000);
      const float start = rnd(0, 3000), end = start + rnd(100, 6000);
      var<float>(0x94f0c) = start, var<float>(0x902b8) = end, var<float>(0x94ef0) = 255.0f / (end - start);
      for (uint32_t i = 0; i < kFog; ++i) {
        for (int k = 0; k < 3; ++k) pos[i * 3 + k] = fv.eye[k] + rnd(-4000, 4000);
        if (i % 9 == 0) pos[i * 3] = fv.eye[0] + (i % 2 ? start : end), pos[i * 3 + 1] = fv.eye[1], pos[i * 3 + 2] = fv.eye[2];
        fa[i] = fb[i] = 0x11223344u + i;
      }
      const double t0 = now_us();
      for (uint32_t i = 0; i < kFog; ++i) fog_stock(&pos[i * 3], reinterpret_cast<uint8_t*>(&fa[i]));
      const double t1 = now_us();
      for (uint32_t i = 0; i < kFog; ++i)
        if (p) wc::fog<double>(&pos[i * 3], reinterpret_cast<uint8_t*>(&fb[i]), fv);
        else wc::fog<float>(&pos[i * 3], reinterpret_cast<uint8_t*>(&fb[i]), fv);
      const double t2 = now_us();
      us[p][2] += t1 - t0, us[p][3] += t2 - t1;
      _controlfp_s(&cw, _PC_53, _MCW_PC);
      for (uint32_t i = 0; i < kFog; ++i) {
        ++fogged, middle += (fa[i] & 0xffffff) == ((0x11223344u + i) & 0xffffff);
        if (fa[i] != fb[i] && ++fog_bad <= 5) std::printf("  fog differs (%s): %08x %08x\n", p ? "double" : "single", fa[i], fb[i]);
      }
    }
  for (int p = 0; p < 2; ++p)
    std::printf("%s: walk engine %.1f ns, ours %.1f ns per polygon; fog engine %.1f, ours %.1f ns per vertex\n", p ? "double" : "single",
                us[p][0] * 2e3 / double(walked), us[p][1] * 2e3 / double(walked), us[p][2] * 2e3 / double(fogged),
                us[p][3] * 2e3 / double(fogged));
  std::printf("%llu polygons walked, %llu drawn, %llu walks differ; %llu fog vertices (%llu between start and end), %llu differ\n",
              (unsigned long long)walked, (unsigned long long)passed, (unsigned long long)walk_bad, (unsigned long long)fogged,
              (unsigned long long)middle, (unsigned long long)fog_bad);
  return walk_bad || fog_bad || !passed || !middle ? 1 : 0;
}
