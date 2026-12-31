# Shadows through walls, vertex-lit maps (F5.6g)

Subsystem: why shadows crossed walls and roofs, and how maps lit per vertex differ (parent: sun_lighting.md). Meters:
`sun_map: vertex-lit wall` line, `poly_lights`, shadow-only view, `tools/wgeom.py`.

Status: partial (shadows through walls, wall shades and floor confirmed in play).

## Maps lit per vertex
- DRANGHEIMCITY: PhysicsBSP has 6389 polygons with surface flags 0x1101 and no lightmap, 20 with one (0x1081);
  STURMFORDCITY the reverse: 8753 with a lightmap, 36 without (wgeom, 2026-12-16)
- The sun world layer kept 1824 of 14451 DRANGHEIMCITY polygons, 1637 of them terrain: walls and roofs blocked
  nothing (log of the play test, build 6b21f1d5, 2026-12-16)
- Polygon flag bit 0 (D179) = "has a lightmap", not "is drawn" (wgeom + log, 2026-12-16)
- Surface 0x101 `rail.dtx` (1339 polygons, model flag 0x2) = brushes without 0x1000; invisible ones carry 0x4
  (wgeom, 2026-12-16)
- `0x100241f4` | object renderer: polygons without a lightmap are drawn one by one; vertex color from polygon +0x54
  entries (+0x14 b, g, r), then each light of the list at polygon +0x2c adds color x (1 - d / radius) per vertex,
  skipped when the light is farther than its radius from the plane (decompile, 2026-12-16)
- `0x10094078` / `0x10094074` | dynamic light array / count read by models and polygons; light radius +0x188, color
  +0x94..+0x96 (decompile, 2026-12-16)
- Faces that change tone while walking are not caused by these lights: 0 in the array at the Dragheim save (`poly_lights`,
  run f56g_new, 2026-12-16); the cause is the fog, below

## Shadow through roofs on lightmapped maps
- D300 shaded by max(caster shadow, caster blocked by the world), taking the blocked light to be at the floor already;
  rooms lit by lamps are above it (shader code; play test: Sturmford too, 2026-12-16)
- One-pass vertex-lit surfaces took the missing stage-1 texture (white) as their baked light: a shadow multiplied
  them by floor / 1 = 0.16, near black (shader code; play test shot f001580, cart on the grass, 2026-12-16)

## Play test 2026-12-16 (DRANGHEIMCITY, 164 s, build 6b21f1d5, triage clean)
- Frame interval avg 5.98 ms, p50 5.58, p99 9.88; 845 of 26775 frames took 8-20 ms: game scene 6.55 ms, our draw path
  2.58, 3174 draws (cpu_cost, 2026-12-16)
- Walls missing at two doorways: cam (7594.89,234.96,-1748.60) f008926, cam (7674.82,210.96,-3909.08) f024683; sky seen
  through (play test + shots, F5.8, 2026-12-16)
- Shadow of indoor furniture on the grass outside: cam (8182.34,202.40,-1790.72) f017229 (play test + shot, 2026-12-16)
- The sky is flat grey 127 127 127, the map's FogColor, with EnableFog 0; the map has a WeatherMan (wprops + shots,
  2026-12-16)

## Surfaces that change tone while walking: the fog (F5.6g)
- `0x10009220` | fog of a vertex (ecx = world position, edx = output specular): alpha = 255 x (end - d) / (end - start), d = distance from the eye 0x10094054; start 0x10094f0c, end 0x100902b8 (disassembly, 2026-12-16)
- `0x10095280` | pointer to the fog function, set by 0x10011470: 0x10009210 no vertex fog (0x10094e44 not 0), 0x10009310 sky fog (0x10095a18 not 0), else 0x10009220 (decompile + disassembly, 2026-12-16)
- The fog is computed at the corners of the original polygons, then interpolated and clipped: the middle of a big wall gets the fog of its far corners (code; Drangheim fog 25..4500, color 127, state log, 2026-12-16)
- Same world points in the shot pairs: nearly all surfaces darken as the camera comes near (less fog); f022783 -> f023084 the long left wall gets brighter in the shape of its polygon (reprojection script, 2026-12-16)
- WARP: wall 4000 wide at 1000, fog 100..3000: middle 66 with corner fog, 176 with the formula per pixel (ddraw11_tests, 2026-12-16)
- In the game the formula equals the stock fog at all 1269800 unclipped world vertices per 100 frames, error max 1 of 255; clipped ones max 4 (fog_check, run f56g_fog, build 6b231ada, 2026-12-16)
- Size of the change: about 1 level at the Dragheim save; corner against pixel fog on the play test shots: mean 0.4-3.5, p95 2.6-13.9, up to 16 levels on the long wall (image diff + fog model on wgeom, 2026-12-16)
- The fog is only part of the tone change: it predicts most large polygons of the pairs within 0.5 level, but not ground polygon 1943 (measured -5.7, predicted -1.2) and the long wall 8136 (+1.4, predicted -1.6) (fog model, 2026-12-16)
- The simulation that ruled out clip + fan for wall 8136 used the corner list without T-junction corners: void, see the next section (2026-12-16)

