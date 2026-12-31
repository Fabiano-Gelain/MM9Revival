# Effects: lighting, model shadows, water (F5)

Subsystem: how the scene is lit (lightmaps, light grid, model lights, sun) and where shadows, dynamic light and water
are drawn; where a new pass fits in our D3D11 layer. Meters: static `re/exports/d3dren.c`; runtime `ddraw_api`, `pick`
(F3); planned `model_light`, `pass_map` (F5.0).

Status: partial (F5.0: model lighting and shadows mapped, runtime values; F5.2: world positions rebuilt in our layer).

## Console variables (d3d.ren; cvar object +0x00 int value, +0x04 float value)
- `0x1007b6ce` | ModelSunVariance (obj 0x1009a0a4) default 0.05; ModelApplySun (0x1009a084) 1; ModelSaturation (0x1009a064) 2.0; DrawModelsRigid (0x1009a044) 1 (disassembly, 2026-12-06)
- `0x10031c3b` | ModelShadowAlpha (obj 0x10097170) default 230, ModelShadowOffset (0x10097150) 0.05, ModelShadowProj (0x10097130) 0 = off (disassembly, 2026-12-06)
- `0x10036810` | ModelShadowProjRes (0x100971d0) 128, ModelShadowProjLOD (0x100971b0) 1, ModelShadowProjShow (0x10097190) 0 (decompile, 2026-12-06)
- `0x10006de7` | MaxModelShadows (int 0x100902e4) default 1; `0x100060d7` MaxModelLights (0x10094e2c) 4; `0x10006d37` LightModels (0x100902d8) 1; `0x10006cb3` DynamicLight (0x100902d0) 1; `0x100061df` Saturate (0x10094f9c) 0 (disassembly, 2026-12-06)
- autoexec.cfg sets MaxModelShadows 1, ModelShadowAlpha 120, MaxModelLights 5, VS_LIGHTS 128, EnvMapEnable 1 with `textures\environmentmaps\outdoortest.dtx`, lightmap 1; ModelShadowProj, Saturate, ModelSaturation not set (file read, 2026-12-06)
- d3d.ren also names: EnvMapAll, EnvMapWorld, EnvMapPolyGrids, LightAddPoly, FastLight, LightmapsOnly, ShadowZRange, ShadowLodOffset, LightModelSprites, AmbientLight, DirLight, ShadowLightDist/ProjectLength/SizeX/SizeY (strings, 2026-12-06)
- ? World properties in lithtech.exe strings: ShadowEnable, ShadowLightDist, ShadowProjectLength, ShadowSizeX/Y, AmbientLight, DirLight, LightTableRes, EnvMapAlpha, FullLightScale (strings, 2026-12-06)

## Model lighting (CPU; D3D LIGHTING is 0)
- `0x10076154` | model draw (9188 bytes): calls the light setup 0x10078ca4 per model, logs "SetupModelLight: %d (%d lights)" (decompile, 2026-12-06)
- `0x10078ca4` | model light setup: ambient = object color bytes +0x94..+0x96 scaled by 3 constants (0x100b4e34..3c); multiplied by ModelSaturation only when Saturate != 0 (decompile, 2026-12-06)
- `0x10078ca4` | object flag +0x88 & 0x200 -> fullbright: no lights, light-grid color 255,255,255 (decompile, 2026-12-06)
- `0x10078ca4` | sun: with a light grid (0x1009419c), ModelApplySun != 0 and a non-black sun, direction (RenderStruct copy +0x130..+0x138) goes to model space (+0x648, negated), color +0x13c..+0x144 to +0x63c (decompile, 2026-12-06)
- `0x10078ca4` | sun visibility +0x654 cached per object; 0x1007ac14 recomputes it when the object moved more than ModelSunVariance (decompile, 2026-12-06)
- `0x10078ca4` | ambient from the world light grid (0x1009419c): model position into grid cells (+0x140 origin, +0x134 scale, +0x118 size clamp), result color to +0x658..+0x660 (decompile, 2026-12-06)
- `0x10078ca4` | dynamic lights: array 0x10094078, count 0x10094074; each within its radius (light +0x188, minus model radius) is added, up to MaxModelLights (+0x30c); 0x2c-byte entries at +0x48: model-space position, direction, color (light +0x94..+0x96), r^2, 1/r^2 (decompile, 2026-12-06)
- `0x10078ca4` | then static world lights through a BSP query (light grid +0x6c vtable +8, callback 0x100789f0) until MaxModelLights (decompile, 2026-12-06)
- `0x10078ca4` | thiscall (ecx = model draw context), called once from 0x100777ae; prologue `55 8B EC 81 EC 60 04 00 00` (disassembly, 2026-12-06)
- `0x1003d720` area | per-vertex model color: base = grid color (+0x658); if s = (N . sunDir) * sunVis > 0, base = lerp(grid, sunColor, s) (decompile, 2026-12-06)
- `0x1003d720` area | each light adds color * (1 - d^2/r^2) * (N . L) when N . L > 0 and d < r; L is the direction from the model center, not per vertex (decompile, 2026-12-06)
- `0x1003d720` area | final = sum * objColor/255 (+0x630..+0x638) + global add (+0x624..+0x62c, RenderStruct copy +0x1c..+0x24), clamped to 255 per channel (decompile + constants 0x100b28c0.., 2026-12-06)
- Consequence: up to MaxModelLights (5 in autoexec.cfg) are summed with no normalization and clipped at 255; one light direction per model lights a whole side evenly: a candidate for the "spotlight" faces (D101), to confirm with runtime values (2026-12-06)

## Model lighting at runtime (`model_light` meter, runs `re/captures/ab/f50_base`, `f50_proj`)
- Hook life: installed at the world attach (d3d.ren at 0x0b500000), removed in Term at quit (disable 0, remove 0); 12661 setups / 63 lines (Start), 1808 / 9 (Island 2) (log, 2026-12-06)
- Save Start now opens in an outdoor courtyard (trees, barrels, sacks): no character in view at frames 1-600; the old man needs a new game (seen in game, 2026-12-06)
- Island 2 and Start props: sun color 0 0 0, visibility 0 (no sun reaches models), lights 0, add 30 30 30, grid 100..255, object color 255, scale 1.0 (log, 2026-12-06)
- A model on a grid cell of 255 gets 255 + 30, clipped: flat full white with no shading from normals (no sun, no lights): matches the over-bright look (D101) (log + formula, 2026-12-06)
- `ModelShadowProj 1` from the console at world frame 2: Start shots identical to the base run; Island 2 1547 scattered pixels differ (likely foliage animation); no model shadow seen, no character in view (abdiff by PIL, 2026-12-06)

