#pragma once

namespace mm9r::frame_cap {

// Frame cap (docs/research/main_loop_timing.md, D33/D38): replaces the engine's frame limiter at 0x40e105
// (called once per frame at the end of CClientMgr::Update). Modes from [Timing] Limiter / MaxFps:
// precise (our deadline limiter), engine (stock limiter with MaxFPS forced), off (stock behavior).
// The frametime meter logs frame-start intervals per mode; with the limiter_key meter on, a key cycles
// engine -> precise -> precise auto -> off during the game, to compare them in one session.
void install(bool frametime_meter, bool cycle_key);

// Callback at the end of every frame (after the limiter wait, outside the render and the client shell update:
// the top of CClientMgr::Update's caller), on the main thread. Register before or after install().
using FrameEndCallback = void (*)();
void on_frame_end(FrameEndCallback cb);

// The limiter mode in use, e.g. "precise 60.00" (for the on-screen counter; any thread).
const char* mode_label();

// Short name of the limiter key ("F9") when the limiter_key meter watches it, else "" (overlay).
const char* key_label();

// Extra text for the frametime label after the mode (e.g. "msaa 4x", F3.5): closes the current window so each
// setting gets its own lines. Same thread rules as the limiter key.
void set_label_extra(const char* extra);

// Session totals at exit.
void finish();

}  // namespace mm9r::frame_cap
