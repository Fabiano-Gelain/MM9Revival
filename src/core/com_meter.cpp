#include "core/com_meter.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "core/hook.h"
#include "core/log.h"

namespace core::com_meter {
namespace {

constexpr int kMaxVtables = 48;
constexpr int kMaxSlots = 64;
constexpr int kThunkSize = 24;
constexpr int kMaxTyped = 64;
constexpr int kMaxIfaces = 16;
constexpr int kMaxThreads = 8;

struct Vtable {
  void** table;
  const Iface* iface;
  uintptr_t owner_lo, owner_hi;
  void* orig[kMaxSlots];
};

struct Typed {
  const Iface* iface;
  int slot;
  void* hook;
};

// Shared with the thunks: they push their id (vt * kMaxSlots + slot) and jump through g_target[id].
void* g_target[kMaxVtables * kMaxSlots];
volatile LONG64 g_calls[kMaxVtables * kMaxSlots];
volatile LONG64 g_internal[kMaxVtables * kMaxSlots];
Vtable g_vt[kMaxVtables];
volatile LONG g_vt_count = 0;
uint8_t* g_thunks = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;
Typed g_typed[kMaxTyped];
int g_typed_count = 0;
FirstSeenFn g_first_seen = nullptr;

// First external call per interface slot (interfaces may have several vtables).
const Iface* g_ifaces[kMaxIfaces];
volatile LONG g_seen[kMaxIfaces][kMaxSlots];
int g_iface_count = 0;

// Modules that implement wrapped vtables: calls coming from any of them are internal.
constexpr int kMaxOwners = 8;
uintptr_t g_owner_lo[kMaxOwners], g_owner_hi[kMaxOwners];
volatile LONG g_owner_count = 0;
thread_local bool t_last_internal = false;

bool from_owner(uintptr_t ret) {
  const LONG n = g_owner_count;
  for (int i = 0; i < n; ++i)
    if (ret >= g_owner_lo[i] && ret < g_owner_hi[i]) return true;
  return false;
}

volatile LONG g_thread_id[kMaxThreads];
volatile LONG64 g_thread_calls[kMaxThreads];

int iface_index(const Iface* f) {
  for (int i = 0; i < g_iface_count; ++i)
    if (g_ifaces[i] == f) return i;
  if (g_iface_count == kMaxIfaces) return -1;
  g_ifaces[g_iface_count] = f;
  return g_iface_count++;
}

void count_thread() {
  const LONG tid = static_cast<LONG>(GetCurrentThreadId());
  for (int i = 0; i < kMaxThreads; ++i) {
    LONG cur = g_thread_id[i];
    if (cur == 0) cur = InterlockedCompareExchange(&g_thread_id[i], tid, 0);
    if (cur == 0 || cur == tid) {
      InterlockedIncrement64(&g_thread_calls[i]);
      return;
    }
  }
}

extern "C" void __cdecl com_meter_record(unsigned id, uintptr_t ret) {
  const Vtable& v = g_vt[id / kMaxSlots];
  t_last_internal = from_owner(ret);
  if (t_last_internal) {
    InterlockedIncrement64(&g_internal[id]);
    return;
  }
  InterlockedIncrement64(&g_calls[id]);
  count_thread();
  const int slot = static_cast<int>(id % kMaxSlots);
  int fi = -1;
  for (int i = 0; i < g_iface_count; ++i)
    if (g_ifaces[i] == v.iface) fi = i;
  if (fi >= 0 && g_seen[fi][slot] == 0 && InterlockedExchange(&g_seen[fi][slot], 1) == 0 && g_first_seen)
    g_first_seen(v.iface, slot, ret);
}

// push dword [esp]; push id; call com_meter_record; add esp, 8; jmp dword [g_target + id*4]
void emit_thunk(uint8_t* p, unsigned id) {
  p[0] = 0xff; p[1] = 0x34; p[2] = 0x24;
  p[3] = 0x68; std::memcpy(p + 4, &id, 4);
  p[8] = 0xe8;
  const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&com_meter_record) -
                                           reinterpret_cast<uintptr_t>(p + 13));
  std::memcpy(p + 9, &rel, 4);
  p[13] = 0x83; p[14] = 0xc4; p[15] = 0x08;
  p[16] = 0xff; p[17] = 0x25;
  void** slot = &g_target[id];
  std::memcpy(p + 18, &slot, 4);
  p[22] = 0xcc; p[23] = 0xcc;
}

int find_vt(void** table) {
  const LONG n = g_vt_count;
  for (int i = 0; i < n; ++i)
    if (g_vt[i].table == table) return i;
  return -1;
}

void* typed_hook(const Iface* f, int slot) {
  for (int i = 0; i < g_typed_count; ++i)
    if (g_typed[i].iface == f && g_typed[i].slot == slot) return g_typed[i].hook;
  return nullptr;
}

}  // namespace

void set_first_seen(FirstSeenFn fn) { g_first_seen = fn; }

void set_typed(const Iface* iface, int slot, void* hook) {
  AcquireSRWLockExclusive(&g_lock);
  if (g_typed_count < kMaxTyped) g_typed[g_typed_count++] = {iface, slot, hook};
  ReleaseSRWLockExclusive(&g_lock);
}

