// MM9Revival.exe: the launcher (F6b, D466-D487). Win32 window without border showing the page composed from the
// game's art; rows edit mm9revival\mm9revival.ini key by key; Play starts lithtech.exe and closes.
//   MM9Revival.exe [--game <dir>]                 game folder (default: the folder of this exe)
//   MM9Revival.exe [--game <dir>] --shot <dir>    writes the pages of mock v8 as BMP files and exits (tests)
//   MM9Revival.exe [--game <dir>] --pages <dir>   writes each tab as the player sees it, values from that folder's ini
//   MM9Revival.exe --game <dir> --install <desktop dir> yes|no|never    first-start work with that answer to the shortcut
//                                                 question, no window (tests); exit code = 10 x hook state + question
//   MM9Revival.exe --shaders <file>               brings a shader cache file to exactly the renderer's shaders, no window
//                                                 (the package's shaders.bin); exit code = shaders that failed
// At start it puts the hook DLL in place (install.h) and asks about the desktop shortcut (D594), then compiles the shaders the
// shipped cache misses, with a bar (D477).
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "ddraw11/ddraw11.h"
#include "game/version.h"
#include "launcher/install.h"
#include "launcher/options.h"
#include "launcher/page.h"
#include "launcher/play.h"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' " \
                        "processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

using launcher::Image;

constexpr wchar_t kClass[] = L"MM9RevivalLauncher";
constexpr wchar_t kTitle[] = L"MM9 Revival";
constexpr char kLink[] = "github.com/Fabiano-Gelain/MM9Revival";

struct App {
  std::wstring game;
  launcher::Page page;
  launcher::Settings* settings = nullptr;
  launcher::View view;
  std::vector<uint32_t> pixels;  // current page, B8G8R8A8 800x600
  HWND wnd = nullptr;
  bool tracking = false;
  bool starting = false, through_galaxy = false;  // after Play, until the game's window is up
  HANDLE game_proc = nullptr;  // the game, when we started it ourselves
  DWORD game_pid = 0, play_tick = 0;
  std::thread shaders;  // running while view.preparing >= 0
  std::atomic<bool> stop_shaders{false};
} g;

constexpr UINT_PTR kWaitTimer = 1;
constexpr UINT kShaderStep = WM_APP + 1;  // wp = percent done, lp = 1 at the end
constexpr DWORD kWaitMs = 20000, kGalaxyMs = 60000;  // Galaxy may have to start and sign in first

std::wstring exe_dir() {
  wchar_t p[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, p, MAX_PATH);
  std::wstring s = p;
  const size_t cut = s.find_last_of(L"\\/");
  return cut == std::wstring::npos ? L"." : s.substr(0, cut);
}

std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

const launcher::Tab& tab() { return launcher::tabs()[g.view.tab]; }

// Rows of the current tab as the page shows them (value read from the ini every time).
void refresh_rows() {
  g.view.rows.clear();
  for (const launcher::Row& r : tab().rows)
    g.view.rows.push_back(r.name ? launcher::RowView{r.name, g.settings->label(r)} : launcher::RowView{});
}

void compose() {
  g.pixels = launcher::to_bgra(g.page.draw(g.view));
  if (g.wnd) InvalidateRect(g.wnd, nullptr, FALSE);
}

void select_tab(int t) {
  const int n = static_cast<int>(launcher::tabs().size());
  g.view.tab = ((t % n) + n) % n;
  g.view.selected = -1;
  refresh_rows();
  compose();
}

void move_selection(int dir) {
  const int n = static_cast<int>(g.view.rows.size());
  int s = g.view.selected;
  for (int i = 0; i < n; ++i) {
    s = s < 0 ? (dir > 0 ? 0 : n - 1) : ((s + dir) % n + n) % n;
    if (!g.view.rows[s].name.empty()) break;
  }
  g.view.selected = s;
  compose();
}

