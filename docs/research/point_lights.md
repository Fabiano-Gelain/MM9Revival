# Point and dynamic lights (F5.6d)

Subsystem: lights other than the sun: world light objects (Light, DirLight, ObjectLight, GlowingLight), the dynamic
light list (0x10094078) and how lamps, spells and fire light models and world polygons; options for per-pixel light
(D386, D387). Parents: effects.md (model light), world_light.md (bake), sun_indoor.md (vertex-lit polygons). Meters:
`model_light`, `poly_lights`, `tools/wprops.py`.

Status: partial (dynamic list, map lamps on models, party light done; spell bolts and lamps on walls open).

## Save Room (GuberlandCity, inside a house with wall candles; run re/captures/ab/f56d1_room, build 6b25dd1a)
- Props get 1-3 lights of radius 250, color 241 235 154 (418 light lines) and ambient grid 80 80 80, add 30 30 30,
  sun visibility 0: the room lamps reach models as lights, the room tone as the grid (model_light, 2026-12-18)
- `WallCandle.ABC` models get a light of radius 50, color 231 157 90, 1-2 dozen units away (33 of 34 lines): the
  candle flame light lights its own holder (model_light, 2026-12-18)
- The d3d.ren object flush (0x10026500) never ran in Room: `poly_lights` (hung there) printed nothing; no vertex-lit
  world polygons there (sun_map totals "flushes 0", 2026-12-18)
- 69 of 707 model_light lines have grid 0 0 0 and 0 lights, among them the two NPCs (PeasantM2, PeasantHOM1) out of
  view: our sun pass calls, see ThroneRoom (model_light, 2026-12-18)

## Where the dynamic light list is filled (d3d.ren)
- `0x10026b50` | fill, cdecl, no arguments: returns at once when DynamicLight (cvar int 0x100902d0) is 0, else walks a
  list at (0x1007f430() + 0x244) against the view frustum 0x10093b70 with callback 0x100269d0 (disassembly + decompile,
  2026-12-18)
- `0x100269d0` | per light object in view: appends it to 0x10094078 when object flags +0x88 & 0x20 is clear and the
  count 0x10094074 is under 40 (cmp 0x28); then more work on flags & 0x80 and the light grid 0x1009419c (disassembly,
  2026-12-18)
- `0x10026a47` | the only write to the list; the count is reset to 0 at scene start (0x10001058 area) (xref, 2026-12-18)

## Save ThroneRoom (GuberlandCity, castle hall with a chandelier; run re/captures/ab/f56d1_throne, build 6b25e78f)
- The dynamic list stays empty in the game view (0 lights at scenes 1 and 601): lamps of the map do not go through it
  (dyn_lights, 2026-12-18)
- So models get the lamps from the static world light query (BSP, effects.md 0x10078ca4): PeasantM2d gets 2 lights of
  radius 400, color 255 255 159, plus grid 80 and add 30; props get 1-2 of radius 300/400 (model_light, 2026-12-18)
- All 32 lines with grid 0 0 0, no lights and no sun direction are `pass sun`: our sun pass calls the light setup with
  no grid; the game view always had grid 80 (model_light pass tag, 2026-12-18)
- Which objects go through the dynamic list: none seen; see the spell session below
- The meter's totals at Term were not written: the automatic run quits through exit, which skips render Term (log,
  2026-12-18)

## Torchlight spell (save Torchlight, Guberland cave, spell icon on; runs re/captures/ab/f56d1_torch, build 6b25e78f)
- In the cave with Torchlight active everything stays dark (seen in game, 2026-12-18)
- Stock (GOG renderer) is as dark: dynamic list 0 lights at scenes 1 and 601 with both renderers; the two shots are
  nearly equal (0.57% pixels over tolerance) (dyn_lights + abdiff, 2026-12-18)
- Ours is a little darker than GOG there: mean luminance 14.6 vs 16.9 at frame 180, 14.5 vs 16.8 at 600 (abdiff,
  2026-12-18)
- WorldProperties PlayerLightOn: 1 in 41 worlds, 0 in 4; GUBERLAND has it 1 (wprops, 2026-12-18)
- `object.lto` | reads world property PlayerLightOn into 0x101aa170 (default 1) and sends it to the client (message
  0x19, 1 byte) with the player's update (decompile 0x100c3c90, 2026-12-18)
- ? What the client does with PlayerLightOn and how Torchlight changes it: cshell.dll not read yet
- Same cave spot without the spell (save TorchlightOff, run f56d1_torchoff): models get the same add 30 and grid
  184/185 with 0 lights, the scene light (+0x1c 30, scale 0.475 0.522 0.706) and engine sun are equal, screen luma
  6.42 vs 6.43: in this outdoor world Torchlight changes nothing the renderer receives (logs + shots, 2026-12-18)
