# World visibility (what the engine lists for drawing)

Subsystem: leaves, door portals, visible list. Meters: `vis_cost`, `occl_census` (modes 3 and 4 with `wall_cover`), `doorway:` log lines; tool `tools/wportals.py`.

Status: partial (path mapped and doorway bug explained, F5.8; lists and rebuild rule known, F5.5ib3c).

## How the world is listed
- `0x1007f3f0` | d3d.ren entry: `[world+0x188] & 2` clear, or console variable DrawAll (0x10094ec4) set, lists every polygon of the visibility model; else the camera's leaf decides (disassembly, 2026-12-17)
- Console variables read there: DrawAll 0x10094ec4, LockPVS 0x10094ee0 (keeps the list), LockPVSRefresh 0x10094edc (ms between rebuilds) (string table, 2026-12-17)
- `0x1007f0c0` | fills a query on its stack (camera position, radius 10000, callbacks: leaf 0x1007e300, portal 0x10002030) and calls the world tree; throttle: sun_lighting.md (disassembly, 2026-12-17)
- `0x44b1e2` / `0x44b26e` | lithtech.exe: query -> leaf of the camera position (last leaf index met going down the tree) (decompile, 2026-12-17)
- `0x46c1ad` | walks the leaf's lists: list 0 always; list i only if user portal i has flag 1 (+6 bit 0, the door is open) and the portal callback returns non-zero; `0x46c327` unpacks the visible-leaf bits (disassembly, 2026-12-17)
- User portal, 0x24 bytes in memory: +0 name, +6 flags, +8 index, +0xc center, +0x18 half sizes; list of the model at +0xb0 (disassembly + wgeom, 2026-12-17)
- The lists and portals are in the world model `VisBSP` of the .DAT; 459 portals in 28 of 45 worlds (wportals, 2026-12-17)

## Doorway bug (F5.8)
- `0x10002030` | portal callback: the 8 corners of the portal box against the 6 view planes at 0x10093f40; all corners outside one plane = not visible; its address is used only at 0x1007f1eb (disassembly, 2026-12-17)
- Cause: a door portal is a flat box in the doorway; with the camera less than the near distance (7 units) from it, all corners are nearer than the near plane, so the room behind is not listed (disassembly + numbers below, 2026-12-17)
- Save BugDoor (BOOTCAMP): TavernDoorPortal at x 10593, camera at x 10591.95: 1.0 unit, farthest corner at depth 4.3 (wportals, 2026-12-17)
- DRANGHEIMCITY: the two play test spots of sun_indoor.md are 1.4 units from TownHallDoorPortal and 0.9 from TrainingPortal (wportals, 2026-12-17)
- CHASMOFTHEDEAD has 20 door portals (Doorportal0-35), where the same bug was seen (wportals + play test, 2026-12-17)
- Fix (D358): save BugDoor at the doorway, 2560x1440: Doorways 0 = sea and sky, 1 = the whole tavern; 183 of 183 portal tests kept by the margin (runs `re/captures/ab/f58_fix0`, `f58_fix1`, 2026-12-17)
- ? Chasm of the Dead doorways with the fix: not seen yet (play test pending)

