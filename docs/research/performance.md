# Performance

Subsystem: memory, frame cost, load and menu stalls. Meters: `tools/capture/session_trace.ps1` (memory CSV, 1 s),
`tools/capture/trace_summary.py` (per-frame D3D9 counts). Frame times: PresentMon (not run yet). Stalls: `stall` meter (log `stall:`/`load:` lines; detail `stall detail:`).

Status: partial (F0.3 memory and per-frame counts; F2.2a stall timings for menu opening and world load).

## Memory (32-bit, not large-address-aware: 2 GB user space)
- Stock game + GOG wrapper under apitrace, menu + load + 30 s in game: private peak 367 MB, virtual peak 815 MB, working set peak 309 MB (s1 capture, 2026-12-04)
- Headroom to the 2 GB limit at peak: ~1.2 GB virtual; a large-address-aware copy would raise the limit to 4 GB on 64-bit Windows (s1 capture + PE flags, 2026-12-04)
- ? apitrace itself adds memory to the process; the stock-game peak is probably lower (2026-12-04)

## Draw load (D3D9 view, see rendering.md)
- Draws per frame median 222, max 653; primitives median 1502, max 7137 (s1 capture, 2026-12-04)

## Stalls
- Reported: opening the main menu (to save/load) always takes a while before it appears; loading is slow (seen in game, 2026-12-04)
- Menu opening frames create 1380-1578 textures and do 2300-2600 uploads in one frame (64x64 OptimizeSurface tiles) (s1 capture, 2026-12-04)
- Re-tile path: any write lock of a surface (Lock 0x40ad45 with write flag, SetPixel 0x40af82) sets flag 4 at surface+0x1c; the next BlitToScreen/WarpToScreen of it (0x40ba5c, 0x40c14e, 0x40c79d) calls 0x40bdd7, which re-runs OptimizeSurface on the whole surface (decompile lithtech.exe, 2026-12-04)
- OptimizeSurface call sites by return address: 0x40b589 = first tiling (ILTClient::OptimizeSurface 0x40b512), 0x40bdfc = re-tile of a dirty surface (0x40bdd7); slot +0xdc is cdecl (caller pops 2 args) (disassembly, 2026-12-04)
- Menu opening (Esc in game), stock code + GOG wrapper, no apitrace: 118-135 ms per opening, 4 of 4; ~80 ms is OptimizeSurface on freshly loaded surfaces (one 800x600 + four 2090x100 + one 2090x63), ~35 ms other; no delay seen (stall meter session f22a, 2026-12-04)
- Re-tile path never ran in the session: optimize_retile 0 calls; every OptimizeSurface was a first tiling (0x40b589) of a surface created that frame (stall meter session f22a, 2026-12-04)
- OptimizeSurface cost ~30 ms per megapixel (800x600 in 22-25 ms) on the D10 machine (stall_detail, 2026-12-04)
- Save load from the menu (world bootcamp): frame of 1456 ms (server load 408 ms, client DoLoadWorld 711 ms) then frame of 2449 ms of which 2048 ms is outside every counter (not tiling, surface creation, world load or ReadFile time); ~4 s total (stall meter session f22a, 2026-12-04)
- File reads during a load: ~8400 ReadFile calls, 24-26 MB, only ~27 ms: disk is not the load cost (stall_detail, 2026-12-04)
- ? The menu delay seen in play came from the apitrace capture (every upload recorded) or a cold file cache; the GOG wrapper was active in the fast session too, so it is not the cause by itself (2026-12-04)
- Game startup: frame 2 takes ~600 ms, uncounted (stall meter session f22a, 2026-12-04)

## Render-thread CPU profile, Vacas heavy spot, shadows on (F5.5b, cpu_profile meter)
- Baseline (build 6b1a1461, still camera 600 frames): our draw path 3.53 ms per present (share scan 0.11, prepare
  2.18, submit 1.00); prepare: states 0.42, shadow/camera 0.37, vertex constants 0.16, pixel constants 0.58, pixel binds
  0.23; GPU frame p50 8.5 ms (run f55b_base, 2026-12-10)
- 4759 samples, 3169 running (thread cycle count grew), 1590 waiting; of the running ones: our DLL 30%, d3d.ren 21%
  (stock T&L), ntdll 32%, lithtech.exe 6%, d3d11 5%, driver 3% (run f55b_prof3, 2026-12-10)
- ntdll time by kind and our caller: RtlQueryPerformanceCounter >= 7.4% (our cpu_cost stage timers in prepare,
  draw_now, draw_impl, push_vertices, Guard; WOW64 QPC is not a cheap user-mode read here); ZwQueryVirtualMemory >= 4.3%
  (readable() checks: sun_meter on_context 2.0, sun_view pass walk 1.3, full_detail log_model 1.0); MinHook Freeze
  (thread snapshot) 1.7%; present wait 2.4% (a wait counted as running by its kernel cycles) (2026-12-10)
- d3d11 Map/Unmap of the vertex ring per draw (push_vertices) 2.7%; memset 2.6% (zeroed constant structs per draw);
  exp 1.4% (char_light soft knee per vertex); 64-bit multiply 0.8% (track_state FNV hash per draw) (2026-12-10)
- Ruled out: the GPU (frame GPU time below the CPU frame) and shader cost (gpu_cost, F5.5); the bind cache already
  removed redundant context calls (D213)