## Surfaces that change tone while walking: the triangles (F5.6g)
- `0x10007660` | corners of a polygon: +0x4c with count word +0x52 (T-junction corners added) while 0x10094f88 (FixTJunc) is not 0, else +0x54 with count word +0x50 (disassembly, 2026-12-16)
- `0x100241f4` | eax = polygon, only caller 0x1002652d; corner colors through tables 0x100955b0 / 0x100956b0 / 0x100957b0 (r, g, b); one draw per polygon, a fan (disassembly, 2026-12-16)
- Its CPU clip handles each side of the view in turn and starts every output at the previous last corner: the first corner of the fan, so the triangles and the spread of the corner colors, change with the sides cut (decompile, 2026-12-16)
- Wall 3211 (corners 95 116 201 153 138), eye moved 35 units: measured mean +6.8, up to +16; clip + fan model +6.9, rms 1.19 of 7.9, correlation 0.96 (shots f009098, f009349, build 6b231ada, 2026-12-16)
- Same model: ground 1943 rms 0.66, correlation 0.94; house wall 6543 rms 0.55, correlation 0.95 (shots f004531, f004774, 2026-12-16)
- Model detail: the first corner was fitted to the shots, not derived from the clip order (2026-12-16)
- Unit test: wall 3211 cut at one side, worst tone error 29.9 with the stock fans, 0.09 with fixed triangles (core_tests poly_fan, 2026-12-16)
- `0x10093b64` | sides of the view the polygon may cross, set from the queue entry +0x10 before each polygon draw; 0 = no CPU clip (disassembly, 2026-12-16)
- In the game, save Dragheim, build 6b232431: 967809 fans as drawn, 306330 cut again, 3618 refused; no holes, tone changes only on polygons cut by the screen edge (run f56g_fans, image diff, 2026-12-16)
- Cost of that build: draw path 3.74 -> 5.04 ms in 8-20 ms frames, another game running; build 6b2327a6 skips polygons with 0x10093b64 = 0 (cpu_cost, runs f56g_fog, f56g_fans, 2026-12-16)
- Play test, build 6b2327a6: walls fixed, floor still changes (2026-12-16)
- That session: 841540 fans cut again, 60283 refused; draw path 2.20 ms in 8-20 ms frames, p50 6.58 ms (fixed_fans, cpu_cost, user_20261216_2141*.log, 2026-12-16)
- Cause on the floor: a corner of the view inside the polygon lies on no edge, so the color check refused the draw; ground 1943 had 0 such corners in one shot and 1 in the next (clip simulation, 2026-12-16)
- Model "fixed in one shot, stock in the next": f011945 -> f012154 rms 0.43, correlation 0.99; f001921 -> f002134 only partly (mean -6.9 of -8.2, rms 4.19) (2026-12-16)
- Build 6b233051 accepts view corners inside the polygon (plane, outline, range of the corner tones); unit test ok (core_tests, 2026-12-16)
- Floor with build 6b233051: confirmed in game (yes); that session: 400971 fans cut again, 8 refused (log user_20261216_220447, 2026-12-16)

## Why buildings and mountains cast no shadow here
- By design the world makes no shadow on baked-sun maps (D347): the bake is expected to hold it; lightmaps do (Sturmford), colors at polygon corners cannot show an edge (code + wgeom, 2026-12-16)
- Engine sun direction 0.189 -0.963 0.191: 74 deg high, a shadow is about 0.28 of the height (sun_clock log, 2026-12-16)
- Left as in the original (D350, 2026-12-16)
- Play test, build 6b231ada: shadows through walls improved in several places; indoor lamps, tables, benches still shaded, accepted for now; wall shades still changing (2026-12-16)
- ? The same tone change with the GOG renderer was not compared (the cause is stock code, so it is expected).

## Automatic runs, save Dragheim (re/captures/ab/f56g_*, 2026-12-16)
- Vertex-lit walls added to the sun world layer: 6701 polygons; 0 vertex lights (run f56g_new log, 2026-12-16)
- First start after a rebuild: one frame of 77.6 s on the GPU timer, run of 95-106 s; the next starts take 18 s (runs f56g_new, f56g_fog; cause not measured, 2026-12-16)
- p50 (another game was running and ours was wide: not a comparison, see performance.md F5.6h): GOG 8.18 ms; ours with VertexWalls=0 11.83, on 12.78 (first run after the rebuild) and 11.83; ~2750 draws, sun pass ~1.2 ms (runs, 2026-12-16)
