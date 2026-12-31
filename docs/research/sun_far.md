# Shadow LOD: far characters and far hills (F5.6e)

Subsystem: characters without a shadow tile (beyond SunViewRadius or past the 16-tile cap) drawn into a combined
prop + character layer per static cascade, built over several frames; a third cascade (half 16384) for far hills
(D280-D286; parent: sun_lighting.md, sun_props.md). Meters: `far_shadows:` lines (`[Render] FarShadows`, `[Debug]
Far*`), `[Debug] SunObjects=1` census and map check, cpu_cost / gpu_cost.

Status: done for F5.6e (far characters, hills cascade, self-shadow, seen filters; play test 2026-12-14); indoor
CPU cost of the whole shadow system open (F5.5d).

## Far band (F5.6e, D280-D286, save Vacas)
- Vacas: 38 characters, 5 hidden, 15 tiles, 18 without a tile (beyond 3000); far_cascades puts them 0/3/17 in cascades
  0/1/2 (hills cascade half 16384), none outside, farthest 8764 (far_shadows lines, run f56e_view1, 2026-12-13)
- Far pass cost, one engine camera per character: 2.1-2.6 ms per pass (~0.11 ms per character); groups of 1500 units
  (6 engine calls per pass): 1.5 ms: the cost is per model, not per call (runs f56e_view1, f56e_v_far1, 2026-12-13)
- Engine LOD picker (stock, by distance from the far camera) during the far pass instead of full_detail level 0:
  1.04 ms per pass, 5379 vertices for 18 characters; every 4 passes = 0.26 ms per frame on average (run f56e_lod1,
  2026-12-13)
- Hills cascade drawn world only (props off): 0.09 ms at load; cascade 1 props 7.5 ms, cascade 0 1.5 ms (same run)
- Shadow-only view far on vs off (800x600, frames 180/600): 129-132 px darker (far cows: BOOTCAMP sun straight down,
  so each shadow is a small blob under the body), 2321-2345 px changed on a far tree: textured in off, shaded in on
  (cascade-1 props now receivers, D284) (abdiff numpy + crops, runs f56e_lod1 vs f56e_v_far0, 2026-12-13)
- ? Play test (2026-12-14): STURMFORD outside the city, while raining: trees cast, terrain did not; not measured (rain may
  change the sun or strength; or hills beyond the old 4096 reach, D243); to check later with a save
- Spread build (D281): far build every 8 passes, shared over 4: far work 0.35-0.54 ms in the passes that draw (224 of
  601), ~0.15 ms per frame on average; 75 builds, 0 restarts in a still run (run f56e_chk1, 2026-12-14)
- Far map check (debug, after the 3rd build): 16 of 19 character-cascade pairs leave texels nearer the light than the
  props; the 3 without (PeasantF3 and 2 LobberPods, hills cascade, 5200-7400 across) are drawn: census 1-3 draws,
  57-213 vertices, all inside the cascade (runs f56e_chk1/2, 2026-12-14)
- Consequence: at 16 units per texel and the BOOTCAMP sun straight down, a thin or small model's footprint covers no
  texel center; its shadow would be 1-2 screen pixels at that distance (arithmetic, 2026-12-14)
- Play test (2026-12-14): in Vacas the LobberPods are not in the field of view and the map's NPCs are inside houses: far
  work spent on characters whose shadow is never seen
- Seen filter (game view model light calls; FarSeen 30 scenes, engine sun visibility > 0): Vacas 18 candidates, 16 not
  seen, 0 without sun, 2 drawn; far work 0.145 ms per build every 8 passes (~0.02 ms per frame) (run f56e_ab_far1,
  2026-12-14)
- A/B Vacas FarShadows 1 vs 0 (same build, normal view, frames < 8 ms): interval 5.84 vs 5.64 ms (+0.20: sun pass
  +0.12, game scene +0.13), frametime p50 5.78 vs 5.58, p99 16.9 vs 17.4; shots: 532-534 px darker with far on (box
  431,265-750,391), 0 brighter (runs f56e_ab_far1/far0, 2026-12-14)
- Island (save Copa, 07:20, shadow-only view, 1920x1440, frame 300) FarShadows 1 vs 0: hills cascade drawn at load
  (0.06 ms, world only); 1231 px darker, 188 brighter, all on the near tree crown (box 48,70-402,1151); the view holds
  no terrain beyond 4096, so no proof of far hill shade yet (runs f56e_copa_far1/far0, 2026-12-14)
- Island (save Island, 09:57, shadow-only view, 1920x1440, frame 300) FarShadows 1 vs 0: 21366 px darker, 2704
  brighter: the far castle island and rocks get world shade (blue: blocked by nearer world) only with the hills
  cascade; off, nothing beyond the old 4096 reach is blocked (D243 closed) (runs f56e_isl_far1/far0, 2026-12-14)
