#pragma once

// HLSL of the Direct3D 7 device (device.cpp, which builds the variants): vertex, geometry and main pixel shader.

namespace ddraw11 {

const char kVsHlsl[] = R"(
cbuffer VSC : register(b0) {
  row_major float4x4 wvp;
  float4 vp;   // x, y, 2/width, 2/height
  float4 vp2;  // 1/width, 1/height, minz, maxz
  float4 off;  // pixel offset x, y added to positions (0.5: D3D7 pixel centers on D3D11); zw: stretch from the
               // viewport corner (pre-transformed draws, 1 = none, F3.5b); world-space draws: scale from the -1 / +1
               // corner ((size - 0.1) / size in the GPU mirror, F5.7h2a2)
  row_major float4x4 vinv;  // view space -> world (world grid view, F5.2)
  float4 rk;                // view x = zv * (ndc x * rk.x - rk.y), view y = zv * (ndc y * rk.z - rk.w)
  row_major float4x4 lvp;   // static layer pass (F5.5): rebuilt world position -> light clip
  float4 lmode;             // x: 1 = static layer pass
};
#ifdef SKIN
// Mirror props drawn by us (F5.7h2b2a, D538): a model piece from GPU-kept buffers, one vertex per triangle corner.
cbuffer SK : register(b1) {
  row_major float4x4 nodes[128];  // world nodes (column vectors: world = node x v)
  float4 uvadd;                   // xy: the engine's u/v adds (0x10037f90)
  uint4 skx;                      // x: specular alpha (bits 24-31); y: lamp set (float bits, < 0 none)
};
Buffer<uint2> cols : register(t0);  // per source vertex: diffuse, specular (BGRA), as the game view lit it
float4 bgra(uint c) { return float4((c >> 16) & 255, (c >> 8) & 255, c & 255, c >> 24) / 255.0; }
struct VI {
  float4 pos : POSITION;  // model-space vector of the single weight
  uint node : BLENDINDICES;
  float2 t0 : TEXCOORD0;
  uint src : TEXCOORD1;
  float3 mpos : TEXCOORD3;  // model-space position and normal of the source vertex (lamp side vertex, F5.6d2)
  float3 mnrm : TEXCOORD4;
};
#else
struct VI {
#ifdef RHW
  float4 pos : POSITION;
#else
  float3 pos : POSITION;
#endif
#ifdef DIFFUSE
  float4 diffuse : COLOR0;
#endif
#ifdef SPECULAR
  float4 specular : COLOR1;
#endif
#if TEXCOUNT > 0
  float2 t0 : TEXCOORD0;
#endif
#if TEXCOUNT > 1
  float2 t1 : TEXCOORD1;
#endif
#ifdef LAMP
  float4 lp : TEXCOORD3;  // side vertex (F5.6d2): model-space position, light set
  float4 ln : TEXCOORD4;  // model-space normal
#endif
};
#endif
struct VO {
  float4 pos : SV_Position;
  float4 diffuse : COLOR0;
  float4 specular : COLOR1;
  float4 tex : TEXCOORD0;
  float depth : TEXCOORD1;
  float3 world : TEXCOORD2;  // rebuilt world position (pre-transformed draws, world grid view; F5.2)
  float3 lpos : TEXCOORD3;   // map lamps per pixel (F5.6d2): model-space position, normal, light set (-1: none)
  float3 lnrm : TEXCOORD4;
  nointerpolation float lset : TEXCOORD5;
  float lw : TEXCOORD6;  // 1 = side vertex, 0 = none (interpolated)
};
VO vs(VI i) {
  VO o;
#ifdef RHW
  float w = i.pos.w != 0 ? 1.0 / i.pos.w : 1.0;
  float x = (i.pos.x + off.x - vp.x) * vp.z * off.z - 1.0;
  float y = 1.0 - (i.pos.y + off.y - vp.y) * vp.w * off.w;
  o.pos = float4(x * w, y * w, i.pos.z * w, w);
  o.depth = w;
  // World position (core/reproject.h): view z = 1 / rhw, x/y from the vertex's own ndc (no pixel offset).
  float nx = (i.pos.x - vp.x) * vp.z - 1.0, ny = 1.0 - (i.pos.y - vp.y) * vp.w;
  float3 v = float3(w * (nx * rk.x - rk.y), w * (ny * rk.z - rk.w), w);
  o.world = mul(float4(v, 1), vinv).xyz;
  if (lmode.x > 0) {  // static layer (F5.5, D203): the vertex goes where the orthographic light sees it
    o.pos = mul(float4(o.world, 1), lvp);
    o.depth = o.pos.w;
  }
#else
#ifdef SKIN
  float3 ipos = mul(nodes[i.node], i.pos).xyz;
#else
  float3 ipos = i.pos;
#endif
  float4 p = mul(float4(ipos, 1), wvp);
  p.x = (p.x + p.w) * off.z - p.w + off.x * vp.z * p.w;  // off.zw: 1, or the client's size - 0.1 (GPU mirror)
  p.y = p.w - (p.w - p.y) * off.w - off.y * vp.w * p.w;
  p.z = p.z * (vp2.w - vp2.z) + vp2.z * p.w;
  o.pos = p;
  o.depth = p.w;
  o.world = ipos;
#endif
#ifdef SKIN
  uint2 cc = cols[i.src];
  o.diffuse = bgra(cc.x);
  o.specular = bgra((cc.y & 0x00ffffff) | skx.x);
#elif defined(DIFFUSE)
  o.diffuse = i.diffuse;
#else
  o.diffuse = float4(1, 1, 1, 1);
#endif
#ifdef SKIN
#elif defined(SPECULAR)
  o.specular = i.specular;
#else
  o.specular = float4(0, 0, 0, 0);
#endif
  o.tex = float4(0, 0, 0, 0);
#ifdef SKIN
  o.tex.xy = i.t0 + uvadd.xy;
#elif TEXCOUNT > 0
  o.tex.xy = i.t0;
#endif
#if TEXCOUNT > 1
  o.tex.zw = i.t1;
#endif
#ifdef SKIN
  o.lpos = i.mpos;
  o.lnrm = i.mnrm;
  o.lset = asfloat(skx.y);
  o.lw = o.lset >= 0 ? 1 : 0;
#elif defined(LAMP)
  o.lpos = i.lp.xyz;
  o.lnrm = i.ln.xyz;
  o.lset = i.lp.w;
  o.lw = i.ln.w;
#else
  o.lpos = 0;
  o.lnrm = 0;
  o.lset = -1;
  o.lw = 0;
#endif
  return o;
}
)";

// World sun smooth normals on the GPU (F5.5d; same rules as Device::smooth_vertices and core/world_normals.h, D249):
// per drawn triangle its rebuilt world positions (VS o.world) give the face normal (turned to the eye) and center; a
// sliver (2 x area < 0.01 x longest edge^2) or a triangle on no world polygon keeps its flat normal; else the polygon
// holding the center (XZ grid, box within tol, |dot(n, u)| >= cos, plane within tol, inside the edge planes, nearest
// plane) gives each vertex its fan-blended corner normal, turned to the side the eye is on. The normal goes into the
// specular RGB as n * 0.5 + 0.5 (the pixel shader reads it when flt.y = 2); alpha (vertex fog) kept. Every triangle
// keeps its own polygon's normals at its vertices (the CPU path gave a shared vertex its first triangle's).
const char kGsHlsl[] = R"(
struct VO {
  float4 pos : SV_Position;
  float4 diffuse : COLOR0;
  float4 specular : COLOR1;
  float4 tex : TEXCOORD0;
  float depth : TEXCOORD1;
  float3 world : TEXCOORD2;
  float3 lpos : TEXCOORD3;
  float3 lnrm : TEXCOORD4;
  nointerpolation float lset : TEXCOORD5;
  float lw : TEXCOORD6;  // 1 = side vertex, 0 = none (interpolated)
};
struct WPoly { float4 nd; float4 lo; float4 hi; float4 a0; };  // lo.w = first (asuint), hi.w = count (asuint)
StructuredBuffer<WPoly> wpolys : register(t0);
StructuredBuffer<float4> wedges : register(t1);  // per polygon vertex: inward edge plane m.xyz, c
StructuredBuffer<float4> wfan : register(t2);    // 2 per fan triangle: g0.xyz h0, g1.xyz h1
StructuredBuffer<float4> wnrm : register(t3);    // per polygon vertex: corner normal
StructuredBuffer<uint> wstart : register(t4);
StructuredBuffer<uint> witems : register(t5);
cbuffer GSC : register(b0) {
  float4 grid;  // origin x, origin z, cell, tol
  uint4 gdim;   // cells x, cells z
  float4 eye;   // xyz, cos_max
};
// The pixel shader's constants (bound to both stages): flt.y = 2 marks a smooth draw; every other draw passes through
// unchanged (the shader stays bound for all of the device's draws, no per-draw switching).
cbuffer PSC : register(b1) {
  int4 cop[2];
  int4 aop[2];
  float4 tfactor;
  float4 fogcolor;
  float4 fog;
  float4 atest;
  float4 flt;
  float4 uvc;
};
bool inside(WPoly p, float3 q, float tol) {
  uint f = asuint(p.lo.w), n = asuint(p.hi.w);
  for (uint i = 0; i < n; ++i) {
    float4 m = wedges[f + i];
    if (dot(m.xyz, q) - m.w < -tol) return false;
  }
  return true;
}
int locate(float3 q, float3 u, float tol, float cosm) {
  if (gdim.x == 0) return -1;
  if (q.x < grid.x || q.z < grid.y || q.x >= grid.x + gdim.x * grid.z || q.z >= grid.y + gdim.y * grid.z) return -1;
  uint x = min((uint)floor((q.x - grid.x) / grid.z), gdim.x - 1), z = min((uint)floor((q.z - grid.y) / grid.z), gdim.y - 1);
  uint c = z * gdim.x + x;
  int best = -1;
  float bd = tol;
  uint k1 = wstart[c + 1];
  for (uint k = wstart[c]; k < k1; ++k) {
    uint i = witems[k];
    WPoly p = wpolys[i];
    if (any(q < p.lo.xyz - tol) || any(q > p.hi.xyz + tol)) continue;
    if (abs(dot(p.nd.xyz, u)) < cosm) continue;
    float dist = abs(dot(p.nd.xyz, q) - p.nd.w);
    if (dist > bd || (best >= 0 && dist == bd)) continue;
    if (!inside(p, q, tol)) continue;
    best = (int)i;
    bd = dist;
  }
  return best;
}
float3 normal_at(WPoly p, float3 q) {
  uint f = asuint(p.lo.w), n = asuint(p.hi.w);
  float3 d = q - p.a0.xyz;
  float3 bw = float3(1, 0, 0);
  float bmin = -1e30;
  uint bk = 1;
  for (uint k = 1; k + 1 < n; ++k) {
    float4 g0 = wfan[2 * (f + k - 1)], g1 = wfan[2 * (f + k - 1) + 1];
    float w0 = dot(d, g0.xyz) + g0.w, w1 = dot(d, g1.xyz) + g1.w;
    float3 w = float3(w0, w1, 1 - w0 - w1);
    float m = min(w.x, min(w.y, w.z));
    if (m > bmin) { bmin = m; bk = k; bw = w; }
    if (m >= 0) break;
  }
  bw = max(bw, 0);
  float s = bw.x + bw.y + bw.z;
  if (!(s > 0)) { bw = float3(1, 0, 0); s = 1; }
  float3 o = (bw.x * wnrm[f].xyz + bw.y * wnrm[f + bk].xyz + bw.z * wnrm[f + bk + 1].xyz) / s;
  float l = length(o);
  return l > 1e-6 ? o / l : p.nd.xyz;
}
[maxvertexcount(3)]
void gs(triangle VO v[3], inout TriangleStream<VO> s) {
  if (flt.y != 2) {
    s.Append(v[0]);
    s.Append(v[1]);
    s.Append(v[2]);
    return;
  }
  float3 p0 = v[0].world, p1 = v[1].world, p2 = v[2].world;
  float3 fn = cross(p1 - p0, p2 - p0);
  float l2 = dot(fn, fn);
  if (dot(fn, eye.xyz - p0) < 0) fn = -fn;
  float l = sqrt(l2);
  float e2 = max(dot(p1 - p0, p1 - p0), max(dot(p2 - p1, p2 - p1), dot(p0 - p2, p0 - p2)));
  float3 u = l > 0 ? fn / l : float3(0, 1, 0);
  int poly = -1;
  if (l2 > 1e-8 && !(l < 0.01 * e2)) poly = locate((p0 + p1 + p2) / 3, u, grid.w, eye.w);
  WPoly wp = wpolys[max(poly, 0)];
  float side = dot(wp.nd.xyz, eye.xyz) - wp.nd.w < 0 ? -1 : 1;
  [unroll] for (int k = 0; k < 3; ++k) {
    VO o = v[k];
    float3 n = poly >= 0 ? normal_at(wp, o.world) * side : u;
    o.specular.rgb = saturate(n * 0.5 + 0.5);
    s.Append(o);
  }
}
)";

