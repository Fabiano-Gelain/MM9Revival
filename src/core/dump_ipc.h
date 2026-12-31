#pragma once

#include <windows.h>

#include <cstdint>

namespace core::dump_ipc {

// Shared between the observed process and the dump helper process (one page, file mapping).
// The observed side fills a request and signals; the helper writes the dump from outside, so a crashed
// process whose heap or loader lock is held by the faulting thread still gets its dump.
struct Block {
  uint32_t exception_pointers;  // EXCEPTION_POINTERS* in the observed process, 0 for a snapshot
  uint32_t thread_id;
  uint32_t full;                // 1 = full memory
  int32_t result;               // helper: 0 ok, else a step number that failed
  uint32_t ms;                  // helper: time spent
  uint32_t report;              // fatal small dump: 1 = report file and message once the process ended, 2 = file only
  wchar_t path[MAX_PATH];
};

// Helper command line: <helper.exe> <map handle> <request event> <done event> <process handle> (hex,
// inherited handles).

// MiniDumpWriteDump types, without including dbghelp.h.
constexpr int kDumpWithDataSegs = 0x1, kDumpWithFullMemory = 0x2, kDumpWithHandleData = 0x4,
              kDumpWithUnloadedModules = 0x20, kDumpWithIndirectlyReferencedMemory = 0x40,
              kDumpWithThreadInfo = 0x1000;

inline int dump_type(bool full) {
  return full ? kDumpWithFullMemory | kDumpWithHandleData | kDumpWithThreadInfo | kDumpWithUnloadedModules
              : kDumpWithDataSegs | kDumpWithHandleData | kDumpWithThreadInfo | kDumpWithUnloadedModules |
                    kDumpWithIndirectlyReferencedMemory;
}

struct ExceptionParam {  // MINIDUMP_EXCEPTION_INFORMATION
  DWORD thread_id;
  void* pointers;
  BOOL client_pointers;
};

using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, int, const void*, const void*, const void*);

}  // namespace core::dump_ipc
