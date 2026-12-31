# Devlog

Format: `- **F<p>.<n> — title** (date). Finding with numbers.` Max 2 lines per milestone.
- **F0.2 — Crash + input research** (2026-12-03). DINPUT crash = dinput.dll HID axis pool sized by NumberInputValueCaps but filled per usage; G533 col04 has 11 caps/139 usages; DI8 has the same bug but skips it.
  HidP_GetCaps guard rejecting overrunning collections: diprobe enum7 3/3 clean vs 3/3 heap corruption; window/DPI/DirectInput setup mapped in input_window.md.
- **F0.3 — Rendering research** (2026-12-04). d3d.ren fills 33 RenderStruct slots (+0x6c..+0xfc, version 3421) on DDraw7/D3D7; 2D = surfaces cut in 64x64 tiles drawn as quads.
  GOG wrapper: D3D9 2560x1440, game RT 800x600, median 222 draws/frame (8183 frames); menu opening creates ~1400 textures in one frame; peak 815 MB virtual.
- **F1.1 — Foundation** (2026-12-04). dinput.dll proxy loads before input Init (entered 250 ms after attach, DirectInputCreateA 344 ms); 2 hooks installed, 6 meters; 54 automatic checks.
  In-process minidump froze the game in the dongle crash; out-of-process helper writes it in 188 ms and the game closes as stock (6.9 s); startup largest free block 788 MB.
- **F2.1 — Dongle startup crash fixed** (2026-12-04). HID guard (core/hid_guard, HidP_GetCaps hook on the first DirectInput call) rejects 2 overrunning collections; diprobe enum7 through our dll 3/3 clean, HidGuard=0 crashes.
  Game with the G533 plugged: 0 faults, new game loaded (331 MB private), clean exit; confirmed in game; 67 automatic checks.
- **F2.2a — Load and menu stall research + stall meter** (2026-12-04). Menu opening 118-135 ms (4/4), ~80 ms = first tiling of fresh art (800x600 + 5 strips), 0 re-tiles: suspected re-tile ruled out; no delay seen.
  Save load ~4 s: world 1.1 s + 2.4 s frame with 2.0 s uncounted; ReadFile 25 MB in 27 ms; F2.2b dropped (D27); 72 automatic checks.
- **F2.3 — Session crashes** (2026-12-04). 11.3 min with the G533 plugged, full dumps, test profile: 117830 frames, 3 world loads, 0 faults, clean exit; peak 855 MB virtual, no growth.
  Mark key meter (core/mark, Ctrl+Shift+F10, triage lines marks up with stalls); closed on 11 min (D30); play test: mouse look too sensitive, spins to the sky (open); 74 automatic checks.
- **F0.4 — HUD, menus and camera research** (2026-12-04). HUD/menus = cshell control tree at hard-coded 800x600 coords, hit box = drawn rect; mouse reaches cshell already mapped to 800x600 by the GOG wrapper (fit, x2.4, +320).
  Camera fovX 90 / fovY = 90*h/w (67.5, 1.122x vertical stretch, Vert- on wide screens); ui2d meter (3 sessions, 7361 items, cursor is software-drawn); fan fix patches 0x40f2fd.
- **F0.5 — Loop, audio, formats research** (2026-12-04). Uncapped single-thread loop, game clock timeGetTime; server step clamped to [0.01, 0.2] s, so above 100 fps game time runs fast: `pace` meter measured x1.772 at 179 Hz (4-min session, clean).
  tools/rez.py reads all 14 REZ; every menu background is 800x600 PCX (no wider art; parchment/wood edges extendable); DTX = DXT1/DXT5/32-bit, max 512; Bink locks the renderer BACKBUFFER; 84 automatic checks.
- **F0.6 — Research summary + roadmap revision** (2026-12-04). Approved: renderer B (D3D11 layer under d3d.ren, D32); 60 fps cap now, above 60 by measured step fix vs interpolation, VRR target (D33);
  no mouse meter (D34); FOV/side art decided in F4 (D35); roadmap F2.4, F3.1-F3.6, F4.1-F4.3 (D36). F0 closed; docs only, 84 automatic checks ok.
- **F2.4 — 60 fps frame cap** (2026-12-04). Hook on engine limiter 0x40e105: precise deadline limiter (QPC + high-res timer) = 60.00 fps p99 16.68 ms sd 0.00, game time x1.000; stock MaxFPS 57.3 fps sd 0.61; uncapped x1.80 at 180 Hz.
  `frametime` meter + test-profile mode key (D38); `[Timing] Limiter/MaxFps` (auto = refresh-locked); default precise 60 (D39); 86 automatic checks; key beep inaudible in game (open).
- **F3.1 — Renderer research** (2026-12-05). `ddraw_api` meter (com_meter vtable thunks + d3d7_meter): 45 methods in 5 interfaces, 25.7 M calls in 174 s, ~1700 draws/frame in the world (4-vertex fans), VB + TnL device, 1555/565/4444/DXT1/DXT5 managed textures, D24S8, no stencil states set.
  GOG wrapper: own window proc rescales mouse lParam ((x-off)/scale), patches lithtech.exe Get/SetCursorPos and SetWindowLongA; static tool d3d7_calls.py; 90 automatic checks, session clean.
- **F3.2a — Base layer objects** (2026-12-05). ddraw11 (DDraw7/D3D7 on D3D11, GOG answers copied via tools/ddcaps), `[Render] Backend`, shot meter;
  WARP test 43/43 pixel checks; game in ours: movie + main menu, 59.75 fps p99 16.68 ms, 0 unsupported calls; d3d.ren reloads before the world.
- **F3.2b — Window and mouse** (2026-12-05). GOG mouse/window replica (fit 2.4, offset 319, clip, SetCursorPos); 4 sessions: menus/world/inventory/Alt+Tab/exclusive/Win+D ok. Fixes: swap chain per window on re-init (was 270 E_ACCESSDENIED),
  RT CPU mirror (inventory 58 s -> instant, 25k readbacks -> 1), topmost -> top, minimize on deactivate; `hang` meter, winstate tool; 141 automatic checks.
- **F3.2c — Presentation** (2026-12-05). Flip-discard vsync + latency 1, VSync=off option (tearing), overlay (Ctrl+Shift+F7); PresentMon: Independent Flip 2452/2456, 0 dropped, world p99 19.8 ms;
  Video tab fixed (v1 DirectDraw objects kept: 18 creates 184 ms, was ~400 ms per listing); ddcaps --enumtime, presentmon tools.

- **F3.3a — Scene A/B harness** (2026-12-05). auto_load (save loaded from the main menu, shots at world frames, quit), located shots, render11 state meter (21 states, 0 not emulated), abdiff + ab_run;
  GOG vs ours 3D 10-15% differ = wrapper half-pixel shift (with it copied: 0.3-1.4%); wrapper sampling ruled out; SkipIntro: menu at 1.8 s (was >7 s); 161 checks.
- **F3.3b — Scene parity** (2026-12-05). Animation mask (2nd GOG run), Fortress scene, pick meter, shot clock; GOG vs ours outside animation Start 0.18/0.40%, Island 2 0.17%, Fortress 0.04% (limit 1.5);
  window seams = A/B offset tie rule (0.5 - 1/256, 253 px -> 0); WARP checks of every state ingredient vs D3D7 formulas; play test clean -> ours is the default backend (D63); 187 checks.
