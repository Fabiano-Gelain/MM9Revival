# Prop shadows and the character/prop split (F5.5)

Subsystem: which models are characters or props, and how props cast and receive sun shadows through a cached
static layer drawn by the engine from a far sun camera (D201-D207; parent: sun_lighting.md). Meters: `object_list`
(`sun_check.py --objects`), `static_layer` (`[Debug] SunObjects=1`: per-cascade lines, census per prop, images
`shots\static_props0/1.bmp`), shadow-only view.

Status: partial (F5.5: props draw into two orthographic cascades rebuilt in world space; blended draws need forced Z
write; engine model shadow skipped in our passes).

## Static prop layer (F5.5, D201-D207, save Teste Sol)
- Engine model shadow 0x1002e2f0 crashes in our private scenes: props with its switch on (braziers) read the null
  global 0x1009419c at d3d.ren+2e787 (fault + disassembly, run f55_view1, 2026-12-08)
- `0x10005ec0` | copies every console variable (cvar list 0x10094280, value by name through the console) into its
  int/float globals before each scene: MaxModelShadows (0x100902e4) cannot be lowered for one pass (disassembly,
  run f55_view2 crashed the same way, 2026-12-08)
- `0x1002a182` | model draw calls 0x1002e2f0 only when [esi+0x66c] & 2 (`je +7` at 0x1002a18a); turning that je
  into jmp during our passes removes the crash (run f55_view3, 2026-12-08)
- Teste Sol: 149 props in the near cascade (half 1024), 358 in the far one (half 4096); first draws 28 / 22 ms
  (RenderObjects of the whole list); 17781 vertices, rebuild z error 0, lowest rebuilt y of the first draws 7712-7748
  (ground ~7733) (static_layer lines, runs f55_view3/6, 2026-12-08)
- One RenderObjects call per prop: every listed prop makes draws (trees 3, lampposts 2, bookcases 1); trees and
  lampposts draw blended with Z write off (50 of 335 draws), so they were missing from a depth-only layer; forced Z
  write + alpha cut at 128 on blended draws puts them in (census line + static_props0.bmp, runs f55_view9/10,
  2026-12-08)
- Object flags do not tell what the engine draws blended: trees 00001001, lampposts 00003001, bookcases 00003003
  (object_list, run f55_view7, 2026-12-08)
- Shadow-only view after the fix: leaf shadows of the street trees and the fence on the house wall, tree crowns
  shade themselves (props are receivers) (shot w00180, run f55_view10, 2026-12-08)

- Camera distance 12000 drew 0 props in BOOTCAMP (sun straight down; 10 + 145 listed), 4000 drew 32 + 206 draws:
  default 4000, props up to 1500 toward the light kept in the frustum (static_layer lines, runs f55_va_all, f55_va_d4k,
  2026-12-08)
- Frame cost was the object walk, not the layer: a VirtualQuery per object per pass (~500 objects) cost ~6 ms on Teste
  Sol even with the layer never read (PropLookup 0: p50 14.5 ms vs 7.8 off); one query per memory region: off 5.58,
  on 6.62 ms (runs f55_ts_nolook, f55_ts_off2, f55_ts_all3, 2026-12-08)
- Props as receivers cost the rest: PropReceive 0 = 5.58 ms; the engine light run twice per prop (40437 extra calls,
  0.0145 ms each); with soft light on the engine runs once and the replica gives both colors: 0 mismatches against the
  slow way over 40437 calls (`[Debug] CharShadeCheck=1`), 0.0098 ms per call (runs f55_ts_norecv2, f55_ts_check,
  f55_ts_all5, 2026-12-08)
- Receivers limited to the near cascade (far props keep the engine light): Teste Sol p50 5.68 vs 5.58 ms off (two runs
  each), Vacas 5.58 vs 5.58 (runs f55_ts_all6/7, f55_ts_off5/6, f55_va_all4, f55_va_off3, 2026-12-08)
- A/B Teste Sol (2560x1440, shots 180/300/600): 105150-106141 pixels darker (mean 47 levels): tree and fence shadows on
  the house wall and sidewalk; Vacas: 58815-122878 darker (mean 32-46): tree shadows under the trees and on the cliff,
  tree crowns shade themselves; brighter pixels = cow animation (abdiff numpy + sheet, 2026-12-08)
- Walking (Teste Sol, up arrow 800 frames): near cascade redrawn every ~1 s (moved, 230-250 units), 2.7-3.0 ms each;
  first draws at load 17 / 15 ms; p50 5.58 ms (static_layer lines, run f55_walk, 2026-12-08)
