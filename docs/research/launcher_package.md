# Launcher and package (F6)

Meters: `tools/shader_cache.py info` (records and sources in a shader cache), log lines `render11: shader cache ... loaded`
and `render11: shader compiled ... ms` (cold compile per variant), `tools/deploy.ps1` (install/restore round trip in
`tests/run_tests.py`). Mockups: `re/captures/f6a_launcher` (not in git: game art), drawn by `launcher_mock8.py`.

Status: done (F6a research; F6b launcher, D481-D487; F6c install; F6d shaders).

## How the game is started
- GOG Galaxy's primary play task runs `lithtech.exe` with no arguments; other tasks: `mm9.exe` "Settings" (the stock 2002 launcher: Display, Advanced, 3D Sound), `dxcfg.exe` "DirectX Settings" (goggame-1207658978.info, 2026-12-20)
- Registry `HKLM\SOFTWARE\WOW6432Node\GOG.com\Games\1207658978`: `path` = game folder, `exe` = lithtech.exe, `ver` = 1.3 (reg read, 2026-12-20)
- Our code loads through `dinput.dll` in the game root (D19), so every start runs the mod: Galaxy, the GOG `.lnk` in the root, a direct shortcut, or a launcher (deploy.ps1 + our_layer.md, 2026-12-20)
- The user's desktop has "Might and Magic 9 (direto).lnk" -> lithtech.exe, working dir = game folder (D140; shortcut read, 2026-12-20)