const char kPsHlsl[] = R"(
Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
SamplerState smp0 : register(s0);
SamplerState smp1 : register(s1);
cbuffer PSC : register(b0) {
  int4 cop[2];  // color op, arg1, arg2, texcoord index
  int4 aop[2];  // alpha op, arg1, arg2, texture bound
  float4 tfactor;
  float4 fogcolor;
  float4 fog;     // mode (0 off, 1 vertex, 2 linear table, 3 eye distance, D348), start, end, specular enable
  float4 atest;   // func (0 = off), reference 0..255
  float4 flt;     // x: 2D filter mode of stage 0 (0 = sampler; 1-4 = filter2d, D69/D83); y: 1 = clamp to uvc;
                  // z: world grid spacing (0 = off, F5.2 debug view); w: 1 = shadow receiver (F5.3b2),
                  // shadow view: -1 = white (color multiply pass), -2 = light gray (receiver without a map)
  float4 uvc;     // the 2D quad's own u/v rectangle (u0, v0, u1, v1): the filter stays inside it (F3.5)
  float4 mclip;   // x: 1 = mirror pass clip (F5.7d1): pixels with rebuilt world y below mclip.y are dropped
  float4 feye;    // eye position (fog mode 3)
  float4 plp;     // party light (F5.6d3): position (xyz), 1 / r^2
  float4 plc;     // rgb added light at the eye (0..1), w falloff strength
  float4 plk;     // x: 0 off, 1 light pass, 2 one-pass surface (texture x light); y: facing share
};
struct VO {
  float4 pos : SV_Position;
  float4 diffuse : COLOR0;
  float4 specular : COLOR1;
  float4 tex : TEXCOORD0;
  float depth : TEXCOORD1;
  float3 world : TEXCOORD2;  // rebuilt world position (pre-transformed draws, world grid view; F5.2)
  float3 lpos : TEXCOORD3;   // map lamps per pixel (F5.6d2): model-space position, normal, light set (-1: none)
  float3 lnrm : TEXCOORD4;
  nointerpolation float lset : TEXCOORD5;
  float lw : TEXCOORD6;  // 1 = side vertex, 0 = none (interpolated)
};
float4 arg(int a, float4 diff, float4 spec, float4 cur, float4 tex) {
  int sel = a & 15;
  float4 v = sel == 0 ? diff : sel == 1 ? cur : sel == 2 ? tex : sel == 3 ? tfactor : spec;
  if (a & 0x10) v = 1 - v;
  if (a & 0x20) v = v.aaaa;
  return v;
}
float4 op(int o, float4 a1, float4 a2, float4 diff, float4 cur, float4 tex) {
  switch (o) {
    case 2: return a1;
    case 3: return a2;
    case 4: return a1 * a2;
    case 5: return saturate(a1 * a2 * 2);
    case 6: return saturate(a1 * a2 * 4);
    case 7: return saturate(a1 + a2);
    case 8: return saturate(a1 + a2 - 0.5);
    case 9: return saturate((a1 + a2 - 0.5) * 2);
    case 10: return saturate(a1 - a2);
    case 11: return saturate(a1 + a2 - a1 * a2);
    case 12: return lerp(a2, a1, diff.a);
    case 13: return lerp(a2, a1, tex.a);
    case 14: return lerp(a2, a1, tfactor.a);
    case 15: return saturate(a1 + a2 * (1 - tex.a));
    case 16: return lerp(a2, a1, cur.a);
    default: return a1 * a2;
  }
}
float4 stage(int s, float4 tex, float4 diff, float4 spec, float4 cur) {
  float4 c = op(cop[s].x, arg(cop[s].y, diff, spec, cur, tex), arg(cop[s].z, diff, spec, cur, tex), diff, cur, tex);
  float a = cur.a;
  if (aop[s].x != 1)
    a = op(aop[s].x, arg(aop[s].y, diff, spec, cur, tex), arg(aop[s].z, diff, spec, cur, tex), diff, cur, tex).a;
  return float4(c.rgb, a);
}
// 2D filter (D69, D83): mode in flt.x, clamped to the quad's u/v rectangle when flt.y (texel-center range).
float4 tex0_2d(float2 uv, float2 fw) {
  uint w, h;
  tex0.GetDimensions(w, h);
  float2 lo = uvc.xy * float2(w, h);  // first texel center - 0.5 inside the rectangle
  return filter2d(tex0, uv, fw, (int)flt.x, flt.y != 0, float4(lo, max(uvc.zw * float2(w, h) - 1, lo)));
}
// Stages 0-1 and the specular add, with the stage textures already looked up.
float4 combine(float4 t, float4 t1, float4 diff, float4 spec) {
  float4 cur = diff;
  if (cop[0].x != 1) {
    cur = stage(0, t, diff, spec, cur);
    if (cop[1].x != 1) cur = stage(1, t1, diff, spec, cur);
  }
  if (fog.w != 0) cur.rgb = saturate(cur.rgb + spec.rgb);
  return cur;
}
bool alpha_ok(float alpha) {
  if (atest.x == 0) return true;
  float a = round(alpha * 255);
  int f = (int)atest.x;
  return f == 8 || (f == 2 && a < atest.y) || (f == 3 && a == atest.y) || (f == 4 && a <= atest.y) ||
         (f == 5 && a > atest.y) || (f == 6 && a != atest.y) || (f == 7 && a >= atest.y);
}
// Character shadows (F5.3b2, D161-D164; ddraw11.h ShadowParams): lightmap-pass pixels (flt.w = 1) are darkened
// where the sun map's character layer is nearer the light than the pixel and the world layer is not (a floor under
// a counter or inside a building's shadow keeps its light: core/sun_rule.h caster_shadow). Depths are compared as
// light view z (world units). 4x4 tent-weighted grid of bilinear comparisons (no grain on still images); the
// receiver depth follows its own plane across the grid (receiver plane depth bias). Only in the receiver shader
// (SHADOW defined, D170): the shader every other draw uses stays small (driver compiles of new variants were
// 0.1-2.6 s with this code inside, runs f53b2_slow*).
#ifdef SHADOW
// Tiles (F5.3b4, D169): the map holds up to 16 tiles, each seen by its own light camera (one character each); every
// tile shares the light's rotation and projection, only the camera position differs. A pixel is darkened by the
// strongest shadow among the tiles whose square it projects into.
Texture2D<float> shc : register(t2);  // character layer (D24 as unorm)
Texture2D<float> shw : register(t3);  // world layer (D32)
Texture2D<float> shu : register(t4);  // uncut world layer (D32; unbound = 0)
// Roofed casters (F5.6j1, D496; core/sun_rule.h caster_sunlit): cut bit 8 on = a caster texel shades only where no
// world surface of the uncut layer (roofs included) is nearer the light than the caster.
cbuffer SHC : register(b1) {
  row_major float4x4 svp[16];  // per tile light VIEW * PROJ (row vectors)
  float4 srect[16];            // per tile x, y, w, h in map texels
  float4 sdp;                  // k, a (view z = a / (z - k)), tile count, 1 / p34
  float4 sk;                   // strength, normal offset (units), grid step (texels), bias (units)
  float4 sl;                   // toward the light (xyz); w: character layer shift in texels (D3D7 half pixel)
  float4 scam;                 // game camera position (xyz); w: 1 = shadow-only view
  float4 sx;                   // x: 1 = characters shade characters (F5.5, D185, D202); y: model shade; z: cut bits;
                               // w: grazing fade factor (0 = none, ShadowParams::ndl_fade)
  row_major float4x4 pvp[3];   // static layer cascades: world -> orthographic light clip (F5.5, D203; 3: F5.6e)
  float4 pdp;                  // usable cascades (0..3), depth range of cascade 0, 1 and 2 (world units)
  float4 wsun;                 // F5.6b2 world sun: rgb sun color 0..1 (x day weight); w: baked light scale (day ambient)
  float4 wdir;                 // xyz toward the sun; w: day weight, < 0 = world sun off (core/sun_rule.h world_pixel)
  row_major float4x4 ovp;      // F5.5e: old vp of the cascade fading from its copy (D295)
  float4 ofd;                  // x fading cascade (-1 none), y old weight (1 -> 0 over 2 s), z old depth range
  float4 bfl;                  // F5.5f: baked light floor rgb; w 1 = baked-sun map: shadows bring the light down to it
};
)"
    R"(// Static layer (F5.5, D203): props drawn once into three orthographic cascades (cascade 0 near the player, finest;
// 2 the far hills, F5.6e D282), each with its own uncut world layer; depths in [0, 1] over the cascade's depth range.
// The prop layer read here also holds the far characters (combined layer, F5.6e D280). A receiver uses the finest
// cascade it lies inside, away from that cascade's border.
Texture2DArray<float> sps : register(t5);  // static prop layer
Texture2DArray<float> spw : register(t6);  // static world layer (roofs included)
// Redraw cross-fade (F5.5e, D295): the fading cascade's old combined and world layers (single slices); a receiver
// in the old square mixes the old cascade's shade with weight ofd.y (1 -> 0 over 2 s).
Texture2D<float> ops : register(t7);
Texture2D<float> opw : register(t8);
// World surface behind the nearest prop of each texel (the first one its shadow falls on; F5.6g, D346) and its old copy.
Texture2DArray<float> spb : register(t12);
Texture2D<float> opb : register(t13);
static const float kStaticSize = 2048.0;
float static_rng(int c) { return c == 0 ? pdp.y : (c == 1 ? pdp.z : pdp.w); }
float static_rng_o(int c, bool od) { return od ? ofd.z : static_rng(c); }
bool static_old(int c) { return (int)ofd.x == c && ofd.y > 0; }
// Texel q of cascade c's combined (prop) or world layer; od: of its old copy.
float ld_p(int2 q, int c, bool od) {
  q = clamp(q, 0, int(kStaticSize) - 1);
  return od ? ops.Load(int3(q, 0)) : sps.Load(int4(q, c, 0));
}
float ld_w(int2 q, int c, bool od) {
  q = clamp(q, 0, int(kStaticSize) - 1);
  return od ? opw.Load(int3(q, 0)) : spw.Load(int4(q, c, 0));
}
float ld_b(int2 q, int c, bool od) {
  q = clamp(q, 0, int(kStaticSize) - 1);
  return od ? opb.Load(int3(q, 0)) : spb.Load(int4(q, c, 0));
}
// The fading cascade's old square at a world point (as static_at).
float4 static_at_old(float3 p) {
  float4 q = mul(float4(p, 1), ovp);
  float2 uv = float2(q.x, -q.y) * 0.5 + 0.5;
  return float4(uv * kStaticSize, q.z * ofd.z, all(uv >= 0) && all(uv <= 1) ? 1 : 0);
}
// Cascade c of a world point: x, y in texels, z depth in world units; w = 1 inside the square.
float4 static_at(float3 p, int c) {
  float4 q = mul(float4(p, 1), pvp[c]);
  float2 uv = float2(q.x, -q.y) * 0.5 + 0.5;
  bool ins = all(uv >= 0) && all(uv <= 1) && pdp.x > c;
  return float4(uv * kStaticSize, q.z * static_rng(c), ins ? 1 : 0);
}
// World units per texel of cascade c (orthographic: 2 / (|first column| * size)).
float static_texel(int c) {
  return 2.0 / (length(float3(pvp[c][0][0], pvp[c][1][0], pvp[c][2][0])) * kStaticSize);
}
// The cascade a point uses: the finest one it lies inside away from its border (16 texels), the last usable one up
// to its border (faded by static_edge), else -1.
int static_pick(float4 a0, float4 a1, float4 a2) {
  float2 m0 = min(a0.xy, kStaticSize - a0.xy), m1 = min(a1.xy, kStaticSize - a1.xy);
  if (a0.w > 0 && min(m0.x, m0.y) > 16) return 0;
  if (a1.w > 0 && (pdp.x < 3 || min(m1.x, m1.y) > 16)) return 1;
  if (a2.w > 0) return 2;
  return a1.w > 0 ? 1 : (a0.w > 0 ? 0 : -1);
}
float static_edge(float4 a) {
  float2 m = min(a.xy, kStaticSize - a.xy);
  return saturate(min(m.x, m.y) / 32.0);
}
// Border fade of the outermost usable cascade (the shadow ends softly there); inner cascades hand over instead.
float static_fade(float4 a, int c) { return c == (int)pdp.x - 1 && c > 0 ? static_edge(a) : 1.0; }
// Hand-over by distance from the player (D291; user, F5.5d sessions: tree self-shadow changed abruptly at the cascade
// borders, 1 -> 4 units per texel at 1024, props gone at 4096, then trees "sprouting" a full shadow when cascade 1
// re-centred). A cascade re-centres when the camera is a quarter of its half width (256 texels) from its centre and
// lists the props over its square, so within 752 texels of the camera every cascade is drawn and its prop set never
// changes on screen. The shadow of cascade c blends into cascade c + 1 from 300 (cascade 0) or 400 texels of c from
// the camera to 740 (round, follows the player; user: the 560..740 band was still crossed in under a second while
// walking); the hills cascade without props fades the prop shadow out over 1600..2960 units.
// Kept in light texels (D296 reverted, F5.5e): a ground distance let high receivers (tree crowns ~500 up) leave the
// square's pick border before the blend ended, so crowns switched cascade in pieces (user shots 2026-12-14).
float static_band(float4 a, float4 next, int c) {
  if (c >= (int)pdp.x - 1 || next.w <= 0) return 0;
  float2 pc = static_at(scam.xyz, c).xy;
  return smoothstep(c == 0 ? 300.0 : 400.0, 740.0, length(a.xy - pc));
}
// Any prop texel near (3x3 around, spaced by the grid step)?
bool static_any(float2 tc, int c, bool od) {
  float nearest = 1;
  [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x)
      nearest = min(nearest, ld_p(int2(tc + float2(x, y) * sk.z * 1.5), c, od));
  return nearest < 1;
}
bool roof_rule() { return ((int)sx.z & 8) != 0; }
float slin(float z) { return z >= 1.0 ? 1e30 : sdp.y / (z - sdp.x); }
float2 scmp(float2 tc, float r, float2 grad, float2 off, int2 lo, int2 hi) {
  float2 p = tc + off - 0.5;
  float2 b = floor(p), f = p - b;
  float2 acc = 0;
  [unroll] for (int k = 0; k < 4; ++k) {
    int2 d = int2(k & 1, k >> 1);
    int3 q = int3(clamp(int2(b) + d, lo, hi), 0);
    int3 qc = int3(clamp(int2(b + sl.w) + d, lo, hi), 0);
    float c = slin(shc.Load(qc)), w = slin(shw.Load(q));
    float uz = shu.Load(q);
    bool lit = !roof_rule() || uz <= 0 || slin(uz) >= c - sk.w;  // the sun reaches this caster texel (D496)
    float rr = r + dot(grad, off + float2(d) - f);  // receiver plane at this texel
    float2 v = float2((c < rr - sk.w && w >= rr - sk.w && lit) ? 1.0 : 0.0, (c < rr - sk.w && w < rr - sk.w) ? 1.0 : 0.0);
    acc += v * (d.x ? f.x : 1 - f.x) * (d.y ? f.y : 1 - f.y);
  }
  return acc;
}
)"
    R"(// The 4x4 tent grids here and in the tile/character paths are [loop], only the 4 bilinear taps [unroll] (T2, D407):
