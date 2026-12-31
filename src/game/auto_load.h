#pragma once

#include <cstdint>

namespace mm9r::auto_load {

// Automatic A/B runs (F3.3a, D53): once the main menu has been on screen for a moment, loads a save through
// the game's own load function (cshell LoadGame 0x100a8470, the call the main menu's quick load makes), waits
// for the world, asks the shot meter for screenshots at given world frames and ends the process.
// [Debug] AutoLoad=<save name without extension> (empty = off), AutoLoadShots=180,600 (world frames),
// AutoLoadQuit=N (world frames; 0 = stay). [Game] SkipIntro=1 skips each start movie (3DO, New World logos, intro)
// as soon as it plays, with the screen's own skip method (as a key press), until the main menu shows; later
// movies are not touched. Works without AutoLoad. AutoLoad=@menu loads nothing: frames count from the main menu
// on, and AutoLoadKeys/Clicks/Shots/Quit use those frames (menu and character creation runs, F4.3b).
// docs/research/saves_state.md.
// The game's addresses are used only after the byte checks pass (logged "auto_load:").
void install();

// Current world path (cshell 0x10173620, e.g. "worlds\isleofashes"); "" before cshell is checked or loaded.
const char* world_name();
// World frames since the automatic load's world came up (0 without AutoLoad).
unsigned world_frames();
// The screen manager's current screen is a movie screen (vtable slot 85 = the movie update): intro, logos, the
// new-game and ending movies. False when unknown (cshell not checked yet).
bool movie_screen_current();
// The current screen is the treasure (loot) screen: vtable 0x100c13a0 whose slot 68 is its init 0x1002cf30 (the
// screen photo it uses as background, hud_ui.md "Loot screen"). False when unknown.
bool loot_screen_current();

}  // namespace mm9r::auto_load
