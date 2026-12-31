#pragma once

namespace mm9r::world_lm {

// F5.6a (docs/research/world_light.md), read-only: at each renderer CreateContext, every polygon of the main world
// (all world models) is written to <game>\mm9revival\world_lm_<n>.bin with its geometry (plane, vertices), its
// lightmap frame (origin, size, axis, page position) and the lightmap texels read back from the page texture.
// tools/wlight.py --runtime compares them with the world file's baked data and maps texels to world positions.
void install();

}  // namespace mm9r::world_lm
