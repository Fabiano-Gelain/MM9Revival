#pragma once

namespace mm9r::day_fog {

// [Fixes] DayFog: maps with a day and a night fog use the right one at 12:xx and 0:xx and change it while you play
// (the game chooses only when the map starts), blended over the game's own dawn and dusk hours; [Render] TwilightGlow
// warms the haze there. [Render] DrawFar: far clip distance under a clear sky.
// Rules: core/day_fog.h; docs/research/day_night.md.
void install();

}  // namespace mm9r::day_fog
