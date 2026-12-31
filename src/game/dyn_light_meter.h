#pragma once

namespace mm9r::dyn_light {

// dyn_lights meter (F5.6d1, point_lights.md): hooks d3d.ren 0x10026b50, which fills the dynamic light list
// 0x10094078 (count 0x10094074, cap 40) with the light objects in the view once per rendered scene, and logs per pass
// (game view, our sun pass, our water mirror) the lists, every new light object and totals at Term.
void install();

}  // namespace mm9r::dyn_light