- **F3.6b — Above 60 fps, session** (2026-12-05). Play test: 180 Hz much smoother, same animation/combat timing; 179.5 fps p99 6.33 ms, x1.000, anim x1.0000; PresentMon 0 dropped; default = display rate (D78).
  Hotkeys moved to the keypad (Ctrl+Shift+F9 = game quick load, D77) + binding-collision test; quick-load mss32 crash once, 0 in 16 auto quick loads (pace_run -Keys); 312 checks.
- **F3.6a — Above 60 fps, engine side** (2026-12-05). Step readers all dt-based; `[Timing] MinStep=0.001` + `MaxFps=auto` (180) = 178 steps/s, game x1.001; animations got truncated ms
  (x0.964 at 60, x0.923 at 180) -> `AnimCarry` x1.0000; `Clock=qpc` steps 6 ms bucket 92% (stock 5/6 split), p99 6.53 -> 5.62 ms; `pace_run.ps1`, `anim` meter, timing key.
- **F3.5 — MSAA** (2026-12-05). `[Render] MSAA` 0/2/4/8, default 4x, key Ctrl+Shift+F3 (D73); 2D snapped to whole pixels (52954 draws, 0 not rectangles, HUD unchanged, D74); alpha test per sample for foliage (D75); 60 fps at 8x on 1440p;
  fixes: Alt+Tab crash (stale d3d.ren range in the F3.4c scan), 2D filter clamped to the quad's u/v (text lines), multi-line overlay; terrain dividers are the game's (GOG A/B); 197 ddraw11 checks.
- **F3.4c — Soft light with point textures** (2026-12-05). Lightmap pages = textures made by d3d.ren+60252 (64x64, 100/1583, 64 KB stack scan), translucent effects (blend, Z write off) too (D72): `LightFilter`, key Ctrl+Shift+F5, pick key F4;
  auto_load now loads like the menu (LoadSavedGame 0x100a8970): Luz opens at the house, same camera; load meter; 257 checks.
- **F3.4b — Texture filters** (2026-12-05). `TextureFilter`/`UiFilter` point|filtered, independent (D69; 16x aniso, bilinear 2D + blits), key Ctrl+Shift+F6; alpha-weighted 2D filter removes key-color text fringe (2868 -> 0 px); 231 checks;
  lightmap = 1st opaque pass (1555 64x64), multiply pass = color texture: blend-based light rule reverted, moved to F3.4c (D70, D71).
- **F3.4a — Internal high resolution** (2026-12-05). `[Render] Scale=auto` (D66): 3D at 1920x1440 on 1440p, 2D on the logical grid via the game's Optimized2D span (tiles at integer - 0.01), CPU pixels kept by changed-pixel upload; 101 WARP checks (scale 2.0/2.4);
  Scale=1 parity oursoff vs GOG 0.06-0.81% outside animation; readback meter: 5-6 per auto-load run.
- **F4.1 — Widescreen projection** (2026-12-05). cshell width store patched (1067x600 at 16:9, 1400x600 at 21:9), autoexec keeps 800; Hor+ FOV 99.8/114.6 x 67.5 deg, stretch 1.000 (D79); the game centers menus/HUD
  itself (0x1009b850; our 2D shift ruled out: black menu); loading screen + boat centered; inventory: 26/32 draw kinds moved right (ui_shift.py), rest -> F4.1b.
- **F4.1b — Widescreen menus** (2026-12-05). UI kept on its stock 800x600 canvas (screen rect 0x1008c6c0 reads 800x600, mode check 0x10037690 exempt), blits +dx, screen reads +dx, mouse -dx;
  12 key screens 0 bad draws (16:9, 21:9, menu_sweep), shops/dialogs/options OK in session; GetRect offset ruled out (compounds 3x). Default filtering = filtered (D82).
- **F4.1c — Sharper 2D filters** (2026-12-05). `UiFilter=point|bilinear|sharp|bicubic|lanczos` (D83), one alpha-weighted, u/v-clamped HLSL filter for 2D draws and blits; WARP edge at 2.4x: largest step bilinear 11, bicubic/lanczos 13, sharp 1 gray px; 383 checks.
  Shot sheets (HUD, journal, menu, 2560x1440): gradient bilinear lowest, bicubic +12-17%, lanczos +16-26% with halo; bicubic is the default (D86); 3D stays anisotropic (D87).
- **F4.2 — HUD edge groups** (2026-12-06). HUD controls (AddChild 0x10084ac0) get vtable copies: draw +0x08 moved to the edge, mouse +0x20..+0x30 sees the stock point; cshell GetCursorPos mapped (cursor flash fixed).
  16:9 15/15 and 21:9 19/19 side controls at the edge (hud_edges_check), heal clicks on edge portraits 16:9 + 21:9; parked cursor = stock (33,124) at its edge (spell wand under the 1st character); NPC by code only; 385 checks.
- **F4.3 — Menu side art** (2026-12-06). Parchment (NOTEPAGEBG from the installed ART.REZ) + brown rule 50% + light shadow beside every full-screen menu (D91-D94); drawn at the 800x600 background blit, loading art kept until the 3D scene (load presented outside the swap: 597/567).
  Fixed new-game crash in hud_edges (freed HUD read, 2 dumps); NPC portrait at the right edge confirmed; 407 automatic checks; creation-screen faces/caret -> F4.3b (also in 4:3).
- **F4.3b — Character creation** (2026-12-06). Faces dead in stock too: hotspots 0x3fd-0x400 copied a 0x0 rect at init; sized 60x80 ([Fixes] CreationFaces, D96). Wide caret = engine FillRect
  not moved with the UI: screen fills now move (199/187 per run). create_run/create_check 22/22 on gog, 4:3, 16:9, 21:9; play test 16:9 all working; 407 checks.
- **F5.0 — Effects research** (2026-12-06). Model light = grid + sun + up to 5 lights summed and clipped at 255 (old man: grid 251-255, 5 lights): the spotlight look; stock shadows off per model (+0xd4 = 0); census: 688 draws/37 groups, all XYZRHW, passes by d3d.ren site.
- **F5.2 — World positions in our layer** (2026-12-06). XYZRHW made with the SetTransform VIEW/PROJ (rhw = 1/view z); core/reproject.h round trip < 1e-3 px (750 points); old man rebuilt 2.6 units from model_light; grid view (Num*, D105); 413 checks.
- **F5.2b — Invisible loot bags** (2026-12-06). Bag fade-in stalled at alpha ~15%: engine color = bytes (chop), step 5.6 ms adds < 1/255; ColorCarry (D106) keeps the fraction: alpha 255 in 3.7 s at 180 fps, bag visible; not renderer/widescreen.
  Tools: model_light meter, render11 census, AutoLoadConsole, hook remove on d3d.ren unload; Jupiter render_a source as reference; ocean = opaque object draws, not PolyGrid (? pick pending).
