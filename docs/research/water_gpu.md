# Water mirror on the GPU (F5.7h)

Subsystem: drawing the planar water reflection (F5.7d2, effects.md) ourselves from data kept on the GPU, instead of the
engine's RenderCamera from the mirrored camera (D517-D520; parent: effects.md "Planar reflection"). Meters:
`water_mirror:` exit lines (pass ms, our draw path, visible-leaf rebuilds, RenderCamera; model calls with
`[Debug] WaterMirrorCensus=2`), `mirror_census:` lines (`WaterMirrorCensus=1`: mirror draws by d3d.ren call sites, FVF,
textures, blend, our ms and engine ms before each group).

Status: partial (cost split; world vertices = engine, F5.7h2a1; world drawn by us, WARP equal, F5.7h2a2; slower per polygon, F5.7h2a2b; props data, F5.7h2b1; props drawn by us into side images within D531, F5.7h2b2a, lamp term F5.7h2b2b; in place of the engine, pass 1.735 -> 1.192 ms, F5.7h2b3).

## Cost of the engine mirror pass
- Save AguaFonte (bootcamp fountain), ourswide settings, mirror 100%, 1600 passes: 1.75-1.80 ms per pass, 951.6 draws,
  11094 vertices; our draw path 0.41-0.43 ms, engine 1.32-1.37 ms; visible-leaf rebuilds (two per pass) 0.015 ms;
  RenderCamera 1.72-1.73 ms (runs re/captures/ab/f57h_cost, f57h_cost2, build 6b2c4b63, 2026-12-23)
- Our layer is ~24% of the pass: making our per-draw path cheaper cannot remove the cost; the engine's CPU work is the
  cost (same runs, 2026-12-23)
- Every mirror draw is pre-transformed (FVF 0x1c4 / 0x2c4, XYZRHW): the engine transforms and clips the mirror scene's
  vertices on the CPU (census, run f57h_census, 2026-12-23)
- Draw groups per pass, engine ms before the group + our ms (WaterMirrorCensus=1, run f57h_census2, 2026-12-23):
  d3d.ren+685a2 (world polygons, FVF 2c4, lightmap + texture) 392.8 draws, 0.226 + 0.122 ms;
  d3d.ren+261ac (one-pass object polygons, FVF 1c4, 2 stages) 394.3 draws, 0.075 + 0.050 ms;
  d3d.ren+82863 (model triangle lists, 8 groups) ~110 draws, ~0.74 + ~0.22 ms;
  d3d.ren+16a70 (3 draws, first of the pass) 0.183 ms before; translucent sprites 59ed9 / 57a4a 32 draws, 0.06 ms
- Model draw calls in the pass (d3d.ren+74010, class rule sun_rule::is_character): props 123.0 per pass in 0.940 ms,
  characters 21.0 per pass in 0.001 ms (none drawn there); props are ~54% of the pass at the fountain (run
  f57h_models, WaterMirrorCensus=2, 2026-12-23)
- Consequence: drawing only the world on the GPU (D518) removes at most ~0.8 ms of 1.75 at the fountain (world,
  one-pass objects, sky, sprites); props need the GPU path too for most of the gain (same runs, 2026-12-23)
- ? The play figure 2.63 ms / 1573 draws (PerformanceHorrivel, performance.md) has another split; not measured

## What we already hold for the world
- World polygons, planes and vertices read at each world load (`world_geo`), drawn by our pipeline as a depth-only
  world layer for sun shadows (sun_lighting.md)
- Per polygon lightmap frame and page texels = the GPU pages, 8438 of 8438 on Vacas (`world_lm`, world_light.md F5.6a)
- `0x10066bc0` | world polygon draw (one polygon per call, poly in EDI; ends in DrawPrimitive fan FVF 2c4 returning to
  0x100685a2): vertices -> screen on the CPU, binds the lightmap (FUN_1001f8c0(poly, 0), else FUN_10061470) and the
  color texture, scales u, v by the texture record (decompile d3d.ren, 2026-12-23)
- `0x10007660` | polygon vertex list: poly+0x54 inline (count word +0x50), or the clipped list at +0x4c (count +0x52)
  when DAT_10094f88 != 0 (decompile, 2026-12-23)
