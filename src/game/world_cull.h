#pragma once

namespace mm9r::world_cull {

// World polygon walk and vertex fog of the renderer in SSE (F5.5ib3a, core/world_cull.h): same results, less time, for
// the game view and the water mirror. [Debug] WorldCull: 0 the engine's code, 1 ours, 2 both compared.
void install();

}  // namespace mm9r::world_cull
