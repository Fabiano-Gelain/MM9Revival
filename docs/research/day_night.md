# Day and night: game clock, light scale, night tint (F5.6b1)

Subsystem: how the game's time of day reaches the image: the cshell clock, the per-map LightScale and
NightLightScale, the light scale path through the engine and the stock night tint; and the engine sun on maps
without a baked sun. Meters: `sun` (engine sun, SceneDesc light vectors and scale, clock raw; `[Debug] ClockHour`,
`ClockMinute` test clock), `render11 census` (per group: vertex diffuse mean, t0 texel mean), static
`re/exports/*.c`, xref scans of d3d.ren/lithtech.exe.

Status: partial (clock, light scale path and the stock night tint measured on Island 2; the object that draws the
tint is not named).

## Clock, light scale and night tint (cshell.dll, lithtech.exe, d3d.ren)
- `0x100a6470` | world properties read at world start: LightScale (+0xac..+0xb4) and NightLightScale (+0xb8..+0xc0),
  each times a constant (0x100c5d94), plus fog, sky, env map, FarZ (decompile, 2026-12-07)
- `0x100a7240` | per hour from the game clock: hour < 5 or > 17 -> NightLightScale; 6..16 -> LightScale; at 5 and 17
  a linear blend by minutes between them; skipped when NightLightScale is 0 (decompile, 2026-12-07)
- `0x10072b50`/`0x10072b20`/`0x10072e60` | light scale manager (lightscalemgr.cpp): a stack of scales (spells/effects
  push their own) applied by ILTClient +0x254 (decompile, 2026-12-07)
- 21 worlds have a NightLightScale other than 255 255 255 (121 133 180 or 134 143 168, bluish): the outdoor and city
  maps; 24 (dungeons, interiors, BOOTCAMP) keep the same light day and night (wprops, 2026-12-07)
- `0x409230` | ILTClient +0x254 SetGlobalLightScale: copies the vector to client manager +0x7b4; `0x409219` (+0x250)
  reads it back (disassembly, 2026-12-07)
- `0x40f232` | SceneDesc +0x50 = client manager +0x7b4 (light scale); +0x38 = +0x7a8, +0x44 = +0x79c (two other
  vectors), +0x1c = 0x49cc10, +0x28 = 0x49cc00 (decompile, 2026-12-07)
- `0x10002460` | d3d.ren scene setup: SceneDesc +0x50..+0x58 -> 0x10094170..78 and their byte forms 0x10094154..56;
  +0x38/+0x44 -> 0x10094188.., 0x1009417c.. (decompile, 2026-12-07)
- `0x10013550` | RenderScene rebuilds three 256-entry color ramps (0x100955b0/6b0/7b0) when the light scale changed
  (decompile, 2026-12-07)
- `0x1001374d` | the three ramps are rebuilt as identity (entry i = i, step 0x10000 literal): the scale factor is
  compiled out, so vertex diffuse through the ramps never changes with the light scale (disassembly, 2026-12-12)
- `0x10002554..0x10002690` | the scale floats 0x10094158..0x1009416c and bytes 0x10094154..56 are only written by
  scene setup; no other d3d.ren code reads them (every 4-byte occurrence of 0x10094150..0x1009417f scanned; only the
  alpha byte 0x10094150 is read) (xref scan, 2026-12-12)
- `0x40f377` | lithtech.exe reads client manager +0x7b4..+0x7bc only in Get/SetGlobalLightScale (0x409219/0x409230,
  0x4092..) and the SceneDesc copy; nothing else in the engine uses it (displacement scan, 2026-12-12)
- `0x100a7240` | cshell's day/night only calls the light scale manager (0x10072b20 -> 0x10072e60 -> ILTClient +0x254)
  (decompile, 2026-12-12)
- Island 2, stock (GOG), test clock 12:00 vs 0:00, same camera (frame 180): scale 1 1 1 vs 0.475 0.522 0.706; ground
  pixels night/noon median 0.471 0.518 0.706 per channel = the scale; sky turns to stars; mean luma 85 -> 31; engine
  sun dir (0, -0.894, -0.447) (the 0x40a83a default) and color 0 0 0 at both hours (runs f56b1_h12/h00, 2026-12-12)