- Save Start made again at the old man (runs `f50_start2`, `f50_start2proj`): old man = `models\PeasantM2.abc`, camera 130 away, flags 00003083 (play test + log, 2026-12-06)
- Old man: grid 251 255 255 (already at the clip), add 30, sun 255 255 206 dir (0, 1, -0.01) vis 0, 5 lights: 4 lamps r 500 at ~425 color 236 190 254, 1 white r 700 at 169 (model space -16, 166, 27: above, in front) (log, 2026-12-06)
- So the old man's "spotlight" is the clip: grid alone reaches 255 and five lights add on top; every lit vertex saturates and shading from normals disappears (log + formula, 2026-12-06)
- `ModelShadowProj 1` at the old man: no shadow in the shot; only his animation differs (965 px around him); the stock shadow (MaxModelShadows 1) is not visible either (shots compared, 2026-12-06)
- ? Model data +0xd4 (shadow switch read by 0x1002e2f0) is probably 0 for PeasantM2 and the props; not read yet (2026-12-06)

## Model light replica and soft light (F5.4, D192-D195, save Start, runs `f54_*`)
- `0x1003d724` light part (disassembly): x87, every sum in the engine order; sun s = ((nz sz + ny sy) + nx sx) * vis,
  lerp only when s > 0; light: N.L > 0 and r^2 > d^2 (vertex position +0x08 minus light position, per vertex), f =
  (1 - inv_r2 d^2) N.L; final = c * obj + add, > 255 -> 255, stored as float then fistp (round to nearest); constants
  0x100b2884.. and 0x100b28c0.. are 1, 0, 0, 1, 255 x 6 (ctx.py + PE read, 2026-12-08)
- Source vertex (piece +4 array, 0x20 bytes): +0x08 position, +0x14 normal, model space, not skinned (decompile, 2026-12-08)
- `core/model_light.h` replica vs engine bytes in game: 2467860 vertices, 0 differ (char_light meter, run f54_cl0, 2026-12-08)
- Start run: 15.7% of model vertices clip; per call ambient (grid x obj + add) is < 128 in 39119 calls and 255-320 in
  2168 (the old man); stock vertex light: 2080872 < 128, 114182 255-320, 120926 320-400, 151880 above 400 (run f54_off,
  2026-12-08)
- ? The 39119 calls with ambient < 128 are likely our sun pass (grid 0, sun_lighting.md), not the game view (2026-12-08)
- Soft knee 192 + falloff 19: old man crop mean 71.4 -> 70.4, p99 180 -> 176; room light 70%: 68.1 / 167; 50%: 64.3 /
  156: barely visible; the front (camera side) stays bright: the white light r 700 at 169 in front-above gives ~121 x
  N.L even with the soft falloff, plus ambient (shots f54_off/cl1/a70/a50 w00180 crop, 2026-12-08)
- Old man skin = SKINS/PEASANTM2A.DTX (256x256 32-bit, header 164 bytes, 4 mips): face painted light orange with
  highlights, mean RGB 208 156 124 (hand 227 133 80); on screen (stock) the face is 202 144 112: vertex light at the
  clip shows the texture at 100%, so the bright look is the painted skin itself; room light 50% -> 159 115 91 (rez.py extract + numpy, run f54_off/f54_a50, 2026-12-08)
- Room/lights percent (knee 192, falloff 19), old man crop at w00180: stock mean 71.4 p99 180; 70/70 67.5 / 163;
  60/40 64.6 / 148; 50/50 62.4 / 140; replica still 0 differing vertices in every run; shading on sleeves and sides
  shows from 60/40 down (runs f54_7070, f54_6040, f54_5050, 2026-12-08)

## Model shadows (d3d.ren)
- `0x1002e2f0` | model shadow entry: count = MaxModelShadows clamped to 0..3, returns at 0; needs model +0xd4 (shadow flag) and two renderer globals 0x10095cd0, 0x10095d58 (decompile, 2026-12-06)
- `0x1002e2f0` | ModelShadowProj != 0 -> projected-texture shadow 0x10031d30; else the stock path with a fixed light direction (0,-1,0) (straight down) (decompile, 2026-12-06)
- `0x10031d30` | projected shadow (12 KB): power-of-2 texture of ModelShadowProjRes, "Shadow -> Find/Setup/Texture/Draw" timing, polygons clipped onto world geometry (0x10034d70) and drawn with SetTexture/SetRenderState/SetTextureStageState (decompile, 2026-12-06)
- Startup log strings: "POWERVR DETECTED: disabling shadows and fullbrites", "PERMEDIA 2 DETECTED: disabling lightmapping and shadows" (strings, 2026-12-06)

