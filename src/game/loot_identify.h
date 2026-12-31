#pragma once

namespace mm9r::loot_identify {

// G3b (D462-D464): a right click on the loot screen does what it does in the inventory (identify, repair, else the
// description) through the game's own dispatch; not identified chest rows in the inventory's green.
// [Game] LootIdentify=1 (0 = stock). Install after item_meter (its log lines come from here).
void install();

}  // namespace mm9r::loot_identify