- Consequence: the light scale does reach the pixels in stock, by a path outside the d3d.ren globals above (not the
  ramps, not 0x10094154..6c, not SceneDesc +0x50 through 0x100941a0); on Island 2 the engine sun is off (color 0)
  (runs f56b1_h12/h00 + scans, 2026-12-12)
- Island 2, ours + census, 12:00 vs 0:00: same draws, vertex diffuse equal in every group, lightmap pages and every
  16-bit texture equal (texel means), same Lock/BltFast counts; ours darkens by the same 0.471 0.518 0.706 (runs
  f56b1_d12/d00, f56b1_t12/t00, 2026-12-12)
- `0x100805f6` | at night one extra draw right after the 3D world, before the HUD: an untextured full-screen quad
  (XYZRHW, 4 vertices 0,0..800,600, z off), blend DESTCOLOR/SRCCOLOR (= 2 x src x dst), diffuse ff3c425a =
  scale x 127.5 (60 66 90); 2 x 60/255 = 0.471, 66 -> 0.518, 90 -> 0.706 = the measured darkening; absent at noon
  (scale 1); drawn by d3d.ren 0x100805b0 -> 0x10080794 (an object type's draw, called from 0x1000bda0) (census
  diffuse, run f56b1_t00, 2026-12-12)
- Consequence: stock night = one full-screen 2x multiply by the light scale over the whole 3D image (world, models,
  sky alike); nothing per surface; our layer can do the same or better per pixel from SceneDesc +0x50 (2026-12-12)
- ? Which object draws the quad (cshell screen tint object or the engine) is not named; object_list at night shows
  it (2026-12-12)