void change(int row, int dir) {
  if (row < 0 || row >= static_cast<int>(tab().rows.size()) || !tab().rows[row].name) return;
  if (!g.settings->step(tab().rows[row], dir)) {
    const std::wstring msg = L"Could not write the settings file:\n" + g.settings->path() +
                             L"\n\nCheck that the game folder can be written.";
    MessageBoxW(g.wnd, msg.c_str(), kTitle, MB_ICONWARNING);
  }
  refresh_rows();
  compose();
}

// Play (D485, D597): through Galaxy or directly, then waits for the game's window and hands it the foreground before
// closing. Windows lets only the foreground process give the foreground away; closing at once left the game behind other
// windows (user), and so does Galaxy when it starts a game in the background (input_window.md).
void play_failed() {
  MessageBoxW(g.wnd, (L"Could not start the game:\n" + g.game + L"\\lithtech.exe").c_str(), kTitle, MB_ICONERROR);
}

void play_game(bool galaxy) {
  if (g.starting) return;
  const std::wstring client = galaxy ? play::galaxy_client(g.game) : L"";
  g.through_galaxy = !client.empty();
  if (play::running(g.game)) play::log("the game is running already: only brought to the front");
  else if (!play::start(g.game, client, &g.game_proc)) {
    // Galaxy itself would not start: the game still can.
    if (g.through_galaxy) return play_game(false);
    return play_failed();
  }
  g.starting = true;
  g.play_tick = GetTickCount();
  g.view.starting = true;
  compose();
  SetTimer(g.wnd, kWaitTimer, 100, nullptr);
}

// Shaders the shipped cache misses (none, unless the file is gone or damaged) are compiled before the player can start
// the game, which would do it behind a black screen (D469, D477).
void prepare_shaders() {
  ddraw11::set_shader_cache((g.game + L"\\mm9revival\\shaders.bin").c_str());
  int total = 0;
  const int missing = ddraw11::missing_shaders(&total);
  play::log("shaders: %d of %d missing", missing, total);
  if (!missing) return;
  g.view.preparing = 0;
  compose();
  g.shaders = std::thread([] {
    const DWORD t0 = GetTickCount();
    const int left = ddraw11::prepare_shaders(
        [](void*, size_t done, size_t all) {
          PostMessageW(g.wnd, kShaderStep, done * 100 / all, 0);
          return !g.stop_shaders;
        },
        nullptr);
    play::log("shaders: compiled in %lu ms, %d left", GetTickCount() - t0, left);
    PostMessageW(g.wnd, kShaderStep, 100, 1);  // one that failed is the game's to try again
  });
}

void shader_step(int percent, bool end) {
  g.view.preparing = end ? -1 : percent;
  if (end) g.shaders.join();
  compose();
}

// Hook DLL and settings file; what went wrong is told once, the launcher still opens.
void first_steps() {
  const install::HookResult h = install::put_hook(g.game);
  std::wstring msg;
  UINT icon = MB_ICONWARNING;
  switch (h.state) {
    case install::Hook::replaced:
      msg = L"The game folder already had a dinput.dll from something else. It was kept as " + h.kept +
            L"; MM9 Revival uses its own now.";
      icon = MB_ICONINFORMATION;
      break;
    case install::Hook::missing:
      msg = L"mm9revival\\dinput.dll is missing, so the game would start without the mod.\n\nExtract the whole MM9 Revival "
            L"zip into the game folder and start MM9Revival.exe again. If the file disappears, your antivirus may have "
            L"removed it.";
      break;
    case install::Hook::blocked:
      msg = L"Could not write dinput.dll in the game folder:\n" + g.game +
            L"\n\nClose the game if it is running and start MM9Revival.exe again. If that does not help, run it once as "
            L"administrator.";
      break;
    default:
      break;
  }
  if (msg.empty() && !install::put_settings(g.game)) msg = L"Could not write mm9revival\\mm9revival.ini in the game folder.";
  if (!msg.empty()) MessageBoxW(nullptr, msg.c_str(), kTitle, icon);
  if (h.state == install::Hook::missing || h.state == install::Hook::blocked) return;
  const std::vector<std::wstring> stuck = install::restore_saves(g.game);
  if (stuck.empty()) return;
  msg = L"Some saved games could not be brought back from SaveGames\\MM9Revival:\n";
  for (size_t i = 0; i < stuck.size() && i < 10; ++i) msg += L"\n" + stuck[i];
  MessageBoxW(nullptr, msg.c_str(), kTitle, MB_ICONWARNING);
}

