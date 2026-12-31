#pragma once

namespace mm9r::rain_state {

// F5.7f2 (D372): where the game rains now, read from its client rain (cshell LineSystemFX, effects.md). Each of its
// updates: raining here = its lines' lives ran down within 300 ms (it stops moving them when the rain is off, and no
// line spawns with the camera away from the rain volume). While it rains, [Render] WaterRain feeds the renderer
// (ddraw11::set_rain: density from the game's rate, the volume's x/z box, its view distance); the `rain` meter logs
// each rain object once, each start/stop, and a line every 10 s while raining.
void install();

}  // namespace mm9r::rain_state
