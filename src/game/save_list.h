#pragma once

namespace mm9r::save_list {

// More saves (G1b1, D409, D411-D413; docs/research/saves_state.md "Slots" and "Save list"). cshell.dll hooks,
// byte-checked, installed once cshell is loaded:
// - list fill (0x10038730) replaced: every savegames\*.hdr listed by file (core/save_list.h layout), rows 0-1 fixed
//   (quicksave, autosave), rows 2-9 scroll (wheel, Up/Down one row, PgUp/PgDn eight; our window procedure only);
// - SaveGame (0x100a80e0) from the save screen: slot = a slot no other save uses (the stock passes the row);
// - loads from the load screen (LoadGame, LoadSavedGame through auto_load, and 0x100a8690): slot = the save's own
//   .HDR slot (the stock passes the row);
// - delete (0x10038cf0): the list is read again.
// meter (`save_list`): logs the list, each scroll, each save/load slot change.
void install(bool meter);

// Load slot for a load call made by the load screen (ret = the call's return address); other callers: slot as is.
char screen_load_slot(const char* name, char slot, void* ret);

// SaveGame detour owner is this module; the save meter wraps the original through this type.
using SaveGameFn = char(__cdecl*)(const char*, char);

}  // namespace mm9r::save_list
