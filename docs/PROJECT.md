# Project

Paths, commands and references used by the build, the tests and the tools. `tools/check.ps1` reads the "Game terms" line.

Status: released
Type: pc-mod
Goal: MM9 starts on modern Windows; new renderer with filtered/point textures, MSAA, true widescreen (portraits at the sides, centered menus with side art); then light effects that can be switched off (shadows, dynamic light, water reflection).
Game: Might and Magic 9: Writ of Fate / GOG build 52538543089692375, mm9.exe 1.2 + TELP 1.3 patch, English / PC (Windows, 32-bit) / `C:\Program Files\GOG Galaxy\Games\Might and Magic 9`
Prefix: mm9r
Game terms: Might and Magic, Might & Magic, MM9, MMIX, Writ of Fate, Chedian, lithtech.exe, mm9.exe, cshell.dll, object.lto, d3d.ren, TELP, New World Computing, 3DO

## Paths
- Game: `C:\Program Files\GOG Galaxy\Games\Might and Magic 9` (entry: `lithtech.exe`; renderer: `d3d.ren`; game code: `data\cshell.dll`, `data\object.lto`)
- Tools: `D:\Tools` (`ghidra\ghidra_12.2_PUBLIC`, GhidraMCP, x64dbg, `apitrace\apitrace-14.0-win32`, PresentMon, HBAOPlus, XeGTAO)
- Reference project (patterns only): `D:\Projetos\U9Revival`
- CMake: `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe` (VS 2022 BuildTools)
- Python: `py -3`

## Build and test
- `powershell -NoProfile -ExecutionPolicy Bypass -File tools\check.ps1 [-Deploy]`: build (preset x86-release) + `tests/run_tests.py` + static checks (game terms, raw MinHook, sources in CMake); `-Deploy` copies into the game
- Tests only: `py -3 tests/run_tests.py` (quick: core, proxy host, crash + dump, triage, deploy round trip)
- Deploy / restore: `tools\deploy.ps1` / `tools\deploy.ps1 -Restore [-Purge]`; game root gets only `dinput.dll`, the rest goes to `mm9revival\`

## Triage
- `py -3 tools/triage.py [--prev]` reads `<game>\mm9revival\mm9revival.log` (+ dumps through `tools/dmp.py`); exit 1 = needs attention

## Test profile
- `[Debug] TestProfile=1` in `<game>\mm9revival\mm9revival.ini` (D21); per-meter override `[Meters] <name>=0|1`

## Acceptance sessions
Run by the user before a release.

| Place | Check |
|---|---|
| Clean game folder | Zip extracted, launcher starts, Play opens the game, first start shows no error |
| Save Copa | Still camera: tree trunks and crowns do not flicker (F5.6b2f) |
| Save AguaOceano | Characters show in the reflection (F5.7d2b); no light line around rails over water (F5.7d2c); sea bottom not black (F5.7b2c) |
| Dragheim, any save | Walls and floor look right while walking, no frame drops (F5.6h) |
| Any town | Talk to 10 different NPCs, no crash (F2.6) |
| Any map | No white line at the edges of the picture (F3.5b) |
| Save AguaFonte | Fountain bottom visible (F5.7b2b) |
| Save Chasm Dead | Stand in doorways and turn: rooms do not vanish (F5.8) |
| Save LowFPS | Turn around: no frame drops (F5.5ib5a) |
| Save Site1 | Far rock has no stripes (F5.6k) |
| Frosgard | Ice rocks look right in the sun (F5.6k, never seen in the game) |
| Save Loot | Chest item in green; right click with character 4 identifies it |
| Map screen | Zoom, drag, fog, add and remove a flag; still there after save and load |
| New save | Save with the mod, remove the mod, load it in the stock game |

## References
- Original renderer: `d3d.ren` (exports `RenderDLLSetup`, `GetSupportedModes`, `FreeModeList`; imports DDRAW)
- GOG wrapper: `ddraw.dll` 1.0.0.6430 (imports d3d9.dll), settings `dxcfg.ini`
- Community sources: `docs/research/sources.md`
