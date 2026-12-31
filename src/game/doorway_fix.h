#pragma once

namespace mm9r::doorway_fix {

// Rooms that vanish while the camera stands in a doorway (F5.8, docs/research/visibility.md), a stock game bug: the
// world behind a door is listed for drawing only when the door's portal box is inside the view (d3d.ren 0x10002030),
// and a box nearer than the near plane (7 units) counts as outside. The fix repeats the engine's test with the box
// grown by [Fixes] DoorwayMargin units (32) when the first answer is "outside".
// [Fixes] Doorways=1 (default) | 0 = stock. Logged "doorway:".
void install();

}  // namespace mm9r::doorway_fix