- `0x100a662b` | cshell reads world properties by name through `[[0x100dfc4c] + 0] + 0xd0` (the object's vtable),
  not the ILTClient table slot +0xd0 (0x40860d): calling 0x40860d with a name crashed at lithtech+65bb5; the
  vtable in the exe (0x4828c0) is a base with a pure-call stub there (disassembly + run f56b1_s6, 2026-12-12)
- `0x100a7240` | ecx = the world properties object; +0xac..+0xb4 LightScale, +0xb8..+0xc0 NightLightScale, each
  times 1/255 (0x100c5d94 = 0.00392) (disassembly, 2026-12-12)
- Island 2 with our sun (runs f56b1_s6..s0, s9off): engine took it (model_light sun 153 144 129, vis 1.00, dir by
  hour), shadows follow, GPU frame p50 5.56 ms at every hour = sun off; at 0 h the light written was the horizon
  (-1, 0, 0): fixed, sun down keeps the engine's own direction (runs, 2026-12-13)
- Seen during the runs: branches flicker (in the first runs,
  6 h / 9 h); causes not measured yet (2026-12-13)
- Save Island at 6 h (sun 13-14 deg high): the 1-degree step came at clock 6:00:49 (~2.5 s after load); the prop
  shadow layer redrew once per cascade ("light"); frames 272 -> 275 show the whole long tree shadow on the hill and
  the tree light moving at once; with PropShadows=0 no redraw and only noise; redraw cost 0.17-0.85 ms; game clock
  runs ~0.2 game s per scene, so a step comes every ~13 real s (runs f56b1_st_on/inst/noprop, 2026-12-13)
- Consequence: the "flicker" is most likely the step jump of the prop layer (a swap, no blend between old and new
  layer); shots every 3 frames do not exclude a per-frame flicker (2026-12-13)
- Play test 1 (build 6b1e0d6d, 51 s): the save loaded was in STURMFORDCITY (baked sun 255 255 255): rule kept our
  sun off as designed; F3 moved the clock 9 -> 2 h; play test: no flicker, shadows did not change, night OK; triage
  clean; the flicker check on ISLEOFASHES is still open (log, 2026-12-13)
- The sky is a fixed texture without a sun disc: the arc side shows only through the shadow directions (2026-12-13)
- Play test 0 on Island (prev log): one F2 at 2:27 (night, no visible change) switched our sun off; it stayed off
  after the world reload and through F3 3 -> 3 h, so shadows never moved; fixed in 6b1e0fe9: F2 resets at each world
  load, beeps high = on / low = off (log, 2026-12-13)
- Play test 2 (Island, 6b1e0fe9, 131 s, triage clean): sun moved by F3 (5:31 7 deg ... 8:56 54 deg); play test: 5 am
  shadow weak and broken (shot 5:21: 4-deg sun stretches the map into streaks -> D238 min 20 deg), the rest "could be
  more marked like before", "too light compared to the fixed one"; no F2 pressed (log + shots, 2026-12-13)
- A/B Island same camera, ShadowStrength 0.60 both: 9 h ours casts the tree shadow toward the camera, large and dark;
  fixed engine dir (63 deg, -Z) and 13 h ours put it behind the tree from this view; only the first run's Num-
  key press reached the game (later runs: window not in front) (runs f56b1_ab9/ab13_on/off, 2026-12-13)
- Consequence: strength did not change; the visible change is where the shadow falls and that it only darkens the
  lightmap (no sun term in the world light yet: D230, F5.6b2) (2026-12-13)
- Play test 3 (Island, 6b1e1157, 77 s, triage clean, shadow-only view, F3 2 -> 7 h): the sunrise light
  does not shade the terrain correctly; shots 5:33-6:46 show one flat shadow shade per terrain triangle
  with hard triangle edges, gone at 7:50 (39 deg) (log + shots, 2026-12-13)
- Cause: floor shader faded the shadow per face, a *= saturate(ndl * 4) (faces lit under ~14 deg); at the 20-deg
  sun many terrain triangles fall there, each with its own ndl. Shot colors: dark triangle a 0.93, light 0.39, same
  hue as lit white (not the blocked tint) (shot decode, 2026-12-13)
- Fix: fade off by default, [Debug] ShadowNdlFade (4 = old); A/B Island 6:00, shadow-only: old shows the light
  triangle with a hard edge, new a continuous tree shadow, 48.7k px changed, all in that shadow (runs ndl4/ndl0,
  2026-12-13)
- ? The small key shots (ours_fNNNNNN.bmp, 1067x600) have rows of 3201 bytes (no 4-byte padding; header bfSize
  1920654) and read skewed; shot_meter write_bmp pads, so another writer is involved; the _hi shots are correct
  (2026-12-13)
- Play test 4 (Island, 6b1e142f, 91 s, triage clean): triangle shades gone at the first view (better); pier
  stairs look wrong 5:55-8:03: shadow-only view shows treads light blue (tree shadow cancelled where the world layer
  is nearer the light: rule made for baked-sun lightmaps) and risers/back slopes yellow (ndl <= 0, left lit); this
  map's lightmap has no sun shade, so those spots stay lit; deferred to F5.6b2 (D239) (log + shots, 2026-12-13)
- Cost (Island, 6b1e142f, ab_run 12.5 s each, frametime meter; PresentMon needs UAC): p50 5.58 ms in all 4 runs
  (6 h / 12 h, SunClock 1 / 0); p99 9.33 vs 7.93 ms at 6 h, 8.38 vs 7.58 at 12 h (prop layer redraw per step)
  (runs pm_h6/h12_c1/c0, 2026-12-13)

## Per-pixel sun on clock-sun maps (F5.6b2)
- ISLEOFASHES.DAT lightmaps: 653197 texels, every channel p10 = p50 = p90 = 12 of 31 (0.39), p99 22, 0.3% at 31:
  the baked light is a flat ambient floor with no sun shading; 60% of it (D230) + engine sun color (153 144 129 at
  noon, 0.60 max) peaks at ~0.83, no clip on most texels (wlight decode, 2026-12-13)
- Island 2 census (run f56b1_t12): the terrain is one-pass object-flush draws (site d3d.ren+261ac, DXT1 x vertex
  diffuse 0x646464 = 0.39, the same flat level as the lightmaps); Island receivers per run: 8958, 6315 from the
  object flush (census + sun_map line, runs f56b2_*, 2026-12-13)
- First world sun build (6b1e1ff5, Island, clock 6/9/13 h, WorldSun 1 vs 0, same camera): p50 5.58 ms in all runs;
  on/off ratio on the terrain p50 0.92 / 1.13 / 1.16; the tree shadow is ~1.5x lighter than F5.6b1 (ambient 0.6 x 0.39
  vs 0.4 x 0.39); every terrain triangle has its own shade (flat N.L from screen derivatives): a hard diagonal edge
  shows at 13 h in the plain image; night (0 h) unchanged (runs f56b2_h06/h09/h13_on/off, h00_on, h09_view, 2026-12-13)
- Smooth normals (D244), Island 9 h, 900 frames: per frame 2980 receiver draws, 4660 triangles, 10630 vertices;
  3808 positions and 4683 faces for the whole view, grid never restarted; cost by build: grid rebuilt per frame
  2.24 ms CPU (grid 1.88); world-persistent grid + face set 1.20 (0.83); + compact positions and a per-frame screen
  vertex cache (6420 of 10630 hits) 0.99 (0.73); frame p50 5.83 ms vs 5.58 sun off (runs f56b2_m09/m09b/m09c,
  2026-12-13)
- On/off ratio 9 h, flat vs smooth: the per-triangle shades are gone on the terrain; hard edges stay at the cliff
  (crease 60 deg) (runs f56b2_h09_on vs f56b2_m09c, 2026-12-13)
- Play test 5 (Island, 6b1e9f9d, 176 s, 2560x1440, triage clean): on some hills the
  shadow coverage changes a lot when walking closer or moving the camera; 16 key shots, mostly shadow-only view, 5:44-15:43 (play test + log,
  2026-12-13)
- Session 5 smooth-normal meter: 21010 grid positions at the first view (3808 in the 800x600 runs), grid full and
  restarted 32 times (every ~5 s): every restart resets all normals at once (log, 2026-12-13)
- Session 5 shots 025560-026828 (walking to a rock, 15:40): whole triangles switch between facing-away (yellow) and
  dark gray caster shadow (no blue: prop layer, not world blocking); the rocks are object-flush models in the prop
  layer; the facing-away test used the smooth normal, so faces turned away from the sun ran the shadow test and
  shaded themselves (shots + shader, 2026-12-13)
- Play test 6 (Island, 6b1ea264, 108 s, triage clean, p50 5.68 ms MSAA 4x): stable now, but the hills
  do not cast shadows on the rest yet; smooth grid 104k positions, 2 restarts in 108 s (log + play test,
  2026-12-13)
- F5.6b2c play test (Island, 6b1ea820, 111 s, triage clean): hills cast now, but some are wrong: faces
  that should be in shade are lit; offline reference (wgeom geometry ray cast, camera of shot f011691, 12:55)
  agrees with the shadow-only view; cause found in the shader: a flat-normal back face returned visibility 1 before
  the world test and took sun by its smooth normal; Island terrain, smooth groups crease 60: 535 of 954 back-facing
  triangles at 12:55 and 914 of 2054 at 7:50 get N.L > 0 (p90 0.34-0.38) (backlit.py, 2026-12-13); fix D248
- Wizard Eye still centered in the same build: the radar panel's frame and dots are added to the panel before the
  HUD adopts it (no nested AddChild seen); fix walks the panel's child list (+0x38 head, +0x40 count) (log, 2026-12-13)

## Moon (F5.6b2b)
- Night baseline, save Copa (Island), clock 0:00, frame 300, 800x600 region x 150-700: GOG mean RGB 16.1 17.1 17.3,
  ours (6b1eec97, MSAA 4x) 15.6 16.4 16.8: same look, no moon light, no visible shadows (runs f56b2b_base_*, 2026-12-13)
- Lore: MM9 is set on Axeoth (continent Chedian); no canon source found on its sun or moon count/color (web search
  wikipedia, heroes.thelazy.net, celestialheavens, mightandmagic.fandom; 2026-12-13); earlier games (Enroth,
  Antagarich) have Temples of the Sun and of the Moon (Evenmorn), MM9 a Grand Temple of the Sun and of the Moon
  (SCRIPTS.REZ strings, 2026-12-13)
- Stock sky: worlds use skybox objects (`TOD_Sky0`, `SkyBox0`, texture `TEXTURES\Skybox\starfield.dtx` at night),
  `SoftSky` clouds, `PanSkyTexture`; no sun or moon texture/model/sprite in TEXTURES/MODELS/SPRITES REZ (name grep,
  2026-12-13)
- Stock night tint on Copa 0:00 vs 12:00 (GOG, frame 300): every 3D pixel is darkened, only the HUD keeps its
  light; census at 0:00: the tint quad (d3d.ren+805f6, draw 2944 of 3036) comes after every 3D draw, only HUD
  (d3d.ren+1b23e) after it (runs f56b2b_cen00, f56b2b_gog12, 2026-12-13); no undarkened objects exist: the
  earlier note was a mistake (D259)
- At night with the engine sun color 0 props get no character shader (pick: tree crown share draw 0); with the moon
  on, the tree crown is shaded (spec f1000001) but its engine sun share is 0 (diffuse 0x90 both runs): props get
  only the ground factor, not the moon's light (pick 300,460, runs f56b2b_p1/p0, 2026-12-13)
- Moon on (6b1f2573), Copa 0:00, x 150-700: mean 17.9 18.4 19.3 (stock 16.1 17.1 17.3, moon off 15.6 16.4 16.8);
  tree lit 13.2 17.2 12.9 (stock 14.3 17.9 13.7), tree shade 6.5 9.8 7.2 (stock 10.8 15.0 11.4); frametime p50
  5.58 on and off, GPU p50 5.618 vs 5.562 ms (runs f56b2b_m1c, f56b2b_m0, 2026-12-13)

## Sky sprites and weather (F5.6b2g)
- The clouds and the sun's glow are painted into the sky textures (skybox faces such as `ISLANDS_N/E/S/W`,
  `SUNRISE_*`, `CLOUDS1`, `SKYLAYER01..06`, 256x256); no separate cloud layer object is known (play test + TEXTURES.REZ
  list, 2026-12-13)
