// Dump helper process: started by the crash handler at init, waits for dump requests from the observed
// process and writes them with MiniDumpWriteDump from outside. When the observed process ends it makes the crash report of
// a fatal dump (report.h) and exits.
#include <windows.h>

#include <shellapi.h>

#include <cstdlib>

#include "core/dump_ipc.h"
#include "crashdump/report.h"

namespace {
HANDLE arg_handle(wchar_t** argv, int i) {
  return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(wcstoul(argv[i], nullptr, 16)));
}
}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv && argc == 3 && wcscmp(argv[1], L"--report") == 0) return report::make(argv[2]).empty() ? 1 : 0;  // tests
  if (!argv || argc < 5) return 2;
  HANDLE map = arg_handle(argv, 1), request = arg_handle(argv, 2), done = arg_handle(argv, 3),
         process = arg_handle(argv, 4);
  auto* block = static_cast<core::dump_ipc::Block*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0));
  if (!block) return 3;
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  wcscat_s(sys, L"\\dbghelp.dll");
  HMODULE dbghelp = LoadLibraryW(sys);
  auto write = dbghelp ? reinterpret_cast<core::dump_ipc::MiniDumpWriteDumpFn>(GetProcAddress(dbghelp, "MiniDumpWriteDump"))
                       : nullptr;
  const DWORD pid = GetProcessId(process);
  HANDLE waits[2] = {request, process};
  std::wstring fatal;  // dump that gets a report
  uint32_t how = 0;
  for (;;) {
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) break;  // observed process gone
    const DWORD t0 = GetTickCount();
    int rc = 1;
    if (write) {
      HANDLE f = CreateFileW(block->path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      rc = 2;
      if (f != INVALID_HANDLE_VALUE) {
        core::dump_ipc::ExceptionParam ex{block->thread_id, reinterpret_cast<void*>(uintptr_t(block->exception_pointers)),
                                          TRUE};
        const BOOL ok = write(process, pid, f, core::dump_ipc::dump_type(block->full != 0),
                              block->exception_pointers ? &ex : nullptr, nullptr, nullptr);
        CloseHandle(f);
        rc = ok ? 0 : 3;
      }
    }
    if (rc == 0 && block->report) fatal = block->path, how = block->report;
    block->result = rc;
    block->ms = GetTickCount() - t0;
    SetEvent(done);
  }
  if (fatal.empty()) return 0;
  const std::wstring zip = report::make(fatal);
  if (!zip.empty() && how == 1) report::show(zip);
  return zip.empty() ? 4 : 0;
}