- ? Far castle walls show a blue/yellow speckle in the shadow-only view (yellow speckle in off too): likely the coarse
  hills cascade (16 units per texel) on steep walls; not seen in the normal view yet (same runs, 2026-12-14)
- Play test 2026-12-14: save Start (BOOTCAMP hall, animals behind a closed door) runs at ~80 fps. A/B Start,
  oursmsaa (Scale auto, MSAA 4x), GPU frame p50: all on 9.52 ms, FarShadows 0 8.69, Shadows 0 5.80; GPU sun pass
  0.21 ms; 16 tiles (cap) for 38 characters; the cost is the receiver pixels testing every tile, not the maps (runs
  f56e_start1/3/2, 2026-12-14)
- Tile filter (D288, TileSeen, TileNear 600): Start 16 -> 4 tiles (24 unseen); GPU frame p50 9.52 -> 7.88 ms, FarShadows
  0: 7.48 (runs f56e_start4/5, 2026-12-14)
- Shader cut bits on Start (2 no tiles, 4 no props, 1 models unshaded): GPU frame p50 8.28 / 8.18 / 7.98 ms, none
  lower: not the receiver shader (runs f56e_start_cut2/4/1, 2026-12-14)
- Start is CPU bound: frames 8-20 ms, shadows on vs off: game scene 7.24 vs 5.31 ms (our draw path 2.87 vs 2.18,
  prepare shadow/camera 0.17 vs 0.03), sun pass 0.87 vs 0, present + wait 0.41 vs 4.45; vis refreshed 827 times in
  601 passes (run 1) (cpu_cost, runs f56e_start4 vs f56e_start2, 2026-12-14)
- `gpu_cost` frame = GPU timestamps from frame start to before Present: it spans GPU idle while the CPU feeds, so a
  CPU-bound frame shows as GPU frame time (gpu.cpp gq_mark/gq_boundary, 2026-12-14)
- Play test 2026-12-14 (F5.5d build): far shadows, mostly tree self-shadow, change abruptly. Cause in the shader:
  static_pick hands a pixel from cascade 0 (1 unit per texel, half 1024) to cascade 1 (4 units, half 4096) at 16 texels
  from the border with no blend, and cascade 2 (hills) holds no props, so prop shadow ended at the cascade-1 border; only
  the outermost cascade faded (device.cpp static_pick / static_fade)
- Hand-over band (D291): the last 256 texels before a cascade's pick border blend into the next cascade (floors, world
  layer, models); Vacas shots change only on the mid tree crown and its ground shadow (in the band), p50 unchanged
  (Vacas 5.58, Traveling 7.08) (runs f55d_w_vacas, f55d_w_trav vs f55d_t_vacas, f55d_u_trav, 2026-12-14)
- Play test 2 (2026-12-14, D291 first version): tree shadows still "sprout". Receiver meter walk (Traveling, up
  arrow 1240 frames): cascade 1 re-centres when the camera moves 1024 units (quarter of half 4096) and 17 trees at
  3191-5011 units joined its prop list at once; the border band moved with the cascade, so a tree could land well
  inside it (run f55d_y_walk). D291 now blends by distance from the camera (560-740 texels): a walk with shots every 6
  frames shows no jump at the re-centre (scene 622) beyond the walking motion (run f55d_z_walk, 2026-12-14)
- ? A far character (7391 -> 6575 units, far list) gets engine sun visibility 0 and 1 alternately every 8 scenes, so its
  shade switches on and off at ~8 Hz (receiver lines, runs f55d_y_walk, f55d_z_walk); not yet seen in play
- Play test 3 (2026-12-14, D291 distance band): far prop shadows still appear at once when walking closer and leave
  later than they came; Traveling (Sturmford, x -6152 z 5719) the whole ground turns from shade to lit ("yellow") when
  the camera turns from yaw 30 to 32 deg in place (shots f9181/f9455, f10680/f10376; shadow-only f9735)
- The cascade-1 band is measured in light-plane texels, not ground distance: with the Sturmford sun 30 deg high, along
  its azimuth 2960 light units are ~5900 ground units; receiver lines show props entering cascade 1 shaded at 5000-6000
  units and a far character at ~7000 (run f55d_aa_turnwalk, 2026-12-14)
- Cascade 1 gained 16 props at once (51 -> 67, redraw reason "props"): the prop list keeps only objects with the
  engine's visible bit and checks the set every 30 passes (play test log 2026-12-14, sun_view.cpp static_props)
- Every shadow tier switches in one frame by its own measure (cascade bands by light texels, far list, tiles by
  TileSeen/TileNear, engine sun visibility per model); none fades over time
