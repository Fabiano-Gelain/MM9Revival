#include "launcher/play.h"

#include <tlhelp32.h>

#include <cstdarg>
#include <cstdio>

namespace play {
namespace {

constexpr wchar_t kGameId[] = L"1207658978";
std::wstring g_log;
DWORD g_t0 = 0;

std::wstring reg(const std::wstring& key, const wchar_t* value) {
  wchar_t b[MAX_PATH] = {};
  DWORD n = sizeof b;
  const LSTATUS r = RegGetValueW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\GOG.com\\" + key).c_str(), value,
                                 RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY, nullptr, b, &n);
  return r == ERROR_SUCCESS ? b : L"";
}

// Same folder, whatever its spelling (case, short names, links).
bool same_dir(const std::wstring& a, const std::wstring& b) {
  auto id = [](const std::wstring& p, BY_HANDLE_FILE_INFORMATION* i) {
    HANDLE h = CreateFileW(p.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = GetFileInformationByHandle(h, i) != FALSE;
    CloseHandle(h);
    return ok;
  };
  BY_HANDLE_FILE_INFORMATION x, y;
  return id(a, &x) && id(b, &y) && x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
         x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}

}  // namespace

std::wstring galaxy_client(const std::wstring& game) {
  if (GetPrivateProfileIntW(L"Launcher", L"Galaxy", 1, (game + L"\\mm9revival\\mm9revival.ini").c_str()) == 0) return {};
  const std::wstring dir = reg(L"GalaxyClient\\paths", L"client"), at = reg(std::wstring(L"Games\\") + kGameId, L"path");
  if (dir.empty() || at.empty() || !same_dir(at, game)) return {};
  const std::wstring exe = dir + L"\\GalaxyClient.exe";
  return GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES ? L"" : exe;
}

std::wstring galaxy_command(const std::wstring& client, const std::wstring& game) {
  return L"\"" + client + L"\" /command=runGame /gameId=" + kGameId + L" /path=\"" + game + L"\"";
}

bool start(const std::wstring& game, const std::wstring& client, HANDLE* process) {
  *process = nullptr;
  const std::wstring exe = client.empty() ? game + L"\\lithtech.exe" : client;
  std::wstring cmd = client.empty() ? L"\"" + exe + L"\"" : galaxy_command(client, game);
  const std::wstring dir = exe.substr(0, exe.find_last_of(L'\\'));
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi);
  log("start %s: %s (error %lu)", client.empty() ? "direct" : "through Galaxy", ok ? "ok" : "FAILED", ok ? 0 : GetLastError());
  if (!ok) return false;
  CloseHandle(pi.hThread);
  if (client.empty()) *process = pi.hProcess;
  else CloseHandle(pi.hProcess);
  return true;
}

DWORD running(const std::wstring& game) {
  DWORD found = 0;
  HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (s == INVALID_HANDLE_VALUE) return 0;
  PROCESSENTRY32W e{sizeof e};
  for (BOOL ok = Process32FirstW(s, &e); ok && !found; ok = Process32NextW(s, &e)) {
    // One thread: a process left over from an exit hang (crashes_guards.md), not a running game.
    if (_wcsicmp(e.szExeFile, L"lithtech.exe") != 0 || e.cntThreads < 2) continue;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
    if (!p) continue;
    wchar_t path[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
      const std::wstring at = path;
      if (same_dir(at.substr(0, at.find_last_of(L'\\')), game)) found = e.th32ProcessID;
    }
    CloseHandle(p);
  }
  CloseHandle(s);
  return found;
}

HWND window_of(DWORD pid) {
  struct Find {
    DWORD pid;
    HWND found;
  } f{pid, nullptr};
  EnumWindows(
      [](HWND w, LPARAM lp) -> BOOL {
        auto* f = reinterpret_cast<Find*>(lp);
        DWORD p = 0;
        GetWindowThreadProcessId(w, &p);
        if (p != f->pid || !IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
        f->found = w;
        return FALSE;
      },
      reinterpret_cast<LPARAM>(&f));
  return f.found;
}

void log_open(const std::wstring& game) {
  g_log = game + L"\\mm9revival\\launcher.log";
  g_t0 = GetTickCount();
  DeleteFileW(g_log.c_str());
}

void log(const char* fmt, ...) {
  if (g_log.empty()) return;
  FILE* f = _wfopen(g_log.c_str(), L"a");
  if (!f) return;
  std::fprintf(f, "[%9lu] ", GetTickCount() - g_t0);
  va_list a;
  va_start(a, fmt);
  std::vfprintf(f, fmt, a);
  va_end(a);
  std::fputc('\n', f);
  std::fclose(f);
}

}  // namespace play
