# Main loop and timing

Meters: `frametime` (log `frametime:` per 60 s and per limiter mode: frame-start interval p50/p99/max/sd, limiter overshoot), `limiter_key` (test profile: key cycles the cap mode), `pace` (log `pace:` every 60 s, `pace totals:` at exit: server steps/s, game time vs wall time, share of
steps < 10 ms); `stall` (frames >= 100 ms, frame count in `stall totals:`).

Status: partial (F0.5: loop, clocks, limiter, step clamp; x1.77 measured; F2.4: precise 60 default; F3.6a: step readers, anim ms, QPC clock measured by auto_load runs).

## Frame loop (lithtech.exe)
- `0x4035a1` | WinMain body | stores start time `timeGetTime()` at 0x4933dc, runs the session loop 0x402a33 (decompile, 2026-12-04)
- `0x402a33` | session loop | creates the window, then `while (ClientMgr_Update() == 0) { PeekMessage/Translate/Dispatch }`; no Sleep, no wait; WM_QUIT ends it (decompile, 2026-12-04)
- `0x40e21c` | CClientMgr::Update (fastcall this) | one frame: input, demo/time update 0x426d50, ClientSleepMS, server update, render 0x40e8b4, FPS display, frame limiter 0x40e105 (decompile, 2026-12-04)
- Single thread: input, server update and render all run on the thread of the message loop (call chain of 0x40e21c, 2026-12-04)

## Clocks
- `0x46a62c` | game clock | `(timeGetTime() - [0x4a2718]) * 0.001` s; 1 ms resolution at best (decompile + constant 0x482bbc = 0.001, 2026-12-04; base variable read by disassembly, 2026-12-05)
- `0x4198f5` / `0x41997b` | QPC stopwatch objects | used only for the engine's profiling counters (tick counts, "Total Ticks"), not for game time (decompile, 2026-12-04)
- No timeBeginPeriod in lithtech.exe, cshell.dll, object.lto, d3d.ren; the GOG ddraw.dll imports timeBeginPeriod/timeEndPeriod (imports, 2026-12-04)
- ? The GOG wrapper raises the timer resolution to 1 ms (import only; call not traced)

## Client time
- `0x426d50` | client time update | ClientMgr+0x16c8 = clock now (+ offset), +0x16c4 = frame delta (now - prev, unclamped), +0x16c0 = prev; demo playback/record modes read/write it from a stream (decompile, 2026-12-04)
- `0x41a8fe` | FPS average | ClientMgr+0x1650 += 1, smoothed with +0x16c4 (feeds "FPS: %.2f", ShowFrameRate) (decompile, 2026-12-04)

## Server step (game simulation)
- `0x45bd2c` | CServerMgr::Update (thiscall: flags, client time s; ret 8) | step = client time - previous (this+0x6dc), clamped to [0.01, 0.2] s, stored in this+0x6b8 and added to server time this+0x6d4; one step per frame (disassembly 0x45be69..0x45beaf, 2026-12-04)
- Clamp constants: 0x482f7c = 0.01, 0x482f54 = 0.2 (file bytes, 2026-12-04)
- Above 100 frames/s each step still counts 0.01 s: server game time (objects, AI, animation) runs faster than real time by fps/100 (code above, 2026-12-04)
- Below 5 frames/s each step counts at most 0.2 s: the game slows down (code above, 2026-12-04)
- TimeScale console var (float 0x48b93c, default 1.0) and a 30 Hz value (0x48b938) feed this+0x6b8/0x6c8 bookkeeping before the clamp overwrites 0x6b8 (decompile, 2026-12-04)