void ask_shortcut() {
  const install::Desktop desk = install::system_desktop();
  const install::Ask q = install::question(g.game, desk);
  if (q == install::Ask::nothing) return;
  const TASKDIALOG_BUTTON replace[] = {{IDYES, L"Replace"}, {IDNO, L"Keep it"}};
  const TASKDIALOG_BUTTON create[] = {{IDYES, L"Create"}, {IDNO, L"No"}};
  TASKDIALOGCONFIG c{sizeof c};
  c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
  c.pszWindowTitle = kTitle;
  if (q == install::Ask::create) {
    c.pszMainInstruction = L"Create a desktop shortcut?";
    c.pszContent = L"It opens the MM9 Revival launcher.";
    c.pButtons = create;
  } else {
    c.pszMainInstruction = q == install::Ask::replace ? L"Replace the GOG Galaxy desktop shortcut?"
                                                      : L"GOG Galaxy put its desktop shortcut back. Replace it again?";
    c.pszContent = L"The new shortcut opens the MM9 Revival launcher. The old one is kept and comes back when you uninstall.";
    c.pButtons = replace;
    if (q == install::Ask::replace_again) c.pszVerificationText = L"Don't ask again";
  }
  c.cButtons = 2;
  int button = 0;
  BOOL never = FALSE;
  if (FAILED(TaskDialogIndirect(&c, &button, nullptr, &never))) return;
  if (!install::answer(g.game, desk, button == IDYES, never != FALSE) && button == IDYES)
    MessageBoxW(nullptr, L"The shortcut could not be fully replaced. You can delete the old one by hand.", kTitle, MB_ICONWARNING);
}

void stop_waiting() {
  KillTimer(g.wnd, kWaitTimer);
  if (g.game_proc) CloseHandle(g.game_proc);
  g.game_proc = nullptr;
  g.starting = false;
}

void wait_for_game() {
  const DWORD ms = GetTickCount() - g.play_tick;
  const DWORD pid = g.game_proc ? GetProcessId(g.game_proc) : play::running(g.game);
  if (pid && pid != g.game_pid) {
    g.game_pid = pid;
    AllowSetForegroundWindow(pid);
    play::log("game process %lu after %lu ms", pid, ms);
  }
  if (HWND w = pid ? play::window_of(pid) : nullptr) {
    const HWND before = GetForegroundWindow();
    const BOOL ok = SetForegroundWindow(w);
    play::log("game window after %lu ms: foreground was %s, handed over %d, game in front now %d", ms,
              before == g.wnd ? "the launcher" : before == w ? "the game" : "another program", ok, GetForegroundWindow() == w);
    DestroyWindow(g.wnd);
    return;
  }
  if (g.game_proc && WaitForSingleObject(g.game_proc, 0) == WAIT_OBJECT_0) return (void)DestroyWindow(g.wnd);
  if (pid) {  // the game is there, only its window is late
    if (ms > kGalaxyMs + kWaitMs) DestroyWindow(g.wnd);
    return;
  }
  if (ms <= kGalaxyMs) return;
  // Galaxy may be updating, or waiting for a sign-in.
  stop_waiting();
  play::log("no game process after %lu ms", ms);
  const int a = MessageBoxW(g.wnd, L"GOG Galaxy has not started the game yet.\n\nStart it without Galaxy? The hours played will not "
                                   L"be counted.", kTitle, MB_YESNO | MB_ICONQUESTION);
  g.view.starting = false;
  compose();
  if (a == IDYES) play_game(false);
}

// Client pixel -> page pixel.
POINT to_page(HWND w, int x, int y) {
  RECT rc;
  GetClientRect(w, &rc);
  const int cw = std::max<int>(1, rc.right), ch = std::max<int>(1, rc.bottom);
  return {x * launcher::kPageW / cw, y * launcher::kPageH / ch};
}