- Every world's WorldProperties name SoftSky `textures\environmentmaps\clouds\clouds.dtx`, PanSky 0 (sky panning
  off); SkyFog 1 on AFTERWORLD, FROSGARDCITY, GUBERLAND, LINDISFARNE, STURMFORD, THRONHEIM, YORWICK (wprops,
  2026-12-13)
- Weather classes in object.lto: WeatherMan, WeatherBlock, Rain, Snow, Clouds, Lightning (+ RainProperties,
  SnowProperties); cshell reads SnowRate, RainRate, SnowVel, RainVel; `lightningfx.cpp`, `thundershort.wav`
  (strings, 2026-12-13)
- WeatherMan objects on 11 worlds (DRANGHEIM, DRANGHEIMCITY, FROSGARD, FROSGARDCITY, LINDISFARNE,
  LINDISFARNEMONASTERY, THEARENA, THJORGARD, THJORGARDCITY, THRONHEIMCITY x2, TRAININGHALL); all with empty
  Clouds/Rain/Snow/Lightning links, only FogOn/FogOff names, StartOn, Sequence, TurnOffAtNight (wprops, 2026-12-13)
- Snow objects (Rate, Velocity, ViewDist, StartOn 1): FROSGARD 4, FROSGARDCITY 31, DARKPASSAGEWAY 2,
  HALLOFTHEGODS 2; a Rain class name appears in STURMFORD and the WeatherMan worlds, its property block is not read
  by wprops.py (parse error) (wprops + name count, 2026-12-13)
