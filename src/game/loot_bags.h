#pragma once

namespace mm9r::loot_bags {

// [Fixes] LootBags: loot bags of killed enemies stay until taken (the game removes them, content included, when the
// player is 960 units away) and show in half a second at any frame rate. Rules: core/loot_fade.h; docs/research/items.md.
void install();

}  // namespace mm9r::loot_bags
