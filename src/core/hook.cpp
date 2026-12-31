#include "core/hook.h"

#include <windows.h>

#include <MinHook.h>

#include <cstring>

#include "core/log.h"

namespace core::hook {
namespace {
Stats g_stats;

// One MinHook initialization for every installer: a second MH_Initialize returns
// MH_ERROR_ALREADY_INITIALIZED, which in the reference project made every hook skip itself.
bool ready() {
  static const bool ok = [] {
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) CORE_LOG("hook: MH_Initialize failed (%d)", int(st));
    return st == MH_OK || st == MH_ERROR_ALREADY_INITIALIZED;
  }();
  return ok;
}

bool readable(const void* p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi;
  if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
  if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
  return reinterpret_cast<uintptr_t>(p) + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

bool skip(const char* kind, const char* name, uintptr_t addr, const char* reason) {
  ++g_stats.skipped;
  CORE_LOG("%s: %s at %08x skipped: %s", kind, name, unsigned(addr), reason);
  return false;
}
}  // namespace

const Stats& stats() { return g_stats; }

bool install(uintptr_t addr, const uint8_t* expect, size_t expect_len, void* detour, void** original,
             const char* name) {
  auto* target = reinterpret_cast<void*>(addr);
  if (!ready()) return skip("hook", name, addr, "MinHook not initialized");
  if (!readable(target, expect_len)) return skip("hook", name, addr, "address not mapped");
  if (std::memcmp(target, expect, expect_len) != 0) return skip("hook", name, addr, "unexpected code");
  if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK)
    return skip("hook", name, addr, "MinHook failed");
  ++g_stats.installed;
  CORE_LOG("hook: %s at %08x installed", name, unsigned(addr));
  return true;
}

bool remove(uintptr_t addr, const char* name) {
  auto* target = reinterpret_cast<void*>(addr);
  const MH_STATUS dis = MH_DisableHook(target);
  const MH_STATUS rem = MH_RemoveHook(target);
  CORE_LOG("hook: %s at %08x removed (disable %d, remove %d)", name, unsigned(addr), int(dis), int(rem));
  return rem == MH_OK;
}

bool install_api(void* target, void* detour, void** original, const char* name) {
  const auto addr = reinterpret_cast<uintptr_t>(target);
  if (!ready()) return skip("hook", name, addr, "MinHook not initialized");
  if (!target) return skip("hook", name, addr, "export not found");
  if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK)
    return skip("hook", name, addr, "MinHook failed");
  ++g_stats.installed;
  CORE_LOG("hook: %s at %08x installed", name, unsigned(addr));
  return true;
}

bool swap_slot(void** slot, void* replacement, void** original, const char* module, const char* name) {
  const auto addr = reinterpret_cast<uintptr_t>(slot);
  if (!readable(slot, sizeof(void*))) return skip("hook", name, addr, "slot not mapped");
  void* cur = *slot;
  if (cur == replacement) return true;
  HMODULE owner = nullptr;
  if (!cur || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  static_cast<const char*>(cur), &owner))
    return skip("hook", name, addr, "slot does not point into a module");
  char path[MAX_PATH];
  GetModuleFileNameA(owner, path, MAX_PATH);
  const char* file = std::strrchr(path, '\\');
  file = file ? file + 1 : path;
  if (_stricmp(file, module) != 0) return skip("hook", name, addr, "slot points into another module");
  *original = cur;
  *slot = replacement;
  ++g_stats.installed;
  CORE_LOG("hook: %s slot at %08x installed", name, unsigned(addr));
  return true;
}

bool swap_table(void** table, int count, void* const* replacements, void** originals, const char* module,
                const char* name) {
  const auto addr = reinterpret_cast<uintptr_t>(table);
  if (count <= 0 || !readable(table, count * sizeof(void*))) return skip("hook", name, addr, "table not mapped");
  for (int i = 0; i < count; ++i) {
    HMODULE owner = nullptr;
    if (!table[i] || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                         static_cast<const char*>(table[i]), &owner))
      return skip("hook", name, addr, "a slot does not point into a module");
    char path[MAX_PATH];
    GetModuleFileNameA(owner, path, MAX_PATH);
    const char* file = std::strrchr(path, '\\');
    file = file ? file + 1 : path;
    if (_stricmp(file, module) != 0) return skip("hook", name, addr, "a slot points into another module");
  }
  DWORD old = 0;
  if (!VirtualProtect(table, count * sizeof(void*), PAGE_READWRITE, &old))
    return skip("hook", name, addr, "VirtualProtect failed");
  for (int i = 0; i < count; ++i) {
    originals[i] = table[i];
    table[i] = replacements[i];
  }
  VirtualProtect(table, count * sizeof(void*), old, &old);
  ++g_stats.installed;
  CORE_LOG("hook: %s table at %08x (%d slots, %s) installed", name, unsigned(addr), count, module);
  return true;
}

bool patch(uintptr_t addr, const uint8_t* expect, size_t expect_len, const uint8_t* replace, size_t replace_len,
           const char* name) {
  auto* target = reinterpret_cast<uint8_t*>(addr);
  if (!readable(target, expect_len)) return skip("patch", name, addr, "address not mapped");
  if (std::memcmp(target, expect, expect_len) != 0) return skip("patch", name, addr, "unexpected code");
  DWORD old = 0;
  if (!VirtualProtect(target, replace_len, PAGE_EXECUTE_READWRITE, &old))
    return skip("patch", name, addr, "VirtualProtect failed");
  std::memcpy(target, replace, replace_len);
  VirtualProtect(target, replace_len, old, &old);
  FlushInstructionCache(GetCurrentProcess(), target, replace_len);
  ++g_stats.installed;
  CORE_LOG("patch: %s at %08x applied", name, unsigned(addr));
  return true;
}

}  // namespace core::hook