int row_at(const launcher::Layout& l, POINT p) {
  for (size_t i = 0; i < l.rows.size(); ++i)
    if (!g.view.rows[i].name.empty() && l.rows[i].has(p.x, p.y)) return static_cast<int>(i);
  return -1;
}

int tab_at(const launcher::Layout& l, POINT p) {
  for (size_t i = 0; i < l.tabs.size(); ++i)
    if (l.tabs[i].has(p.x, p.y)) return static_cast<int>(i);
  return -1;
}

void hover(POINT p) {
  const launcher::Layout l = g.page.layout(g.view);
  launcher::View v = g.view;
  const bool page = v.preparing < 0;
  v.play_hot = page && l.play.has(p.x, p.y);
  v.quit_hot = l.quit.has(p.x, p.y);
  v.tab_hot = page ? tab_at(l, p) : -1;
  const int r = page ? row_at(l, p) : -1;
  if (r >= 0) v.selected = r;
  if (v.play_hot != g.view.play_hot || v.quit_hot != g.view.quit_hot || v.tab_hot != g.view.tab_hot ||
      v.selected != g.view.selected) {
    g.view = v;
    compose();
  }
}

void click(POINT p, int dir) {
  if (g.starting) return;
  const launcher::Layout l = g.page.layout(g.view);
  if (dir > 0 && l.quit.has(p.x, p.y)) return (void)DestroyWindow(g.wnd);
  if (g.view.preparing >= 0) return;
  if (dir > 0 && l.play.has(p.x, p.y)) return play_game(true);
  const int t = tab_at(l, p);
  if (t >= 0) return select_tab(t);
  const int r = row_at(l, p);
  if (r >= 0) change(r, dir);
}

LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
  switch (m) {
    case WM_NCHITTEST: {
      POINT s{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(w, &s);
      const POINT p = to_page(w, s.x, s.y);
      const launcher::Layout l = g.page.layout(g.view);
      if (l.header.has(p.x, p.y)) return HTCAPTION;  // D482: dragged by the header
      return HTCLIENT;
    }
    case WM_MOUSEMOVE:
      if (!g.tracking) {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0};
        g.tracking = TrackMouseEvent(&t) != FALSE;
      }
      hover(to_page(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)));
      return 0;
    case WM_MOUSELEAVE:
      g.tracking = false;
      if (g.view.play_hot || g.view.quit_hot || g.view.tab_hot >= 0) {
        g.view.play_hot = g.view.quit_hot = false;
        g.view.tab_hot = -1;
        compose();
      }
      return 0;
    case WM_LBUTTONDOWN:
      click(to_page(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)), +1);
      return 0;
    case WM_RBUTTONDOWN:
      click(to_page(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)), -1);
      return 0;
    case WM_KEYDOWN:
      if (g.starting || (g.view.preparing >= 0 && wp != VK_ESCAPE)) return 0;
      switch (wp) {
        case VK_UP: move_selection(-1); break;
        case VK_DOWN: move_selection(+1); break;
        case VK_LEFT: change(g.view.selected, -1); break;
        case VK_RIGHT: change(g.view.selected, +1); break;
        case VK_TAB: select_tab(g.view.tab + (GetKeyState(VK_SHIFT) < 0 ? -1 : 1)); break;
        case VK_RETURN: play_game(true); break;
        case VK_ESCAPE: DestroyWindow(w); break;
      }
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(w, &ps);
      RECT rc;
      GetClientRect(w, &rc);
      BITMAPINFO bi{};
      bi.bmiHeader = {sizeof(BITMAPINFOHEADER), launcher::kPageW, -launcher::kPageH, 1, 32, BI_RGB};
      SetStretchBltMode(dc, HALFTONE);
      SetBrushOrgEx(dc, 0, 0, nullptr);
      StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, launcher::kPageW, launcher::kPageH, g.pixels.data(), &bi,
                    DIB_RGB_COLORS, SRCCOPY);
      EndPaint(w, &ps);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_DPICHANGED: {
      const RECT* r = reinterpret_cast<const RECT*>(lp);
      SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_TIMER:
      if (wp == kWaitTimer) wait_for_game();
      return 0;
    case kShaderStep:
      shader_step(static_cast<int>(wp), lp != 0);
      return 0;
    case WM_DESTROY:
      stop_waiting();
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(w, m, wp, lp);
}

