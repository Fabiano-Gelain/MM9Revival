# Crashes and guards

Subsystem: every known crash site and the guard that covers it. Meters: Windows Application event log (Id 1000/1001), `tools/diprobe` (DirectInput reproduction outside the game), `tools/hidscan.py`, crash handler (F1), minidumps.

| Site | Cause | Status |
|---|---|---|
| DINPUT.dll+0x12941 (CHid_InitAxisClass), startup, inside lithtech.exe's first EnumDevices (0x430738) | dinput.dll HID axis pool sized by NumberInputValueCaps, filled per usage; G533 vendor collection: 11 caps, 139 usages | fixed (F2.1): HID guard in our dinput.dll; probe test 3/3; game run clean |

## Startup DINPUT crash: symptom
- lithtech.exe crashed 3 times on 2026-12-03 22:51-22:52 with faulting module DINPUT.dll offset 0x12941 (Windows event log Id 1000, 2026-12-03)
- Tested: with the Logitech G533 dongle unplugged the game starts (seen in game, 2026-12-03)
- Reported: a small window shows in the middle of the screen, then closes (seen in game, 2026-12-03)
- The small window is lithtech.exe's own 320x200 window, created before engine init (input_window.md) (disassembly 0x402bf3, 2026-12-03)
- Community reports the same crash with wireless/USB headsets; dinputto8 fixed it (sources.md, 2026-12-03)

## Mechanism (system dinput.dll 10.0.26100.8115, SysWOW64, SHA-1 720B5B449E7A82E0160803F5BF0559677892F4D3)
- Function names from Microsoft public symbols (dinput.pdb 873F21F38968ADE8AC5D56ECC2F661071, msdl), read with tools/pdbsyms.py (2026-12-03)
- `0x12941` | CHid_InitAxisClass+0x63e | `mov [edx+0x40], 0x2710` writes a 0x74-byte record at cursor [obj+0xc4], then cursor += 0x74 (disassembly, 2026-12-03)
- The cursor advances once per usage of each input value cap (inner loop over UsageMin..UsageMax, count stored at group+4) (disassembly 0x1244e, 0x126b5-0x1298f, 2026-12-03)
- `0x13193` | CHid_AllocObjectMemory | sizes that pool as [obj+0xf8] * 0x74; [obj+0xf8] = HIDP_CAPS.NumberInputValueCaps (caps stored at obj+0xc8 by HidP_GetCaps in CHid_Init 0x14314) (disassembly, 2026-12-03)
- Bug: pool counts value-cap entries, writer counts usages; any input value cap with IsRange and UsageMax > UsageMin overruns the heap block (disassembly, 2026-12-03)
- Stack of the crash: EnumDevicesA -> CDIObj_EnumDevicesW -> CDIDEnum_Next -> CDIObj_CreateDeviceW -> CDIDev_Initialize -> CHid_New -> CHid_Init -> overrun (diprobe VEH stack + pdbsyms, 2026-12-03)
- DirectInput 7 EnumDevices creates every HID device internally, so the crash happens inside the game's first EnumDevices call, before the game can filter anything (diprobe, 2026-12-03)
- G533 (046d:0a66) collection mi_03&col04, top-level FF00/0001: NumberInputValueCaps=11, input value usages=139 (ranges 000A:0001-000A, 0001-003B, 0001-003E) (hidscan, 2026-12-03)
- Same overrun, smaller: 8BitDo "Ultimate 2" (2dc8:6013) collection FFA0/0001, 1 cap / 2 usages (hidscan, 2026-12-03)
- Reproduction: diprobe enum7 (DI 0x700, EnumDevices all, ATTACHEDONLY, as lithtech.exe) ends with 0xC0000374 heap corruption, 3/3 runs (diprobe, 2026-12-03)
- In the game the same overrun shows as an access violation at 0x12941 (different heap layout) (event log vs diprobe, 2026-12-03)

