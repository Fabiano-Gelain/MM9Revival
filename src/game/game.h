#pragma once

#include <windows.h>

namespace mm9r {

// Called from DllMain (process attach). In the game exe (or a test host that sets MM9R_HOST=test) it
// opens the log, installs the crash handler, registers meters and installs the hooks; in any other
// process that loads our dinput.dll it does nothing and the DLL is a plain forwarder.
void attach(HMODULE self);
void detach(bool process_terminating);
bool active();

// Called by the proxy before every DirectInput entry point is forwarded (outside DllMain): installs the
// HID guard (core/hid_guard.h) once, unless [Fixes] HidGuard=0, before the first device enumeration.
void before_dinput();

// Light "startup" meter line for the DirectInput entry points, with the caller.
void note_dinput_call(const char* func, unsigned version, void* caller, long hr);

}  // namespace mm9r
