#include "launcher/install.h"

#include <windows.h>

#include <objbase.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

namespace install {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kOurLink[] = L"MM9 Revival.lnk";
constexpr wchar_t kGalaxyId[] = L"1207658978";  // GOG game id (launcher_package.md)
// In every build of our DLL: the format of the log's first line (game.cpp log_stamp).
constexpr char kMark[] = "| dinput.dll stamp %08x";

// Files of ours in mm9revival\ that an uninstall removes; what is left there is the player's.
constexpr const wchar_t* kOwnFiles[] = {
    L"dinput.dll",  L"crashdump.exe", L"Uninstall.exe", L"mm9revival.default.ini", L"README.txt", L"LICENSES.txt",
    L"shaders.bin", L"install.ini",   L"mm9revival*.log", L"launcher.log", L"mm9revival_*.dmp", L"*.csv",    L"world_lm_*.bin"};
constexpr const wchar_t* kOwnDirs[] = {L"crash_reports", L"shortcut"};

std::wstring ours(const std::wstring& game) { return game + L"\\mm9revival"; }
std::wstring state_path(const std::wstring& game) { return ours(game) + L"\\install.ini"; }

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

std::wstring get(const std::wstring& game, const wchar_t* section, const wchar_t* key) {
  wchar_t b[1024] = {};
  GetPrivateProfileStringW(section, key, L"", b, 1024, state_path(game).c_str());
  return b;
}

bool put(const std::wstring& game, const wchar_t* section, const wchar_t* key, const std::wstring& value) {
  const std::wstring path = state_path(game);
  if (!exists(path)) {  // UTF-16 file, or paths outside the system code page would be lost
    CreateDirectoryW(ours(game).c_str(), nullptr);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
      DWORD n;
      WriteFile(f, "\xff\xfe", 2, &n, nullptr);
      CloseHandle(f);
    }
  }
  return WritePrivateProfileStringW(section, key, value.empty() ? nullptr : value.c_str(), path.c_str()) != FALSE;
}

std::vector<char> read(const std::wstring& path) {
  std::vector<char> d;
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return d;
  LARGE_INTEGER n{};
  DWORD got = 0;
  if (GetFileSizeEx(f, &n) && n.QuadPart < (64 << 20)) {
    d.resize(static_cast<size_t>(n.QuadPart));
    if (!ReadFile(f, d.data(), static_cast<DWORD>(d.size()), &got, nullptr) || got != d.size()) d.clear();
  }
  CloseHandle(f);
  return d;
}

bool is_ours(const std::vector<char>& d) {
  return std::search(d.begin(), d.end(), kMark, kMark + sizeof kMark - 1) != d.end();
}

struct Com {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ~Com() {
    if (SUCCEEDED(hr)) CoUninitialize();
  }
};

struct Link {
  std::wstring target, args;
};

bool read_link(const std::wstring& path, Link* out) {
  ComPtr<IShellLinkW> l;
  ComPtr<IPersistFile> f;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l))) || FAILED(l.As(&f)) ||
      FAILED(f->Load(path.c_str(), STGM_READ)))
    return false;
  wchar_t t[MAX_PATH] = {}, a[2048] = {};
  l->GetPath(t, MAX_PATH, nullptr, SLGP_RAWPATH);
  l->GetArguments(a, 2048);
  out->target = t, out->args = a;
  return true;
}

bool write_link(const std::wstring& path, const std::wstring& game) {
  ComPtr<IShellLinkW> l;
  ComPtr<IPersistFile> f;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l))) || FAILED(l.As(&f)))
    return false;
  const std::wstring exe = game + L"\\MM9Revival.exe";
  l->SetPath(exe.c_str());
  l->SetWorkingDirectory(game.c_str());
  l->SetDescription(L"Might and Magic IX with MM9 Revival");
  l->SetIconLocation((game + L"\\lithtech.exe").c_str(), 0);
  return SUCCEEDED(f->Save(path.c_str(), TRUE));
}

std::vector<std::wstring> list(const std::wstring& dir, const wchar_t* pattern, bool dirs_too = false) {
  std::vector<std::wstring> out;
  WIN32_FIND_DATAW d;
  HANDLE h = FindFirstFileW((dir + L"\\" + pattern).c_str(), &d);
  if (h == INVALID_HANDLE_VALUE) return out;
  do {
    if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0) continue;
    if (dirs_too || !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(dir + L"\\" + d.cFileName);
  } while (FindNextFileW(h, &d));
  FindClose(h);
  return out;
}

std::wstring name_of(const std::wstring& p) { return p.substr(p.find_last_of(L'\\') + 1); }

