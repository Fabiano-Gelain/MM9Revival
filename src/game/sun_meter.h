#pragma once

namespace mm9r::sun_meter {

// F5.3a measurements (docs/research/sun_lighting.md), read-only:
// - sun: the engine's global light as d3d.ren reads it (RenderStruct 0x49dd40 +0x130 direction, +0x13c color,
//   +0x148 extra), the SceneDesc light vectors (+0x1c, +0x28, +0x38, +0x44, +0x50 light scale) and the game clock
//   (cshell clock object, raw fields), at the first scene after each world load and every [Debug] SunEvery scenes.
//   Test clock (the one write): [Debug] ClockHour/ClockMinute set the game clock at the first scene of each world.
// - world_geo: at each renderer CreateContext, the main world walked (world models, BSP polygons, vertices):
//   counts, triangles (fan n-2), bounds per BSP and in total.
// - object_list: every client object of the world from the engine's object manager (camera-independent), counts per
//   type checked against the walk, each model object with id, flags, position, model data counts and the class rule
//   (nodes >= 20 and animations >= 8 = character); 120 scenes after each world load, then every ObjectListEvery (600).
void install_sun();
void install_object_list();
void install_world_geo();

}  // namespace mm9r::sun_meter