- Dungeon too (CHASMOFTHEDEAD, key shots f028507 before / f032818 after "Rosel casts Torchlight on party", same
  camera, our renderer): 3D areas equal (walls 14.86 both, far 11.94 both, floor 13.16 both); 280 pixels differ by
  > 3 outside the HUD and message: Torchlight shows no light in a dungeon either (shots, 2026-12-18)
- No community note on Torchlight showing no light in MM9 found (web search, 2026-12-18)

## Party light state (F5.6d3, D395-D397; cshell decompile with vtable entries, tools/ghidra/cshell.entries)
- `0x1001cd50` | HUD update (HUD vtable 0x100bf3f0 slot 2): shows the Torchlight icon (HUD +0x2b4, `HUD\TorchLightAnim.pcx`
  at 642,32) when any member's `vtable +0x98(6, 0x2a, 0)` is >= 1, hides it otherwise (decompile, 2026-12-19)
- Party = DAT_100d9f38: members at +4 + 4 i (FUN_10053670, i < 4), count +0x60 (decompile, 2026-12-19)
- `0x1004e180` | member effect value (type, id): effect list sum (FUN_1004b650) + 16 equipment slots (+0x22c) +
  base (FUN_100489c0, 0 for type 6) (decompile, 2026-12-19)
- Effect list: member +0xa8, 0x20-byte entries, count +0x1ac (at most 8, FUN_1004b460); entry +0 type, +4 id,
  +8 (6 in every call seen), +0xc, +0x10 expiry, +0x14 amount, +0x18, +0x1c (FUN_1004a9e0) (decompile, 2026-12-19)
- Expiries are game clock + duration (temple blessing: +0x3840 = 4 h; another +0x15180 = 1 day); game clock =
  DAT_100d9f40 +0x28 (FUN_10054980) (decompile, 2026-12-19)
- DATA/SPELL.TXT row 42 Torchlight (Elemental + Light, party, 60 min per point of e1): Radius (in.) 92 Normal, 180
  Expert, 240 Master, 360 Grandmaster; restriction "indoors only?"; SpellFX note "gamma change, perhaps a sparkle
  effect in foreground?" (rez.py extract DATA.REZ, 2026-12-19)
- Save Torchlight: member 0 only has (6, 42): +8 6, +0xc 42 (the spell row), expiry 2233488 at game time 2230089,
  amount 1, +0x1c 3600 (60 min = the duration); save TorchlightOff: no entry, "off" (party_light, runs
  re/captures/ab/f56d3_state, build 6b25fc1d, 2026-12-19)
- No cshell code path adds it: the only callers of the add function (0x1004b460) are temple/fountain blessings
  (0x10024fe0, 0x1002ab50, 0x1002add0, call scan); object.lto loads data\spell.txt (0x10041d90, records 0x1b4 at
  +0x24704) but holds no 0x20-byte effect list; member load 0x1004b7e0 reads the list from a stream (decompile, 2026-12-19)
- ? Whether amount is the rank (1 Normal .. 4 Grandmaster) or skill points: both 1 in this save; checked in a play
  session with another caster

## Party light A/B (F5.6d3; save Torchlight, runs re/captures/ab/f56d3_off/_on/_nospell/_r400/_r1000, build 6b25fead)
- Light on at the game's radius (rank 1: 92 units): 7826 one-pass world draws and 5418 model sets got it, but the
  image is unchanged: brighter/darker pixels 17149/17882 (animation), mean luma 14.54 both; the camera is at y 119.7,
  the floor out of reach of 92 units (abdiff by numpy + shot line, 2026-12-19)
- Radius x4 (368) strength 100%: luma 14.54 -> 18.59, 174478 px brighter, 13 darker, floor band +13.0: a warm pool on
  the floor near the party fading on the walls; x10 (920): luma 32.35, the whole cave lit (shots, 2026-12-19)
- Save TorchlightOff with the light on: renderer light never fed, 0 draws lit, 6 px differ from the earlier build
  (party_light + abdiff, 2026-12-19)
- Cost: frame p50 5.58 ms off and on (the 180 fps cap) (frametime, runs f56d3_off / f56d3_on, 2026-12-19)
- So the spell table's "Radius (in.)" is not world units here: x4 is the first visible scale (the default, D398)
- Play test 2 (build 6b260209, save TorchlightOff, Expert caster): entry amount 1, +0x1c 3600, same as the Normal
  save: amount is not the rank (party_light log, 2026-12-19); the spell's power is not in the entry: fixed radius
- Session 2 look: it lights, but one triangle at a time: shots f000614 / f002289 (same camera, before/after the
  cast) differ only on a few whole triangles near the camera, hard edges to unlit neighbours (shots + diff, 2026-12-19)
- GUBERLAND near the cave camera (500 units): PhysicsBSP 253 polygons with a lightmap, VisBSP (flags 0x20, 413
  polygons, none with a lightmap) 77: the unlit neighbours are taken to be vertex-lit VisBSP polygons, which the
  light skipped (wgeom, 2026-12-19); the census run checks it (party class in the census key)
