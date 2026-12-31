# Files and formats

Meters: `tools/rez.py` (list, summary, dtx, pcx, extract of any REZ); `stall_detail` (`read_file` time on the
render thread).

Status: partial (F0.5: REZ layout, contents per archive, DTX/PCX headers; models and world files not parsed).

## Archives
- `rez.txt` lists the 14 REZ files the engine mounts: art, localart, clientfx, data, models, rude, scripts, skins, sounds, sprites, spritetextures, textures, voices, worlds (file, 2026-12-04)
- REZ header = "RezMgr Version 1" (Monolith): 2+60+2+60+2+1 text bytes, 10 dwords (version 1, root dir pos/size/time, next write pos, time, 4 "largest" sizes), byte IsSorted (bytes of DATA.REZ, 2026-12-04)
- REZ directory block = entries: dword kind (1 dir, 0 resource), pos, size, time; dir adds name; resource adds id, 4-byte type (extension reversed), key count, name, comment, keys (rez.py reads all 14 files, 2026-12-04)
- Some entries have size 0 and no type (e.g. WORLDS/DIRTYPEWORLDS, SCRIPTS/SUNTEMPLEBUTTONS) (rez.py list, 2026-12-04)

## Contents (rez.py summary, 2026-12-04)
- ART.REZ: 2666 PCX + 30 TXT (77 MB): fonts, HUD, interface screens, inventory icons, NPC/PC portraits, spells
- LOCALART.REZ: 82 PCX + 2 TXT (16 MB): language-dependent screens (main menu, pause, options, loading, character, merchant)
- TEXTURES.REZ 1787 DTX (89 MB); SKINS.REZ 895 DTX (129 MB); SPRITETEXTURES.REZ 821 DTX (51 MB)
- MODELS.REZ 847 ABC (81 MB); WORLDS.REZ 45 DAT (190 MB) + 8 ED; SPRITES.REZ 133 SPR
- SOUNDS.REZ 2002 WAV; VOICES.REZ 1819 WAV; SCRIPTS.REZ 715 SCR + 87 INC + 1 CSV; DATA.REZ 33 TXT + 24 CSV; CLIENTFX.REZ 1 FXF + 1 FCF; RUDE.REZ 441 RUDE

## 2D art (PCX)
- All PCX are 8-bit (1 or 3 planes); every full-screen background is exactly 800x600; no art wider than 800 for screens (rez.py pcx, 2026-12-04)
- 800x600 backgrounds: LOCALART main menu, pause, options, loading, notes, map, character (inventory/stats/skills/spells/quickref), create character, bank, merchant, win; ART town portal, beacon, note page, save/load, party order, rest (rez.py pcx, 2026-12-04)
- Options sub-pages 550x600 (ART/INTERFACESCREENS/OPTIONSSCREEN/OPTIONS*BG); pause side bar 250x600; animated buttons as 2090x100 strips (rez.py pcx, 2026-12-04)
- Background family (a), map in a parchment frame (main menu, pause, options, loading, save/load): 16-px edge columns nearly uniform, color std ~9 (edge statistics + contact sheet, 2026-12-04)
- Background family (b), parchment pages on a wooden table (character, merchant, rest, beacon, portal, party order): wood at the right edge, std 35-55 (edge statistics + contact sheet, 2026-12-04)
- ART/GAMESETUPCOORDS.TXT, LOCALART MAINMENUCOORDS.TXT, PAUSEMENUCOORDS.TXT: screen coordinate files (rez.py list, 2026-12-04)

## Textures (DTX, LithTech)
- Header: dword res type, int version, word width, height, mip count, light flag, dword flags, user flags, then extra bytes; extra[2] = pixel format (rez.py dtx, 2026-12-04)
- All textures version -5 (one -4), 4 mips (rez.py dtx, 2026-12-04)
- Format codes from data sizes (128x128, 4 mips, 164-byte header): 3 = 32-bit, 4 = DXT1, 6 = DXT5 (file size arithmetic, 2026-12-04)
- ? Format 0 = 8-bit palettized (SKINS 87, SPRITETEXTURES 251; size not checked)
- TEXTURES: 1382 DXT1, 269 32-bit, 134 DXT5; sizes mostly 128x128 (1231) and 256x256 (341); largest side 512 (TEXTURES, SKINS), 256 (SPRITETEXTURES) (rez.py dtx, 2026-12-04)
- SKINS: 784 32-bit, 87 format 0; SPRITETEXTURES: 470 32-bit, 251 format 0, 100 DXT5 (rez.py dtx, 2026-12-04)

## Worlds, models, scripts (light pass)
- WORLDS/*.DAT: first dword 66 (world version), then two file offsets (rez.py, 2026-12-04)
- WORLDS/*.ED: 8 editor files shipped (rez.py, 2026-12-04)
- SCRIPTS/*.SCR: plain-text scripts with `#include *.inc`, labels (`:Main`) and event hooks (`OnPostStartWorld`, `OnPostMiniSaveLoad`) (extracted sample, 2026-12-04)
- scompile.exe in the game root (script compiler) (file, 2026-12-04)
