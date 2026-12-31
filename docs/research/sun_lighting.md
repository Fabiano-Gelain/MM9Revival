# Sun lighting and shadows (F5.3 restart)

Subsystem: where the sun, day/night and the scene's light come from, and how our layer can light and shadow the world
and models by a dynamic sun without depending on the camera (D117-D120). Meters: static `re/exports/*.c`,
`tools/wprops.py` (world objects), `model_light` (runtime sun per model), `render11 census` (passes), `sun`,
`world_geo`, `caster_class` (F5.3a, `tools/sun_check.py`), `object_list` (F5.3a2, `sun_check.py --objects`),
`sun_objects` (F5.3a3, `[Debug] SunObjects=1`), `sun_map` (F5.3b1, same key; `sun_check.py --sunmap`).

Status: partial (F5.3a: engine sun, clock and whole world geometry measured on BOOTCAMP; F5.3a2: client object
list and the character rule measured; F5.3a3: the engine draws the characters from our sun camera into an offscreen
map, game frame unchanged; F5.3b1: two-layer sun map (character Z + world Z from the same camera) checked on
STURMFORDCITY, save Teste Sol; F5.3b2: character shadows on the lightmap pass, A/B diff only near characters).

## Why the first F5.3 failed (effects.md, D117)
- Casters were copied from the camera's model draws: already culled, clipped and back-face dropped for the camera, so
  the shadow changed with the camera; every engine patch to undo that opened a new bug (effects.md F5.3b, 2026-12-07)
- The map held casters only: a receiver below any caster was shadowed, through counters and floors (code, 2026-12-07)
- Every model was a caster (trees, props): 40-53 per frame outdoors, 64-tile atlas overflowed (log, 2026-12-07)

## Sun per map (world files, `tools/wprops.py`, WORLDS.REZ extracted)
- World object property record: word name length, name, byte type, dword flags, word size, data; rotation = pitch,
  yaw, roll radians + 1 float (BOOTCAMP.DAT bytes, 2026-12-07)
- 15 of 45 worlds have one `StaticSunLight` (Pos, Rotation, InnerColor, OuterColor, BrightScale, Bias): the sun the
  lightmaps were baked with (wprops, 2026-12-07)
- BOOTCAMP: StaticSunLight pitch 90 deg (straight down), InnerColor 255 255 206 = the runtime sun color model_light saw
  on the old man (255 255 206, dir (0, 1, -0.01) in model space): the engine loads the map's sun (wprops + effects.md,
  2026-12-07)
- Sun pitch per map: 90 BOOTCAMP, DRAGONSTADIUM; 84 GREATGATE; 83 INVENTASTORCA; 80 RUINEDTEMPLE; 76 TEMPLEOFHONK;
  60 CHASMOFTHEDEAD, GUBERLANDCITY, STURMFORDCITY, THEARENA, THJORGARDCITY; 41 ARSLEGARDCITY; 106 DRANGHEIMCITY and
  102 THRONHEIMCITY (with roll); 0 VERHOFFINRUINS (wprops, 2026-12-07)
- Sun colors: 255 white in 10, 192 (THEARENA, VERHOFFINRUINS), 216 INVENTASTORCA, 200 DRANGHEIMCITY, 100
  CHASMOFTHEDEAD; BrightScale 1 and Bias 1 everywhere (wprops, 2026-12-07)
- The large outdoor maps have no StaticSunLight: ISLEOFASHES, STURMFORD, GUBERLAND, YORWICK, FROSGARD, DRANGHEIM,
  THJORGARD, THRONHEIM, LINDISFARNE, AFTERWORLD: their lightmaps hold no sun (wprops, 2026-12-07)
- ? Pitch over 90 (DRANGHEIMCITY, THRONHEIMCITY) and 0 (VERHOFFINRUINS) look like editor quirks; the runtime engine sun
  for those maps (`sun` meter) decides what the bake used (2026-12-07)
- World header info string: "AmbientLight 80 80 80 ; PBlockSize 2048 ; LMGridSize 64; MaxLMSize 32" (BOOTCAMP.DAT,
  2026-12-07)
- About 50 `DirLight` objects in BOOTCAMP: spot lights (FOV 60, LightRadius, InnerColor/OuterColor), not the sun
  (BOOTCAMP.DAT bytes, 2026-12-07)

## Engine sun at runtime (F5.3a)
- `0x49dd40` | RenderStruct (g_Render, the pointer RenderDLLSetup keeps at d3d.ren 0x10094fd0): +0x130 sun direction
  (0x49de70), +0x13c sun color (0x49de7c), both floats; d3d.ren 0x10078ca4 reads them per model (decompile, 2026-12-07)
- `0x406873` | ILTClient sets the sun direction: normalized, (1, 0, 0) when too short; initial value (0, -2, -1)
  normalized (0x40a83a at engine start) (decompile, 2026-12-07)
- BOOTCAMP (save Start): engine sun dir (0, -1, 0) (Y up: straight down), color 255 255 206 = the map's StaticSunLight
  (pitch 90, InnerColor); +0x148 = 0 (sun meter, run f53a_m3, 2026-12-07)
