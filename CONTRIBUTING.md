# Building and code

## Building

You need Visual Studio 2022 (Build Tools are enough) with the C++ tools and CMake, and Python 3 for the tests. The
first configure downloads [MinHook](https://github.com/TsudaKageyu/minhook).

```
cmake --preset x86
cmake --build --preset x86-release
```

The build has to be 32-bit, like the game.

`py -3 tools/package.py` makes the zip in `dist`. `tools\deploy.ps1` copies the build straight into the game folder, and
`tools\deploy.ps1 -Restore` takes it out.

## How it works

The game imports `dinput.dll`, so a DLL with that name in the game folder is loaded at startup. It passes the DirectInput
calls on to Windows and installs the patches in memory. The game's files are not modified.

The original renderer (`d3d.ren`) still runs, but its DirectDraw 7 and Direct3D 7 calls go to a layer that draws with
Direct3D 11.

| Folder | Contents |
|---|---|
| `src/core` | Hooks, logging, crash handling and math, nothing specific to this game |
| `src/ddraw11` | DirectDraw 7 / Direct3D 7 on Direct3D 11 |
| `src/game` | Patches and features for MM9 |
| `tests` | Automatic tests, run without the game: `py -3 tests/run_tests.py` |
| `tools` | Build and deploy scripts, file format readers, capture and comparison tools |
| `docs` | Development notes |

In the notes, [docs/research](docs/research/README.md) has what I found out about the engine and the file formats,
[ROADMAP.md](docs/ROADMAP.md) what is done and what comes next, and [DECISIONS.md](docs/DECISIONS.md) why things are the
way they are. They are working notes, so expect addresses and abbreviations.