## The lists and when they are rebuilt (F5.5ib3c research)
- `0x1009a964` | list set of d3d.ren (`0x1007f430` returns it): +0x14 world polygons (count +0x24), +0x2c world objects (count +0x3c), +0x40 32 entries (count +0x140), then 15 object lists of 0x20 bytes at +0x144..+0x304 (disassembly of its setup and teardown, 2026-12-27)
- Object list, 0x20 bytes: +0 array, +4 count, +0x14 zeroed with them at teardown; reached through the linked nodes from +0 / +4 of the set (disassembly `0x1007f640`, `0x1007f6b0`, 2026-12-27)
- `0x49de8c` | lithtech.exe, RenderStruct +0x14c: bits 1 and 2 make `0x1007f0c0` rebuild at once, whatever the 100 ms timer says (disassembly, 2026-12-27)
- Bit 1 is set when a client object is created (`0x40f522`) and by OnPortalFlagsPacket (`0x4604cf`, a door opens or closes) (decompile, 2026-12-27)
- Bit 2 is set when a client object is removed (`0x40f687`): this is how a deleted object leaves the lists (decompile, 2026-12-27)
- `0x40f232` clears the bits at the end of every render call, RenderCamera and RenderObjects alike (`0x40f4e9`): the mirror pass clears them before the game view sees them (decompile, 2026-12-27)
- Client manager +0x19f0 counts those render calls (decompile, 2026-12-27)
- The 15 object lists have a fixed capacity (+0x14); an object over it is left out, the arrays never grow (disassembly of the add functions, 2026-12-27)
- Consequence: one kept copy per camera is safe if the bits are read before the first pass of a frame and drop every copy; an unseen render call drops them too (`vis_sets`, `[Debug] VisSets`, 2026-12-27)
- `0x1007f440` | object lists are read through a check of the object's own flags (+0x88 bit 0), so a hidden object is skipped without a rebuild (decompile, 2026-12-27)
- One rebuild costs 0.16-0.19 ms at the moat: 0.456 / 0.383 ms rebuilt against 0.271 / 0.226 drawn again (vis_cost, runs f55ib5b_b1, _d1, 2026-12-26)
- With the mirror every call rebuilds: 4001 of 4001 (run f55ib3a_m1)
- Kept copies at the moat, still camera, build 6b31c161, off / on / off / on: frames < 8 ms 7.646 / 7.399 / 7.594 / 7.370 ms, p50 7.73 / 7.48 / 7.68 / 7.48: about 0.24 ms saved (runs f55ib3c_a0, _b1, _c0, _d1, 2026-12-27)
- 88% of the scenes keep their copy; the engine bits drop the copies in 180 of 2001 frames, no unseen render call (same runs)
- Copy against a rebuild, camera turning: 1702 kept scenes, world polygons and world objects 0 missing; objects 284 of 383452 missing in 39 scenes, 18 no longer listed; the stock game shows the same lists for up to 100 ms (run f55ib3c_chk, 2026-12-27)
- User sessions, LowFPS 145 s, then Isle of Ashes, Guberland, bootcamp 59 s: no crash, logs clean, 0 refused, 0 unseen renders; the engine bits dropped the copies in 1470 frames (build 6b31c161, 2026-12-27)

## Scenery hidden behind walls (F5.5ib6, meter `occl_census`)
Bootcamp, still camera, user settings, MSAA 4, MaxFps 1000, 2560x1440, 2026-12-28; runs `f55ib6_moat` (save LowFPS), `f55ib6_gate`
(PerformanceHorrivel), `f55ib6_yard` (AguaFonte). Hidden = no sample in the final depth in all of 40 tested frames.
- Moat, game view: characters 16 of 16 hidden, props 95 of 101, lightmapped polygons 1468 of 1528, one-pass 1034 of 1085
- Moat, mirror (on its own depth): characters 6 of 16 hidden, props 76 of 101, lightmapped 1321 of 1660, one-pass 436 of 545
- Gate, game view: characters 6 of 6 hidden, props 92 of 93, lightmapped 1966 of 2047, one-pass 1347 of 1360 (no mirror pass)
- Fountain yard, game view: props 30 of 40 hidden, lightmapped 53 of 415, one-pass 406 of 594
- CPU ms per frame outside Present, p50, blocks in turn in one run (all / no hidden models / no hidden polygons / neither):
  moat 7.22 / 4.43 / 5.60 / 2.98; gate 4.39 / 2.67 / 3.18 / 1.45; yard 2.72 / 2.18 / 2.54 / 2.01
- Moat, both kinds left out only in the game view: 5.28 ms, so 1.94 of the 4.24 ms come from the game view and 2.30 from the mirror
- These are ceilings: what is hidden was known beforehand, finding it out each frame costs something too
- Models give the most for the least: ~100 per view to test, 1.7-2.8 ms at gate and moat; the polygons are thousands for 1.2-1.6 ms
- Shots with ~4100 (moat) and ~3260 (gate) polygons left out show no hole (frame 2990 of both runs)
- Camera turning 119 degrees in 200 frames, 360 tested (run `f55ib6_move`), hidden one frame and seen the next: game view 0.5 polygons
  and 0.003 props per frame, 0.0003% of the samples; mirror 3 polygons, 0.06 props, 0.1 characters, 0.003%
- Walking: see the next section; that run held W (17), the party walks with the up arrow (200)

## Models behind walls, answered on the CPU (F5.5ib7a, `game/wall_cover.cpp`, `core/occluders.h`)
Bootcamp, user settings, MSAA 4, MaxFps 1000, 2560x1440, 2026-12-28; saves LowFPS (moat), PerformanceHorrivel (gate).
- `0x10073f00` | the renderer's own view test of a model: a sphere at object +0x16c, radius = model data +0xa4 x the largest scale
  (+0xac..+0xb4), against the planes 0x10093f40, or 0x10093fa0 with object flag 0x40 (decompile, 2026-12-28)