- Polygon vertex record = 6 dwords: pointer to the world position (x, y, z), u, v, lightmap u, v; `0x100668f0` copies
  them into the 10-float TL vertex (x y z rhw diffuse specular u0 v0 u1 v1, diffuse 0xffffffff) (decompile, 2026-12-23)
- `0x10066980` | other lightmap path: lightmap u, v rebuilt from the position minus poly+0x34..0x3c along the two
  vectors of the callback at poly+0x28 vtable[0], / RenderStruct+0x100, + offsets, x DAT_1009694c / DAT_10096950
  (decompile, 2026-12-23)
- Color texture of a world polygon: poly+0x28 -> surface; surface+0x30 = SharedTexture; SharedTexture+0x0c = list of
  d3d.ren texture records (next at [0xc], stage word +0x42); record[3] = the IDirectDrawSurface7 (ours); record[1],
  record[2] = u, v scale; SetTexture = device vtable +0x8c (decompile, 2026-12-23)
- ? A record is made on first bind (FUN_1001f700): a polygon the engine never drew has no texture of ours yet; a GPU
  path must fall back or make it
- Consequence: positions, u, v, lightmap u, v and the texture surface of every world polygon can be read from the
  engine's own structures at load; no software transform is needed on our side

## World polygon vertices rebuilt = the engine's (F5.7h2a1, meter `mirror_gpu`)
- `0x10066bc0` is cdecl with the polygon at [esp+4] (read as [ebp+8]), not EDI as the decompile shows; keeps ebx, esi,
  edi; first bytes 55 8b ec b8 40 1b 00 00 (disassembly, 2026-12-23)
- Lightmap u, v: polygon +0x2c = 0 -> the corner record's own dwords 3, 4 as they are (0x100668f0); +0x2c != 0 and
  bound, not clipped -> 0x10066ab0: ((A . (p - O)) / grid + 0.5) x 0x1009694c / 0x10096950, A, B from the surface
  vtable[0] (thiscall, callee pops 8), adds 0.5 at 0x100b4214 / 0x100b421c (disassembly + file read, 2026-12-23)
- At the fountain every mirror world polygon has +0x2c = 0 (624000 of 624000 draws) (run f57h2a_geo2, 2026-12-23)
- The engine's screen mapping fills [0, size - 0.1] of the viewport (x error = x x 0.1 / 1067, y = y x 0.1 / 600
  with the full size); with size - 0.1 the error is <= 0.0041 px (runs f57h2a_geo1, f57h2a_geo2, 2026-12-23)
- Rebuilt from corner records (position, u, v x the color texture record scale, lightmap u, v) and the draw's
  VIEW/PROJ/viewport: 587200 polygon draws compared, worst xy 0.0041 px, z 3e-6, rhw 4.9e-6 relative, u/v and
  lightmap u/v exact (0); no polygon without a texture record; bound texture = the record's surface in every draw
  (run f57h2a_geo2, AguaFonte, 1600 passes, build 6b2c524e, 2026-12-23)
- Per pass: 417 polygon calls, 404 draws (13 culled whole), 14 clipped to fewer/more corners, 23 clipped with the same
  corner count (a corner outside the view; huge error if compared), 529 other mirror draws (models, sky, sprites)
  (same run)
- Consequence: the world part of the mirror needs no engine transform: positions, texture and lightmap coordinates
  and the texture surface come from the polygon data; what is left is drawing them (state per polygon: texture,
  lightmap page) on the GPU, F5.7h2a2

## World drawn by us in the mirror pass (F5.7h2a2, meter `mirror_gpu`)
- Lightmap of a world polygon with +0x2c = 0: `0x10061470` binds polygon +0x44 (its lightmap page record, placed at
  CreateContext, world_light.md) -> page +0x1c (IDirectDrawSurface7) on the lightmap stage (0x10095b3c); +0x44 = 0 ->
  the polygon goes to `0x10009d50` instead of the draw; page +0x20 = 0 -> nothing bound (the stage keeps what it had)
  (decompile d3d.ren, 2026-12-23)
- Polygon +0x2c != 0: `0x1001f8c0`(poly, 0) writes its lightmap into a scratch surface per draw (`0x10061190` slot by
  size, `0x1005e770` texels), page bind as the fallback; not used at the fountain (+0x2c = 0 on every draw, F5.7h2a1)
  (decompile, 2026-12-23)
