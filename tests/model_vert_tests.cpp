// Model vertex positions of core/model_verts.h against the renderer's own function (d3d.ren 0x1003d724), byte for byte,
// at both x87 precisions, with its u/v functions, and the time of both (F5.5ib5b).
// model_vert_tests <d3d.ren>. Exit 0 = every byte the replacement writes is the engine's.
#include <windows.h>

#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/model_verts.h"

namespace mv = core::model_verts;

namespace {

uint32_t g_seed = 12345;
float rnd(float lo, float hi) {
  g_seed = g_seed * 1664525u + 1013904223u;
  return lo + (hi - lo) * float(g_seed >> 8) / float(1u << 24);
}
template <class T>
void put(uint8_t* p, size_t off, T v) { std::memcpy(p + off, &v, sizeof v); }

using LightFn = void(__fastcall*)(uint8_t*, void*, uint8_t*, int, uint8_t*, void*, const void*);
using UvFn = void(__fastcall*)(uint8_t*, const uint8_t*, uint8_t*);

}  // namespace

int wmain(int argc, wchar_t** argv) {
  HMODULE m = argc > 1 ? LoadLibraryExW(argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES) : nullptr;
  if (!m) return std::printf("FAIL d3d.ren not mapped\n"), 1;
  const auto base = reinterpret_cast<uintptr_t>(m);
  const auto stock = reinterpret_cast<LightFn>(base + 0x3d724);
  constexpr uint32_t kVerts = 400;
  constexpr int kNodes = 8;
  static uint8_t ctx[0x700], src[kVerts * mv::kSrcStride], piece[0x24];
  static uint8_t a[kVerts * mv::kOutStride], b[kVerts * mv::kOutStride];
  static float nodes[kNodes][16];
  std::vector<uint8_t> weights(kVerts * 4 * mv::kWeightStride);
  LARGE_INTEGER f, t0, t1, t2;
  QueryPerformanceFrequency(&f);
  uint64_t verts = 0, bad = 0;
  double us[2][2] = {};
  uint64_t timed[2] = {};
  for (int p = 0; p < 2; ++p)
    for (int it = 0; it < 3000; ++it) {
      const uint32_t max_w = it % 3 == 0 ? 1u + uint32_t(it) % 4u : 1u;  // the game's models have one weight per vertex
      for (auto& nd : nodes)
        for (int i = 0; i < 16; ++i) nd[i] = i % 4 == 3 ? rnd(-2000, 2000) : rnd(-1.5f, 1.5f);
      for (uint32_t i = 0; i < kVerts; ++i) {
        uint8_t* s = src + i * mv::kSrcStride;
        uint8_t* w = weights.data() + i * 4 * mv::kWeightStride;
        const uint32_t nw = i % 97 == 96 ? 0u : 1u + i % max_w;
        put(s, 0, w), put(s, 4, uint16_t(nw)), put(s, 6, uint16_t(0));
        for (int k = 0; k < 3; ++k) put(s, 8 + 4 * k, rnd(-100, 100)), put(s, 0x14 + 4 * k, rnd(-1, 1));
        for (uint32_t j = 0; j < nw; ++j, w += mv::kWeightStride) {
          const float g = nw == 1 ? 1.0f : rnd(0, 1);
          for (int k = 0; k < 3; ++k) put(w, 4 * k, rnd(-100, 100) * g);
          put(w, 0xc, g), put(w, 0x10, int32_t(rnd(0, kNodes - 0.01f)));
        }
      }
      for (size_t o = 0x3e0; o < 0x480; o += 4) put(ctx, o, rnd(-1, 1));
      for (size_t o = 0x624; o < 0x664; o += 4) put(ctx, o, rnd(0, 1));
      put(ctx, 0x460, 0), put(ctx, 0x480, rnd(0, 1)), ctx[0x67c] = uint8_t(it);
      const uint32_t lights = uint32_t(it) % 4;
      put(ctx, 0x308, lights);
      for (uint32_t i = 0; i < lights; ++i)
        for (size_t o = 0; o < 0x2c; o += 4) put(ctx, 0x48 + i * 0x2c + o, o == 0x18 ? 1e4f : rnd(0, 1));
      put(piece, 4, &src[0]), put(piece, 8, kVerts);
      constexpr uintptr_t kUv[] = {0x38050, 0x38060, 0x380d0};
      const uintptr_t uv = base + kUv[it % 5 < 3 ? 0 : it % 5 - 2];
      std::memset(a, 0xcd, sizeof a), std::memset(b, 0xcd, sizeof b);
      unsigned cw;
      _controlfp_s(&cw, p ? _PC_53 : _PC_24, _MCW_PC);
      QueryPerformanceCounter(&t0);
      stock(ctx, nullptr, piece, 0, a, reinterpret_cast<void*>(uv), nodes);
      QueryPerformanceCounter(&t1);
      const auto* nb = reinterpret_cast<const uint8_t*>(nodes);
      const auto none = [](const uint8_t*, uint8_t*) {};
      const auto call = [&](const uint8_t* s, uint8_t* o) { reinterpret_cast<UvFn>(uv)(ctx, s, o); };
      if (uv == base + kUv[0]) {
        if (p) mv::positions<mv::Precision::twice>(src, kVerts, nb, ctx[0x67c], b, none);
        else mv::positions<mv::Precision::single>(src, kVerts, nb, ctx[0x67c], b, none);
      } else {
        if (p) mv::positions<mv::Precision::twice>(src, kVerts, nb, ctx[0x67c], b, call);
        else mv::positions<mv::Precision::single>(src, kVerts, nb, ctx[0x67c], b, call);
      }
      QueryPerformanceCounter(&t2);
      _controlfp_s(&cw, _PC_53, _MCW_PC);
      if (max_w == 1 && uv == base + kUv[0]) {
        us[p][0] += double(t1.QuadPart - t0.QuadPart), us[p][1] += double(t2.QuadPart - t1.QuadPart);
        timed[p] += kVerts;
      }
      for (uint32_t i = 0; i < kVerts; ++i) {
        const uint8_t *x = a + i * mv::kOutStride, *y = b + i * mv::kOutStride;
        ++verts;
        // Everything but the color bytes (the caller writes those); specular must stay untouched.
        if (std::memcmp(x, y, 0x10) || std::memcmp(x + 0x13, y + 0x13, 0x20 - 0x13)) {
          if (++bad <= 5) {
            float g[4], h[4];
            std::memcpy(g, x, 16), std::memcpy(h, y, 16);
            std::printf("  differ: %s, case %d vertex %u: %.9g %.9g %.9g %.9g / %.9g %.9g %.9g %.9g\n",
                        p ? "double" : "single", it, i, g[0], g[1], g[2], g[3], h[0], h[1], h[2], h[3]);
          }
        }
      }
    }
  for (int p = 0; p < 2; ++p)
    std::printf("%s: engine %.1f ns, ours %.1f ns per vertex (one weight, 0-3 lights)\n", p ? "double" : "single",
                us[p][0] * 1e9 / double(f.QuadPart) / double(timed[p]), us[p][1] * 1e9 / double(f.QuadPart) / double(timed[p]));
  std::printf("%llu vertices, %llu differ\n", (unsigned long long)verts, (unsigned long long)bad);
  return bad ? 1 : 0;
}
