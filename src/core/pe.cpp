#include "core/pe.h"

#include <cstdio>
#include <cstring>

namespace core::pe {
namespace {
const IMAGE_NT_HEADERS* nt(HMODULE m) {
  auto* base = reinterpret_cast<const BYTE*>(m);
  return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
}
}  // namespace

uint32_t timestamp(HMODULE m) { return m ? nt(m)->FileHeader.TimeDateStamp : 0; }
uint32_t image_size(HMODULE m) { return m ? nt(m)->OptionalHeader.SizeOfImage : 0; }

void module_name(HMODULE m, char* out, size_t n) {
  wchar_t path[MAX_PATH];
  const DWORD len = GetModuleFileNameW(m, path, MAX_PATH);
  if (!len) {
    std::snprintf(out, n, "?");
    return;
  }
  const wchar_t* slash = wcsrchr(path, L'\\');
  WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : path, -1, out, int(n), nullptr, nullptr);
}

void where(uintptr_t addr, char* out, size_t n) {
  HMODULE m = nullptr;
  if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(addr), &m) && m) {
    char name[MAX_PATH];
    module_name(m, name, sizeof(name));
    std::snprintf(out, n, "%s+%lx", name, static_cast<unsigned long>(addr - reinterpret_cast<uintptr_t>(m)));
  } else {
    std::snprintf(out, n, "%08lx", static_cast<unsigned long>(addr));
  }
}

}  // namespace core::pe