- **F5.3 — Character shadows dropped, sun study** (2026-12-07). Camera-copied casters failed in game (D117, code removed). Study: 15/45 maps carry a StaticSunLight, 21 have day/night; engine RenderObjects + render-context world = camera-independent (D120-D125).
- **F5.3a — Sun measurements** (2026-12-07). Engine sun (0,-1,0) 255 255 206 = BOOTCAMP StaticSunLight; clock read; world walked at load (16450 polys, 30359 tris, 53 ms, census inside); old man nodes 45 anims 62; props + sun camera split to F5.3a2 (D129).
- **F4.4 — Cutscene widescreen** (2026-12-07). cshell CRT initializers keep full {0,0,800,600} and letterbox {0,100,800,400} camera rects; widened to W at load, Hor+ on full-width bands (D134): 5682/5682 scenes Hor+, 3277 letterbox; play test OK.
- **F2.5 — Window not in front at launch** (2026-12-07). Desktop shortcut = GOG Galaxy starting the game in the background (foreground = explorer); forced foreground minimized the game, removed (D139); direct lithtech.exe shortcut accepted; installer shortcut in F6.
- **F3.7 — NVIDIA overlay shadow** (2026-12-07). Our counter left the viewport on its box before Present; ShadowPlay's Present hook drew with it; full viewport restored: no shadow in play. PresentMon: Hardware Composed Independent Flip 9932/9980. RTSS freeze seen once (input_window.md).
- **F3.4d — Filter drops during save** (2026-12-07). Save button draws outside the engine 2D span: d3d.ren falls back to keyed/stretched DDraw Blts, drawn by CPU (point): 0 GPU draws, 447304 CPU px, OK button 221 colors vs 5769.
  Keyed/stretched Blts now GPU + 2D filter (D142): save frame 232 filtered rects, 0 CPU px, 4816 colors; confirmed in game; save meter; 300 ddraw11 checks.
- **F4.5 — Menu hover box, dialog cursor (F4.6), cursor edge (F4.7)** (2026-12-07). Hover box = game art (edge ~5 levels in gog 5.4 / ours 5.3; D145); ShotKey probe (census + cursor pick). Dialog/spell cursor at the screen center: SetCursorPos(1280,720) kept (`[Fixes] CenterCursor`, D146).
  Cursor clip rect +0x08 (0,0,800x600) widened by 133 while drawn: full cursor in wide (D148). Side rule solid, half width, light brown (D147, D149); freed HUD told by VirtualQuery, triage clean (D150). 476 checks.
- **F5.3a — Client object list (part a2)** (2026-12-07). Engine object manager lists: Start = 183 models (whole map), counts = walk, 54 props never drawn; char = nodes >= 20 and anims >= 8 (17 files, 0 props); sun_objects to F5.3a3 (D151).
- **F5.3a — Sun camera (part a3)** (2026-12-07). Own camera + engine RenderObjects into a 1024 offscreen map: 10 chars, 29-37 draws, 0.17 ms, seen from above. Mode 2 emptied d3d.ren's 100 ms visibility list (world gone in ~90% of frames): timer reset, frame diff 0.006%.
- **F5.3b — Two-layer sun map (part b1)** (2026-12-07). Teste Sol (sun 30 deg): world layer 20851 tris + character Z, same camera; 9 of 9 drawn chars at 0.0 px, z_err 0; rect != device viewport (D156-D160).
- **F5.3b — Character shadows (part b2, first try)** (2026-12-08). Shadow on the lightmap pass; models dropped by their own far cut (cat 2000, peasants 5000): full detail patch (D167, p50 +0.4 ms); stable light 12000 snapped (D166): darker pixels steady within 2% (was 8%).
- **F5.3b — Character shadows (part b2, closed as replaced)** (2026-12-08). Play test: faint, blocky, unstable, freezes; one 3400-unit map = 10x14 texels per character (D169); shadow code out of the main shader: fresh-build stalls 105-849 ms -> none >= 100 ms (D170); Shadows 0 by default (D171).
- **F5.3b — Per-character shadow maps (part b4)** (2026-12-08). 16 tiles of 256, one per character (D169): 450-1450 texels per character (was ~43), 0 at the border; no stall on a 360 turn; p50 +0.75 ms; play test OK, on by default (D172); BOOTCAMP cows: floor without lightmap (F5.3b5).
- **F5.3b — Floors without a lightmap (part b5, automatic part)** (2026-12-08). Hook on d3d.ren object flush 0x10026500 makes its opaque Z draws receivers (D176): Vacas 63162 of 64977 receiver draws; cow shadow on the pasture (A/B: darker px only under the cows); p50 5.58 ms both; play test due.
- **F5.3b — Floors without a lightmap (part b5, session)** (2026-12-08). Vacas 195 s, triage clean, 0 marks: pasture shadows OK; indoor characters keep sun shadow (D177); night 0.20 barely visible -> ShadowNight 60 = day (D178).
- **F5.3b — Flags-0 census, trembling, session (part b3)** (2026-12-08). Game never draws flags 0000 world polygons alone (Teste Sol 1637 / Start 638 lightmap points, 0 alone; hulls + translucent): kept out (D179); map steady for standing characters (max 0.23 texel, 0 jumps).
  Play test clean (counter, cat, full detail, no trembling seen); p50 6.28 p99 11.08 ms; tools: SunFlagCensus, SunJitter, core/poly_match.
- **F5.3c — World shadows on characters (part c1: measure)** (2026-12-08). Engine sun visibility = rays from 2 points + bisection, one value per model (16% of calls between 0 and 1); vertex specular RGB free: marker via emit wrappers reached 91497 draws, image unchanged.
  Uncut world layer: 7 of 12 Teste Sol characters fully hidden, agrees with the engine where it sees them; tools: char_light meter, map_check hidden per tile.
- **F5.3c — World shadows on characters (part c2)** (2026-12-08). Engine vertex light run at vis 0 and 1, sun share in the specular RGB, pixel shade by the uncut layer; blocked pixels = engine shade exactly; 0.04 ms/frame.
  Edge finder on the counter + Num. switch; play test: partial darkening "natural", triage clean; hid test fixed for twin devices.
- **F5.4 — Character lighting** (2026-12-08). Engine model vertex light replicated bit-exact (0 diffs on every run); soft knee 192 + Jupiter falloff 19 on all models, F8 compares; spotlight look = ambient 281 + front light over 255 plus skins painted lit; tuning stopped (D199).
  Doorway walls missing (save BugDoor) reproduced on the GOG renderer with our model hooks off: stock engine bug, F5.8 (D200).
- **F5.5 — Shadows for everything** (2026-12-09). Chars/props cast and receive; freezes were the GOG EmulateHeap lock (off in-process, D212, 0 stalls); menu 14 s -> 2.5 s (shader cache); tavern flicker = share on engine vis 0 (D214, steady = GOG).
  FPS: cost was our draw path, not GPU/shaders (cpu/gpu_cost meters); bind cache 8.4 -> 7.3 ms at the heavy Vacas spot (GOG 5.6); lamp post through trunk is stock. Rest: F5.5b.
- **F5.5b — Draw-path performance** (2026-12-10). Vacas p50 8.53 -> 5.58 ms (GOG 5.58) by fast_clock, shadow-constant/IA caches, track skip, regions cache; NPC crash = EmulateHeap off for cshell, now by caller (D219, 480 game calls shimmed, clean).
  Far animals lost shadows at char radius 1500: 3000 (+0.3 ms, 15/16 tiles, D221); shadow LOD bands = F5.6e. Play test: smooth, >100 FPS.
- **F5.5c — Church altar wedge** (2026-12-11). Screen clipper 0x100381c0 never writes new vertices' specular RGB (stale shares from other models); wrapper interpolates the input share (D222); Church altar 327 -> 0 dark px at the same camera, Vacas/Mesa no regression, play test OK.
- **F5.6a — World lightmaps decoded** (2026-12-12). One BASE light animation per world, RLE X1R5G5B5 per polygon, texel to world mapping from the engine; 8438 of 8438 BOOTCAMP lightmaps equal the GPU pages (engine converter darkens 1 step); floor = AmbientLight >> 3 in 32 of 34 maps.
- **F5.6f — Bake model and proposal** (2026-12-12). wgeom = engine (5 worlds, 28 dumps); bake = ambient + color x bright x (1 - d/R), no N.L, BSP shadows: indoor lit median 0, 89% within 1; sun clips 91% -> no subtraction, hybrid re-bake proposed (D226).
- **F5.9 — Repeating sound in save Sewer** (2026-12-12). New `sound` meter (engine instances 0x46523f/0x46493b/0x4629cd, Miles IAT, orphans, per-start position after a burst): FLAP.WAV from 8 idle flyingicky, ~16 starts/s, same in stock timing + GOG renderer; no fix, occlusion later (D232).
- **F5.6b — Sun by clock (part b1)** (2026-12-13). Engine sun by game clock on maps without a baked sun (Island), shadows follow; min 20 deg (D238), 0.25-deg steps (D237);
  per-face shadow fade at grazing sun made one shade per terrain triangle: off (ShadowNdlFade, A/B 48.7k px); p50 5.58 ms = sun off; pier stairs world blocking -> F5.6b2 (D239).