// unrolled, the grids are inlined 2-4 times per variant and SHADOW took ~150 s to compile (WATER SHADOW 163 s);
// looped, 2.5 s, same pictures and GPU time (tools/shader_time.py measures every variant).
// World layer shade of cascade c at a (4x4 tent, receiver plane gradient sg in cascade 0 texels).
float static_world_sh(float4 at, int c, float2 sg, bool od) {
  static const float tw[4] = {1, 3, 3, 1};
  float tx = static_texel(c);
  float2 g = c == 0 ? sg : sg * (tx / static_texel(0));
  float rng = static_rng_o(c, od), b = sk.w + 0.5 * tx, wb = 0;
  [loop] for (int gy = 0; gy < 4; ++gy)
    [loop] for (int gx = 0; gx < 4; ++gx) {
      float2 off = (float2(gx, gy) - 1.5) * sk.z;
      float2 p = at.xy + off - 0.5;
      float2 bb = floor(p), f = p - bb;
      [unroll] for (int k = 0; k < 4; ++k) {
        int2 d = int2(k & 1, k >> 1);
        float w = ld_w(int2(bb) + d, c, od) * rng;
        float rr = at.z + dot(g, off + float2(d) - f);
        wb += tw[gx] * tw[gy] * (w < rr - b ? 1.0 : 0.0) * (d.x ? f.x : 1 - f.x) * (d.y ? f.y : 1 - f.y);
      }
    }
  return wb / 64.0;
}
// Prop shade of cascade c at a: x shadow, y blocked by the cascade's world layer.
float2 static_props_sh(float4 at, int c, float2 sg, bool od) {
  static const float tw[4] = {1, 3, 3, 1};
  float tx = static_texel(c);
  float2 g = c == 0 ? sg : sg * (tx / static_texel(0));
  float rng = static_rng_o(c, od), b = sk.w + 0.5 * tx;
  // Roofed only when the world blocks the sun here and 32 units to each side too (half the baked lightmap grid,
  // LMGridSize 64): a narrow eave is not in the baked light, so the prop shadow is drawn under it up to the wall
  // (user, save ArvoreCasa: tree shadow cut along the house, F5.5d); a real roof still keeps its baked light.
  float wm = 0, dt = 32.0 / tx;
  [unroll] for (int r = 0; r < 5; ++r) {
    float2 o = r == 0 ? float2(0, 0) : float2(r == 1 ? dt : (r == 2 ? -dt : 0), r == 3 ? dt : (r == 4 ? -dt : 0));
    wm = max(wm, ld_w(int2(at.xy + o), c, od) * rng);
  }
  // A world surface between the prop and the receiver stops the shadow (layer spb; core/sun_rule.h prop_shadow,
  // prop_stopped): trees do not shade rooms nor furniture the street. The eave rule needs the surface in between to
  // be 64 units or more above the receiver: an indoor floor along a sunlit wall stays stopped.
  float gap = at.z - ld_b(int2(at.xy), c, od) * rng;
  bool roofed = wm < at.z - b || (gap > b && gap < 64.0);
  float2 sh = 0;
  [loop] for (int gy = 0; gy < 4; ++gy)
    [loop] for (int gx = 0; gx < 4; ++gx) {
      float2 off = (float2(gx, gy) - 1.5) * sk.z;
      float2 p = at.xy + off - 0.5;
      float2 bb = floor(p), f = p - bb;
      [unroll] for (int k = 0; k < 4; ++k) {
        int2 d = int2(k & 1, k >> 1);
        int2 q = int2(bb) + d;
        float pr = ld_p(q, c, od) * rng, w = roofed ? ld_b(q, c, od) * rng : 1e30;
        bool lit = !roof_rule() || ld_w(q, c, od) * rng >= pr - b;  // the sun reaches this prop texel (D496)
        float rr = at.z + dot(g, off + float2(d) - f);
        float2 v = float2((pr < rr - b && w >= rr - b && lit) ? 1.0 : 0.0, (pr < rr - b && w < rr - b) ? 1.0 : 0.0);
        sh += tw[gx] * tw[gy] * v * (d.x ? f.x : 1 - f.x) * (d.y ? f.y : 1 - f.y);
      }
    }
  return sh / 64.0;
}
// Cascade c's shade at world point p (lookup at): its layer, mixed with its old copy while it fades (F5.5e, D295);
// outside the old square the new layer alone. Props: any_new = a prop texel near at in the new layer.
float static_world_f(float3 p, float4 at, int c, float2 sg) {
  float v = static_world_sh(at, c, sg, false) * static_fade(at, c);
  if (static_old(c)) {
    float4 ao = static_at_old(p);
    if (ao.w > 0) v = lerp(v, static_world_sh(ao, c, sg, true) * static_fade(ao, c), ofd.y);
  }
  return v;
}
float2 static_props_f(float3 p, float4 at, int c, float2 sg, bool any_new) {
  float2 v = any_new ? static_props_sh(at, c, sg, false) * float2(static_fade(at, c), 1) : 0;
  if (static_old(c)) {
    float4 ao = static_at_old(p);
    if (ao.w > 0)
      v = lerp(v, static_any(ao.xy, c, true) ? static_props_sh(ao, c, sg, true) * float2(static_fade(ao, c), 1) : 0, ofd.y);
  }
  return v;
}
)"
    R"(#endif
#if defined(SHADOW) || defined(LAMP)
// Lamp shadows (F5.6j2a, D493, D497, D498, D500, D503): characters in up to 16 tiles, each seen by the engine from a
// map lamp (perspective, its own camera), lsc its depth, lsw the world's from the same camera (uncut); props and the
// world around up to kLampCubes lamps in a cached 6-face view each (lcc props, lcw world; array slices of two cubes).
// A world receiver point is shaded by a lamp where a caster is nearer the lamp than the point and no world surface is
// (the point is in that lamp's view: the bake has its light there). The cut is the lamp's baked share (color x
// BrightScale x (1 - d / r), the bake model, world_light.md) times the shadow; per lamp the largest shadow of its cube
// and its tiles (a tile names its cube in lcol.w, or < 0: same negative value = same lamp), lamps add up.
Texture2D<float> lsc : register(t16);       // lamp tiles: character depth (D24 as unorm)
Texture2D<float> lsw : register(t17);       // lamp tiles: world depth (D32)
Texture2DArray<float> lcc : register(t18);  // lamp cubes: prop depth (D24 as unorm)
Texture2DArray<float> lcw : register(t19);  // lamp cubes: world depth (D32)
cbuffer LSH : register(b3) {
  row_major float4x4 lvp[16];  // per tile VIEW * PROJ of the lamp camera (row vectors)
  float4 lrect[16];            // per tile x, y, w, h in texels
  float4 lpos[16];             // lamp xyz, 1 / radius
  float4 lcol[16];             // rgb: share at the lamp (lightmap units 0..1); w: cube or < 0
  float4 ldp[16];              // stored z = x + y / vz; z: 1 / p34 (vz = clip w z); w: texel size per unit of vz
  float4 lsn;                  // x: tile count; y: bias (units); z: world bias (units); w: cube count
  row_major float4x4 cvp[48];  // per cube face (cube c face f = 6 c + f: +x -x +y -y +z -z) VIEW * PROJ
  float4 crect[48];            // per face x, y, w, h in texels of its slice
  float4 cpos[8];              // lamp xyz, 1 / radius (0: slot empty)
  float4 ccol[8];              // rgb share as lcol; w: array slice
  float4 cdp[8];               // as ldp (one projection per cube)
  float4 lview;                // x: 1 = shadow-only view (lamp light on models, F5.6j2c); y: 1 = receiver plane bias;
                               // z: units behind a prop where a wall before the prop does not cut its shadow
  uint4 lin;                   // x: bit per cube, y: bit per tile: a lamp under a roof (F5.6j2e2)
  float4 lstr;                 // x: part of the share taken; lamps under a roof: y: share x this, z: the map's ambient x
                               // this is the limit, w: least light the stronger shadow leaves (0..1)
};
float lslin(float z, float4 dp) { return z >= 1.0 ? 1e30 : dp.y / (z - dp.x); }
// Nine bilinear taps one texel apart, weighted 1 2 1 each way (sum 16), read only 4 x 4 texels: their weights per
// column and row, f = the taps' common fraction (F5.5ib4: 16 reads per layer, were 36).
void grid_w(float2 f, out float4 wx, out float4 wy) {
  wx = float4(1 - f.x, 2 - f.x, 1 + f.x, f.x);
  wy = float4(1 - f.y, 2 - f.y, 1 + f.y, f.y);
}
// How the receiver's own surface runs across the map (F5.6j2e1): g so that its view z one texel offset o away is
// vz / (1 + dot(g, o)) (1 / z is linear on a plane). n: its normal, length 0 = unknown (0). M: VIEW * PROJ, s: p in
// clip space, size: the view's texels. A floor far from a low lamp changes more per texel than the world bias and hid
// itself in stripes.
float2 plane_run(float3 n, float4x4 M, float4 s, float2 size) {
  if (lview.y <= 0 || dot(n, n) < 0.5) return 0;
  float3 t1 = normalize(abs(n.y) < 0.9 ? cross(n, float3(0, 1, 0)) : cross(n, float3(1, 0, 0))), t2 = cross(n, t1);
  float4 a = mul(float4(t1, 0), M), b = mul(float4(t2, 0), M);
  float2 k = float2(0.5, -0.5) * size;
  float2 da = (a.xy - s.xy / s.w * a.w) * k, db = (b.xy - s.xy / s.w * b.w) * k;
  float det = da.x * db.y - da.y * db.x;
  if (abs(det) < 1e-6) return 0;
  return float2(-a.w * db.y + b.w * da.y, -b.w * da.x + a.w * db.x) / det;
}
// Shadow 0..1 at p in tile t (character casters). vis >= 0: p's visibility from the lamp, taken from its cube's world
// layer (the tile then has no world layer of its own, D506); < 0: the tile's own world layer.
float tile_sh(int t, float3 p, float3 n, float vis) {
  if (vis == 0) return 0;
  float4 s = mul(float4(p, 1), lvp[t]);
  if (s.w <= 0) return 0;
  float2 uv = float2(s.x, -s.y) / s.w * 0.5 + 0.5;
  if (uv.x < 0 || uv.y < 0 || uv.x > 1 || uv.y > 1) return 0;
  float2 tc = lrect[t].xy + uv * lrect[t].zw;
  float vz = s.w * ldp[t].z;
  float tx = 1.5 * ldp[t].w * vz, r = vz - lsn.y - tx;
  float2 run = plane_run(n, lvp[t], s, lrect[t].zw);
  int2 lo = int2(lrect[t].xy), hi = int2(lrect[t].xy + lrect[t].zw) - 1;
  float2 bb = floor(tc - 0.5), o0 = bb - 1 - (tc - 0.5);
  float4 wx, wy;
  grid_w(tc - 0.5 - bb, wx, wy);
  float acc = 0;
  [loop] for (int gy = 0; gy < 4; ++gy)
    [unroll] for (int gx = 0; gx < 4; ++gx) {
      int3 at = int3(clamp(int2(bb) + int2(gx, gy) - 1, lo, hi), 0);
      float rw = vz / max(1 + dot(run, o0 + float2(gx, gy)), 1) - lsn.z - tx;
      float c = lslin(lsc.Load(at), ldp[t]), w = vis >= 0 ? 1e30 : lslin(lsw.Load(at), ldp[t]);
      acc += (c < r && w >= rw ? 1.0 : 0.0) * wx[gx] * wy[gy];
    }
  return acc / 16 * saturate(min(min(uv.x, uv.y), min(1 - uv.x, 1 - uv.y)) * 16) * (vis >= 0 ? vis : 1.0);
}
)"
    R"(// Shadow 0..1 at p from cube c (prop casters): the face of the largest axis of p - lamp. vis: visibility 0..1 of p