- The renderer maps the client's pre-transformed 3D from [0, size - 0.1] with +0.5 px, or with edge fill (more than
  one sample per logical pixel) offset 0 and stretched to the full size (F3.5b); a world-space draw needs the same
  mapping to land on the same pixels: without it 421 of 6443 pixels took the neighbour texel (point sampling) and 151
  edge pixels differed (ddraw11_tests mirror sides, 2026-12-23)
- With that mapping, a 2-texture polygon (texture x lightmap, point) drawn as the client's pre-transformed vertices and
  as world positions through VIEW/PROJECTION gives the same image: 0 pixels differ at scale 1 / no MSAA and scale 1.5
  / MSAA 4, the cut under the water plane in both (ddraw11_tests mirror sides, WARP, 2026-12-23)
- In game, save AguaFonte, mirror 100%, 1600 passes, 24 image pairs of 2560x1440: covered by both 25754160 px, engine
  only 6984 (0.027%), ours only 120; largest channel difference mean 0.020, over 2 31944 (0.12%), over 8 19272
  (0.075%), over 32 3576 (0.014%), max 96; 646400 polygons redrawn, 0 failed, 0 without a texture record (run
  f57h2a2_img1, build 6b2c5a48, 2026-12-23)
- The differing pixels are lone pixels along polygon edges (seams), not areas: edge rasterization of corners 0.004 px
  apart, plus the engine's clipped polygons (crop of the diff image, same run, 2026-12-23)
- Engine mirror world vertices: diffuse 0xffffffff on all 3100800; specular never 0xff000000 (first 0xc4b35089); ours
  with specular 0xff000000 still matches within the numbers above (same run, 2026-12-23)
- ? Our cost per polygon vs the engine's is not measured: in this meter the engine's call time holds the vertex
  check of F5.7h2a1 (VirtualQuery per corner) and ours holds two side-target switches per polygon (per call: engine
  + check 0.0369 ms, ours 0.0149 ms; mirror pass 24.3 ms with the meter); measured when ours replaces the engine's
  draw (F5.7h2a2b)
- Consequence: the world part of the mirror can be drawn by us from the polygon data with the same pixels as the
  engine's draws except edge pixels; what is left is skipping the engine's world draws and measuring the gain

## World drawn by us in place of the engine's (F5.7h2a2b, `mirror_world:` lines)
- Texture bind of `0x10066bc0` (disassembly 0x100683b7-0x10068527): SharedTexture +0x30 = word 0x10093b60; record
  of the stage (0x10095b40) from SharedTexture +0x0c; already bound (0x10096964[stage]) -> only the dirty reset
  (record word +0x44: surface SetLOD(0), vtable +0xbc); else bound[record +0x42] = record, LRU move to the tail of
  0x10096914 once per frame (word +0x14 vs 0x10094198, bytes record[4] added to [0x10094fd0]+0x48), SetTexture(stage,
  record[3]), SetRenderState(0x18 ALPHAREF, word +0x16) when not 0, count 0x10094070, scale pair 0x10096944 + stage
  x 8 = record[1], [2], dirty reset; u, v scaled by the stage 0 pair; then DrawPrimitive fan 0x2c4, count 0x1009414c
  (disassembly d3d.ren, 2026-12-23)
- `0x10066b90` -> `0x1003f6d0`: transform + clip only; the engine never culls back faces here; a polygon fully outside
  returns before any bind (decompile, 2026-12-23)
- Replaced in game, save AguaFonte, mirror 100%, 1600 passes x 2 runs each: 667200 of 667200 polygons drawn by us,
  0 left to the engine; draws per pass 951.8 -> 964.8 (the 13 polygons the engine culls whole are drawn and clipped by
  the GPU) (runs f57h2a2b_off3/on3/off4/on4, build 6b2c673c, 2026-12-23)
- Per call: engine 0.532-0.551 us (its transform + binds + our draw path for its pre-transformed draw), ours
  0.814-0.948 us (binds + world-space draw through our path); per pass the engine's world polygon draws cost
  417 x 0.54 us = 0.22 ms of 2.04-2.08 ms; mirror pass on 2.17-2.59 ms vs off 2.04-2.08 ms (same runs, 2026-12-23)
