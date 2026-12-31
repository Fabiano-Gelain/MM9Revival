# Functions we call or hook

Subsystem: every function our code calls or hooks, with its convention. Meters: `tools/ctx.py`, `tools/pdbsyms.py`.

Status: partial (input only, F0.2).

## lithtech.exe (image base 0x400000, no relocations)
- `0x46dc60` | DirectInputCreateA import thunk (jmp [0x482000]) | stdcall, 4 args; called from 0x430701 and 0x430718 (disassembly, 2026-12-03)
- `0x4306da` | input Init | cdecl, 1 arg (hInstance-like value stored at 0x49d04c); returns 1 on success (disassembly, 2026-12-03)
- `0x4306da` | hooked (F1): observer detour `input_init (observer)`, expected bytes `56 E8 CA 9C FF FF BE 58 D0 49 00`; logs that our code runs first (src/game/game.cpp, 2026-12-04)
- `0x4309e8` | input EnableDevice | cdecl, (name, out-node); called from 0x432697 (disassembly, 2026-12-03)
- `0x45bd2c` | CServerMgr::Update | thiscall (flags, float client time), ret 8; hooked by the `pace` meter, expected bytes `55 8B EC 51 51 56 57 8B F1`; reads this+0x6d4 (server time) before/after (src/game/pace_meter.cpp, 2026-12-04)

## kernelbase.dll (system)
- SetUnhandledExceptionFilter | stdcall (filter) -> previous; hooked by install_api (F1) so filters set later by lithtech.exe+0x7fd8b and cshell.dll+0xb5ced chain below ours (game run log, 2026-12-04)

## dinput.dll (system, SysWOW64): our proxy forwards all 7 exports
- DirectInputCreateA/W/Ex, DllCanUnloadNow, DllGetClassObject, DllRegisterServer, DllUnregisterServer | stdcall; real DLL loaded on first call by full path (src/game/dinput_proxy.cpp, 2026-12-04)

## hid.dll (system, 10.0.26100.1)
- HidP_GetCaps | stdcall (PreparsedData, PHIDP_CAPS) -> NTSTATUS; prologue `8B FF 55 8B EC`, hook candidate for the F2.1 guard (pefile + diprobe, 2026-12-03)
- HidP_GetValueCaps | stdcall (ReportType, PHIDP_VALUE_CAPS, PUSHORT len, PreparsedData) -> NTSTATUS; HIDP_VALUE_CAPS is 0x48 bytes (diprobe, 2026-12-03)

## d3d.ren / engine RenderStruct (full map in rendering.md)
- g_Render | lithtech.exe 0x49dd40 | engine RenderStruct; renderer slots +0x6c..+0xfc are cdecl function pointers set by RenderDLLSetup (disassembly, 2026-12-03)
- `0x10005370` | d3d.ren RenderDLLSetup(RenderStruct*) | cdecl, 1 arg; candidate interception point for every renderer slot (disassembly, 2026-12-03)
- `0x1001c820` | d3d.ren BlitToScreen(BlitRequest*) (+0xec) | cdecl; carries every 2D destination rect: widescreen HUD hook candidate (decompile, 2026-12-03)
- `0x1001aed0` | d3d.ren OptimizeSurface(h, transparentColor) (+0xdc) | cdecl; menu-delay suspect (decompile + trace, 2026-12-04)
- `0x40ce90` | engine renderer-attached (RenderStruct*) | cdecl; hooked once by `render_attached` (src/game/render_attach.cpp), callbacks for stall and ui2d meters (2026-12-04)
- RenderStruct +0xb0 RenderScene(SceneDesc*), +0xec BlitToScreen(BlitRequest*), +0xf0 WarpToScreen(BlitRequest*) | cdecl; slot-swapped by the ui2d meter (src/game/ui2d_meter.cpp, 2026-12-04)

## hid.dll (system, SysWOW64)
- `HidP_GetCaps` | hooked (F2.1) by `HidP_GetCaps (hid guard)`, MinHook over the `8B FF 55 8B EC` prologue | stdcall, (preparsed data, HIDP_CAPS*) -> NTSTATUS (src/core/hid_guard.cpp, 2026-12-04)
- `HidP_GetValueCaps` | called by the guard with HidP_Input to count input value usages | stdcall, (report type, caps*, length*, preparsed data) -> NTSTATUS (src/core/hid_guard.cpp, 2026-12-04)