- Characters shade characters and themselves (D202): unit test (under another 127, own surface 255); shadow-only view of
  the Teste Sol woman: soft self-shade, no stripes (shot w00180 crop, run f55_view10, 2026-12-08)
- Play test (build 6b18b6ac, bootcamp then Sturmfordcity, 6 shots): tree and lamppost shadows on ground and walls
  look right; reported: violent freezes when turning the camera; branches seen through trunks; hay bales and fences
  cast nothing; props inside a tree shadow stay lit; trunks not shaded by their own crown; buildings cast nothing but
  receive prop shadows (play test + shots f008547-f026949, 2026-12-09)
- Static redraws in that session: 86, 3-25 ms each, none inside the freezes; freezes (100-3491 ms, "other") are slow
  presents (up to 674 ms) and 3 hangs with the render thread waiting in ntdll under AcGenral.DLL (from DINPUT, IMM32,
  d3d11, nvwgf2um), +draws 237-411 over 3 s; FTH not applied, disk space fine (triage, 2026-12-09)
- HayBale01.ABC is listed as a prop (nodes 7, anims 1, flags 00003001) in bootcamp, yet its shot shows no shadow
  (object_list + shot f012738, 2026-12-09)
- Share meter (Teste Sol): mean lit / mean sun share per vertex: characters 168.5 / 32.8, props 179.4 / 31.9; per model
  Tree04 190 / 15 (8%), Bench_Stone01 171 / 24 (14%), Lamppost4 210 / 19, PeasantM6 184 / 25, cat 168 / 52: the
  engine's model ambient already holds the sun, so the share alone barely darkens a model while the ground loses 60%
  (char_shadow share lines, run f55_share1, 2026-12-09)
- Model shade like the ground (D208): A/B ModelShade 1 vs 0, 2560x1440: 189886 / 200154 pixels darker (mean 19-20
  levels): trees, fence, the woman's shaded side (runs f55_mg1 / f55_mg0, 2026-12-09)
- Start delay (D209): SunViewDelay 2: static layer and character map 15 ms after the load (scene 3) in Teste Sol and
  Vacas, was ~770 ms (scene 121) plus 120 scenes; no fault (runs f55_delay2_*, f55_mg1, 2026-12-09)
- Freezes: the first runs of a build with new shader bytecode had 0.85-1.1 s "other" stalls after the load (hang
  sample: render thread in ntdll under AcGenral from d3d11); 4 reruns of the same build: none (runs f55_delay2_*,
  f55_hang1-5, 2026-12-09); ? driver compile on first use of a shader (same finding as 2026-12-08), not proven yet
- Play test 2 (build 6b19de66, Sturmford): 3 hangs of 1-1.4 s; every thread sampled: the render thread waits in
  RtlEnterCriticalSection under AcGenral hpTakeSem <- __HeapFree <- NS_EmulateHeap::APIHook_RtlFreeHeap <- d3d11.dll
  (the shim's single heap lock); 7 new nvwgf2um threads at RtlUserThreadStart; no thread busy in our code (hang
  "other thread" lines + public PDBs of ntdll/AcGenral/KernelBase, 2026-12-09)
- Flicker (play test 2: crowns, trunk bases, indoor tables blink with a still camera): reproduced in Teste Sol, 8
  shots at a still camera: 3460 crown pixels change; GOG backend: crown steady; the crown's last draw is translucent
  (blend 5/6, Z write off) and its vertex count changes per frame (54, 30, 21): several models per draw, split
  differently each frame; with D208 every pixel of a share draw took the ground factor (render11 pick, runs
  f55_flick1/2, f55_flick_gog, 2026-12-09)
- D211 marked receiver vertices: crown pixels changing 3460 -> 108 (rest: lantern and portrait animation) (run
  f55_flick3, 2026-12-09)
- Shader disk cache: main menu 14156 ms (cache filled) -> 2484 ms on the next start, 15 shaders loaded (runs
  f55_sc2_1/2, 2026-12-09)
- FPS, Vacas, camera turn 12/frame for 1100 frames, 180 fps limiter: steps >= 9 ms 13-16% with shadows on, 0.6% off;
  turning off one part (props, model shade, receivers, character casters) leaves 9-15%: the cost is common to all
  parts (pace steps, runs f55_fps_all/off/noprop/nomshade/norecv/nochar, 2026-12-09)
- Not the visibility rebuild: d3d.ren 0x1007f0c0 rebuilt every frame (vis_refresh) costs 0.40 ms avg, max 3 ms
  (vis_cost meter, run f55_fps_all3, 2026-12-09)
