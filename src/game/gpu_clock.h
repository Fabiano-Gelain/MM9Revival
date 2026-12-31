#pragma once

namespace mm9r::gpu_clock {

// GPU clock meter (F5.5ib4): a thread asks the NVIDIA driver (nvapi.dll) every 250 ms for the first GPU's clocks,
// performance state and load. Other vendors: every value stays 0. Read by the fps_drops meter.
void start();
void read(float out[4]);  // core MHz, memory MHz, performance state (0 = fastest), load %
void log(const char* why);

}  // namespace mm9r::gpu_clock