- Draw-path timers on the CPU time-stamp counter (core/fast_clock) and shadow constants rebuilt only when the Gpu's
  shadow data, the parameters, the draw kind or the camera change (Gpu::shadow_data_key): draw path 3.53 -> 2.07 ms
  per present (prepare 2.18 -> 1.11: shadow/camera 0.37 -> 0.10, pixel constants 0.58 -> 0.27); frames under 8 ms
  60 -> 635 of 723, their interval 5.78 ms (GOG 5.6) (runs f55b_base / f55b_opt1, build 6b1a18f6, 2026-12-10)
- Same shot as before: 793 of 640200 pixels differ outside the old build's run-to-run noise, all on the animated
  cows and the clock text; two runs of the old build differ on the same cows (raw BMP compare, 2026-12-10)
- abdiff (PIL) cannot open the 1067-wide shots: rows are written without the 4-byte padding (24-bit) (2026-12-10)
- Cuts after the second profile (build 6b1a1f75, each with an A/B switch): sun_view object walk region cache 16 -> 64
  entries round robin (`[Debug] SunRegions`), full_detail log_model checks its seen set before VirtualQuery
  (`SeenFirst`), vertex ring / index buffer / topology bound only on change (`IaCache`), track_state skipped while no
  state changed (`TrackSkip`); all on vs all off in the same time window: draw path 2.18 -> 1.87 ms, frames under 8 ms
  6.04 -> 5.63 ms (runs f55b_all0 / f55b_all1, 2026-12-10)
- Result at the Vacas heavy spot, shadows on: frametime p50 8.53 (build before F5.5b) -> 5.58 ms; GOG wrapper without
  shadows 5.58 ms (runs f55b_base, f55b_all1, f55_fps_r_gog, 2026-12-10)
- Frames > 20 ms 7-14 per run in every F5.5b build, cuts on or off (all0: 9): the load transition frames, not the cuts
  (frametime totals, 2026-12-10)
- Shots: all on vs all off differ only on the animated cows (855 px), same as two runs of one build (2026-12-10)
- ? From 00:30 on every run (any build, cuts on or off) shows one translucent crown patch of the near tree 4 levels
  lower in green and blue (7216 px, identical in 6 runs); runs before 00:28 never did; saves and game folder files
  identical; cause outside our code not found (runs f55b_opt2..f55b_all1, 2026-12-10)

### Character tile radius (2026-12-10, Vacas, runs f55b_rad1500/3000/4000)
- 1500: p50 5.98 ms, sun pass 0.661 ms, 7 tiles (26 characters beyond); 3000: 6.28 / 1.173, 15 tiles (18 beyond);
  4000: 6.53 / 1.255, 16 tiles = cap (16 beyond), frames 8-20 ms 52 -> 87. Shots: at 3000 the mid/far cows and goats
  get shadows. Chosen 3000 (D221); the rest is F5.6e.

## Shadow CPU cost, saves Start and Traveling (F5.5d, cpu_cost + cpu_profile + A/B switches, 2026-12-14)
- Save Start is BOOTCAMP outdoors (village in the shots at world frames 300/600), not a hall; save Traveling is
  STURMFORD (log world paths, shots, runs f55d_*)
- Frametime p50 (oursmsaa, still camera, 600 world frames): Start Shadows 1 7.78-8.18 ms vs 0 5.68; Traveling 10.38-10.43
  vs 6.43-6.48 (runs f55d_start_s1/s0, f55d_b_*, f55d_c_*, 2026-12-14)
- Traveling: world normals (WorldSunSmooth, D249) cost 3.1-3.15 ms per frame (triangles 2.6, rebuild 0.12): 4186 draws,
  9171 triangles, ~4200 polygon lookups per frame, 40.2 polygons tested per lookup, last-polygon hits 45%; A/B
  WorldSunSmooth=0: p50 10.43 -> 7.08 ms; it lives inside prepare (5.0 vs 1.7 ms off), not in the per-stage split
  (render11 world normals lines, runs f55d_b_traveling_s1/sm0, 2026-12-14)
- Traveling rest with shadows (smooth off vs Shadows 0): +0.65 ms p50 (sun pass 0.12) (same runs)
- Start: CharShadow=0 (no model shade, no emit share wrappers): p50 7.98 -> 6.58 ms, game scene 6.16 -> 5.11, sun pass
  0.70 -> 0.52 (runs f55d_b_start_s1/cs0, 2026-12-14)
- Start model shade: 45505 shaded calls 0.0165 ms each (two model-light replicas per vertex) vs plain 0.0078: ~0.6 ms per
  frame extra; emit wrapper 12.56 M emits per run (~19k per frame), each scanning this frame's shaded ranges linearly
  (char_light.cpp emit_detour; profile line 605 alone ~0.18 ms per frame) (char_shadow exit, cpu_profile, 2026-12-14)
- Start share: 99% of shaded vertices have share/lit < 5% (props mean lit 242.7 share 1.3; characters 241.4 / 1.4): the
  lit color saturates near 242, the sun share is ~1 level (char_shadow exit lines, run f55d_b_start_s1, 2026-12-14)
- Start game-view visibility: Shadows 1 rebuilds every frame (603 x 0.414 ms) vs 0 (546 redraws x 0.247 + 57 rebuilds x
  0.509): +0.14 ms per frame (vis_cost exit lines, runs f55d_c_start_s1/s0, 2026-12-14)