// D482: 800x600 times the monitor scale, shrunk to fit the work area (laptops), centered.
RECT place() {
  POINT cur;
  GetCursorPos(&cur);
  HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(mon, &mi);
  UINT dx = 96, dy = 96;
  if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy))) dx = 96;
  const RECT& wa = mi.rcWork;
  const double aw = wa.right - wa.left, ah = wa.bottom - wa.top;
  const double s = std::min({dx / 96.0, 0.92 * aw / launcher::kPageW, 0.92 * ah / launcher::kPageH});
  const int w = static_cast<int>(launcher::kPageW * s + 0.5), h = static_cast<int>(launcher::kPageH * s + 0.5);
  const int x = wa.left + (static_cast<int>(aw) - w) / 2, y = wa.top + (static_cast<int>(ah) - h) / 2;
  return {x, y, x + w, y + h};
}

bool write_bmp(const std::wstring& path, const std::vector<uint32_t>& px, int w, int h) {
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) return false;
  const int row = w * 3, pad = (4 - row % 4) % 4;
  BITMAPFILEHEADER fh{0x4d42};
  BITMAPINFOHEADER ih{sizeof ih, w, h, 1, 24, BI_RGB};
  fh.bfOffBits = sizeof fh + sizeof ih;
  fh.bfSize = fh.bfOffBits + (row + pad) * h;
  fwrite(&fh, sizeof fh, 1, f);
  fwrite(&ih, sizeof ih, 1, f);
  std::vector<uint8_t> line(row + pad);
  for (int y = h - 1; y >= 0; --y) {
    for (int x = 0; x < w; ++x) {
      const uint32_t v = px[static_cast<size_t>(y) * w + x];
      line[x * 3] = v & 0xff;
      line[x * 3 + 1] = (v >> 8) & 0xff;
      line[x * 3 + 2] = (v >> 16) & 0xff;
    }
    fwrite(line.data(), 1, line.size(), f);
  }
  return fclose(f) == 0;
}

// The pages of mock v8 with its own rows and values (launcher_mock8.py), so a shot compares the drawing only.
int shots(const std::wstring& dir) {
  using R = launcher::RowView;
  const std::vector<R> graphics = {{"Display Mode", "Borderless"}, {"Aspect Ratio", "Widescreen"},
                                   {"Anti-Aliasing", "MSAA 4x"},   {"Frame Rate Limit", "180 FPS"},
                                   {"V-Sync", "On"},               {"Field of View", "100%"},
                                   {},                             {"Texture Filtering", "Bilinear"},
                                   {"UI Filtering", "Bicubic"},    {"HUD Layout", "Widescreen"},
                                   {"Menu Side Art", "On"}};
  const std::vector<R> effects = {{"Shadows", "Enhanced"}, {"Lighting", "Enhanced"}, {"Water", "Enhanced"}};
  const std::vector<R> gameplay = {{"Skip Intro Videos", "On"},
                                   {"Map Zoom and Pan", "On"},
                                   {"Map Fog of War", "On"},
                                   {"Right-Click Identify on Loot", "On"},
                                   {"Center Cursor After Mouselook", "On"}};
  const struct { const wchar_t* name; int tab, selected; const std::vector<R>* rows; } kShots[] = {
      {L"graphics.bmp", 0, 2, &graphics}, {L"effects.bmp", 1, 0, &effects}, {L"gameplay.bmp", 2, -1, &gameplay}};
  g.view.version = "v1.0";
  for (const auto& s : kShots) {
    g.view.tab = s.tab;
    g.view.rows = *s.rows;
    g.view.selected = s.selected;
    const Image im = g.page.draw(g.view);
    if (!write_bmp(dir + L"\\" + s.name, launcher::to_bgra(im), im.w, im.h)) return 1;
  }
  g.view.preparing = 41;
  const Image im = g.page.draw(g.view);
  return write_bmp(dir + L"\\firststart.bmp", launcher::to_bgra(im), im.w, im.h) ? 0 : 1;
}