## Reference: later LithTech renderer (rohit-n/lithtech `runtime/render_a`, sources.md)
- setupmodel.cpp: object color = instance color, LightAdd = SceneDesc GlobalModelLightAdd, then the game's ModelHookFn (SceneDesc) may change both per model; Saturate multiplies the object color by ModelSaturation (as in MM9 0x10078ca4) (source, 2026-12-06)
- setupmodel.cpp SetupModelLight: LightModels 0 or FLAG_NOLIGHT -> ambient 255; sun only with ApplySun and a non-black global light, amount cached unless moved > ModelSunVariance; ambient from the world light table lookup (MM9's grid) (source, 2026-12-06)
- setupmodel.cpp (later version): dynamic lights use D3D attenuation 1 / (1 + 19 d^2 / r^2) and the sun can be partly turned into ambient (GlobalLightConvertToAmbient): two known ways to soften MM9's linear, clipped sum (source, 2026-12-06)
- ? MM9 likely has the same SceneDesc ModelHookFn (game code per-model light hook, cshell.dll); would explain add 30 30 30; not checked (2026-12-06)
- drawpolygrid.cpp: water is a PolyGrid; later engine adds fresnel and bump-mapped env maps; MM9 d3d.ren has only DrawPolyGrids, EnvMapPolyGrids, BumpMap strings (no fresnel); autoexec EnvMap = textures\environmentmaps\outdoortest.dtx (source + strings, 2026-12-06)

## Frame passes (`render11 census`, save Start at the old man, world frame 180, run `f50_census`)
- One frame: 688 draws in 37 groups; every draw is pre-transformed (FVF 0x1c4/0x2c4, XYZRHW); no XYZ draw in this frame (census, 2026-12-06)
- 1 sky: d3d.ren+16a70, Z off, 4 draws, z 0.9999 (census, 2026-12-06)
- 2 world lightmap pass: sites 3f90b..3f9cf via 664ad, opaque, Z write on, 64x64 A1R5G5B5 pages (creator +60252), 205 draws (census, 2026-12-06)
- 3 world color pass: d3d.ren+642dc, blend ZERO/SRCCOLOR (multiply), Z write on, DXT1/DXT5/565 textures, 160 draws; then +63446 two-texture pass (stage 1 op 8 = ADDSIGNED, detail), 39 draws (census, 2026-12-06)
- 4 models: d3d.ren+82863 (82ac4, 82af5), TRIANGLELIST, opaque, Z write on, 11 draws 1128 vertices (the old man, 256x256 565 skin), z 0.94 (census, 2026-12-06)
- 5 translucent world surfaces: d3d.ren+59ed9, FVF 0x2c4, SRCALPHA/INVSRCALPHA, Z write off; 84 R5G6B5 128x128 draws appear twice (z 0.9866 and 0.9805: once from +5bd82, once via sprites +7b09c) (census, 2026-12-06)
- 6 sprites (halos): d3d.ren+7b09c, 16x16 4444, blend SRCALPHA/INVSRCALPHA then ONE/ONE (additive), Z write off (census, 2026-12-06)
- 7 HUD 2D: d3d.ren+1bc4b, Z off, z 1.0, 64x64 tiles (creator +1b23e) (census, 2026-12-06)
- Old man model data +0xd4 (model shadow switch) = 0: the stock and projected model shadows are skipped for him (model_light, 2026-12-06)

## What our layer sees
- World and models are pre-transformed (FVF XYZRHW 0x1c4/0x2c4, CPU-lit diffuse); a few vertex-buffer draws are XYZ with WORLD/VIEW/PROJECTION set once per scene (rendering.md F3.1, 2026-12-05)
- Consequence: a new shadow/light pass in the D3D11 layer must rebuild world positions from screen x, y, z, rhw and the scene matrices, or get them from the engine (2026-12-06)
- `0x1000c930` | once per scene: SetTransform WORLD/VIEW/PROJECTION from the view struct 0x10093b70 (+0x21c, +0xdc, +0x11c), each transposed by 0x1000c868 (disassembly, 2026-12-06)
- Start at the old man (run `f52_census`, 800x600): WORLD identity; PROJECTION = perspective / far 8000 (P11 1/8000 at fovX 90, P22/P34 = cot 33.75 deg, near 7); inverse VIEW gives the camera 10173.4 571.0 -2629.8 = SceneDesc position (census, 2026-12-06)
- XYZRHW vertices are made with exactly these matrices: rhw = 1/view z; screen z equals PROJ's z/w within 4e-6; x, y = viewport center + ndc * half size (3 old-man vertices, numpy, 2026-12-06)
- Rebuild: zv = 1/rhw, xv = ndc x * zv * P34/P11, yv = ndc y * zv * P34/P22, world = view * VIEW^-1; the 3 old-man vertices land 5.6-6.4 units from model_light's 10144 538 -2752 (numpy, 2026-12-06)
- `core/reproject.h` (F5.2): screen x, y, rhw -> world with the census VIEW/PROJ/viewport; in-memory test: 750 synthetic points (4:3, 16:9, 21:9 Hor+, 2.4x, offset viewport) round trip < 1e-3 px and units; the 3 real old-man vertices within 7 units (core_tests, 2026-12-06)
- Run `f52_grid` (Start, ourswide 1067x600): old man rebuilt from 1128 vertices, box 28.6 x 69.2 x 18.5 holds model_light's origin, 2.6 units from its center horizontally; round trip 0.0000 px; `reproj_check.py` PASS (log, 2026-12-06)
- World grid (64 units, D105): lines lie on floor, walls and the stage in perspective and stay on the same windows/stage after the camera turned (shots w00180/w00600 _hi, 2026-12-06)
- Scale: the old man is ~69 units tall: 64 units ~ one human height (census box, 2026-12-06)
- Draw classes for effects come from the d3d.ren call site (census): models +82863 (shadow casters), world lightmap/color passes (receivers), translucent +59ed9, sprites +7b09c, 2D +1bc4b (census, 2026-12-06)

## Character shadows in our layer (F5.3)
- `0x10074010` | per-model draw, cdecl (list ctx, object): callback of the model lists 0x1007f440 from 0x10029890 (opaque, list +0x144) and 0x100299d0 (list +0x184); culls, then draws via 0x10076154; prologue `53 8B DC 83 EC 08` (disassembly + decompile, 2026-12-06)
- Census sites after the innermost are stale stack words (82ac4 is a VB Lock return inside 0x10082a74), not a call chain; model draws go through the VB flush 0x100827c4 (DrawPrimitiveVB) (disassembly, 2026-12-06)
- Run `f53_looks` (Start, ourswide): ~10 caster draws per frame inside the hook span = census model group (10-11 draws, 1131 vertices); 1 map per frame; ~205 receiver draws per frame; census 688 draws / 40 groups with shadows off and on (log, 2026-12-06)
- Same run, light (0.25, -1, 0.15) (16 deg tilt), fade 160: shadow only a faint blob under the feet; mean darkening 14 / 17 / 21 levels for strength 0.35 / 0.5 / 0.7; the body hides most of it from the usual camera (shots + numpy diff, 2026-12-06)
- Run `f53_looks2` (35 deg light, fade 400): shadow cast on the floor beside the feet, darkening 25 / 30 / 36 levels (variants A / B / C); 16 per-pixel rotated Poisson taps left visible grain; the blocky floor was the A/B run's point texture filter, not the shadow (shots + numpy diff, 2026-12-06)
- Fix: fixed 4x4 blocker search + 8x8 tent-weighted bilinear comparison grid: smooth edge, no grain; run `f53_looks3` (filtered textures, MSAA 4x, 1067x600) (shots, 2026-12-06)
- `0x10074010` | culls each model with the camera planes (0x10073f00 on 0x10093b64) before drawing: a model off screen is not drawn and casts no shadow in our layer (decompile, 2026-12-06)
- Play test: shadows faded "at certain angles"; gone after 2 Alt+Tabs: log `render.Term (shadows) skipped: slot points into another module`, then `model draw (shadows) skipped: MinHook failed`, 0 model spans per frame afterwards (play test + triage, 2026-12-06)
- Cause: model_light and shadows both swapped the Term slot; the second saw it pointing into our DLL and skipped, so its d3d.ren code hook was never removed before the unload. Fix: render_attach owns Term (`on_term`) (log + code, 2026-12-06)
- Run `f53_alttab` (Start, 2 automatic Alt+Tabs, camera turned with the arrow key): hook removed and reinstalled at each reload, 11 caster draws per frame after both; shadow present in every shot incl. the old man at the screen edge; 0 of 680928 caster vertices off screen (log + shots, 2026-12-06)
- Play test 2 (Start, prints f001860-f003256): old man cut by the screen edge in 4 prints, 0 caster vertices off screen in every window: the engine clips model triangles to the viewport on the CPU; the parts off screen cast no shadow (log + prints, 2026-12-06)
- Same session, PresentMon (2560x1440, MSAA 4x, shadows on): 140.6 fps avg incl. loads, p50 5.56 ms (180 cap held), frametime meter p99 5.68 ms, 0 dropped (presentmon.py + log, 2026-12-06)
- `0x10073f00` | model cull: sphere vs six planes at 0x10093f40 (0x10093fa0 for flag 0x40 models), n.p - d < -r = out; clears bit i of 0x10093b64 when fully inside plane i; bit 0 = near (its clipper 0x10007d80 tests view z vs 0x10093bf8) (decompile, 2026-12-07)
- `0x100189b0` | cvar UseD3DClip -> 0x10095b10 (default 0, list 0x10094280 re-read each frame by 0x10005ec0): 1 = CPU clip only the near plane, D3DRENDERSTATE_CLIPPING on; run f53b_clip1: 1699 caster vertices off screen vs 0 with 0 (disasm + log, 2026-12-07)
- `0x1003d3e0` | vertex transform: full projection matrix when 0x10093b64 == 0, else view space for the CPU clipper; `0x1003d370` picks 0x1003c8f0 (no clip) when flags & 0x3f == 0, else 0x1003bbd0 (clip), 0x1003adc0 (flag 0x40), 0x1003cca0 (chrome / VB cache) (decompile + disasm, 2026-12-07)
- `0x1003c9a6` | no-clip routine drops back faces on the CPU when ctx+0x688: sign * ((b-a)x(c-a)) on screen, negated when 0x1009403c, kept if > 0x100971f4; 0x688 = 1 unless ctx+0x680 == 1 or chrome +0x684 (then D3DCULL_CCW); the clip routine 0x1003bbd0 always culls (disasm, 2026-12-07)
- Run f53b_clip0 (Start, camera turned): caster triangles 100% one winding = back faces never reached the map (shadow loses parts by camera angle); camera away: 0 casters, 82.8 of 83.4 model spans culled (log, 2026-12-07)
- Fix (F5.3b): hook 0x10029db0 zeroes the flags when the near bit is clear (GPU clips), patch 0x1003d13c `mov eax,1` -> load of our flag (0 while a caster draws), ddraw11 redoes the facing test for the screen; planes 1-5 moved out by ShadowCullMargin in the cull (code, 2026-12-07)
- Play test (prints f1704, f2295, f5180): stretched triangles (monster spike, huge floor/ceiling shadows, widest tile 560 units) and a hollow wooden frame (play test + log, 2026-12-07)
- `0x10076154` | builds the projected bone matrices (0x1007a974 into ctx+0x614) only when 0x10093b64 == 0 there: clearing the flags later (0x10029db0) used another model's matrices = the stretched triangles; fix: clear them in a hook on 0x10076154 (decompile, 2026-12-07)
- `0x1003cc30` | ctx+0x680 == 2 draws the model's cached buffer whole, no CPU cull in stock; culling it on screen removed faces (hollow frame); fix: cull only ctx+0x680 == 0 and not chrome (disasm, 2026-12-07)
- Run f53b_fix1 (Start, walk + turns, old man only): flat 0, widest tile 160, all renders plain state; frame, tree, monster not reached by the automatic walk (log + shots, 2026-12-07)
- Play test 18:57 (Start, bootcamp + tavern, 16 prints, walking sequences): shadows completely wrong; tree blobs only from some positions (f016294..f017848) (play test + prints, 2026-12-07)
- Same session: dark blobs on the bar's lower shelf under the counter top (f014196) and on the tavern floor away from casters (f011177) (prints, 2026-12-07)
- Same session log: outdoors 40-53 caster tiles per map (trees, props), widest 1072-1376 units in a 512-texel tile, up to 82 casters left out of the 64 tiles (log, 2026-12-07)
- `src/ddraw11/shadow.cpp` | the map holds caster depth only and the receiver test is "below the stored caster = shadowed": nothing blocks the light between caster and receiver, so a shadow goes through counters, floors and walls (code, 2026-12-07)
- Run f53b_new: winding 51.6% / 48.4%, on screen 279 kept / 264 dropped per frame, camera away 10.6 caster draws per frame all off screen (shadow kept); frame 150 vs old: only darker pixels in the shadow, character unchanged (log + numpy diff + shots, 2026-12-07)

## Water
- Oceans are solid and dark; other waters (rivers, ponds) are transparent (seen in game, 2026-12-06)
- Water types: ocean solid and deep (save Island); fountain solid and shallow (Fountain); sewer indoor, transparent, shallow (Sewer); bootcamp water medium depth, transparent (Water, screen center); likely more (seen in game, 2026-12-14)
- `0x1004d270` | PolyGrid draw (10 KB): env map only when 0x10095cc0, 0x10096964, the grid texture's +0x28/+0x2c and EnvMapPolyGrids (0x10098378) are set; DrawPolyGrids (int 0x100902cc) gates 0x100502d0 / 0x10050420 (decompile, 2026-12-06)
- Island 2 census (run `f50_census_island`, ocean in view): 272 draws, 21 groups; no group has a site inside 0x1004d270; sky, world lightmap/color passes, translucent +59ed9 (12 DXT5), 4 model draws via +82863 (census, 2026-12-06)
- `0x100241f4` | object renderer (8.6 KB) reached from the object dispatcher +74784: 100 opaque single-pass draws, no lightmap, DXT1 256x256 / 128x128, z 0.878..0.9994 (census, 2026-12-06)
- ~~? The dark ocean is one of the 0x100241f4 groups~~ wrong: the ocean surface is a translucent world surface (d3d.ren+59ed9) over a dark terrain-object seabed (+261ac) (census + pick, runs f57a_*, 2026-12-14)
- No water in saves Island, Fountain, Sewer, Water goes through the PolyGrid draw 0x1004d270; every water surface is flat (one world y) (census + pick, runs `re/captures/ab/f57a/<save>`, 2026-12-14)
- Island ocean: translucent pass +59ed9, FVF 0x2c4, one stage DXT5 128x128, Z test on / write off, SRCALPHA/INVSRCALPHA, diffuse 646464 alpha ff, plane y -63 over 26000 units; seabed = terrain objects (+261ac) near black (pixel 100e0d -> 060c19) (census + pick 400,450, 2026-12-14)
- Sewer: translucent pass +59ed9 at y 12, same R5G6B5 128x128 texture as the floor under it, diffuse ~46 alpha cc (0.8); floor = world lightmap pass (+685a2) at y 0 (census + pick 400,470, 2026-12-14)
- Water (bootcamp): translucent pass +59ed9 at y 464, DXT5 128x128, diffuse d0 alpha cc; under it terrain objects (+261ac) (census + pick 310,400 / 400,450, 2026-12-14)
- Fountain: OPAQUE world lightmap pass (+685a2, FVF 0x2c4, DXT5 128x128 + 64x64 lightmap, Z write on) at y 497; the basin bottom (+261ac) is drawn after and fails Z: a see-through fountain (D305) needs this surface moved to a translucent draw (census + pick 400,400, 2026-12-14)
- Water = world polygons with an animated texture `Sprites\Water\<name>.spr`: ISLEOFASHES `Ocean` (0x15108, Ocean4, y -64);
  BOOTCAMP `WorldObject1` (0x5088, Ocean4, y 464), fountain in `PhysicsBSP` (0x5081, Ocean4, y 497); BEETHOVEN
  `WaterTop1` (0x5088, slime, pan "2 2", y 12) (wgeom, 2026-12-14)
- Flags: translucent waters have 0x8, the opaque fountain 0x1 without 0x8; all .spr waters 0x4000 (unknown); LT1 RE names
  (worldbsp.d, not official): 0x1 Solid, 0x8 Transparent, 0x80 LightMap, 0x1000 DirectionalLight (wgeom, 2026-12-14)
- 45 worlds (`tools/wwater.py`): .spr waters Ocean, Ocean3, Ocean4, slime, Water115(flowing), water123(flowing), water125;
  most polys water123 (9996, 0x4108), water123flowing (784, 0x5088); also .dtx frames and WaterMarker.dtx volumes;
  cave_wall_lava is lava (wwater, 2026-12-14)
- Bit 0x4000 = animated sprite texture, not water: also perception.spr, twinkle*.spr, torchflame2.spr, thjoradtank.spr;
  a water test needs the texture name (`sprites\water\`) (wgeom over 45 worlds, 2026-12-14)
- `0x41ff70` | runtime surface (0x48 bytes, BSP +0x78 array): +0x4 O, +0x10 P, +0x1c Q, +0x34 plane pointer, +0x38 file
  flags (low 29 bits; top 3 = axis), +0x3e texture index (word), +0x44.. 4 bytes (disassembly 0x420700-0x4207d0, 2026-12-14)
- `0x41ff70` | BSP +0xb8 texture name block, +0xbc name pointer array, +0xc0 count; polygon +0x28 -> its surface: so
  polygon -> surface -> name in RAM, if the block is not freed after load (decompile, 2026-12-14)
- RAM check at world load (`water:` census, sun_view): polygon -> surface -> name readable for every polygon (0
  unnamed); water sets per model|texture|flags equal the file on ISLEOFASHES 1, BEETHOVEN 5, BOOTCAMP 5 (diff 0) (runs
  f57a/wcensus + `wwater.py --runtime`, 2026-12-14)
- BOOTCAMP holds 3 waters: WorldObject1 (Ocean4, 0x5088), fountain PhysicsBSP (Ocean4, 0x5081, opaque), WorldObject85/87
  (water123, 0x4108, translucent, no lightmap, 168 polys); BEETHOVEN also water125 (opaque 0x5081 + 0x5088) (RAM census,
  2026-12-14)
- Draw link (census points matched to the water polygons, tol 2): water surface groups 100% on water (Island +59ed9
  21/21, Fountain +685a2 15/15, Sewer +59ed9 61/61, Water +59ed9 4/4; far ocean 7/9); every other group <= 3% (shore
  edges, feet at water level) (runs f57a/link_*, `wwater.py --draws` exit 0, 2026-12-14)
- Consequence for F5.7b: a draw is water when most of its triangles land on a water polygon (~170 polygons per world,
  all flat, normal +Y); opaque waters (flags 0x1, e.g. fountain, water125) must be drawn translucent for D305
  (2026-12-14)
- Screen z of world draws = P33/P34 + P43/P34 x rhw (affine in rhw): Water census g2/g3 vertices within 4e-6 of it
  (proj 0.000125109/0.000125/-0.000875766); so the Z buffer gives view depth back; sky draws (Z off) carry a fake z
  0.9999 (run f57a/link_Water, 2026-12-14)
- SSR built (F5.7b1): water = blended, Z-tested, no-Z-write draw whose sampled triangle centers lie > 50% on water
  polygons; frame copy (image + Z) at the first water draw; Island 9.1 water draws and 0.87 copies per frame, CPU
  0.017 ms, frametime p50 5.58 / p99 6.28 at the 180 cap; Water save diff only in the water band, max 25 levels
  (session log + runs f57b1/water_on/off, 2026-12-14)
- Play test: SSR works on the ocean, but the effect dies looking down and dark shadows show at the screen edges; planar
  reflection wanted (D310) (seen in game, F5.7b1 session, 2026-12-14)
- See-through by depth built (F5.7b2a, D312, D317): alpha = 1 - clear x (1 - path/depth)^2, path = water crossed from
  the Z copy, no bottom = opaque; save Water: 3.8 water draws/frame all see-through, CPU 0.027 ms/frame; diff only in
  the river band (y 681-1349 of 1440); shore clear, pond centre opaque at depth 300 (path median ~105 units, pillar
  bases > 300): the stock alpha 0.8 showed the submerged pillars, depth 300 hides them (runs f57b2a/clear_off,
  clear_on, depth_view, 2026-12-14)
- Depth 600 + game-alpha floor (D318, D319): save Water shore clear, submerged pillar bases and the pond bottom
  visible, centre bluer; diff only in the river band (587661 px, max 139); 3.8 see-through draws/frame, CPU 0.029
  ms/frame (runs f57b2a_2/clear_off, clear_on, depth_view, 2026-12-14)
- Play test 1 (F5.7b2a, depth 600, clear 85%): bootcamp moat (Water) too clear, ocean (Island) too dark,
  sewer no visible change; log clean, every water draw see-through (7.9-12.4/frame, 0 not drawn by us), frametime p50
  5.58 (cap) as before; key shots Island f6961/f29558, BeetHoven f39367 (play test + triage, run session/f57b2a_s1, 2026-12-15)
- The moat/pond of save Water is `Ocean4` (ocean class) like the Island `Ocean`: ocean/other values cannot tune them
  apart; Island shallow band shows the near-black seabed through, darker than the stock dark-blue surface; the sewer
  water uses the same texture as the floor under it, so a lower alpha changes little (effects.md lines above, shots)
- Depth 450, clear 85% (D324): save Water shore clear, pond middle bluer than at 600, pillar bases still visible; per-map
  keys resolve at world load (`world 'bootcamp'` in the key lines); BOOTCAMP also has an `Ocean` model (Ocean4, 15108)
  (run f57b2a_3/clear_on; the depth_view run crashed after a focus loss, LESSONS, 2026-12-15)
- Per-map key on the Island: `world 'isleofashes' texture 'ocean4' see-through 0.55 depth 450`, 7.6 see-through
  draws/frame, 0 not drawn by us (run f57b2a_4/island_on, 2026-12-15)
- Fountain frame order: opaque water draw 9 (world lightmap pass), basin bottom draws 401-938 (+261ac), models to 1007,
  first translucent surface draw 1008 (+59ed9, blend, Z write off); sky draws 0-5 have Z off (census f57a/fountain,
  2026-12-14, read 2026-12-17)
- Opaque .spr waters (surface flag 0x8 not set) in 12 of 45 worlds: BOOTCAMP, ARSLEGARDCITY, BEETHOVEN (22 polys, y -1388),
  FROSGARDCITY, GUBERLANDCITY, HALLOFTHEGODS, LINDISFARNEMONASTERY, STURMFORDCITY (wells, fountains), TASARACADEMY,
  THJORGARDCITY, THRONHEIMCITY, WIZARDSLAB; some are boxes with sides and a bottom of the same texture, so only
  polygons facing up may become see-through (wgeom census, 2026-12-17)
- Opaque water drawn late (F5.7b2b), save Fountain: 1.52 draws/frame kept, 0 not drawn by us, frametime p50 5.58 on and
  off; the basin bottom (terrain texture) shows; at 85% clear the basin looks empty (shallow), at 30-45% (mixed from the
  two shots) it reads as water (runs f57b2b/on, off, 2026-12-17)
- Island seabed (F5.7b2c, pick 4 points, census): one terrain draw (+261ac, DXT1 ashcliff.dtx, texel mean 70.8 64.9
  56.7 vs land groups ~120 104 87), vertex diffuse 0x64 (0.39), stage 1 off, fog off; stock-equal pixel 1a1715 with
  WorldSun=0 or Shadows=0, ours 100e0d (x0.6 = shade): shadow-only view blue = world nearer the sun (runs
  f57b2c/measure, sun_off, shadows_off, shadow_view, 2026-12-17)
- The blocker was ISLEOFASHES `BlueWater0` (model flags 0x2): a hidden box of 720 polygons, texture
  `SpriteTextures\Water\Ocean\Ocean4_00002.dtx`, surface flags 0x1081 (solid, lightmap), y -448..-64 over the whole
  sea; never drawn in the census frames; the ocean surface itself (`Ocean`, 0x15108) was never a blocker (0 water
  polygons kept) (wgeom + `sun_map: water blockers` line, runs f57b2c/nowaterblock, shadow_view2, 2026-12-17)
- Water art (`sprites\water\`, `spritetextures\water\`) out of the world layer: seabed white in the shadow-only view,
  pixel 100e0d -> 2c2520 (x2.75, sun-lit); deep-water pixels unchanged (opaque there); 18659 px changed, the
  submerged rock bases show lit (runs f57b2c/shadow_view3, lit, 2026-12-17)
- `spritetextures\water\` polygons in 13 of 45 worlds: `BlueWater<n>` boxes (0x1081) in 1000TERRORS, ARSLEGARDCITY,
  BATHHOUSE (12 models), BEETHOVEN, ISLEOFASHES (720), THJORADMINE; PhysicsBSP/VisBSP water115/slime frames in
  ARSLEGARDCITY (66), BEETHOVEN (81), STURMFORDCITY (3), HALLOFTHEGODS (1); DARKPASSAGEWAY `Ocean` (22); a few
  WorldObject/WaterSurface 0x1085/0x1088 (wgeom over WORLDS.REZ, 2026-12-17)
- Island ocean color: texture mean 17 36 70 x diffuse 0x64 (0.39) = ~7 14 27; the open sea shows no bottom, so only a
  gain on the water's own color lightens it; mean of the water band (150-800 x 300-600) A 48 48 51 (fix only), lift
  50/x1.5 50 52 58, lift 100/x2 53 56 65 (picked), lift 100/x2.8 55 61 76 (runs f57b2c/sim_A-D, 2026-12-17)
- Cost: frametime p50 5.58 ms (the 180 cap) with and without the lift and gain, 245 frames each (runs f57b2c/sim_A,
  sim_C, 2026-12-17)
- Play test on option C: looks very good; lighter (sky-colored) would show the water texture too plainly; next focus:
  waves and water simulation (seen in game, F5.7b2c, 2026-12-17)
- One mirror per frame: at the fountain it takes plane 497, so the pond (400.6) in the same view has no reflection there
  (3.0 no-mirror draws/frame; off: 0) (runs f57b2b/on, off, 2026-12-17)
- First start after a shader change: 55.7 s between the depth buffer and the device lines (every shader compiled), the
  next start 11 s in all (runs f57b2b/on, off, 2026-12-17)
- Opaque water at 35% clear, save Fountain: reads as water with the bottom visible; log clean, p50 5.58 (run
  f57b2b/on35, 2026-12-17)

- Waves (F5.7f1): the engine animates water only by swapping texture frames: Ocean.spr 20 frames, Ocean4 19, slime 20,
  water123 10, water123flowing 20; header dword 2 = 15 for all (? frames per second or ms per frame, not measured);
  no vertex motion, every water surface flat (SPRITES.REZ water .spr headers, 2026-12-17)
- Water texture scale (surface P/Q length = texels per world unit): Island `Ocean` 0.125 (a 128-texel tile = 1024
  units), bootcamp moat `WorldObject1` 1.0 (128 units), fountain `PhysicsBSP` 0.5, water123 2.0 (64 units); wave
  sizes must be set in world units, not texture units (wgeom ISLEOFASHES/BOOTCAMP .DAT, 2026-12-17)
- Shader variants: translucent water = WATER only (no SHC: no sun direction or color); opaque late water = WATER +
  SHADOW; the sun direction for a wave highlight must go into the water constants (WTC) (device.cpp 1908-1912,
  2026-12-17)
- Rain splash art exists: SPRITES\WATER\SPLASH1.SPR / SPLASH2.SPR, one frame `SpriteTextures\Water\rainsplash1.dtx`
  (for F5.7f2; who draws it not known) (SPRITES.REZ, 2026-12-17)
- Rain (F5.7f2): one Rain object in the whole game, STURMFORD `Rain0` (StartOn 1, Rate 256, Velocity -312, ViewDist
  1800, no damage); its volume is world model `Rain0` (Invisible.dtx box, min -10240 -88 -9216, max 9216 512 9216,
  translation -512 212 0), over the whole map; the ocean `BlueWater0` top is y -88; the WeatherMan worlds have empty
  Rain links; no script names rain (wprops + wgeom + SCRIPTS.REZ grep, 2026-12-18)
- Client rain = cshell LineSystemFX (`linesystemfx.cpp`, vtable 0x100c7964, ctor 0x100732e0): Update 0x100737a0 (slot
  8), create-struct copy 0x100734d0, line spawn 0x10073d30, line move 0x10073a80. Fields: +4 client line-system
  object, +0x34 server object, +0x4c center (xyz), +0x7c half dims, +0x88/+0x94 velocity min/max, +0xcc rate (lines
  per second; cvar RainRate overrides), +0xd0 line life, +0xd8 / +0xf0 view distance, +0x118 lines (20 bytes: object,
  life, velocity xyz), +0x11c line count (<= 3000). Lines spawn in the box clamped to camera +- view distance. Off
  (server user flag 0x2000000 clear): Update hides the object and returns before moving lines, so line lives stop
  (decompile, 2026-12-18)
- Rain saves: `OceanRain` and `Traveling` are in worlds\Sturmford (HDR, 2026-12-18)
- Run time (save OceanRain): the fx is seen with rate 256/s, life 2.00 s, length 24, view 1800, center -512 512 0, half
  9728 0 9216 (= the Rain0 box), velocity y -300, 512 lines; RAINING here at world frame 63 with 402 of 512 lines live
  (`rain` meter, runs f57f2/on, off, 2026-12-18)
- Drops: water draws with drops 5.97 per frame (off: 0); frametime p50 5.58 on and off; on vs off images differ on the
  water (waves run by the clock too) and on the game's own rain lines (random per run), nowhere else; rings only
  (waves off): at cell 48 / crest 2 / strength 60 small faint ellipses, at 96 / 3 / 100 clear two-crest rings; with
  waves the 96 set stays visible (runs f57f2/ringdef, ringbig, dry, on2, 2026-12-18)
- Play test (save OceanRain, 2560x1440, MSAA 4x, test profile): looks good; log clean, rain detected at
  load, 4.78 water draws with drops per frame, p50 5.62 ms (triage, 2026-12-18)

- Play test (Drangheim, save UglyWater, fog at 8:15): water whitish, with a visible white line; shot f006010 shows
  light gray bands at the pillar bases and along both shores; the same spot without fog (8:02, f134272) has none
  (play test + shots, 2026-12-17)
- Cause: the game's water draw has FOGENABLE 0 (render11 state #7: DXT5, blend 5/6, Z 1/0, `fog 0`) while world draws
  of the same frame have fog 1; the see-through (85%) shows the fogged bottom through an unfogged surface (log
  2026-12-17 23:34, state lines 1338-1346)
- After loading a quicksave made without fog (arrived from Chasm), Drangheim came back with fog (seen in game, 2026-12-17)
- Fog after a load is the game's: auto_load "quicksave" (it loaded DRANGHEIMCITY, 10:02, not the Drangheim
  spot) shows the same fog in GOG and ours at frames 120 and 600 (run fogwater/quick, 2026-12-17)
- Fix D375, save UglyWater frame 240: pillar-base and shore bands gone, water as dark as without fog; changed pixels
  only in the water area (59639 px > 4 levels, y >= 224 of 600); 2.13 unfogged water draws/frame (0 with
  WaterUnfog=0) (runs fogwater/unfog_off, unfog_on, 2026-12-17)


- Quicksave (Drangheim, fog, after D375): a thin light line (2 px at 2560x1440: cliff 36 35 31, line 47 53 51,
  water 37 44 40) where the water meets the cliff; play test: the edge is too light from the under-water lift (D364, chosen
  on the Island); WARP test "water in fog" (dark wall crossing the water, lift 1.0) shows no line (75 vs below 68 /
  wall 74), so the line was not reproduced in memory; lift turned off (D376) (shot ours_save4_before,
  ddraw11_tests, 2026-12-17)

- Waves first build (F5.7f1): 256x256 R8G8 signed slope map with mips (96 cosine waves, whole wave numbers, RMS 1),
  4 layers (size 1/0.53/0.29/0.17 of the base, 0/37/-52/101 deg, speed ~ sqrt(size)); normal bends the mirror lookup,
  sets the Fresnel, shades the water color toward the sun, sun highlight on top; water draws with waves only (no
  reflection, no see-through) now reach the water shader. WARP: one water row 1 color off, 103-150 on, sky row same
  (ddraw11_tests, 623 ok, 2026-12-18)

- Waves on save Island (frame 260, 800x600 shots): 7.3 water draws/frame all with waves; 25% (bend 12 px) gives
  visible wave relief and breaks the castle's mirror image into wavy pieces; 45% (bend 20) is choppy with white
  highlight specks; frametime p50 5.58 off / on / strong (180 cap, short runs) (runs f57f1/off, on, strong, 2026-12-18)

- Waves bend 5 px (D377), Island frame 260: the castle's reflection is whole again, only wavy, but fainter than with
  waves off (the reflection weight uses the wave normal's Fresnel: tilted facets face the eye more, less reflection at
  grazing view); p50 5.58 (run f57f1/bend5, 2026-12-18)

- Shore fade (D380): alpha x smoothstep over the bottom's depth under the plane (Z copy at the pixel); WARP ramp test:
  deep pixel unchanged (0026cc both), 5 units deep = the bottom (00c000 / 00bf01 with MSAA) (ddraw11_tests 627 ok,
  2026-12-18)
- [render] A water-shader helper placed before wproj/wscene fails to compile (X3004) and the whole renderer refuses
  to start (WARP "HAL device on the back buffer" FAIL): keep water helpers after the WTC functions (2026-12-18)

## Reference: OpenMW planar water (F5.7d1; water.cpp, water.frag/.vert, settings-default.cfg, master, 2026-12-15)
- Reflection = own camera, view matrix `scale(1,1,-1) * translate(0,0,2*waterLevel)` (mirror about the water plane),
  square target `rtt size` 512 by default (512/1024/2048), every cull with the scene (OpenMW water.cpp, 2026-12-15)
- Clip plane at the water (normal up, offset waterLevel), pushed by `|abs(d) - eyeZ| * fov / -15000 - 2.5` units to
  hide shoreline seams; plane flipped when the eye is under the water (OpenMW water.cpp, 2026-12-15)
- Reflection detail 0-5 adds terrain, statics, effects/objects, actors/player, groundcover; default 2 (no actors),
  interiors at least 2; shadows off in the reflection; small features under 20 px culled (OpenMW, 2026-12-15)
- Shader: reflection sampled at screen coords + normal.xy x 0.10; refraction = opaque colour copy; depth = linear
  opaque depth - linear surface depth; absorption to the deep colour from 2500 to 5000 units; no opaque geometry
  behind = deep colour (OpenMW water.frag, 2026-12-15)
- Mix `mix(refraction, reflection, fresnel)`, Fresnel dielectric ior 1.333, alpha 1; sun specular pow(atan(x*1.55),
  256) x 1.5; 6 normal map layers, bump 0.5 (2.5 in rain); refraction bump faded within 300 units of depth (OpenMW
  water.frag, 2026-12-15)
- Consequence for us: the same structure fits (mirror camera into a small target, Fresnel between our depth
  see-through and the reflection); water shader is opt-in in OpenMW (`shader = false`) (2026-12-15)
- Planar mirror proof (F5.7d1): before the game's RenderCamera, the engine's RenderCamera from our camera at the eye
  mirrored in the water plane (quaternion (-x, y, -z, w)) draws world, characters and sky into the mirror target;
  camera below the moat (y 368 < plane 464) still gets the full world (508 draws, 3070 vertices, 0 clears, RenderCamera
  0), the flipped image matches the frame's pillars along the water line (save Water, run f57d1/mirror1, 2026-12-15)
- Mirror pass cost: 1.32 ms CPU avg per pass at 50% (1280x720 of 2560x1440), max 16.3 ms (first pass, camera made),
  visible-leaf list rebuilt twice per frame; frametime p50 5.595 (5.58 before) at the 180 cap (run f57d1/mirror1,
  2026-12-15)
- The engine writes alpha 0 into its scene pixels: a drawn-pixel count must test RGB, not alpha (mirror image, run
  f57d1/mirror1, 2026-12-15)
- Clip: pixels of Z-tested pre-transformed draws with rebuilt world y < plane + 2 dropped; Z-off draws (sky) kept; the
  area of the mirror image above the water line shows only sky (never read by water pixels) (ddraw11_tests mirror,
  run f57d1/mirror1, 2026-12-15)
- The F5.7d1 claim "game frame untouched" was wrong: with the mirror pass every receiver shaded to the baked floor
  (bottom band mean 34.7 vs 106.7; Shadows=0: 106.5 vs 106.7); cause: begin_mirror unbound the shadow layers (t2..t8)
  without bumping the bind-cache generation; fixed, mean 106.7 both (runs f57d2/planar_on, noshadow_*, fix_*,
  2026-12-15)
- Save Water holds two water planes in view: the pillar pond at y 400.6 (4 draws/frame, most triangles) and one at
  464.1 (0.8 draws/frame); the last water draw's plane picked 464 (no reflection on the pond); the plane with the most
  water triangles of the last frame picks 400.6: 3.1 planar draws/frame, 0.77 left see-through only (D337) (water_mirror
  no-image lines, runs f57d2/noshadow_on, fix_on, 2026-12-15)
- Planar build (F5.7d2): Water diff vs off only in the water band (y 743-1342 of 1440, 54521 px > 4, max 21 levels at
  strength 50% x Fresnel), mirror pass 0.99 ms CPU avg, frametime p50 5.58 both at the 180 cap; mirror image 919599 of
  921600 pixels drawn (run f57d2/fix_on, 2026-12-15)
- Play test 1 (F5.7d2, strength 50%, mirror 50%): Island ocean reflects but looks low resolution; bootcamp moat shows
  no reflection (see-through 85% dominates; it may not need one); fountain nothing (opaque water, not a blended
  draw, F5.7b2b); sewer (BeetHoven slime) reflects only from far and vanishes in places (seen in game, 2026-12-15)
- Session 1 log: stamp 6b21d424, clean; Island 9.0 water draws/frame all planar, mirror pass 1523 draws, 3.07 ms CPU
  avg (max 32.9); BeetHoven + bootcamp: 24.5 planar vs 11.2 no-mirror draws/frame (several water planes, one mirror);
  bootcamp planes 400.6 (pond), 617-620 (fountain area), -61 (Island plane carried one frame after the load); eye under
  the plane 141 passes; frametime p50 5.58, p99 13.58 (triage, session f57d2_s1, 2026-12-15)
- BEETHOVEN sewer water (slime, WaterTop1/WaterTop10) is not flat: 206 of 291 polygons slope, polygon mean y 40 to 96
  (eye of the play test shots y 67); a per-draw plane (mean of sampled points) varies by draw, so draws miss the +-8
  tolerance and a chosen plane above the eye skips the pass (eye under 141 passes): the reflection vanishes when
  looking down (play test shots f014030 vs f014960, same spot, 6 deg lower) (wgeom BEETHOVEN.DAT, session f57d2_s1,
  2026-12-15)
- Mirror at full resolution (D339) on Island: frametime p50 7.12 (50%) -> 7.58 ms (100%), mirror pass 3.05 -> 3.32 ms
  CPU (2375 draws per pass); both above 130 FPS (runs f57d2/island_m50, island_m100, 2026-12-15)
- Plane under the eye + 32-unit fit (D342), save Sewer: eye under 0 of 602 passes, 27.8 of 27.9 water draws/frame
  planar, mirror pass 0.71 ms, p50 5.58 (run f57d2/sewer_fix, 2026-12-15)
- Characters out of the mirror by clearing the object visible flag (+0x88 bit 0) during the pass: 33 hidden per pass,
  but draws per pass unchanged (507.7) and the shots equal: the flag does not stop the draw here (run
  f57d2/planar_nochars, 2026-12-15)
- `0x10074010` | per-model draw: first bytes `53 8B DC 83 EC 08 83 E4 F0`, object = 2nd arg (+0x1cc model data), passed
  as a callback pointer at 0x10029983 and 0x10029a01; it tests model data, frustum (0x10073f00), never +0x88 bit 0
  (disassembly + decompile, 2026-12-15)
- Hooked during the mirror pass with WaterMirrorChars=0: 16.0 characters skipped per pass on save Water, draws per pass
  unchanged (487.5 both): no character of that save is in the mirror's view (shot: pillars, pond, no one); same
  frametime p50 5.58 both (runs f57d2b/chars1, chars0, 2026-12-15)
- Saves Water, Island, Sewer, Vacas show no character over water in their auto-load view (shots, 2026-12-15)
- Save Water (bootcamp) water heights from BOOTCAMP.DAT: Ocean moat y 400 (5 polygons), WorldObject1 Ocean4 y 464 (1
  big polygon: the stream and pillar pond surface in view), InvisibleBrush5 fountain y 497-498 (18 polygons), two
  water123 tanks (WorldObject85/87, 84 polygons each) y 615-631 ~3000 units away; eye y 556.4 (wgeom, 2026-12-17)
- Reflection lost by angle (F5.7e): the mirror plane was the one with the most water triangles; the 464 surface is
  2-3 triangles, so the far fountain (497, 5-7 triangles) won and 169 of 170 water draws had no mirror; a small turn
  flips 497/464/400 (7 plane changes in a 360 turn); the shot pair f001180 (497, no reflection) / f001322 (464,
  reflection) at the same spot (water_mirror state lines, runs f57e/turn1, play test 2026-12-17)
- Weighted by screen pixels (D365): plane 464 for the whole 360 turn (2 changes, 464.1:247184 px vs 497.1:237), the
  start view reflects pillars, house and wall; classify 0.128 -> 0.137 ms/frame, frametime p50 5.58 both (runs
  f57e/turn1, turn2, 2026-12-17)
- Wave highlight by view (current formula, sharpness 180, strength 0.8, Guberland sun, Monte Carlo over the wave slopes,
  eye pitch 15 deg): facing the sun 0.054, 30 deg aside 0.006, 60 deg or more 0.000: it exists only toward the sun
  (calculation, 2026-12-19)
- Wave shade saturates at 1: slopes facing the sun look like flat water, only those turned away darken; Fresnel relief
  needs a grazing view: looking down, no cue of volume is left (device.cpp wave_light, water_planar, 2026-12-19)
- F5.7g look (D444, D445): the water and wave lookups move to where the view ray meets the wave height (5 fixed-point
  steps, slant capped), shade on both sides of a slope, light crests, sky light on slopes facing the eye, broad second
  sun lobe. `[Render] WaterWaveStyle=0` = the F5.7f1 look (code, 2026-12-19)
- Preview, pitch 25, one flat water color, 8 headings: luminance spread away from the sun 3.8-6 old, 8.5-10 new; toward
  the sun 25 old, 33-37 new (tools/water_sheet.py, bench not game, 2026-12-19)
- In game (dock): clearer crests, p50 5.58 ms old and new; with the eye under the surface the new light drew an opaque
  band (runs f55g/dock_new, dock_old); fixed in build 6b273c70, WARP test only, not yet seen in game (2026-12-19)
- Play test of build 6b273c70 (Guberland pier, Island): good toward the sun, "like jelly" in the other directions (broad
  sky glow, height tint, no fine ripples); fps fine, p50 5.58 (5 + 2 key shots, session log, 2026-12-19)
- Light of the waves on a 2-unit grid (`WaterWaveCell`, D449): at the pier it sits with the scenery, per pixel it did not
  (runs `f57g_agua/oceano_*`, 2026-12-19). Sea: 2 units blur into jelly, 1 unit keeps shape (runs `f57g_mar`). Empty fountain = shore fade 24, not the wave look (D448) Sewer and horizon: D453-D456, seen in game (2026-12-20)