- Start sun pass: 4 tiles, 0.52 ms per pass of engine RenderObjects (world layer 0.007 ms) (sun_objects lines)
- Start our draw path +0.3 ms (2.43 vs 2.13; prepare shadow/camera 0.17 vs 0.03) (cpu_cost, runs f55d_b_start_s1/s0)
- Start sum: model shade + emits ~1.1, sun pass 0.5-0.7, our draw path 0.3, visibility 0.14 = ~2.2 of the +2.3 ms
- SunViewVisFix=0 is not an A/B: the game view draws only the sea and sky (world missing), scene 0.73 ms (run
  f55d_b_start_vf0, 2026-12-14)
- hidden_work meter (occlusion replay of the game-view Z-tested draws on the final depth; self-check 0 mismatches,
  55216 both / 59006 neither): Traveling 93% of world-normal draws and 96.6% of their triangles hidden (2.7 of the 2.8 ms
  world-normal CPU on hidden triangles); Start model-shade draws 83% hidden, other draws 77% (runs f55d_h_*, 2026-12-14)
- World normals CPU path: polygon cache (4-unit cell + face axis) 3.22 -> 2.64 ms, edge planes (lookup 0.85 -> 0.43),
  fan weights (normals 0.94): 2.13 ms; still on hidden triangles -> moved to the GPU (D289) (runs f55d_i..l, 2026-12-14)
- GS world normals (gs_5_0, structured buffers): binding the GS per draw cost ~0.29 ms; kept bound, pass-through unless
  the pixel constants ask for world normals; plus a bind fast path and a transform serial for the camera key: Traveling
  p50 7.03-7.23 vs Shadows=0 6.58-6.68 (was 10.4) (runs f55d_m*, f55d_u_trav*, 2026-12-14)
- GS vs CPU images: Traveling 1500-3200 px > 2 of 2.76 M (HUD portraits, single 3D pixels), Copa ~1146 px max 25, Island
  only the animated portrait (2026-12-14)
- Model light: light_pair (one pass for visibility 0 and 1, bit-exact, test) 7.78 -> 7.43 ms Start; light memo (D290,
  99.8% hits on Start: 45429 of 45505 shaded, 45500 of 50818 plain) -> 6.53-6.62; shaded call 0.0164 -> 0.0081 ms
  (runs f55d_o*, f55d_q*, 2026-12-14)
- Memo images differ from memo off by more than run noise (doors), but memo check (recompute each hit, 8.7 M vertices, 0
  differ) is pixel-identical to memo off: a faster run changes time-driven state, not the colors (runs f55d_q_start_m0/m2)
- Object walks: ~46 VirtualQuery per frame (sun_objects "region queries"), ~2.6 us each; one cache shared per frame
  41 (no gain, reverted); never reset (unsafe, test) sun pass 0.53 -> 0.44 ms (runs f55d_s*, 2026-12-14)
- Final (2026-12-14): Traveling 7.23 vs Shadows=0 6.68 (+0.55, was +3.9); Start 6.62 vs 5.58 (+1.04, was +2.1-2.5);
  Vacas 5.58 = old paths, images = run noise (runs f55d_u_*, f55d_t_vacas*)
- Start rest (+1.0): sun pass 0.53 (4 tiles of engine RenderObjects 0.37 + walks), game scene +0.25 (visibility rebuild
  every frame +0.14, model shade rest), our draw path +0.26 (prepare shadow constants); options in ROADMAP F5.5d
- Play test 2026-12-14 (2560x1440, TestProfile=1): Traveling good, Start "~90 fps"; the test profile's char_light
  meter takes the slow light path (light memo 0 hits); automatic Start with TestProfile=1: p50 9.62 vs 6.62 ms (run
  f55d_v_start_tp1): fps judgments need TestProfile=0
- Tools: dbghelp SymFromAddr / SymGetLineFromAddr on dinput.pdb names private functions and source lines of
  cpu_profile addresses (tools/pdbsyms.py sees only public symbols); ntdll by its export table (2026-12-14)

## Dragheim, one draw per polygon (F5.6h; runs f56h_*, save Dragheim, still camera, 1500 world frames, 2026-12-16)
- The F5.6g numbers (GOG 8.18, ours 11.83) are void as a comparison: another game and a video encoder were running, and ours was 16:9 against 4:3 (process list, override.ini)
- Nothing else running, p50: GOG 4:3 5.58 (held by the 180 fps cap), ours 4:3 7.73, wide 7.78, wide Shadows=0 5.78 (frametime)
- Per frame 2847 3D draws, 2424 of them fans; 2596 changed nothing on the context since the draw before; the rest mostly a texture alone (192 of 251) (draw_merge)
- Split before (4:3): scene 5.74 with our draw path 2.32 inside, sun pass 0.90; shadows add ~2 ms (cpu_cost)
- Batch (D352): 2720 draws in 282 context draws, 2320 without prepare(); draw path 2.37 -> 1.28 ms, p50 7.93 and 8.47 -> 7.12 (b_off, b_off2, b_on; GOG 5.88 in that set)
- With the floor generation read without a lock and ddraw_api off: p50 6.58 twice, wide 6.68, DrawBatch=0 7.78, GOG 5.58 twice (c_* runs, build 6b2349bc)
- Images with the same camera: on against off 12057 px over 2 levels, on against on 8661, off against off 6215-15183: clock and animated door outlines (raw BMP compare)
- Left per frame: sun pass 0.93 (9 tiles; ~50 VirtualQuery of the object walks, 2.7% of the render thread), prepare 0.47 for ~525 draws, forced visibility rebuild 0.43 against 0.21 drawn again, fixed triangles 0.14 (cpu_cost, vis_cost, cpu_profile)

