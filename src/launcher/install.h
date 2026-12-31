#pragma once

#include <string>
#include <vector>

// Install and uninstall (F6c, D478, D479, D594, D595). The package is a zip extracted into the game folder: only
// MM9Revival.exe lands in the root, everything else in mm9revival\, so the zip never overwrites a game file. The
// launcher puts the hook DLL in place; Uninstall.exe takes everything back. State: mm9revival\install.ini.
namespace install {

// --- hook DLL (dinput.dll in the game root)
enum class Hook {
  ready,         // already ours and equal to the package's (or no package copy, but ours is in place)
  installed,     // copied from mm9revival\dinput.dll
  replaced,      // the same, and an unknown dinput.dll was renamed (kept), named in `kept`
  missing,       // no package copy and none of ours in place
  blocked,       // a file could not be renamed or written (game running, folder protected)
};
struct HookResult {
  Hook state;
  std::wstring kept;
};
HookResult put_hook(const std::wstring& game);

// mm9revival.ini from mm9revival.default.ini when the player has none. False if it could not be written.
bool put_settings(const std::wstring& game);

// --- desktop shortcut
struct Desktop {
  std::vector<std::wstring> dirs;  // the first one is the player's own (ours goes there), then the shared one
};
Desktop system_desktop();

// Shortcuts on the desktop that start this game through GOG Galaxy.
std::vector<std::wstring> galaxy_shortcuts(const Desktop& d);

enum class Ask { nothing, replace, replace_again, create };
Ask question(const std::wstring& game, const Desktop& d);
// The player's answer: yes = Galaxy's shortcuts move to mm9revival\shortcut and ours is made. never = do not ask again.
// False if something could not be done.
bool answer(const std::wstring& game, const Desktop& d, bool yes, bool never);

// --- saves the stock game cannot list (saves_state.md "Slots"): its Load Game crashes on a slot over 9, which the mod
// gives. An uninstall moves them, with their minisaves, to SaveGames\MM9Revival; the launcher brings them back.
std::vector<std::wstring> mod_saves(const std::wstring& game);  // their .HDR paths in SaveGames
// Moves every save in that folder back. A name taken meanwhile gets " (2)"; a save whose slot is in use stays.
// Returns the names that could not come back.
std::vector<std::wstring> restore_saves(const std::wstring& game);

// --- uninstall
// `user_data`: settings, map flags, map fog and screenshots go too. Saves are never deleted; those of mod_saves() are
// moved first, and if one cannot be, nothing else is touched. Returns the files that could not be moved, removed or put
// back (empty = all done).
std::vector<std::wstring> remove(const std::wstring& game, bool user_data);

// True if a process runs one of the game folder's executables (lithtech.exe, MM9Revival.exe).
bool in_use(const std::wstring& game);

}  // namespace install
