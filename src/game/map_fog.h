#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/map_flags.h"

namespace mm9r::map_fog {

// Explored areas of the map screen (G2b2, D421, D423, D425; docs/research/map_screen.md "Exploration"): the party's
// position is recorded while a world is drawn, per world and floor; each save has its record in
// <game>\mm9revival\maps\<save>.map (written after SaveGame, read after a load, forgotten at a new game). Files whose
// save is gone are deleted at the next save. Recording is always on; [Game] MapFog=0 only shows the whole map.
// meter (`map_fog`): logs first positions after a world load, floor changes, files, and what each opening reveals.
void install(bool meter);

// The save functions' detours call these (game thread). begin before any load (no recording until the new world is
// up), then end with the result; saved after a SaveGame that worked.
void load_begin();
void load_end(const char* name, bool ok);
void saved(const char* name);

// Alpha per pixel of a map image for the current world: 255 = explored. box = the world limits the map screen got
// (min x, max x, min z, max z); image = path of the picture (its last letter is checked against our floor).
// Empty when the fog is off.
std::vector<uint8_t> alpha(const std::string& world, const std::string& image, const int32_t box[4], int w, int h,
                           bool flipped);

// Flags of the current game (G2b3), kept in the same record files. Null when the record is off (cshell differs).
core::map_flags::Flags* flags();
// The map the party is on now: what a flag placed on the open map screen belongs to.
core::map_fog::Key here(const std::string& world);

}  // namespace mm9r::map_fog