- Not the GPU: shader cost bits ShadowCut 1/2/4/7 leave 13-15% steps >= 9 ms; GPU sun pass 0.11 ms p50, 2.6 ms p99
  (gpu_cost meter, runs f55_fps_g_*, f55_fps_h_all, 2026-12-09)
- CPU per frame (cpu_cost meter), frames of 8-20 ms: game scene 7.2-7.6 ms, of it our draw path 4.5-4.7 (prepare
  2.9-3.1, submit 1.2, share scan 0.12), object flush 2.0; sun pass 0.9; frames < 8 ms: draw path 0.9; shadows off:
  draw path 1.35 ms per present vs 1.55 on (runs f55_fps_m_cache, n_n1/2, l_off, 2026-12-09)
- Bind cache (D213): state calls skipped when the bound value is the same in the epoch, shadow layers kept bound,
  camera cached: steps >= 9 ms 2.2-2.7% (BindCache=0: 15.6-17.3%), frames 8-20 ms 149-164 vs 227-243, their draw
  path 3.6 vs 4.6 ms (runs f55_fps_n_c1/c2 vs n_n1/n2, 2026-12-09)
- Bind cache image check, Vacas still: cache vs none 1793 px > 15 (clock 6:40 vs 6:41, cows moved: game time, not
  drawing); same build twice 102 px (runs f55_fps_p_on/p_on2/p_nc, 2026-12-09)
- Heavy Vacas spot (save of 2026-12-09 22:15), still camera, steps: shadows on 7.2-7.3 ms, BindCache=0 8.4,
  shadows off ~6.0, GOG backend 5.6 (limiter); ~2800 draws per frame; steady frames on: scene 5.2 ms (our draw path
  3.0: prepare 1.6, submit 1.0), sun pass 0.64; off: draw path 2.5 (runs f55_fps_p_*, q_on, r_*, r_gog, 2026-12-09)
- Prepare per present by stage (on / off): states 0.39/0.38, shadow+camera 0.37/0.20, vertex constants 0.16/0.14,
  pixel constants 0.54/0.37, pixel binds 0.20/0.20 ms: no single hot spot (run f55_fps_r_on/off, 2026-12-09)
- Lamp post seen through a tree trunk (play test 3, save Poste): the GOG backend shows it the same: stock (runs
  f55_poste_gog / f55_poste_ourslight, 2026-12-09)
- Tavern table flicker (save Mesa): the near table top alternates (64,54,31) / (25,22,12) across 8 still shots, GOG
  steady (58,49,27); the engine's sun visibility is 0 on every indoor prop and on the peasant (Table_Bench 840/0/0
  calls), so the stock image has no sun on them; our share + model shade darkened them in some frames (render11 pick,
  char_shadow share model lines, runs f55_mesa1, f55_mesa_pick, f55_mesa_vis2, 2026-12-09)
