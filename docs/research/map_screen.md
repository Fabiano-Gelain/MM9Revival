# Map screen

Meters: `map_flags` (flags, notes, held keys, `tools/flags_run.ps1`), `map_fog` (explored areas, `tools/fog_run.ps1`), `map_pos` (our map pixel against the screen's own +0xa0/+0xa4), `tools/map_run.ps1` (run), `tools/wmap.py` (transform offline), `ui2d` (draws)

Status: partial (G2b1 own draw, zoom and drag, G2b2 fog and record, G2b3 flags and notes built).

## Screen (cshell.dll, VA at preferred base 0x10000000)
- Opened by key M (DIK 50, action 121 "Map"); hand-painted image per world, no drawn geometry (autoexec.cfg + decompile, 2026-12-19)
- `0x1001ff20` | build (vtable 0x100c03b4 slot +0x110): MapBG.pcx, one of 8 arrow pictures by heading, then asks the server with message 0x86 (decompile, 2026-12-19)
- `0x10020540` | on message 0x86: reads 4 ints, loads `interfacescreens\mapscreens\maps\<world>.pcx` into +0xa8, places the arrow (decompile, 2026-12-19)
- `0x10020aa0` | draw (slot +0x08): copies 545x380 of the image at source (+0x98, +0x9c) to (69,159), 1:1, then the arrow (decompile, 2026-12-19)
- Fields: arrow control +0x94, view left/top +0x98/+0x9c, party pixel +0xa0/+0xa4, image +0xa8, name label +0x88 (decompile, 2026-12-19)
- The view is centered on the party (-272, -190), clamped to the image, fixed while open: no scroll and no zoom in stock (decompile, 2026-12-19)
- `0x10020460` command handler (+0x5c), `0x10020b80` key handler (0x79 and 0x76 close) (decompile, 2026-12-19)
- Arrow pictures are 6x6, 8 headings of 45 deg; ThjorgardCity adds 90 deg to the heading (decompile + rez.py, 2026-12-19)

## Input and our draw (G2b1)
- Vtable slots of 0x100c03b4: draw +0x08, left down +0x20, left up +0x24, move +0x30 (int point[2]), wheel +0x34 (point, delta = wParam >> 16), server message +0x134 (id, message) (disassembly, 2026-12-19)
- Sky art: TEXTURES.REZ `TEXTURES/SKYBOX/STARFIELD.DTX`, 256x256 32-bit, pixels from byte 164, black with white and gray stars (rez.py dtx + decode, 2026-12-20)
- ? Star sky and UiFilter=point on the map: built, unit tests ok, not seen in the game yet (2026-12-20)
- The wheel's point is in screen coordinates (the last move's is used); the base move handler 0x10033190 also moves the cursor (disassembly, 2026-12-19)
- `0x100333f0` | base draw: background + child controls; ours draws after it in place of the copy and the arrow (map_screen.cpp, 2026-12-19)
- `0x100a3f00` | art loader (path, flag, color, scale): tries `art\` then `localart\`; the map image load returns to 0x10020684 (disassembly, 2026-12-19)
- MapBG.pcx is in LOCALART.REZ, the map images in ART.REZ (rez.py, 2026-12-19)
- Heading at [0x100d9f70]+0xdc8: degrees clockwise from north; equals the camera direction on the image within 1 deg, flipped worlds included (map_pos on 3 saves, 2026-12-19)
- map_pos = the screen's pixel on Church (117,306), Island flipped (346,279), Sewer floor A (245,196) (runs g2b1_church2, g2b1_is, 2026-12-19)

## Keys and typing (G2b3)
- `0x1009d740` | sends each key action of autoexec.cfg to the current screen's slot +0x128: the map's is 0x10020b80 (121 Map, 118 Inventory close it), the world's 0x100a52e0 (disassembly, 2026-12-19)
- With only 0x100a52e0 held back, a typed M closed the map and I, F9 then reached the world screen (run flags_run 20261219_223056, 2026-12-19)
- Actions come from DirectInput, letters from window messages (the engine translates them): typing must hold back both (disassembly + imports, 2026-12-19)
- Right button: slot +0x28 down (0x10033220), +0x2c up (dispatch 0x1008e800) (disassembly, 2026-12-19)
- Fonts in ART.REZ `fonts\`: `*128.pcx` = characters 33-127 (95 runs), `*256.pcx` = 128-255 (128 runs, accents in place); checked by drawing accented letters (sheet columns, 2026-12-19)
- Flags: world x, z, floor, color, note (Windows-1252), in a tail after the explored areas of the same file; older files stay valid (map_flags.h, 2026-12-19)

- Run flags_run 20261219_223940 (Island): 8 checks ok: note with accents, M/I/F9 held back while typing, a 40 px drag places nothing and moves the view 40 px, 2 flags equal after quicksave and quick load (log + shots, 2026-12-19)
- Play test Guberland: 4 flags placed with notes, 1 deleted, records read back equal after 2 quick loads, 9 key actions held back while typing, session clean (log, 2026-12-19)
- ? Flags on a second map and from a named save: built, not seen in the game yet (2026-12-19)
- ? Accents typed with the real keyboard's dead keys: the run posted the letters, not seen yet (2026-12-19)

## World to map pixel
- Server (object.lto 0x100d19a3): GetWorldBox, sends int min x + 100, max x - 100, min z + 100, max z - 100 (disassembly, 2026-12-19)
- px = int((x + abs(minx)) * W / (abs(minx) + maxx)); the same for z with H; W, H = image size (disassembly 0x10020713-0x100207b9, 2026-12-19)
- Default: y = H - pz. Flipped worlds: x = W - px, y = pz (disassembly, 2026-12-19)
- `0x10020210` | flipped worlds: Sturmford, Drangheim, Guberland, IsleOfAshes, Thjorgard, Frosgard, Thronheim, Lindisfarne, Yorwick + cities Drangheim, Frosgard, Sturmford, Thronheim (decompile, 2026-12-19)
- abs(min) is used even when min > 0 (BootCamp, Afterworld, DooksCastle, DrangheimCity): the images were drawn for it (overlay BootCamp, 2026-12-19)
- Walls projected with this formula fall on the painted walls: SturmfordCity (flipped), BootCamp (min > 0), LichLab B (floor) (tools/wmap.py overlays by eye, 2026-12-19)
- Scale 3.8 (TheArena) to about 50 (Sturmford) world units per pixel, equal on both axes within 10% on 44 worlds (tools/wmap.py limits, 2026-12-19)
- Image sizes 260x718 to 1140x790; GreatGate has no map image (tools/wmap.py limits, 2026-12-19)

## Floors
- `0x100208a0` | picks a suffix by party y; only the worlds of `0x10020160` have floors (decompile + constants, 2026-12-19)
- Two floors, y limits read by the code: TrainingHall 1521/-105, KlusosHouse 144/-32, Bathhouse 400/-384, BeetHoven 768/-128 (constants, 2026-12-19)
- Three floors: 1000Terrors 1728/512/-256, DrangheimPrison 176/-416/-1024, LichLab 1448/656/256 (constants, 2026-12-19)
- Suffix by party y, two floors: above the first limit B, between the limits A, below the second B (disassembly, 2026-12-19)
- Three floors (limits a > b > c): above a C, between a and b A, between b and c B, below c C (disassembly, 2026-12-19)
- Save Sewer (BeetHoven, y 38.5) loads BeetHovenA as this rule says (map_pos run g2b1_is, 2026-12-19)

## Exploration
- The map screen reads nothing about visited areas and cshell.dll/object.lto hold no "explored/visited map" string: stock keeps no exploration record (decompile + strings, 2026-12-19)
- So the record must be ours: one side file per save name, outside SaveGames; save, load and delete calls are known (saves_state.md, 2026-12-19)
- Record (G2b2): cells of 64 world units the party stood in, per world and floor letter, in `mm9revival\maps\<save>.map`; the visible area is computed at each opening, so radius and edge can change without losing records (map_fog.cpp, 2026-12-19)
- `0x100a7a20` | start world with the working minisaves wiped (cdecl world): called by the end of party creation `0x10016f80` and by runworld only; our record is cleared there (decompile, 2026-12-19)
- World name, player position and camera agree from the first world frame after a load: sample 1 = camera position, 28.6 units below (run fog_run 20261219_220718, 2026-12-19)
- Island: start 1 cell, after a walk 11; quicksave wrote 11, walked on to 16, quick load read 11 back; mask 705x706 in 3 ms (run fog_run 20261219_220718, 2026-12-19)
- Play session on Guberland: 1, 41, 85, 126 cells at four openings, quicksave wrote 126, load from the menu read 126, map again 126; every path point shown, session clean (log, 2026-12-19)
- Sewer (BeetHoven): our floor A = the picture the game loaded; 12 cells saved and read back (run fog_run Sewer, 2026-12-19)
- ? Fog after a new game, on a floor change and with a named save: built, not seen in the game yet (2026-12-19)

- Approved look (G2a mockup): re/captures/g2a_map/mock_final.png, flags in flag_sprites.png (20x22 game px), drawn by mockup_ui.py (not in git: game art); sky fixed to the view, flags/notes keep their size at any zoom (mockup, 2026-12-19)
- Game art reused: CreateMinus/CreatePlus-normal.pcx 18x18, OptionsSliderHandle.pcx 9x30 (shortened to 20), PopUp300x100.pcx (note paper), SmallFont128 (note text), cursor.pcx (rez.py, 2026-12-19)
- Font sheets `*128.pcx` hold ASCII 33-126, one run of non-cyan columns per letter; lower case of SmallFont/MainTextE is drawn as small capitals (sheet columns, 2026-12-19)

## Risks
- The circle reveals rooms behind walls: accepted (D425); its radius (D435) approved in play (D437).
- The two ornate arrows at the top are painted in MapBG.pcx: the buttons built by `0x10020350` are at (690,548), (644,9), (644,158) and (690,436) only (decompile, 2026-12-19)
