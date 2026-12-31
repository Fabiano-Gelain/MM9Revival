#pragma once

#include <string>

// Crash report (F6c, D596): after a fatal dump, one zip a player can attach to an issue. Nothing is sent by itself.
namespace report {

// Zips the dump with mm9revival.log and mm9revival.ini of the dump's folder into crash_reports\<dump name>.zip and
// keeps the newest 5 zips and 5 small dumps. "" on failure. Call after the game's process ended (its log is complete).
std::wstring make(const std::wstring& dump);

// Tells the player where the zip is and how to send it; offers to open the folder.
void show(const std::wstring& zip);

}  // namespace report
