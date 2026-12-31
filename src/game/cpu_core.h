#pragma once

namespace mm9r::cpu_core {

// CPU core meter (F5.5ib4): is the render thread sharing its core? A core with two logical processors gives each less
// when both work. A thread reads every processor's idle time each ~50 ms; frame() reports the other half of the core
// the render thread is on. [Debug] CoreGuard=1 (default, D571; from 6 cores up): the render thread gets a whole core, the other
// threads of this process the remaining ones (CPU sets; other programs are not held back). Read by fps_drops.
void start();
// Render thread, once per frame: us of a calculation that fills the core, 1 if the thread moved, % busy of the sibling.
void frame(float* wide_us, float* moved, float* sibling);
void log(const char* why);

}  // namespace mm9r::cpu_core