- `0x1003e600` draws the models after the polygon walk of the same scene: the walls of the frame are known in time (decompile + runs)
- Method: the polygons the walk draws, seen from the front, go into a 256 x 144 image of 1 / view z; free edges are pulled in, edges
  shared by drawn walls are seams; the model's sphere is hidden when every pixel it touches holds a nearer wall
- Left out as walls: translucent, sky, water art, textures with texels of alpha 0 or an alpha reference, moving world objects
- Moat, walk + turn, 400 frames (run f55ib7_moat_chk2): props 85.1 per frame, 82.1 hidden by the queries, 75.8 found; characters
  14.0 / 14.0 / 13.6; visible ones called hidden: 0
- Gate, walk + turn, 400 frames (f55ib7_gate_chk): props 63.5 / 63.4 / 28.2, characters 5.0 / 5.0 / 4.7; 2 trees called hidden with 2
  samples and 1 sample
- Mirror: walls below the cut plane are not in its image and must be cut too (without it 3207 wrong, f55ib7_moat_chk); with the cut 1.0
  of 18.4 hidden props found: not worth asking there
- Cost: on the render thread 0.9 ms (gate) as a first version; polygons noted by the walk itself and walls drawn by a second
  thread: 0.11-0.13 ms, waits 0.001 ms; the thread takes 0.61-0.71 ms (runs f55ib7_gate_ms, _gate_ms2, _moat_ms3)
- Net CPU per frame outside Present, middle mean, off / asked only / models left out in the game view: gate 4.65 / 4.79 / 3.61 ms, moat
  7.46 / 7.50 / 6.72 ms (runs f55ib7_gate_ms2, f55ib7_moat_ms3)
- Moat: 115 models left out but draws stay at ~5910: without a game-view pose the engine draws the mirror's props again ("pose not
  age 1") and 5 shadow tiles per frame; part of the 2.8 ms ceiling is lost there. Keeping those poses is F5.5ib7b's work
- Gate checked again with the final code, a slightly different walk: 0 wrong in 400 frames, props 63.8 / 61.2 / 28.6 (run
  f55ib7_gate_chk2, build 6b32e6d2, 2026-12-28)
- The 2 trees at the gate stay hidden up to 1.75 x their radius and still pass 1-4 samples in frames 463, 466, 470; the walls of the world
  file have no opening there: 0 of 2 million rays per camera and tree, along every wall edge too (run f55ib7b_gate_chk + BOOTCAMP.DAT, 2026-12-28)
- ? Where those samples come from: a crack from vertex rounding is possible, not shown. A raster model (1/256 px, 4 samples, 2560x1440)
  gave one crack in 72 views of that walk, never on the trees. Missing: the screen position of the samples (a meter), 2026-12-28
- ? At the gate half of the hidden props are not found (28.6 of 61.2): the reason (sphere too large, walls too low) is not measured

## Hidden models not drawn (F5.5ib7b, D576, `[Render] WallSkip`, `core/wall_skip.h`)
- What lives from a model's game-view draw: its shadow tiles (pose of this frame), the mirror's props (pose, colors, skin state of the
  frame before), the shadow lists' "seen" memory (30 scenes) (code, 2026-12-28)
- Moat, still, off / left out: 7.36 -> 5.91 ms middle mean, draws 5910 -> 5674, 97.6 models left out; shadow tiles by us 5.0 in both, tiles
  without a pose 0; mirror props by us 82.6% of those asked, "pose not age 1" 40920 -> 2043 (run f55ib7b_moat_ms, build 6b32e9cd, 2026-12-28)
- Gate, still: 4.44 -> 3.39 ms, 74.1 left out (run f55ib7b_gate_ms, same build)
- Walk + turn, 400 frames each: moat 0 wrong; gate 6 (13 samples), the 2 trees above (runs f55ib7b_moat_chk, _gate_chk)
- Same image, moat, still, 2560x1440: above the water, pixels off by more than 16 levels: off/off 180, off/on 218 and 42 (map clock left
  out). In the water the waves differ in every run (off/off too): reflections not proven by image, left to the play test (runs
  f55ib7b_img_off1, _off2, _on, 2026-12-28)
- Play test 1 with every heavy meter on, mirror 42.4 ms per pass: 39.6 of them inside the `mirror_gpu` meter (redraws each mirror polygon
  twice more), not WallSkip; play test to be repeated with `TestProfile=0` (user_20261228_ib7b1.log, 2026-12-28)
- Play test 2, `TestProfile=0`: save Rua, Thjorgard city, 47 s recorded: nothing seen by the user, 14.4 models left out per view, 3 short
  drops (0.3 s lost in all), 0 marks; the bootcamp was not walked in it (user_20261228_ib7b2.log, 2026-12-28)