- Game shots on vs off differ like two off runs (8.9-9.4% px over 8 vs 9.0%: waves and animation move between runs);
  no still A/B possible with this save (same runs, 2026-12-23)
- Consequence: the engine's world polygon draw is cheap (0.22 ms per pass at the fountain); drawing the world one
  polygon at a time ourselves is slower, not faster; the mirror pass cost lies elsewhere (props 0.94 ms, F5.7h1).
  A gain from the world needs the whole pass's world in few draws from GPU-kept buffers, bounded by ~0.2 ms

## Props in the mirror pass (F5.7h2b1, meter `mirror_props`)
- Save AguaFonte, ourswide, mirror 100%, 1600 passes: per pass 123 prop model draws (1.02-1.03 ms) and 21 characters
  (0.002 ms); 81 props make no light call (not drawn, ~0.02 ms together); 42 props make 74 light calls (4954
  vertices, 0.32 ms), all at LOD 0 (runs re/captures/ab/f57h2b1_props1, _props2, build 6b2c767f, 2026-12-23)
- The mirror pass runs before the game view of the same frame: the game-view pose kept for a prop is always one frame
  old (age 1: 65598 of 65598 kept poses); world nodes from the mirror's own SetupTransforms vs that pose: all within
  0.001 (max 0.00098, float noise) (same runs, 2026-12-23)
- One prop per pass is drawn only in the mirror: no game-view pose, its piece not among kept pieces (1602 calls)
  (same runs, 2026-12-23)
- Light-call colors (diffuse + specular after our relight) in the mirror vs the game view: same frame 7849600 of
  7849600 vertices equal; frame before 99.96% equal (46 of 116798 calls differ, max byte 145) (same runs, 2026-12-23)
- 51 of 74 light calls per pass carry a per-pixel lamp set (F5.6d2): a GPU prop draw must carry the lamp term too
  (same runs, 2026-12-23)
- Prop draws: 115 per pass, all non-indexed triangle lists, FVF 0x1c4 (pre-transformed), D3D cull none, one texture
  on stage 0, none on stage 1; 39 per pass blended SRCALPHA / INVSRCALPHA with Z write off, 14 with alpha test
  (same runs, 2026-12-23)
- Every draw holds fewer vertices than 3 x the piece's triangles (183992 of 183992): the engine drops back faces (and
  off-screen ones) in software, as in the tiles (gpu_tiles.md) (run f57h2b1_props2, 2026-12-23)
- The engine lights several pieces, then draws them in several smaller draws: 32 of 74 light calls per pass are
  followed by another light call before any draw; the first draw after a call always had the same texture for that
  piece (40 pieces, 0 changes in 1600 passes) (run f57h2b1_props2, 2026-12-23)
- Our draw path is 0.23 ms of the props' 1.03 ms; the engine's CPU (transform, clip, cull, light) is the rest
  (same runs, 2026-12-23)
- Consequence: 41 of 42 drawn props per pass (1.01 of 1.03 ms) can be drawn from data the game view kept one frame
  before (pose, pieces, colors); the gain is ~1.0 ms CPU per pass minus our GPU draw of ~74 pieces (D536: continue
  with F5.7h2b2)
- ? The texture of a piece in the model/object data (skin list, index per piece) is not read yet: h2b2 needs it or a
  texture taken from the game view's draws
- ? Draw order: translucent props are drawn inside their own model draw (no deferred sort seen); whether the engine
  sorts objects before the pass is not measured

## Props drawn by us into side images (F5.7h2b2a, `mirror_props` sides)
- Model draw `0x1003cff4`: SetupVerts (`0x1003d3e0`) lights every piece first, then the emit loop walks the model's
  pieces in order; a piece whose bit is set in object +0x1f8 is skipped (in the light loop too); skin index = model
  piece +0x24; when it changes, `0x1002d2c0`(ctx, skin) binds object +0x198 + skin x 4 (SharedTexture, at most 6 skins)
  and writes ctx +0x318 = skin, then `0x1002dbe0` sets states; each emit ends with its own draw (decompile d3d.ren,
  2026-12-24)