bool wrap(void* obj, const Iface* iface) {
  if (!obj || !iface || iface->count > kMaxSlots) return false;
  void** table = *static_cast<void***>(obj);
  if (find_vt(table) >= 0) return true;
  AcquireSRWLockExclusive(&g_lock);
  bool ok = find_vt(table) >= 0;
  if (!ok && g_vt_count < kMaxVtables && iface_index(iface) >= 0) {
    if (!g_thunks)
      g_thunks = static_cast<uint8_t*>(VirtualAlloc(nullptr, kMaxVtables * kMaxSlots * kThunkSize,
                                                    MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    HMODULE owner = nullptr;
    if (g_thunks && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       static_cast<const char*>(table[iface->count > 3 ? 3 : 0]), &owner)) {
      const int vi = g_vt_count;
      Vtable& v = g_vt[vi];
      v.table = table;
      v.iface = iface;
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(owner);
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(owner) + dos->e_lfanew);
      v.owner_lo = reinterpret_cast<uintptr_t>(owner);
      v.owner_hi = v.owner_lo + nt->OptionalHeader.SizeOfImage;
      char file[MAX_PATH];
      GetModuleFileNameA(owner, file, MAX_PATH);
      const char* base = std::strrchr(file, '\\');
      base = base ? base + 1 : file;
      void* repl[kMaxSlots];
      for (int s = 0; s < iface->count; ++s) {
        const unsigned id = static_cast<unsigned>(vi * kMaxSlots + s);
        uint8_t* t = g_thunks + id * kThunkSize;
        emit_thunk(t, id);
        repl[s] = t;
      }
      FlushInstructionCache(GetCurrentProcess(), g_thunks, kMaxVtables * kMaxSlots * kThunkSize);
      char name[96];
      std::snprintf(name, sizeof(name), "com_meter %s", iface->name);
      if (hook::swap_table(table, iface->count, repl, v.orig, base, name)) {
        bool known = false;
        for (int i = 0; i < g_owner_count; ++i) known |= g_owner_lo[i] == v.owner_lo;
        if (!known && g_owner_count < kMaxOwners) {
          g_owner_lo[g_owner_count] = v.owner_lo;
          g_owner_hi[g_owner_count] = v.owner_hi;
          InterlockedIncrement(&g_owner_count);
        }
        for (int s = 0; s < iface->count; ++s) {
          void* h = typed_hook(iface, s);
          g_target[vi * kMaxSlots + s] = h ? h : v.orig[s];
        }
        InterlockedIncrement(&g_vt_count);
        ok = true;
      } else {
        v = Vtable{};
      }
    }
  }
  ReleaseSRWLockExclusive(&g_lock);
  return ok;
}

bool last_internal() { return t_last_internal; }

void* original(const void* obj, int slot) {
  if (!obj || slot < 0 || slot >= kMaxSlots) return nullptr;
  const int vi = find_vt(*static_cast<void** const*>(obj));
  return vi < 0 ? nullptr : g_vt[vi].orig[slot];
}

const Iface* iface_of(const void* obj) {
  if (!obj) return nullptr;
  const int vi = find_vt(*static_cast<void** const*>(obj));
  return vi < 0 ? nullptr : g_vt[vi].iface;
}

int totals(MethodTotal* out, int max) {
  int n = 0;
  for (int f = 0; f < g_iface_count; ++f) {
    const Iface* iface = g_ifaces[f];
    for (int s = 0; s < iface->count; ++s) {
      uint64_t calls = 0, internal = 0;
      for (int v = 0; v < g_vt_count; ++v)
        if (g_vt[v].iface == iface) {
          calls += g_calls[v * kMaxSlots + s];
          internal += g_internal[v * kMaxSlots + s];
        }
      if ((calls || internal) && n < max) out[n++] = {iface, s, calls, internal};
    }
  }
  return n;
}

Summary summary() {
  Summary s{};
  s.vtables = g_vt_count;
  for (int i = 0; i < kMaxVtables * kMaxSlots; ++i) s.calls += g_calls[i];
  for (int i = 0; i < kMaxThreads && g_thread_id[i]; ++i) {
    s.thread_id[i] = static_cast<unsigned long>(g_thread_id[i]);
    s.thread_calls[i] = g_thread_calls[i];
    s.threads = i + 1;
  }
  return s;
}

void reset_for_test() {
  AcquireSRWLockExclusive(&g_lock);
  for (int i = 0; i < g_vt_count; ++i) {
    Vtable& v = g_vt[i];
    // Only tables inside a module image are restored: a runtime may build a vtable in heap memory
    // (the system D3DIM700 device does) and free it with the object.
    HMODULE m = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<const char*>(v.table), &m)) {
      DWORD old = 0;
      VirtualProtect(v.table, v.iface->count * sizeof(void*), PAGE_READWRITE, &old);
      for (int s = 0; s < v.iface->count; ++s) v.table[s] = v.orig[s];
      VirtualProtect(v.table, v.iface->count * sizeof(void*), old, &old);
    }
    v = Vtable{};
  }
  g_vt_count = 0;
  std::memset(const_cast<LONG64*>(g_calls), 0, sizeof(g_calls));
  std::memset(const_cast<LONG64*>(g_internal), 0, sizeof(g_internal));
  std::memset(const_cast<LONG*>(&g_seen[0][0]), 0, sizeof(g_seen));
  std::memset(const_cast<LONG*>(g_thread_id), 0, sizeof(g_thread_id));
  std::memset(const_cast<LONG64*>(g_thread_calls), 0, sizeof(g_thread_calls));
  g_iface_count = 0;
  g_typed_count = 0;
  g_owner_count = 0;
  ReleaseSRWLockExclusive(&g_lock);
}

}  // namespace core::com_meter