- SceneDesc +0x1c = 30 30 30 (the add/ambient model_light shows), +0x28/+0x38/+0x44 = 0, light scale +0x50 = 1 1 1 on
  BOOTCAMP (day and night alike: NightLightScale 255) (sun meter, run f53a_m3, 2026-12-07)
- `0x100549d0` | cshell clock object (pointer 0x100d9f40): raw dwords +0x30 seconds, +0x34 minutes, +0x38 hour; Start
  loads at 11:11 and the clock runs about 30 game seconds per 120 scenes (sun meter, run f53a_m3, 2026-12-07)
- `0x10054a50` | clock advance (sec, min, hour, day, month, year): each field adds with carry into the raw dwords
  (0x10054bf0/c30/c70...), then `0x10054990` rebuilds total seconds +0x28 from the raw fields; the pm flag +0x48 is
  made by the getter (0x10054d60) from the raw hour; the minute tick (0x1002c6xx) and the inn's "to 7 am"
  (0x10029020, then 0x10054240 tells the 7 party members the new total) go through it (decompile, 2026-12-12)
- Consequence: the time of day lives in the cshell clock raw fields; writing hour/min and calling 0x10054990 sets
  it as the game's own advance does (without the party notice) (decompile, 2026-12-12)

## Day and night
- Moved to [day_night.md](day_night.md) (clock, light scale, stock night tint, F5.6b1) (2026-12-12)

## Engine paths for camera-independent geometry
- `0x407e8d` | ILTClient +0x34 RenderObjects(camera, list, count): needs the renderer up (0x49dd84) and IsIn3D
  (g_Render +0xa0); camera type 5; `0x40f232(cm, camera, 2, list, count)`; RenderCamera (+0x30, 0x407dbb) calls it
  with mode 1 and no list; 0x40f232 is their only caller (disassembly, 2026-12-07)
- `0x40f232` | returns at once while client manager +0x1990 is set (it sets it around RenderScene): RenderObjects
  cannot run inside the game's RenderScene (our on_scene); it must run after RenderCamera returns, before End3D
  (decompile, 2026-12-07)
- `0x407dbb` | RenderCamera(camera) cdecl: renderer up (0x49dd84), IsIn3D (call [0x49dde0]), camera type 5, then
  `0x40f232(cm, camera, 1, 0, 0)`; returns 0 = drawn, 0x49/0x4b/0x3c = refused (disassembly, 2026-12-07)
- `0x10090c60` | cshell makes its camera with ILTClient +0x260 (`0x4093e7` CreateObject, cdecl, ObjectCreateStruct
  0x484 bytes): +0 type word 5, +4 flags 1, +0x18 scale 1,1,1, +0x24 rotation 0,0,0,1 (x,y,z,w), rest 0; returns
  the object (decompile, 2026-12-07)
- `0x40944c` | ILTClient +0x264 RemoveObject(obj): client-local objects only (id +0xb8 == 0xffff) (disassembly,
  2026-12-07)
- `0x4094d2` | ILTClient +0x274 SetObjectPosAndRotation(obj, pos*, rot*) -> `0x41b0f0`: position +0x16c (`0x44aff4`
  also sets the box), rotation quaternion +0x9c..+0xa8 (decompile, 2026-12-07)
- `0x409bd9` / `0x409af9` | SetCameraRect / SetCameraFOV: plain stores into camera +0x1a0, +0x188..+0x194 / +0x198,
  +0x19c (FOV clamped to [0.0314, 6.2518]) (disassembly, 2026-12-07)
- `0x40f232` | camera rect: +0x188..+0x194 unless fullscreen (+0x1a0), then 0,0,screen size (decompile, 2026-12-07)
- `0x10013550` | d3d.ren RenderScene: no Clear of its own; refuses while in optimized 2D (0x10095b34); draws through
  0x1000fb64 (decompile, 2026-12-07)
- `0x40f232` | SceneDesc +0x00 draw mode, +0xdc object list, +0xe0 count, +0xa4 rect, +0xb4/+0xb8 FOV, +0xc0
  position, +0xcc rotation (camera.md + decompile, 2026-12-07)
- Consequence: d3d.ren can draw only the listed objects (the characters) from any camera, skinned, lit and transformed
  by its own code: a sun camera gives the casters without the player camera's culling (decompile, 2026-12-07)
- `0x10018ad0` | CreateContext: context +8 = the main world; lightmaps paged from it (decompile, 2026-12-07)
- `0x100607d0` | main world +0x194 = world models (each +4 = BSP), +0x198 count; BSP +0x88 surfaces (0x30 bytes each),
  +0x8c count; +0xa0 polygon pointers, +0xa4 count; polygon +0x14 flags (decompile, 2026-12-07)
- Consequence: the whole world (every polygon, not only the visible ones) is in memory at CreateContext in world space
  (decompile, 2026-12-07)
- `0x422287` | polygon +0x50 vertex count (word), +0x54 vertex entries of 0x18 bytes, first dword -> position (3 floats,
  world space); BSP +0x88 entries (0x30 bytes) list the same polygons at +0x20/+0x24 (decompile, 2026-12-07)