// Each tab with the real rows and values (pictures for the site: tools/site_images.py).
int pages(const std::wstring& dir) {
  for (int t = 0; t < static_cast<int>(launcher::tabs().size()); ++t) {
    g.view.tab = t;
    refresh_rows();
    const Image im = g.page.draw(g.view);
    if (!write_bmp(dir + L"\\page" + std::to_wstring(t) + L".bmp", launcher::to_bgra(im), im.w, im.h)) return 1;
  }
  return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  g.game = exe_dir();
  std::wstring shot_dir;
  bool real_pages = false;
  for (int i = 1; i + 1 < __argc; ++i) {
    if (wcscmp(__wargv[i], L"--game") == 0) g.game = __wargv[++i];
    else if (wcscmp(__wargv[i], L"--shot") == 0) shot_dir = __wargv[++i];
    else if (wcscmp(__wargv[i], L"--pages") == 0) shot_dir = __wargv[++i], real_pages = true;
  }
  if (__argc == 6 && wcscmp(__wargv[3], L"--install") == 0) {  // tests: --game <dir> --install <desktop> <answer>
    const install::HookResult h = install::put_hook(g.game);
    install::put_settings(g.game);
    if (h.state != install::Hook::missing && h.state != install::Hook::blocked) install::restore_saves(g.game);
    const install::Desktop desk{{__wargv[4]}};
    const install::Ask q = install::question(g.game, desk);
    const bool never = wcscmp(__wargv[5], L"never") == 0;
    if (q != install::Ask::nothing) install::answer(g.game, desk, wcscmp(__wargv[5], L"yes") == 0, never);
    return 10 * static_cast<int>(h.state) + static_cast<int>(q);
  }
  if (__argc == 3 && wcscmp(__wargv[1], L"--shaders") == 0) {
    ddraw11::set_shader_cache(__wargv[2]);
    const int left = ddraw11::prepare_shaders(nullptr, nullptr);
    return left ? left : ddraw11::compact_shader_cache() > 0 ? 0 : -1;
  }
  std::string err;
  if (!g.page.load(g.game, &err)) {
    const std::wstring msg = L"The game's files were not found in\n" + g.game +
                             L"\n\nPut MM9Revival.exe in the Might and Magic 9 folder.\n\n(" + widen(err) + L")";
    if (shot_dir.empty()) MessageBoxW(nullptr, msg.c_str(), kTitle, MB_ICONERROR);
    else fwprintf(stderr, L"%ls\n", msg.c_str());
    return 1;
  }
  launcher::Settings settings(g.game + L"\\mm9revival\\mm9revival.ini");
  g.settings = &settings;
  for (const launcher::Tab& t : launcher::tabs()) g.view.tabs.push_back(t.name);
  g.view.link = kLink;
  g.view.version = std::string("v") + MM9R_VERSION;
  if (!shot_dir.empty()) return real_pages ? pages(shot_dir) : shots(shot_dir);
  play::log_open(g.game);
  first_steps();
  ask_shortcut();

  refresh_rows();
  compose();
  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kClass;
  HICON icon_big = nullptr, icon_small = nullptr;  // the game's own icon, read at run time
  ExtractIconExW((g.game + L"\\lithtech.exe").c_str(), 0, &icon_big, &icon_small, 1);
  wc.hIcon = icon_big;
  wc.hIconSm = icon_small;
  RegisterClassExW(&wc);
  const RECT r = place();
  g.wnd = CreateWindowExW(WS_EX_APPWINDOW, kClass, kTitle, WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, r.left, r.top,
                          r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
  if (!g.wnd) return 1;
  ShowWindow(g.wnd, show);
  UpdateWindow(g.wnd);
  prepare_shaders();
  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (g.shaders.joinable()) {  // closed meanwhile: only the compiles already running end (seconds), what is done is kept
    g.stop_shaders = true;
    g.shaders.join();
  }
  if (icon_big) DestroyIcon(icon_big);
  if (icon_small) DestroyIcon(icon_small);
  return 0;
}
