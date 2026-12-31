# MM9Revival

MM9Revival is a graphics, gameplay and bug fix mod for **Might and Magic IX: Writ of Fate**.

The game was released unfinished in 2002, and New World Computing closed the next year along with 3DO. The goal is to
complete part of what was not delivered, without drastically changing the art style of the game.

Many effects use the game's own engine, like the water reflections and the lamp lights. Others, like the shadows and
the water waves, were created from scratch using a new Direct3D 11 renderer.

Download: [releases page](https://github.com/Fabiano-Gelain/MM9Revival/releases/latest). Screenshots:
[site](https://fabiano-gelain.github.io/MM9Revival/).

## Features

### Graphics

**Water**
- Reflections of the scenery and characters on the water.
- Waves, and ripples when it rains.
- Transparent water in shallow places and fountains. Fountains were opaque in the original.

**Light and Shadow**
- Sun shadows from characters, trees, objects and hills. They are weaker at night.
- Indoor shadows from the lamps, for characters and furniture.
- Sunlight on outdoor maps that had none.
- Softer light on characters.

**Image Quality**
- Direct3D 11 renderer at the monitor's resolution.
- Widescreen, tested at 16:9 and 21:9. The HUD goes to the edges of the screen and menus stay 4:3.
- Cutscenes filling the width of the screen.
- Frame rate up to the monitor's refresh rate (tested at 180 Hz).
- MSAA 2x, 4x or 8x.
- Filtered or pixelated (point) textures.

### Gameplay

**Map**
- Zoom with the mouse wheel, and drag to move. The map opens centered on the party.
- Fog of war: places you have not visited are hidden. It is saved with each save game.
- Flags in eight colors, with optional notes. Right click removes a flag.

**Loot Screen**
- Right click an item to identify it, repair it or read its description.
- Unidentified items shown in green, like in the inventory. The original shows only the generic name.

**Saved Games**
- No limit of ten saves. The list scrolls with the mouse wheel.
- Date and time of each save, with the newest first.

**Mouse and Intro**
- Slower mouse look by default (the original is about four times faster). A speed set in the options is kept.
- Option to skip the intro movies.

### Original Bugs Fixed
- Crash at startup with some USB devices plugged in (it happened with a Logitech G533 headset dongle). Those devices
  are skipped.
- Crash when talking to some NPCs.
- Walls and rooms disappearing when you stand in a doorway.
- Game running too fast above 100 fps.
- Jerky mouse look above 60 fps.
- Dead monsters standing up and making their death sound again after loading a save.
- Torchlight giving no light. It now lights the area around the party.
- Characters and objects in dark places lit by lamps on the other side of a wall.

## Requirements

- The English GOG version of the game with the [TELP](https://telp.org/mm9/patches/ptchintro.html) 1.3 patch. Other
  versions are untested. The mod checks the game code before patching it and skips what does not match.
- Windows 10 or 11 and a graphics card with Direct3D 11.

## Building

You need Visual Studio 2022 (Build Tools are enough) with the C++ tools and CMake, and Python 3 for the tests. The
first configure downloads [MinHook](https://github.com/TsudaKageyu/minhook).

```
cmake --preset x86
cmake --build --preset x86-release
```

The build has to be 32-bit, like the game.

## Installing

Close the game, extract `MM9Revival-<version>.zip` (from the releases page, or made in `dist` by
`py -3 tools/package.py`) into the game folder (the one with `lithtech.exe`) and start
`MM9Revival.exe`. The launcher puts `dinput.dll` next to `lithtech.exe` and offers a desktop shortcut. If another
`dinput.dll` was there, it is kept as `dinput_original.dll`. Everything else stays in the `mm9revival` folder.

To update, extract the new zip over the old one and start the launcher once. Your settings are kept.

To remove the mod, start `mm9revival\Uninstall.exe`. It asks whether your settings, map flags, map fog and screenshots
should go too. No saved game is deleted, but the original game only has room for ten saves and crashes with more: the
others go to `SaveGames\MM9Revival` and come back if you install the mod again.

For development, `tools\deploy.ps1` copies the build straight into the game folder, and `tools\deploy.ps1 -Restore`
takes it out.

## Settings

The launcher (`MM9Revival.exe`) has the usual options. All of them are in `mm9revival\mm9revival.ini` in the game folder. Each option has a comment. The ones you are most likely to change:

| Option | Section | Values |
|---|---|---|
| `Backend` | Render | `revival` (the new Direct3D 11 renderer), or `gog` for the DirectDraw wrapper that comes with the GOG version |
| `MSAA` | Render | `0`, `2`, `4` (default), `8`; add the line if it is missing |
| `TextureFilter` | Render | `filtered` or `point` |
| `Widescreen` | Render | `auto`, `off`, or an aspect such as `21:9` |
| `Shadows` | Render | `1` or `0` |
| `WaterClear`, `WaterMirror` | Render | `0` turns off water transparency and reflection |
| `MaxFps` | Timing | `auto` or a number |
| `SkipIntro` | Game | `1` skips the intro movies |

With NumLock on, `Num1` shows the FPS counter and `Num8` saves a screenshot in `mm9revival\shots`. `TestKeys=1` in the
`Debug` section adds the keys used in development to switch effects while playing.

## Problems

If the game crashes, a zip with a crash report is saved in `mm9revival\crash_reports` and a message says so. Please open
an issue, attach the zip and say what you were doing. It holds part of the game's memory, the mod's log and its
settings; folder paths in it may show your Windows user name. Nothing is sent by itself.

If something looks wrong, attach `mm9revival\mm9revival.log`: it says what was loaded and what failed. Setting `Backend=gog` is a quick way to tell whether the new renderer is
the cause.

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

## Credits

Might and Magic IX was made by New World Computing and published by 3DO. The TELP team made the community patch this
mod builds on. The mod uses MinHook by Tsuda Kageyu. Other projects I looked at are listed in
[sources.md](docs/research/sources.md).

The mod's code is under the [MIT license](LICENSE). The game and its art belong to their owners.

This is an unofficial fan project.