## Who reads the server step (F3.6a)
- `0x459612` | server interface GetFrameTime (`fld [g_server+0x6b8]`), slot +0x2c of the struct filled at 0x4589bf; GetTime `0x459606` (+0x6d4) slot +0x28 (disassembly, 2026-12-05)
- Clamp constant 0x482f7c (0.01) is shared by ~20 other engine sites; the step clamp reads it only at 0x45be71 (`fcom`) and 0x45be84 (`fld`); 0x482f54 (0.2) at 0x45be8c/0x45be99 (byte search for the address, 2026-12-05)
- Engine uses of the step: next-update countdowns (0x454499, 0x45b90e, 0x45d8ce: counter -= step, fires at <= 0) and movement physics 0x444b39 (pos += v*dt + a*dt*dt/2, friction exp(-k*dt)): all scale with the step, safe below 10 ms (decompile, 2026-12-05)
- `0x4548af` | server model animation: ms = `_ftol(step * 1000.0)` (chop, 0x472d30); trackers in obj+0x1ec advance by ms (0x40108d -> 0x4012cf, keyframe ms); 5.5 ms steps lose ~10%, 16.7 ms ~4% (disassembly + arithmetic, 2026-12-05)
- `0x412f6d` | client model animation advance: ms = `_ftol(client frame delta +0x16c4 * 1000.0)` at 0x412f90, same truncation, per frame (disassembly, 2026-12-05)
- object.lto calls GetFrameTime directly at 5 sites (0x1006a490 move-toward-target, 0x1007a150 fades, 0x1007e630/0x1007e760 timed blends, 0x100baac0 countdown): all use it as dt, none needs >= 10 ms; most game code reads GetTime (27 sites) (decompile of object.lto, 2026-12-05)
- `0x1007a150` (object.lto) | fade of pickups (treasure bags): alpha += GetFrameTime * 0.5 per update (SetNextUpdate 0.01), done at >= 1.0 (flag +0x488); fade-out (+0x489): alpha -= min(dt, 0.2), object removed at 0 (decompile + constants, 2026-12-06)
- `0x45a0fd` / `0x45a176` | ILTServer GetObjectColor (+0x17c) = byte * 1/255; SetObjectColor (+0x180) = _ftol(value * 255) (chop) into obj +0x94..+0x97: a per-update change below 1/255 is lost (disassembly, 2026-12-06)
- So the bag fade-in stalls when dt * 0.5 * 255 < 1, i.e. steps under 7.8 ms (above ~128 fps); the F3.6a note "none needs >= 10 ms" was wrong for 0x1007a150 (arithmetic, 2026-12-06)
- Bag alpha (model_light `a`, save Real Start): stock timing 6 -> 156 -> 255 in 2 s, stays 255; ours (MinStep 0.001, 180 fps) 4 -> 39..48 during the load, then stuck for 10 s; the bag appears in the stock run (runs `bag_stock2`, `bag_ours`, 2026-12-06)
- ColorCarry (D106, `core/color_carry.h`, hooks 0x45a0fd/0x45a176): bag alpha 4 -> 255 in 3.7 s at 180 fps and stays; shot shows the bag at the crosshair; 1808 sets, 902 reads carried, 0 objects left with a fraction (run `bag_fix`, 2026-12-06)
- At 180 fps the fade still takes ~2x its stock 2 s: it adds GetFrameTime (one 5.6 ms step) per update while updates come every 0.01 s (every 2nd step); accepted, the bag shows fully (arithmetic + run `bag_fix`, 2026-12-06)
- Other object.lto GetFrameTime readers are float-only: 0x1007e630/0x1007e760 count float timers down and recompute the value from the time left; 0x100baac0 float countdown; 0x1006a490 move by ratio: no per-step loss; cshell.dll per-frame int counters not scanned (decompile, 2026-12-06)
- `0x46a620` | clock base reset: [0x4a2718] = timeGetTime(); runs at world loads, so the base can be later than any earlier timeGetTime read (F3.6a highqpc run: an unsigned anchor wrapped to ~4.3e6 s and every step clamped; disassembly, 2026-12-05)
- Clock resolution: integer ms; at 180 fps steps fall 5 ms 42% / 6 ms 56% (stock clock) vs 6 ms bucket 92% with `Clock=qpc` (pace_run 20261205_171650, _172646)

## Frame limiter and console vars
- `0x40e105` | frame limiter | if MaxFPS (float 0x49cc54) != 0: clamp to [10, 200], then Sleep(1) until the frame lasted 1/MaxFPS, at most 500 loops (decompile + constants, 2026-12-04)
- `MaxFPS` "0" in autoexec.cfg: limiter off (file, 2026-12-04)
- `0x40e105` detail: cdecl, arg = frame duration in stopwatch ticks (0x419984); elapsed = ticks / 0x4198a8 (QPC ticks/s); then Sleep(1) on the 1 ms clock 0x46a62c until 1/MaxFPS passed; only caller 0x40e6bc, last call of CClientMgr::Update (disassembly, 2026-12-04)
- Expected stock-limiter error: 1 ms clock + Sleep(1) granularity -> frames up to ~1-2 ms long and uneven (code above; to be measured by `frametime` mode "engine")
- Our cap (D38): hook 0x40e105 (12 bytes checked); precise mode = absolute deadlines (QPC), high-resolution waitable timer + 1 ms spin; engine mode writes MaxFPS before calling the stock code; off = stock (src/game/frame_cap.cpp, 2026-12-04)
- Any cap <= 100 fps gives one server step >= 10 ms per frame, so game time = real time (step clamp above); the open question is evenness on a 179 Hz vsync display (60 fps = 2.98 refreshes; auto = 179/3 = 59.67 fps) (arithmetic, 2026-12-04)
- Offline test of the precise limiter (120 frames at 60 fps, 0-6 ms fake work): average 16.667 ms, median overshoot 0.000 ms, p99 1.2-3.3 ms from OS preemption (core_tests, 2026-12-04)
- `ClientSleepMS` (0x49cca8): Sleep(n) every frame when nonzero (decompile, 2026-12-04)
- `ShowFrameRate` (0x49ccd4), `ShowRunningTime` (0x49cc84), `HighPriority` (0x49cc8c), `UpdateRate` (int 0x48b888, default 10: network update rate) (console var table 0x48ba.., 2026-12-04)
- GOG dxcfg.ini: `vsync=enabled` (file, 2026-12-04)

