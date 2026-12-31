// Loads our dinput.dll through a static import, like the game exe, and calls DirectInputCreateA with the
// game's arguments (version 0x700). Never enumerates devices: without the F2.1 guard that crashes with
// some HID devices plugged in (docs/research/crashes_guards.md).
// Modes: "create" (default) | "crash": a module sets its own unhandled-exception filter (as the game's
// DLLs do), then a null write; our handler must log it, write a dump and chain to that filter (exit 42).
#include <windows.h>

#include <unknwn.h>

#include <cstdio>
#include <cstring>

extern "C" HRESULT WINAPI DirectInputCreateA(HINSTANCE, DWORD, void**, IUnknown*);

namespace {
LONG WINAPI own_filter(EXCEPTION_POINTERS*) {
  std::printf("own filter reached\n");
  std::fflush(stdout);
  ExitProcess(42);
}
}  // namespace

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "create";
  if (std::strcmp(mode, "crash") == 0) {
    // The dump helper starts from a thread that runs after process init; the game's first crash site
    // is ~400 ms in, so wait like a starting game instead of racing the helper.
    Sleep(1000);
    SetUnhandledExceptionFilter(own_filter);
    volatile int* p = nullptr;
    *p = 1;
    return 3;
  }
  void* di = nullptr;
  const HRESULT hr = DirectInputCreateA(GetModuleHandleW(nullptr), 0x700, &di, nullptr);
  std::printf("DirectInputCreateA hr=%08lx di=%p\n", static_cast<unsigned long>(hr), di);
  if (FAILED(hr) || !di) return 1;
  reinterpret_cast<IUnknown*>(di)->Release();
  return 0;
}