// from the lamp by the cube's world layer (one bilinear tap, the middle 2 x 2 texels); -1: p's face has no camera.
float cube_sh(int c, float3 p, float3 n, out float vis) {
  vis = -1;
  float3 d = p - cpos[c].xyz, a = abs(d);
  int f = a.x >= a.y && a.x >= a.z ? (d.x >= 0 ? 0 : 1) : (a.y >= a.z ? (d.y >= 0 ? 2 : 3) : (d.z >= 0 ? 4 : 5));
  int k = c * 6 + f;
  if (crect[k].z <= 0) return 0;  // no prop in that face
  float4 s = mul(float4(p, 1), cvp[k]);
  if (s.w <= 0) return 0;
  float2 uv = float2(s.x, -s.y) / s.w * 0.5 + 0.5;
  float2 q = crect[k].xy + saturate(uv) * crect[k].zw - 0.5;
  float vz = s.w * cdp[c].z;
  float tx = 1.5 * cdp[c].w * vz, r = vz - lsn.y - tx;
  float2 run = plane_run(n, cvp[k], s, crect[k].zw);
  int2 lo = int2(crect[k].xy), hi = int2(crect[k].xy + crect[k].zw) - 1;
  int sl = (int)ccol[c].w;
  float2 bb = floor(q), fr = q - bb, o0 = -1 - fr;
  float4 wx, wy;
  grid_w(fr, wx, wy);
  float4 vx = float4(0, 1 - fr.x, fr.x, 0), vy = float4(0, 1 - fr.y, fr.y, 0);
  float acc = 0, seen = 0;
  [loop] for (int gy = 0; gy < 4; ++gy)
    [unroll] for (int gx = 0; gx < 4; ++gx) {
      int4 at = int4(clamp(int2(bb) + int2(gx, gy) - 1, lo, hi), sl, 0);
      float rw = vz / max(1 + dot(run, o0 + float2(gx, gy)), 1) - lsn.z - tx;
      float wz = lslin(lcw.Load(at), cdp[c]), open = wz >= rw ? 1.0 : 0.0;
      // A counter between the lamp and a stool (F5.6j2e1): the bake has the counter's shadow only as a soft fade (64
      // units per texel), so cutting the stool's shadow there left its back floating on the floor. Close behind the
      // prop its shadow stays, faded out over the last third; what stands after the prop still cuts it.
      float pc = lslin(lcc.Load(at), cdp[c]);
      float kept = lview.z > 0 && wz < pc - 2 ? saturate(3 - 3 * (vz - pc) / lview.z) : 0;
      acc += (pc < r ? max(open, kept) : 0.0) * wx[gx] * wy[gy];
      seen += open * vx[gx] * vy[gy];
    }
  vis = seen;
  return acc / 16;
}
// A lamp behind the surface at p (n: its normal to the eye, length 0 = unknown) gives it no light, so it takes no
// shadow either: the world layer alone lets shadows through walls thinner than its bias (8 units, D570). The slack
// covers the error of a normal made from screen derivatives.
bool lamp_behind(float3 p, float3 n, float3 lamp) {
  float3 d = lamp - p;
  return dot(d, n) < -(2 + 0.03 * length(d)) * dot(n, n);
}
// Cut rgb at world point p; shmax: the largest shadow (0..1, shadow-only view). more: what lamps under a roof take
// beyond it (F5.6j2e2, D586); deep: their largest shadow.
float3 lamp_cut(float3 p, float3 n, out float shmax, out float3 more, out float deep) {
  float3 cut = 0;
  shmax = 0, more = 0, deep = 0;
  int tiles = (int)lsn.x, cubes = (int)lsn.w;
  [loop] for (int c = 0; c < cubes; ++c) {
    if (cpos[c].w <= 0) continue;
    float fall = saturate(1 - length(p - cpos[c].xyz) * cpos[c].w);
    if (fall <= 0 || lamp_behind(p, n, cpos[c].xyz)) continue;
    float vis;
    float sh = cube_sh(c, p, n, vis);
    [loop] for (int t = 0; t < tiles; ++t)
      if (lcol[t].w == c) sh = max(sh, tile_sh(t, p, n, vis));
    shmax = max(shmax, sh);
    float3 part = ccol[c].rgb * fall * sh;
    cut += part;
    if ((lin.x >> (uint)c) & 1) more += part, deep = max(deep, sh);
  }
  float3 cur = 0;
  float lamp = 0, best = 0, roof = 0;
  [loop] for (int t = 0; t < tiles; ++t) {
    if (lcol[t].w >= 0) continue;
    if (lcol[t].w != lamp) {
      cut += cur, more += cur * roof;
      cur = 0, best = 0, roof = 0, lamp = lcol[t].w;
    }
    float fall = saturate(1 - length(p - lpos[t].xyz) * lpos[t].w);
    if (fall <= 0 || lamp_behind(p, n, lpos[t].xyz)) continue;
    float sh = tile_sh(t, p, n, -1);
    shmax = max(shmax, sh);
    if (sh > best) best = sh, cur = lcol[t].rgb * fall * sh, roof = (lin.y >> (uint)t) & 1;
    if ((lin.y >> (uint)t) & 1) deep = max(deep, sh);
  }
  more = (more + cur * roof) * lstr.x * (lstr.y - 1);
  return (cut + cur) * lstr.x;
}
// Lamp shadows on models (F5.6j2a, D498): a lamp light of a model set names its cube (LampLight d.w = -1 - cube): the
// shadow at the pixel's world point from that cube (props, themselves too) and the character tiles of that lamp.
float lamp_model_sh(int c, float3 wp) {
  if (c < 0 || c >= (int)lsn.w || cpos[c].w <= 0) return 0;
  float vis;
  float sh = cube_sh(c, wp, 0, vis);
  int tiles = (int)lsn.x;
  [loop] for (int t = 0; t < tiles; ++t)
    if (lcol[t].w == c) sh = max(sh, tile_sh(t, wp, 0, vis));
  return sh;
}
)"
    R"(#endif
#ifdef SHADOW
// x: light factor (1 = lit); yzw: shadow-only view color (white; light cyan inside a tile; gray shadow; blue where
// a caster is blocked by a nearer world surface; light yellow facing away from the light).
// info: x caster shadow (characters, props: 0..1), y caster blocked by nearer world, z world surface nearer the sun
// (world sun only, F5.6b2), w N.L.
// vn: smooth vertex normal (world sun, D244; length 0 = none): N.L only, the flat normal still places the lookup.
float4 shadow_eval(float3 wp, float3 vn, out float4 info) {
  float3 dx = ddx(wp), dy = ddy(wp);
  float3 nrm = cross(dx, dy);
  float nl = length(nrm);
  nrm = nl > 1e-12 ? nrm / nl : float3(0, 1, 0);
  if (dot(nrm, scam.xyz - wp) < 0) nrm = -nrm;
  bool wsun_on = wdir.w >= 0;
  float3 ln = nrm;
  if (wsun_on && dot(vn, vn) > 0.25) {
    ln = normalize(vn);
    if (dot(ln, nrm) < 0) ln = -ln;
  }
  float3 L = wsun_on ? wdir.xyz : sl.xyz;
  // Shadow tests and "facing away" use the flat (geometric) normal: a face turned away but lit by its smooth normal
  // would shade itself in the maps (session 5, dark triangles). The smooth normal only shapes the light (info.w).
  float ndl = dot(nrm, L);
  info = float4(0, 0, 0, dot(ln, L));
  float3 rp = wp + nrm * sk.y;
  // Receiver plane gradient from tile 0 (same rotation and scale in every tile): outside any branch.
  float4 s0 = mul(float4(rp, 1), svp[0]);
  float2 tc0 = (float2(s0.x, -s0.y) / max(s0.w, 1e-12) * 0.5 + 0.5) * srect[0].zw;
  float r0 = s0.w * sdp.w;
  float2 tx = ddx(tc0), ty = ddy(tc0);
  float rx = ddx(r0), ry = ddy(r0);
  float det = tx.x * ty.y - tx.y * ty.x;
  float2 grad = abs(det) > 1e-9 ? float2(ty.y * rx - tx.y * ry, tx.x * ry - ty.x * rx) / det : float2(0, 0);
  grad = clamp(grad, -8.0, 8.0);  // grazing angles: at most 8 units per texel
  // Static layer cascades and their receiver plane gradient (cascade 0 texels), outside any branch.
  float4 st0 = static_at(rp, 0), st1 = static_at(rp, 1), st2 = static_at(rp, 2);
  float2 sx0 = ddx(st0.xy), sy0 = ddy(st0.xy);
  float srx = ddx(st0.z), sry = ddy(st0.z);
  float sdet = sx0.x * sy0.y - sx0.y * sy0.x;
  float2 sgrad = abs(sdet) > 1e-9 ? float2(sy0.y * srx - sx0.y * sry, sx0.x * sry - sy0.x * srx) / sdet : float2(0, 0);
  sgrad = clamp(sgrad, -8.0 * static_texel(0), 8.0 * static_texel(0));
  // Facing away (flat normal) = no sun at all (F5.6b2c, D248; core/sun_rule.h facing_vis): the smooth normal of a
  // back face near a ridge points partly at the sun and lit it at full visibility (Island noon: 535 of 954 back-facing
  // terrain triangles), never tested against the world.
  if (ndl <= 0) {
    info.z = 1;
    return float4(1, 1, 1, 0.8);
  }
  // Near edge-on the sun and the shadows cast on the face fade in over N.L 0..0.05 (D292, core/sun_rule.h
  // facing_vis): under a vertical sun a wall's N.L from screen derivatives flips sign pixel by pixel, and shadows
  // were drawn on every other pixel (speckle). Only ~3 deg: a wider per-face fade gave terrain triangles hard edges
  // at sunrise (day_night.md, ShadowNdlFade).
  float face = saturate(ndl / 0.05);
  static const float tw[4] = {1, 3, 3, 1};
  // World sun (F5.6b2, D239): a world surface nearer the sun than the receiver (static world layer, roofs and
  // terrain included) is shade, with the same tent grid and receiver plane as the props.
  float wb = 0;
  if (wsun_on && pdp.x > 0) {
    int c = static_pick(st0, st1, st2);
    float4 at = c == 0 ? st0 : (c == 1 ? st1 : st2);
    if (c >= 0) {
      float4 nx = c == 0 ? st1 : st2;
      float k = static_band(at, nx, c);
      wb = static_world_f(rp, at, c, sgrad);
      if (k > 0) wb = lerp(wb, static_world_f(rp, nx, c + 1, sgrad), k);
    }
  }
  wb = lerp(1, wb, face);
  float a = 0, blocked = 0, inside = 0;
  int count = ((int)sx.z & 2) ? 0 : (int)sdp.z;  // cut bit 2: no tiles (cost test)
  for (int t = 0; t < count; ++t) {
    float4 s = mul(float4(rp, 1), svp[t]);
    if (s.w <= 0) continue;
    float2 uv = float2(s.x, -s.y) / s.w * 0.5 + 0.5;
    if (uv.x < 0 || uv.y < 0 || uv.x > 1 || uv.y > 1) continue;
    inside = 1;
    float2 tc = srect[t].xy + uv * srect[t].zw;
    float r = s.w * sdp.w;
    int2 lo = int2(srect[t].xy), hi = int2(srect[t].xy + srect[t].zw) - 1;
    // Any character texel near? (most pixels stop here)
    float nearest = 1;
    [unroll] for (int y = -1; y <= 1; ++y)
      [unroll] for (int x = -1; x <= 1; ++x)
        nearest = min(nearest, shc.Load(int3(clamp(int2(tc + sl.w + float2(x, y) * sk.z * 1.5), lo, hi), 0)));
    if (nearest >= 1) continue;
    float2 sh = 0;
    [loop] for (int gy = 0; gy < 4; ++gy)
      [loop] for (int gx = 0; gx < 4; ++gx)
        sh += tw[gx] * tw[gy] * scmp(tc, r, grad, (float2(gx, gy) - 1.5) * sk.z, lo, hi);
    sh /= 64.0;
    float edge = saturate(min(min(uv.x, uv.y), min(1 - uv.x, 1 - uv.y)) * 16);
    a = max(a, sh.x * edge);
    blocked = max(blocked, sh.y);
  }
  // Static layer (props): same rule against the cascade's own world layer (roofs included: no prop shadow on a floor
  // under a roof). Receiver plane gradient in cascade 0 texels, scaled for cascade 1 (same orientation).
  if (pdp.x > 0 && !((int)sx.z & 4)) {  // cut bit 4: no props (cost test)
    int c = static_pick(st0, st1, st2);
    float4 at = c == 0 ? st0 : (c == 1 ? st1 : st2);
    float4 nx = c == 0 ? st1 : st2;
    float k = c >= 0 ? static_band(at, nx, c) : 0;
    bool here = c >= 0 && static_any(at.xy, c, false), there = k > 0 && static_any(nx.xy, c + 1, false);
    bool old_here = c >= 0 && static_old(c), old_there = k > 0 && static_old(c + 1);
    if (here || there || old_here || old_there) {
      float2 sh = c >= 0 ? static_props_f(rp, at, c, sgrad, here) : 0;
      if (k > 0) sh = lerp(sh, static_props_f(rp, nx, c + 1, sgrad, there), k);
      a = max(a, sh.x);
      blocked = max(blocked, sh.y);
      if (here || there || any(sh > 0)) inside = 1;  // not every pixel of a fading cascade (view tint, F5.5e)
    }
  }
  if (sx.w > 0) a *= saturate(ndl * sx.w);
  a *= face;
  blocked *= face;
  info = float4(a, blocked, wb, dot(ln, L));
  float3 base = inside > 0 ? float3(0.9, 1, 1) : float3(1, 1, 1);
  float3 view = lerp(base, float3(0.55, 0.7, 1), blocked) * (1 - 0.85 * a);
  // World sun: blocked casters and world surfaces nearer the sun are shade too (blue-gray in the view).
  if (wsun_on) view = lerp(base, float3(0.35, 0.45, 0.7), max(blocked, wb)) * (1 - 0.85 * a);
  view = lerp(float3(1, 1, 0.8), view, face);  // near edge-on: toward the facing-away yellow (D292), no speckle
  return float4(1 - sk.x * a, view);
}
#endif
)"
    R"(#ifdef CHAR
