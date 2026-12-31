#pragma once

namespace mm9r::hang {

// hang meter: when no frame is presented for 1 s, logs the render thread's location (eip + return
// addresses, module+offset) every 250 ms until the next frame, with our renderer's counters since the hang
// began (`hang:` lines). Answers "where is the game stuck" for freezes like a menu taking a minute to open.
void install();

}  // namespace mm9r::hang