- **F5.6b — Per-pixel sun on world surfaces (part b2)** (2026-12-13). Clock-sun maps: baked x day ambient 0.6 + sun x N.L x visibility (D230, D241, D242); smooth normals by a world grid (D244): facets gone, CPU 0.9 ms, frame p50 5.83 vs 5.58 ms;
  session 5 dark triangles = smooth normal in the shadow test + grid restarts (fixed: flat normal for tests, 131k grid); Island hills are flags-0000 polygons, out of the world layer -> F5.6b2c (D245).
- **F5.6b — Terrain as sun blocker (part b2c)** (2026-12-13). Terrain = world models with info flag 0x8 (BSP +0x48; 21 of 45 worlds): Island layer 6718 -> 16477 triangles, load 4 -> 75 ms, p50 unchanged (D247); back faces lit by smooth normals (535 of 954 at noon) now shade (D248);
  F4.2b Wizard Eye radar at the right edge (panel children walked at adoption). Play tests: radar ok, hills stable and correct; some spots change with the camera -> F5.6b2d.
- **F5.6b — Hill light with the camera (part b2d)** (2026-12-13). Cause measured: D244 smooth normals built from screen vertices; standing and turning, grid 2377 -> 128913 positions in 30 s, restarts every 30-60 s; not the sun steps (sun held with K);
  fix -> F5.6b2e (D249). Added: K holds the sun, each sun step logged; Num- applies at once with nobody in range.
- **F5.6b — World sun normals from the world geometry (part b2e)** (2026-12-13). Normals built at world load from the receiver polygons (Island 12955, 8.7 ms), each screen vertex blends its world polygon's corners (D249); check: 0 of 3.65 M repeats differ > 2 deg turning (was faces changing);
  99.4% triangles found; CPU 0.73 vs 0.82 ms, p50 5.58 on and off. Play test clean; tree-crown speckle flicker at a still camera -> F5.6b2f.

- **F5.6b — Trunk and crown flicker at a still camera (part b2f)** (2026-12-13). The tree's translucent batch (6-72 verts, split per frame) lost the character shader when it held only clipped pieces: the engine copies them by 0x10038130, never named;
  wrapper (D250): Copa 30 still frames, 07:20 and 08:05: 0 px changed (off: 9-11 of 29 pairs, up to 1489 px), p50 5.58 ms both. New tool still_diff.py. Play test pending.
- **F5.6b — Moon at night (part b2b)** (2026-12-13). Moon = sun arc +12 h after full dusk, 70%/70% under the stock tint; props got the 60% ground factor (tree shade 9.4 -> 3.2), now 30%; Copa 0:00 mean 17.9 vs stock 16.1, p50 5.58 both; play test OK.
- **F5.6b — Sun and moon in the sky: research + mockups (part b2g1)** (2026-12-13). Sky pass = skybox (opaque) + STARFIELD by vertex alpha (0 noon, 255 midnight), site 16a70, then world; drawn indoors too (ceiling covers it); clouds painted in the skybox.
  Unused game moon art (DARKP_RIGHT, COASTALNIGHT); weather on 11+4 worlds; mockups approved (moon H, dusk band, sizes) D260-D270; F5.6h cancelled (D259).
- **F5.6z — Freeze the outdoor light** (2026-12-13). Fixed sun on the 13 day/night maps without a baked sun: sky glare heading (SNOWMTNS/ISLANDS north-west, REDSKY north-north-east), else west 45 deg; height 30-65; night x0.75 (D276-D279).
  Island 3D identical at 9/13/16 h, Vacas/Church unchanged, p50 5.58 ms same; 662 tests; play test clean (OK).
- **F5.6e — Shadow LOD** (2026-12-14). Far characters in a combined layer (built over frames, engine LOD, seen + sunlit, D280-D287); hills cascade 16384; far self-shadow; tiles for seen characters only (D288); STURMFORD sun fix.
  Vacas +0.20 ms (p50 5.78 vs 5.58), far work ~0.02 ms/frame; Start GPU-frame 9.5 -> 7.9 ms but CPU bound (game scene +1.9 ms with shadows: F5.5d); 662 tests; play test: good overall.
- **F5.5d — Shadow CPU cost** (2026-12-14). In progress: hidden_work meter, 93% of world-normal draws hidden -> world normals on the GPU (D289); light_pair + light memo (D290).
  Traveling p50 10.4 -> 7.23 ms (Shadows=0 6.68); Start 7.8 -> 6.62 (5.58); Vacas unchanged; core tests ok; play test pending.
- **F5.5d — Shadow CPU cost** (2026-12-14). Done: D289-D290 perf; D291 hand-over by distance, D292 edge-on fade; STURMFORD yellow = one-pass multitexture taken as light pass (fixed, shot = GOG texture).
  Pops measured on cascade-1 redraws (change ratio 1.3-2.7, margin 600 and 2000 alike); D293 BOOTCAMP sun kept vertical; 662 tests ok; next F5.5e cross-fade.
- **F5.5e — Smooth far shadow transitions** (2026-12-14). Done: cascade 1/2 redraw cross-fades 2 s from an old copy (D295; still re-centre step 628 px -> <= 204 = wind); play test looks good.
  D297 pass keeps engine sun vis (89/593 calls); D296 ground band reverted (crowns in pieces, D299); D298 tile/far instant; Vacas p50 5.58; 662 tests ok.
- **F5.5f — Shadows in the baked shade tone** (2026-12-14). Done (D300): baked-sun maps shade casters to the lightmap floor (min page texel, 57/255 city), no world cut.
  Sturmford tree shadow luma 28.5 -> 22.0 vs church baked 17.5, seam gone; floor rule core test; play test looks right; Vacas not yet seen with it.