- BOOTCAMP walked at CreateContext: 168 world models, 16450 polygons, 63259 vertices, 30359 triangles (fans), box
  4608 -320 -4352 .. 25024 2048 12224; model 166 (8540 polygons) and 164/167 hold the main geometry, the other 165 are
  small (doors, frames: 5-24 polygons); polygons up to 24 vertices; 0 unreadable (world_geo, run f53a_m3, 2026-12-07)
- Every census world group (lightmap pass, site 664ad) of the shot frames lies inside the walked box: 12 of 12; the walk
  takes 53 ms once per load (twice per save load: CreateContext runs twice) (sun_check, run f53a_m3, 2026-12-07)
- `0x1007f0c0` | d3d.ren world visibility: the visible-leaf list (0x1009a964, count 0x1009a988) is rebuilt only when
  timeGetTime() - last (0x1009a960) >= interval (0x10094edc = 100 ms) or forced by flags; otherwise the last list is
  drawn again (decompile + sun_objects log, 2026-12-07)
- `0x1000fb64` | in draw mode 2 (RenderObjects) the renderer empties that list (`0x1007f640`) before drawing the
  listed objects (decompile, 2026-12-07)
- Consequence: after a RenderObjects call the next game scene drew no world until the 100 ms timer ran out: 90 of 543
  draws in ~90% of frames, seen as fast flicker (sun_objects frame lines, run f53a3_m3, play test, 2026-12-07)
- Setting `last` back past the interval after each RenderObjects makes the next game scene rebuild the list: 0 frames
  without world, frame 600 differs from a run without the pass by 0.006% (the animated old man only) (runs
  f53a3_m7_fix vs f53a3_m1_off, 2026-12-07)
- d3d.ren is relocated at run time (seen at 0x0785xxxx): its globals are reached through the operands of a
  byte-checked instruction (d3d.ren+0x7f10c `mov eax,[last]; mov edx,[interval]`) (sun_objects log, 2026-12-07)
- RenderObjects goes through the renderer's RenderScene slot: scene observers (scene count, last camera, widescreen
  FOV, ui2d) saw the sun scene until it was made private (render_attach::set_private_scenes) (shot line of run
  f53a3_m1_on, 2026-12-07)

## Sun camera (F5.3a3, sun_objects)
- Own camera object made with CreateObject (type 5) once per world, kept while it is in the object manager's type-5
  list; SetObjectPosAndRotation + SetCameraRect (0,0,512,512) + SetCameraFOV, then RenderObjects with the visible
  characters within 1500 units of the player camera (sun_view.cpp, 2026-12-07)
- Start, sun (0,-1,0): camera 2000 above the characters' center, FOV 22.6 deg (800 units across), quaternion (0.707, 0,
  0, 0.707) looks straight down: 10 of 23 characters listed (5 hidden, 8 farther), RenderObjects returns 0, 29-37
  draws, ~3000 vertices, 0 clears, 0.17 ms per pass (0.62 ms at 2560x1440 widescreen) (runs f53a3_m1_on, m9_wide,
  2026-12-07)
- The sun view image shows the characters from above (silhouettes, arms, weapons), dark (engine lighting does not
  follow the camera; coverage is what a shadow map needs), 2892 non-black pixels of 1024x1024 (run f53a3_m1_on,
  2026-12-07)
- With a camera inside the world (distance 300) the missing-world frames were the same: not a camera-outside-world
  effect (run f53a3_m4_d300, 2026-12-07)
- `0x1002e2f0`/`0x10031d30` | the engine's own projected model shadow exists (effects.md); it is a per-model blob
  projected onto nearby world polygons: a fallback for characters, no base for a sun (decompile, 2026-12-06)

## Two-layer sun map (F5.3b1, save Teste Sol = STURMFORDCITY)
- BOOTCAMP (save Start): the old man stands inside the temple, engine sun visibility 0 in every model_light line;
  outdoor trees on Island 2 show 1.00 (logs f50/f52, 2026-12-07)
- STURMFORDCITY engine sun (0.388, -0.866, 0.315) = 30 deg from vertical, color 255 255 255 (map StaticSunLight
  pitch 60, white) (sun meter, run f53b1_m1, 2026-12-07)
- During RenderObjects d3d.ren sets VIEW/PROJ for our camera (position and forward equal ours) but leaves the device
  viewport at the game's full screen (0 0 1067 600); its CPU transform maps the camera rect (0..512): pre-transformed
  vertices are in rect space (pass camera line, run f53b1_m2, 2026-12-07)
- Sun PROJ: p11 = p22 = 1/(far tan(fov/2)), p34 = 1e-05 (far 100000), p43 = -7.0e-05 (near 7): the same 1/far
  scaling as the game camera; vertex z = PROJ z exactly (z_err 0) (run f53b1_m3, 2026-12-07)
