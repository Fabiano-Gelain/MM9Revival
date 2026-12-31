#pragma once

// Mouse look in every frame (D599): the engine spreads mouse motion over GetTickCount time, a clock that steps every
// ~16 ms, so above 60 fps the view stood still in most frames and some motion was lost (input_window.md).
// [Fixes] MouseLook=1 (default) | 0 = stock. Logged "mouse_look:".
namespace mm9r::mouse_look {

void install(bool meter);
void finish();

}  // namespace mm9r::mouse_look
