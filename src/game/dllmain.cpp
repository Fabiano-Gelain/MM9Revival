#include <windows.h>

#include "game/game.h"

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(inst);
    mm9r::attach(inst);
  } else if (reason == DLL_PROCESS_DETACH) {
    mm9r::detach(reserved != nullptr);
  }
  return TRUE;
}
