# Indoor lamp shadows: faults and fixes (F5.6j2d on)

Subsystem: what is wrong with the lamp shadows inside buildings, why, and what was fixed (D577-D580). Parent: tiles, cubes
and lights in [point_lights.md](point_lights.md). Meters: `lamp_pick`, `lamp_view`, shadow-only view (Num-).

Status: partial (missing shadows, shadows on models, stripes and strength fixed; open points marked ?).

## Indoor shadow faults seen by the user (BOOTCAMP, 2026-12-28, lamp and sun shadows on)
Shots + log: `re/captures/user_20261228_indoor_shadows` (`ours_f<n>_hi.bmp`; camera positions in the log's `shot: frame` lines). Words: user. Causes not studied.
- House, wardrobe (f007125 normal, f007511 shadow-only): only the outline of its shadow is on the wall
- Tavern, chairs (f013169 shadow-only, f013407 normal): their shadows have no legs
- No furniture has self-shadow (all places)
- Tree marks on indoor floors, blue, only in the shadow-only view (shop, f020771 against f020964): no fault. Blue = a caster's shadow
  the renderer found and dropped because a roof is nearer the sun (`shadow_eval`, ddraw11/device.cpp); user would remove it: nothing to
  remove, the trees are in the sun map for the outdoors. ? Cost of the lookup on those pixels: not measured
- Church, old man (f027589 shadow-only, f027729 normal): no shadow from the lights of the scene, only a spot at his feet
- Another room of the same building, fighting monsters (f032184 shadow-only, f032382 normal): no shadow
- Every indoor shadow is hard to see in the normal image

## Lamps at the church and the arena (F5.6j2d, 2026-12-28; computed from BOOTCAMP.DAT + positions in the user log, not measured in game)
Share = max color x (1 - distance / radius), without walls.
- BOOTCAMP has 137 Light objects, among them large white ones in the sky (y 832-1152, radius 1500-2000): they reach every building in
  range by distance alone (wprops, 2026-12-28)
- Old man PeasantM2 at 10144 538 -2752: Light95 (r 700, BrightScale 0.3) 193, 24 units aside and 166 above: the spot at his feet is its
  shadow; Light1 127 and Light119 70 are sky lamps 1002 and 1449 away; big73 and big75 27 each, under the 40 limit
- The share test uses the color without BrightScale (Light95: 193, with it 58), the lightmap cut uses it (D505)
- Cube slots (8, sorted by distance - radius): the sky lamps take places 1 and 2 in the church, 1, 2, 3, 6 and 7 at the tavern shot
- Arena (camera 11067 603 -3195): Light52 (11040 832 -2944, r 600, BrightScale 0.3) is the near strong lamp, Light119 the sky one
- The engine does not attach the sky lamps to characters: the old man gets Light95 (193) and 4 stained glass DirLights (r 500, share
  37-39, just under the 40 limit), nothing between him and them (`lamp_pick`, run f56j2d_pick, 2026-12-28)
- Arena fighters: the engine gives DirLights 41-43 (r 700, share 110-121) and Light102, Light52; it does not test walls: DirLight42/43
  and Light102 are above the metal ceiling (y 800-816), yet took both tile places (run f56j2d_pick; polygons on the ray, 2026-12-28)
- What cut the shadow of the lamps that do reach: the arena's force field (WorldObject12/15, Invisible.dtx 0x108d + Clouds1.dtx 0x1089) has
  a lightmap, so it was a wall in our world layer
- During spells the engine attaches moving lights (r 102) to the fighters: they are nearer than the tile cone allows, or weak
- Fix (build 6b331a44): see-through panes out of the world layer (777 polygons on BOOTCAMP), hidden lamps take no tile place, cubes go to
  the lamps with the nearest prop they reach. Both fighters cast on the arena floor, old man the same; the sky lamps hold no cube in either
  save (runs f56j2d_new, f56j2d_view, 2026-12-28)
- Cost: lamp pass mean 0.041 -> 0.039 ms (Velho), 0.065 -> 0.051 (Luta); lamp ranking 9-11 ms in all, one lamp per pass, worst pass
  1.46 ms; cube slices 2.9 -> 0.9 ms each on Velho (same runs, 2026-12-28)
- With the limit at 30 the old man gets a second, long shadow from a window (run f56j2d_view30): for F5.6j2e
- ? DirLights are cones (FOV 40-60) and have no cube: props cast none of their light, and our cut ignores the cone
- Play test (build 6b331a44, triage clean, shots `re/captures/user_20261229_lamp_play`): "excellent overall" (user, 2026-12-29); left:
  - An item taken from a counter left its shadow there (f031878 -> f032803): cubes are drawn once and kept. Fix: every 30 passes the props
    in reach are compared (`prop_mark`), a changed cube is drawn again, one whose last prop is gone is dropped; seen gone in game (user, 2026-12-29)
  - Tavern store room, crate and barrels without shadow (f073066): the chandelier's lamp Light7 (-880 116 0) has r 200; crate 185 away
    (share 19), barrels 204 and 240, out of its light. The baskets on the shelves cast (wprops THJORGARDCITY)
  - Table and chairs by the candelabrum do not shade themselves (f036014): F5.6j2c
  - Lamppost Streetlamp6 (-144 48 3824), only the tip of its sun shadow (f053038): right. A house 590-640 units toward the sun shades the
    post up to height 136; from 142 up it is in the sun (rays on the map file, sun 0.433 -0.866 0.250)
- Play test 2 (build 6b3328f6, triage clean, 14 cubes drawn again in 143 s, shots `re/captures/user_20261229b_lamp_play`): "some faults
  persist" (user, 2026-12-29). In the shots: candelabrum table and chairs without self-shadow (f011124, for F5.6j2c); tavern floor shadows
  strong but striped in the shadow-only view and barely visible in the normal image (f008905 / f009082, for F5.6j2e); store room as before

## Lamp shadows on models (F5.6j2c, 2026-12-29)
- Shader path proven on WARP: a model quad under a prop falls from 157 to its base light 64 when its light names the cube, beside the
  prop unchanged (77 = 77); first automatic test of this path (`ddraw11_tests --sun`, "lamp cube on a model")
- Test save TableShadow: Table19 (2960 1 -1008) with Chair72-75 around Candelabra0; lamp Light188 (2944 64 -992, r 250, color 241 235 154)
  sits 26 units above the candelabrum and has a cube with 12 props (wprops THJORGARDCITY; run f56j2b2_user_TableShadow)
- Chair and table origins are 67-144 units from that lamp (wprops), so the lamp term there is not negligible by the pixel falloff
- Runs f56j2c_on/_off/_view (TableShadow, build before the fix): chairs do take the shadow (cube 0), the table does not: its lamp was
  read at 2937 85 -985 instead of 2944 64 -992, 1.44 times too far from it, so no cube matched (`lamp_model`, green in the view)
- Cause: the table's scale is 1.2; `0x10026bc0` puts the scale in the matrix columns and the engine takes the light into model space
  with the transpose (s R^T d), not the inverse (R^T d / s): every scaled model has its lamps s^2 off, in stock too (two lamps agree)
- Fix: `lamp_view.h` entry_to_model / entry_to_world; the per-pixel light of scaled models then comes from the lamp's true place, with
  its radius in model units (core test, scales 1.2, 1, 0.5)
- Floor under the table almost black (luma 40 -> 5, open floor 69): the lightmap there is already dark near the lamp, and our cut took
  the lamp's share a second time. Fix: the cut stops at the map's ambient floor (74 of 255 here; WARP test 96 -> 40). Maps with the
  world sun or no usable floor keep the old rule. ? What makes the baked shadow under the table: not studied
- In game (runs f56j2c_on2, _view2): the table names cube 0, lamp at 2944 64 -992; luma before -> after the fix, lamp shadows off in
  brackets: floor under the table 5.2 -> 28.0 (36.4), in front 4.0 -> 27.2 (39.0), open floor 60.5 in all; the shadow on the floor keeps its shape
- The table top gets darker, 42.0 -> 27.7 beside the candelabrum: the lamp's true place is lower, so its light grazes the top; bright only
  round the candelabrum (view run). Legs no longer lit through the top. Play test pending
- Play test 3 (build 6b343e42, triage without faults, shots `re/captures/user_20261229c_lamp_play`): "when it detects it is right now, but
  some floors have no shadows and some lost the ones they had" (user, 2026-12-29); user's idea: one limit shared by the floors
- Not the limit: at the house (2814 68 1141) 1 lamp was wanted, the one upstairs (2309 256 1212); Light44 (2768 116 1360, 8 props in
  reach) had no cube, table and chairs green in the view. Same for Light43 (3008 116 1600) and the tavern store lamp (-880 116 0)
- Cause (since F5.6j2d): the client holds only the objects near the party (32 to 223 props in one city; the store lamp 7, then 34 in reach,
  object_list lines of user_20261229b), and each lamp's list was made once, from afar, so an empty room stayed "no prop" for good
- Fix: the props around every ranked lamp are compared every 30 passes and a changed list is made again, one lamp per pass; the exit lines
  count lists made again and lamps wanted over the limit of 8
- Play test 4 (build 6b34436f, triage clean, shots `re/captures/user_20261229d_lamp_play`): "now it shows on the floors", "performance is
  good, also in the big city's tavern" (user, 2026-12-29); 18 lists made again, 3 of them empty before; p50 5.58 ms, p99 6.98

## Bootcamp tavern, for F5.6j2e (same session, 2026-12-29)
- User: the shadows on the tavern floor are "strange, barely visible". Clear in the shadow-only view (f030781, f032079), not in the normal
  image (f031005, f032211): luma 18 in one shadow, 29 and 38 on the open floor beside it
- Each lantern gives little (computed at 10700 512 -560, no walls): Light180 43, Light108 33 of 255 over an ambient of 74, so one shadow
  takes away only a part; the sky lamps (Light9 84, Light114 82, Light119 51) are for the outside. ? How much of them the bake lets in
- The 8-cube limit is real here: up to 36 lamps wanted at once, over the limit in 4910 passes of the session (user's idea of one limit
  shared by all the floors); which lamps lose their place is not known

## Shape of the shadows (F5.6j2e1, save TavernaFraca, 2026-12-29)
- Stripes: the floor hid itself from a low lamp. Lamps hang 124 above it; 500 units away the floor's depth changes ~17 units per map
  texel, the slack there was 14 (8 + 1.5 texels of 4.3) and the filter reads 2 texels around
- Fix: per tap, the world depth is compared with the depth of the receiver's own plane at that tap (1 / z is linear on a plane) when that
  is nearer; `plane_run` in ddraw11/device.cpp. WARP low lamp test: part of the lamp taken along one shadow 0.43-0.96 -> 0.99-1.00, a wall
  before the floor still stops it. In game the stripes are gone (runs f56j2e_base_view, f56j2e_new_view)
- Cost: p50 5.58 ms on and off; GPU scene pass on 4.16 and 3.99, off 4.03 and 4.05 ms (runs f56j2e_cost0/1, costb0/1): within noise
- Models as receivers (no normal passed) keep the old compare
- Stool backs floating on the floor at the bar (user, play test 2026-12-29): the counter stands between lamp Light108 and the stools' legs
  (height 4-32; over 45-60 the way is open, rays on BOOTCAMP.DAT), so our world test cut the legs' shadow. But the bake has one texel per 64
  units: the counter's shadow is only a soft fade (90-117 at the stools, 145-188 60-120 units on), nothing for the cut shadow to join
- Fix: close behind a prop (96 units, faded over the last third) a wall before the prop does not cut its shadow, a wall after it does; the
  ambient floor keeps it from going black. Props no point of which (6 rays) the lamp sees are left out of the cube: no shadows next door
- In game: the stool's shadow runs from its feet, legs and rungs included, seen in the normal image too (runs f56j2e_near_view, near_on)
- Cost: 347 of 494 props left out, rays 18.3 ms in all, slice 4.0 -> 1.6 ms mean; p50 5.58; GPU scene 4.27 ms (3.99-4.16 before, one run)
- Play test 2 (build 6b344cbb, triage clean, p50 5.58, p99 7.28 ms, slice 1.30 ms mean): "great, no visible bug" (user, 2026-12-29)
- ? Characters behind a counter still lose the legs of their shadow (their tiles use the cube's wall test): not looked at
- Wardrobe (Cabinet1 11612 500 -1756, lamp Light140): an Invisible.dtx box (11596-11628, 500-596, -1788 to -1724, flags 0x1085) stands
  around it and blocked the middle of its shadow. The user's shot is older than the fix of F5.6j2d that takes such panes out of the world
  layer. Full in the play test (user + shots `re/captures/user_20261229e_shape`, 2026-12-29)
- 13 lamps wanted for the 8 cubes at this save; 5 of the 8 are sky lamps with a wall to the camera (`lamp_pick`, run f56j2e_base_on)
- Save AndarSemIluminacao (THJORGARDCITY, 2026-12-29 20:28): made by the user, ? whether it shows the fault fixed in F5.6j2c or a new one

## Strength, places and weak lamps (F5.6j2e2, 2026-12-31, build 6b345441)
- Indoor shadows gone after Alt+Tab (user, 2026-12-31, build 6b36250b, log `re/captures/user_20261231_alttab`): the engine ends the renderer
  at WM_ACTIVATEAPP 0 and makes a new one on return, same world; our cube slots stayed taken, so of 4 slices only slice 3 was drawn again.
  Fix: a new renderer context empties the slots (`forget_cubes`, line `new renderer context: N lamp cubes to draw again`)
- Play test of that fix (build 6b362ac4, triage clean): after Alt+Tab the 8 cubes were drawn again within 1 s of the new renderer; "perfect" (log + user, 2026-12-31)
- A stronger share alone shows little: the exact cut already stops at the ambient floor on much of the tavern floor. Pixels darker than
  today by > 3 of 255 at TavernaFraca: x 1.5 114 k, x 2 down to 80% of the ambient 276 k, x 2 down to 60% 345 k of 3.69 M (one frame each,
  130 frames apart, NPC and flame motion included; run f56j2e2_looks)
- Only lamps with world above them get it (`lamp_roofed`, ray up): the r 1500-2000 sky lamps read roofed 0, the lanterns 1 (same run)
- Places: 13 lamps wanted at TavernaFraca, only 3 reach a prop the camera sees, all 3 hold a cube; Velho: 7, all 7
  hold one. The other cubes hold lamps of props out of sight (`lamp_pick: wanted lamp` lines, runs f56j2e2_looks, f56j2e2_weak)
- Weakest lamp 40 -> 30 at the church: next to no visible difference by eye (run f56j2e2_weak, comparar_igreja.png)
- Chosen: x 2 down to 60% of the ambient (D588). Cost: GPU scene pass 4.227 and 4.265 ms, with the exact share 4.180 and 4.260; p50 5.58 in
  all four (runs f56j2e2_cost2/4 against cost1/3, build 6b361db9): within noise
- Play test (build 6b361db9, triage clean, no marks, p50 5.58, p99 7.12 ms): "it turned out good" (user, 2026-12-31)
- Places while walking: up to 32 lamps wanted, over 8 in 13454 passes; in the samples (every 600 passes, `lamp_pick`) the only lamps that
  light a seen prop without a cube are the bootcamp's sky lamps (roofed 0, props 757 or more away); none under a roof, none in the city
