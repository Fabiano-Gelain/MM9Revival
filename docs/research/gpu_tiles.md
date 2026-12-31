# GPU lamp tiles (F5.6j2b2)

Subsystem: the characters' lamp shadow tiles drawn by our renderer from one game-view pose per frame instead of the
engine's RenderObjects per tile (D510-D513; parent: point_lights.md "Model skinning path"). Meters: `gpu_tile:` lines
(`[Render] GpuTiles`, `[Debug] GpuTileCheck`), lamp_view exit line, cpu_cost / frametime.

Status: done for lamp tiles (tile = engine tile off silhouettes, lamp pass 1.2 -> 0.11 ms, play test 2026-12-22); sun
tiles too (F5.5ib1, section at the end).

## Measurements
- Engine tile draws (sun + lamp tiles, SlowFPSShadows, 600 frames): 106062 draws, all triangle lists, not indexed, D3D
  cull none, Z func less-equal, Z write on; alpha test 0, blend 0 (455 draws had an alpha texture, never tested): a
  tile is depth only, no texture needed (skin_proof tile state line, run re/captures/ab/f56j2b2_slow_state, build
  6b2b1a5c, 2026-12-22)
- Triangles: pieces in tile calls hold 12363 per frame, the tiles get ~5870 per frame (3519510 in ~600 frames): the
  engine drops about half in software (back faces, and off-tile ones) before the draw (same run, 2026-12-22)
- Our tile camera (core/lamp_view.h matrices: VIEW from the lamp and the aim basis, PROJ scaled by 1/far, near 7) =
  the engine's VIEW/PROJ of every lamp tile: view max diff 0.000122 (float translation ~600), PROJ max rel 4.5e-7;
  the tile far is the game view's far (5000 in THJORGARDCITY, 0 of 9616 tiles differ) (gpu_tile camera lines, runs
  f56j2b2_cam2_Tavern / _SlowFPSShadows, build 6b2b1b77, 2026-12-22)
- Game autoexec.cfg empty (0 bytes) twice: our call piped ab_run into `Select-Object -First 1`, which stopped the
  script during its final restore (runs.txt empty too); the next start crashed in ntdll and the hotkeys test failed;
  restored from the run backup (7833 bytes, 46 binds), saves unchanged (LESSONS, 2026-12-22)
- GPU tile vs engine tile, same pass (GpuTileCheck, Tavern, 21 compared passes, 336 tiles, build 6b2b2140): coverage
  differs on 11393 of 891k texels, 28 not at an edge of the engine's silhouette; view depth mean diff 0.089 units,
  max 30.7 only at silhouettes / depth steps; where the engine's 3x3 spans < 1 unit: max 0.61, 0 over 1 unit (run
  re/captures/ab/f56j2b2_tavern_cmp3, 2026-12-22)
- Half-pixel rule: shift 0 instead of 0.5 logical px makes 95k texels differ in coverage (vs 11k) and mean depth
  0.71: the engine's tile draws get the D3D7 half pixel, ours must copy it (run f56j2b2_tavern_cmp_s0, 2026-12-22)
- Cull: back faces dropped = no cull (over 1 unit 5048 vs 5117); front faces dropped: mean 7.65 units, 799k texels
  over 1: the engine drops back faces in software, ours culls back (runs f56j2b2_tavern_cmp2_cb/_cf, 2026-12-22)
- Tavern: 9616 of 9616 lamp tiles drawn by us (every caster had a game-view pose), 15 model pieces, 66 KB of buffers,
  0 unusable pieces (all single weight) (run f56j2b2_tavern_cmp1, 2026-12-22)
- Cost, SlowFPSShadows (2400 frames, lamp shadows on, runs re/captures/ab/f56j2b2_slow_gt0 / _gt1, build 6b2b2140):
  lamp pass 1.199 -> 0.113 ms mean (38416 of 38416 tiles ours, 0 engine draws); CPU sun pass 2.23 -> 1.28 ms; GPU
  sun pass 0.386 -> 0.367 ms; frame p50 7.73 -> 6.78 ms, p99 12.08 -> 10.28 (lamp shadows off: 6.43); game scene
  +0.07 ms (pose copies, 607956 notes)
- Image A/B at MaxFps 60 (uncapped runs drift: 98.8 vs 90.7 fps puts frame 2400 at another game time): w00600 311 px
  > 3, w02400 9965 px; two engine-only runs give 144 and 6582 px, at the same places (NPC at the table, its lamp
  shadow streaks, a portrait): within run noise (runs f56j2b2_slow60_gt0 / _gt0b / _gt1, shots, 2026-12-22)
- Play test of GPU tiles (build 6b2b2586, test profile, 2560x1440 MSAA 4x; logs kept as
  re/captures/user_20261222_2246_prev.log, user_20261222_2250.log; triage clean, no load hang in 1 SlowFPSShadows load):
  THJORGARDCITY 225 s, 151 fps, p50 5.58 ms (the 180 cap), p99 13.08, 110 frames > 20 ms; GPU frame p50 5.63 ms;
  lamp pass 0.118 ms; 61093 of 65287 tiles ours (93.6%), 4194 asked without a pose (engine drew them, D510)