- Character origins (object +0x16c) projected by the pass camera land on a character texel at 0.0 px for 9 of 9 drawn;
  the cat (cat.abc, char by the rule) is listed but not drawn by the engine (runs f53b1_m3/m4, 2026-12-07)
- With SunViewHalf 1200 (62 deg FOV) 10 of 12 listed characters are inside the map, 25-27 draws, ~2180 vertices,
  RenderObjects 0.05-0.26 ms per pass once warm (first pass 5-10 ms) (runs f53b1_m3/m6, 2026-12-07)
- STURMFORDCITY world: 650 world models, 19371 polygons: flags 0001/8001 10518 (20851 triangles) kept, flags 0000
  8853 (17652 triangles) left out; walk 17.6 ms with a region cache (358 ms with one VirtualQuery per read) (run
  f53b1_m6, 2026-12-07)
- Flags 0000 polygons add thin strips, beams and slanted planes over the streets in the world layer (50395 texels
  differ) (runs f53b1_m4 vs m5, 2026-12-07); answered below (F5.3b3 flag census)
- World layer: 20851 triangles drawn into a 1024 D32 Z with VIEW*PROJ, pixels above the cut dropped; cut = highest
  character vertex rebuilt by the pass camera (8101) + 32; world depth 0.99414..0.99768 (run f53b1_m4, 2026-12-07)
- Classes at each found character texel: 4 lit (world below, farther from the sun), 5 hidden (world nearer: Bjarni
  and 4 others inside houses whose upper floor/roof is below the cut); 0 lit without world below (runs
  f53b1_m3/m4, 2026-12-07)
- Consequence: walls are cut at the characters' height (D156) while the baked lightmap holds full-height building
  shadows: a character shadow may fall inside a baked shadow (double darkening) near walls; F5.3b2 must check
  receivers against the baked shadow or accept it (2026-12-07)

## Character shadows (F5.3b2, save Teste Sol)
- `0x100a7240` | the day/night blend reads the clock's 12-hour form plus a pm flag; `0x10054d60` makes it from raw
  +0x38, which is the 24-hour hour (0 -> 12 am, 13 -> 1 pm); raw +0x34 minutes (decompile, 2026-12-07)
- Lightmap-pass draws are the receivers: soft texture (lightmap page creator), opaque, Z written; ~63500 such draws in
  the first 120 scenes of Teste Sol (sun_map shadows line, run f53b2_t1, 2026-12-07)
- The character layer is drawn by the client's pre-transformed draws, which the layer moves by the D3D7 half pixel
  (0.5 logical = 1 map texel at 1024/512); the world layer, drawn by our pipeline, is not moved: lookups add the shift
  to the character layer (ddraw11 test: 143 -> 128 on the counter, asymmetric before) (test, 2026-12-07)
- Sun camera at 6000 (22.6 deg): the engine drew 4 draws / 1 of 12 listed characters (a guard 5690 away kept,
  peasants 5580 away dropped; not a plain distance cut); at 2000 (62 deg) 26-27 draws, 9 of 9 found (runs f53b2_s1
  vs f53b2_t1, 2026-12-07)
- ? Why the engine drops most models at 6000 (LOD distance per model, a far cut on the model's own LOD) is not
  measured; it limits how parallel the light can be (2026-12-07)
- A/B Teste Sol 2560x1440 (Shadows 0 vs 1, shots 180/600): 78404 / 84684 pixels darker (mean 14.9 / 14.5 levels),
  9506 / 13453 brighter (character animation); darker pixels on the street beside the woman's feet and by a far
  character only; character pixels change only by animation (abdiff numpy + sheet, runs f53b2_t0/t1, 2026-12-07)
- Frame time in the same runs (10 s incl. load, cap 180): p50 5.62 ms off, 5.73 ms on; first pass 11-12 ms (warm-up)
  (frametime lines, runs f53b2_t0/t1, 2026-12-07)

- Play test: shadows unstable, change when walking up to an NPC; dogs have none; likely flying
  monsters neither (play test + video, 2026-12-08)
- Play test video (LithTech 2026.12.08 - 00.01.50, 8 s, camera still, one bearded NPC): while he stands, his shadow's
  darkness changes from frame to frame (2 fps crops); after he turns toward the camera (last 4 crops) no shadow is
  seen: instability without the player moving; whether his texels leave the character layer (engine culling from the
  sun camera) or the fitted map changes as other NPCs walk is not measured (video frames, 2026-12-08)
- Walking run (Teste Sol, up arrow held): a 13th character enters the 1500 radius at pass 481 and the map center
  jumps 2927 -> 2804 (123 units): the light point (2000 from the center) and the fitted half move with it, so every
  shadow's direction and size changes (sun_objects lines, run f53b2_walk, 2026-12-08)
- Same run: draws per pass steady (26-28 with 12 listed, 32-33 with 13): no LOD change seen while walking (sun_objects
  lines, run f53b2_walk, 2026-12-08)
- dog.abc nodes 40 anims 10, cat.abc nodes 40 anims 11: classed char and listed, but the cat has no shadow in front
  of the camera; F5.3b1 already logged the cat as listed and not drawn by RenderObjects (object_list + shots
  w00300/w00420, run f53b2_walk, 2026-12-08)
- `0x10076154` | d3d.ren model draw: renderer model = object +0x1cc (same as kModelData); squared distance camera ->
  model compared with model +0xbc (squared far) and +0xb4: beyond +0xbc the model is not drawn (return), between them it
  fades (alpha from +0xb0/+0xb8, linear); if +0xbc < +0xb4 the test is reversed (hidden when nearer). Then
  `0x10078544` picks the LOD level from the distance (+0x48c) and the model's LOD distances (+0xa0, +0x90 list, +0x94
  count), shifted by console var `ModelLODOffset` (0x1009a164): LOD only lowers detail, it does not drop the model
  (decompile, 2026-12-08)