- Consequence: the "first draw after a light call" of F5.7h2b1 belongs to the last-lit piece only; the texture and
  states of a piece are those of its skin: kept per (object, skin index) from the game view's draws (ctx +0x318 at
  the draw) (same decompile, 2026-12-24)
- u/v of a prop draw vertex (`0x10037f90`, FVF 0x1c4): u = corner u + [0x100972f0], v = corner v + [0x100972f4] (the
  addresses are fadd operands at +0x0b and +0x14 of the function); corner u/v at triangle +8 + 8 k (disassembly,
  2026-12-24)
- Draw vertex specular alpha (vertex fog) = ctx +0x490 per draw; RGB carried from the light output by our emit
  wrappers (sun_lighting.md) (decompile, 2026-12-24)
- WARP: a skinned piece (2 nodes, colors per source vertex, u/v per corner + adds, blend state of its own, GPU cull
  CCW) drawn from GPU-kept buffers = the same triangles pre-transformed as the engine keeps them (clockwise on
  screen): worst channel difference 1 (scale 1) / 0 (scale 1.5 MSAA 4), 0 one-sided pixels; a released texture is
  refused (ddraw11_tests mirror skin, 2026-12-24)
- In game, save AguaFonte, ourswide 2560x1440, mirror 100%, per-pixel lamps off (D543), ~1000 passes: per pass 39
  props drawn by us (69 pieces, 114 engine draws replaced), 84 left to the engine (123166 without a game-view pose,
  i.e. not drawn in the game view, mostly props the mirror does not draw either; 3004 a piece skin without a kept
  state); every prop we drew had an engine draw; 30 pieces made, 0 bad, 0 refused (runs re/captures/ab/
  f57h2b2a_cull1c, _cull1d, build 6b2d2e52+, 2026-12-24)
- Cull back (D3DCULL_CCW, `[Debug] MirrorPropsCull=1`): side images 6, covered both 3996660 px, engine only 0.0025%,
  ours only 0.0011%, over 8 0.0151% of covered (D531 limit 0.2%), max 139; the over-8 pixels are lone (0 with 3 or
  more over-8 neighbours, 142 of 189 next to an uncovered pixel): edges. Cull front: over 8 12.5%, ours only 0.056%
  (wrong faces) (runs f57h2b2a_cull1d, _cull2c, shots kept in the run folders, 2026-12-24)
- Mirror draws vs the game view's kept skin state (172722 draws): texture 0 differ, states 0 differ, specular alpha
  differs in 82613 (the per-camera ctx +0x490 fog alpha; the mirror draw's alpha = its ctx +0x490 in all), yet the
  images agree within the numbers above with the game view's alpha (same runs, 2026-12-24)
- u/v adds [0x100972f0]/[0x100972f4] were 0, 0 in every draw of ours (same runs, 2026-12-24)
- ? Why 3 pieces per pass have no kept skin state (game-view draw not FVF 0x1c4 or before the light call): h2b3
- ? Cost of our draw per piece not measured yet (meter draws both sides): h2b3
- Lamp term (F5.7h2b2b): the game view's per-pixel lamp set of each lit piece (core/lamp_light.h Set, this frame's
  table row) is kept with its colors and added again to the mirror frame's table at our draw; the side vertex is the
  source vertex's model-space position (+8) and normal (+0x14) per corner, the set index in the vertex constants.
  WARP: lamp-lit skinned piece = the same triangles pre-transformed with side vertices: worst 0, the lamp brightens
  2888 / 6429 px (ddraw11_tests mirror skin lamps, 2026-12-24)
- In game, AguaFonte, LampPixel 1: 69 of 69 our pieces per pass carried a kept lamp set; side images 8: over 8
  0.0151% of covered, engine only 0.0024%, ours only 0.0011%; where the lamps change the engine's side image vs lamps
  off (1761 px, mean 22 levels) ours vs engine mean 0.10, 4 px over 8 (runs f57h2b2b_lamp1 vs f57h2b2a_cull1d,
  build 6b2d325c, 2026-12-24)