- Refuted: census (run f56d3_vl_on, Scale 1) has every world draw in party class 2 (one-pass), vertex-lit 0; the
  image there is a smooth pool (luma 14.54 -> 18.22) (census + shots, 2026-12-19)
- Own settings (Scale auto, MSAA 4, widescreen; save TorchlightOff, light forced, runs f56d3_u_on/_u_off/_u_grid):
  the session look is reproduced: a ceiling triangle at the top lit (4.4 -> 28.5 red, max 53), the ceiling beside it
  unchanged (7.7 = 7.7); the world grid runs straight through the lit triangle (positions right): it is a stalactite
  near the eye against ceiling farther than the radius; the floor shows a diagonal seam (facing term per triangle)
  (shots + grid, 2026-12-19)
- Falloff 0.5, no facing (D400; run f56d3_u_on2): luma 12.67 / 15.68 old / 18.48 new; floor near 3.9 -> 31.7, far
  4.8 -> 17.4, wall beyond the radius unchanged (shots, 2026-12-19)
- Play test 3 (build 6b268e70, 1440p MSAA 4x, test profile, triage clean): looks right; 161931 model sets,
  1506589 one-pass and 4458 vertex-lit world draws lit; frame p50 5.58 ms, p99 7.03 (log, 2026-12-19)
- Play test 1 (build 6b260096, TorchlightOff save, Expert caster cast Torchlight): nothing changed; the log has
  no party_light hook: render_backend kept 4 module observers, the 5th (party_light) was dropped with widescreen on
  (automatic runs: widescreen off, 4 callers); list raised to 32, drops logged (log + code, 2026-12-19)


## Play test: spell bolts in the Guberland cave (2026-12-18, build 6b25e78f, test profile on, triage clean)
- Attack spells cast in the cave (save TorchlightOff); sounds EBOLT01 and EBOLT03 (bolts), FIZZLE, HEAL,
  ARROWLAUNCH/ARROWIMPACT played (sound meter, log 23:28)
- Dynamic list empty all session: game pass 2895 fills, 0 with lights; mirror pass 2686 fills, 0; distinct light
  objects 0 (dyn_lights Term totals, 2026-12-18)
- No model got a light other than the map lamps' radii (model_light, 2026-12-18)
- So in every scene measured (Room, ThroneRoom, Guberland cave with Torchlight, bolts) MM9 puts nothing in the
  dynamic light list; spell glow is drawn only as the effect itself (dyn_lights, 4 runs + 1 session, 2026-12-18)
- ? Whether any MM9 object ever uses it (fire pits, lava, a particular spell): not seen; 0 marks, 0 shots this session

## Map lamps per pixel on models (F5.6d2, D391-D393; runs re/captures/ab/f56d2_*, save ThroneRoom, Scale 1)
- `0x100381c0` screen clipper works before the projection: its output vertex at the call is x y z w 337.7 -177.6
  342.3 0, the same bytes at the copy (0x10038130) are screen 794.6 455.6 0.98 0.0029; a side vertex keyed by the
  output's screen bytes never matched (130032 of 130032 copies "bytes changed"); named by address until the next
  clipper call, then 0 misses (lamp_pixel probe, runs f56d2_on3 / f56d2_on4, 2026-12-19)
- Clipped polygons reach the draw only through the copy function, never through the emit functions (emits from the
  clipper 0 in every run) (lamp_pixel, 2026-12-19)
- ThroneRoom, 739 frames: 35599 lit pieces with lights (none skipped: all have <= 8 lights), at most 65 light sets
  and 132 side vertices stored per frame (the draw buffer is small and reused); 76084 lamp draws, 6.89 M vertices
  with lamps, 0 without (lamp_pixel exit line, run f56d2_on4, 2026-12-19)
- Cost: frame p50 5.58 ms both (the 180 fps cap); CPU per frame game scene 1.17 -> 1.35 ms, our draw path 0.47 ->
  0.56 ms (+0.27 ms) (cpu_cost, runs f56d2_off / f56d2_on4, 2026-12-19)
- Image: only models change (10340 px > 3 at w00180, box x 98-799 y 52-534); they come out a little darker and evener
  (diff pixels mean 37.7 -> 33.1); ThroneRoom lights are weak (r 300-400), so the old "spotlight" barely shows there
  (abdiff by numpy + crops, 2026-12-19)
- ? A scene with a strong "spotlight" (a character under several lamps, clipped at 255) to judge the soft mode: asked
  for in the play test
- Play test (Church, test profile, build 6b25f478): "no difference" with O; the log has no char_light hook at all:
  render_attach kept 8 attach callbacks, 11 modules register one with the test profile; char_light, sun_view and
  water_mirror were dropped (also in the F5.6d1 session log user_20261218_232856); list raised to 32, drops logged
  (log + code, 2026-12-19)