// World shadows on characters (F5.3c2, D183-D184; core/sun_rule.h sun_share/char_shade): the vertex diffuse is the
// engine's model light with the sun fully visible, the specular RGB the sun's share of it. Where the uncut world
// layer (roofs included) is nearer the light than the pixel, that share is taken away: the engine's own shade color.
// Same tiles, depth rule and 4x4 tent grid as the floors. Characters shade characters (F5.5, D185, D202): a texel
// of the character layer nearer the light than the pixel blocks the sun too, the pixel's own character included
// (self-shadow). Pixels outside every tile stay lit.
// Static layer shade of cascade c at a for a model pixel (props block; the world layer only outside every tile).
float static_char_sh(float4 at, int c, float in_tile, bool od) {
  static const float tw[4] = {1, 3, 3, 1};
  float tx = static_texel(c);
  float rng = static_rng_o(c, od), r = at.z - (sk.w + 1.5 * tx);
  float acc = 0;
  [loop] for (int gy = 0; gy < 4; ++gy)
    [loop] for (int gx = 0; gx < 4; ++gx) {
      float2 p = at.xy + (float2(gx, gy) - 1.5) * sk.z - 0.5;
      float2 b = floor(p), f = p - b;
      float v = 0;
      [unroll] for (int k = 0; k < 4; ++k) {
        int2 d = int2(k & 1, k >> 1);
        int2 q = int2(b) + d;
        float wf = ld_w(q, c, od) * rng, pr = ld_p(q, c, od) * rng, w = in_tile > 0 ? 1e30 : wf;
        bool lit = !roof_rule() || wf >= pr - (sk.w + 1.5 * tx);  // D496
        v += (((pr < r && lit) || w < r) ? 1.0 : 0.0) * (d.x ? f.x : 1 - f.x) * (d.y ? f.y : 1 - f.y);
      }
      acc += tw[gx] * tw[gy] * v;
    }
  return acc / 64.0;
}
float static_char_f(float3 p, float4 at, int c, float in_tile) {
  float v = static_char_sh(at, c, in_tile, false) * static_fade(at, c);
  if (static_old(c)) {
    float4 ao = static_at_old(p);
    if (ao.w > 0) v = lerp(v, static_char_sh(ao, c, in_tile, true) * static_fade(ao, c), ofd.y);
  }
  return v;
}
float char_lit(float3 wp) {
  if ((int)sx.z & 1) return 1;  // cut bit 1: models unshaded (cost test)
  float3 rp = wp + sl.xyz * sk.y;  // moved toward the light: the ground at the feet does not shade them
  static const float tw[4] = {1, 3, 3, 1};
  float sh = 0, in_tile = 0;
  int count = (int)sdp.z;
  for (int t = 0; t < count; ++t) {
    float4 s = mul(float4(rp, 1), svp[t]);
    if (s.w <= 0) continue;
    float2 uv = float2(s.x, -s.y) / s.w * 0.5 + 0.5;
    if (uv.x < 0 || uv.y < 0 || uv.x > 1 || uv.y > 1) continue;
    float2 tc = srect[t].xy + uv * srect[t].zw;
    float r = s.w * sdp.w - sk.w;
    int2 lo = int2(srect[t].xy), hi = int2(srect[t].xy + srect[t].zw) - 1;
    float acc = 0;
    [loop] for (int gy = 0; gy < 4; ++gy)
      [loop] for (int gx = 0; gx < 4; ++gx) {
        float2 p = tc + (float2(gx, gy) - 1.5) * sk.z - 0.5;
        float2 b = floor(p), f = p - b;
        float v = 0;
        [unroll] for (int k = 0; k < 4; ++k) {
          int2 d = int2(k & 1, k >> 1);
          float w = slin(shu.Load(int3(clamp(int2(b) + d, lo, hi), 0)));
          float c = sx.x > 0 ? slin(shc.Load(int3(clamp(int2(b + sl.w) + d, lo, hi), 0))) : 1e30;
          bool lit = !roof_rule() || w >= c - sk.w;  // D496: a roofed caster casts no sun shadow
          v += ((w < r || (c < r && lit)) ? 1.0 : 0.0) * (d.x ? f.x : 1 - f.x) * (d.y ? f.y : 1 - f.y);
        }
        acc += tw[gx] * tw[gy] * v;
      }
    float edge = saturate(min(min(uv.x, uv.y), min(1 - uv.x, 1 - uv.y)) * 16);
    sh = max(sh, acc / 64.0 * edge);
    in_tile = 1;
  }
  // Static layer (F5.5, D203): props block the sun; outside every tile its world layer does too (inside one, the
  // tile's finer uncut layer already did).
  if (pdp.x > 0) {
    float4 a0 = static_at(rp, 0), a1 = static_at(rp, 1), a2 = static_at(rp, 2);
    int c = static_pick(a0, a1, a2);
    if (c >= 0) {
      float4 at = c == 0 ? a0 : (c == 1 ? a1 : a2), nx = c == 0 ? a1 : a2;
      float k = static_band(at, nx, c);
      float s = static_char_f(rp, at, c, in_tile);
      if (k > 0) s = lerp(s, static_char_f(rp, nx, c + 1, in_tile), k);
      sh = max(sh, s);
    }
  }
  return 1 - sh;
}
#endif
)"
    R"(#ifdef WATER