## DirectInput 8 and dinputto8
- dinput8.dll 10.0.26100.8521 has the same bug: CHid_AllocObjectMemory sizes by NumberInputValueCaps (record 0xB4), CHid_InitAxisClass advances per usage (disassembly + dinput8.pdb, 2026-12-03)
- DI8 EnumDevices(DI8DEVCLASS_ALL) lists 14 devices and skips exactly the two overrunning collections; CreateDevice succeeds on all 14 (diprobe all8, 2026-12-03)
- ? Why DI8 skips them is not known (both are vendor top-level collections with usage 0001; G533 col03 FF43/0202 is listed) (diprobe, 2026-12-03)
- dinputto8 works because it routes DI7 calls to DI8, which never builds these collections; it does not fix the parsing bug (diprobe + disassembly, 2026-12-03)

## Guard proven (experiment, tools/diprobe "guard")
- Hook hid.dll!HidP_GetCaps (5-byte jump over `8B FF 55 8B EC`, byte-checked; the 5 bytes before are 00, no hot-patch slot) (hid.dll 10.0.26100.1, 2026-12-03)
- Wrapper: on success, count input value usages with HidP_GetValueCaps; if usages > NumberInputValueCaps return HIDP_STATUS_INVALID_PREPARSED_DATA (0xC0110001) (diprobe source, 2026-12-03)
- dinput.dll resolves HidP_* by GetProcAddress into its own table at init (Excl_Init -> ExtDll_Init, table 0x1001e598), so hooking the hid.dll export covers it (disassembly, 2026-12-03)
- Result: DI7 EnumDevices lists the same 14 devices as DI8, CreateDevice succeeds on all, no heap corruption, 3/3 runs; without guard 3/3 crash (diprobe, 2026-12-03)
- The guard rejects only collections that would overrun the pool; any other device keeps working as before (diprobe, 2026-12-03)

## Fix candidates for F2.1
- A: HidP_GetCaps guard (above) installed by our DLL before lithtech.exe calls DirectInputCreateA; small, targeted, proven by diprobe (2026-12-03)
- B: dinputto8-style DI7-over-DI8 wrapper; large (full interface translation) and relies on DI8's unexplained filter (2026-12-03)
- ? A requires our code to run before 0x430701 (DirectInputCreateA); load order is an F1 foundation question (2026-12-03)

