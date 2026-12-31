// 2D filters (F4.1c, D83): one HLSL function shared by the device's 2D span (device.cpp) and the scaled-target
// blits (gpu.cpp). Prepended to those shader sources; uses no cbuffer of its own.
#pragma once

namespace ddraw11 {

// filter2d(t, uv, fw, mode, rect, box):
//  mode 1 bilinear, 2 sharp bilinear (bilinear only over the one target pixel around each texel boundary; point
//  at whole scales), 3 bicubic Catmull-Rom (4x4 taps), 4 Lanczos-3 (6x6 taps, weights normalized per axis).
//  Colors are weighted by texel alpha: transparent (color-keyed) texels give coverage but no color (F3.4b).
//  rect: box = the quad's texel-center range (x0, y0, x1, y1, texel index space): the sample point is clamped
//  inside it and taps beyond it repeat its edge texels, so neighbors in an atlas never bleed in (F3.5).
//  fw = fwidth(uv), taken by the caller in uniform control flow (target pixels per texel for mode 2).
//  Catmull-Rom and Lanczos can overshoot: color and alpha are clamped to 0..1.
const char kFilter2dHlsl[] = R"(
float f2d_sinc(float x) {
  x *= 3.14159265;
  return abs(x) < 1e-4 ? 1 : sin(x) / x;
}
float f2d_w(int mode, float d) {
  float a = abs(d);
  if (mode == 3) return a < 1 ? 1 + a * a * (1.5 * a - 2.5) : a < 2 ? 2 + a * (-4 + a * (2.5 - 0.5 * a)) : 0;
  if (mode == 4) return a < 3 ? f2d_sinc(a) * f2d_sinc(a / 3) : 0;
  return max(1 - a, 0);
}
float4 filter2d(Texture2D t, float2 uv, float2 fw, int mode, bool rect, float4 box) {
  uint tw, th;
  t.GetDimensions(tw, th);
  float2 size = float2(tw, th);
  float2 p = uv * size - 0.5;
  int4 lim = int4(0, 0, (int)tw - 1, (int)th - 1);
  if (rect) {
    float2 hi = max(box.zw, box.xy);
    p = clamp(p, box.xy, hi);
    lim = int4(clamp((int2)floor(box.xy), lim.xy, lim.zw), clamp((int2)ceil(hi), lim.xy, lim.zw));
  }
  float2 b = floor(p);
  if (mode == 2) {
    float2 k = 1 / max(fw * size, 1e-4);  // target pixels per texel
    p = b + saturate((p - b - 0.5) * k + 0.5);
  }
  int r = mode == 4 ? 3 : mode == 3 ? 2 : 1;
  float sx = 0, sy = 0;
  [loop] for (int n = 1 - r; n <= r; ++n) {
    sx += f2d_w(mode, b.x + n - p.x);
    sy += f2d_w(mode, b.y + n - p.y);
  }
  float3 c = 0;
  float a = 0;
  int2 bi = (int2)b;
  [loop] for (int j = 1 - r; j <= r; ++j) {
    float wy = f2d_w(mode, b.y + j - p.y);
    [loop] for (int i = 1 - r; i <= r; ++i) {
      float wgt = f2d_w(mode, b.x + i - p.x) * wy;
      float4 s = t.Load(int3(clamp(bi + int2(i, j), lim.xy, lim.zw), 0));
      c += s.rgb * (s.a * wgt);
      a += s.a * wgt;
    }
  }
  float3 col = a > 1e-5 ? saturate(c / a) : float3(0, 0, 0);
  return float4(col, saturate(a / max(sx * sy, 1e-5)));
}
)";

}  // namespace ddraw11