bool same_path(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

// A free name for a kept file: stem + ext, then stem_2, stem_3 ...
std::wstring free_name(const std::wstring& dir, const std::wstring& stem, const std::wstring& ext) {
  for (int i = 1; i < 100; ++i) {
    const std::wstring n = stem + (i > 1 ? L"_" + std::to_wstring(i) : L"") + ext;
    if (!exists(dir + L"\\" + n)) return n;
  }
  return {};
}

void erase(const std::wstring& path, std::vector<std::wstring>* left) {
  if (!exists(path)) return;
  if (!DeleteFileW(path.c_str())) left->push_back(path);
}

// A junction or link is removed itself, never followed.
void erase_tree(const std::wstring& dir, std::vector<std::wstring>* left) {
  const DWORD a = GetFileAttributesW(dir.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return;
  if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {
    for (const std::wstring& p : list(dir, L"*", true)) {
      if (GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_DIRECTORY) erase_tree(p, left);
      else erase(p, left);
    }
  }
  if (!RemoveDirectoryW(dir.c_str())) left->push_back(dir);
}

// --- saves over the stock slots
constexpr DWORD kSlotOffset = 0x50;  // .HDR: slot dword (saves_state.md)
constexpr int kStockSlots = 10, kLastSlot = 127;

std::wstring saves_dir(const std::wstring& game) { return game + L"\\SaveGames"; }
std::wstring stash_dir(const std::wstring& game) { return saves_dir(game) + L"\\MM9Revival"; }

bool read_slot(const std::wstring& hdr, int* slot) {
  HANDLE f = CreateFileW(hdr.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD got = 0;
  const bool ok = SetFilePointer(f, kSlotOffset, nullptr, FILE_BEGIN) == kSlotOffset && ReadFile(f, slot, 4, &got, nullptr) && got == 4;
  CloseHandle(f);
  return ok;
}

// The minisaves of a slot are `<world>.<slot>`. Slots outside the mod's own range have none that are surely theirs.
std::vector<std::wstring> minisaves(const std::wstring& dir, int slot) {
  if (slot < kStockSlots || slot > kLastSlot) return {};
  return list(dir, (L"*." + std::to_wstring(slot)).c_str());
}

std::wstring stem_of(const std::wstring& p) { return p.substr(0, p.find_last_of(L'.')); }

// Never over an existing file.
bool move_to(const std::wstring& from, const std::wstring& dir) {
  return MoveFileW(from.c_str(), (dir + L"\\" + name_of(from)).c_str()) != FALSE;
}

// The .HDR goes last: until then the save is still found, so a second try finishes the job.
void stash_saves(const std::wstring& game, std::vector<std::wstring>* left) {
  const std::vector<std::wstring> saves = mod_saves(game);
  if (saves.empty()) return;
  const std::wstring stash = stash_dir(game);
  CreateDirectoryW(stash.c_str(), nullptr);
  CreateDirectoryW((stash + L"\\Minisaves").c_str(), nullptr);
  for (const std::wstring& hdr : saves) {
    int slot = 0;
    const size_t before = left->size();
    if (read_slot(hdr, &slot))
      for (const std::wstring& m : minisaves(game + L"\\Minisaves", slot))
        if (!move_to(m, stash + L"\\Minisaves")) left->push_back(m);
    const std::wstring body = stem_of(hdr) + L".MM9";
    if (exists(body) && !move_to(body, stash)) left->push_back(body);
    if (left->size() == before && !move_to(hdr, stash)) left->push_back(hdr);
  }
}

}  // namespace

std::vector<std::wstring> mod_saves(const std::wstring& game) {
  std::vector<std::wstring> out;
  for (const std::wstring& p : list(saves_dir(game), L"*.hdr")) {
    int slot = 0;
    if (read_slot(p, &slot) && (slot < 0 || slot >= kStockSlots)) out.push_back(p);
  }
  return out;
}

std::vector<std::wstring> restore_saves(const std::wstring& game) {
  std::vector<std::wstring> left;
  const std::wstring dir = saves_dir(game), stash = stash_dir(game), minis = game + L"\\Minisaves";
  if (!exists(stash)) return left;
  CreateDirectoryW(minis.c_str(), nullptr);
  // A slot whose minisaves are in both places belongs to a newer save: nothing of it is mixed.
  const auto minis_back = [&](int slot) {
    const std::vector<std::wstring> m = minisaves(stash + L"\\Minisaves", slot);
    for (const std::wstring& p : m)
      if (exists(minis + L"\\" + name_of(p))) return false;
    bool ok = true;
    for (const std::wstring& p : m) ok &= move_to(p, minis);
    return ok;
  };
  // A move that stopped halfway: the .HDR never left, its other files did.
  for (const std::wstring& hdr : mod_saves(game)) {
    int slot = 0;
    const std::wstring body = stem_of(name_of(hdr)) + L".MM9";
    if (exists(dir + L"\\" + body) || !exists(stash + L"\\" + body) || exists(stash + L"\\" + name_of(hdr))) continue;
    if (!read_slot(hdr, &slot) || !minis_back(slot) || !move_to(stash + L"\\" + body, dir)) left.push_back(stem_of(name_of(hdr)));
  }
  for (const std::wstring& hdr : list(stash, L"*.hdr")) {
    int slot = 0;
    const std::wstring body = stem_of(hdr) + L".MM9", name = stem_of(name_of(hdr));
    bool ok = read_slot(hdr, &slot) && minis_back(slot);
    std::wstring to = dir + L"\\" + name;
    for (int i = 2; exists(to + L".HDR") || exists(to + L".MM9"); ++i) to = dir + L"\\" + name + L" (" + std::to_wstring(i) + L")";
    const bool has_body = exists(body);
    if (ok && has_body) ok = MoveFileW(body.c_str(), (to + L".MM9").c_str()) != FALSE;
    if (ok && !MoveFileW(hdr.c_str(), (to + L".HDR").c_str())) {
      ok = false;
      if (has_body) MoveFileW((to + L".MM9").c_str(), body.c_str());
    }
    if (!ok) left.push_back(name);
  }
  RemoveDirectoryW((stash + L"\\Minisaves").c_str());  // both only when empty
  RemoveDirectoryW(stash.c_str());
  return left;
}

HookResult put_hook(const std::wstring& game) {
  const std::wstring src = ours(game) + L"\\dinput.dll", dst = game + L"\\dinput.dll", tmp = game + L"\\dinput.dll.new";
  const std::vector<char> want = read(src), have = read(dst);
  const bool have_ours = is_ours(have);
  if (want.empty()) return {have_ours ? Hook::ready : Hook::missing, {}};
  if (want == have) return {Hook::ready, {}};
  // The new file is written whole beside the old one first: a full disk or a refused write changes nothing.
  if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) return {Hook::blocked, {}};
  std::wstring kept;
  if (exists(dst) && !have_ours) {
    kept = free_name(game, L"dinput_original", L".dll");
    if (kept.empty() || !MoveFileW(dst.c_str(), (game + L"\\" + kept).c_str())) {
      DeleteFileW(tmp.c_str());
      return {Hook::blocked, {}};
    }
    put(game, L"Hook", L"Kept", kept);
  }
  if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tmp.c_str());
    if (!kept.empty() && MoveFileW((game + L"\\" + kept).c_str(), dst.c_str())) put(game, L"Hook", L"Kept", L"");
    return {Hook::blocked, {}};
  }
  return {kept.empty() ? Hook::installed : Hook::replaced, kept};
}

