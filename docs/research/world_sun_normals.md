# World sun normals (F5.6b2d, F5.6b2e)

Subsystem: the normals the per-pixel world sun (F5.6b2, D244) uses on world and terrain polygons, and why the light
of a face changed with the camera (parent: sun_lighting.md). Meters: `render11 smooth normals` (grid positions,
faces, restarts), `sun_clock` step lines and the K hold key, shots at a fixed spot.

Status: done (F5.6b2e: normals from the world polygons, camera-independent by the check, play test clean).

## Hill light with the camera (F5.6b2d)
- Play test shots F5.6b2c session (Island, cam pos -6727.69 190.15 1583.11, 6:10-6:11): f014778 vs f014947, yaw ~0.65
  deg apart, a hillside block near the camera is dark in one and lit in the other, its border straight along screen
  x and y: a screen-space cause, not a world one (shots, 2026-12-13)
- Play test shots F5.6b2d (Island, cam pos -6773.47 199.14 1553.42, 16 shots f012057-f013258 turning, no step): shift-
  aligned and blurred pairs differ on 1-28% of the hill (12769 -> 12853 worst); image-only diffs are dominated by
  texture misregistration, so the cause needs a game-state meter, not shots (shots + align script, 2026-12-13)
- Auto runs, save Island (hill spot of the play test, 05:43, 800x600): mouse-look turns away and back miss the start yaw by
  0.2-1 deg in most runs (yaw moves in ~0.33-deg steps whose phase follows the frame time; a feedback return cannot
  reach it); one exact return (dx 4 x 40): vs a no-turn run at the same frame and game time (728.44 s), 200903 px
  differ, max 24 levels, whole hill faces brighter (49344 px > 2) or darker (6307), a straight edge at the left
  portrait column; same runs without turn, 0.9 s apart: max 41 only on 56 px. Neither shows the big dark block of
  the play test shots (runs f56b2d_t2, f56b2d_base_save, 2026-12-13)
- Play test F5.6b2d (Island hill, sun held at 05:43:58 with K, camera turned, little walking): whole mountain
  triangles get more or less shaded, sun held or not; not seen in the shadow-only view. Smooth-normal grid
  while standing and turning: ~2500 triangles per frame on screen, yet grid positions 2377 -> 128913 in 30 s, full
  -> restart at frames 4500, 10500, 14100 (every 30-60 s): vertices met on screen are not the world's vertices (new
  ones each camera pose), and each restart rebuilds every normal from the current view. Cause = D244 screen-built
  normals; the sun steps are not needed for it (log `render11 smooth normals`, 2026-12-13)
- Shadow-only key (Num-) applies only in the character pass after the early return for "no character within
  3000": with nobody in range the view waits until a character comes in (sun_view.cpp, log passes 8400-11400 "no
  character", 2026-12-13)

## Normals from the world polygons (F5.6b2e, D249, `core/world_normals.h`)
- Island (ISLEOFASHES): the receiver set (bit-0 polygons + terrain models, D179/D247) is 12955 polygons, 42387
  corners, 9342 welded positions (tol 1); build (weld + XZ grid 256, 76037 items) 4.9-5.3 ms at the first receiver
  draw (runs f56b2e_base, f56b2e_turn, 2026-12-13)
- Draw triangles whose center lies on a receiver polygon (plane and outline within 2 units, normal within ~11 deg):
  98.0-98.3% standing and turning; the misses are small draws (5-6 vertices) at the same center with a horizontal
  normal that turns with the camera (camera-facing objects, not world) (runs f56b2e_base/turn/check, 2026-12-13)
- Mouse-look return missed again by 0.2 deg (-174.1 -> -173.9): image A/B of the turn is not usable; a game-state
  check replaces it (`WorldNormalCheck`) (run f56b2e_turn, 2026-12-13)
- First check (position only as the key) counted crease corners twice: a corner of two polygons has one normal per
  face; keyed by position + polygon, standing 299 of 1.8 M repeats still differed, up to 180 deg (run f56b2e_check2,
  2026-12-13)
- The 180-deg repeats: a +Y floor polygon ~2500 units away given -Y; the side came from the drawn triangle's rebuilt
  normal, noise on slivers (T-junction fillers, edge-on faces). Fixed: side by the world polygon's plane vs the eye,
  slivers (2 x area < 0.01 x longest edge^2) set no vertex (run f56b2e_check3, 2026-12-13)
- After the fix, Island turning +-18 deg: 3.65 M repeats, 0 differ > 2 deg, largest 1.4 deg (8-bit packing);
  triangles on a world polygon 99.4%; Island 2: 254 k repeats, 0 differ, 95.1% (runs f56b2e_check4,
  f56b2e_maps_Island_2, 2026-12-13)