## Guberland slowdown, save Slowdown (play session, build 6b273003, test profile on, 2026-12-19)
- Minutes with slow frames: p50 5.58-7.98, p99 12.2-14.3 ms; frames of 8-20 ms average 3545 draws (under 8 ms: 1166),
  scene 4.37 ms, our draw path 2.89 (cpu_cost, gpu_cost, session log, 2026-12-19)
- At the save's spot (eye 814 114 3287) the water mirror pass alone made 2178 draws (key state line); it averages
  1.9-2.5 ms per pass, max 8.7 (water_mirror, session log, 2026-12-19)
- The plane weight counts water pixels without occlusion: quicksave #2 (447 s) shows no water on screen, yet the plane
  around it had 314693 px and the mirror ran (shot ours_save2_before_hi, water_mirror lines, 2026-12-19)
- Slowdown, still camera, 1440p MSAA 4x, 1500 world frames: p50 6.68 ms; mirror off 5.58; all water off 5.58; test
  profile on 12.53; GOG 5.58 (4:3); 5.58 = the 180 fps cap (runs f55g/base, mirror0, water0, profile, gog, 2026-12-19)
- Mirror on vs off there: 245 of 3.69 M pixels differ, on characters and shadow edges, none on water: the water in view is
  hidden; the pass makes 2175 draws, 2.48 ms of CPU (shots w00600, water_mirror exit, 2026-12-19)
- Fixed (D446, build 6b2739cb): Slowdown p50 5.58 ms, 2 visible water px, mirror 30 passes then 1470 skipped; dock
  (quicksave) 900 of 900 passes, p50 5.58 (runs f55g/gate, dock_before, 2026-12-19)

## Bootcamp start FPS drop (F5.5h, save PerformanceHorrivel)
- User settings (2560x1440, Widescreen auto, MSAA 4x, filtered textures/UI/lightmaps), still camera at the load spot:
  ours p50 8.93 ms (MaxFps 1000), GOG 5.58 (180 Hz cap); slow frames are CPU: present wait 0.065 ms, 4866 draws
  (runs f55h_full, f55h_v_gog, f55h_v_full, 2026-12-22)
- Same view, one part off at a time: Shadows=0 7.62, LampShadows=0 8.78, WaterMirror+WaterClear=0 5.78 (2376 draws),
  all four off 5.58 (runs f55h_v_nosun, _nolamp, _nowater, _alloff, 2026-12-22)
- The view shows no water, yet the mirror pass ran every frame: 1600 passes, 3.6 ms each, 2280 draws, "water hidden" 0;
  with WaterMirrorMinPx 1e8 still 0 hidden: no visible-water count was ever valid (runs f55h_v_full, f55h_minpx, 2026-12-22)
- Cause: ~170 water draws per frame (two water123 objects, 84 one-polygon draws each, plane 617 behind walls, + 2 at the
  mirror plane 464); the visible-water count had 64 occlusion queries per frame, more draws = frame dropped as unknown,
  unknown = mirror drawn (D446 rule): 700 of 700 frames dropped (meter line "visible-water count", run f55h_vis, 2026-12-22)
- Test scale 1 (ab_run "ours") hides part of the cost: 8.38 vs 8.97 ms at the user's settings; perf runs use the user's
  settings (user, 2026-12-22)
- Fixed (D515): 512 queries per frame (made on demand): bootcamp start 30 mirror passes then 1570 skipped as hidden,
  0 frames dropped; p50 8.97 / 9.28 -> 5.93 / 5.98 ms (water off 5.78 / 5.83), runs interleaved in one time window,
  old behaviour by `[Debug] WaterMirrorMinPx=0` (runs f55h_a_*, f55h_b_*, 2026-12-22)
- Same image: before vs fix 185 of 3.69 M px differ > 8, two old-build runs 140 (shots w01500 _hi, 2026-12-22)
- Visible water still mirrored every frame: AguaOceano / AguaFonte / AguaSewer 700 of 700 passes, 0 hidden, 0 dropped;
  AguaSewer has 58 water draws per frame, near the old 64 (runs f55h_reg_*, 2026-12-22)
- Run noise: two runs right after a build read nowater 8.58 vs 5.78 one hour before (background load); compare only
  runs made in one window, interleaved (runs f55h_fix2, f55h_nowater2, 2026-12-22)
- Fountain (save AguaFonte, bootcamp): mirror 100% p50 5.98, 50% 5.53-5.58, off 5.58 (two interleaved sets); mirror CPU
  1.7 ms per pass either way, 950 draws: the 50% gain is GPU (runs f55h_fonte_*, 2026-12-22)
- Play test (build 6b2b2dd1, profile off, mirror 50%, PerformanceHorrivel + fountain): 135.9 fps, p50 6.68 ms; mirror
  5032 passes, 1573 draws, 2.63 ms avg, 825 hidden; user: 130 fps at the fountain: the rest is the mirror's CPU (2026-12-22)