## Bright stool in the dark Guberland cave (user report, 2026-12-19)
- The only object not darkened in the cave is `models\Props\Stool01.ABC` at 1042 51 -8277 (seen in game; model_light,
  session log, 2026-12-19)
- Its light: add 30 + light grid 184, sun visibility 0, 0 lights: the grid gives it bright ambient inside the cave,
  scale 1.0 by day (model_light, session log, 2026-12-19)
- Stock has it too: the stool stands out in the GOG shot as in ours (run f56d1_torch, w00600, 7:29 PM, 2026-12-19)
- Cause: grid = ambient 60 + sky light at 2048 2432 -7168, radius 5500, at 2813 = 60 + 255 x (1 - 2813/5500) = 184; 5 walls
  in between (GUBERLAND.DAT rays, 2026-12-20). The hag and the hairbrush beside it get 184-185 too (log, 2026-12-19)

## Light grid (F5.6i, D457)
- Not in the .DAT: lithtech.exe fills it at load, `0x420fb5` = the map's AmbientLight in every cell, then `0x421037` (stream,
  world, grid) adds each light through `0x4214e1` (pos, color, radius, grid): color x (1 - d / r), clipped at 255, no wall
  test (decompile, 2026-12-20)
- Only lights with LightObjects and FastLightObjects go to the grid; FastLightObjects 0 = the renderer's light list
  (decompile, 2026-12-20). ClipLight 0 (shines through walls on the floor too): 54 of 57 in FROSGARD, 48 in DUNGEONOFSECRETS
- Grid layout at world +0x104: cells BGRA, +0x10c x count, +0x118 last index, +0x134 1/cell, +0x140 origin; read
  trilinear at the model's center (disassembly d3d.ren 0x100799b3, 2026-12-20)
- Fix seen in game (runs `f56i`, 2026-12-20): stool dark, torch still lights the cave; what stays lighter than the floor is the
  global add 30 of every model. Not checked in game: a closed dungeon with many grid lights (WIZARDSLAB, 1000TERRORS)

## All lights of a map (D453)
- `0x1007a73c` | the model light setup asks the light tree: this = [0x1009419c] + 0x6c, vtable +8, one argument: +4 kind 1,
  +8 box min, +0x14 box max, +0x2c callback (light, user) cdecl, +0x30 user (disassembly, 2026-12-20)
- `0x100789f0` | that callback; light: position +0x68, radius +0x74, color +0x78, outer color +0x94, direction +0x84,
  cosine +0x90 (disassembly, 2026-12-20)
- Lights learnt from lit models (model space to world) pile up: 512 entries in BEETHOVEN, which has 136 light objects; the
  copies pushed the torch ahead out of the 8 nearest (user session, build 6b27d559, 2026-12-20)
- 0x1009419c holds the world only while the renderer draws a world scene (set at 0x1000271e, else 0): take it from the
  scene instead, [[scene+0x34]+8] when [scene] = 1 (disassembly, 2026-12-20); gives 136 lights in BEETHOVEN (log, 2026-12-20)
- Each sewer torch is 3 lights (radius 300, 600, 50) within 30 units; torch at -1550 160 3915 was 30th nearest at eye
  -1538 67 2452 and 17th at z 2586, all nearer ones behind walls (BEETHOVEN.DAT + user shots, 2026-12-20)

## Lamp shadows research (F5.6j1, D492-D495; runs re/captures/ab/f56j1_census, build 6b2894ed, model_light every 60)
- Lamps per model in the game view (lamp share at the model = max channel x (1 - d / r), "strong" >= 40): ThroneRoom 37
  models: 0 strong 7, 1 strong 20, 2 strong 10; Church 9: 0/1/2/3 strong 3/1/3/2; Sewer 3: all 2 strong; Chasm Dead
  6 in view, 1 strong (census script, 2026-12-21)
- NPCs near lamps: ThroneRoom PeasantM2d 87 (r 400 at 263) over grid 80, PeasantHOF1 125, Markel 127, guard 80; Church
  PeasantM6 57 + 57 (two lamps r 250 at 191) over grid 80: the lamp is about half or more of an NPC's light indoors
  (model_light, 2026-12-21)
- A lamp's holder gets its own light from 7-34 units (WallCandle 7 and 21, walltorch 16, HangingBrazierBowl 34,
  Chandelier3 11): holders must not cast that lamp's shadow (model_light, 2026-12-21)
- Indoors the sun pass still runs: Church 4 tiles (19 characters, 13 unseen), world layer per tile cut above the
  character (D156) so the roof does not stop it; PeasantM6 engine sun vis 0.00 in 11 lines, 1.00 in 11 (log, 2026-12-21)
