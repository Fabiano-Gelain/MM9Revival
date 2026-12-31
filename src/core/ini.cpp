#include "core/ini.h"

#include <windows.h>

#include <cstdlib>

namespace core::ini {
namespace {
std::wstring g_path;

std::wstring widen(const char* s) {
  wchar_t buf[256];
  MultiByteToWideChar(CP_UTF8, 0, s, -1, buf, 256);
  return buf;
}
}  // namespace

void set_path(const wchar_t* p) { g_path = p; }
const std::wstring& path() { return g_path; }

// Override file (automatic runs): an environment variable (set_override_env) names an INI whose keys win over
// the main file.
std::wstring g_override_env;
// Read on every call (settings are read rarely, mostly at startup), so tests can set it at any time.
std::wstring override_path() {
  if (g_override_env.empty()) return std::wstring();
  wchar_t b[MAX_PATH] = {};
  const DWORD n = GetEnvironmentVariableW(g_override_env.c_str(), b, MAX_PATH);
  return (n && n < MAX_PATH) ? std::wstring(b) : std::wstring();
}
std::wstring override_file() { return override_path(); }
void set_override_env(const wchar_t* name) { g_override_env = name ? name : L""; }

std::string get_str(const char* section, const char* key, const char* def) {
  wchar_t buf[512];
  const std::wstring sec = widen(section), k = widen(key);
  constexpr wchar_t kMissing[] = L"<missing-key>";
  const std::wstring ov = override_path();
  buf[0] = 0;
  if (!ov.empty()) GetPrivateProfileStringW(sec.c_str(), k.c_str(), kMissing, buf, 512, ov.c_str());
  if (ov.empty() || wcscmp(buf, kMissing) == 0)
    GetPrivateProfileStringW(sec.c_str(), k.c_str(), widen(def).c_str(), buf, 512, g_path.c_str());
  // Values may carry a trailing "; comment".
  if (wchar_t* semi = wcschr(buf, L';')) *semi = 0;
  size_t n = wcslen(buf);
  while (n && (buf[n - 1] == L' ' || buf[n - 1] == L'\t')) buf[--n] = 0;
  char out[1024];
  WideCharToMultiByte(CP_UTF8, 0, buf, -1, out, sizeof(out), nullptr, nullptr);
  return out;
}

int get_int(const char* section, const char* key, int def) {
  const std::string s = get_str(section, key, "");
  if (s.empty()) return def;
  char* end = nullptr;
  const long v = std::strtol(s.c_str(), &end, 0);
  return end && *end == 0 ? int(v) : def;
}

bool get_bool(const char* section, const char* key, bool def) {
  const std::string s = get_str(section, key, "");
  if (s.empty()) return def;
  if (s == "1" || _stricmp(s.c_str(), "true") == 0 || _stricmp(s.c_str(), "on") == 0) return true;
  if (s == "0" || _stricmp(s.c_str(), "false") == 0 || _stricmp(s.c_str(), "off") == 0) return false;
  return def;
}

}  // namespace core::ini