bool put_settings(const std::wstring& game) {
  const std::wstring ini = ours(game) + L"\\mm9revival.ini", def = ours(game) + L"\\mm9revival.default.ini";
  if (exists(ini) || !exists(def)) return true;
  return CopyFileW(def.c_str(), ini.c_str(), TRUE) != FALSE;
}

Desktop system_desktop() {
  Desktop d;
  for (const KNOWNFOLDERID& id : {FOLDERID_Desktop, FOLDERID_PublicDesktop}) {
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) d.dirs.push_back(p);
    CoTaskMemFree(p);
    if (d.dirs.empty()) break;  // without the player's own desktop there is no place for ours
  }
  return d;
}

std::vector<std::wstring> galaxy_shortcuts(const Desktop& d) {
  Com com;
  std::vector<std::wstring> out;
  for (const std::wstring& dir : d.dirs)
    for (const std::wstring& p : list(dir, L"*.lnk")) {
      Link l;
      if (read_link(p, &l) && _wcsicmp(name_of(l.target).c_str(), L"GalaxyClient.exe") == 0 &&
          l.args.find(kGalaxyId) != std::wstring::npos)
        out.push_back(p);
    }
  return out;
}

Ask question(const std::wstring& game, const Desktop& d) {
  if (d.dirs.empty() || get(game, L"Shortcut", L"Never") == L"1") return Ask::nothing;
  const bool asked = get(game, L"Shortcut", L"Asked") == L"1";
  const bool replaced = !get(game, L"Shortcut", L"Ours").empty();
  if (!galaxy_shortcuts(d).empty()) return !asked ? Ask::replace : replaced ? Ask::replace_again : Ask::nothing;
  return asked ? Ask::nothing : Ask::create;
}