## Props drawn by us in place of the engine's (F5.7h2b3, `[Render] WaterMirrorProps`)
- A prop with all its kept data (pose age 1, colors and lamp set per piece, skin state with a live texture) is drawn
  by us into the mirror image at the engine's model draw call (same order), whose call is then skipped; every render
  state and stage 0-1 texture stage state of the kept game-view draw is used (WARP: client with another texture,
  blend and color op: ours = engine, worst 1, client states back) (ddraw11_tests mirror skin, 2026-12-24)
- Save AguaFonte, ourswide, mirror 100%, 1502 passes (runs re/captures/ab/f57h2b3_on0 / _on1, build after 6b2d325c,
  2026-12-24): mirror pass 1.735 -> 1.192 ms (engine and the rest 1.329 -> 0.984, our draw path 0.406 -> 0.209);
  draws per pass 951.7 -> 838.3, vertices 11095 -> 3346; 39 props per pass ours (58576 of 184746 model draws asked,
  the rest 123166 without a game-view pose and 3004 without a skin state), 0 drawn in part, 0 refused, 0 dead
  textures; ours 0.0067 ms per object; GPU frame p50 6.83 -> 6.92 ms, frames >= 8 ms 542 -> 224
- Game shot at frame 1500 on vs off: 9.0% px over 8, two engine-only runs 8.5% (waves, animation): within run noise;
  the reflection looks the same (shots, same runs, 2026-12-24)

## Few large draws (F5.5ib3b1, meter `mirror_flush`)
- The polygon walk (end of `0x1007f0c0`) does not draw opaque polygons: it queues each one in a list per color texture, by the function
  pointers at 0x10095288..0x10095294 (set by `0x1000b490`) (decompile + disassembly, 2026-12-27)
- `0x10023580` queues one-pass polygons (list head 0x100958b4, SharedTexture +0x20), `0x1006c4a0` lightmapped ones (0x100958b8,
  SharedTexture +0x1c); texture node: [0] SharedTexture, [1] first polygon node, [2] next (same, 2026-12-27)
- Polygon node: [0] polygon, [4] clip mask, [5] next; new nodes go to the front (same, 2026-12-27)
- `0x1000c7c4` draws the queues: lightmapped `0x1006bc50` (-> `0x10066bc0`), then one-pass `0x10026500` (-> `0x100241f0`, site 261ac)
  (same, 2026-12-27)
- Consequence: opaque polygons are already sorted by texture, not by depth: their order carries no meaning except for equal depths
- One-pass vertex: position, u/v x texture scale, color = corner bytes +0x14..+0x16 through the tables 0x100957b0 / 56b0 / 55b0, alpha
  0x10094150; polygon +0x2c = a list of dynamic lights added to the colors on the CPU (decompile `0x100241f4`, 2026-12-27)
- Translucent fans (site 59ed9): `0x10058140` walks a world tree by the camera side of each plane and draws each polygon at once: the
  order is part of the image (decompile, 2026-12-27)
- Moat, save LowFPS, 1500 passes, three runs (f55ib3b_g1, _g2, _g3): pass 2.556 / 2.541 / 2.747 ms; lightmapped 0.667 / 0.672 / 0.660;
  translucent 0.169 / 0.170 / 0.171; one-pass 0.115 (g3 only) (2026-12-27)
- Lightmapped: 1701 polygons, 6892 corners, 25 calls; 244 groups per call, 227 with all calls together: 54 textures, 47 pages
  (run f55ib3b_g3, 2026-12-27)
- One-pass: 566 polygons, 1708 corners, 1 call, 4 groups; no polygon of either kind is lit per draw or lacks a page (same run)
- Writing every polygon as triangles on the CPU: 0.143 + 0.022 ms per pass (same run, 2026-12-27)
- Estimate, not measured: 0.77 ms replaced, minus 0.17 (written each pass) or ~0.03 (vertices kept on the GPU), minus 231 draws at
  0.9-1.5 us = 0.26-0.53 ms saved; pages in one texture array (~58 draws) ~0.65, with new shaders and page updates (2026-12-27)
- Mirror props drawn by us: 100 objects, 172 pieces per pass, 0.0065-0.0068 ms per object = 0.65-0.68 ms per pass, ~3.9 us per piece,
  each with its own full state preparation (`mirror_props:` Term lines, same three runs, 2026-12-27)
