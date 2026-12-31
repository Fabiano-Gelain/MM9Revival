#pragma once

#include <cstdint>
#include <vector>

namespace mm9r::wall_cover {

// Models behind the world's walls (F5.5ib7, D573, docs/research/visibility.md): the world polygons the renderer's walk
// draws in a view are drawn into a small CPU depth image (core/occluders.h) and each model's own culling sphere is
// tested against it, in the same pass. Walls: opaque polygons of the static world; not water, not textures with holes,
// not doors or other moving world objects. [Render] WallSkip (default 1; F5.5ib7b, D576): hidden models are not drawn in
// the game view, unless their draw is needed elsewhere (core/wall_skip.h). "wall_cover:" lines.
void install();
void feature();       // [Render] WallSkip: install() when it is on
bool feature_on();
void set_on(bool on);  // off: no work per view, nothing is hidden
// Around the renderer's polygon walk of a view: the list for the polygons it draws (emptied; null: off), then
// begin_view: the walls among them are handed to a second thread, the first hidden() waits for it.
// min_y: nothing below it is drawn in this view (mirror).
std::vector<void*>* wanted();
void begin_view(float min_y);
void end_view();  // the depth image is no longer valid
// The model can leave no pixel in the view under way.
// scale: of the sphere's radius (checks).
bool hidden(const uint8_t* obj, float scale = 1.0f);
// Left out of the game view: hidden and not needed. Asked once per model draw.
bool leave_out(const uint8_t* obj);
// Center and radius of the sphere tested.
float sphere(const uint8_t* obj, float center[3]);

struct Stats {
  uint64_t views = 0, no_camera = 0, listed = 0, unknown = 0, small_ = 0, see_through = 0, walls = 0, asked = 0, hidden = 0;
  uint64_t what[6] = {};  // hidden models by core::wall_skip::What
  double pick_ms = 0, walls_ms = 0, ask_ms = 0, wait_ms = 0;
};
Stats stats();

}  // namespace mm9r::wall_cover
