#pragma once

#include <cstdint>

namespace mm9r::item_meter {

// G3a: what the loot screen holds when it opens (every item: identified, broken, difficulty), who could identify it,
// and each right click on it (what was done, the item after). Reads only; the hooks are loot_identify's.
void install();
bool on();
void set_cshell(uintptr_t base);
// After the chest list is filled; green = rows we turned green (-1 = LootIdentify off).
void loot_opened(const void* screen, int green);
void right_click(bool chest, const uint8_t* item, const char* action);

}  // namespace mm9r::item_meter
