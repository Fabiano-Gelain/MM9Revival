#pragma once

#include <cstdint>

// What becomes of a model that is hidden behind walls (F5.5ib7b, D576). Its draw in the game view also feeds other
// passes: its pose goes into its shadow tiles, its pose and colors into the water mirror, and the shadow lists forget what
// was not seen for a while. No engine code here.
namespace core::wall_skip {

constexpr uint32_t kRefresh = 16;      // frames a model is left out at most in a row (the lists' memory is 30 scenes)
constexpr uint32_t kRefreshHeld = 8;   // the same while the mirror goes on using its last draw
constexpr uint32_t kStill = 4;         // draws in a row with the same pose: it stands still

enum class What { draw_new, draw_refresh, draw_tile, draw_moving, skip, skip_held };

struct Need {
  uint32_t age = 0;       // frames since its last real draw; ~0u: never drawn
  uint32_t phase = 0;     // any number of its own, spreads the refresh over the frames
  bool tile = false;      // a shadow tile was made from its pose lately
  bool mirror = false;    // the mirror draws it from the game view's data
  bool can_hold = false;  // stands still and all that data is of the frame before
};

inline What decide(const Need& n) {
  if (n.age == ~0u) return What::draw_new;
  if (n.tile) return What::draw_tile;
  const uint32_t most = n.mirror ? kRefreshHeld : kRefresh;
  // The first refresh comes early by phase % 4 frames, so models hidden together do not all come back in one frame.
  if (n.age >= most - (n.phase & 3)) return What::draw_refresh;
  if (!n.mirror) return What::skip;
  return n.can_hold ? What::skip_held : What::draw_moving;
}
inline bool drawn(What w) { return w != What::skip && w != What::skip_held; }

}  // namespace core::wall_skip
