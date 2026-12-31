#pragma once

#include <cstdint>
#include <vector>

namespace mm9r::shot {

// Screenshots for A/B comparisons between renderer backends (D22): the renderer's own MakeScreenShot
// slot (RenderStruct +0xf4, a BMP of the back buffer) is called from the SwapBuffers slot (+0xbc), before the
// swap, so both backends are captured by the same code. Files: <game>\mm9revival\shots\<backend>_f<frame>.bmp.
// [Debug] ShotFrames=600,1800 (swap counts), ShotKey (default Ctrl+Shift+F8), QuitAfterFrames=N (automatic
// runs: the process exits after N swaps).
// Every shot line carries the world and the camera of the last scene (located shots).
void install(const char* backend);

// Takes a shot at the next swap into shots\<backend>_<tag>.bmp (render thread; used by auto_load).
void request(const char* tag);

// Saves only our renderer's internal image now into shots\<backend>_<tag>_hi.bmp: no game screen read, so the
// layer's CPU mirror is left as it is (save meter, F3.4d). False when the shot meter is off or not ours.
bool internal_now(const char* tag);

// Writes B8G8R8A8 rows (top-down) as a 24-bit BMP named `file` into <game>\mm9revival\shots (made if missing);
// works with the shot meter off (the sun view image, F5.3a3).
bool save_bmp(const char* file, const std::vector<uint32_t>& px, int w, int h);

}  // namespace mm9r::shot
