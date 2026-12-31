# Camera

Subsystem: camera object, FOV, projection, aspect. Meters: `ui2d` scene lines (SceneDesc rect + FOV each change, implied
vertical stretch), static `re/exports/lithtech.c`, `cshell.c`, `d3dren.c`.

Status: partial (F0.4: path from game code to projection mapped; in-game values pending the ui2d session).

## Engine camera object (lithtech.exe, object type 5 at +0xbc)
- Camera +0x188 left, +0x18c top, +0x190 right, +0x194 bottom, +0x1a0 fullscreen flag, +0x198 fovX, +0x19c fovY (radians), +0x16c position, +0x9c rotation quaternion (decompile, 2026-12-04)
- `0x409af9` | ILTClient SetCameraFOV (table +0x2ac): clamps each axis to [0.0314, 6.2518] rad and stores both (decompile, 2026-12-04)
- `0x409b71` / `0x409bd9` | GetCameraRect (+0x2b0) / SetCameraRect (+0x2b4)(cam, fullscreen, l, t, r, b) (decompile, 2026-12-04)
- `0x407e32` | ILTClient RenderCamera (+0x30, entry 0x407dbb): `0x40f232(cm, camera, 1, 0, 0)` builds the SceneDesc and calls RenderScene (g_Render +0xb0); +0x34 = RenderObjects `0x407e8d` (mode 2) (disassembly, 2026-12-07)

## SceneDesc (filled at 0x40f232)
- +0x00 draw mode, +0x04..+0x18 tick counters, +0x1c/+0x28 global light, +0x34 sky/world, +0x6c sky def (0x30 bytes), +0x9c sky objects, +0xa0 count (decompile, 2026-12-04)
- +0xa4 rect l,t,r,b (camera rect, or 0,0,screenW,screenH when fullscreen), +0xb4 fovX, +0xb8 fovY, +0xbc far Z, +0xc0 position, +0xcc rotation, +0xdc objects, +0xe0 count (decompile, 2026-12-04)
- `0x40f2fd` | `8B 88 98 01 00 00 89 4D B0 8B 88 9C 01 00 00`: copy of camera fovX/fovY into the SceneDesc; the point the fan FOV fix patches (byte scan of lithtech.exe = 1 match + fan source, 2026-12-04)

## Projection (d3d.ren)
- `0x10004c50` | view window per axis = cot(pi/2 - fov/2) = tan(fov/2), separately for X and Y; near 7.0; `0x10002870` builds frustum and matrices (decompile, 2026-12-04)
- Pixel scale is (w/2)/tan(fovX/2) horizontally and (h/2)/tan(fovY/2) vertically: equal only when tan(fovY/2)/tan(fovX/2) = h/w (decompile + core/projection.h, 2026-12-04)

## Game code (cshell.dll)
- `0x10090bf0` | game camera ctor (vtable 0x100c91ec, instance DAT_100df7d0): +0x04 engine camera, +0x30 fovX = pi/2 (90 deg) (decompile, 2026-12-04)
- `0x10090e70` | SetFOV(degrees): +0x30 = deg * pi / 180; called with 90.0 (normal, 0x100ab2e0) and 105.0 (Wizard Eye view, 0x100ab1xx) (decompile, 2026-12-04)
- `0x10090e00` | applies FOV: fovY = fovX * rectH / rectW (linear, not tan-based) (decompile, 2026-12-04)
- `0x10091910` | per-frame FOV with screen dims (default 640x480 if the query fails) and a wobble: +0x6c sign, amplitude * 0.02 or 0.05 (underwater/drunk effect) (decompile, 2026-12-04)
- In game (ui2d session 1): one SceneDesc state the whole session: mode 1, rect (0,0,800,600), fov x 90.00 y 67.50 deg, stretch 1.122; 16922 scenes (ui2d log, 2026-12-04)
- Underwater the game animates the FOV: fovX 90 -> 92.5 and back, fovY falling with it (fovY = fovX*h/w is not kept: 64.98 at 92.51), in ~0.45 s steps over ~3 s; right after diving into water (ui2d scene lines 59.3-62.6 s + play test, F0.5 session, 2026-12-04)
- A widescreen FOV policy must keep this underwater FOV wobble (scale it, never overwrite it with a fixed value) (camera lines above, 2026-12-04)
- Stock 800x600: fovX 90, fovY 67.5 deg; square pixels need 73.74 deg: the stock image is about 1.12x taller than true (computed, core/projection.h test, 2026-12-04)
- Wider screens: fovY = 90 * h/w shrinks (16:9 -> 50.6 deg) with fovX fixed: Vert- (top/bottom cut), the "crop" the fan pages report (decompile, 2026-12-04)

## Fan FOV fix (study only, D14): alphayellow1 MightAndMagic9FOVFix (source/fixes/MightAndMagic9FOVFix/dllmain.cpp, read 2026-12-04)
- Mid-hooks the two loads at lithtech.exe `8B 88 98 01 00 00 89 4D B0 8B 88 9C 01 00 00` (0x40f2fd) and replaces fovX/fovY in ECX (source, 2026-12-04)
- Defaults it detects: H 1.5707964 (90 deg), V 1.1780972 (67.5 deg) or V / (AR/(4/3)); new H = 2*atan(tan(H/2) * (AR/(4/3)) * factor), new V = 2*atan(factor * tan(V/2)): Hor+ keeping 67.5 deg vertical (source, 2026-12-04)
- Reads an underwater flag in d3d.ren (scan `D9 41 ?? D8 29`, value at ecx+0xC == 0.9999999404) to skip the FOV factor underwater (source, 2026-12-04)
- No HUD/UI changes in that fix (source, 2026-12-04)

