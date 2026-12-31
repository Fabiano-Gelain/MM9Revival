# World loading

Meters: `stall` (`load:` lines, `server_load`/`client_load` counters in stalled frames).

Status: partial (F2.2a: world-load entry points; F0.5: world files).

## World load entry points (lithtech.exe)
- `0x45ca61` | server world load (thiscall, 3 args, ret 0xc; arg1 = world name); calls CServerMgr::LoadWorld 0x45c059 and logs "Loaded world %s" (decompile + disassembly, 2026-12-04)
- `0x411402` | CClientShell::DoLoadWorld (thiscall, 2 dword args, ret 8; Ghidra shows one float: wrong); called from 0x45ee46 (disassembly, 2026-12-04)
- `0x40ce90` | renderer attached: takes g_Render 0x49dd40 (cdecl, 1 arg) after every renderer Init, stores it at 0x494a6c, re-optimizes listed surfaces (decompile, 2026-12-04)

## World files
- WORLDS.REZ: 45 worlds as `<NAME>.DAT` (0.5-9.4 MB each), first dword 66 (world version) then two offsets; 8 `.ED` editor files (rez.py, 2026-12-04)
- A world is loaded whole on travel (no streaming inside a world): server + client load ~4 s for a save (stall meter, F2.2a)