## Dongle crash seen by our crash handler (F1 game run, dongle plugged, our dinput.dll proxy loaded)
- Our code ran first: input Init 0x4306da entered 265 ms after attach; DirectInputCreateA(0x700) from lithtech.exe+0x30706 returned S_OK (mm9revival.log, 2026-12-04)
- Fault: access violation at AcGenral.DLL+0xb555f, write to 0x4 (ecx=0); stack AcGenral+0xb50be, +0xb4a93, +0x7343d <- dinput.dll+0xbf4e, +0x8751, +0x1441a; HID.DLL+0x16a0 on the stack (mm9revival.log, 2026-12-04)
- ? AcGenral.DLL is the Windows AppCompat shim DLL; the heap overrun now surfaces inside a shim (heap layout differs from the stock run's DINPUT+0x12941); which shims apply (goggame.sdb) is not read yet (2026-12-04)
- GOG installs a custom shim database for lithtech.exe (HKLM AppCompatFlags Custom + InstalledSDB "GOG.com Might &
  Magic IX", copy in the game folder goggame.sdb, 680 bytes): its only shim is EmulateHeap (strings of the sdb,
  2026-12-09); AcGenral's NS_EmulateHeap hooks RtlAllocateHeap/RtlFreeHeap/LocalLock for d3d11.dll and DINPUT too
  (hang stacks + public PDB names, 2026-12-09)
- NS_EmulateHeap hooks GetProcessHeap, HeapCreate/Destroy/Free/Lock/Unlock/Validate/Walk/Compact, Rtl Allocate/
  Free/ReAllocate/SizeHeap, Local*, Global* and GetProcAddress; a free goes InternalFreeHeap -> __HeapFree -> hpTakeSem
  (one lock for the emulated heap); ValidateNTHeap / UseOurHeap pick the emulated or the NT heap (public PDB of
  SysWOW64 AcGenral.dll, 2026-12-09)
- A renamed copy (lithtech_noshim.exe, MM9R_HOST=test) runs without the shim (log "AcGenral.dll not loaded").
  Teste Sol / Vacas, 1100-frame camera turn: with the shim 3 / 9 play stalls (154-2108 ms) + hangs in hpTakeSem;
  without it 0 play stalls (only the load ones, same as with it), 0 faults in 4 runs (runs f55_heap_*, 2026-12-09)
- ? Long play without EmulateHeap (stability of the game's own heap use) not measured yet
- Filters set by lithtech.exe+0x7fd8b and cshell.dll+0xb5ced at startup; both chained below ours (mm9revival.log, 2026-12-04)
- Second run (dump helper process): fault at AcGenral.DLL+0xb564b write 0x30003d at 390 ms; dump written by the helper in 188 ms; a second fault at AcGenral+0xb56b8 at 3750 ms inside the CRT exit path; game closed after 6.9 s with 0xC0000005 (mm9revival.log + dmp.py, 2026-12-04)
- The fault address inside AcGenral differs between runs (+0xb555f, +0xb564b): heap overrun damage, not a fixed site (two F1 runs, 2026-12-04)

## Guard in our dinput.dll (F2.1)
- `core/hid_guard` hooks hid.dll!HidP_GetCaps through MinHook on the first DirectInputCreateA/W/Ex or DllGetClassObject call, before forwarding; hid.dll loaded by system-directory path (src/core/hid_guard.cpp, 2026-12-04)
- diprobe enum7 with our dinput.dll next to it (MM9R_HOST=test), G533 dongle and 8BitDo plugged: exit 0, 14 devices listed, 2 collections rejected (ff00/0001 139 usages for 11 caps, ffa0/0001 2 for 1), no fault, 3/3 runs (tests/run_tests.py, 2026-12-04)
- dinput.dll calls HidP_GetCaps twice per rejected collection (4 guard lines for 2 collections) (probe log, 2026-12-04)
- Same run with `[Fixes] HidGuard=0`: fail-fast 0xC0000374 at ntdll.dll+0x1017bf 125 ms after attach, as in F0.2 (tests/run_tests.py, 2026-12-04)
- Game run with the G533 dongle plugged, test profile on, build 6b12350f: guard rejected ff00/0001 and ffa0/0001 at 281-360 ms, DirectInputCreateA S_OK, 0 faults, private peak 331 MB (world loaded), clean exit at 32 s; AppCompat shims did not interfere (triage, 2026-12-04)
- "everything works" after starting with the dongle, menu and new game (seen in game, 2026-12-04)

## F2.3 wish-table session (dongle plugged, test profile, full dumps, build 6b135ad0)
- 678 s (11.3 min) of play: 117830 frames, 3 world loads (bootcamp x2, isleofashes), 0 faults, 0 fatal, no dump, clean exit (triage, 2026-12-04)
- Guard rejected ff00/0001 and ffa0/0001 at 781-859 ms; DirectInputCreateA S_OK at 875 ms (mm9revival.log, 2026-12-04)
- Memory: peak private 394 MB, virtual 855 MB, smallest largest-free block 497 MB; virtual 770-819 MB at the end, no growth trend (triage, 2026-12-04)
- Two 1 s frames with no counted work (587.7 s, 672.4 s), no mark pressed; ? likely the Alt+Tab returns (play test did them at the end) (stall meter, 2026-12-04)
- "no problems, stable" (seen in game, 2026-12-04)

## Quick-load crash in mss32 (F3.6b session, build 6b1475db, ours, 180 fps timing)
- Ctrl+Shift+F9 at 56.9 s: window deactivated and minimized (our minimize-on-deactivate), renderer released; no `limiter: mode` line, so our key watcher did not act; back in the game at 65.8 s (renderer re-created) (mm9revival.log, 2026-12-05)
- 70.4 s quick load (game F9 = QuickLoad), world bootcamp reloaded; 16 ms later access violation at mss32.dll+1b842 reading 1c9b060c on a thread whose stack is only mss32 (Miles mixer thread); dump `mm9revival_20261205_180137.dmp` (log + dmp.py, 2026-12-05)
- RTSSHooks.dll was loaded in the game process although RTSS limiting was off (dump module list, 2026-12-05)
- Not reproduced: 16 automatic quick loads (8 ours highqpc 180 fps, 8 GOG stock 60 fps), quick load after Alt+Tab + return (renderer restart), and Ctrl+Shift+F9 sent by SendInput (no focus loss): 0 faults (pace_run -Keys, re/captures/pace/ql_18*, 2026-12-05)
- ? Cause open: a Miles thread reading freed sample memory during the world reload looks like a race in the game/Miles; whether high fps, ours or RTSS changes its odds is unknown; what took focus on Ctrl+Shift+F9 is unknown (not our watcher: polled, no window) (2026-12-05)
- New game after load -> main menu crashed twice in our hud_edges AddChild detour (DINPUT.dll+9dc8): it read the vtable of the freed HUD object; fixed with an SEH read that forgets it (dumps `mm9revival_20261206_092800/092945.dmp`, 2026-12-06)
- F4.3b session: one handled fault at quit to menu, DINPUT.dll+be0d (hud_edges SEH read of the freed HUD, "HUD object gone (freed)"), the F4.3 guard working; triage counts it as a fault site (log, 2026-12-06)
- ? Exit hang once: `ab_run` backend `ours` (QuitVia=exit) with `model_light=1`: last line "AutoLoadQuit reached,
  process exits", no "hook removed", alive until the 240 s timeout; console-quit runs (ourswide) remove it in Term,
  exit 0 (run `f52_census` vs `f50_start2`, 2026-12-06); again 2026-12-13 (oursmsaa, Copa 18:30, build 6b1f2573): log
  ends after the exception-filter lines of the exit, window not responding, MiniDumpWriteDump refused (no process handle), after
  Stop-Process the process stays with 1 thread (run f56b2b_m1830);
  again 2026-12-14 (run f55d_l_traveling): pid 18004 stays with 1 thread in a delay wait, holds dinput.dll and the log; the
  log now falls back to `mm9revival.<pid>.log`, the tools ignore lithtech processes with <= 1 thread, the locked DLL
  was moved to `mm9revival\stale\`; again in run f55d_x_sv_gpu (2026-12-14, killed at timeout, shots taken)

## Alt+Tab freeze in the sewers (F5.6 session, build 6b1c8a9a, 2026-12-12)
- After an Alt+Tab the game stopped responding and could not be brought back; even Task Manager did not show; no crash dump (seen in game, 2026-12-12)
- Log: deactivate at 310.1 s -> window minimized -> renderer Term removes our d3d.ren hooks (model_light,
  full_detail at 310.3 s); the char_light screen-clipper removal returned only at 354.3 s; then the render thread
  stayed in the next removal until the log ended at 456.6 s (no clean end) (mm9revival.log + triage, 2026-12-12)
- Render-thread stack (our pdb + system export tables): lithtech+4503e1 (input/render shutdown, `call [0x49ddb0]`)
  -> render_attach::set_private_scenes -> char_light::log_exit -> core::hook::remove -> MH_DisableHook /
  MH_RemoveHook -> MinHook Freeze/Unfreeze in ResumeThread, OpenThread, Wow64GetThreadContext (samples at 354.3 s
  and 455.8 s) (hang meter + tools/pdbsyms.py, 2026-12-12)
- No log line from any of our threads between 310.3 s and 354.3 s (mem meter writes every 1 s): the whole process was frozen by the MinHook freeze, including the nvwgf2um driver threads (log, 2026-12-12)
- Cause is ours (hook removal at renderer Term), not another process; "DINPUT.dll" frames in hang stacks are our proxy, the system one is `dinput.dll` (log + pdb, 2026-12-12)
- ? Why each thread suspend/context/resume took seconds is open; ? desktop freeze = driver threads kept suspended (DWM waiting on the GPU) is a hypothesis, not measured (2026-12-12)
- ? Exit hang once (F5.5e): an automatic run reached AutoLoadQuit (ExitProcess, 47.5 s), the process stayed ~40 s and
  ended as Application Hang (exit 0xCFFFFFFF); 1 of 9 runs that day, the other 8 exited at once (run
  f55e_walk_vis1, 2026-12-14)

## Hang after loading SlowFPSShadows (F5.6j2b2 play test, build 6b2b23f2, test profile on, 2026-12-22)
- User: "crashou"; the log has no fault: the render thread stopped at frame 747 (17.2 s), 1.0 s after a second
  world load (LoadSavedGame SlowFPSShadows 7.7 s, server world 8.4 s + 10.2 s, client DoLoadWorld 10.1 s + 16.2 s),
  no key pressed; process ended from outside, no dump (triage, 2026-12-22)
- Render thread waits in RtlEnterCriticalSection from ddraw11 DirectDraw::CreateSurface+0x2e (= its Guard, the
  renderer lock), called by d3d.ren+1c2f8 through the stall and d3d7_meter wrappers (symname on the deployed PDB)
- No other thread shows our renderer code: 19 hotkey watchers in Sleep, memory_log and cpu_profile samplers waiting,
  driver/sound threads; the lock owner is not visible (dead thread, or one of them leaked it) (hang stacks)
- The lock is a CRITICAL_SECTION initialized in a lambda and returned by copy (directdraw.cpp lock()): a copied
  CRITICAL_SECTION is not supported by Windows (DebugInfo points back at the dead copy); not shown to be the cause
- Not reproduced: 3 automatic SlowFPSShadows runs with TestProfile=1, Scale auto, MSAA 4 (runs f56j2b2_repro1-3)
- Meter added: every hang sample logs the renderer lock's owner thread id, recursion and lock count
- User: it froze on the loading screen and was closed by clicking (2026-12-22); the hang is in the window between the
  second client DoLoadWorld (16.2 s) and the first world frame (an automatic load spends ~250 ms there); session kept
  as mm9revival\user_20261222_223225.log
- No other thread of ours takes the lock without a key press (hotkeys are the only ones; none pressed); ? (a) a game
  thread called the renderer at that moment (owner = its id) or (b) a lost wakeup of the copied CRITICAL_SECTION (owner
  0 with waiters): the lock line of the next hang tells

## Startup crash with BitDepth 16 (GitHub issue 1, mod 1.0.0)
- Report: black screen, access violation in ntdll heap allocation called from our Surface constructor, 1.7 s after start; the heap was already damaged (player crash report, 2026-12-31)
- The game was set to 16-bit color: the log has SetDisplayMode 1067x600x16; our own runs always had x32 (player log, 2026-12-31)
- Damaged memory holds ART\MISC\CURSOR.PCX (11x19) as 32-bit pixels at a row pitch of 24 bytes; its last row runs past the end of a 16-bit surface (only match among 2,748 pictures; dump, 2026-12-31)
- Cause: primary and back buffer were always 32-bit, but a surface made without a pixel format was 16-bit in a 16-bit mode; the engine writes the back buffer's format (code + dump, 2026-12-31)
- Fix: a 16-bit mode is accepted, every format taken from the screen is 32-bit (D622); ddraw11_tests "16-bit mode" fails with the old format, passes with the fix (2026-12-31)
- Game run with BitDepth and screendepth 16 on the 1.0.2 build: SetDisplayMode 1067x600x16, save DarknessDraw loaded, 320 frames, exit 0, log clean (log, 2026-12-31)