- NPCs in interiors show the sun shadow today (seen in game, user, 2026-12-21)
- Map lamps are read whole only for closed maps (sun_clock g_lamps_due): Chasm Dead 91 (r 300..500), Sewer 136
  (r 50..1500), Church/ThroneRoom 0 lines (log + code, 2026-12-21)
- Sun tiles are engine RenderObjects with our camera (SetPosRot, rect, fov) into a 16-tile atlas; the receiver reads
  each tile with its full VIEW x PROJ (device.cpp svp), but depth params sdp, light direction sl and strength are one
  for all tiles, and the result is a max over tiles toward one shade (code, 2026-12-21)
- Engine near distance 7 units (visibility.md): a camera at a lamp 100-400 units from an NPC sees it whole
- Indoor props show the sun shadow too (seen in game, user, 2026-12-21); Church static layer drew 30 props in cascade 0
  and 39 in cascade 1 (static_layer, 2026-12-21)
- The engine sun visibility is no indoor flag in Church: PeasantM6 0.00 and 1.00, pew2NS 0.00 and 1.00, benches 0.34 and
  0.44, wall candles 0.00 and 0.41, all under the church roof (model_light, one value per model, 2026-12-21)
- Church roofs are in the world layer: an up ray from PeasantM6 (-2752 58 -2624), PeasantM6 (-2432 34 -2432), pew2NS and
  Bench_Stone02 hits PhysicsBSP lightmapped (surface 0x1081/0x1085) ceilings at y 32..400 first (wgeom up-ray on
  GUBERLANDCITY.DAT, 2026-12-21)
- So the cause is the rules, not the data: characters' tiles cut the world above the character (D156); props test only
  the world between the prop and the receiver (layer spb, D346 "furniture under the same roof still shades its own
  floor"); both full layers (shu per tile, spw per cascade) hold the roof (code, 2026-12-21)
- Roofed-caster rule (D496, `[Render] IndoorSunShadows=0`, core sun_rule caster_sunlit): save Tavern (THJORGARDCITY)
  old vs new, w00600 35214 px > 3 all on the floor (y >= 176), mean 44.5 -> 63.5; w00180 26727 px, 31.8 -> 57.7; the
  chair/table sun shadows on the tavern floor are gone, the rest unchanged (runs f56j1_tavern_old/_new, build 6b29c0d0,
  shots, 2026-12-21)
- City self-shadow report (user, save Rua, THJORGARDCITY, 2026-12-21): the NPC PeasantF2 at -138 34 1024 by a
  building's shadow edge changes look with the camera (user shots f018741/f019110: bright orange lit side, then dark)
- Not the engine sun visibility: 1.00 in all 57 game-pass lines, position fixed (model_light every 10, run
  f56j1_rua_new, 2026-12-21)
- AutoLoadTurn is not repeatable across runs: yaw at the same turn frame differs by 2-4 deg (new -77.7 / old -77.2 /
  view -80.5 at frame 45; -129.2 / -125.3 / -129.2 at frame 165), so whole-image diffs between runs are useless
  (auto_load turn lines, runs f56j1_rua_*, 2026-12-21)
- Before the turn (w00180) the roof rule changes only the NPC: 3188 px > 3, box x 395-468 y 216-599, mean new 73.8
  vs old 40.4 (lower skirt lit with the rule); diagonal light/dark bands on her body in both (crops, 2026-12-21)
- ? Why the rule changes a character receiver: by the math (char_lit) a roofed caster texel also has w < r; the static
  layer branch (static_char_sh) ignores the world inside a tile (w = 1e30), so a prop texel under a roof shaded her
  before and does not now - to measure (which caster: prop or world model)
- Through the turn her tone goes from orange lit (yaw -100) to grey-dark (yaw -130) while the shadow-only view of
  her looks the same (shots, run f56j1_rua_new / _view, 2026-12-21)
- Rua, turn 200:-6:60 repeats well between runs (NPC at x 584 vs 598 in w00300); PeasantF2 shadow factor (shadow-only
  view, char pixels) 0.11 mean, 9% > 0.5 at w00180, w00300 and w00360: the shadow on her does not change with the view
  (run f56j1_rua_view2, 2026-12-21)
- With `Shadows=0` her tone still changes between those frames (orange mean 97.9 -> 79.9): she turns (idle animation;
  profile at w00180, front at w00300), standing on the building's floor shadow edge; with shadows her lit parts are the
  ones out in the sun, a hard edge across the apron (runs f56j1_rua_noshadow, f56j1_rua_pick, crops, 2026-12-21)
- Reconstruction from screen vertices is right in all 3 views: rebuilt model 1.4 units from model_light's position
  (reproj_check PASS, run f56j1_rua_census, 2026-12-21)
- Her vertex light: back of the body diffuse 6e6e6e share 0, sunward vertices 9f..d4 with share 31..66 (render11 pick,
  run f56j1_rua_pick, 2026-12-21)
- ? Why the roof rule lit her lower skirt at w00180 (73.8 vs 40.4): by the math char_lit is unchanged, so it is the
  static layer branch (props layer texel under a roof); which prop - open
- User pair f001626 / f002030 (THJORGARDCITY, same camera position -53.85 66.96 1033.08, small yaw change): NPC in the
  building shadow dark in one, lit apron and skirt in the other (user shots, 2026-12-21)
- Ruled out for the lit patches (save Rua, turn 200:-6:60, w00180 lit patches, w00300 dark): DrawBatch=0, BindCache=0,
  ClipShare=0, LightMemo=0 each give the same NPC at w00180 (orange mean 104.9 57.4 21.0 in all 5 runs) (runs
  f56j1_sus_*, 2026-12-21)
- At w00180 the shadow-only view gives her only 9% lit (> 0.5) pixels, the same as at w00300, yet the normal image has
  large lit wedges at w00180: the bright pixels do not follow the shadow factor (runs f56j1_rua_view2, f56j1_sus_base)
- Cause of the NPC's lit patches: map lamps per pixel (LampPixel=0 makes the w00180 bright pixels dark: apron 180 159 83
  -> 37 34 27, hem 176 86 24 -> 34 18 7, already dark ones unchanged) although her calls have 0 lights; the lamp
  ranges (output buffer of each lamp call -> its source vertices and set) were recorded only for lamp calls and never
  cut, and the engine reuses its output buffers, so her vertices written later at the same addresses took another
  model's set; the cached last-range shortcut kept an older range too (runs f56j1_nolamp, f56j1_pick180, code, 2026-12-21)