// Water reflection; core/water_reflect.h is the reference. Two ways to get the mirrored scene, mixed the same way
// (water_planar): the mirror image drawn by the client (F5.7d2), or a screen-space march (F5.5ib3d, ssr_march) in the
// frame copy made at the first water draw (wcol: image, wz: raw screen z; target size) with a mirror image of the sky
// alone behind it.
Texture2D wcol : register(t9);
Texture2D<float> wz : register(t10);
cbuffer WTC : register(b2) {
  row_major float4x4 wview;  // world -> view
  float4 wpr;   // p11, p22, p31, p32
  float4 wpz;   // z = wpz.x + wpz.y * rhw (P33/P34, P43/P34); P34; plane y
  float4 wvp;   // viewport center x, y, half width, half height (logical pixels)
  float4 wbox;  // viewport x0, y0, x1, y1 (logical): the march stays inside
  float4 wsc;   // logical pixel -> copy texel x, y; copy size w, h
  float4 weye;  // eye xyz; w strength
  float4 wopt;  // x f0, z 1 = Fresnel on, w 1 = planar mode (F5.7d2), 0 = screen-space march (F5.5ib3d)
  float4 wclr;  // see-through (F5.7b2a): x clear share, y depth (world units), z 1 = depth view (debug), w 1 = opaque
                // water drawn late (F5.7b2b): the game's alpha is 1
  float4 wmir;  // x 1 = mirror image bound (wmi), y, z its size in texels, w 1 = it holds the sky alone
  float4 wlift; // under-water lift (F5.7b2c): x strength (0 = off), y luminance limit (0..1), z water color gain
                // (0 = as drawn)
  float4 wfog;  // fogged bottom: x 1 = this frame's world draws had distance fog, y start, z end (world units)
  float4 wfogc; // its color
  float4 wv0;   // waves (F5.7f1, D370): x slope strength (0 = off), y reflection bend (logical px), z shade, w highlight
  float4 wv1;   // x base size (world units), y fade distance (world units), z highlight sharpness
  float4 wlo0;  // layer uv offsets (core::water_wave::layer_offset): layers 0, 1 (u, v)
  float4 wlo1;  // layers 2, 3
  float4 wsl;   // xyz toward the sun, w sun strength for the highlight (0 = no sun: indoors)
  float4 wshore; // shore fade (D380): x depth (world units) over which the water fades in, 0 = off
  float4 wrn0;  // rain drops (F5.7f2; core::water_rain): x density (0 = off), y time (s), z strength, w cell
  float4 wrn1;  // x life (s), y ring speed (units/s), z crest half-width, w view distance (rings gone there)
  float4 wrb;   // rain volume: world x min, z min, x max, z max
  float4 wv2;   // F5.7g: x relief share, y height tint, z sky glints, w 1 = two-sided shade and broad sun lobe
  float4 wv3;   // fine ripples: x slope strength, y sky share of tilted slopes (0 = Schlick power 5, 1 = power 3);
                // z light cell (world units, 0 = per pixel), w 1 = crisp cells (like point-sampled texels)
  float4 wlo2;  // uv offsets of the two fine layers
  float4 wavg;  // the water texture's mean color, w share of it in place of the texture (F5.7g)
  float4 wlamp;       // x lamps in use (a world without sun, D451), y their strength, z wet sheen in the water's own color,
                      // w share of the world's distance fog on the water (D454)
  float4 wlp[16];     // lamps: world position, radius
  float4 wlc[16];     // color 0..1
};
Texture2D<float4> wwv : register(t14);  // wave map (core::water_wave): slopes xy / 3, height z / 0.2 (tiles)
SamplerState wws : register(s2);         // wrap, anisotropic, mips
// Wave normal (F5.7f1; core::water_wave kLayers): the slope map in four layers of different size, direction and
// speed; their slopes add (heights add) and the normal is (-sx, 1, -sz). Far away the mips average the slopes and the
// strength fades over wv1.y units: the water flattens instead of shimmering.
static float2 wgx, wgy;  // the pixel's world footprint (x, z), at least one light cell: the waves keep no finer detail
float2 wave_slope(float3 wp) {
  const float4 L[4] = {float4(1.0, 0.0, 1.0, 0), float4(0.53, 37.0, 0.8, 0), float4(0.29, -52.0, 0.6, 0),
                       float4(0.17, 101.0, 0.45, 0)};
  const float2 off[4] = {wlo0.xy, wlo0.zw, wlo1.xy, wlo1.zw};
  float2 g = 0;
  [unroll] for (int i = 0; i < 4; ++i) {
    float a = radians(L[i].y), cs = cos(a), sn = sin(a);
    float2 q = float2(wp.x * cs + wp.z * sn, -wp.x * sn + wp.z * cs) / (wv1.x * L[i].x);
    float2 gx = float2(wgx.x * cs + wgx.y * sn, -wgx.x * sn + wgx.y * cs) / (wv1.x * L[i].x);
    float2 gy = float2(wgy.x * cs + wgy.y * sn, -wgy.x * sn + wgy.y * cs) / (wv1.x * L[i].x);
    float2 d = wwv.SampleGrad(wws, q - off[i], gx, gy).xy * 3.0;  // kRange
    g += L[i].z * float2(d.x * cs - d.y * sn, d.x * sn + d.y * cs);
  }
  g *= wv0.x;
  if (wv3.x > 0 && weye.y > wpz.w) {  // fine ripples (F5.7g), seen from above: core::water_wave kFine
    const float4 F[2] = {float4(0.12, 23.0, 1.0, 0), float4(0.067, -71.0, 0.8, 0)};
    const float2 fo[2] = {wlo2.xy, wlo2.zw};
    [unroll] for (int j = 0; j < 2; ++j) {
      float a = radians(F[j].y), cs = cos(a), sn = sin(a);
      float2 q = float2(wp.x * cs + wp.z * sn, -wp.x * sn + wp.z * cs) / (wv1.x * F[j].x);
      float2 gx = float2(wgx.x * cs + wgx.y * sn, -wgx.x * sn + wgx.y * cs) / (wv1.x * F[j].x);
      float2 gy = float2(wgy.x * cs + wgy.y * sn, -wgy.x * sn + wgy.y * cs) / (wv1.x * F[j].x);
      float2 d = wwv.SampleGrad(wws, q - fo[j], gx, gy).xy * 3.0;
      g += wv3.x * F[j].z * float2(d.x * cs - d.y * sn, d.x * sn + d.y * cs);
    }
  }
  float fade = 1 / (1 + length(wp - weye.xyz) / max(wv1.y, 1));
  return g * fade;
}
// Wave height (F5.7g, world units; x) and its typical size (y) at a world point, from the three large layers.
float2 wave_height(float2 xz, float fp, float fade) {
  const float4 L[3] = {float4(1.0, 0.0, 1.0, 0), float4(0.53, 37.0, 0.8, 0), float4(0.29, -52.0, 0.6, 0)};
  const float2 off[3] = {wlo0.xy, wlo0.zw, wlo1.xy};
  float h = 0;
  [unroll] for (int i = 0; i < 3; ++i) {
    float a = radians(L[i].y), cs = cos(a), sn = sin(a), sz = wv1.x * L[i].x;
    float2 q = float2(xz.x * cs + xz.y * sn, -xz.x * sn + xz.y * cs) / sz;
    h += L[i].z * sz * 0.2 * wwv.SampleLevel(wws, q - off[i], log2(max(fp * 256 / sz, 1))).z;  // kHeightRange
  }
  return float2(h * wv0.x * fade, 0.034 * wv1.x * wv0.x * fade);
}
// Relief (F5.7g, D444): the world offset at which the view ray meets the wave surface over / under the flat plane
// (fixed-point steps; the ray's slant is capped so that steep grazing views stay stable).
float2 wave_relief(float3 wp, float fp) {
  if (wv2.x <= 0 || wv0.x <= 0) return 0;
  float3 V = weye.xyz - float3(wp.x, wpz.w, wp.z);
  float len = length(V);
  if (V.y <= 0 || !(len > 0)) return 0;
  V /= len;
  float2 s = V.xz / max(V.y, 0.4) * wv2.x;
  float fade = 1 / (1 + len / max(wv1.y, 1));
  float2 o = 0;
  [loop] for (int n = 0; n < 5; ++n) o = lerp(o, s * wave_height(wp.xz + o, fp, fade).x, 0.65);
  return o;
}
// Rain drops (F5.7f2, D372; mirrors core::water_rain: hash, drop_at, radial_slope, slope_at): per layer the pixel's
// own cell may hold one drop per life slot; its ring's radial slope. Faded out inside 150 units of the rain volume's
// edge, toward the view distance, and where a pixel spans more than the crest (fp: world units per pixel) so far
// rings do not shimmer.
uint rhash(int x, int z, uint k) {
  uint h = asuint(x) * 0x8da6b343u ^ asuint(z) * 0xd8163841u ^ k * 0xcb1ab31fu;
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  h ^= h >> 16;
  return h;
}
float ru01(uint h) { return float(h & 0xffffffu) / 16777216.0; }
float2 rain_slope(float3 wp, float fp) {
  float2 e = min(wp.xz - wrb.xy, wrb.zw - wp.xz);
  float f = saturate(min(e.x, e.y) / 150.0);
  f *= saturate((wrn1.w - length(wp - weye.xyz)) / max(wrn1.w * 0.3, 1));
  f *= saturate(2 - fp / max(wrn1.z, 0.1));
  float2 g = 0;
  if (f <= 0) return g;
  [unroll] for (int l = 0; l < 3; ++l) {
    float2 o = wrn0.w * float2(0.37, 0.61) * l;
    int2 c = int2(floor((wp.xz - o) / wrn0.w));
    uint L = uint(l);
    float ph = ru01(rhash(c.x, c.y, L * 3u + 1u)) * wrn1.x;
    float s = floor((wrn0.y + ph) / wrn1.x);
    float age = (wrn0.y + ph) - s * wrn1.x;
    uint slot = asuint(int(s));
    if (ru01(rhash(c.x, c.y, slot * 8u + L)) >= wrn0.x) continue;
    float2 ctr = (float2(c) + 0.3 + 0.4 * float2(ru01(rhash(c.x, c.y, slot * 8u + L + 4u)),
                                                 ru01(rhash(c.y, c.x, slot * 8u + L + 4u)))) * wrn0.w + o;
    float2 d = wp.xz - ctr;
    float dist = length(d);
    if (dist < 1e-4) continue;
    float r = wrn1.z + wrn1.y * age;
    float g1 = (dist - r) / wrn1.z, g2 = (dist - 0.55 * r) / wrn1.z;
    float fa = 1 - age / wrn1.x;
    fa = fa <= 0 ? 0 : fa * fa;
    float sl = -2 * g1 * exp(-g1 * g1) - 0.5 * 2 * g2 * exp(-g2 * g2);
    g += (wrn0.z * fa * sl / 0.8577638) * d / dist;
  }
  return g * f;
}
// The water's normal: waves and rain drops add their slopes (heights add); flat when both are off.
bool wbent() { return wv0.x > 0 || wrn0.x > 0; }
float3 wave_normal(float3 wp, float fp) {
  float2 g = 0;
  if (wv0.x > 0) g += wave_slope(wp);
  if (wrn0.x > 0) g += rain_slope(wp, fp);
  return normalize(float3(-g.x, 1, -g.y));
}
// Light on the waves (F5.7f1): the water's own color shaded by the wave's slope toward the sun (volume), then the sun's
// highlight laid over it (premultiplied "over": opaque where it is bright).
// F5.7g (wv2.w): slopes toward the sun brighten as those away darken, crests are lighter than troughs (seen from
// every angle), the slopes that face the eye carry a soft sky light wherever the camera looks, and the sun has a
// broad lobe under its sharp one. Indoors (no sun) the glow has the water's own color.
float4 wave_over(float4 c, float m, float3 col) {
  float a2 = m + (1 - m) * c.a;
  if (a2 > 1e-6) c.rgb = (m * col + (1 - m) * c.a * c.rgb) / a2;
  c.a = a2;
  return c;
}
// x gain on the water's color, y sky glint, z sun highlight at one point of the water.
float3 wave_terms(float3 wp, float fp, out float3 wn, out float3 lamps) {
  wn = wave_normal(wp, fp);
  lamps = 0;
  float3 Ls = wsl.w > 0 ? wsl.xyz : normalize(float3(0.4, 0.8, 0.4));
  float3 V = weye.xyz - float3(wp.x, wpz.w, wp.z);
  float len = max(length(V), 1e-3);
  V /= len;
  float r = clamp(dot(wn, Ls) / max(Ls.y, 0.3), 0.3, 1.9);
  float tint = 0;
  if (wv0.x > 0 && wv2.y > 0) {
    float2 h = wave_height(wp.xz, fp, 1 / (1 + len / max(wv1.y, 1)));
    tint = clamp(h.x / max(h.y, 1e-3), -2, 2) * wv2.y / (1 + pow(len / 1200, 2));  // far: the tile would show
  }
  float3 o = float3(lerp(1, r, wv0.z) * (1 + tint), 0, 0);
  float3 Hg = normalize(float3(0, 1, 0) + float3(V.x, 0, V.z) / max(length(V.xz), 0.3) * 0.3);
  float gd = saturate(dot(wn, Hg));
  if (wlamp.z > 0) {  // no sun: the lamps shine on the waves (as far as 4 radii and 1500 units), and a wet sheen
    float3 P = float3(wp.x, wpz.w, wp.z);
    [loop] for (int i = 0; i < int(wlamp.x); ++i) {
      float3 L = wlp[i].xyz - P;
      float d = max(length(L), 1e-3);
      float reach = saturate(1 - d / (4 * wlp[i].w + 1500));
      if (L.y <= 0 || reach <= 0) continue;
      float s = saturate(dot(wn, normalize(L / d + V)));
      lamps += wlc[i].rgb * ((pow(s, 160) + 0.25 * pow(s, 24)) * reach * reach * wlamp.y);
    }
    o.y = saturate((0.7 * pow(gd, 60) + pow(gd, 320)) * wlamp.z);
    o.x = lerp(1, o.x, 0.6);  // less shade: alone it looked like shadows passing over
    return o;
  }
  o.y = saturate(pow(gd, 320) * wv2.z * wsl.w);  // small crisp points: a broad lobe looked like jelly (play test)
  if (wsl.w <= 0 || wv0.w <= 0) return o;
  float nh = saturate(dot(wn, normalize(Ls + V)));
  o.z = saturate((pow(nh, wv1.z) + 0.3 * pow(nh, max(wv1.z / 7, 1))) * wv0.w * wsl.w * saturate(Ls.y * 4));
  return o;
}
// The light on a world grid of wv3.z units, bilinear between its points: the water has the detail of a texture with
// texels that size, like the surfaces around it. Where a pixel covers more than a cell, per pixel as before.
// n: the normal of the cells (the reflection's facing).
float3 wave_grid(float3 wp, float fp, out float3 n, out float3 lamps) {
  float3 o;
  float cell = wv3.z;
  float far1 = cell > 0 ? saturate(fp / cell - 0.5) : 1;
  [branch] if (far1 < 1) {
    float2 q = wp.xz / cell - 0.5, q0 = floor(q), f = q - q0;
    if (wv3.w > 0) {  // crisp: the blend between two cells is one pixel wide
      float2 w = max(abs(ddx(wp.xz)) + abs(ddy(wp.xz)), 1e-4) / cell;
      f = saturate((f - 0.5) / min(w, 1) + 0.5);
    }
    float3 t[4], m[4], l[4];
    [unroll] for (int i = 0; i < 4; ++i) {
      float2 p = (q0 + float2(i & 1, i >> 1) + 0.5) * cell;
      t[i] = wave_terms(float3(p.x, wp.y, p.y), max(fp, cell), m[i], l[i]);
    }
    n = lerp(lerp(m[0], m[1], f.x), lerp(m[2], m[3], f.x), f.y);
    o = lerp(lerp(t[0], t[1], f.x), lerp(t[2], t[3], f.x), f.y);
    lamps = lerp(lerp(l[0], l[1], f.x), lerp(l[2], l[3], f.x), f.y);
    if (far1 > 0) {
      float3 nf, lf;
      o = lerp(o, wave_terms(wp, fp, nf, lf), far1);
      lamps = lerp(lamps, lf, far1);
      n = lerp(n, nf, far1);
    }
    n = normalize(n);
  } else {
    o = wave_terms(wp, fp, n, lamps);
  }
  return o;
}
float4 wave_light2(float4 c, float3 o, float3 lamps, float3 own) {
  c.rgb = saturate(c.rgb * o.x);
  if (wlamp.z > 0) {
    c = wave_over(c, o.y, saturate(own * 2.2 + 0.04));
    float m = saturate(max(lamps.r, max(lamps.g, lamps.b)));
    return m > 0.002 ? wave_over(c, m, saturate(lamps / m)) : c;
  }
  c = wave_over(c, o.y, float3(0.66, 0.74, 0.82));
  return wave_over(c, o.z, float3(1, 0.96, 0.88));
}
float4 wave_light(float4 c, float3 wn, float3 wp) {
  if (!wbent()) return c;
  float3 Ls = wsl.w > 0 ? wsl.xyz : normalize(float3(0.4, 0.8, 0.4));
  float r = dot(wn, Ls) / max(Ls.y, 0.3);
  c.rgb *= lerp(1, saturate(r), wv0.z);
  if (wsl.w <= 0 || wv0.w <= 0) return c;
  float3 V = normalize(weye.xyz - float3(wp.x, wpz.w, wp.z));
  float3 H = normalize(Ls + V);
  float sp = pow(saturate(dot(wn, H)), wv1.z) * wv0.w * wsl.w * saturate(Ls.y * 4);
  float m = saturate(sp);
  float a2 = m + (1 - m) * c.a;
  if (a2 > 1e-6) c.rgb = (m * 1.0 + (1 - m) * c.a * c.rgb) / a2;
  c.a = a2;
  return c;
}
)"
    R"(Texture2D wmi : register(t11);  // mirror image (F5.7d2): the scene from the camera mirrored in the water plane