- Play session, AguaFonte only, mirror 50%, `WaterMirrorProps` off, MSAA 4x, walking (build 6b2d342d): interval p50
  6.93 ms; 1676 frames of 8-20 ms avg 10.20 ms: game scene 4.90, sun pass 0.85, our draw path 3.00 (parts overlap),
  2672 draws; mirror 3.05 ms avg per pass, 2474 passes, 2475 hidden, 1462 draws; user sees 90-130 fps by position
  (mm9revival.log 2026-12-24 12:27)
- Same map, `WaterMirrorProps=1`, longer walk (236 s, build 6b2d342d): 154 fps, p50 6.03 ms; frames of 8-20 ms 1527 of
  36566 (4.2%, was 1676 of 6464 = 26%; other route, not an A/B); mirror 1.678 ms avg per pass, 9394 passes, 1199 draws,
  34.6 props ours; user: better, some drops left (mm9revival.log 2026-12-24 12:38)

## Bootcamp closed gate (save PerformanceHorrivel of 2026-12-24, away from the fountain)
- User: 180 -> 145 fps with no water or shadow in view; goal for the area 170-180 fps (5.6-5.9 ms). The view is a closed
  gate at close range, noon. The older save of that name (F5.8b) is kept in re/captures/saves_old (2026-12-24)
- Still camera, user's settings, MaxFps 1000 (display caps at 5.58 ms), 1200 world frames, one part off at a time, p50:
  full 6.73 / 6.53 (two runs, noise 0.2), no water 5.98, no sun shadows 5.58 (at the cap), no lamp shadows 6.53, all
  off 5.58 (at the cap) (runs f57h2b3_spot_full/full2/nowater/nosun/nolamp/alloff, build 6b2d342d, 2026-12-24)
- Frames < 8 ms, CPU: present wait 0.30 ms, so the CPU is the limit; game scene 5.46-5.62, no water 4.93, no sun
  4.85, all off 4.09; ~3650 3D draws per frame even with all off (same runs)
- Water: the mirror pass is already skipped (hidden 1170 of 1201), but 157.5 hidden water draws per frame are still
  classified (0.295 vs 0.065 ms), drawn with waves and see-through and counted by one occlusion query each; they also
  break the draw merge; all water work together 0.55-0.75 ms (same runs)
- Sun shadows: at least 0.95 ms (the off run is at the cap): sun pass 0.39-0.40; model shade per call 0.0086 vs 0.0049 ms
  plain; world visibility list rebuilt every frame (1230 calls of 0.38-0.46 ms vs 165 with the sun off, still
  camera). The object flush (0.39) is timed only with the sun on: not a sun cost by itself (same runs)
- Fix a (F5.5ia): a water draw with the same bound state, class and plane (0.05 units) as the water draw before it
  joins its batch, one occlusion query per batch (`[Debug] WaterMerge=0` = as before); WARP: 169 of 170 draws merged,
  0 pixels differ at MSAA 0/4 and scales 1, 2.4, 3.2, same visible-pixel count (ddraw11_tests water run, 2026-12-24)
- Water match: a box per 32 polygons skips the rest; equal to the plain search on 2000 points (core_tests, 2026-12-24)
- Fix a in game, same save and settings, interleaved (runs f55ia_m0/m1/m0b/m1b, build 6b2d3ef7, 2026-12-26): 130.9 of
  157.6 water draws per frame merged; our draw path 2.33 / 2.32 -> 2.13 / 2.13 ms (submit 0.23 -> 0.10, prepare 0.89 ->
  0.81); p50 7.03 / 6.78 -> 6.48 / 6.58 ms (noise 0.25). Water match 0.295 -> 0.234 ms per frame (0.065 with water off):
  the rest of the hidden water's cost. Goal 5.6-5.9 ms not reached yet
- ? How much of the ~3650 draws lies behind the gate (hidden scenery drawn by the engine): not measured

## Bootcamp moat (user save LowFPS, 2026-12-26)
- Still camera, user settings, MaxFps 1000: p50 9.98 ms; the moat is in view, so the mirror pass runs every frame: 3.23 ms,
  2568 draws, 100 props by us, engine and the rest 2.27 ms; game scene 6.04, 5875 draws (run f55ib1_lowfps_full, 2026-12-26)
- Reflection off / on / off, same view: p50 6.62 / 10.03 / 6.53 ms (runs f55ib1_low_off1, _on1, _off2, 2026-12-26):
  the mirror is 3.4 of the 4.2-4.4 ms over the 5.6-5.9 ms goal; without it the spot runs like the gate
- User, water effects all off, walking and turning in the bootcamp: 170-180 fps falls to 130-150 at some points (2026-12-26);
  log: 445 of 10910 frames of 8-20 ms, avg 9.57: game scene 6.53, sun pass 0.90, 2481 draws (user_20261226_nowater.log)
- User walk 1 (F5.5ic, 41 s, bootcamp from LowFPS, all water options and both shadows off): 0 drops, lowest 0.25 s
  window 171.5 fps; heaviest at the moat: 3305 draws, 4.75 ms of work (engine 2.91, our_draws 1.59) of the 5.56 ms cap,
  so about 0.8 ms is left there for all effects. Data: `re/captures/user_20261226_drops1.csv`.
