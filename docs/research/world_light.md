# World light: baked lightmaps, light objects, bake model (F5.6a)

Subsystem: how the world's static light is stored, loaded and drawn (lightmaps per polygon, light animations,
light objects), and what it takes to replace the baked sun by a dynamic one (D197). Meters: `tools/wlight.py`
(world file lightmaps; `--runtime` against a dump), `world_lm` (heavy: every world polygon with plane, vertices,
lightmap frame and page texels at each world load), `tools/wprops.py` (light objects), static `re/exports/*.c`.

Status: partial (format, load path and world geometry proven byte-exact on 5 worlds; bake model, light objects and
dynamic lights to do).

## Lightmap data in the world file (WORLDS/*.DAT, version 66)
- Header dword at file offset 8 = offset of the light animation section; the section ends the file in all 45 worlds
  (wlight, 2026-12-12)
- Section: dword polygons with lightmaps, dword animation count, dword data size; per animation: dword polygons,
  dword frames, word name length, name, dword 0, dword frames, dword polygons, polygons x (word world model, word
  polygon index), then per frame and polygon dword size + RLE bytes (wlight on 45 worlds, 2026-12-12)
- Every world has exactly one animation, `LightAnim_BASE`, with 1 frame: no flickering or switchable baked lights in
  MM9 (wlight, 45 of 45 worlds, 2026-12-12)
- `0x1005dff0` | RLE decode: word w; bit 15 set -> run of (next byte) texels of w & 0x7fff, else one texel w; texels
  X1R5G5B5, at most 1024 (32 x 32) per polygon (decompile, 2026-12-12)
- All 45 worlds decode with 0 errors; texels per world 932 (DRANGHEIMCITY) .. 729387 (THJORGARDCITY) (wlight,
  2026-12-12)
- World info string sets the grid: "LMGridSize 64; MaxLMSize 32" (BOOTCAMP.DAT, sun_lighting.md, 2026-12-07)

## Load path (lithtech.exe, d3d.ren)
- `0x41ff70` | world BSP loader: per polygon reads the lightmap origin (+0x34), width/height words into +0x48/+0x49,
  the light animation refs (+0x0c list of 4 bytes, +0x10 count) and the surface index (+0x28 = surface, 0x48 bytes)
  (decompile, 2026-12-12)
- `0x4230b1` | surface vtable 0x4831a8 slot 0 (thiscall, ret 8): lightmap vectors P, Q from the surface plane
  (+0x34 pointer: normal, distance) and its axis (surface +0x38 bits 29-31) through 0x435208 (decompile, 2026-12-12)
- `0x4351bc` | axis = argmax over 6 table normals of dot(N, axis normal); table at 0x49d850 (9 floats per axis: x,
  up, normal) filled at start: +Y up (0,0,-1); -Y up (0,0,1); +Z up (0,1,0); -Z up (0,-1,0); +X up (0,-1,0); -X up
  (0,-1,0) (decompile + init code, 2026-12-12)
- `0x435208` | P = up x N, Q = N x P (0x416554 is a cross product), not normalized (decompile, 2026-12-12)
- `0x10060378` | page placement (64x64 pages, 4-texel bitmap) and lightmap UV per vertex: u = (dot(v - O, P) / grid
  + 0.5 + page x) / 64, same for v with Q; grid = world +0x100 (64.0 on BOOTCAMP); so texel (i, j) centre lies at
  O + (i P + j Q) grid / |P|^2 on the plane (decompile + world_lm, 2026-12-12)
- `0x100607d0` | page-in at CreateContext: polygon +0x44 first points at its BASE frame entry (data, size), then at
  the page; polygons whose surface lacks flag 0x80 get no page (decompile, 2026-12-12)
- `0x1005f8a0` | page upload: the polygon's frames are summed per channel (5 bits, clamped 31), each scaled by its
  animation brightness (anim +0x40, skipped under 0.02); one animation = plain copy; then BltFast into the page
  (decompile, 2026-12-12)
- `0x1006ee40` | pixel converter between differing 16-bit formats: channel -> floor(v*255/31) -> floor(e*31/255)
  (LUTs 0x100739e0): the page holds every channel 1..30 one step darker than the file (decompile + run f56a_lm,
  2026-12-12)

