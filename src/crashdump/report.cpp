#include "crashdump/report.h"

#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <vector>

#include "core/zip_store.h"

namespace report {
namespace {

constexpr size_t kKeep = 5;
// Small dumps: 2 MB at startup, 37 MB in the world (measured); a full-memory one starts near 360 MB and is never zipped
// or deleted.
constexpr LONGLONG kSmallDump = 200LL << 20;
constexpr LONGLONG kLogMax = 4LL << 20, kLogHead = 1LL << 20;

// The file, or for a long one its first `head` bytes and its end, `max` bytes in all (max 0 = whole).
bool read(const std::wstring& path, LONGLONG max, LONGLONG head, std::vector<uint8_t>* out) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  bool ok = GetFileSizeEx(f, &size) != FALSE;
  auto part = [&](LONGLONG from, LONGLONG n) {
    const size_t at = out->size();
    out->resize(at + static_cast<size_t>(n));
    LARGE_INTEGER p;
    p.QuadPart = from;
    DWORD got = 0;
    ok = ok && SetFilePointerEx(f, p, nullptr, FILE_BEGIN) &&
         ReadFile(f, out->data() + at, static_cast<DWORD>(n), &got, nullptr) && got == n;
  };
  if (ok && max && size.QuadPart > max) {
    part(0, head);
    static const char cut[] = "\r\n[... cut ...]\r\n";
    out->insert(out->end(), cut, cut + sizeof cut - 1);
    part(size.QuadPart - (max - head), max - head);
  } else if (ok) {
    part(0, size.QuadPart);
  }
  CloseHandle(f);
  return ok;
}

// Deletes all but the newest kKeep files of dir\pattern no larger than max bytes. Names hold the date, so name order
// is age order.
void prune(const std::wstring& dir, const wchar_t* pattern, LONGLONG max) {
  std::vector<std::wstring> names;
  WIN32_FIND_DATAW d;
  HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &d);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    const LONGLONG size = LONGLONG(d.nFileSizeHigh) << 32 | d.nFileSizeLow;
    if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && size <= max) names.push_back(d.cFileName);
  } while (FindNextFileW(h, &d));
  FindClose(h);
  std::sort(names.rbegin(), names.rend());
  for (size_t i = kKeep; i < names.size(); ++i) DeleteFileW((dir + L"\\" + names[i]).c_str());
}

}  // namespace

std::wstring make(const std::wstring& dump) {
  const size_t slash = dump.find_last_of(L'\\'), dot = dump.find_last_of(L'.');
  if (slash == std::wstring::npos || dot == std::wstring::npos || dot < slash) return {};
  const std::wstring dir = dump.substr(0, slash), base = dump.substr(slash + 1, dot - slash - 1);
  std::vector<core::zip_store::Entry> z(3);
  z[0].name = "crash.dmp", z[1].name = "mm9revival.log", z[2].name = "mm9revival.ini";
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (!GetFileAttributesExW(dump.c_str(), GetFileExInfoStandard, &a) || a.nFileSizeHigh || a.nFileSizeLow > kSmallDump)
    return {};
  if (!read(dump, 0, 0, &z[0].data)) return {};
  if (!read(dir + L"\\mm9revival.ini", 0, 0, &z[2].data)) z.erase(z.begin() + 2);
  if (!read(dir + L"\\mm9revival.log", kLogMax, kLogHead, &z[1].data)) z.erase(z.begin() + 1);
  const std::wstring out_dir = dir + L"\\crash_reports";
  CreateDirectoryW(out_dir.c_str(), nullptr);
  const std::wstring zip = out_dir + L"\\" + base + L".zip";
  if (!core::zip_store::write(zip.c_str(), z)) return {};
  prune(out_dir, L"mm9revival_2*.zip", MAXLONGLONG);
  prune(dir, L"mm9revival_2*.dmp", kSmallDump);
  return zip;
}

void show(const std::wstring& zip) {
  const std::wstring msg =
      L"Might and Magic IX stopped working. A crash report was saved:\n\n" + zip +
      L"\n\nTo help fix the problem, open an issue at\ngithub.com/Fabiano-Gelain/MM9Revival/issues\nand attach this file. "
      L"Say what you were doing when it happened.\n\nThe report holds part of the game's memory, the mod's log and "
      L"its settings. Folder paths in it may show your Windows user name. Nothing is sent by itself.\n\n"
      L"Open the folder now?";
  if (MessageBoxW(nullptr, msg.c_str(), L"MM9 Revival", MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST) != IDYES)
    return;
  const std::wstring args = L"/select,\"" + zip + L"\"";
  ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

}  // namespace report
