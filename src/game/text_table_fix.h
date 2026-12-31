#pragma once

#include <windows.h>

namespace mm9r::text_table_fix {

// Crash after talking to some NPCs (F2.6, docs/research/emulate_heap.md), a stock game bug in cshell.dll and
// object.lto: the text table loader (.csv / .rude) reads the file into a buffer of exactly its size, without a
// terminating zero, then its parser scans strings to the zero. It runs past the end; when a line feed byte (0a)
// comes before the next zero, such as the size byte in the heap header of the block behind it, the parser makes one
// more row and writes 00 over that byte, and freeing that block crashes.
// The fix: the loader's buffer allocation asks for 4 more bytes and zeroes them (a byte-checked call in each module,
// patched as the module is mapped, before it reads any table).
// [Fixes] TextTables=1 (default) | 0 = stock. Logged "text_table:".
void install();

// Patches a mapped module if its name is one of the two (also for the tests). True = patched.
bool patch_module(HMODULE module, const wchar_t* file_name);

}  // namespace mm9r::text_table_fix