- ? Whether weather can hide the sky at run time (fog switched by WeatherMan, snow/rain near the camera) is not
  measured; a run on a snow map (Frosgard) and on Sturmford answers it (2026-12-13)
- Mockups (Island 2 shots, f56b1_h12/h00): game-style low-res sprites, bilinear-scaled, additive sun veiled by the
  bright low-saturation (cloud) sky pixels, moon blended under the stock tint, dawn/dusk band warming the sky near
  the horizon; (mockup, 2026-12-13)
- Skybox sets per world (texture names in the .DAT): SNOWMTNS (24 worlds), SEASKY (9, incl. ISLEOFASHES,
  BOOTCAMP), ISLANDS (STURMFORD), ARSLEGAARD (2), REDSKY (AFTERWORLD); STARFIELD at night on all with a sky (DAT
  string scan, 2026-12-13)
- Painted sun glare in used skies: SNOWMTNS_W (upper right), ISLANDS_W (on the water); SEASKY faces have none
  (TEXTURES.REZ DTX 32-bit decode, contact sheet, 2026-12-13)
- Unused skies hold the game's own moon art: COASTALNIGHT_* (moon on the horizon with its reflection),
  DARKP_RIGHT (moon at 202,97: white glow ~12 px core, wide violet halo, no surface detail); COASTALDAY/DUSK/DAWN,
  DESERT, SUNRISE, SWAMP, STORMSKY, OVERCASTMTNS, WASTELAND* are unused too (DAT scan + decode, 2026-12-13)
