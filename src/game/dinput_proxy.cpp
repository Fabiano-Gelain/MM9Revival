// Forwards the seven dinput.dll exports to the system DLL. The real DLL is loaded on the first call,
// never in DllMain (LoadLibrary under the loader lock), by full path so our own copy in the game folder
// is never picked again.
#include <windows.h>

#include <intrin.h>
#include <unknwn.h>

#include "core/log.h"
#include "game/game.h"

namespace {

HMODULE g_real = nullptr;

HMODULE real() {
  if (g_real) return g_real;
  wchar_t path[MAX_PATH];
  // System32 for a 32-bit process is redirected to SysWOW64 by the file system redirector.
  GetSystemDirectoryW(path, MAX_PATH);
  wcscat_s(path, L"\\dinput.dll");
  g_real = LoadLibraryW(path);
  if (mm9r::active()) {
    if (g_real) CORE_LOG("dinput: system dinput.dll loaded at %p", static_cast<void*>(g_real));
    else CORE_LOG("dinput: system dinput.dll NOT loaded (error %lu)", GetLastError());
  }
  return g_real;
}

template <class F>
F resolve(const char* name) {
  HMODULE m = real();
  return m ? reinterpret_cast<F>(GetProcAddress(m, name)) : nullptr;
}

constexpr HRESULT kNotFound = HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);

}  // namespace

extern "C" {

HRESULT WINAPI proxy_DirectInputCreateA(HINSTANCE inst, DWORD version, void** out, IUnknown* outer) {
  mm9r::before_dinput();
  using Fn = HRESULT(WINAPI*)(HINSTANCE, DWORD, void**, IUnknown*);
  static const Fn fn = resolve<Fn>("DirectInputCreateA");
  const HRESULT hr = fn ? fn(inst, version, out, outer) : kNotFound;
  mm9r::note_dinput_call("DirectInputCreateA", version, _ReturnAddress(), hr);
  return hr;
}

HRESULT WINAPI proxy_DirectInputCreateW(HINSTANCE inst, DWORD version, void** out, IUnknown* outer) {
  mm9r::before_dinput();
  using Fn = HRESULT(WINAPI*)(HINSTANCE, DWORD, void**, IUnknown*);
  static const Fn fn = resolve<Fn>("DirectInputCreateW");
  const HRESULT hr = fn ? fn(inst, version, out, outer) : kNotFound;
  mm9r::note_dinput_call("DirectInputCreateW", version, _ReturnAddress(), hr);
  return hr;
}

HRESULT WINAPI proxy_DirectInputCreateEx(HINSTANCE inst, DWORD version, REFIID iid, void** out, IUnknown* outer) {
  mm9r::before_dinput();
  using Fn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, void**, IUnknown*);
  static const Fn fn = resolve<Fn>("DirectInputCreateEx");
  const HRESULT hr = fn ? fn(inst, version, iid, out, outer) : kNotFound;
  mm9r::note_dinput_call("DirectInputCreateEx", version, _ReturnAddress(), hr);
  return hr;
}

HRESULT WINAPI proxy_DllCanUnloadNow() {
  // Not loaded yet: nothing of the real DLL is in use, but we stay loaded (the game imports us).
  if (!g_real) return S_FALSE;
  using Fn = HRESULT(WINAPI*)();
  static const Fn fn = resolve<Fn>("DllCanUnloadNow");
  return fn ? fn() : S_FALSE;
}

HRESULT WINAPI proxy_DllGetClassObject(REFCLSID clsid, REFIID iid, void** out) {
  mm9r::before_dinput();
  using Fn = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
  static const Fn fn = resolve<Fn>("DllGetClassObject");
  return fn ? fn(clsid, iid, out) : kNotFound;
}

HRESULT WINAPI proxy_DllRegisterServer() {
  using Fn = HRESULT(WINAPI*)();
  static const Fn fn = resolve<Fn>("DllRegisterServer");
  return fn ? fn() : kNotFound;
}

HRESULT WINAPI proxy_DllUnregisterServer() {
  using Fn = HRESULT(WINAPI*)();
  static const Fn fn = resolve<Fn>("DllUnregisterServer");
  return fn ? fn() : kNotFound;
}

}  // extern "C"
