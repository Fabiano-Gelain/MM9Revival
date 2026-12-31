#pragma once

namespace mm9r::step_timing {

// Simulation step above 60 fps (F3.6a, D37, D76; docs/research/main_loop_timing.md "Who reads the server step").
// - [Timing] MinStep (s, default 0.001 since D78; 0.01 = stock): the lower clamp of the server step in CServerMgr::Update
//   (0x45be6f/0x45be82 read the shared constant 0x482f7c; only these two operands are pointed at ours).
//   Below 0.01 the game keeps real time above 100 fps.
// - [Timing] AnimCarry (default on since D78; off = stock): model animations get whole ms per step, truncated
//   (server 0x4548af, client 0x412f6d); on, the fraction is carried to the next step.
// - [Timing] Clock=stock|qpc (default qpc since D78): the game clock 0x46a62c counts whole ms (timeGetTime); qpc gives it
//   the sub-ms part from QueryPerformanceCounter, so steps at 180 fps stop alternating 5/6 ms.
// The anim meter logs, every 60 s and at exit, real time fed vs whole ms handed to the animations
// (server per step, client per frame). With the timing_key meter, a key toggles stock (0.01, no carry) and
// the configured values during the game.
void install(bool anim_meter, bool key);

// MinStep in force at start is below the stock 10 ms: the frame cap may then run at the display rate.
bool high_fps_allowed();

// Overlay text: "stock" or "configured" (the state the timing key last asked for), "" when the clamp is not
// patched; key_label: short key name ("F2") when the timing key is watched, else "".
const char* mode_label();
const char* key_label();

// Session totals at exit.
void finish();

}  // namespace mm9r::step_timing
