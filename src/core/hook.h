#pragma once

#include <cstddef>
#include <cstdint>

namespace core::hook {

// Every hook and patch goes through these; each logs "installed"/"applied" or "skipped: <reason>".
// Counts are read by the startup summary line.
struct Stats {
  int installed = 0;
  int skipped = 0;
};
const Stats& stats();

// Detours code at addr (fixed image base) only if its first bytes equal `expect`, so another build of
// the target is left untouched.
bool install(uintptr_t addr, const uint8_t* expect, size_t expect_len, void* detour, void** original,
             const char* name);

// Removes a detour made by install() (code bytes restored). Needed before the target's module is unloaded:
// a hook left in a freed module would be stale when the module loads again (a renderer DLL reload).
bool remove(uintptr_t addr, const char* name);

// Detours a system DLL export (no byte check: its code differs between Windows builds).
bool install_api(void* target, void* detour, void** original, const char* name);

// Overwrites code at addr with `replace` only if it holds `expect`.
bool patch(uintptr_t addr, const uint8_t* expect, size_t expect_len, const uint8_t* replace, size_t replace_len,
           const char* name);

// Replaces a function pointer in a table (an interface or callback struct) only if it currently points
// into the module named `module` (file name, case-insensitive). If the slot already holds `replacement`
// (the table was filled again and swapped again), *original is kept. Logged like the other hooks.
bool swap_slot(void** slot, void* replacement, void** original, const char* module, const char* name);

// Replaces count consecutive slots of a table (a COM vtable) only if every slot points into `module`;
// originals receive the old pointers. One log line for the whole table.
bool swap_table(void** table, int count, void* const* replacements, void** originals, const char* module,
                const char* name);

template <size_t N, size_t M>
bool patch(uintptr_t addr, const uint8_t (&expect)[N], const uint8_t (&replace)[M], const char* name) {
  return patch(addr, expect, N, replace, M, name);
}

template <size_t N>
bool install(uintptr_t addr, const uint8_t (&expect)[N], void* detour, void** original, const char* name) {
  return install(addr, expect, N, detour, original, name);
}

}  // namespace core::hook
