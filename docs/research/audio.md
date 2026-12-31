# Audio and movies

Meters: `sound` (F5.9: engine sound instances, loops, kills, Miles samples; DIAGNOSTICS.md).

Status: partial (F0.5: APIs, files, who loads what; timing coupling not measured).

## Sound (Miles Sound System 6.0f)
- lithtech.exe imports 84 mss32.dll functions: 2D samples, 3D samples with providers, streams, EAX via provider attributes, ADPCM/ASI decode (imports, 2026-12-04)
- cshell.dll, object.lto and d3d.ren import no mss32 functions: all sound goes through the engine (imports, 2026-12-04)
- mm9.exe (launcher) imports 9 mss32 functions (imports, 2026-12-04)
- 3D providers in the game root: MSSDS3DH/MSSDS3DS/Mssdx7sh/sl/sn (DirectSound3D), MSSEAX/Msseax2 (EAX), MSSRSX, MSSFAST, MSSDOLBY (files, 2026-12-04)
- EaxMan.dll loaded by name ("EaxManagerCreate"); console var EaxEnable (strings, 2026-12-04)
- Sound effects: SOUNDS.REZ 2002 WAV (160 MB); voices: VOICES.REZ 1819 WAV (169 MB) (rez.py summary, 2026-12-04)

## Music
- 17 MP3 files in `music\` (MM9-Song01..17), names hard-coded in cshell.dll (0x100d881c..); played as Miles streams (AIL_open_stream; MP3DEC.ASI decoder) (strings + imports, 2026-12-04)
- Battle music: `Sounds\Battle Music\battleintro/loop/outro.wav` (cshell + object.lto strings, 2026-12-04)
- cshell MusicMan.cpp; console vars MusicEnable, MusicVolume, UseMP3; "Disable Music" option (strings, 2026-12-04)
- lithtech.exe "MusicDLLSetup" + Imusic25.dll/IMA.DLL (DirectMusic-style interactive music driver) and cdaudio.dll exist; ? unused by MM9 (MP3 path used)

## Movies (Bink)
- Movies: `Movies\` 3DOLogo, Intro, LoseGame, New World Logo, shipwreck (.bik); paths in cshell.dll (files + strings, 2026-12-04)
- BINKW32.DLL loaded at run time by lithtech.exe BinkVideoMgr::Init (LoadLibrary + GetProcAddress of BinkOpen/DoFrame/CopyToBuffer/Wait/OpenMiles...); a Smacker path (smackw32.dll) exists too (decompile 0x401... + strings, 2026-12-04)
- Bink sound goes through Miles (BinkOpenMiles / BinkSetSoundSystem) (decompile, 2026-12-04)
- `0x401fde` | BinkVideoInst::UpdateOnScreen | gets "BACKBUFFER" from the renderer (RenderStruct+0xb8 GetHook), Locks it (DDraw7 surface vtbl +0x64), BinkCopyToBuffer into it, Unlocks (+0x80): a new renderer must hand out a lockable back buffer or replace this path (decompile, 2026-12-04)
- BinkVideoInst::InitTexture/UpdateTextureVideo: a video-to-texture path also exists (strings, 2026-12-04)

## Timing coupling
- ? Sound mixing runs on Miles' own timer (MSS32 imports timeGetTime/waveOut); the engine only starts, stops and positions samples per frame (not traced)
- Save Sewer (world BeetHoven): the "stuck" repeating sound is `SOUNDS\ANIMSOUNDS\FLYINGICKY\FLAP.WAV` (0.36 s), an
  animation-key sound played by cshell.dll+7f331 through lithtech.exe+65c17, not a loop: 8 flyingicky.abc objects
  that never move flap in sync, one start each every ~0.52-0.55 s (~16 starts/s); 4 of them hang 360 units under the
  player's floor within ~600 units (ids 715-718, y -320, player y 38); no orphan sample, every loop stopped (sound
  meter, play test + runs `re/captures/ab/f59_sewer_ours`, `f59_sewer_stock`, 2026-12-12)
- Stock behaviour: GOG renderer + stock timing (MinStep 0.01, AnimCarry 0, Clock tgt, 60 fps, FullDetail 0) gives the
  same 8 emitters at the same rate (480 starts in 30 s vs 160 in 10 s ours); no community report found (GOG forum,
  ModDB; TELP page unreachable) (runs f59_sewer_*, 2026-12-12)
- `0x46523f` | client sound manager (client +0x7c0) create instance: thiscall (PlaySoundInfo*, file ref*, time); live
  array +0x324, count +0xb24 (max 0x200); instance +4 type (0 local, 1 ambient, 2 3D), +8 buffer, +0x10 flags (4 =
  loop), +0x44 2D sample, +0x48 3D sample, +0x4c stream; file ref +0x18 type (4 sound), +0x1c name (decompile,
  2026-12-12)
- `0x4626fe` | play: a loop instance gets Miles loop count 0 (forever) and a loop block; `0x4629cd` ends a loop (loop
  count 1); `0x46200c` stops; `0x46493b` kills (decompile, 2026-12-12)
- `0x45fc2c` | server sound message on the client: plays through `0x40e827` (file id -> file ref, then 0x46523f),
  kills (0x46493b) or ends the loop (flag 0x20, 0x4629cd): looping sounds are started and stopped by the server game
  code (object.lto) (decompile, 2026-12-12)