- Per-model far values (b0 fade start, b8 far, b4/bc squared): cat, props (desk, bed, bench, lanterns) 1500/2000;
  peasants, Bjarni, chairs, lamppost 4500/5000; guard 20000/20000; tree 1500/2048. LOD distances 240/350/800 for
  characters, 500-2000 for props (model_limits, run f53b2_w2, 2026-12-08)
- Answer to both "?" above: the cat's far cut (2000) equals the old sun camera distance and the peasants' (5000) is
  below 6000, the guard's (20000) above: the engine's per-model far cut dropped them, not LOD (model_limits +
  coherence: 12 of 12 found incl. the cat with the cut off, run f53b2_w2, 2026-12-08)
- Full detail (D167): far test patched out at d3d.ren+0x762db (pop, jump to the full-alpha branch) and the LOD picker
  0x10078544 replaced by level 0: Teste Sol p50 6.28 ms vs 5.88 ms off, p99 56.4 vs 56.5 ms (10 s incl. load), 31 vs
  25 models drawn (runs f53b2_ab1 vs f53b2_fd0, 2026-12-08)
- Stable light (D166): camera 12000 along the sun from the player camera snapped to the texel grid (half 1700, 3.3
  units per texel, fov 16.1 deg): light center identical while standing, slides with the player while walking;
  12 -> 13 listed characters no longer move it; draws 25-32 per pass (run f53b2_w2, 2026-12-08)
- A/B Shadows 0/1 at 12000 (shots 180/300/600): 56238 / 55285 / 55330 pixels darker (mean 13.9 levels): steady
  within 2% (old fitted map: 78404 vs 84684); character pixels unchanged (abdiff numpy, runs f53b2_ab0/ab1,
  2026-12-08)
- Play test (build 6b177666, MSAA 4x): shadows barely visible, unstable, full of defects; one big freeze when
  turning the camera; 4 hangs of 1-2.4 s at 26-33 s, render thread waiting inside d3d11/nvwgf2um through AcGenral
  (triage + play test prints, 2026-12-08)
- Shadow-only view (run f53b2_view1): the woman's shadow is a gray blob with white blocks (no caster texel there);
  pink (outside the map) on mid-distance walls; only characters cast (posts, trees, fences do not) (shots, 2026-12-08)
- Map resolution is the defect: 3400 units over 1024 texels = 3.3 units per texel; a character covers ~10x14 texels
  (516 caster texels for 12 characters) and the 4x4 tent at 1.5 texels blurs it away (sun_layers.bmp, run f53b2_w2,
  2026-12-08)
- Freezes: no single draw >= 40 ms; Present 105-287 ms and one 849 ms frame while turning (run f53b2_slow1); the same
  build and settings again: no stall (base2), nor Shadows 0 / FullDetail 0; MSAA 0 (new variant): one 770 ms stall:
  first use of a pipeline variant after a build stalls (driver shader compile, cached later) (runs f53b2_slow_*,
  2026-12-08)
- Depth precision at 12000 (near 7): one D24 step and one float ulp near 1 are each ~1.2 world units, under the 1.5
  bias (arithmetic from the PROJ above, 2026-12-08)
- Per-character tiles (F5.3b4, D169): 16 tiles of 256 texels in the 1024 atlas, half width 64 units, camera 4000
  along the sun, center snapped per tile; 12 of 12 characters found, 450-1450 caster texels each (was ~43), 0 touching
  the tile border; pass ~0.7 ms (map_check + sun_layers.bmp, runs f53b4_*, 2026-12-08)
- Shader split (D170): shadow code only in the receiver shader; fresh build, MSAA 4x, 360 turn: no stall >= 100 ms;
  A/B 360 turn Shadows 1 vs 0: p50 6.33 vs 5.58 ms, p99 50 vs 46 ms (load included) (runs f53b4_ab*, 2026-12-08)
- Shadow-only view after tiles: body-shaped gray shadow attached to the feet; small checker at the head from
  alpha-tested hair holes (shot 180, 2026-12-08)
- Play test F5.3b4 (build 6b181588): much better, almost perfect; light trembling left (not disturbing); shadows
  on NPCs, dogs and cats in Sturmford; none on the cows in BOOTCAMP (save Vacas) (seen in game, 2026-12-08)