- Fix (core/write_ranges.h): every light call records its range (no lamps = set -1), a new range cuts the older ones,
  lookups name the latest writer; Rua w00180 = LampPixel=0 image but 157 px; ThroneRoom lamp calls 35521 -> 35547
  (same), lamp emits 9179481 -> 6918936 (2.26 M vertices no longer take another model's lamps) (runs f56j1_fix_rua,
  f56j1_fix_throne vs f56j1_census, build 6b29dc9a, 2026-12-21)
- ThroneRoom image after the fix vs the earlier run (that one had model_light on): 4972 px > 3 at w00180, mostly
  brighter (mean 32.4 -> 40.7), around the doors and floor strips; not split from run noise yet (2026-12-21)
- Play test of the lamp-range fix (save Rua, build 6b29dc9a, test profile on, triage clean): the NPC is right from the
  load on and while turning, "corrigiu" (user, 2026-12-21)
- Lamp view proof (F5.6j1b, `[Debug] LampView=1`, core/lamp_view.h): the engine draws a character from a camera at a
  map lamp (SetPosRot at the lamp, fov = 2 asin(64 / distance)) into one 256 tile; save Tavern PeasantM3 at -496 34 64,
  lamp at -256 63 78 r 500 share 132, distance 242, fov 30.7 deg: 11 draws, 1137 vertices, spill 0, empty 0 in 619
  passes; whole silhouette, depth 0.9706..0.9737, box 47 x 139 of 256 (shots lamp_view.bmp, run f56j1b_tavern_lv,
  build 6b29e62c, 2026-12-22)
- Lamp tile cost: 0.155 ms mean per pass (max 0.788, first); sun pass 0.836 -> 0.952 ms (cpu_cost, runs
  f56j1b_tavern_base vs _lv); game image unchanged but NPCs that walked (2026-12-22)
- Rua skirt with the fixed lamp ranges (build 6b29e62c): the roof rule still lights her lower skirt, 3172 px > 3 all
  brighter, screen y 480-600, triangle-shaped edges (the vertex sun share, so the skirt bottom is fully shaded without the
  rule); no map prop and no other model lies within 196 units of her sun ray (wprops THJORGARDCITY + model_light
  positions); which shader branch shades it - open (runs f56j1b_rua_rule_on/_off, 2026-12-22)
- The engine's per-model light entries (draw context +0x48) are in model space, not world: the Tavern lamp read as
  -256 63 78 (r 500) is map Light1 at -576 96 320 (same distance 275 from PeasantM3); with the object transform
  (context +0x320, world = R model + t) the lamp of PeasantF6 at -432 34 48 is -384 96 0 r 300 color 255 255 159 = map
  Light2 exactly (wprops THJORGARDCITY; run f56j1b_tavern_lv2, build 6b29e8e2, 2026-12-22)
- So the first proof camera (run f56j1b_tavern_lv) stood at a wrong point; the cost is the same (0.141 ms mean, 703
  vertices), 81 characters with a lamp seen in 320 frames (run f56j1b_tavern_lv2, 2026-12-22)