- Series reference: Crusaders of Might and Magic (3DO, 1999) skies: sun = starburst + lens flare, dusk glow
  painted, night = soft glow in the up face, no moon disc; HoMM3 LODs: no moon/sun sprite by name (local files,
  2026-12-13)
- DTX bpp code 3 = 32-bit BGRA, 4 mips, header 164 bytes (sizes 348324 = 164 + 256x256x4 x 4/3) (decode, 2026-12-13)
- Sky pass (ours census, Copa 12:00 and 0:00, Church 12:00, frame 300): first draws of the frame, site
  d3d.ren+16a70, XYZRHW fans, Z test/write off, z 0.9999: g0 day skybox faces opaque (R5G6B5 256x256), then g1 the
  same polygons with STARFIELD (texel mean 2.2) blended SRCALPHA/INVSRCALPHA, vertex alpha 0x00 at noon, 0xff at
  midnight (TOD_Sky DayAlpha 0 / NightAlpha 1); world draws follow at once (runs f56b2g_copa12/00, 2026-12-13)
- Only the screen part where sky shows is drawn (Copa 3 + 3 draws, Church 1 + 1 draw x 160-800, y 0-92); Church is
  indoors and its sky draws are covered by the ceiling: a sprite drawn right after the sky pass is hidden by the
  world (run f56b2g_church12, 2026-12-13)
- No SoftSky cloud layer draw is in the census at either hour (Copa): the clouds are the skybox texture only
  (runs f56b2g_copa12/00, 2026-12-13)

## Fixed sun (F5.6z)
- Skybox orientation (wgeom, SkyBox0 polygons): faces face inward; `_N`/`Front` at +Z, `_E`/`Right` at +X, `_S`/`Back` at
  -Z, `_W`/`Left` at -X, Y up; texture u runs to the viewer's right (W face: P = +Z), v down (Q = -Y): the W face's
  right edge meets the N face's left edge (ISLEOFASHES, FROSGARD, STURMFORD, AFTERWORLD .DAT, 2026-12-13)
- Worlds that get the fixed sun (no StaticSunLight, NightLightScale not white), with their sky: SNOWMTNS FROSGARDCITY,
  GUBERLAND, LINDISFARNE, THJORGARD, THRONHEIM, TRAININGHALL, YORWICK; ISLANDS STURMFORD; REDSKY AFTERWORLD; SEASKY
  DRANGHEIM, FROSGARD, ISLEOFASHES, TASARACADEMY (13; wprops + sky texture names, 2026-12-13)