- Cows (BOOTCAMP): cow.abc is a character (nodes 38, anims 15) and gets a tile (9 tiles, chars 38); the pasture floor
  is census g14 (y 493-496 around the cows), one opaque pass DXT1 x vertex color, no lightmap, site d3d.ren+261ac in
  the object renderer 0x100241f4: not a receiver (D161), so the shadow has no floor; the shadow-only view keeps the
  grass textured while the lightmapped castle turns white (census + shot f031212, 2026-12-08)
- BOOTCAMP engine sun dir (0,-1,0): straight down (StaticSunLight pitch 90), so a shadow there falls right under the
  body (sun meter, 2026-12-08)
- `0x10026500` | deferred object flush (cdecl, no arguments; only caller 0x1000c81a): walks the queue at 0x100958b4
  and calls the object renderer 0x100241f4 with eax = the entry's object (its only caller, 0x1002652d); 0x100241f4
  reads eax through the stack-probe prologue (push eax; mov eax,0x17c4; call 0x10085a90) (disassembly, 2026-12-08)
- Receiver span (F5.3b5, D176): hook on the flush marks its opaque Z-written draws as receivers; Vacas, 120 scenes:
  64977 receiver draws, 63162 from the flush (121 flushes, ~520 per frame); shadow-only view: pasture and mountains
  white, cow shadow on the grass, cows, trees and props still textured (not in the flush) (run f53b5_view1, 2026-12-08)
- A/B Vacas Shadows 0/1 (shots 180/300/600, 2560x1440): 144450 / 167021 / 102900 pixels darker (mean 30-42 levels),
  all on the pasture under the cows; brighter pixels on cow bodies only (animation); p50 5.58 ms in both runs, p99
  49.6 / 47.2 ms (load included); no slow draw; triage clean (abdiff numpy, runs f53b5_ab0/ab1, 2026-12-08)
- Play test Vacas (195 s, triage clean, no marks): pasture shadows work; every character has a shadow, indoor ones
  too (sun not blocked by roofs, D156; kept, D177); at night (clock 0:51-0:55, strength 0.20) shadows barely show,
  prints taken -> night default 60 = day (D178) (play test + `sun_map: shadows` lines, 2026-12-08)
- Night check with D178 (build 6b181ec6, clock 1:07, strength 0.60, triage clean): play test night shadow is good now
  (play test + log, 2026-12-08)

## Polygon flags the game draws (F5.3b3, D179, `[Debug] SunFlagCensus`)
- Teste Sol (STURMFORDCITY), census frames 180/600: 1637 lightmap-pass triangle centers, every one on a world polygon
  (tol 2 units): 557 on bit0-set polygons only, 1080 on a bit0-set and a coplanar flags 0000 polygon, 0 on flags 0000
  only; the color multiply pass the same (run f53b3_flags2, 2026-12-08)
- Same run: 463 of 8853 flags 0000 polygons touched, always with a drawn bit0-set polygon in the same place (duplicate
  hulls); the opaque points on flags 0000 only are model draws (site 82863: feet and prop bases on a ground plane)
  (run f53b3_flags2, 2026-12-08)
- Start (BOOTCAMP): 638 lightmap points, 0 on flags 0000 only, 276 on both; the only draws on flags 0000 alone are the
  translucent world surfaces (+59ed9, blend on, Z write off: 240 points) (run f53b3_flags3, 2026-12-08)
- Consequence: flags 0000 = hulls and translucent surfaces; neither should stop the sun: the world layer keeps bit 0
  set only (as built in F5.3b1) (D179, 2026-12-08)

## Terrain models (F5.6b2c, D247)
- World model info flags (file model block dword after the 8 header dwords): 0x14 PhysicsBSP, 0x20 VisBSP, 0x2
  object brushes (doors, AITrk, WorldObject...), 0x8 terrain; 21 of 45 worlds have flag-0x8 models (names Terrain,
  ToothTerrain, PathTerrain, CliffsTerrain, Earthquake), surfaces all 0x1101 / 0x401101 (one 0x1105 in FROSGARD);
  ISLEOFASHES: Terrain0/1/4/5/6 + Earthquake = 9636 polygons; Terrain3 (836) is a 0x2 object with a translation
  (wgeom over WORLDS.REZ, 2026-12-13)
- Runtime: loader 0x41ff70 allocates the BSP object (0x150 bytes, ctor 0x422a3c) and reads the model flags into
  +0x48, the name (0x40 bytes) into +4, and later stores the polygon list at +0xa0 and count at +0xa4: the same
  object as `world+0x194[i]+4` used by the world layer (lithtech.exe disasm, 2026-12-13)
- Runtime meter (save Island): models Terrain5/0/1/4/6 + Earthquake, flags 8, polygon counts equal the file; world
  layer 3319 -> 12955 polygons, 6718 -> 16477 triangles; build at load 4 ms -> 75 ms; Teste Sol city (Sturmford
  save): 0 terrain models, layer unchanged (runs f56b2c_i07/i09/s on/off, 2026-12-13)