- Lamp shadows from character tiles work (F5.6j2a, `[Render] LampShadows=1`, build 6b29eb17): Tavern 16 tiles per pass
  (5 lamps, 20 pairs), 0 empty, 0 spilled; shadow-only view purple behind the NPCs on floor and counter; sun pass 0.94
  -> 1.72 ms (lamp pass 1.20 ms mean, world layer 516 k triangles per pass) (runs f56j2a_tavern_off/_on/_view, 2026-12-22)
- The engine's model light color is LightColor without BrightScale: Light5/Light4 (255 172 47, BrightScale 0.8) and
  Light122/124 (241 235 154, 0.6) come as those colors (lamp_view lamp seen lines vs wprops, run f56j2a_tavern_on, 2026-12-22)
- Chasm Dead save: 2 character tiles, 3 characters with a lamp, none with share >= 40 (run f56j2a_chasm_on, 2026-12-22)
- User: NPC lamp shadows in the tavern work, furniture casts none (2026-12-22)
- Lamp cubes (D503, build 6b29f15b): THJORGARDCITY.DAT read from WORLDS.REZ in 9.6 ms, 164 Light objects; Tavern 8
  cubes (lamps r 200..500) in 4 slices over the first 4 passes, 5.4-9.4 ms each, 23..113 props per cube, 8-11 of 12
  faces with a prop; every tile lamp matched a map light (9904 of 9904); steady sun pass 1.76 ms with cubes and tiles
  (0.93 off); shadow-only view purple behind stools, chairs, barrels and NPCs (runs f56j2a2_tavern_off/_on/_view, 2026-12-22)
- Play test 1 of lamp shadows (build 6b29f15b, test profile, triage clean): furniture shadows seen in the tavern and a
  house (2830 67 1127, long table shadow); floor lamp shadows dark blue (user shot f001360): near a lamp the lightmap is
  clipped at 31 in red and green, so taking the warm lamp per channel left blue; key P logged every press but acted only
  while a character was near (the lamp pass ran after the "no character" return) (log + shots, 2026-12-22)
- Light on inner wall corners is stock: save LightOutNowhere (user report "light through the wall"), run
  re/captures/ab/f56j2_lightout gog vs ours, shot 600: the same bright patch on the far wall corner in both; it comes
  from the baked lightmap, not from our renderer (A/B shots, 2026-12-22)
- Play test 2 (build 6b29f6b9, blue and key P fixed): table at -201 99 1542, lamp on its left; lamp shadow falls to
  the right of the table, the baked shadow sits under it (user shots f009913 on, f011100 off); the user saw a fault
  "under the table where there is a baked shadow", cause not yet found (shots, 2026-12-22)
- Cube slice thrash (user save SlowFPSShadows, build 6b29f76e, 46.7 s, 89.5 fps, p50 6.93 ms, p99 19.6 ms): 13 slice
  redraws (7.1 ms mean, 15.2 max); after the first 4, slice 3 swapped between lamps -880 116 0 r 200 (35 props) and
  0 148 1664 r 250 (0 props) at "wanted 8, missing 1": the 8th and 9th lamps by camera distance traded places as the
  camera moved, and a lamp with no prop got a cube that casts nothing. Fixed in build 6b2b0969: a cube is kept until
  another lamp is 300 units nearer, a lamp with no prop is not wanted again in that world (log, 2026-12-22)
- Cost on SlowFPSShadows (runs re/captures/ab/f56j2_slow_ls0/_ls1, build 6b2b0969, MSAA 1x, standing still): lamp
  shadows off p50 6.43 ms p99 10.83, > 20 ms 8 frames; on p50 7.53 p99 13.38, > 20 ms 13; lamp pass 1.19 ms mean
  (16 tiles, 515744 world tris per pass: each tile draws its own world layer); slices redrawn 5 (the first 4 + 1 that
  found no prop), no more thrash (logs, 2026-12-22)