bool answer(const std::wstring& game, const Desktop& d, bool yes, bool never) {
  if (d.dirs.empty()) return false;
  bool ok = put(game, L"Shortcut", L"Asked", L"1");
  if (never) ok &= put(game, L"Shortcut", L"Never", L"1");
  if (!yes) return ok;
  const std::vector<std::wstring> galaxy = galaxy_shortcuts(d);
  Com com;
  // Ours first: the desktop never ends without a shortcut.
  const std::wstring link = d.dirs[0] + L"\\" + kOurLink;
  if (!write_link(link, game)) return false;
  put(game, L"Shortcut", L"Ours", link);
  const std::wstring keep = ours(game) + L"\\shortcut";
  CreateDirectoryW(keep.c_str(), nullptr);
  int n = _wtoi(get(game, L"Shortcut", L"Kept").c_str());
  for (const std::wstring& p : galaxy) {
    // Galaxy's re-made one: the first copy is already kept, the new one only goes away.
    bool known = false;
    for (int i = 1; i <= n; ++i) known |= same_path(get(game, L"Shortcut", (L"From" + std::to_wstring(i)).c_str()), p);
    if (!known) {
      const std::wstring k = std::to_wstring(n + 1);
      if (!CopyFileW(p.c_str(), (keep + L"\\" + k + L".lnk").c_str(), FALSE) ||
          !put(game, L"Shortcut", (L"From" + k).c_str(), p) || !put(game, L"Shortcut", L"Kept", k)) {
        ok = false;
        continue;
      }
      ++n;
    }
    ok &= DeleteFileW(p.c_str()) != FALSE;  // the shared desktop may need an administrator
  }
  return ok;
}

bool in_use(const std::wstring& game) {
  bool found = false;
  HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (s == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W e{sizeof e};
  for (BOOL ok = Process32FirstW(s, &e); ok && !found; ok = Process32NextW(s, &e)) {
    if (_wcsicmp(e.szExeFile, L"lithtech.exe") != 0 && _wcsicmp(e.szExeFile, L"MM9Revival.exe") != 0) continue;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
    if (!p) continue;
    wchar_t path[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) found = same_path(path, game + L"\\" + e.szExeFile);
    CloseHandle(p);
  }
  CloseHandle(s);
  return found;
}

std::vector<std::wstring> remove(const std::wstring& game, bool user_data) {
  std::vector<std::wstring> left;
  stash_saves(game, &left);
  if (!left.empty()) {  // the mod stays, with every save in place: without it they crash the game's Load Game
    restore_saves(game);
    return left;
  }
  const std::wstring dir = ours(game), dll = game + L"\\dinput.dll";
  // The hook DLL, only if it is ours; then the one that was there before.
  if (is_ours(read(dll))) erase(dll, &left);
  const std::wstring kept = get(game, L"Hook", L"Kept");
  if (!kept.empty() && exists(game + L"\\" + kept) && !exists(dll) &&
      !MoveFileW((game + L"\\" + kept).c_str(), dll.c_str()))
    left.push_back(game + L"\\" + kept);
  // Shortcuts: ours if it still starts our launcher, then Galaxy's back in its place.
  {
    Com com;
    const std::wstring link = get(game, L"Shortcut", L"Ours");
    Link l;
    if (!link.empty() && exists(link) && read_link(link, &l) && same_path(l.target, game + L"\\MM9Revival.exe")) erase(link, &left);
    const int n = _wtoi(get(game, L"Shortcut", L"Kept").c_str());
    for (int i = 1; i <= n; ++i) {
      const std::wstring k = std::to_wstring(i), from = get(game, L"Shortcut", (L"From" + k).c_str());
      const std::wstring copy = dir + L"\\shortcut\\" + k + L".lnk";
      if (!from.empty() && exists(copy) && !exists(from) && !CopyFileW(copy.c_str(), from.c_str(), TRUE)) left.push_back(copy);
    }
  }
  erase(game + L"\\MM9Revival.exe", &left);
  // Something could not be put back: its only copy and the state stay for another try.
  if (!left.empty()) return left;
  if (user_data) {
    erase_tree(dir, &left);
    return left;
  }
  for (const wchar_t* f : kOwnFiles)
    for (const std::wstring& p : list(dir, f)) erase(p, &left);
  for (const wchar_t* s : kOwnDirs) erase_tree(dir + L"\\" + s, &left);
  RemoveDirectoryW(dir.c_str());  // only when nothing of the player's is in it
  return left;
}

}  // namespace install