- Traveling save spot, 360 deg turn in place (yaw step ~2 deg): ground uniform in shade at every yaw, mean 19-21; the
  yaw flip needs the original spot (run f55d_ab_turn, 2026-12-14)
- `AutoLoadKeys` 205 (right arrow) does not turn the party; `AutoLoadTurn=frame:dx:frames` does (7 per frame ~0.45
  deg) (runs f55d_aa_turnwalk, f55d_ab_turn, 2026-12-14)
- The yaw flip of session 3 is the "yellow" light bug (day_night.md): turning brought lit one-pass hills on screen;
  fixed with the light-pass rule (2026-12-14)
- SturmArvore walk (1030 units forward, 520 back; FullDetail on, engine LOD 0, no far cut): trees join cascade 0 at
  3600-3900 units and cascade 1 at 4000-5300 (props), far characters at 3900-5100; cascade 1 never re-centred; no pop
  found by image differences (wind sway and walking hide it) (run f55d_af_tree, 2026-12-14)
- Play test video 2026-12-14 (SturmArvore, NVIDIA 20.22.02, log 0 = video -17 s): the pop at video 21.5 s falls on a static
  layer redraw (log 38.56 s) (video frames + log, 2026-12-14)
- Shadow-only walks (shots every 5 frames, change of each shot vs its neighbours): the pops sit on cascade-1 redraws
  (ratio 1.32-2.67 vs ~1.0 on cascade-0-only redraws); same with PropMargin 600 and 2000 (2000 lists 47 props in c0,
  no list change at that redraw), so not the prop margin. The difference image shows the change on mid-distance trees'
  own shading (cascade-1 receivers, D284) and the near ground in the c0 -> c1 band (runs f55d_ag_sv, f55d_ah_m600,
  f55d_ah_m2000, `[Debug] StaticListLog`, 2026-12-14)
- ? Why a cascade-1 re-centre changes shadows that stay inside it (texel grid snapped; candidates: depth origin along
  the light moves with the player, engine world/prop culling from the new sun camera position)
- Still camera, forced cascade-1 re-centre 900 units (`[Debug] StaticForce=260:1:900`, SturmArvore, shadow-only view, shots
  every 5 frames, still_diff tol 8): without fade one step of 628 px (wind sway alone 20-200 px per step); the walk
  ratio (walk_pops.py) is hidden by camera motion: 1.1-1.75 on the same F5.5d runs (runs f55e_still_f0, 2026-12-14)
- Redraw cross-fade (D295): weight meter 1.00 / 0.75 / 0.50 / 0.25 at 4 / 654 / 1004 / 1351 ms, then off; first
  version tinted every fading-cascade pixel light cyan in the shadow-only view (view only, fixed) (run f55e_still_f1b,
  2026-12-14)
- Play test 2026-12-14 (F5.5e fade build): looks good; 4 cross-fades, 0 cut, clean exit, mem peak 823 MB
  virtual, smallest largest-free 422 MB (triage, 2026-12-14)
- Hand-over by ground distance (D296): shader static_band uses |p.xz - camera.xz| against 300-740 / 1600-2960 units
  (core/sun_rule.h hand_over); Vacas frametime p50 5.58 / 5.58 ms (two runs, F5.5d 5.58) (runs f55e_vacas1/2,
  2026-12-14)
- Engine sun visibility in our pass: with PassVisKeep the pass met 593 model light calls, 89 with a value other than
  the game view's (Traveling walk); the F5.5d far flicker (vis 0 one scene in 8, 167 receiver changes) no longer
  reproduces with the guard off either: 2 changes (runs f55e_trav_vis1/0 vs f55d_z_walk, 2026-12-14)
- Tile <-> far switches in a SturmArvore walk: 1 character, entered its tile at 2995 units and left the far list 2
  scenes later (2992); cascade lists unchanged (receiver lines, run f55e_walk_vis1, 2026-12-14)
- Still check with the fade (D295): forced cascade-1 re-centre, largest step 128-204 px (wind sway alone 4-204) vs 628
  px in one step without; same total change before/after (2072 vs 2075 px over 2 levels) (runs f55e_still_f1e vs
  f55e_still_f0, 2026-12-14)
- Play test 2026-12-14 (D296 build, shots f12304-f15360): mid trees' self-shadow appears in pieces while walking,
  the smooth hand-over "stopped working", shadows still leave later walking backward. Cause: a high receiver (crown
  ~500 up) at a small ground distance lies far out in the light plane, past cascade 0's pick border before the
  ground band ends (hard switch); the band is per receiver, and a cast shadow lies away from the sun, so walking toward
  and away meets it at different caster distances. D296 reverted (D299)