- Baked-sun maps (Vacas, Sturmford, Fortress, Church saves) do not take the path (no `world normals` lines), runs
  clean (runs f56b2e_maps_*, 2026-12-13)
- Cost: lookups test 26.4 polygons each with 256-unit cells, 8.2 with 64 (740 k grid items, build 8.7 ms); the
  last-hit try wins 12-13% (draws are mostly one triangle, ~1950 per frame); a same-frame vertex cache hit 13 per
  frame (removed). Whole turning run: 0.73 ms per frame vs 0.82 for the screen grid; frametime p50 5.58 ms on and
  off (WorldSunSmooth 1/0), p99 6.48 vs 6.38 (runs f56b2e_cost*, f56b2e_p_on/off, 2026-12-13)
- Same frame, old grid vs new: 116547 px differ > 2, max 24; the hill keeps its hard creases (60 deg), no new
  facets (runs f56b2d_base_save vs f56b2e_base, 2026-12-13)
- Play test F5.6b2e (Island, 4 min, sun held and free, walking and turning): "no geral ficou excelente e sem
  problemas"; check over the session 0.76% repeats > 10 deg, samples all 180-deg flips of faces seen from behind
  their plane (eye below a terrain polygon's plane: back face, shade by D248), a meter artifact: the check now keys by
  side too (log + triage, 2026-12-13)
- With the side in the key, Island turning: 6.3 M repeats, 15 differ (max 3.5 deg, the check's 2-unit cells), 0 >
  10 deg; triangles on a world polygon 93% over the play test walk vs 99.4% at the save spot (run f56b2e_walk, log,
  2026-12-13)
- `-Keys '320:17:400'` (DIK W held) did not move the party in an auto run (cam pos unchanged) (run f56b2e_walk,
  2026-12-13)

## Striped cliff on Island is real geometry (F7.1a)
- Save Site1, far rock (model Terrain3, ashcliff.dtx, ~8000 units): the cliff is built in steps; narrow faces look west (N.L 0.77-0.86), wide ones south (N.L 0.15-0.21), corners ~80-90 deg, over the 60-deg crease (ray cast on ISLEOFASHES.DAT, 2026-12-31)
- Image mod / effects off along that row: 1.12-1.31 on the west faces, 0.68-0.73 on the south ones: light and stripes match face by face; no shadow map error, but the normals are flat there, see below (runs re/captures/site mod and plain, 2026-12-31)
- `[Debug] SmoothCrease=100` on Site1: stripe contrast unchanged (west 1.29, south 0.72 of effects off, both runs); px changed by > 2 levels: far rock (~8000 units) 1.8%, near rock (~3000) 16.2%; two shots of one run 0.0% (runs re/captures/site/crease100, 2026-12-31)
- The step faces share their corner points in the file (75-87 deg apart), so at 100 deg the far rock should have changed: its smooth normals seem not to be applied (steps.py on ISLEOFASHES.DAT, 2026-12-31)
- Not the distance: `SmoothCrease=100` + `SmoothTol10=80` leaves the far rock as it was (contrast 1.81, 2.5% px changed) (run re/captures/site/crease100tol8, 2026-12-31)
- Cause: Terrain3 is an object model (info flags 0x2, D247), so only its lightmapped polygons join the normals set; its 95 steep cliff polygons have no lightmap. Set = 9636 terrain + 3319 flag-1; the file has 3289 lightmapped, so at most 30 others got in (sun_map log + lm.py, 2026-12-31)
- So the sun lights that rock with flat normals, face by face. A fix needs both: such rocks in the normals set, and a higher crease for rock only (the steps meet at 75-87 deg). Other worlds with such models: not counted yet (2026-12-31)
- Scan of 54 worlds: only two such rocks, ISLEOFASHES `Terrain3` (~719 polygons, ashcliff/ashrock/ashrock2) and FROSGARD `icicles` (244, frosice); replaces "not counted yet" above (scan.py, 2026-12-31)
- Fix (F5.6k, D606): rock in object models (`object_rock`) joins the set and is smoothed in its own pass at 100 deg; other polygons keep 60. `[Debug] RockNormals=0` turns it off; log `rock in object models` = 726 on Island, 0 on the map of Site4 (2026-12-31)
- Result, Site1: far rock contrast 1.80 -> 1.34 (west 1.34, south 1.00 of effects off), stripes gone; land and sky outside it 0.012% px changed (two moments of one run 0.036%), Site4 0.001%; p50 5.56 both, at the frame cap (runs re/captures/site/mod and rock/mod, 2026-12-31)
- Frosgard `icicles` not looked at in the game with the fix (2026-12-31)