- D214 (engine visibility 0 = engine light, no share): table steady (58,49,25) in 8 shots, changed pixels 2676 (the
  peasant's animation; GOG 989); Vacas outdoors unchanged (204 px, cows) (runs f55_mesa_fix1, f55_fps_q_on, 2026-12-09)

## Characters vs props
- Server classes in object.lto: AIBase, AISwimFly, AIGibber, AIRail and other AI* (strings, 2026-12-07)
- Old man = models\PeasantM2.abc, object flags 00003083, model shadow switch +0xd4 = 0 (effects.md, 2026-12-06)
- `0x43d557` | model data: +0x78 nodes (flat array +0x70), +0x3c pieces, +0x64 vertices, +0x16c animations, +0x1d0
  child models (loader 0x442f39..0x43d557) (decompile, 2026-12-07)
- Old man PeasantM2: nodes 45, pieces 2, vertices 357, animations 62, children 3, object flags 00003083
  (caster_class, run f53a_m3, 2026-12-07)
- Object flags alone do not tell characters: scroll-open (prop) has 00003083 like the peasants; gezzampt and
  EvileyeTerror (monsters) have 00002001 like props (model_light logs, 2026-12-06..07)
- The Start hall shows no prop from the start position, even turning (shots f53a_m3): props need a camera-independent
  object list (F5.3a2) (2026-12-07)
- `0x44be10` | object manager (client: client manager +0x1f4, 0x40f522): per object type t (0..10) a list header at
  om + (t + 0x22) * 0x10: +0 count, +4 sentinel link (next +0, prev +4); each object links at +0x7c, data +0x84 = the
  object (insert at tail); `0x44bedf` unlinks (decompile, 2026-12-07)
- Client manager pointer at 0x494ac0 (0x407e8d passes it to 0x40f232). Object: +0x88 flags, +0xb8 id word (0xffff =
  client-local), +0xbc type byte (1 model, 2 world model, 5 camera, 9 container), +0x16c position (`0x44aff4`), model
  objects +0x1cc model data (`0x41ae6d`; +4 file name) (decompile, 2026-12-07)
- Start (BOOTCAMP), 120 scenes after load: types 0..10 = 5, 183, 108, 98, 1, 1, 0, 0, 0, 7, 0 objects, each count equal
  to the walk; 183 models of the whole map, not only the drawn ones: 41 prop files listed never drawn (object_list,
  run f53a2_m1, 2026-12-07)
- Character vs prop by model data: characters 27-95 nodes and 9-62 animations (peasants, monsters, player.abc); props
  2-10 nodes and 1-5 animations (chests, dummies, racks, scroll, table: animated, so "anims > 1" fails). Rule: nodes
  >= 20 and animations >= 8 = character (object_list, run f53a2_m1, 2026-12-07)
- ? Flags bit 0 clear on player.abc (0000b482, 00072000) and on EvilSorcerer, monk, one EvileyeTerror (00000082):
  likely hidden objects (not casters); the engine meaning of the bit is not checked (object_list, run f53a2_m1,
  2026-12-07)
- Play test (build after D214, Sturmford): church furniture blinks from one spot with a still camera; no save;
  other indoor cases fixed by D214 (seen in game, 2026-12-09); milestone F5.5c
- Church (save Church, 2026-12-11): the altar (Podium01, engine vis 0, 78 units from the camera) gets a sharp dark
  wedge while turning, not when still; not in Shadows=0 nor GOG (runs f55c_turn_on/off/gog); shadow-only view paints
  it as a shaded model (specular RGB > 0); the podium draw holds 4-8 vertices with a share, all on the screen edge
  (y 599.9 or x 0), values like 0x5dfe27 / 0x000001 (render11 pick specular, run f55c_pick3)
- Ruled out: share from another model's light output or a stale own buffer (writer trace: 0 foreign, 0 stale of
  5.6 M emits, runs f55c_trace, f55c_trace2)
- Cause: the screen clipper 0x100381c0 (draw context +0x450, set at 0x1003d05b; fastcall ecx planes, edx = &vertex
  pointer, stack &count, ret 4) copies inside vertices whole but gives new vertices only x/y/z, diffuse and fog alpha
  (+0x13, +0x17): their specular RGB is what an earlier clip left in its global buffer (disassembly, 2026-12-11)
- Fix: wrapper rebuilds the new vertices' share from the input polygon (core/sun_rule.h clipped_share, screen-space
  interpolation); Church at the same camera: podium pixels darker than Shadows=0 by > 30: 327 before, 0 after
  (runs f55c_turn_on w200 vs f55c_step_on/off w195); per run ~135 k clips, ~81 k vertices rebuilt (2026-12-11)
- Flicker of trunk base and crown top at a still camera (play test 2026-12-13, save Copa, Island 07:20 and 08:05: "pisca o
  tronco e a copa superior"): the tree's translucent batch draw holds 6-72 vertices per frame; its first 27 (pieces at
  the screen edge) were never named as shaded bytes; when the batch held only them the draw lost the character shader
  (share draw 0, pixel 0d0906 vs 733319) (render11 pick + share bytes line, runs f56b2f_r2, c0, f0, 2026-12-13)
- Clipped-polygon path of the 0x20-byte vertex: emit (+0x444) into a fixed polygon buffer (~0x001A9xxx), clipper
  (+0x450, 0x100381c0) into its own fixed buffer (~0x001AAxxx), then `0x10038130` (+0x44c, set at 0x1003d04e) copies
  each corner (32 bytes whole, specular included) into the draw buffer (0x1003c440..0x1003c48c, 0x1003b673..); the
  0x28-byte vertex uses 0x10038170 and clipper 0x10039720 (disassembly + ClipLog run f56b2f_c2, 2026-12-13)
- `0x10038130` | clipped vertex copy | fastcall ecx = draw vertex, edx = clipped vertex, ret; no caller reads ecx after
  (call sites 0x1003b673-0x1003b6ac, 0x1003c443-0x1003c47c) (disassembly, 2026-12-13)
- Fix (D250): copy wrapper names the destination when the source lies in the last clipper output whose input was
  named and carried a share; Copa 30 still frames, normal view, box 150,0-700,600: 07:20 11 of 29 pairs changed (max
  1489 px) -> 0; 08:05 9 of 29 -> 0; p50 5.58 vs 5.58-5.62 ms; ~33.5 k copies named per run (runs f56b2f_g*, 2026-12-13)