- **F5.7a — Water research** (2026-12-14). Done (D301-D305): no water uses PolyGrid; translucent waters via +59ed9, opaque (fountain, water125) in the lightmap pass; water = `sprites\water\` texture.
  RAM path polygon+0x28 -> surface (+0x38 flags, +0x3e tex) -> BSP +0xbc names; `water:` census = file (3 worlds, diff 0); draw link water groups 100%, others <= 3% (4 saves); 662 tests ok.
- **F5.7b — Water SSR (F5.7b1)** (2026-12-14). Done, rejected for planar (D306-D310): classifier (> 50% centers on water polygons), image+Z copy per frame, SSR + sky, Fresnel, key L.
  684 tests (core march 4:3/16:9/21:9, WARP wall/sky/strength, MSAA 0/4); Island 9.1 water draws, CPU 0.017 ms, p50 5.58 at cap; play test: dies looking down, dark edges.
- **F5.7b — See-through by water depth (F5.7b2a)** (2026-12-15). Done (D311-D327): alpha = min(game, 1 - clear x (1 - crossed/depth)^2) from the Z copy; per map/texture ini keys; moat 85%/450, Island 55%.
  694 tests (WARP shallow/deep/no bottom/depth view, MSAA 0/4); CPU 0.03 ms/frame, p50 5.58 unchanged; 3 test rounds; sewer ~same (floor texture); next: planar F5.7d (Morrowind-like, D328).
- **F5.7d — Planar reflection proof (F5.7d1)** (2026-12-15). Done (D330-D334): OpenMW studied; engine RenderCamera from a mirrored camera (quat -x,y,-z,w) draws the full scene below the moat.
  Mirror target 50% + clip under the plane (WARP tests), 716 checks; Water: 508 draws, 1.32 ms/pass, p50 5.595; flipped image matches the pillars; Island not run (one save).
- **F5.7d — Planar reflection build (F5.7d2)** (2026-12-15). Done (D335-D343): water mixes the mirror image by Fresnel; begin_mirror dropped the shadow binds (frame 34.7 vs 106.7) -> fixed; plane = most triangles under the eye.
  Island full res p50 7.58 (+0.46 vs 50%), Sewer eye-under 141 -> 0, 27.8/27.9 planar; characters switch -> F5.7d2b; play test: good.
- **F5.7d — Characters switchable in the reflection (F5.7d2b)** (2026-12-15). Done in code (D344): d3d.ren per-model draw (0x10074010, ignores +0x88) hooked only with WaterMirrorChars=0, skips character models in the mirror pass; 732 checks.
  Water: 16.0 skipped/pass, draws 487.5 both (no character in that view), p50 5.58 both; visual proof pending a save with a character over water. Crash in a Sturmford play test (child NPC talk) -> F2.6.
- **F5.7d — Light line around rails over water (F5.7d2c)** (2026-12-15). Done: the see-through re-projected the rebuilt point and read the Z copy up to ~1.6 px up-left at scale 3.2 (the rail -> path 0 -> clear over the sky); now it reads its own pixel; Z copy = farthest MSAA sample.
  The water WARP test had run single-sampled and only at scale 1 (fixed: set_msaa, scales 2.4/3.2). Traveling run f57wl_fix: edge pixels 129 -> 0; mirror and MSAA were not the cause. Dragheim note -> F5.6g.
- **F5.6g — Dragheim light** (2026-12-16). Done (D345-D350): 6701 vertex-lit walls now stop the sun, a prop shadow stops at the first wall; fog per pixel (100% equal to stock at 1.27 M vertices); moving shades = stock CPU clip changes the fan's triangles.
  Fixed triangles: wall 3211 model rms 1.19 of 7.9, unit test 29.9 -> 0.09; play test: walls ok; floor refused by the color check (view corner inside the polygon) -> fixed in 6b233051, unseen. 802 checks. Cost -> F5.6h.
- **F5.6h — Dragheim cost** (2026-12-16). Done (D351-D353): 2596 of 2847 draws per frame changed no state; batched into 282 context draws, flushed by any other context use; meter ddraw_api off in normal play, a per-draw lock removed.
  Save Dragheim 4:3, nothing else running: p50 7.73 -> 6.58 ms (GOG 5.58), wide 7.78 -> 6.68; images = run noise; 810 checks. Old numbers (11.8 / 8.2) had another game running. Play test pending.
- **F2.6 — NPC talk crash** (2026-12-16). Done (D354): stock bug found in the crash dump, no repro run needed: table text without a final zero, the parser adds a row and zeroes a byte of the next heap header (a0000a90 -> a0000090).
  Only 5 NPC tables have the size that does it (NPC 49 Itlor Oord crashed). Test runs the game's own loaders: stock damages 1 header, fixed 0; 821 checks. Play test pending (talk to Itlor Oord, Sturmford).
- **F3.5b — White line around the game area** (2026-12-17). Cause: half-pixel offset x scale 2.4 left row/column 0 in clear color (1169 of 1397 shots; gray in the Chasm shot), not MSAA;
  3D offset 0 + 0.1 px stretch (D355), mirror pass too; border_check 4 BAD sides -> 0 on Chasm Dead; play test pending.
- **F5.7b — Opaque waters see-through (F5.7b2b)** (2026-12-17). Done (D356, D357): the opaque draw is kept with its state and drawn before the first translucent draw (Fountain: water draw 9, bottom 401-938, translucent 1008).
  WARP: 7 cases at 4 MSAA/scale sets, 887 checks; Fountain 1.52 kept/frame, p50 5.58 on/off; 85% looked empty -> 35%; one mirror, so the pond loses its reflection near the fountain; play test pending.
- **F5.7b — Under-water lift (F5.7b2c)** (2026-12-17). Seabed black = our world layer held the hidden BlueWater0 box (720 polys, y -448..-64): water art out (D363), seabed 100e0d -> 2c2520;
  ocean lift 100% + color x2 (option C from images, D364), p50 5.58 same; texel means now for DXT; game session pending.
- **F5.8 — Doorway bug** (2026-12-17). Cause: d3d.ren 0x10002030 drops a door portal whose box is nearer than the near plane (7); 3 of 3 recorded spots at 0.9-1.4 units; 459 portals in 28 worlds.
  Fix D358: BugDoor shows the tavern (183/183 tests kept), 887 checks ok; play test pending (Chasm, Dragheim).
- **F5.7e — Water reflection lost by camera angle** (2026-12-17). Plane by triangles: 2-tri surface (464) lost to a far fountain (497), 169/170 draws unmirrored;
  by screen pixels now (D365): 360 turn 7 -> 2 changes, +0.009 ms, p50 5.58; play test fixed.
- **F4.8 — Loot screen background in widescreen** (2026-12-17). The loot background is a screen photo taken at open (cshell 0x1002cf44), opaque where it showed a wrong 3D;
  not drawn on the loot screen (D368), seamless dark wood from the party-order table instead (D366); 2147 photo blits skipped, 0 fails; 902 checks; play test worked (16:9).
- **F5.7f — Waves (F5.7f1)** (2026-12-18). Slope map (96 waves, tileable, mips) in 4 layers: shade, sun highlight, bent mirror, wave Fresnel (D377-D379); fog bottom
  unfogged (D375), lift off (D376), shore fade 24 (D380); WARP 627 ok (row 1 -> 103-150 colors), Island 7.3 wave draws/frame, p50 5.58; play test OK for now.
- **F5.7f — Rain drops on water (F5.7f2)** (2026-12-18). Raining read from the client rain (cshell LineSystemFX lives running down; one rain, STURMFORD; D382); rings in cells, waves'
  normal (D383 96/3/100), mirror bent by tilt only (D384); 918 checks, WARP rain 4 sets ok, OceanRain 5.97 drop draws/frame, p50 5.58 on = off; play test looks good.
- **F5.6d — Point/dynamic light research (F5.6d1)** (2026-12-18). Lamps reach models by the static light query (ThroneRoom 2 lights r400 + grid 80), walls by lightmaps;
  dynamic list (filled at d3d.ren 0x10026b50, cap 40) empty in 4 runs + bolt session, Torchlight no light (stock too); dyn_lights meter; options A-D (D386-D390).
- **F5.6d — Map lamps per pixel on models (F5.6d2)** (2026-12-19). Base light per vertex, engine-picked lights per pixel from a side vertex (model pos, normal, set) + soft knee;
  clipper runs before projection (named by address); ThroneRoom 0 of 6.89 M vertices without lamps, CPU +0.27 ms, p50 5.58; render_attach list 8 -> 32 (test profile had dropped char_light/sun_view/water_mirror); play test: lights match the source better, on by default (D394).
- **F5.6d — Torchlight lights the party (F5.6d3)** (2026-12-19). State = member effect (6, 42) read after the HUD update (amount 1 for Normal and Expert: no power stored); light at the eye per pixel on world + models;
  game radius 92 never reaches the floor (x4 = 368), falloff 2 -> 0.5 and no facing removed the "triangle by triangle" look; 5th module observer was dropped (list 4 -> 32); luma 12.7 -> 18.5, p50 5.58 (D395-D402).
- **F5.6d — Faster test process (T1, after F5.6d3)** (2026-12-19). WARP tests: 127 of 148 s were cold shader compiles (cache deleted each run): kept cache, WARP in background (stdout to a file: a full pipe blocked it); check.ps1 > 3 min -> 37 s, 954 checks
  check -Deploy primes the game cache from the tests: first ab_run after a shader change 67 -> 16 s, cache 38 -> 1.8 MB; fxc O-level no help (SHADOW ~120 s at O0-O3): unroll nests -> T2
- **F5.6d — Shader compile time (T2, after T1)** (2026-12-19). tools/shader_time.py compiles every main pixel shader variant from the exact cached source: 9 variants wall 163 s (sum 398) -> 3.8 s (12) by looping the shadow 4x4 grids (D407);
  Island A/B: land 0 px > 1 level, water differs by wave phase only, GPU p50 9.61 = 9.61 ms (ffmpeg busy: both above 5.58); 664 WARP ok; frame_limiter flaky under ffmpeg (known).
- **F5.10 — Saves research (G1a, after T2)** (2026-12-19). F5.10a AO dropped (D408). Stock: 10 fixed slot controls, slot = .HDR +0x50, 0 quick/1 auto; minisaves `*.<slot>` as signed char -> 0..127, 126 free;
  same-slot saves share minisaves and hide each other: own save folder 4 shared slots, 5 of 13 saves predicted hidden; tools/saves.py + test (5 checks).
- **F5.10 — More saves, list (G1b1)** (2026-12-19). List by file (15 shown, stock 10, 5 hidden), rows 2-9 scroll; screen save -> free slot (Teste1 10, teste23 11), loads by .HDR slot (Sewer row 9 -> 7);
  row name buffers must hold "<name>.hdr" or the overwrite question is skipped (fixed); save_list_run 20 ok, play tests clean (OK).
- **F5.10 — Save list details (G1b3; G1b2 dropped)** (2026-12-19). Date per row in the 12 pt row font (loader 0x100a1890, recolor vt+0x58), "New save" label, scroll bar by engine FillRect;
  quicksave rotation worked once then dropped (D419), slots 2-127 free; check.ps1 ok, play test OK.
- **F5.10 — Map research (G2a)** (2026-12-19). One painted image per world shown 1:1 in 545x380; pixel = linear in the server's world box (100 units in), 13 worlds flipped, 7 with floors; no stock exploration record;
  walls projected on SturmfordCity, BootCamp, LichLab B coincide (tools/wmap.py); mockup approved: starry fog, flags, drag + wheel + slider (D420-D430).
- **F5.10 — Map zoom and drag (G2b1)** (2026-12-19). Map screen vtable slots replaced, map drawn by us at 0.4-3x; party pixel = the game's on Church, Island, Sewer, Guberland; arrow = camera within 1 deg;
  first run crashed (write to the read-only vtable), fixed; 971 checks, play test clean; bar moved 3 px up after it (D431-D434).
- **F5.10 — Map fog of war (G2b2)** (2026-12-19). Record = 64-unit cells walked per world and floor, `mm9revival\maps\<save>.map`; circle 36 map px, mask in 2-4 ms; Island 11 and Guberland 126 cells saved = read back;
  Sewer floor A = the stock picture; play test OK (look approved); not seen in game: new game start, floor change, named save (D435-D437).
- **F5.10 — Map flags (G2b3)** (2026-12-19). Flags in world units in a tail of the save's map record; notes in the game's own font sheets (128-255 = accents); first run: typed M closed the map (actions go to the current screen's slot +0x128), fixed;
  971 checks, flags_run 8 ok, play test Guberland: 4 flags with notes, 3 saves and 2 loads equal, triage clean (D438-D442).
- **F5.5g — Guberland slowdown** (2026-12-19). The mirror pass ran with no water in sight; an occlusion count skips it:
  save Slowdown p50 6.68 -> 5.58 ms (the cap), Dock keeps its mirror (D443, D446).
- **F5.7g — Water rework** (2026-12-20). One wave light for all waters on 1-unit cells; closed maps: 136 map lamps shine, only those in sight (the 24-nearest limit made torches pop in);
  sea horizon dashes = shore fade where the seabed meets the surface; p50 5.58 ms, 999 checks, play test approved for sea, sewer, moat, fountain (D443-D456).
- **F5.6i — Dark places stay dark** (2026-12-20). The engine adds map lights to the models' light grid through walls: cave stool 60 + 124 from a sky light behind 5 walls = 184;
  in closed places blocked lights are taken out (stool, brush, hag keep 0.32); city and island shots unchanged, p50 5.58 ms, 999 checks (D457).
- **F5.11 — Identify on the loot screen, research (G3a)** (2026-12-20). Rule = Identify points x rank multiplier (1,2,3,50) >= difficulty 0-30, matched to the game's function in 9360 cases; chest list never uses the green font;
  right click there only describes; `items` meter seen on save Loot (spell book 313, difficulty 0, character 4 able) (D460, D461).
- **F5.12 — Identify on the loot screen, build (G3b)** (2026-12-20). Right click calls the inventory's own dispatch 0x10011900 (identify, repair, followers, voices) after the base handler, as stock;
  not identified chest rows in the green cipher font (+ its color and id); click dispatch = game in 3000 cases, loot_run 6/6, play test approved (D462-D464).
- **F6.1 — Launcher and package research (F6a)** (2026-12-20). Mockups v1-v8 from the game's own art (notes parchment, main-menu map, name font); options cut to 3 tabs, Effects = Shadows/Lighting/Water Default/Enhanced;
  Galaxy runs lithtech.exe, dinput.dll not in its file list; shader cache DXBC 27 records ~1.8 MB, cold main shader 3.8 s (not 55 s): ship it; zip + launcher install (D465-D480).
- **F6.2 — Launcher (F6b)** (2026-12-21). MM9Revival.exe: Win32 page composed from ART/LOCALART.REZ = mock v8 (mean diff 0.036), 18 rows write ini keys in place (54 choices, 602 checks),
  Custom (ini) for other values; arrows beside a fixed value, Quit at the foot, Play hands the game the foreground; shipped ini water Enhanced; play test approved (D481-D487, D490, D491).
- **F5.6 — Indoor light research, roofed casters, lamp range fix (F5.6j1)** (2026-12-21). Roofed characters/props cast no sun shadow (Tavern floor 35214 px, `IndoorSunShadows`, D496); NPC lit in
  patches by another model's lamps (reused engine buffers): every light call recorded, latest writer wins; ThroneRoom 2.26 M of 9.18 M lamp vertices were foreign; play test fixed (D492-D499).
- **F5.6 — Lamp view proof (F5.6j1b)** (2026-12-22). `[Debug] LampView=1`: engine draws an NPC from a camera at its strongest lamp into a 256 tile, whole
  silhouette, 0.14 ms; engine model light entries are in model space (Tavern lamp = map Light2 after the transform); Rua skirt left open (D500-D502).
- **F5.6 — Lamp shadows on floor and walls (F5.6j2a)** (2026-12-22). Characters in 16 tiles, props in 8 cached cubes; key P fixed, blue fixed (luminance cut); cube thrash fixed;
  SlowFPSShadows p50 6.43 -> 7.53 ms, the cost is the engine's 16 CPU redraws (1.18 ms), not the GPU; wall-corner light is stock (D500-D506).
- **F5.6 — Skinning research + proof (F5.6j2b)** (2026-12-22). Pose = SetupTransforms nodes (base view x world), 1 weight per vertex, <= 73 nodes;
  one world pose per frame projected into lamp/sun tiles = engine tiles within 0.025 px (0 over 1 px); setup + skin 0.57 of 1.18 ms (D507-D509).
- **F5.6 — GPU lamp tiles (F5.6j2b2)** (2026-12-22). Characters' lamp tiles drawn by us from the game-view pose (depth only, half pixel, back cull) =
  engine tiles off silhouettes; lamp pass 1.20 -> 0.11 ms, SlowFPSShadows p50 7.73 -> 6.78 ms; load hang once (lock meter added) (D510-D513).
- **F5.5 — Bootcamp start FPS (F5.5h)** (2026-12-22). Mirror pass ran on hidden water: 170 water draws > 64 occlusion queries, every count dropped;
  512 queries: PerformanceHorrivel p50 8.97 -> 5.93 ms (water off 5.78); fountain mirror 50% 5.98 -> 5.58; play 136 fps, mirror CPU left (D515-D517).
- **F5.7 — Mirror on the GPU, research (F5.7h1)** (2026-12-23). Fountain mirror 1.75 ms/pass: ours 0.42, engine 1.33 (CPU transform); props 0.94 ms (123 calls),
  world ~0.8, characters 0; world polygon draw 0x10066bc0: positions, u/v, lightmap u/v, texture surface readable (water_gpu.md, D518-D521).
- **F5.7 — Mirror world vertices proof (F5.7h2a1)** (2026-12-23). `mirror_gpu` meter: mirror world polygons rebuilt from engine data (corners, texture scale, lightmap u/v,
  screen size - 0.1) = engine draws, 587200 draws <= 0.0041 px, u/v exact, 0 untextured; poly draw is cdecl [esp+4] (water_gpu.md, D522-D525).
- **F5.7 — Mirror world drawn by us, proof (F5.7h2a2)** (2026-12-23). Mirror side images + probe_redraw; world-space draws need the client's size - 0.1 mapping (else 6.5% texel flips);
  WARP 0 px differ; AguaFonte 24 pairs: 0.075% px over 8, lone edge pixels, 0 untextured; ms not measurable in the meter (water_gpu.md, D526-D529).
- **F5.7 — Mirror world in place of the engine's (F5.7h2a2b)** (2026-12-23). Engine texture bind replicated (core bind_color), polygons drawn as world positions (ddraw11::draw_world): 667200 of 667200 ours,
  but slower per call (0.81-0.95 vs 0.53-0.55 us; the engine's world draw is only 0.22 ms of a 2.05 ms pass); `[Render] WaterMirrorWorld` off by default, props next (water_gpu.md, D530-D535).
- **F5.7 — Mirror props data (F5.7h2b1)** (2026-12-23). `mirror_props` meter: 42 of 123 mirror props drawn, 41 (1.01 of 1.03 ms per pass) usable from the game view's frame-before pose (nodes < 0.001) and colors (99.96%);
  one texture per piece, 39 translucent + 14 alpha-test draws, 51 of 74 pieces lamp-lit (runs f57h2b1_props1/2, water_gpu.md, D536-D540).
- **F5.7 — Mirror props drawn by us (F5.7h2b2a)** (2026-12-24). Skinned pieces from GPU-kept buffers through the world-space pixel path (`skin_side`); texture/states per (object, skin) from the game view (D541 fixed: lit first, drawn later);
  AguaFonte 39 props/pass ours, side images over 8 0.015% of covered, lone edge pixels; back cull; WARP test worst 1 (runs f57h2b2a_cull1c/1d, water_gpu.md).
- **F5.7 — Lamp term on mirror props (F5.7h2b2b)** (2026-12-24). Game-view lamp sets kept per piece and re-added in the mirror; model-space side vertex in the GPU buffers; WARP worst 0;
  AguaFonte lamps on: over 8 0.0151%, where lamps change the image ours = engine (mean 0.10, 4 of 1761 px > 8) (run f57h2b2b_lamp1).
- **F5.7 — Mirror props in place of the engine (F5.7h2b3, automatic part)** (2026-12-24). `[Render] WaterMirrorProps`: 39 props/pass drawn by us with the kept game-view state; AguaFonte mirror pass
  1.735 -> 1.192 ms, draws 952 -> 838; shots on/off within run noise (runs f57h2b3_on0/1). Play test and default pending.
- **F5.5 — Hidden water draws merged (F5.5ia)** (2026-12-26). 131 of 158 water draws per frame merged at the gate, p50 6.9 -> 6.5 ms, WARP 0 px; play test: water normal (performance.md, D545).
- **F5.5 — Sun tiles on the GPU (F5.5ib1)** (2026-12-26). Ours = the engine's tile (Rua, 1 smooth texel over 1 unit), visible list kept when the engine drew none; gate mean 6.44 -> 6.28 ms;
  square shadows not from the GPU draw (GpuTileAlt); Rua: roof rule cuts them; LowFPS moat: mirror 3.4 ms (gpu_tiles.md, performance.md, D547-D548).
- **F5.5 — Drop recorder (F5.5ic)** (2026-12-26). Walks: effects off 0 drops, all on 57% under 160 fps; shadows and moat reflection both cause drops (performance.md).
- **F5.5 — Shadow overhead (F5.5ib2)** (2026-12-26). Statistics, range lists, page protection, object walk removed: 7.02 -> 6.23 ms still at the moat, counts equal; walk 44% under 160, mirror rows 87% (performance.md, D549-D550).
- **F5.5 — Cost per draw, our side (F5.5ib5a)** (2026-12-26). State reuse, paged lamp table, lighter lock, fine timers off: LowFPS scene 5.34 -> 4.73 ms,
  full preparations 1133 -> 432 per frame, 898747 reused draws checked, 0 wrong (performance.md, D551-D554).
- **F5.5 — Cost per draw, the engine's side (F5.5ib5b)** (2026-12-26). Model vertices made by us without the engine's discarded light: LowFPS scene 4.69 -> 3.94 ms,
  57.7 M vertices compared in the game, 0 differ (performance.md, D555).
- **F5.5 — Moat reflection by part (F5.5ib3a)** (2026-12-27). 2.78 ms, no single large part (engine 1.11, our draws 0.93), ~2200 of 2571 draws are world;
  polygon walk + vertex fog in SSE 0.63 -> 0.40 ms per frame, 0 of 17.8 M fog vertices and 3.4 M polygons differ, p50 within noise (performance.md, D556-D558).
- **F5.5 — Mirror world in few large draws, measured (F5.5ib3b1)** (2026-12-27). Moat: lightmapped 0.66 ms (1701 polygons, 227 texture + page groups), one-pass 0.11 (566, 4 groups), translucent 0.17;
  estimated saving 0.26-0.53 ms, stopped by D560; our mirror props cost 0.67 ms per pass, about as much as all lightmapped walls (water_gpu.md, D559-D562).
- **F5.5 — Full reflection without the engine's world walk, floor (F5.5ib3e1)** (2026-12-27). World off in the mirror: 2572 -> 453 draws but 0.72 of the time stays, ~1.6-1.8 of 2.48 ms;
  over the 1.5 ms limit, stopped before the proof (water_gpu.md, D566-D567); measured with another game running, so ratio only.
- **F5.5 — One visible list per camera (F5.5ib3c)** (2026-12-27). Kept copies for game and mirror: 88% of the scenes keep theirs, frames < 8 ms 7.65 / 7.59 -> 7.40 / 7.37 ms at the moat;
  every render call clears the engine's "object removed" bits, so they are read before the mirror (visibility.md, D568).
- **F5.7 — Bootcamp sea shore (F5.7i)** (2026-12-27). 1 of 5 sea triangles has a still frame (.dtx), not the animated sprite: drawn dark and flat; taken as water by the translucent flag, 3 worlds gain (D569).
- **F5.5 — Drops with the mirror idle (F5.5ib4)** (2026-12-27). GPU clock ruled out; lamp shadows 80 -> 32 texels per lamp (18.18 -> 6.33 ms in the scratch test), none from behind a wall (D570);
  CPU bursts = shared core half, render thread gets its own core (D571); walk rows under 160 fps 19% -> 4%, 11 of the 21 left are the moat reflection (performance.md).
- **F5.5 — Scenery hidden behind walls (F5.5ib6)** (2026-12-28). At moat and gate 95-99% of the game view's props and polygons are hidden; leaving them out: 7.22 -> 2.98 and 4.39 -> 1.45 ms CPU (ceiling);
  models alone give 2.8 and 1.7 ms with ~100 tests per view; turning shows almost no pop-in, walking not measured (visibility.md).
- **F5.5 — Hidden models, measured (F5.5ib7a)** (2026-12-28). Model spheres against the walls in a 256 x 144 CPU depth image: 76 of 82 (moat) and 29 of 61 (gate) hidden props found, cost 0.13 ms;
  net 7.46 -> 6.72 and 4.65 -> 3.61 ms; 3 samples wrong in 1200 frames; lost poses make the mirror redraw props the slow way (visibility.md, D573-D574).
- **F5.5 — Hidden models not drawn (F5.5ib7b)** (2026-12-28). `WallSkip` on by default: moat 7.36 -> 5.91 ms (98 models out), gate 4.44 -> 3.39 (74 out); shadow and mirror data of skipped models held;
  moat 0 wrong, gate 2 trees by 1-4 samples in 3 of 400 frames (no opening in the walls, source not proven); play test in the city: nothing seen (visibility.md, D576).
- **F5.6 — Lamp shadows missing (F5.6j2d)** (2026-12-29). The arena's invisible force field was a wall in our world layer and lamps above its ceiling held both tile places; both fighters now cast.
  Lamps rank by the nearest prop they reach (sky lamps held up to 5 of 8 cubes); taken items lose their shadow; lamp pass 0.065 -> 0.051 ms (indoor_shadows.md, D577-D580).
- **F5.6 — Lamp shadows on models (F5.6j2c)** (2026-12-29). Scaled models read their lamps scale^2 too far (table 1.2) and got no shadow; floor under tables 5 -> 28 (ambient limit);
  rooms loaded after their lamp was ranked had no shadows on whole floors, fixed; tests 78 -> 38 s, 103 GB of old save copies removed (indoor_shadows.md, D581-D582).
- **F5.6 — Indoor shadow shape (F5.6j2e1)** (2026-12-29). Floor stripes gone (world compare on the receiver's plane, 0.43-0.96 -> 0.99 of the lamp's share); stool shadows start at the feet
  behind the counter (D585), wardrobe full; props no lamp sees left out, cube slice 4.0 -> 1.3 ms; tests after a shader edit 134 -> 51 s (indoor_shadows.md, D583-D585).
- **F5.6 — Indoor shadow strength (F5.6j2e2)** (2026-12-31). Tavern shadows visible: 2 x the lamp's share, down to 60% of the ambient, roofed lamps only; GPU scene pass +0.03 ms (noise),
  8 cubes enough indoors; a stale ambient floor after a page upload fixed (draw reuse); 1190 checks, play test good (indoor_shadows.md, D586-D589).
- **F6.3 — Install, uninstall, crash report (F6c)** (2026-12-31). Zip 1.0 MB; round trips on 3 fake game folders leave every file as before; Galaxy Verify leaves the mod alone, its shortcut replaced again.
  Crash report 37.3 -> 11.6 MB deflated; indoor shadows lost at Alt+Tab fixed (cubes drawn again per renderer); 1242 checks (launcher_package.md, D592-D596).
- **F6.4 — Play through Galaxy, smooth mouse look (F6c2)** (2026-12-31). Galaxy counts our Play (144 -> 145 min; sessions under 1 min dropped); game in front after 2.1 s. Mouse jerks at a steady 180 fps
  = the engine spreads motion over GetTickCount (16 ms); all motion now taken per frame; FOV 1.1, mouse speed 0.00297 (input_window.md, D597-D600).
- **F6.5 — Shaders at the first start (F6d)** (2026-12-31). Zip ships all 31 shaders (list in the renderer sources; the test cache lacked the gs, recompiled after every deploy). Empty cache: launcher 9.4 s
  with a bar, then the game compiled 0, clean session; damaged file cut and completed (was never repaired); 1252 checks (launcher_package.md, D469, D477).
- **F5.6k — Striped rocks in the sun** (2026-12-31). Rock built as an object model had flat sun normals; it now joins the smooth set with a 100 deg crease (Island Terrain3 726 polygons, Frosgard icicles).
  Site1 far rock contrast 1.80 -> 1.34, rest of the land unchanged, p50 5.56 both (at the cap); 1252 checks; Frosgard not looked at in the game.
- **F7.1a — Site, license, release notes** (2026-12-31). `site/` with 11 before/after pairs (11 MB), built by site_images.py; "original" pictures needed our loot, map and save list off too, not only the renderer (user saw the green item).
  Found: a save in slot 10 or higher crashes the stock Load Game (cshell+3891e), so removing the mod needs a step for them; 1259 checks, page approved.
- **F7.1b — Release 1.0.0** (2026-12-31). Uninstall sets saves over slot 9 apart (987 files of a 40-save copy, back identical) and stops whole if one is in use; device.cpp 5947 -> ~4260 lines (shaders in device_hlsl.h).
  A half move first left a save without its body: now undone at once. 1274 checks; final build not seen in the game (D616).
- **F7.2 — Day and night fog, far distance** (2026-12-31). The game took 12:xx for night: black fog under a clear sky until the next load, holes in the horizon at 6000. Fog now follows the clock,
  clear sky drawn to 20000 (+0.5 ms engine scene, +0.3 ms draw path at DarknessDraw); 1274 checks, play test good, released as 1.0.1 (day_night.md, D617-D619).
- **F7.3 — Loot bags** (2026-12-31). The game deletes a dropped bag, content included, once the player is 960 units away; a far kill lost its loot unseen. Bags now stay; fade-in 0.5 s
  at any frame rate (was 3.7 s at 180 fps). Play tests good: bag still there after walking away, 2 far kills kept theirs, shown in 485-500 ms (items.md, D620).
- **F7.4 — Dawn and dusk, 16-bit crash, 1.0.2** (2026-12-31). The two fogs blend over an hour with a warm haze, faded out in the dark half (D621). First player report: black screen at start,
  game set to BitDepth 16: surfaces without a format were 16-bit while the screen was 32-bit, heap overrun by the cursor picture; now all 32-bit (crashes_guards.md, D622). 1277 checks.