## Measured
- Test display 2560x1440 at 180 Hz: EnumDisplaySettings 180, uncapped frames 179.99/s (5.56 ms); Win32_VideoController said 179 (frametime meter, 2026-12-04)
- F2.3 session: 14706 frames in 92.6 s with loads (~159 frames/s average) (stall totals, mm9revival.log, 2026-12-04)
- F0.5 session (4 min, bootcamp + Isle of Ashes, 179 Hz, vsync on, MaxFPS 0): 176.8 server steps/s, 99.9% of steps < 10 ms, game time x1.772 real time (282.1 s game in 159.2 s active wall); per 60 s window x1.706-x1.798 (pace totals, mm9revival.log, 2026-12-04)
- Average step 5.66 ms = the 179 Hz refresh; vsync is the only frame cap (pace, 2026-12-04)
- F2.4 session (114 s, Isle of Ashes, test profile, key-cycled modes): precise 60 = 60.00 fps, p50 16.68 p99 16.68 sd 0.00 ms, overshoot max 0.09 ms when no stall; engine 60 = 57.27 fps, p50 17.53 p99 19.03 sd 0.61 ms; off = 179.99 fps, x1.800 (frametime/pace, 2026-12-04)
- Game time with a cap: engine window x1.000, all steps 15-20 ms; precise windows x0.975/x0.905 only from a load stall (2.1 s) and a renderer restart (62.9-68.7 s, d3d.ren reattached), each clamped to a 0.2 s step; steps < 10 ms 0.0% (pace, 2026-12-04)
- Test display: G-Sync on in the driver; RTSS running with a global 180 fps limit (seen in game, 2026-12-05)
- Precise auto at 180 Hz = 180/3 = 60.00 fps, the same cadence as precise 60 (log, 2026-12-04)
- In the game the precise wait overshoot stays < 0.1 ms (vs p99 ~3 ms in core_tests): the preemption seen offline did not show up in play (frametime, 2026-12-04)
- F3.6a auto_load runs (Start, 3600 world frames, 180Hz): stock60 x1.000, anim server/client x0.964/x0.974; high (MinStep 0.001, auto 180) 175 steps/s x1.001, anim x0.923/x0.947; highcarry anim x1.0000/x1.0000; highqpc 178 steps/s x1.001, anim x1.0000/x0.9999, frame p99 5.62 ms (pace_run 2026-12-05)
- F3.6b play test (126 s, Start, 180 Hz): precise auto 179.5 fps p99 6.33 sd 0.12 ms; precise 60 60.00 fps p99 16.68; every window x1.000; anim configured x1.0000, stock x0.959 (server); clean exit; play test: 180 much smoother, animation/combat timing the same (triage + play test, 2026-12-05)
- Engine limiter with MaxFPS 180 gives ~64 fps (p50 15.5 ms): Sleep(1) granularity in the stock loop (frametime, 2026-12-05)
- PresentMon at 180 (auto_load 30 s, ours): 5496 presents, Independent Flip, 0 dropped, displayed p99 5.61 ms, present-to-display avg 9.2 ms (presentmon.py, 2026-12-05)
- ? MessageBeep from the hotkey thread is not heard during play (seen in game, 2026-12-04); system sounds are set (registry); cause unknown, the log is the confirmation
- Wanted: on-screen counter (FPS, frame time, mode) instead of the beep; planned in F3.2 when our layer owns presentation; engine has its own "FPS: %.2f" display (ShowFrameRate 0x49ccd4), not tested (seen in game, 2026-12-04)
