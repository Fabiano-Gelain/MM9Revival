#pragma once

#include <windows.h>

namespace core {

// Replaces module's import of dll!func with hook (logged like the other hooks). Returns the original
// pointer, or null if the module does not import it.
void* patch_iat(HMODULE module, const char* dll, const char* func, void* hook);

}  // namespace core
