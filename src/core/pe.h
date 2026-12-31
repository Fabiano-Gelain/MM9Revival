#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>

namespace core::pe {

// Header facts of a loaded module (the build stamp).
uint32_t timestamp(HMODULE m);
uint32_t image_size(HMODULE m);

// File name (no directory) of a module, UTF-8.
void module_name(HMODULE m, char* out, size_t n);

// "module+offset" for any address, or the bare address outside every module.
void where(uintptr_t addr, char* out, size_t n);

}  // namespace core::pe