- User (2026-12-22): (1) FPS in the tavern "not much better", maybe the NPC count and not the shadows; (2) in some places
  lamp shadows do not show; (3) table fault saved as save TableShadow; (4) shadow shape "not as good as before" but good
  enough if cheap; (5) save PerformanceHorrivel (bootcamp, start area): FPS drops a lot, and in places a BugDoor-like
  error shows "in the middle of nowhere"
- (1): the session's p50 sits at the 180 fps cap and the GPU frame at 5.6 ms (MSAA 4x at 2560x1440): the CPU saving
  shows only in the frames under the cap; the tavern dips are not measured yet
- (2): 11944 of 16747 lamp passes found no lamp with share >= 40 (LampViewMin) at any character; which places - open
- (4) LOD ruled out: the game view drew LOD 0 in every call (LOD > 0 calls 0) on TableShadow and SlowFPSShadows; our
  tile = engine tile there at Scale 1 / MSAA 0 and at Scale auto / MSAA 4 (smooth surfaces max 0.08 / 0.61 units, 0-37
  coverage texels off an edge) (runs f56j2b2_lod1_*, _lod0_*, _user_*, build 6b2b2971, 2026-12-22)
- User: at save PerformanceHorrivel the game falls to 60 fps (2026-12-22)
- (5): the doorway fix made 0 portal tests in that bootcamp session: the outdoor "BugDoor" error is not the portal box
  test; bootcamp 122 fps, p50 6.23, p99 17.48 ms (user_20261222_2250.log)

## Sun tiles (F5.5ib1, build 6b2f9323, 2026-12-26)
- Same draw as the lamp tiles, camera = the sun tile's (4000 units out, fov 1.83 deg, game far); the tile also needs the
  highest world y of its vertices (cut of the world layer, D156), made on the CPU from the kept pose
- Ours vs the engine's tile, Rua, 20 compared passes, 160 tiles: both cover 358590 texels, only one covers 3931, 4 of them
  not at an edge; on smooth surfaces 1 texel over 1 unit; highest y at most 0.022 off (run f55ib1_rua_cmp, 2026-12-26)
- Bootcamp gate, still camera, interleaved, game in front (runs f55ib1_gate_a0/b1/d1/e0/f1/g0/h1): frames < 8 ms mean
  6.44 (off) -> 6.28 ms (on); sun pass 0.377 -> 0.283; visible list kept in 62% of the scenes; p50 6.45 -> 6.27
- Image at the gate, world frame 600: on vs off 0 px over 3, same as on vs on (runs e0/f1/g0/h1, 2026-12-26)
- The list is rebuilt when the engine drew any tile (characters without a pose, far build jobs: 3 of 8 passes, prop
  layers, cubes), when the camera moved 8 units or turned 2 degrees, else by the engine's 100 ms timer
- A character within 600 units but out of view has no pose, so the engine draws it every pass and the list is rebuilt:
  Rua 599 of 599 scenes, a turn and walk at the gate 284 of 418 (runs f55ib1_rua_cmp, f55ib1_move_0, 2026-12-26)
- Run f55ib1_gate_c0 is void: a browser was in front at the start, the renderer restarted
- ? After that restart the bootcamp props were lit brighter (mean lit 255 vs 240.5, 22320 object flushes vs 931): lighting
  after a renderer restart not studied (run f55ib1_gate_c0, 2026-12-26)
- Kept list vs a rebuild while turning (0.3-0.6 deg per frame) and walking 590 units at the gate: 298 kept scenes, 1 with
  something missing (92 leaves, 7 world objects); gone at the next rebuild, at most 8 units, 2 degrees or 100 ms later;
  the stock game always waits the 100 ms (run f55ib1_vischeck, build 6b2f94fb, 2026-12-26)
- Play test (build 6b2f94fb, profile off): bootcamp gate, Rua, AguaOceano: nothing blinks or vanishes; Rua then Guberland log
  clean, p50 5.58 ms (user + re/captures/user_20261226_f55ib1.log, 2026-12-26)
- User: characters' shadows look "half square, without the right shape since we made them on the GPU"; best seen in
  the Tavern (2026-12-26)
- The GPU draw is ruled out: tiles by us and by the engine in turn in one run, same camera (`[Debug] GpuTileAlt=10`): same
  shape in Rua (w00205/215/225) and Tavern (ours vs engine 21454 px over 8, ours vs ours 28163) (runs f55ib1_alt1, _alt_tav)
- Rua: the roofed-caster rule (D496) cuts the part of the NPC's shadow at her feet; with `IndoorSunShadows=1` it is whole
  (run f55ib1_roof_off, same camera, 2026-12-26)
- ? What the user sees as square in the Tavern (lamp shadows): not identified; a shot of the spot is needed
- Tavern at 180 fps, only ours vs only the engine's tiles: same shadow shapes, 20714 px over 8, below the 28163 of ours vs
  ours (runs f55ib1_tav180_ours, _eng); the user saw heads on the shadows during the automatic Tavern run (2026-12-26)
