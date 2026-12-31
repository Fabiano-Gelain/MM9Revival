# Sources

Subsystem: community work, references and tools. Meters: none (web research 2026-12-03). "search-only" = seen in
search results, page not opened.

## Startup crash (DINPUT)
- https://msdl.microsoft.com/download/symbols — Microsoft public symbol server; dinput.pdb and dinput8.pdb named the crash functions (tool, 2026-12-03)
- https://gog.com/forum/might_and_magic_series/mm9_doesnt_start_under_windows_10/page1 — same symptom (small window, DINPUT.dll); wireless/USB headsets as trigger; dinputto8 fixed it (forum, 2026-12-03)
- https://github.com/elishacloud/dinputto8 — zlib; DirectInput 1-7 -> 8 as dinput.dll; reference for an input shim (repo, 2026-12-03)
- https://www.gog.com/forum/might_and_magic_series/might_magic_ix_fixes_all_in_one_place — fix list: dinputto8, InputRate 60, dgVoodoo2/dxwrapper for black night/water, dsoal for EAX (forum, 2026-12-03)

## GOG wrapper
- https://gog.com/forum/general/gog_directx_wrapper_is_amazing/page1 — GOG's own DirectX 1-7 wrapper; origin not stated (forum, 2026-12-03)

## Widescreen, FOV, HUD
- https://github.com/alphayellow1/AlphaYellowWidescreenFixes — MightandMagic9FOVFix.cpp: FOV/aspect memory patches, address reference (search-only, 2026-12-03)
- https://www.gamepressure.com/download/might-and-magic-ix-writ-of-fate-widescreen-fov-fix-v11-mod/zf14fca — Widescreen & FOV Fix v1.1 for GOG; says the engine crops wider than 4:3 (page, 2026-12-03)
- https://community.pcgamingwiki.com/files/file/6-might-and-magic-ix-fullscreen-fixes — fullscreen fix: border and low FPS on Windows 8+ (search-only, 2026-12-03)
- https://www.gamepressure.com/download/might-and-magic-ix-writ-of-fate-mm9-ui-hud-fix-v9112026-mod/z915919 — "M&M9 UI & HUD Fix", claims hi-res widescreen UI (search-only, 2026-12-03)
- https://celestialheavens.com/forum/topic?p=392392 — widescreen/FOV discussion (search-only, 2026-12-03)
- https://www.pcgamingwiki.com/wiki/Might_and_Magic_IX — returned 403; read manually later (2026-12-03)

## Engine and renderer prior art
- https://github.com/Five-Damned-Dollarz/LithTech-1-Renderer — prototype replacement LithTech 1 renderer (D, Vulkan); reverses the renderer interface (source/renderer_interface.d) (repo, 2026-12-03)
- https://github.com/haekb/LithFix — proxy CShell.dll (loads renamed original); mouse/frame limiter for NOLF, Shogo, AVP2 (repo, 2026-12-03)
- https://github.com/rohit-n/lithtech — GPL Jupiter EX source (much newer engine); design reference only (repo, 2026-12-03)
- https://www.moddb.com/games/blood-2-the-chosen/downloads/blood-2-source-code — Blood 2 / Shogo game-code source; engine never released (search-only, 2026-12-03)
- ? Engine version: Wikipedia says LithTech 1.5, the FOV fix page says 2.0; unresolved (2026-12-03)

## Formats and tools
- https://github.com/no-lith/RezExtract — REZ extractor + DTX conversion; MM9 not confirmed (repo, 2026-12-03)
- https://www.moddb.com/games/might-and-magic-9/downloads/mmix-tools — "MMIX tools"; contents unknown (403, 2026-12-03)
- https://haekb.itch.io/lithtools — DTX/ABC viewer (search-only, 2026-12-03)
- https://new.tcrf.net/Proto:Might_and_Magic_IX:_Writ_of_Fate — prototype with unpacked resources (search-only, 2026-12-03)
- Community: https://celestialheavens.com, https://www.moddb.com/games/might-and-magic-9, https://telp.org/mm9/patches/ptchintro.html
- No MM9 decompilation or RE project found (web search, 2026-12-03)

## Local tools (D:\Tools)
- ghidra_12.2_PUBLIC + GhidraMCP, x64dbg, apitrace, PresentMon, HBAOPlus, XeGTAO (dir listing, 2026-12-03)

## Renderer interface references (used in F0.3)
- https://github.com/Five-Damned-Dollarz/LithTech-1-Renderer/blob/HEAD/source/renderer_interface.d — LT 1.0/1.5 RenderStruct; same slot order as MM9 (Init..ReadConsoleVariables) but MM9 offsets differ (repo read, 2026-12-03)
- https://github.com/rohit-n/lithtech/blob/HEAD/runtime/shared/src/sys/win/renderstruct.h — Jupiter RenderStruct: LTRENDER_VERSION 3421 as in MM9; RMode and texture-format slots match MM9, later slots do not (repo read, 2026-12-03)
- GOG forum, MM9 cannot create other characters (portrait click does nothing; keys 1-4): https://www.gog.com/forum/might_and_magic_series/problem_mm9_cannot_create_other_characters (2026-12-06)
- GOG forum, MM IX fixes all in one place (party members: keys 1-4): https://www.gog.com/forum/might_and_magic_series/might_magic_ix_fixes_all_in_one_place (2026-12-06)
- https://github.com/rohit-n/lithtech `runtime/render_a/src/sys/d3d` — later LithTech D3D renderer, same model-light cvars as MM9: setupmodel.cpp (model light list), drawmodelshadows.cpp, drawpolygrid.cpp (water), rendererconsolevars.h; working reference for F5 (repo read, 2026-12-06)
- Same repo `NOLF/ClientShellDLL/FolderAdvDisplay.cpp`: NOLF1's shadow option writes ModelShadowProj (0/1) from the menu (repo read, 2026-12-06)
- https://github.com/rohit-n/lithtech branch linux-x86_64 `tools/PreProcessor/LightMapMaker.cpp`, `LightingBSP.cpp`: later LithTech light baker, candidate reference for the MM9 bake; facts in world_light.md (F5.6f, web-fetch report, 2026-12-12)
