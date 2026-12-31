#pragma once

#include <windows.h>

#include <string>

// Starting the game (D485, D597): through GOG Galaxy when Galaxy installed this copy, so that it counts the hours played;
// directly otherwise. What happened goes to mm9revival\launcher.log.
namespace play {

// GalaxyClient.exe, "" when Galaxy is not installed, did not install this folder's game, or [Launcher] Galaxy=0.
std::wstring galaxy_client(const std::wstring& game);

// Galaxy's own shortcut command for this game.
std::wstring galaxy_command(const std::wstring& client, const std::wstring& game);

// Asks Galaxy (client not empty) or starts lithtech.exe. False if no process could be started. *process gets the game's
// handle on a direct start (the caller closes it), null through Galaxy, which starts the game later by itself.
bool start(const std::wstring& game, const std::wstring& client, HANDLE* process);

// The process id of this folder's running lithtech.exe, 0 when there is none.
DWORD running(const std::wstring& game);

// A visible top-level window of the process, or null.
HWND window_of(DWORD pid);

void log_open(const std::wstring& game);  // a new launcher.log
void log(const char* fmt, ...);

}  // namespace play
