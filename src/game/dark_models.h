#pragma once

#include <cstdint>

// Models in dark closed places stay dark (F5.6i, D457, point_lights.md "Light grid").
namespace mm9r::dark_models {

void install();

// The share of the grid light (draw context +0x658) this model keeps; false = all of it. Render thread.
bool share(const void* obj, const float pos[3], float out[3]);

}  // namespace mm9r::dark_models