bool wproj(float3 q, out float2 s, out float zv) {
  float3 v = mul(float4(q, 1), wview).xyz;
  float w = v.z * wpz.z;
  s = 0;
  zv = v.z;
  if (!(w > 0)) return false;
  s = float2(wvp.x + (v.x * wpr.x + v.z * wpr.z) / w * wvp.z, wvp.y - (v.y * wpr.y + v.z * wpr.w) / w * wvp.w);
  return all(s >= wbox.xy) && all(s < wbox.zw);
}
float wscene(float2 s, out bool clear) {
  int2 t = clamp(int2(s * wsc.xy), int2(0, 0), int2(wsc.zw) - 1);
  float z = wz.Load(int3(t, 0));
  clear = z >= 1.0;
  float rhw = (z - wpz.x) / wpz.y;
  return clear ? 1e30 : 1.0 / rhw;
}
float wedge(float2 s) {
  float2 a = min(s - wbox.xy, wbox.zw - s);
  return saturate(min(a.x, a.y) / 24.0);
}
// core::water_reflect march: the hit's screen point (hs) and its share; 0 = none. fs = where the ray leaves the screen,
// edge = over a pixel of the scene.
float ssr_march(float3 p, float3 d, out float2 hs, out float2 fs, out bool edge) {
  hs = fs = 0;
  edge = false;
  float2 s0, s1;
  float z0, z1;
  wproj(p, s0, z0);
  float dvz = mul(float4(d, 0), wview).z;
  float T = 200000.0;
  if (dvz < 0) T = min(T, max(z0 - 4.0, 0) / -dvz);
  if (!(z0 > 0) || T <= 0) return 0;
  wproj(p + d * T, s1, z1);
  if (!(z1 > 0)) return 0;
  float2 ds = s1 - s0;
  float2 lim = ds > 0 ? wbox.zw - 0.5 - s0 : wbox.xy + 0.5 - s0;
  float te = 1;
  if (ds.x != 0) te = min(te, lim.x / ds.x);
  if (ds.y != 0) te = min(te, lim.y / ds.y);
  if (!(te > 0)) return 0;
  float k0 = 1 / z0, dk = 1 / z1 - k0;
  bool clear;
  fs = s0 + ds * te;
  wscene(fs, clear);
  edge = te < 1 && !clear;
  float lo = 0, pz = z0;
  [loop] for (int n = 1; n <= 64; ++n) {
    float u = n / 64.0, t = te * u * (0.3 + 0.7 * u);
    float rz = 1 / (k0 + dk * t), sz = wscene(s0 + ds * t, clear);
    if (!clear && sz < rz && sz > min(pz, rz) - max(24.0, 0.03 * rz)) {
      float a = lo, b = t;
      [loop] for (int r = 0; r < 6; ++r) {
        float m = 0.5 * (a + b);
        bool mc;
        float ms = wscene(s0 + ds * m, mc);
        if (!mc && ms < 1 / (k0 + dk * m)) b = m;
        else a = m;
      }
      hs = s0 + ds * b;
      return wedge(hs);
    }
    lo = t, pz = rz;
  }
  if (te >= 1 && clear) {
    hs = s1;
    return wedge(hs);
  }
  return 0;
}
float3 wcol_at(float2 s) {
  s = clamp(s, wbox.xy + 0.5, wbox.zw - 0.5);
  return wcol.Load(int3(clamp(int2(s * wsc.xy), int2(0, 0), int2(wsc.zw) - 1), 0)).rgb;
}
// See-through (F5.7b2a, D312, D317; core::water_reflect path_through / see_through): the water crossed from the
// pixel's surface point to the bottom in the Z copy (the water writes no Z) sets the alpha, never above the game's
// (D319, clear_alpha); no bottom = the game's alpha. The bottom is read at the pixel itself (F5.7d2c): the rebuilt
// point projected again landed up to ~1.6 pixels up-left at scale 3.2 and read the rail in front of the water there
// (path 0: a light line right of and under every rail). A Z copy clearly in front of the water point is not this
// pixel's bottom (an edge): the game's alpha.
float4 water_clear(float4 c, float3 wp, float2 px) {
  if (wclr.w > 0) c.a = 1;
  float ga = c.a;
  if (wlift.z > 0) c.rgb = min(c.rgb * wlift.z, 1);  // the water's own color brighter (F5.7b2c, user: ocean too dark)
  if (wclr.x <= 0 && wclr.z <= 0) return c;
  if (weye.y <= wpz.w) return c;  // eye under the water plane: the game's alpha
  float3 p = float3(wp.x, wpz.w, wp.z);
  float2 s;
  float zv;
  if (!wproj(p, s, zv)) return c;
  bool clear;
  float zb = wscene(px / wsc.xy, clear);
  if (!clear && zb < zv * 0.98) return c;
  float path = clear ? 1e30 : (zb > zv ? length(p - weye.xyz) * (zb - zv) / zv : 0);
  if (wclr.z > 0) return float4(saturate(path / max(wclr.y, 1)).xxx, 1);
  float u = 1 - saturate(path / max(wclr.y, 1e-3));
  c.a = min(c.a, 1 - wclr.x * u * u);
  // Under-water lift (F5.7b2c, D359; core::water_reflect lift_bottom): a dark bottom seen through is lifted toward
  // the water's hue. Fogged bottom (core::water_reflect unfog_bottom): the game draws its water without fog, the
  // bottom got the distance fog (whitish band at shallow edges in fog): the fog is taken off the bottom, and where it
  // is nearly all fog the water keeps the game's alpha. The bottom is the frame copy at this pixel, so the water is
  // composed here and drawn opaque.
  bool fogged = wfog.x > 0;
  if ((wlift.x > 0 || fogged) && !clear && c.a < 0.999) {
    float3 b = wcol.Load(int3(clamp(int2(px), int2(0, 0), int2(wsc.zw) - 1), 0)).rgb;
    if (fogged) {
      float db = length(p - weye.xyz) * zb / max(zv, 1e-3);  // eye to the bottom along the view ray
      float f = saturate((wfog.z - db) / max(wfog.z - wfog.y, 1e-3));
      b = saturate((b - (1 - f) * wfogc.rgb) / max(f, 0.05));
      c.a = lerp(ga, c.a, smoothstep(0.05, 0.35, f));
    }
    float w = saturate(wlift.x * (1 - dot(b, float3(0.299, 0.587, 0.114)) / max(wlift.y, 1e-3)));
    float3 hue = c.rgb / max(max(c.r, c.g), max(c.b, 1e-3));
    float3 lb = min(b + w * (b + hue * 0.12), 1);
    c = float4(c.rgb * c.a + lb * (1 - c.a), 1);
  }
  return c;
}
// Shore fade (D380; core::water_reflect shore_fade): the bottom seen at this pixel (Z copy) lies `depth` under the
// water plane; the whole water (color, reflection, highlight) fades out toward depth 0, so the edge blends into the
// terrain. No bottom (sky), the eye under the plane or something in front of the water at this pixel: no fade.
float water_shore(float3 wp, float2 px) {
  if (wshore.x <= 0 || wclr.z > 0) return 1;
  float3 p = float3(wp.x, wpz.w, wp.z);
  if (weye.y <= wpz.w) return 1;
  float2 s;
  float zv;
  if (!wproj(p, s, zv)) return 1;
  bool clear;
  float zb = wscene(px / wsc.xy, clear);
  if (clear || zb < zv * 0.98) return 1;
  float by = weye.y + (p.y - weye.y) * zb / max(zv, 1e-3);  // world y of the bottom along the view ray
  return smoothstep(0, wshore.x, wpz.w - by);
}
// Planar reflection (F5.7d2, D328-D337; core::water_reflect mirror_uv / planar_mix): the mirror image at the pixel,
// flipped top to bottom (bilinear), weighted by strength x Schlick Fresnel (50% at grazing view by default, D329)
// and mixed with the see-through so that the screen gets f x reflection + (1 - f) x (water over its bottom).
// Sky image (F5.5ib3d): texels no sky was drawn to keep the clear color (1, 0, 1) / 255 and count as no reflection.
float4 wmi_at(int2 t) {
  float3 c = wmi.Load(int3(clamp(t, int2(0, 0), int2(wmir.yz) - 1), 0)).rgb;
  return wmir.w > 0 && all(abs(c * 255 - float3(1, 0, 1)) < 0.5) ? 0 : float4(c, 1);
}
float4 wmi_sample(float2 s) {  // rgb, share of the texels that hold an image
  float2 uv = float2((s.x - wbox.x) / (wbox.z - wbox.x), 1 - (s.y - wbox.y) / (wbox.w - wbox.y));
  float2 t = uv * wmir.yz - 0.5;
  float2 t0 = floor(t), fr = t - t0;
  int2 i0 = int2(t0);
  float4 r = lerp(lerp(wmi_at(i0), wmi_at(i0 + int2(1, 0)), fr.x),
                  lerp(wmi_at(i0 + int2(0, 1)), wmi_at(i0 + int2(1, 1)), fr.x), fr.y);
  if (r.a > 0) r.rgb /= r.a;
  return r;
}
// The mirrored scene by the march, and how much of it is known. d: view ray (unit); off: bend by the waves (logical px).
float4 ssr_scene(float3 p, float3 d, float2 px, float2 off) {
  float2 hs, fs;
  bool edge;
  float conf = ssr_march(p, float3(d.x, -d.y, d.z), hs, fs, edge);
  // Fallback: a ray that leaves the screen over the scene takes the colors there (a wall goes on above the screen),
  // blurred along the border; any other takes the sky image.
  float4 back = 0;
  if (edge) {
    float2 a = abs(fs.x - wbox.x) < 1 || abs(fs.x - wbox.z) < 1 ? float2(0, 5) : float2(5, 0);
    [unroll] for (int i = -2; i <= 2; ++i) back.rgb += wcol_at(fs + a * i + float2(off.x, 0)) * 0.2;
    back.a = 1;
  } else if (wmir.x > 0) {
    back = wmi_sample(px + off);
  }
  if (conf <= 0) return back;
  float3 c = wcol_at(hs + float2(off.x, -off.y));  // the mirrored image is upside down: so is the bend
  float a = conf + (1 - conf) * back.a;
  return float4((c * conf + back.rgb * (1 - conf) * back.a) / a, a);
}
float4 water_planar(float4 c, float3 wp, float2 px, float3 wn, float3 wf) {  // wf: the normal of the facing
  if ((wmir.x <= 0 && wopt.w > 0) || weye.w <= 0 || wclr.z > 0) return c;
  float3 p = float3(wp.x, wpz.w, wp.z);
  float3 d = p - weye.xyz;
  float len = length(d);
  if (!(len > 0)) return c;
  if (-d.y <= 0) return c;  // eye under the water plane
  d /= len;
  // Fresnel by the wave normal (D379): each facet reflects by its own facing, which gives the waves their relief (the
  // flat-water weight, D378, looked flat and left the game's texture plain).
  float cosv = saturate(dot(-d, wf));
  float k = 1 - saturate(cosv);
  float f = saturate(weye.w * (wopt.z > 0 ? wopt.x + (1 - wopt.x) * k * k * k * lerp(k * k, 1, weye.y > wpz.w ? wv3.y : 0) : 1));
  if (f <= 0.002) return c;
  float2 off = 0;
  if (wbent()) {  // waves and drops bend the mirror image (F5.7f1): view-space tilt of the normal, in logical pixels
    float3 vn = mul(float4(wn - float3(0, 1, 0), 0), wview).xyz;  // the tilt only: flat water moves nothing
    off = float2(vn.x, -vn.z) * wv0.y;
  }
  float4 refl;
  [branch] if (wopt.w > 0) refl = wmi_sample(px / wsc.xy + off);
  else refl = ssr_scene(p, d, px / wsc.xy, off);
  f *= refl.a;
  float a2 = 1 - (1 - c.a) * (1 - f);
  if (a2 > 1e-6) c.rgb = (f * refl.rgb + (1 - f) * c.a * c.rgb) / a2;
  c.a = a2;
  return c;
}
#endif
)"
    R"(#ifdef LAMP
// Map lamps per pixel on models (F5.6d2, D391-D393; core/lamp_light.h is the reference): the vertex diffuse is the
// engine's base light (grid / sun x object color + add); the lights the engine picked for the model are added here
// from the interpolated model-space position and normal, then the soft knee. Set rows: h0 object color, count; h1
// knee, atten, scale, mode (0 engine: model direction, 1 - d^2/r^2; 1 soft: pixel direction, 1 / (1 + atten q),
// window (1 - q^2)^2).
struct LampLight { float4 p; float4 c; float4 d; };  // pos, 1/r^2; color 0..255, r^2; direction
struct LampSet { float4 h0; float4 h1; LampLight l[8]; };
StructuredBuffer<LampSet> lamps : register(t15);
// Shadow-only view of the lamp light on a model (F5.6j2c), brightness 0..255: x from lamps with a cube, y the part of x
// their shadows take, z from lamps without a cube (never shadowed).
static float3 g_lamp_parts = 0;
float lamp_knee(float v, float knee) {
  if (knee >= 255) return min(v, 255);
  if (v <= knee) return v;
  float room = 255 - knee;
  return knee + room * (1 - exp(-(v - knee) / room));
}
float3 lamp_light(float3 base, float3 p, float3 nin, float setf, float3 wp) {
  LampSet s = lamps[(uint)setf];
  float nl = length(nin);
  float3 n = nl > 1e-6 ? nin / nl : nin;
  float3 sum = 0;
  int count = (int)s.h0.w;
  [loop] for (int k = 0; k < count && k < 8; ++k) {
    LampLight l = s.l[k];
    float3 d = p - l.p.xyz;
    float d2 = dot(d, d);
    if (d2 >= l.c.w) continue;
    float f;
    if (s.h1.w < 0.5) {
      float ndl = dot(l.d.xyz, n);
      if (ndl <= 0) continue;
      f = (1 - l.p.w * d2) * ndl;
    } else {
      float len = sqrt(d2);
      if (len <= 1e-6) continue;
      float ndl = -dot(d, n) / len;
      if (ndl <= 0) continue;
      float q = d2 * l.p.w, w = 1 - q * q, at = l.d.w > 0 ? l.d.w - 1 : s.h1.y;
      f = ndl / (1 + at * q) * (w * w) * s.h1.z;
    }
    float lum = dot(l.c.rgb * s.h0.rgb, float3(0.299, 0.587, 0.114)) * f;
    if (l.d.w < -0.5) {  // lamp shadow (F5.6j2a)
      float sh = lamp_model_sh((int)(-l.d.w + 0.5) - 1, wp);
      g_lamp_parts.xy += float2(lum, lum * sh);
      f *= 1 - sh;
    } else {
      g_lamp_parts.z += lum;
    }
    sum += l.c.rgb * f;
  }
  float3 t = base * 255 + sum * s.h0.rgb;
  return float3(lamp_knee(t.r, s.h1.x), lamp_knee(t.g, s.h1.x), lamp_knee(t.b, s.h1.x)) / 255;
}
#endif
)"
    R"(#ifdef A2C
