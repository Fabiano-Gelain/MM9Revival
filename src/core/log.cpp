#include "core/log.h"

#include <windows.h>

#include <share.h>

#include <cstdarg>
#include <cstdio>
#include <cwchar>

namespace core::log {
namespace {
std::FILE* g_file = nullptr;
DWORD g_t0 = 0;
// A critical section, not std::mutex: the log is written from DllMain and from exception handlers,
// where the CRT's mutex initialization order is not guaranteed.
CRITICAL_SECTION g_cs;
INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

BOOL CALLBACK init_cs(PINIT_ONCE, PVOID, PVOID*) {
  InitializeCriticalSection(&g_cs);
  return TRUE;
}
// Bounded wait: at process exit other threads are killed, possibly while holding the lock, and the
// final lines are written from DLL_PROCESS_DETACH; better to lose a line than to hang the exit.
bool lock() {
  InitOnceExecuteOnce(&g_once, init_cs, nullptr, nullptr);
  for (int i = 0; i < 500; ++i) {
    if (TryEnterCriticalSection(&g_cs)) return true;
    Sleep(1);
  }
  return false;
}
void unlock() { LeaveCriticalSection(&g_cs); }
}  // namespace

void init(const wchar_t* path) {
  if (!lock()) return;
  if (!g_file) {
    wchar_t prev[MAX_PATH];
    wcscpy_s(prev, path);
    if (wchar_t* dot = wcsrchr(prev, L'.')) *dot = 0;
    wcscat_s(prev, L".prev.log");
    MoveFileExW(path, prev, MOVEFILE_REPLACE_EXISTING);
    g_file = _wfsopen(path, L"w", _SH_DENYWR);
    if (!g_file) {
      // Still held (a process left over from an exit hang, crashes_guards.md): this session writes <name>.<pid>.log.
      wchar_t alt[MAX_PATH];
      wcscpy_s(alt, path);
      if (wchar_t* dot = wcsrchr(alt, L'.')) *dot = 0;
      wchar_t tail[32];
      swprintf_s(tail, L".%lu.log", GetCurrentProcessId());
      wcscat_s(alt, tail);
      g_file = _wfsopen(alt, L"w", _SH_DENYWR);
    }
    g_t0 = GetTickCount();
  }
  unlock();
}

void shutdown() {
  if (!lock()) return;
  if (g_file) std::fclose(g_file);
  g_file = nullptr;
  unlock();
}

bool is_open() { return g_file != nullptr; }

void write(const char* fmt, ...) {
  if (!lock()) return;
  if (g_file) {
    // Milliseconds since the log opened: sessions are compared by relative time.
    std::fprintf(g_file, "[%9lu] ", GetTickCount() - g_t0);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(g_file, fmt, args);
    va_end(args);
    std::fputc('\n', g_file);
    std::fflush(g_file);
  }
  unlock();
}

bool allow(uint32_t& last_tick, uint32_t interval_ms) {
  const uint32_t now = GetTickCount();
  if (last_tick != 0 && now - last_tick < interval_ms) return false;
  last_tick = now ? now : 1;
  return true;
}

}  // namespace core::log
