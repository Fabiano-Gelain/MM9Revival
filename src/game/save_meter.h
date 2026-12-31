#pragma once

#include "game/save_list.h"

namespace mm9r::save_meter {

// Save meter (F3.4d, docs/research/saves_state.md): why the 2D filter drops while the game saves. Hooks in
// cshell.dll (byte-checked, once it is loaded): the save screen's Save button (0x10039d20), SaveGame (0x100a80e0)
// and the thumbnail capture (0x100a7cb0). Logs `save:` lines with our renderer's 2D path counters (quads,
// filtered blits, point rectangles, CPU-changed pixels, readbacks) for the 3 frames before the button, the button's
// own draw, the save itself and the frames after it; the internal image of each of those frames is saved
// (shots\ours_save<n>_<frame>_hi.bmp, shot meter on). Our renderer only for the counters; hooks log on both.
void install();

// SaveGame is detoured by save_list (it changes the slot); it calls the original through this, which logs the
// save when this meter is installed.
char wrap_save(save_list::SaveGameFn orig, const char* name, char slot);

// Pure part: the counter differences of one span as a log line body.
struct Paths {
  unsigned long long draws, draws_2d, rects_linear, rects_point, rects_changed, px_linear, px_point, px_changed,
      readbacks, presents;
};
Paths diff(const Paths& now, const Paths& before);
// "draws D (2d Q) rects linear L (P px) point ... changed ... readbacks R presents N"
int format(const Paths& d, char* out, int cap);

}  // namespace mm9r::save_meter
