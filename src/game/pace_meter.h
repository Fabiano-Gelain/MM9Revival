#pragma once

namespace mm9r::pace {

// Pace meter (docs/research/main_loop_timing.md): every server update, wall time since the previous one and
// the game time it advanced (CServerMgr+0x6d4, step clamped by the engine to [0.01, 0.2] s). Logs a
// "pace:" line every 60 s (steps/s, game/wall ratio, share of steps < 10 ms) and totals at exit.
void install();

// Session totals at exit.
void finish();

// Clocks seen at the last server update (located shots, F3.3b): client clock (s since the engine's start,
// timeGetTime based) and server game time (s since the world load). Negative before the first update.
float last_client_time();
float last_game_time();

}  // namespace mm9r::pace