## Proof on BOOTCAMP (save Vacas, run `re/captures/ab/f56a_lm`)
- world_lm: 168 models, 16450 polygons, 9167 with a lightmap surface, 50 pages read, 0 unreadable, 278 ms (log,
  2026-12-12)
- 8438 of 8438 file lightmaps equal the page texels after the engine converter, sizes equal; the other 729 lightmap
  polygons are 0x0 (no texels); same on the second load of the run (wlight --runtime exit 0, 2026-12-12)
- Lightmap axes over the 8438: +Y 1023, -Y 1138, +Z 1612, -Z 1523, +X 1620, -X 1522 (world_lm, 2026-12-12)
- Every lightmapped polygon references exactly one animation (BASE) (world_lm, 2026-12-12)

## World geometry in the file (`tools/wgeom.py`, F5.6f)
- `0x41f499` | header: dword 66, objects offset, light animation offset, 8 dwords; then (caller) dword length + info
  text (`0x41fbe9`), float grid (world +0x100), vec3 box min and max, world tree (0x46d8b5, recursive), dword model count, per
  model dword next-model offset + model block; the model list ends at the objects offset (disasm, 2026-12-12)
- `0x41ff70` | model block: 8 dwords, dword flags (bit 2: a second block follows), dword, word-length name, 12
  counts (points, planes, surfaces, user portals, polygons, leaves, ?, leaf bytes, leaf lists, nodes, sections, ?),
  vec3 min, max, translation, texture names (NUL-ended), per polygon 2 vertex-count bytes, leaves, planes (normal,
  dist), surfaces (O, P, Q, word texture, dword plane, dword flags, 4 bytes, effect byte + 2 strings if 1, word),
  polygons (vec3 lightmap origin, word w, word h, word n + n x 2 words light anim refs, dword surface, per vertex
  word point + 3 color bytes), nodes (dword poly, word, 2 dword children), user portals, points (vec3 position,
  vec3 normal) (disasm + wgeom, 2026-12-12)
- All 45 worlds parse to their next-model offsets with 0 overruns: 1120 (GREATGATE) .. 34284 (1000TERRORS)
  polygons; LMGridSize 20, 32, 64 or 128 by map (wgeom, 2026-12-12)
- Reader = engine: every polygon (plane, lightmap origin, size, vertices, surface flags) and every lightmap equal
  the world_lm dumps of 5 worlds: BOOTCAMP 16450 / 8438 lightmaps, STURMFORDCITY 19371 / 9904, VERHOFFINRUINS
  10275 / 5153, ISLEOFASHES 17332 / 3289, STURMFORD 29875 / 6181; saves: Vacas Start Luz BugDoor (BOOTCAMP), Church
  Mesa Poste Sturmford Teste Sombra (STURMFORDCITY), Fortress (VERHOFFINRUINS), Island Island 2 Textura
  (ISLEOFASHES), autosave quicksave (STURMFORD) (run `re/captures/ab/f56f_lm`, 2026-12-12)

## Bake model (`tools/wbake.py`; reference: LithTech PreProcessor, sources.md)
- Texel floor = the map's AmbientLight (world info string) quantized 8 bits >> 3 per channel: 32 of 34 worlds with
  the string (BOOTCAMP 80 -> 10, TASARACADEMY 70 -> 8, CONNECTINGTUNNELS 15 25 35 -> 1 3 4); exceptions
  DRANGHEIMCITY (56 polygons) and MOUNTAINPASS (6, all 31); 11 worlds have no AmbientLight string (wlight, 2026-12-12)
- Light objects in the 45 worlds: Light (point: Pos, LightRadius, LightColor, BrightScale, ClipLight,
  LightObjects, FastLightObjects; ~5700, ClipLight count), DirLight 1189 in 21 worlds (spot: FOV, InnerColor,
  OuterColor, LightRadius), ObjectLight 100 in 15, StaticSunLight 15, GlowingLight 38 in 2 (world strings,
  2026-12-12)
- Light objects per world (all 4 classes): most 1000TERRORS 614, LICHLAB 528, ANSKRAMKEEP 522, LINDISFARNEMONASTERY 390,
  WIZARDSLAB 287; worlds of the saves: BOOTCAMP 187, BEETHOVEN 136, CHASMOFTHEDEAD 93, DRANGHEIMCITY 68, GUBERLANDCITY 51, ISLEOFASHES 21, STURMFORD 17, DRANGHEIM 12 (wprops on WORLDS.REZ, 2026-12-18)
