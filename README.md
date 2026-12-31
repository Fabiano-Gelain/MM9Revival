# MM9Revival

MM9Revival is a graphics, gameplay and bug fix mod for **Might and Magic IX: Writ of Fate**.

The game was released unfinished in 2002, and New World Computing closed the next year along with 3DO. The goal is to
complete part of what was not delivered, without drastically changing the art style of the game.

Many effects use the game's own engine, like the water reflections and the lamp lights. Others, like the shadows and
the water waves, were created from scratch using a new Direct3D 11 renderer.

[Download 1.0.2](https://github.com/Fabiano-Gelain/MM9Revival/releases/latest)

[Screenshots](https://fabiano-gelain.github.io/MM9Revival/)

## Graphics

### Water

- Reflections of the scenery and characters on the water.
- Waves, and ripples when it rains.
- Transparent water in shallow places and fountains. Fountains were opaque in the original.

### Light and Shadow

- Sun shadows from characters, trees, objects and hills. They are weaker at night.
- Indoor shadows from the lamps, for characters and furniture.
- Sunlight on outdoor maps that had none.
- Softer light on characters.
- Fog that fades between day and night, with a warm haze at dawn and dusk.

### Image Quality

- Direct3D 11 renderer at the monitor's resolution.
- Widescreen, tested at 16:9 and 21:9. The HUD goes to the edges of the screen and menus stay 4:3.
- Cutscenes filling the width of the screen.
- Frame rate up to the monitor's refresh rate (tested at 180 Hz).
- MSAA 2x, 4x or 8x.
- Filtered or pixelated (point) textures.

## Gameplay

### Map

- Zoom with the mouse wheel, and drag to move. The map opens centered on the party.
- Fog of war: places you have not visited are hidden. It is saved with each save game.
- Flags in eight colors, with optional notes. Right click removes a flag.

### Loot Screen

- Right click an item to identify it, repair it or read its description.
- Unidentified items shown in green, like in the inventory. The original shows only the generic name.

### Saved Games

- No limit of ten saves. The list scrolls with the mouse wheel.
- Date and time of each save, with the newest first.

### Mouse and Intro

- Slower mouse look by default (the original is about four times faster). A speed set in the options is kept.
- Option to skip the intro movies.

## Original Bugs Fixed
- Crash at startup with some USB devices plugged in (it happened with a Logitech G533 headset dongle). Those devices
  are skipped.
- Crash when talking to some NPCs.
- Walls and rooms disappearing when you stand in a doorway.
- Game running too fast above 100 fps.
- Jerky mouse look above 60 fps.
- Dead monsters standing up and making their death sound again after loading a save.
- Torchlight giving no light. It now lights the area around the party.
- Characters and objects in dark places lit by lamps on the other side of a wall.
- Black fog at noon on some maps (it happened in Thjorgard). The game took 12 PM for night.
- Fog not changing from day to night while you play.
- Holes in the horizon when the sky is clear. The land is now drawn farther.
- Loot bags disappearing when you killed an enemy far away or walked off. They stay until you take the loot, and show
  up faster.

## Launcher

The launcher has the main options. The others are in `mm9revival\mm9revival.ini`, with comments.

## Install

Made for the English GOG version with the [TELP](https://telp.org/mm9/patches/ptchintro.html) 1.3 patch, on Windows 10
or 11. Other versions were not tested.

1. Download `MM9Revival-1.0.2.zip` from the
   [releases page](https://github.com/Fabiano-Gelain/MM9Revival/releases/latest).
2. Extract it into the game folder (where `lithtech.exe` is).
3. Run `MM9Revival.exe`.

**Update:** extract the new zip over the old one and run the launcher once. Settings are kept.

**Uninstall:** run `mm9revival\Uninstall.exe`. Saves past the original limit of ten go to `SaveGames\MM9Revival`,
because they crash the original game. They come back if you install the mod again.

**If the game crashes,** there will be a zip in `mm9revival\crash_reports`. Open an
[issue](https://github.com/Fabiano-Gelain/MM9Revival/issues), attach it and say what you were doing. The zip has part of
the game's memory, the log and the settings, and may show your Windows user name. Nothing is sent by itself.

## Credits

Might and Magic IX was made by New World Computing and published by 3DO. Thanks to the
[TELP](https://telp.org/mm9/patches/ptchintro.html) team for the 1.3 patch. The mod uses
[MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu. Other projects I looked at are in
[sources.md](docs/research/sources.md).

My code is under the [MIT license](LICENSE). The game and its art belong to their owners. Unofficial fan project.
