# Binaries

Subsystem: executables and DLLs of the GOG copy. Meters: SHA-1 hashes, PE header dump (py script).

## Executables and engine DLLs (SHA-1, size, FileVersion, PE TimeDateStamp)
- lithtech.exe | 647168 | 8882DA2F58F694ABE08E89270A288B6339F6F259 | 1.0 | ts 0x3c7bfcd1 (SHA-1, 2026-12-03)
- mm9.exe (GOG "Settings" launcher task) | 1445888 | 915607095353F1DE5476646FFA1853DBEBFC25CA | 1.2 (SHA-1, 2026-12-03)
- d3d.ren | 679936 | 8B4523558BD34DC74DFA6135C0E77DCCFD3A6115 | 1.0 | ts 0x3c56eb22 (SHA-1, 2026-12-03)
- ddraw.dll (GOG) | 1540096 | 50E646C2AE0BEA04EBF8EB35B38CC87534855E33 | 1.0.0.6430 | ts 0x5d336c00 (SHA-1, 2026-12-03)
- GOG ddraw.dll was overwritten by a tool run, restored with GOG Galaxy repair: SHA1 matches the hash above; TELP .REZ hashes unchanged after the repair (sha1sum, 2026-12-05)
- dxcfg.exe (GOG) | 339968 | 59830A58352C17C7EB0ABF4A0F9A560888358A57 | 1.00 (SHA-1, 2026-12-03)
- data\cshell.dll | 970752 | A450CDE2373EE0059244D6A1169D58DF27D92649 | ts 0x3c99261b (SHA-1, 2026-12-03)
- data\object.lto | 2158592 | 9A42ACABA5446631C60CDBFBD9DC2B29104E8C72 | ts 0x3c99269f (SHA-1, 2026-12-03)
- MSS32.DLL | 352256 | 6BD26BFB8BBD7B95D80D18CE47DB71032E98B9D0 | 6.0f (Miles) (SHA-1, 2026-12-03)
- BINKW32.DLL | 291328 | 083207D82E534B260B398A4182466B42F2F21831 | 1.0w (SHA-1, 2026-12-03)

## Data archives (SHA-1)
- data\ART.REZ 6A946235A5B136C60E2C0A58A829B00438E7FE22; LOCALART.REZ E4A36109480EB4DCA28D9D23E299E09C231E6DEB (SHA-1, 2026-12-03)
- data\TEXTURES.REZ 8078220C0B10E6CE8F3811863E792FC59F80656D; WORLDS.REZ 1A9FE37307CF35A2908FB80F03E618C5EC97AD60 (SHA-1, 2026-12-03)
- data\MODELS.REZ 9C7AE11E11FD07BBC838F2FD6DC8C03D7C5E3464; SKINS.REZ 51B1C4AF66FF89F3C91E1BDF36A09C69302BB55B (SHA-1, 2026-12-03)
- data\SCRIPTS.REZ DAF8BB98B7990D6A7B4BEC7D8B2BDA375E577381; DATA.REZ 575D35B4BBF6F14B6AD761A41CA3171781B2FA3F (SHA-1, 2026-12-03)
- TELP 1.3 updated ART, SCRIPTS, WORLDS, LOCALART, RUDE, DATA .REZ (PatchWise.log, 2026-12-03)

## PE facts
- All five main binaries are 32-bit x86 (machine 0x14c), DllCharacteristics 0 (no ASLR, no DEP flag), not large-address-aware (PE dump, 2026-12-03)
- lithtech.exe: image base 0x400000, sections .text .rdata .data .rsrc, no .reloc (PE dump, 2026-12-03)
- lithtech.exe imports WINMM, DPLAYX, DINPUT, KERNEL32, USER32, GDI32, ole32, mss32, WSOCK32 (PE dump, 2026-12-03)
- d3d.ren: base 0x10000000, has .reloc; exports RenderDLLSetup, GetSupportedModes, FreeModeList; imports DDRAW, WINMM, KERNEL32, USER32 (PE dump, 2026-12-03)
- ddraw.dll (GOG): exports the standard DirectDraw entry points; imports d3d9.dll (it translates DirectDraw/D3D7 to D3D9) (PE dump, 2026-12-03)
- data\cshell.dll exports GetClientShellFunctions, GetClientShellVersion, SetInstanceHandle (PE dump, 2026-12-03)
- data\object.lto exports GetServerShellFunctions, GetServerShellVersion, ObjectDLLSetup, SetInstanceHandle (PE dump, 2026-12-03)
- ? No packer seen (normal section names); protection not checked yet (PE dump, 2026-12-03)
- lithtech.exe has an RT_MANIFEST: dpiAware True/PM, dpiAwareness PerMonitor (resource dump, 2026-12-03)

## Configuration
- autoexec.cfg selects the renderer: `"renderdll" "d3d.ren"`, `"ScreenWidth" "800"`, `"ScreenHeight" "600"`, `"screendepth" "32"` (file read, 2026-12-03)
- GOG play task runs lithtech.exe; "Settings" task runs mm9.exe; "DirectX Settings" runs dxcfg.exe (goggame-1207658978.info, 2026-12-03)
- dxcfg.ini: display=desktop, presentation=fullscreen, aspect=enabled, scaling=fit, vsync=enabled, anisotropic=enabled, antialiasing=application (file read, 2026-12-03)
