#include "game/text_table_fix.h"

#include <winternl.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"

namespace mm9r::text_table_fix {
namespace {

constexpr size_t kExtra = 4;

using CshellAllocFn = void*(__cdecl*)(size_t, const char*, int);  // debug allocator: size, source file, line
using ObjectAllocFn = void*(__cdecl*)(size_t);                    // operator new

CshellAllocFn g_cshell_alloc = nullptr;
ObjectAllocFn g_object_alloc = nullptr;
std::atomic<uint32_t> g_cshell_tables{0}, g_object_tables{0};

void* terminate(void* p, size_t n, std::atomic<uint32_t>& count, const char* module) {
  if (p) std::memset(static_cast<uint8_t*>(p) + n, 0, kExtra);
  if (count.fetch_add(1, std::memory_order_relaxed) == 0)
    CORE_LOG("text_table: %s: first table text terminated (%u bytes)", module, unsigned(n));
  return p;
}

void* __cdecl cshell_alloc(size_t n, const char* file, int line) {
  return terminate(g_cshell_alloc(n + kExtra, file, line), n, g_cshell_tables, "cshell.dll");
}

void* __cdecl object_alloc(size_t n) {
  return terminate(g_object_alloc(n + kExtra), n, g_object_tables, "object.lto");
}

struct Site {
  const wchar_t* module;
  uintptr_t call_rva;   // the text buffer allocation in the table loader
  uint8_t expect[9];    // call rel32 + mov ecx, [esp+n]
  void* thunk;
  void** original;
  const char* name;
};

// cshell.dll loader 0x10055e40, object.lto loader 0x10057390 (image base 0x10000000).
const Site kSites[] = {
    {L"cshell.dll", 0x55e88, {0xe8, 0x93, 0x74, 0x03, 0x00, 0x8b, 0x4c, 0x24, 0x14},
     reinterpret_cast<void*>(&cshell_alloc), reinterpret_cast<void**>(&g_cshell_alloc),
     "text table buffer (cshell.dll+55e88)"},
    {L"object.lto", 0x573ce, {0xe8, 0x5a, 0x37, 0x08, 0x00, 0x8b, 0x4c, 0x24, 0x0c},
     reinterpret_cast<void*>(&object_alloc), reinterpret_cast<void**>(&g_object_alloc),
     "text table buffer (object.lto+573ce)"},
};

// ntdll's loader notification (documented, no header): runs after the module is mapped and relocated, before its
// entry point.
struct DllLoaded {
  ULONG flags;
  const UNICODE_STRING* full_name;
  const UNICODE_STRING* base_name;
  void* base;
  ULONG size;
};
using NotifyFn = void(CALLBACK*)(ULONG, const DllLoaded*, void*);
using RegisterFn = LONG(NTAPI*)(ULONG, NotifyFn, void*, void**);

void CALLBACK on_dll(ULONG reason, const DllLoaded* d, void*) {
  if (reason != 1 || !d || !d->base_name || !d->base_name->Buffer) return;
  wchar_t name[32];
  const size_t n = d->base_name->Length / sizeof(wchar_t);
  if (n >= sizeof name / sizeof name[0]) return;
  std::memcpy(name, d->base_name->Buffer, n * sizeof(wchar_t));
  name[n] = 0;
  patch_module(static_cast<HMODULE>(d->base), name);
}

}  // namespace

bool patch_module(HMODULE module, const wchar_t* file_name) {
  for (const Site& s : kSites) {
    if (_wcsicmp(file_name, s.module) != 0) continue;
    const uintptr_t at = reinterpret_cast<uintptr_t>(module) + s.call_rva;
    int32_t rel;
    std::memcpy(&rel, s.expect + 1, 4);
    *s.original = reinterpret_cast<void*>(at + 5 + rel);  // set first: the patched call may run at once
    uint8_t repl[5] = {0xe8};
    rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(s.thunk) - (at + 5));
    std::memcpy(repl + 1, &rel, 4);
    return core::hook::patch(at, s.expect, sizeof s.expect, repl, sizeof repl, s.name);
  }
  return false;
}

void install() {
  const bool on = core::ini::get_bool("Fixes", "TextTables", true);
  CORE_LOG("text_table: %s ([Fixes] TextTables)", on ? "on" : "OFF: stock (some NPC talks can crash)");
  if (!on) return;
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  const auto reg = reinterpret_cast<RegisterFn>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
  void* cookie = nullptr;
  if (!reg || reg(0, &on_dll, nullptr, &cookie) != 0) CORE_LOG("text_table: no loader notification, fix off");
}

}  // namespace mm9r::text_table_fix