- Tiles reading the cube's world layer (D506, build 6b2b0ae3, run re/captures/ab/f56j2_slow_ls1b vs _ls1): world tris
  per pass 515744 -> 386969, frame time unchanged (p50 7.53 both, p99 13.38 -> 12.38), lamp pass CPU 1.19 -> 1.18 ms;
  shots 600/2400 differ only at candle flames and moving NPCs. The +1.1 ms of lamp shadows is the CPU pass (the
  engine's draws of the characters into 16 tiles, 133 draws per pass), not the GPU world layer (logs, shots, 2026-12-22)

## Model skinning path (F5.6j2b, D507; decompile re/exports/d3dren.c + meter skin_proof, 2026-12-22)
- `0x10076154` | model draw: ctx +0x320 = model world matrix (0x10026bc0 from object pos, rotation +0x9c, scale +0xac);
  ctx +0x360 = view x world, affine, no projection (dump, run re/captures/ab/f56j2b_tavern_dump)
- `0x100805b0` | SetupTransforms (fastcall, ecx = tracker block on the draw's stack, at most 8 trackers; prologue
  `55 8B EC 83 EC 18 89 1C 24`, one caller): 0x10080614 checks the trackers, node array out = block +0xe8 (default
  model +0x74, 0x40 bytes per node, count model +0x78), then 0x10080794 walks the node tree from the root with base
  matrix = block +0xe4; failure logs "Model: SetupTransforms failed" (decompile, 2026-12-22)
- Base = ctx +0x360 (view x world) in every call seen, block +0xec = 0 in every call (Tavern 29532 and SlowFPSShadows
  357772 setups; runs f56j2b_tavern_proof4, f56j2b_slow_proof): the nodes it leaves are view x world x node
- `0x1007a974` | the projection (global 0x10093d0c) is put in front of every node into the array at ctx +0x614 when
  0x10093b64 == 0; otherwise in place in model +0x74 (decompile + both kinds of call seen, 2026-12-22)
- `0x1003d3e0` | SetupVerts: per piece (model +0x38 list, +0x3c count; LOD at piece +0x38, 0x24 each) calls 0x1003d724
  with those nodes into ctx +0x600 (0x20 bytes per vertex); model +0x204 >= 13 tries 0x1007b010 first (+0x204 was
  >= 7 in every call, 0x1003d724 still ran for every piece)
- `0x1003d724` | per source vertex (piece +4 array, 0x20 bytes: +0 weight list, +4 ushort weight count, +6 ushort LOD
  replace index, +8 position, +0x14 normal, model space): clip = sum over weights of node[idx] x (x, y, z, w); a
  weight is 4 floats (vector, already weighted) + a dword node index (not a float); then x, y, z / w, rhw = 1 / w;
  light uses the unskinned model-space position and normal (decompile + dump)
- Every vertex has exactly 1 weight (12.9 M vertices, SlowFPSShadows, run f56j2b_slow_weights); at most 73 nodes per
  model; LOD morph calls (ctx +0x460) 0 (full_detail LOD 0)
- `0x1003cca0` | triangles of a piece: piece +0x14 (0x20 bytes per triangle: 3 ushort vertex indices, u/v at +8), count
  piece +0x18; copies the screen vertices into the vertex buffer
- World nodes = W x inv(B) x (setup node), B = the base copied at SetupTransforms; camera of a call = engine node x
  inv(world node) (core/skin_pose.h). Inverting the whole screen matrix instead loses depth (its z row ~ its w row):
  0.1 px in the unit test
- Proof (skin_proof meter): our float replica = the engine within 0.000244 px; a call's world pose in its own camera
  0.003-0.007 px; the game view's world pose projected into the lamp/sun tile camera of the same frame vs the
  engine's tile vertices: Tavern 1.86 M vertices max 0.014 px (mean 0.0007), SlowFPSShadows 4.98 M per 600 frames max
  0.025 px, 0 over 1 px; world nodes game view vs tile max 0.0011 units (the pose does not change within a frame);
  screen z differs up to 0.0013 (the engine's own float z) (runs f56j2b_tavern_proof4, f56j2b_slow_proof)
- Cost per frame in the SlowFPSShadows lamp pass (1.60 ms with the meter, 1.18 without): SetupTransforms 0.28 ms (31
  calls), skin + light 0.29 ms (9087 verts); the rest (~0.6 ms) is the engine's draw (cull, clip, triangles, 133
  draws); our naive double world pose of every model drawn: 0.45 ms for 30672 verts (run f56j2b_slow_proof)
- About 8% of tile piece calls have no game-view pose that frame (characters off screen whose shadow is in view):
  3600 of 45000 tile calls per 600 frames (run f56j2b_slow_proof)
- ? How to pose an off-screen caster without the engine's draw (call SetupTransforms with a block filled by the
  object's vtable +0x38, or keep the engine redraw for those): j2b2

## Proposal for F5.6j2b2 (GPU tiles from one pose per frame)
- Per model file once: a static vertex buffer (model-space vector of the single weight + node index, u/v) and an index
  buffer from the pieces' triangle lists (LOD 0).
- Per frame per caster with a tile: the world nodes (W x inv(B) x setup nodes) taken at its game-view draw (at most 73
  x 64 bytes), uploaded as a node palette.
- Each lamp and sun tile drawn by our renderer: vertex shader node[idx] x v, then the tile's own view/projection; no
  engine RenderObjects per tile. Expected CPU: the 1.18 ms lamp pass to well under 0.2 ms.
- Casters off screen: engine redraw kept for them at first (8% of tile calls), or the pose from SetupTransforms.
- Check: the j2b proof as a WARP/A-B test (tile image ours = engine tile image within edge pixels), cpu_cost.


GPU tiles (F5.6j2b2): [gpu_tiles.md](gpu_tiles.md).

Indoor lamp shadow faults and fixes (F5.6j2d on): [indoor_shadows.md](indoor_shadows.md).