- Painted sun glare (brightest spot after a 10-px blur over the N/E/S/W panorama): SNOWMTNS_W px 206,66 = heading
  -58.5 deg (from +Z toward +X: north-west), 22.3 deg high; ISLANDS_W px 238,86 = -49.2, 13.8; REDSKY sunset glow on the
  horizon, FRONT px 166,118 = +16.7, 4.1; SEASKY none (DTX decode, scratchpad glare.py, 2026-12-13)
- Island (save Copa, ours 6b1f4e21, frame 300): 3D image identical at 9, 13 and 16 h (only the HUD clock and portrait
  faces differ, 0.04-0.06% px); mean 89 86 80 at every day hour (clock sun was 65/84/87 at 9/13/16); 0 h 28 27 26 (clock
  sun 25 25 24): rock stays lit under the stock tint, tree shadow faint; Vacas 12 h 51 px (animals), Church 12 h 0 px;
  frametime p50 5.58 ms before and after, day and night (runs base_*/new_*, 2026-12-13)
- Play test 2026-12-14 (build 6b1f5e7f): STURMFORD entered from STURMFORDCITY while raining: trees cast, terrain had
  no shade; log: world start engine sun 0.388 -0.866 0.315 color 255 (= STURMFORDCITY's StaticSunLight) -> our sun
  off: the engine keeps the previous world's sun when the new world has none, so "engine sun color 0" alone misses
  it (triage + shot f028672, 2026-12-14); fix: the 13 listed worlds without a StaticSunLight always count as sunless
- Fix check (build 6b1f61c6, play test from a STURMFORD quicksave): "listed without a baked sun -> our sun on
  (fixed)"; play test: fixed, screenshot taken (log + play test, 2026-12-14)
- Play test shots 2026-12-14 (BOOTCAMP, fixed sun straight down): walls show shadow on every other pixel (normal view) and
  yellow/blue speckle (shadow-only view): wall N.L ~0, its sign from screen derivatives flips per pixel, shadow applied
  only where > 0. Not the GS normals: shadow-only Start GPU vs CPU path 43 px > 24 (runs f55d_x_sv_gpu/cpu2). Fix
  D292 (fade over N.L 0..0.05); the Start view at frame 600 has no shadow on walls, so no automatic proof yet
- "Yellow" light on STURMFORD (play test 3, 2026-12-14): its world is one-pass multitexture (stage 0 DXT1 texture,
  stage 1 A1R5G5B5 64x64 lightmap, 2226 draws; census f55d_ad_census); the receiver rule called any soft texture in
  stage 0 or 1 a light pass, so the sun was added over texture x lightmap and lit hills turned flat cream (GOG green
  moss). Fix: light pass = lightmap in stage 0 only (core sun_light_pass); after it the lit hills keep their texture
  (shots f55d_ac_yellow gog/gpu vs f55d_ae_fix, 2026-12-14). Not the GS normals: WorldNormalGpu 0 and 1 gave equal
  shots (f55d_ac_yellow cpu/gpu). It showed from D288 on (before, STURMFORD kept the previous world's sun: ours off)

## Dark shade on THJORGARD (user, save DarknessDraw)
- Terrain vertex light, percentiles 5/50/95: THJORGARD 60/91/170, GUBERLAND 100/173/253, STURMFORD 88/154/198, DRANGHEIM
  109/215/255, YORWICK 50/117/182, THRONHEIM 100/100/100, FROSGARD 80/80/155 (wgeom vertex colors, 2026-12-31)
- Same camera, 13:34: ground mean 38 as shipped, 38 with LampShadows=0 (lamp rule D588 not the cause), 54 with
  SunAmbient=100 (runs darkdraw/base, nolamp, amb100, 2026-12-31)

## Day and night fog (WeatherMan)
- THJORGARD Fog0 (day): gray 127, FarZ 4500, fog 25..4000, sky fog 0..25; Fog1 (night): black, FarZ 6000, fog 25..4500, no
  sky fog (wprops, 2026-12-31)
- `0x10087820` | object.lto: night = "PM and 12-hour clock >= 5" or "AM and < 5": 12:00-12:59 counts as night, 0:00-0:59 as
  day; `0x10056160` gives 12 for both (decompile, 2026-12-31)
- `0x100098e0` | its only caller, run after a world starts (`0x100d1360`) and on one client message (`0x100d1970`, ? which);
  the 12 -> 13 h change did not correct the user's fog (disassembly + session log, 2026-12-31)
- `0x10009b70` | manager step, every server update; ours checks the clock there 4 times a second (`day_fog`) (disassembly +
  run dayfog/live: day fog at 13 h, then night fog at the forced hour 20, 2026-12-31)
- User session: THJORGARD entered at 12:23, clear sky and black distance until 13:32, FarZ 6000 saved; the save loaded at
  13:34 has gray fog in stock and ours (log, autoexec.cfg, run darkdraw/stock, 2026-12-31)
- Day fog objects on DRANGHEIM, THJORGARD, their cities, THEARENA, TRAININGHALL; GUBERLAND, STURMFORD,
  THRONHEIM, YORWICK, AFTERWORLD have none but EnableFog 1 in WorldProperties (wprops, 2026-12-31)
- FROSGARD, LINDISFARNE: Sequence 1, StartOn 0; Fog1 = fog 8000..15000 with FarZ 6000: clear air with a bare cut at 6000
  (wprops, 2026-12-31)
- FarZ 12000 alone under the day fog changes nothing in the image: the fog ends at 4000 (run darkdraw/far12, 2026-12-31)
- The night fog forced by day gives the user's picture: clear sky, black land, holes in the horizon at 6000; with far 20000
  no holes; engine scene 2.0 -> 2.5 ms, our draw path 0.65 -> 0.91 ms (runs dayfog/night_stock, night_far; user: "this was
  the bug", 2026-12-31)
- ? Entering a map at 12:xx in the game itself not repeated with the fix (2026-12-31)
- User: the change from night to day fog in play is too sudden (seen in game, 2026-12-31)
- `0x10083bd0` | object.lto: Fog object sends its values to the client (message 0x82); at once = TransitionTime 0.001 (decompile, 2026-12-31)
- `0x10083720` | cshell: takes them; only FogNearZ and the two sky fog distances move over TransitionTime, color, FogFarZ and FarZ jump; TransitionTime
  is 0 on the maps with a day and a night fog, so the game's own transition is no help (decompile + wprops, 2026-12-31)
- `0x10005ec0` | d3d.ren: copies every console variable into its global in each scene (from 0x1000248a), then `0x10017220` sends the fog to
  the device: ours sets the blended fog between the two (decompile, 2026-12-31)
- `0x100092b0` | d3d.ren: sky fog alpha linear in the depth of the sky polygon; start = -cover x 1e6, end = start + 1e6 gives the whole sky the
  same cover (disassembly + unit test, 2026-12-31)
- `0x100d8ec0` | object.lto (name, class) -> object; Fog +0x474 on, +0x47c FogFarZ, +0x480 FogNearZ, +0x484/+0x488 sky fog, +0x490 color 0..255;
  weather +0x484 FogOn name, +0x488 FogOff name (decompile, 2026-12-31)
- Clocks: raw seconds +0x30, minutes +0x34, hour +0x38, same layout in cshell and object.lto (decompile 0x10055d80, 2026-12-31)
- First pictures at 17:10, 17:30, 17:50, 5:10, 5:30, 5:50 (DarknessDraw): sky and land blend without a cut; at 17:50 the orange far hills
  glowed under a black sky (runs tw, 2026-12-31)
- Second try, haze peak at 2/3 day and sky cover w * (2 - w): no glow at 17:50, but the clouds are gone at 17:10 and 5:50 and 17:30 is dull
  (runs tw2, 2026-12-31). Kept: the first look, its warm haze faded out only in the dark half (user, 2026-12-31)