## Game folder and Galaxy
- `goggame-galaxyFileList.ini` lists the game's files (d3d.ren F6, lithtech.exe F33, ddraw.dll F40); `dinput.dll` is not listed (file read, 2026-12-20)
- Galaxy "Verify / Repair" checks only listed files: it leaves our `dinput.dll` and `mm9revival\` alone (user session, 2026-12-31)
- The game folder grants BUILTIN\Users write/delete on this machine: install and settings need no administrator here (ACL read, 2026-12-20)
- ? Every GOG install sets that ACL (GOG installer behavior); a non-Galaxy install under Program Files may not: the launcher must report a failed write, not crash
- No stock `dinput.dll` exists in the game root: the game imports the system one (folder listing, 2026-12-20)

## Shaders at the first start
- Compiled shaders are cached in `mm9revival\shaders.bin`, key = entry|target|macros|source; bytes are DXBC (device independent), so a cache built on any machine is valid on any other (gpu.cpp compile, 2026-12-20)
- Game cache now: 27 records from 9 sources, ~1.8 MB after `prime` (shader_cache.py info, D404, 2026-12-20)
- Cold compile of the main pixel shader's 9 variants: 3.8 s wall, 12 s summed, after T2 (D407); the "~55 s first start" in the roadmap predates T2 (D405-D407, 2026-12-19)
- A variant missing from the cache is compiled when first drawn (one log line, ~100 ms for the geometry shader), not at start (log 2026-12-20)
- Every shader the renderer can ask for is listed in its sources (`list_*_shaders`, 31 shaders): the launcher, the package and the tests use that list; all 122 game logs and 1100+ run logs hold no vertex format outside it (grep, 2026-12-31)
- The WARP tests never ask for the world normal geometry shader (`gs_5_0`): a cache made from the tests lacked it, and every deploy dropped it (31 compiles in the logs) (2026-12-31)
- Whole list cold, on all cores: 10.8 s; nothing missing: 0.03 s; the bytes equal those of the tests' cache (MM9Revival.exe --shaders, 2026-12-31)
- A damaged shaders.bin is cut at the last whole record and completed (before, records appended after the damage were never read, so they compiled at every start) (run_tests, 2026-12-31)
- Real start with shaders.bin gone: launcher log 31 of 31 missing, compiled in 9406 ms; the game then loaded 31 and compiled 0 (user session, 2026-12-31)
- Options for D469 (no black screen): (a) ship a full `shaders.bin` built by the release from the tests + a sweep, nothing to compile; (b) launcher compiles the cache before starting the game, with the progress bar of the mockup; (c) both, (b) only for what (a) misses

## Reference launcher (U9Revival, R4: patterns only)
- Win32 + D3D11 + Dear ImGui window, layout in 96-dpi units times the monitor scale; edits single ini keys with WritePrivateProfileString so comments survive (src/launcher/main.cpp, 2026-12-20)
- Package = a zip extracted into the game folder; our files sit in a subfolder so the zip never overwrites a game file; the launcher installs the hook DLL on start (copy from the subfolder), renames an unknown DLL of the same name, never deletes one (install_renderer, 2026-12-20)
- The launcher lists missing files with the fix for each (check_install) and starts the game with CreateProcess in the game folder (main.cpp, 2026-12-20)

## Options shown (D467, D470-D475)
- Graphics: Display Mode (`Display`), Aspect Ratio (`Widescreen`), Anti-Aliasing (`MSAA`), Frame Rate Limit (`MaxFps`), V-Sync (`VSync`), Field of View (`FovScale`), Texture Filtering (`TextureFilter`), UI Filtering (`UiFilter`), HUD Layout (`HudEdges`), Menu Side Art (`SideArt`)
- Effects, each Default / Enhanced: Shadows (Shadows, PropShadows, FarShadows), Lighting (CharLight, LampPixel, LampMode, DarkModels), Water (WaterMirror, WaterWaves, WaterRain, WaterClear, WaterOpaque)
- Gameplay: Skip Intro Videos (`SkipIntro`), Map Zoom and Pan (`MapZoom`), Map Fog of War (`MapFog`), Right-Click Identify on Loot (`LootIdentify`), Center Cursor After Mouselook (`CenterCursor`)
- ini only: [Fixes] (Doorways, TextTables, HidGuard, EmulateHeapOff, CreationFaces), [Timing], PartyLight (D474), every tuning number, [Debug], [Meters]

## Launcher as built (F6b)
- `MM9Revival.exe` (src/launcher) composes the 800x600 page in software from the game's art at start: ART.REZ fonts MAINTEXTE128, MAINTEXTLIGHT128, NAMEFONTA-128, scrolls NOTEPAGEBG, NOTEPAGEDIVIDER; LOCALART.REZ MAINMENUBG (launcher_tests --shot, 2026-12-21)
- Shots equal mock v8 to a mean of 0.036 per channel; 103 px over 16, all on the title halo edge (Gaussian blur vs PIL's box blur) (run_tests launcher, 2026-12-21)
- Three pages plus art load in ~0.2 s; the static part (page, header, footer) is cached, so a hover redraw only composes rows (timing of --shot, 2026-12-21)
- `WaterOpaque=1` alone (WaterClear and WaterMirror off) still moves fountains and wells to the late blended draw (D356), so a missing-key ini reads Water = Custom; the shipped ini now holds the Enhanced water keys (D476, D487) (sun_view.cpp water_draw, 2026-12-21)
- Missing keys read as the game's own defaults (SkipIntro code default 0, the shipped ini 1); the launcher's reading of integer/boolean text = core::ini in 180 cases ("0x4", "on", " 1 ", "abc") (launcher_tests, 2026-12-21)
- A launcher that closes right after CreateProcess leaves the game behind other windows (the foreground passes to another app before the game's window exists); Play now waits up to 20 s for the game's visible window, hands it the foreground, then closes (user session, 2026-12-21)

## Install, uninstall, crash report (F6c, D592-D596)
- Zip (tools/package.py): MM9Revival.exe in the root; mm9revival\ holds dinput.dll, crashdump.exe, Uninstall.exe, mm9revival.default.ini, README.txt, LICENSES.txt; the zip overwrites no game file and no player ini (run_tests install group, 2026-12-31)
- The launcher's first start copies dinput.dll to the root (written whole beside it, then renamed); an unknown one becomes dinput_original.dll and comes back at uninstall; ours is known by the log format string in it (install.cpp, 2026-12-31)
- deploy.ps1 also copies dinput.dll into mm9revival\, or the launcher would put an older package copy over a new build (code, 2026-12-31)
- Galaxy's shortcuts target GalaxyClient.exe with `/command=runGame /gameId=1207658978` (Start menu .lnk read, 2026-12-31); this machine's desktop has none now, only the user's own to lithtech.exe
- First start in the real game folder: the launcher asked, made `MM9 Revival.lnk` on the desktop and the game ran from it (install.ini + log, 2026-12-31)
- Tests with 3 fake game folders (path outside the code page, another dinput.dll, Galaxy shortcut re-made twice): every game and desktop file as before after the uninstall (run_tests, 2026-12-31)
- Galaxy Verify / Repair (user session, 2026-12-31): dinput.dll and mm9revival\ left alone (same hash); it put its shortcut on the shared desktop, the launcher asked again and replaced it without administrator rights
- Started by our launcher the game is not started by Galaxy, and Galaxy does not count the hours played (user, 2026-12-31)
- ? On a machine where the shared desktop is protected: ours is made anyway and the launcher says so (not seen)
- Crash report: the dump helper waits for the game to end, then zips dump, log and ini into crash_reports\ and shows the message; newest 5 reports and small dumps kept; full-memory dumps never zipped or deleted (test host crash, 2026-12-31)
- Small dump in the world: 37.3 MB, 524 ms to write (2.4 MB at startup); GitHub takes attachments up to 25 MB, so the zip is deflated: 11.6 MB in 0.5 s, read back equal (user's game in a map, 2026-12-31)
- Reading a player's report: unzip, `tools/dmp.py`, names from dist\symbols\<version>_<stamp> with tools/symname.py; the stamp is in the log's first line

## Risks
- ? Water "Enhanced" turns on options whose ini default is still 0 ("until the water work is released"): Enhanced must set the approved F5.7g values, checked by an A/B on save Water
- ? The ini written by the launcher and the one shipped must stay one file: the launcher edits keys in place, the package ships defaults only when the user's file is missing (P9)

## Play through Galaxy (F6c2)
- Galaxy drops a session under one minute ("Skipping storing game session as it was too short"); a 4 min 46 s one raised its count from 140 to 144 min and set the date (GalaxyClient.log + galaxy-2.0.db, 2026-12-31)
- Galaxy tracks the lithtech.exe it started, with our dinput.dll in place; also our crashdump.exe (GalaxyClient.log, 2026-12-31)
- The two sessions before came from Galaxy's own Play button (`play_button_clicked`, no launcher.log) (2026-12-31)
- Our Play proven: runGame ok, game process after 1.1 s, window after 2.1 s handed over and in front; Galaxy stored 1 minute, 144 -> 145 (launcher.log + GalaxyClient.log + galaxy-2.0.db, 2026-12-31)