- ? The profile named only 0.19 ms as props (performance.md): it books driver and preparation time elsewhere; to check first
- Consequence: the props' own draw path is as large a target as the whole lightmapped world, and it is our code

## Sky-only mirror pass (F5.5ib3d)
- `0x1007f0c0` draws the sky (`0x10051ea0`, called at 0x1007f247) before it tests DrawWorld (0x1007f251): with DrawWorld 0 a scene still draws its sky (decompile + disassembly, 2026-12-27)
- The sky needs the visible-leaf list: `0x100505c0` takes the screen box of the listed sky polygons; `0x10016cb0` then draws the sky objects (scene +0x9c, count +0xa0) (decompile, 2026-12-27)
- `0x1003e600` draws the object lists, one int each: DrawModels 0x100902f4, DrawPolyGrids 0x100902cc, DrawParticles 0x100902ec, DrawLineSystems 0x100902f8, DrawSprites 0x100902c4, world models 0x1009961c, a seventh list 0x10097060; DynamicLight 0x100902d0 (disassembly + string table, 2026-12-27)
- `0x10005ec0` (ReadConsoleVariables) runs at the start of every scene and writes them all again: switched off before the call the pass still drew 2851; switched off after it, 4 draws (runs f55ib3d_light_bad, f55ib3d_light, 2026-12-27)
- Moat, save LowFPS, still, uncapped, MSAA 4: p50 off 5.58, full 7.68, light 5.58 ms (off and light at the display cap); mirror pass full 2.481 ms / 2570 draws, sky pass 0.119 ms / 4 draws (runs f55ib3d_off, _full, _light, 2026-12-27)
- ? GPU cost of the march: not known, the frame sits at the display cap; to compare in a view that does not reach it
- Play test of the light reflection: much faster (user); at the bootcamp fountain, looking down, cut pieces of the church and its window lie in the reflection where the rest is off the screen; objects pop in and out (user + 5 shots, frames 11640-12816, 2026-12-27)

## Full pass with the engine's world off (F5.5ib3e1, `[Debug] WaterMirrorSkip=1`)
- Moat, save LowFPS, 1200 passes, DrawWorld 0 in the mirror only: draws 2572 -> 453, pass 3.501 -> 2.530 ms (0.72 of the full pass); same props by us (100) (runs f55ib3e_full, f55ib3e_noworld, build 6b31b111, 2026-12-27)
- Those ms are inflated: another game ran on the PC (1.7 cores; props 0.0095 ms per object against 0.0064 clean); only the ratio is used. The clean runs of the day ended 19:23, that game started 19:34 (process list, 2026-12-27)
- Floor on the clean 2.481 ms, estimated: by the ratio ~1.8 ms; by taking off the clean steps (lightmapped 0.667, one-pass 0.115, polygon walk ~0.1) ~1.6 ms (2026-12-27)
- ? Not measured directly on a free PC; runs f55ib3e_noworld2 / _full2 are not usable (7 fps and less, GPU taken by the other game)
- What stays (profile f55ib3e_noworld_prof, inflated ms): visible-list builder 0x1007e0d0 0.278, our per-draw state 0.24 (driver + ntdll under track_state), props spread over many small functions, translucent walk (clean 0.17)
- Consequence: replacing the opaque world saves at most ~0.7-0.9 ms before our own ~0.25-0.4; the rest is props, visible list and per-draw state

## Still-frame water surfaces (D569)
- BOOTCAMP `Ocean` y 400 is 5 triangles: 4 with `Ocean4.spr`, triangle 3 (the shore side, box 4864 2816 .. 23040 5632) with the still frame `Ocean4_00013.dtx`, flags 0x11108 (wgeom, 2026-12-27)
- That triangle was drawn dark and flat, without waves or reflection: our water test only knew `sprites\water\` names (user shots f016664, f020355, save AguaBugOceano, 2026-12-27)
- Still frames on translucent surfaces (flag 0x8) in 45 worlds: BOOTCAMP `Ocean`, ARSLEGARDCITY `WorldObject7`/`8` (y 228), VERHOFFINRUINS `WaterSurface`; every other one is an opaque water volume wall (scan, 2026-12-27)
- Fix: the test takes them too, under the key of their sprite; play test at save AguaBugOceano: right (user, build 6b31c410, 2026-12-27)