- BOOTCAMP: 137 Light, 50 DirLight; 791 wall texels with exactly one point light in range: 615 blocked by world
  geometry on the straight line to the light, and blocked ones hold 10 (the ambient) in 246 (ray test, 2026-12-12)
- Lightmaps are colored in most worlds (non-grey texels up to 100% in YANMIRSFORT), yet the BOOTCAMP wall texels
  near yellow lights (241 235 154) read grey (wlight + ray test, 2026-12-12)
- Point light in the bake = color x |BrightScale| x (1 - d / LightRadius), no N.L term: on 13670 BOOTCAMP texels lit
  by one unblocked light (no sun, not clipped), (texel - ambient) / (color x (1 - d/R)) x N.L is 0.93-0.95 in every
  N.L band, while without x N.L it rises as 1 / N.L; the reference's 1 / (1 + 19 d^2/R^2) and quartic laws do not fit
  (wbake --curve, 2026-12-12)
- Shadow blockers: the world BSP only (`PhysicsBSP`); adding terrain and world objects makes shadowed texels darker
  than the file (BOOTCAMP all texels mean |e| 3.08 BSP only vs 3.82 all models; no shadows +3.4 too bright) (wbake,
  2026-12-12)
- Model accuracy (ambient + linear point lights, BSP shadows, 5-bit floor): DUNGEONOFSECRETS (no sun) lit texels
  median 0, mean |e| 0.65, 89% within 1 step; BOOTCAMP one-light texels median 0, mean 1.76, 71.5% within 1;
  texels a light reaches but our ray blocks stay 3.4-4.3 steps too dark on both (soft or partial shadows, to do)
  (wbake, 2026-12-12)
- Baked sun (BOOTCAMP, pitch 90): 91.3% of the texels whose ray toward the sun reaches a sky (0x10) polygon hold 31
  in at least one channel, 86.7% in all three: the sun clips the lightmap, the light under it is lost (wbake,
  2026-12-12)
- ? Sun term unknown: reference N.L leaves sun-only texels 9-15 steps too dark (open-sky walls hold 31), N.L-free
  or N.L + Bias overshoot by 8-15 elsewhere (wbake --sun ndl|flat|bias, BOOTCAMP, 2026-12-12)
- Surface flags (census): 0x80 lightmap, 0x10 sky (SkyMarker), 0x4 invisible / sound-only; the world BSP model is
  `PhysicsBSP` (flags 0x14), `VisBSP` (0x20) and `Terrain0` (0x8, no lightmaps) are separate models (wgeom,
  2026-12-12)
- Lightmap texel size = LMGridSize world units (64 on BOOTCAMP): a lightmap is a coarse 64-unit grid, max 32 x 32
  texels per polygon (decompile + wlight, 2026-12-12)
- STURMFORDCITY lightmaps (LMGridSize 32, Ambientlight 70 70 70): 367305 texels, max channel 8 (= 70 >> 3, ambient
  only: the baked shade) in 37%, 31 (sun clipped) in 34%, 9-30 (point lights, partial) in 29% (wlight decode of
  STURMFORDCITY.DAT, 2026-12-14)
- Save Sturmford (city, near the church, 8:26): ground luma lit ~53, our tree shadow ~28, baked church shade ~19;
  the tree shadow is cut on a straight line where our world layer blocks the sun (shadow-only view blue) (runs
  f55e_sturm_v0/v1, 2026-12-14)
- Shade to the floor (D300) on save Sturmford, same camera: ground luma tree shadow 28.5 -> 22.0, baked church shade
  18.9 -> 17.5, lit 53.2 unchanged; the straight cut at the baked shade is gone (shots; runs f55f_sturm_n0/n1/v1,
  2026-12-14)
- Runtime floor (play test, STURMFORDCITY): 57 57 57 of 255 = 7 of 31, one step under the 8 of the file's
  ambient (some page texels sit at 7); first line 0 0 0 = before any page upload. Play test: looks right (log,
  2026-12-14)
