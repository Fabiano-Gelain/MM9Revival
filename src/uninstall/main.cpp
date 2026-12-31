// mm9revival\Uninstall.exe (F6c, D479, D595): takes the mod out of the game folder. A running program cannot delete
// itself, so the first process copies itself to the temp folder and starts that copy.
//   Uninstall.exe                                  asks, then uninstalls
//   Uninstall.exe --game <dir> --quiet keep|all    no window (tests): exit code = files left behind
#include <windows.h>

#include <commctrl.h>

#include <string>
#include <vector>

#include "launcher/install.h"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' " \
                        "processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr wchar_t kTitle[] = L"MM9 Revival";

std::wstring self_path() {
  wchar_t p[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, p, MAX_PATH);
  return p;
}

std::wstring parent(const std::wstring& p) {
  const size_t cut = p.find_last_of(L"\\/");
  return cut == std::wstring::npos ? L"." : p.substr(0, cut);
}

int restart_from_temp(const std::wstring& game) {
  wchar_t temp[MAX_PATH] = {};
  GetTempPathW(MAX_PATH, temp);
  const std::wstring copy = std::wstring(temp) + L"MM9RevivalUninstall.exe";
  std::wstring cmd = L"\"" + copy + L"\" --game \"" + game + L"\" --wait " + std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CopyFileW(self_path().c_str(), copy.c_str(), FALSE) ||
      !CreateProcessW(copy.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, temp, &si, &pi)) {
    MessageBoxW(nullptr, L"Could not start the uninstaller from the temporary folder.", kTitle, MB_ICONERROR);
    return 1;
  }
  AllowSetForegroundWindow(pi.dwProcessId);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  std::wstring game, quiet;
  DWORD wait = 0;
  for (int i = 1; i + 1 < __argc; ++i) {
    if (wcscmp(__wargv[i], L"--game") == 0) game = __wargv[++i];
    else if (wcscmp(__wargv[i], L"--quiet") == 0) quiet = __wargv[++i];
    else if (wcscmp(__wargv[i], L"--wait") == 0) wait = wcstoul(__wargv[++i], nullptr, 10);
  }
  if (game.empty()) return restart_from_temp(parent(parent(self_path())));
  if (wait)
    if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, wait)) WaitForSingleObject(p, 10000), CloseHandle(p);
  if (GetFileAttributesW((game + L"\\lithtech.exe").c_str()) == INVALID_FILE_ATTRIBUTES) {
    if (quiet.empty()) MessageBoxW(nullptr, (L"This is not a Might and Magic 9 folder:\n" + game).c_str(), kTitle, MB_ICONERROR);
    return 100;
  }
  if (!quiet.empty()) return static_cast<int>(install::remove(game, quiet == L"all").size());

  const TASKDIALOG_BUTTON buttons[] = {{IDOK, L"Uninstall"}, {IDCANCEL, L"Cancel"}};
  TASKDIALOGCONFIG c{sizeof c};
  c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
  c.pszWindowTitle = kTitle;
  c.pszMainInstruction = L"Uninstall MM9 Revival?";
  const size_t saves = install::mod_saves(game).size();
  std::wstring text = L"The game goes back to how it was before. ";
  if (saves == 0) text += L"Your saved games are not touched.";
  else
    text += L"No saved game is deleted.\n\nThe original game only has room for ten saves and crashes with more. " +
            std::to_wstring(saves) + (saves == 1 ? L" save moves" : L" saves move") +
            L" to SaveGames\\MM9Revival and will not show in the game. Install the mod again to get " +
            (saves == 1 ? L"it" : L"them") + L" back.";
  c.pszContent = text.c_str();
  c.pszVerificationText = L"Also delete my settings, map flags, map fog and screenshots";
  c.pButtons = buttons;
  c.cButtons = 2;
  c.nDefaultButton = IDCANCEL;
  int button = 0;
  BOOL all = FALSE;
  if (FAILED(TaskDialogIndirect(&c, &button, nullptr, &all)) || button != IDOK) return 0;
  while (install::in_use(game))
    if (MessageBoxW(nullptr, L"Close the game and the MM9 Revival launcher first.", kTitle, MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY)
      return 0;
  const std::vector<std::wstring> left = install::remove(game, all != FALSE);
  if (left.empty()) {
    MessageBoxW(nullptr, L"MM9 Revival was uninstalled.", kTitle, MB_ICONINFORMATION);
    return 0;
  }
  std::wstring msg = L"Some files could not be moved, removed or put back:\n";
  for (size_t i = 0; i < left.size() && i < 10; ++i) msg += L"\n" + left[i];
  msg += L"\n\nClose the game and try again, or run Uninstall.exe as administrator.";
  MessageBoxW(nullptr, msg.c_str(), kTitle, MB_ICONWARNING);
  return static_cast<int>(left.size());
}
