#pragma once

namespace mm9r::ddraw_meter {

// ddraw_api meter: follows the renderer's DirectDraw 7 / Direct3D 7 objects and counts every call
// (core/d3d7_meter). install() before the renderer DLL is loaded; finish() writes the totals.
void install();
void finish();

}  // namespace mm9r::ddraw_meter