- Island shadow-only view, frame 600, on vs off: ~3000 px differ, all darker with terrain on (a hillside left of the
  tree, slivers on far ridges); p50 5.93-6.08 ms on and off (same runs, 2026-12-13)

## Trembling (F5.3b3, D180, `[Debug] SunJitter`)
- Teste Sol, still camera, 600 passes: 8 standing characters: caster centroid step (relative to the origin projected
  by the tile camera) mean 0.005-0.019, max 0.03-0.23 texels, 0 jumps >= 1 texel, caster texels steady within 3%;
  walking ones (moved 90-277 units): mean 0.08-0.41, max 1.0-2.2 texels (1 texel = 0.5 units), snap moves follow the
  walk (sun_jitter lines, run f53b3_jit1, 2026-12-08)
- Consequence: the map does not tremble for a still camera; the trembling seen (F5.3b4 session) comes from the
  receiver side while the camera moves, or from the casters' own animation: not measured yet (2026-12-08)
- Play test F5.3b3 (build 6b1826c6, 105 s, Start tavern + Teste Sol, shadow-only view used twice, no marks): "tudo
  parece certo": no shadow under the tavern counter, no trembling seen, cat shadow, full detail fine; triage clean,
  stalls only at loads, 1 slow present 58 ms, frametime p50 6.28 p99 11.08 ms (play test + triage, 2026-12-08)

## World shadows on characters (F5.3c1, D183-D187, save Teste Sol)
- `0x1007ac14` | engine model sun visibility: casts toward the sun (0x1007aee8) from two points beside the model
  center (perpendicular to the sun, offset by the model radius from vtable +0x44); both blocked or both free give 0
  or 1, otherwise a bisection between them gives a fraction; one value per model, cached at +0x654 (decompile,
  2026-12-08)
- Teste Sol run: 65373 vertex light calls: visibility 0 in 37637, 1 in 17485, between in 10251 (char_light, run
  f53c1_m0, 2026-12-08)
- `0x1003d724` | model vertex light (thiscall, 5 stack args, ret 0x14; 0x1003d720 = `mov eax,[esp+4]` falling into
  it): output vertex 0x20 bytes, diffuse +0x10, specular +0x14 never written (0 in 6050820 of 6050820 vertices);
  callers 0x1003d3e0 (main draw, buffer context +0x600) and 0x10031d30 (model shadow texture path) (decompile +
  char_light, run f53c1_m0, 2026-12-08)
- `0x1003c8f0`, `0x1003bbd0`, `0x1003adc0` | triangle emitters (picked by 0x1003d370): each draw vertex gets diffuse
  from the source and specular from the context constant +0x490, then the per-vertex function at context +0x444
  (0x10037f90 / 0x10037fc0 / 0x10038020: fastcall, ecx = draw vertex, edx = source vertex, one stack argument, ret 4;
  they write u/v only); the clipper 0x100381c0 copies +0x14 from its source (disassembly, 2026-12-08)
- Marker test: specular RGB 0xff00ff written into every 0x1003d724 output vertex and carried by wrappers of the three
  per-vertex functions: 91497 game-image draws marked (6464646 vertices, 2858 mixed draws), no untransformed (XYZ)
  draw; shots: no magenta pixel, differences as large as two unmarked runs (animation): the specular RGB of model
  vertices is free (SPECULARENABLE 0; vertex fog uses only its alpha) (char_light + abdiff numpy, runs f53c1_m0/m1/m3,
  2026-12-08)
- Consequence: the engine can give both colors per vertex: run 0x1003d724 with visibility 0 (shade color into the
  specular RGB) and with 1 (diffuse), then the pixel picks between them by our map; the alpha (fog) stays (2026-12-08)
- World layer without the cut (`SunCutMargin` 100000): of 12 tiles, 7 characters fully hidden (every caster texel has
  world nearer the sun), 4 lit (10-15 hidden texels), the cat half hidden (568 of 1111); with the cut (32): hidden
  0-730 per tile (map_check per-tile hidden count, runs f53c1_cut/f53c1_uncut, 2026-12-08)
- Engine visibility of the characters in the game view agrees with the uncut layer: PeasantF1 1.00 (lit), PeasantM6
  0.00 (hidden); the cat 1.00 while half hidden in the layer; characters out of the game view log grid 0 and
  visibility 0 (10 lines each) (model_light every 20 scenes, run f53c1_uncut2, 2026-12-08)
- ? The grid 0 / visibility 0 model_light lines likely come from our sun pass (RenderObjects without the light grid),
  not the game view: not checked (2026-12-08)
- `0x1003d685` | the main model draw's call of 0x1003d724 (return 0x1003d68a); the model shadow texture path calls
  0x1003d720 from 0x10032c02 (d3d.ren call rel32 scan, 2026-12-08)
- Game-image draws with a specular RGB other than 0 exist without any model share: 130016 by the first sun pass of
  Teste Sol; samples: lightmap pages (64x64 fmt 5, opaque, Z written, sites 664ad 2676a) and additive effects
  (256x256 fmt 3, SRCALPHA/ONE, no Z write, site 16a70); shadow-only view also showed sky and a tree trunk in the
  character shader: "specular RGB not 0" alone does not tell model draws (render11 share draw, runs f53c2_share,
  f53c2_view, 2026-12-08)
