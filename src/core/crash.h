#pragma once

#include <cstdint>
#include <string>

#include "core/hotkey.h"

namespace core::crash {

struct Settings {
  std::wstring dump_dir;     // existing folder for .dmp files
  std::wstring dump_prefix;  // file name prefix, e.g. L"game_"
  int dump_mode = 1;         // 0 = no dump, 1 = small (globals + stack-referenced memory), 2 = full memory
  int report = 0;            // after a fatal small dump the helper makes a report: 1 = file + message, 2 = file only
  uintptr_t code_lo = 0, code_hi = 0;  // main exe code range: stack values inside it are listed as return candidates
  std::wstring helper_exe;  // dump helper (src/crashdump); empty or missing = dumps written in-process
};

// Observes, never swallows (every handler returns CONTINUE_SEARCH / chains on):
// - a vectored handler logs the first fault at each address (registers, ebp chain, stack code refs);
//   fail-fast codes (heap corruption, stack overrun, stack overflow) also get a dump there, because the
//   unhandled-exception filter never runs for them;
// - the top-level filter writes a minidump for any other fatal exception. SetUnhandledExceptionFilter is
//   detoured so a filter set later by the game's modules is chained below ours instead of replacing it.
void install(const Settings& s);

// Writes a dump of the live process now (tag goes into the file name), from a separate thread.
void write_dump(const wchar_t* tag, bool full);

// Polls `key` from its own thread and writes a full-memory snapshot on each press (live state for
// offline inspection, e.g. a soft lock). Only when a window of this process is in the foreground.
void start_snapshot_key(const Hotkey& key);

}  // namespace core::crash