## Widescreen (F4.1)
- `0x1009c06e` | cshell OnEngineInitialized stores the ScreenWidth cvar in 0x101735e4 = width of render mode #2 (0x101733e0 + 0x204); 0x1009c086 copies it to mode #1 (0x101731c8 + 0x204 = 0x101733cc); which mode is asked for depends on a cvar (disassembly, 2026-12-05)
- Patching only the 0x1009c086 copy left the requested mode at 800x600 (mode #2 used here); the store at 0x1009c06e drives both modes and the camera rect (wide runs 1 and 2, 2026-12-05)
- `0x40f1eb` | lithtech saves the cvars to autoexec.cfg at shutdown; renderer init writes "ScreenWidth %d" of the mode got (0x450090 area) through `0x419726` (run one console line) (decompile, 2026-12-05)
- With the wide mode, setting ScreenWidth back before the save keeps autoexec.cfg at 800 after a normal quit (console "quit") (ab_run autoexec check, 2026-12-05)
- Wide 1067x600: SceneDesc rect (0,0,1067,600), game FOV x 90 y 50.61 (Vert-); D79 output x 99.83 y 67.50, stretch 1.189 -> 1.000, 603/603 scenes hor+ (wide log, 2026-12-05)
- `0x10091910` | underwater wobble reads the camera FOV back each frame (GetCameraFOV +0x2a8) and adds +-d to x/y with a bound (h*fx0 - C)/w: changing the camera FOV itself would feed back; the change is made on the SceneDesc only (decompile, 2026-12-05)
- The cutscene after taking the book (Isle of Ashes, start) breaks widescreen: the cutscene is drawn wrong and the next map (Sturmford) is wrong too (seen in game, 2026-12-06)
- Same session log: cutscene scene rect (0,100,800,500) fov 90 x 45, then Sturmford (0,0,800,600) fov 90 x 67.5 on the 1067x600 mode; widescreen treats both as "part of the screen, left as is" (wide log, 2026-12-06)
- ? The game sets the camera rect again from the stock 800 width at the cutscene (letterbox) and keeps it after; who writes it not found yet (2026-12-06)
- Once (F4.1b, 16:9): shop doorway in bootcamp (save Luz, cam (10592,576,-511)): interior not drawn, sky showed; not repeated; shot `re/captures/door_sky_f033712_hi.bmp`, snapshot `mm9revival_snap_20261205_215149.dmp` (seen in game, 2026-12-05)
- Repeated (play test 2026-12-08, build 6b188794, ourswide 2560x1440): same doorway, cam (10591.95,575.96,-509.74)
  rot (-0.0045,0.6936,0.0044,0.7203): shop walls, ceiling and back not drawn, sky and sea seen through; shots
  `ours_f014361_hi.bmp`, `ours_f014632_hi.bmp` (game shots folder); triage clean; play test: other doors too, from one spot
  (play test + log, 2026-12-08)
- Stock engine bug: save `BugDoor` at that doorway; the GOG backend with FullDetail=0 and CharLight=0 (no renderer
  or model hooks of ours) draws the same missing walls at 4:3; ourslight 4:3 and ourswide match it; not caused by the
  mod (re/captures/ab/door1, door2; A/B, 2026-12-08)
- Cause and fix of these doorways: visibility.md "Doorway bug" (F5.8, D358, 2026-12-17)
- `0x10090b80` / `0x10090bc0` | cshell static initializers (in the CRT table at .data 0x100cd028): full rect {0,0,800,600} at 0x100df7c0 and letterbox rect {0,100,800,400} at 0x100df7b0 ({x,y,w,h}); no other writer (byte scan of cshell.dll, 2026-12-07)
- `0x10091f50` area / `0x10091f80` / `0x100920a0` / `0x10092140` | camera manager: letterbox on (0x100df7b0), back to full (0x100df7c0), bars animation clamped at the letterbox rect; all through 0x10090d60 (SetCameraRect x,y,w,h) then 0x10090e00 (fovY = fovX * h / w) (decompile, 2026-12-07)
- Consequence: after any cutscene the camera rect is the stock 800x600 until a world load (0x10090eb0 uses the mode size 0x101733cc): the F4.4 bug (decompile, 2026-12-07)
- F4.4 fix: both rects widened at cshell load (0,0,1067x600 and 0,100,1067x400); session 2: 5682 scenes all Hor+, 3277 of them letterbox bands, back to (0,0,1067,600) after the cutscene; play test: cutscene and the world after fine (log + play test, 2026-12-07)

## Draw distance (FarZ)
- WorldProperties FarZ 7500 on THJORGARD, terrain about 19000 x 20000 (wprops + wgeom, 2026-12-31)
- The map's Fog objects set their own FarZ over it: 4500 day, 6000 night on THJORGARD, 5000 in the city (day_night.md "Day
  and night fog") (wprops + autoexec.cfg, 2026-12-31)
- `0x48b8a8` | far distance of every camera (cvar FarZ), loaded at `0x40f34e` into SceneDesc +0xbc; ours raises it there
  (disassembly + run dayfog/night_far, 2026-12-31)