- User walk 2 (47 s, similar path, water and both shadows on): 26 of 46 s under 160 fps, mean there 134; 17 of the 26 s with
  the mirror pass idle. Slow ms, mirror idle: light 0.81, sun_tiles 0.35, lamps 0.10, far + static 0.08; mirror drawn: 2.31.
  `light` runs only with `[Render] Shadows=1` (char_light.cpp:1333). Data: `re/captures/user_20261226_drops2.csv`.
- Same place and view, mirror idle (only 7 windows): walk 1 -> 2: light +0.74, our_draws +0.73, sun_tiles +0.45, engine +0.44,
  visible +0.33 ms. With the water-off session (drops, shadows on) and walk 1 (none): shadows alone cause drops here.
- `light` is mostly engine work: shaded call 0.0065 ms (56 per frame) vs plain 0.0048 (38), and both hold the engine's own vertex
  call; so model shade adds only ~0.10 ms per frame. With shadows off that work is counted in `engine` (char_shadow, walk 2).
- Walk 2 draw path, frames of 8-20 ms: share scan 1.12, prepare 1.14, submit 0.13 of 2.65 ms (all frames 0.49 / 0.53 / 0.08).
- LowFPS moat, still, water off, uncapped, profile per function (`tools/profile_diff.py`): frame 7.02 ms with shadows, 5.66
  without. Found: per-vertex statistics of the share meter ~0.25 (std::max of a list = a library call per vertex), range
  lists walked whole ~0.11, two page protection changes per sun pass 0.08, ~44 VirtualQuery per object walk 0.09-0.10.
- After removing them: 7.02 -> 6.78 -> 6.23 ms, cost of shadows 1.37 -> 0.57 ms, p50 6.88 -> 6.1, sun pass 0.40 -> 0.18; shaded
  calls, vertices and clipper counts equal to the unit (runs f55ib2_p1, n1, m1, m1b, 2026-12-26)
- Shots of two runs of one build differ by 24% of pixels > 3 here (sun and clouds follow the clock): no image compare.
- The rest of the shadow cost: engine drawing for the sun, share scan and `prepare` of our draw path, light memo compare.
- User walk 3 (F5.5ib2 build, 70 s, all effects on, other path): 44% under 160 fps (walk 2: 57%). Mirror not drawn 31% (53%),
  mirror drawn 87% (64%): it costs 2.62 ms in those rows. At the moat 102 fps: mirror 3.3 of 9.2 ms of work, 5910 draws.
- Walk 2 vs 3 at matched places (21 s): 156 vs 157 fps, sun_tiles 0.30 -> 0.16 but engine and draws up: the gain of the still
  runs does not show there. Data: `re/captures/user_20261226_drops3.csv`; no visual fault (user).
- Work per frame follows the draw count (0.25 s rows): effects off 0.16 + 1.23 ms per 1000 draws (R2 0.94); all on 1.17 + 1.31
  per 1000 (mirror draws counted) + 0.73 with the mirror (R2 0.86, spread 0.92 ms, 1.15 while turning): 5.56 ms = ~3000 draws.
- Core speed is not the cause of the drops: fixed calculation 1.93 us in slow and good rows, thread ran 6.91 of 7.80 ms.
- ? Walk 2: 13 of 83 neighbour windows with the same draws differ > 1.3x in CPU work, all parts at once (walk 1: 0 of 88; walk 3: 13 of 168).
- ? Walk 2, x 8950 z -560: ~400 draws, 2 ms of work, still 131-151 fps with 4.5 ms in Present: not CPU work of the frame.
- LowFPS spot, slow turn of 1200 frames, water off: frames of 8-20 ms 120 with shadows (sun + lamp), 13 without; game
  scene of the slow frames 8.40 vs 4.65 ms (runs f55ib1_turn_on/off, 2026-12-26)
- Per yaw (60 frames each): the difference sits in the first two steps, yaw -130 to -84 (10.17 / 8.58 vs 6.00 / 5.47 ms), else
  both at the 5.5-5.7 ms display cap; those steps come 100 frames after the load, so first builds of shadow layers and lamp
  cubes may be in them (? repeat the turn with a wait first)
## Cost per draw, our side (F5.5ib5a, save LowFPS, still, water off, uncapped, build 6b2fad49, 2026-12-26)
- Before: 1133 full state preparations per frame for 3149 3D draws; 409 because nothing was kept (blended draws the water
  classifier may take), 477 because something had been set since, though 539 changed only textures and 440 changed nothing
  in the end; 237 not batchable (run f55ib5_a0)
- Old / new / old / new, frames < 8 ms: interval 6.214 / 5.638 / 6.076 / 5.627 ms, game scene 5.395 / 4.741 / 5.281 / 4.722,
  our draw path 1.806 / 1.413 / 1.806 / 1.415; p50 6.18 / 5.58 / 6.03 / 5.58 (runs f55ib5_a0, b1, c0, d1)
- The new p50 sits at the 180 Hz display cap (present wait 0.17 -> 0.28 ms): the scene time (-0.61 ms) is the real saving
- Full preparations 1133 -> 432 per frame, 443 draws bind only their textures; context draws unchanged (645 -> 642)
- Check mode with every effect on (`DrawReuse=2`): 898747 reused draws prepared in full as well, 0 changed anything but
  what was expected (run f55ib5_chk)
- Lamp table: side vertices put, found and drawn equal within the noise of two equal runs (5e-6); at most 129 different
  addresses per frame hold ~17000 puts: the engine writes the same small vertex buffer again and again