// MSAA with the alpha test on (D75): the test is made at every sample position (stage-0 texel looked up there
// with the pixel's gradients), so cut-out edges are smooth and keep the shape the test gives at pixel centers.
// The color is the center's, or the first passing sample's when the center fails (no transparent-texel color).
float4 ps(VO i, out uint cov : SV_Coverage) : SV_Target {
#else
float4 ps(VO i) : SV_Target {
#endif
  if (mclip.x > 0 && i.world.y < mclip.y) discard;  // planar reflection: nothing under the water plane (F5.7d1)
  float4 diff = i.diffuse, spec = i.specular;
  float3 vn = 0;
#if defined(SHADOW) && !defined(CHAR)
  if (flt.y == 2) {  // world sun smooth normal in the specular RGB (D244); not a color
    vn = spec.rgb * 2 - 1;
    spec.rgb = 0;
  }
#endif
#ifdef CHAR
  float cl = char_lit(i.world);
  diff.rgb = max(diff.rgb - spec.rgb * (1 - cl), 0);
  // Ground factor only on marked pixels (receiver vertices carry a share >= 1, D211): unmarked vertices of the same
  // draw (another model batched with it) keep their color.
  if (sx.y > 0 && any(spec.rgb > 0)) diff.rgb = min(diff.rgb, i.diffuse.rgb * (1 - sk.x * (1 - cl)));
  spec.rgb = 0;
#endif
#ifdef LAMP
  if (i.lset >= 0 && i.lw > 0) diff.rgb = lerp(diff.rgb, lamp_light(diff.rgb, i.lpos, i.lnrm, i.lset, i.world), saturate(i.lw));
#endif
  float2 uv0 = cop[0].w == 0 ? i.tex.xy : i.tex.zw;
  float2 fw0 = fwidth(uv0);
#ifdef WATER
  // Relief: the waves and the water's own texture are read where the view ray meets the wave surface.
  float wfp = length(fwidth(i.world.xz));
  float3 wpr3 = i.world;
  {
    float2 wo = wave_relief(i.world, wfp);
    float2 jx = ddx(i.world.xz), jy = ddy(i.world.xz), ux = ddx(uv0), uy = ddy(uv0);
    float det = jx.x * jy.y - jy.x * jx.y;
    if (any(wo != 0) && abs(det) > 1e-9) {
      float2 sp = float2(wo.x * jy.y - jy.x * wo.y, jx.x * wo.y - wo.x * jx.y) / det;
      uv0 += ux * sp.x + uy * sp.y;
      wpr3.xz += wo;
    }
  }
#endif
  float4 t = float4(1, 1, 1, 1), t1 = float4(1, 1, 1, 1);
  if (cop[0].x != 1) {
    if (aop[0].w) t = flt.x != 0 ? tex0_2d(uv0, fw0) : tex0.Sample(smp0, uv0);
    if (cop[1].x != 1 && aop[1].w) t1 = tex1.Sample(smp1, cop[1].w == 0 ? i.tex.xy : i.tex.zw);
  }
#ifdef WATER
  t.rgb = lerp(t.rgb, wavg.rgb, wavg.w);
#endif
  float4 cur = combine(t, t1, diff, spec);
#ifdef A2C
  float2 gx = ddx(uv0), gy = ddy(uv0);
  uint n = GetRenderTargetSampleCount();
  bool center = alpha_ok(cur.a);
  float4 first = cur;
  uint mask = 0;
  for (uint k = 0; k < n; ++k) {
    float2 p = GetRenderTargetSamplePosition(k);
    float4 ts = t;
    if (cop[0].x != 1 && aop[0].w) ts = tex0.SampleGrad(smp0, uv0 + gx * p.x + gy * p.y, gx, gy);
    float4 cs = combine(ts, t1, diff, spec);
    if (alpha_ok(cs.a)) {
      if (mask == 0 && !center) first = cs;
      mask |= 1u << k;
    }
  }
  if (mask == 0) discard;
  cov = mask;
  if (!center) cur = first;
#else
  if (!alpha_ok(cur.a)) discard;
#endif
#if defined(SHADOW) && !defined(CHAR)
  // The baked light before any shade (lamp shadows, F5.6j2a): light pass = the pixel; one pass = stage 1's lightmap or
  // the vertex color.
  float3 lm0 = flt.w > 1.5 ? (cop[1].x != 1 ? t1.rgb : diff.rgb) : cur.rgb;
  float lsh = 0;
  float3 lgn = cross(ddx(i.world), ddy(i.world));
  float lgl = length(lgn);
  lgn = lgl > 1e-12 ? lgn / lgl : 0;
  if (dot(lgn, scam.xyz - i.world) < 0) lgn = -lgn;
  float3 lcut = 0, lmore = 0;
  float ldeep = 0;
  [branch] if (lsn.x > 0 || lsn.w > 0) lcut = lamp_cut(i.world, lgn, lsh, lmore, ldeep);
  float4 info;
  float4 se = shadow_eval(i.world, vn, info);
  if (scam.w > 0) {
    cur.rgb = se.yzw;
  } else if (wdir.w >= 0) {
    // World sun (F5.6b2; core/sun_rule.h world_pixel): flt.w 1 = light pass (the pixel is the baked light), 2 =
    // one-pass surface (texture x vertex light: the sun is added under the texture).
    float vis = 1 - max(info.x, max(info.y, info.z));
    float3 sun = wsun.rgb * max(info.w, 0) * vis;
    float3 lit = flt.w > 1.5 ? saturate(cur.rgb * wsun.w + t.rgb * sun) : saturate(cur.rgb * wsun.w + sun);
    cur.rgb = lerp(cur.rgb * se.x, lit, wdir.w);
  } else if (bfl.w > 0) {
    // Baked-sun map (F5.5f, D300): the lightmap holds the sun (clipped at 31) over the map's ambient floor (its baked
    // shade). A caster's shadow brings the baked light down to that floor, the tone of the baked shade, instead of a
    // fixed strength. A caster behind a world surface (info.y) makes no shadow: rooms are lit by their lamps above the
    // floor, and trees shaded them through the roof (F5.6g, D347). lm: the baked light (light pass: the pixel; one
    // pass: stage 1's lightmap, or the vertex color on surfaces lit per vertex).
    float3 lm = flt.w > 1.5 ? (cop[1].x != 1 ? t1.rgb : diff.rgb) : cur.rgb;
    float3 f = saturate(bfl.rgb / max(lm, 1.0 / 255.0));
    cur.rgb *= lerp(1, f, saturate(info.x));
  } else {
    cur.rgb *= se.x;
  }
  if (lsn.x > 0 || lsn.w > 0) {
    if (scam.w > 0) cur.rgb = lerp(cur.rgb, float3(0.55, 0.2, 0.75), lsh);  // shadow-only view: lamp shadow purple
    else {
      // One factor for all three channels (F5.6j2a play test): near a lamp the lightmap is clipped at 31 in red and
      // green, so taking the warm lamp per channel left blue shadows; the brightness taken stays the lamp's share.
      static const float3 kLuma = float3(0.299, 0.587, 0.114);
      // Never under the map's ambient (F5.6j2c, D300's floor): where the bake already keeps the lamp out (its own
      // shadow under a table) the share was taken twice and the floor went black.
      float3 amb = bfl.w > 0 ? min(lm0, bfl.rgb) : 0;
      float lum = max(dot(lm0, kLuma), 1.0 / 255.0);
      float exact = saturate(dot(max(lm0 - lcut, amb), kLuma) / lum);
      // Lamps under a roof (F5.6j2e2, D586): a stronger shadow that may go some way under the ambient, or it does not
      // show where the ambient is most of the light; it never leaves less than lstr.w unless the exact one does.
      float strong = saturate(dot(max(lm0 - lcut - lmore, amb * lerp(1, lstr.z, ldeep)), kLuma) / lum);
      cur.rgb *= min(exact, max(strong, lstr.w));
    }
  }
#endif
  // Party light (F5.6d3; core/party_light.h at_point): world light pass (the pixel is the light) or one-pass surface
  // (added under the texture); facing from the world position's screen derivatives (sign-free: |n . l|).
  float3 pn = cross(ddy(i.world), ddx(i.world));
  if (plk.x > 0) {
    float3 d = i.world - plp.xyz;
    float d2 = dot(d, d), q = d2 * plp.w;
    if (q < 1) {
      float w = 1 - q * q;
      float f = w * w / (1 + plc.w * q);
      float nl = length(pn), dl = sqrt(d2);
      float ndl = nl > 1e-6 && dl > 1e-3 ? abs(dot(pn, d)) / (nl * dl) : 1;
      float3 L = plc.rgb * (f * (1 + (ndl - 1) * plk.y));
      cur.rgb = plk.x > 1.5 ? saturate(cur.rgb + t.rgb * L) : saturate(cur.rgb + L);
    }
  }
#ifdef CHAR
  // Shadow-only view: pixels with a sun share in orange (dark = shade); a batch's other models keep their color.
  if (scam.w > 0 && any(i.specular.rgb > 0)) cur.rgb = lerp(float3(0.45, 0.2, 0.1), float3(1, 0.8, 0.55), cl);
#endif
#ifdef LAMP
  // Shadow-only view (F5.6j2c): dark gray = little lamp light here, white = lit by lamps with a cube, purple = their
  // shadow, green = lit by a lamp without a cube.
  if (lview.x > 0 && !any(i.specular.rgb > 0)) {
    float all = g_lamp_parts.x + g_lamp_parts.z;
    float3 vc = float3(1, 1, 1) * (g_lamp_parts.x - g_lamp_parts.y) + float3(0.55, 0.2, 0.75) * g_lamp_parts.y +
                float3(0.2, 0.8, 0.2) * g_lamp_parts.z;
    cur.rgb = lerp(float3(0.25, 0.25, 0.25), vc / max(all, 1e-3), saturate(all / 40));
  }
#endif
#ifdef WATER
  wgx = ddx(wpr3.xz), wgy = ddy(wpr3.xz);
  if (wv3.z > 0 && weye.y > wpz.w) {
    wgx = length(wgx) < wv3.z ? float2(wv3.z, 0) : wgx;
    wgy = length(wgy) < wv3.z ? float2(0, wv3.z) : wgy;
  }
  float3 wn = wave_normal(wpr3, wfp);
  float3 wown = cur.rgb;
  // Far away one pixel spans hundreds of units of sea: shores and see-through mean nothing there. Where the seabed
  // rises to the surface at the horizon they drew dark dashes in the last row (D456): the game's water instead.
  // Counted per pixel of the game's 800x600 image (wsc.xy = the scale), so every resolution gives the same picture.
  float wstep = max(length(ddx(i.world.xz)) * wsc.x, length(ddy(i.world.xz)) * wsc.y);
  float wspan = weye.y > wpz.w && wclr.z <= 0 ? smoothstep(150, 450, wstep) : 0;
  float4 wstock = float4(wlift.z > 0 ? min(cur.rgb * wlift.z, 1) : cur.rgb, wclr.w > 0 ? 1 : cur.a);
  cur = lerp(water_clear(cur, i.world, i.pos.xy), wstock, wspan);
  bool wnew = wbent() && wv2.w > 0 && weye.y > wpz.w;
  float3 wf = wn, wo3 = 0, wll = 0;
  if (wnew) wo3 = wave_grid(wpr3, wfp, wf, wll);
  cur = water_planar(cur, i.world, i.pos.xy, wn, wf);
  if (wnew) cur = wave_light2(cur, wo3, wll, wown);
  else cur = wave_light(cur, wn, i.world);  // also with the eye under the surface
  cur.a *= lerp(water_shore(i.world, i.pos.xy), 1, wspan);
  if (wlamp.w > 0 && wfog.x > 0 && fog.x == 0 && weye.y > wpz.w) {
    float hz = saturate((distance(i.world, weye.xyz) - wfog.y) / max(wfog.z - wfog.y, 1)) * wlamp.w;
    cur.rgb = lerp(cur.rgb, wfogc.rgb, hz);
    cur.a = lerp(cur.a, 1, hz);
  }
#endif
  if (flt.w == -1) cur.rgb = 1;
  if (flt.w == -2) cur.rgb = 0.8;
  if (fog.x != 0) {
    float fd = fog.x == 3 ? distance(i.world, feye.xyz) : i.depth;
    float f = fog.x == 1 ? spec.a : saturate((fog.z - fd) / max(fog.z - fog.y, 1e-6));
    cur.rgb = lerp(fogcolor.rgb, cur.rgb, f);
  }
  if (flt.z > 0) {
    // World grid (D105): a line every flt.z units on each axis, about 1.5 pixels wide; x red, y green, z blue.
    float3 g = i.world / flt.z;
    float3 d = abs(frac(g + 0.5) - 0.5) / max(fwidth(g), 1e-6);
    float3 on = 1.0 - saturate(d / 1.5);
    float a = max(on.x, max(on.y, on.z));
    if (a > 0) cur.rgb = lerp(cur.rgb, saturate(float3(on.x, on.y, on.z) * 1.5), 0.75 * a);
  }
  return cur;
}
)";

}  // namespace ddraw11