- Double light call (visibility 0, then 1) on Teste Sol: 0.016 ms per shaded call, 0.004 ms per plain call; 2410
  shaded calls in the run, 38 ms in all (char_shadow, run f53c2_on, 2026-12-08)
- Teste Sol, still camera, CharShadow 0 vs 1: 0.19-0.35% of pixels differ, only on the lit PeasantF1 outline
  (animation); the far peasant in shade gets no tile even at SunTileDistance 9000 (59 in range, 16 tiles); p50 7.23 vs
  7.28 ms, 910 shaded calls = 0.04 ms per frame, below D190 (runs f53c2_off/on2/view2, f53c2_far_*, 2026-12-08)
- Save Teste Sombra (seen in game, 9:43, peasant beside a wall in baked shade): view shows her sun-facing parts dark orange
  (blocked); 0 vs 1 differ only on her outline: the engine already gives her visibility 0 and blocked pixels get
  exactly its shade color; a visible change needs a character at a shadow edge (runs f53c2_ts_*, 2026-12-08)
- Play test F5.3c2 (build 6b1876e7, 166 s, Teste Sombra, switch used 14 times): triage clean, stalls only at
  loads; edges: PeasantDM2 0.59 (same after each load), PeasantF8 0.69 then 1.00 (walking), cat 0.84; 0.0068 ms per
  shaded call; play test: the body darkens gradually on entering the shade, looks natural (2026-12-08)

## Lighting already in each pass (effects.md, rendering.md)
- World: lightmap pass (64x64 pages, opaque) then color texture multiplied (ZERO/SRCCOLOR): pixel = lightmap x albedo;
  our layer sees both draws per polygon (census, 2026-12-06)
- Models: CPU-lit per vertex (light grid ambient + sun (N.L x sun visibility) + up to 5 lights, clipped at 255); the sun
  visibility per model is a single cached value (+0x654) (decompile, 2026-12-06)
- Consequence: on a map with a baked sun, a dynamic sun must take the baked sun out of the lightmap where it now falls
  in shadow (or bake lightmaps without it); on maps without a baked sun it only adds light (2026-12-07)

## Design consequences (for the roadmap proposal)
- Sun source: the map's StaticSunLight as the engine loads it (direction, color); maps without one: our direction by
  time of day; strength follows the game's light scale (day/night blend at 5 and 17 h) (2026-12-07)
- Shadow map from the sun: world occluders from the render context (whole world, once per load) + characters drawn by
  the engine's RenderObjects from a sun camera (only characters, D118); both camera-independent (2026-12-07)
- Receivers: world pixels (lightmap pass) and character pixels, with world positions from core/reproject (F5.2) and
  flat normals from screen derivatives of the world position (2026-12-07)
- Steps: 1 measure (sun, caster_class, world_geo, sun_objects); 2 character shadows on the world with world occluders
  in the map (no light through counters); 3 world shadows on characters; 4 full dynamic sun (time of day, baked sun
  removed or re-baked) (2026-12-07)

## Risks
- RenderObjects from a second camera inside the frame: the world visibility list was emptied (solved, see above);
  other d3d.ren state changed by the pass (7428 dwords, mostly the camera matrices, which each scene sets again) shows
  no effect on the game frame in the A/B runs; models far from the player (other areas) not checked
- Perspective only in the engine: a far sun camera with a narrow FOV approximates parallel light; or our layer
  reprojects the sun camera's vertices to an orthographic map (core/reproject) (F5.3a)
- World polygon vertex layout unknown; moving world models (doors) are separate BSPs with their own transforms
  (F5.3a `world_geo`)
- Removing the baked sun from lightmaps needs its share per texel, unknown; a re-bake from world data is a large job
  (step 4, later milestone)
- Character pixels are CPU-lit with the sun already in the vertex color: darkening them in shadow may double with the
  engine's own sun visibility (step 3)
- ISLEOFASHES (save Island, census + SunFlagCensus, 9 h): world 414 models, flags 0000 14013 polygons (17781
  triangles), bit 0 set 3319; lightmap points 2459 all on bit0-set polygons; opaque (object flush, site 261ac) points
  2772: 2189 on flags 0000 only, 17 bit0 only, 32 both, 534 on none (models): the island terrain is flags 0000 world
  polygons drawn by the object renderer, so D179 keeps the hills out of the world layer (run f56b2_flags, 2026-12-13)
- Play test F5.6b2e (Island, cam pos -7699.56 180.46 480.18, 08:05-08:07, shadow-only view, camera still): a
  speckled "blocked by nearer world" (blue) patch on a terrain triangle seen through a tree's lower crown comes and
  goes between shots (237875 px across a sun step at 08:06:20, 13134-61534 px between shots with no step, max 166);
  play test: tree crown flickers; not the normals (camera still); cause open (world-layer self-blocking at a low
  sun, or the tree's cast shadow) (shots f007191-f007593, log, 2026-12-13)