- The four cuts were measured together; by profile the lamp table is ~0.15 ms, preparation ~0.25, lock and timers the rest
- Left in our path: lamp side vertices ~0.4 ms (17000 per frame), ~105 draws after an unbatchable one, 55 after a texture of
  another kind

## Cost per draw, the engine's side (F5.5ib5b, save LowFPS, still, water off, uncapped, 2026-12-26)
- d3d.ren takes 2.37 ms per frame of its own code, ours 2.2 (mean of the profiles of runs f55ib5_a0, b1, c0, d1; samples of
  `cpu_profile.csv` minus the renderer's base in the log, grouped by the function starts of `re/exports/d3dren.c`)
- `0x1003d724` | model vertex light: 0.84 ms, the largest engine function by far; next: `0x1007f0c0` visible polygon list 0.18, vertex
  fog `0x10009220` ~0.16, `0x10080794` 0.08, object renderer `0x100241f4` 0.08 (same profiles)
- It skins and lights every vertex in x87 code even when our light memo (99.9% hits) replaces the color afterwards: that
  light is thrown away (decompile + char_light.cpp)
- Replacement without the light (`core/model_verts.h`): 2400000 vertices byte-equal to the engine's function at x87 24 and 53 bits;
  43 ns per vertex -> 4.5 (24 bits) / 9.7 (53 bits) (`model_vert_tests`)
- Engine / ours / engine / ours, frames < 8 ms: game scene 4.672 / 3.990 / 4.711 / 3.885 ms, present wait 0.33 / 0.97 / 0.29 / 1.09;
  p50 5.58 in all (180 Hz display cap): the scene time is the saving, 0.75 ms (runs f55ib5b_a0, b1, c0, d1)
- Model light calls: shaded 0.0045 -> 0.0012 ms, plain 0.0043 -> 0.0009; ~19000 vertices per frame, no call left to the engine
- Check mode in the game: 57663252 vertices compared, 0 differ (run f55ib5b_chk)
- Left in the engine, none large: visible polygon list 0.18 ms, vertex fog ~0.16, `0x10080794` 0.08, object renderer 0.08
- User walk 4 (F5.5ib5b build, 70 s, all effects on, path not the same as walk 3): better but still uneven (user); 35% under 160 fps
  (walk 3: 44%). Start view of the moat: 99 -> 124 fps (5821 / 5251 draws). Data: `re/captures/user_20261226_drops4.csv`
- Slow 0.25 s rows of walk 3 -> 4 (first 1.5 s left out): mirror drawn 49 -> 63 (of 57 / 90 rows with the mirror), mirror idle with the
  thread over 5 ms 53 -> 9, mirror idle with the thread under 5 ms 16 -> 22: the drops of plain engine work are mostly gone
- ? The third kind: 1.3-3.5 ms of thread work, 318-1755 draws, yet 137-159 fps with 3.5-5.7 ms in Present. x 8950 z -500 shows it in
  walks 2 and 4. GPU work or a lowered GPU clock: `gpu_span` holds idle gaps and cannot tell; needs GPU time per pass + GPU clock

## Moat reflection by part (F5.5ib3a, save LowFPS, still, uncapped, build 6b2ff06d, 2026-12-26)
- Baseline: mirror pass 2.779 / 2.783 ms, 2571 draws, our draw path 0.64; p50 8.03 / 8.12 with the mirror, 5.58 without (display
  cap) (runs f55ib3a_m1, _m2, _off)
- CPU profile of the pass alone (`[Debug] ProfileMirror=1`, mean of both runs, 2.64 ms named): engine 1.11, our draw path + driver
  0.93, props 0.19, characters 0.12, other 0.29 (memcpy, memset, lithtech.exe 0.064); no single large function
- Engine part: polygon walk `0x1007f0c0` 0.171, vertex fog `0x10009220` 0.161, visible-list builder `0x1007e1d0`-`0x1007e300`
  0.112 (+ the lithtech.exe tree walk 0.064), clip `0x1003f6d0` 0.079, polygon vertices `0x100668f0` 0.078 (same runs)
- Draws per pass (run f55ib3a_census): ~1660 lightmapped world polygons (site 685a2), ~545 one-pass (261ac), 277 blended fans
  (site 59ed9), ~60 character draws; at the fountain the world was 417 (water_gpu.md)
- FOGENABLE is 0 in every logged draw state of this map, yet the engine computes the fog of every vertex (run f55ib3a_m1)
- Visible list: rebuilt twice per frame because of the mirror (its own + the game view again); the engine alone does it every 100 ms.
  It also fills the per-type object lists (list head 0x1009a964, node +8 -> +4 count), so keeping a copy could hold deleted objects
- A deleted object leaves the lists by a flag the engine sets at removal, which forces a rebuild (visibility.md, 2026-12-27)
- Walk and fog in SSE (`core/world_cull.h`, `[Debug] WorldCull`): 2263830 polygons, 1200000 fog vertices equal to the engine at 24
  and 53 bits; walk 27 -> 14-15 ns per polygon, fog 9.5-10.5 -> 5.7-7.5 ns per vertex (world_cull_tests)
- In the game (`WorldCull=2`): 1401 walks, 3361219 polygons drawn, 17750524 fog vertices compared, 0 differ (run f55ib3a_chk)
- Engine / ours / engine / ours: walk + fog 0.654 / 0.423 / 0.611 / 0.381 ms per frame (game view + mirror, profile); mirror pass
  3.053 / 2.783 / 2.767 / 2.893 ms, p50 9.08 / 8.22 / 8.18 / 8.28: the 0.23 ms does not show over the run noise
  (runs f55ib3a_a0, _b1, _c0, _d1, build 6b2ff278)
- Fog keeps 0.21-0.25 ms of it: ~12700 vertices per walk, one call each; ? skipping it where FOGENABLE stays 0 not tried

## Drops with little CPU work (user walk 5, light reflection, 88 s, 2026-12-27)
- 20% of the 0.25 s rows under 160 fps (69 of 346; walk 4: 94 of 273, other path); 56 of the 69 have under 4.5 ms of work and over 1.5 ms in Present; effects off (walk 1): 0 such rows, walks 2-4: 21, 20, 47
- Clearest: x 11770 z -1289 yaw 85, 400-430 draws, 0.6-0.9 ms of work, 5.1-5.5 ms in Present, 150-159 fps; also x 9876-10023 z -1384..-1495 yaw 37, 2.4 ms of work, 121-133 fps (`re/captures/user_20261227_ssr1.csv`)
- Bootcamp fountain filling the screen: 165 fps with 1.97 ms of work and 3.65 ms in Present; effects off 180 (walks 5 and 1)
- ? GPU work or a lowered GPU clock: needs GPU time per pass + GPU clock (F5.5ib4)

## Drops by GPU pass and clock (F5.5ib4, user walk 6, all effects, keys L and P, 194 s, build 6b31c633, 2026-12-27)
- GPU clock ruled out: 2715-2820 MHz in slow and good rows alike, always the fastest state; load 97-100% in the slow rows that
  wait in Present (`re/captures/user_20261227_gpu1.csv`)
- Lamp shadows: 34% of the time under 160 fps with them on, 7% off. Still at the fountain (x 10067 z -1252 yaw 53), on / off
  three times each: 133 / 180 / 133 / 180 / 128 / 175 fps; GPU scene pass 4.5-4.8 / 3.2-3.4 ms, water pass 2.5 / 1.6 ms
- Cause: every receiver pixel inside a lamp's radius read 80 texels per lamp, also outdoors, where the lamp is in a house
- Same result from 32 texels (nine bilinear taps cover 4 x 4 texels; the visibility tap is their middle): 2097152 random points,
  max diff 1.5e-5, 18.18 -> 6.33 ms on the RTX 4060 Ti (scratch compute shader, old vs new functions, 2026-12-27)
- Lamp shadows off: the CPU drops happen only while the camera turns. Per 1000 draws, still / walk / turn / turn + walk: 1.66 /
  1.67 / 1.99 / 1.91 ms of thread time, spread evenly over our draws, engine and light; fixed calculation 1.91-1.93 us in all
- Neither turning nor the mouse is the cause: automatic run at the gate, same views and speed: most turning windows run at 180 fps,
  the mouse moved in place (6 events per frame) costs nothing, and still windows are slow too (run f55ib4_turn1, 2026-12-27)
- The drops are bursts of ~0.25-0.5 s where every part of the frame, engine code included, runs 1.3-1.8x slower: 6 of 88 windows
  there, 27 of 593 in walk 6, 17 of 188 in walk 4; the fixed calculation (one dependent chain) stays at 1.91-1.96 us
- Mechanism: another thread on the other half of the render thread's core (Ryzen 5 5600X, 6 cores, 12 threads): forced on purpose, a
  calculation that fills the core goes 1.56 -> 2.88 us (scratch test of `cpu_core`)
- In the game (4 runs of 17 s, sweeps at the gate, water and lamp shadows off, build 6b31cb40, runs f55ib4_core_a0, b1, c0, d1):
  cost per draw follows the load of the other half (correlation 0.80 / 0.75 without the guard) and the core-filling calculation
  (0.93 / 0.80); the worst window: 137 fps, other half 72% busy, calculation 2.43 us against 1.5
- `[Debug] CoreGuard=1` (own core for the render thread) off / on / off / on: slowdown windows 1 / 0 / 2 / 0, windows under 160 fps
  2 / 1 / 3 / 1, worst cost per 1000 draws 1.86 / 1.30 / 1.52 / 1.32 ms, mean 1.12 / 1.11 / 1.11 / 1.09: the worst is milder, few events
- With the guard the other half is still 32-54% busy in the first seconds after the load: CPU sets do not hold back other programs
- User walk with the guard and the new lamp shadows (all effects, bootcamp + ThjorgardCity, build 6b31cb40, 2026-12-27,
  `re/captures/user_20261227_core1.csv`; other path than walk 6, so no exact comparison): rows under 160 fps 19% -> 4% (21 of
  486), slowdown bursts 4.5% -> 2.2%; user: fewer drops, not gone; tavern fast; wall shadow right; no sound stutter
- Those 21 rows: 11 with the full reflection (moat view, x ~12000 z -300, 3750-5900 draws, mirror 2.0-2.4 ms, 134-160 fps),
  4 waiting for the GPU, 3 with the other half of the core busy (35-51%), 3 plain CPU (x 8566-8746 z -1950 yaw 77, ~3500 draws)
- ? Which thread or program lands there; ? two frames of 60-65 ms in ThjorgardCity (x -211 z 340), cause not checked
