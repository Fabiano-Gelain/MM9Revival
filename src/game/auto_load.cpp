#include "game/auto_load.h"

#include <windows.h>

#include <cmath>
#include <intrin.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/pe.h"
#include "ddraw11/ddraw11.h"
#include "game/frame_cap.h"
#include "game/map_fog.h"
#include "game/render_attach.h"
#include "game/save_list.h"
#include "game/shot_meter.h"
#include "game/window_map.h"

namespace mm9r::auto_load {
namespace {

// cshell.dll (preferred base 0x10000000, relocated at run time) addresses, as RVAs; docs/research/saves_state.md.
// Each data address is checked through an instruction that references it (relocated absolute operand).
constexpr uintptr_t kLoadGameRva = 0xa8470;       // bool __cdecl LoadGame(const char* save_name, char slot)
constexpr uintptr_t kQuickLoadCallRva = 0xa6c48;  // push 0; push "quicksave"; call LoadGame
constexpr uintptr_t kQuickSaveStrRva = 0xd82f4;   // "quicksave"
constexpr uintptr_t kScreenMgrRva = 0x173608;     // screen manager pointer; manager +4 = current screen
constexpr uintptr_t kScreenMgrRefRva = 0x9c256;   // mov [screen manager], eax (a3 imm32)
constexpr uintptr_t kScreenMgrVtblRva = 0xc96e8;  // screen manager vtable
constexpr uintptr_t kMainMenuVtblRva = 0xc3c18;   // main menu screen vtable
constexpr uintptr_t kMainMenuRefRva = 0x34f8c;    // mov dword [esi], main menu vtable (c7 06 imm32)
constexpr uintptr_t kWorldNameRva = 0x173620;     // current world path, char[]
constexpr uintptr_t kWorldNameRefRva = 0x9c55b;   // push world name (68 imm32)
constexpr uint8_t kLoadGameHead[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68};
// The load screen (0x100396a0, no game running) loads with LoadSavedGame(name, slot = list index +0xb8) at
// 0x100a8970 (call at 0x100397dc): keeps the save's position, unlike LoadGame above (save Luz, F3.4c). The slot
// selects the minisaves (worlds left earlier) restored; the menu passed 6 for Luz (load meter). Head checked without the relocated push operand: mov eax, fs:[0]; push -1 | ... push eax;
// mov eax, 0x1568.
constexpr uintptr_t kLoadSavedRva = 0xa8970, kLoadSavedCallRva = 0x397dc;
constexpr uint8_t kLoadSavedHead[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
constexpr uint8_t kLoadSavedHead2[] = {0x50, 0xb8, 0x68, 0x15, 0x00, 0x00};  // at +0xd
// Movie screens (intro, logos): vtable slot 85 (+0x154) = movie update 0x10033890, slot 86 (+0x158) = skip
// 0x100338f0 (stops the video at +0x7c, marks it skipped at +0x89, calls the class's next-screen slot 87; the logo
// classes then go straight to the main menu) or a jmp thunk to it (3DO logo 0x10033ed0, New World logo
// 0x10033e40). +0x7c = video handle, +0x8a = video started.
constexpr uintptr_t kMovieUpdateRva = 0x33890, kMovieSkipRva = 0x338f0;
constexpr uint8_t kMovieSkipHead[] = {0x56, 0x8b, 0xf1, 0x8b, 0x8e, 0x80, 0x00, 0x00, 0x00, 0x8b, 0x56, 0x7c};
using ScreenMethodFn = void(__fastcall*)(void* self, void* edx);

using LoadGameFn = bool(__cdecl*)(const char*, char);

uintptr_t g_cshell = 0;  // base once checked; 0 = not loaded / not checked yet
bool g_checked = false, g_ok = false;
std::string g_save;
std::vector<uint32_t> g_shots;
std::vector<int> g_pick;  // [Debug] AutoLoadPick: pixels for the ddraw11 pick meter at each shot frame
uint32_t g_quit = 0, g_timeout_ms = 0;
bool g_quit_console = false;  // [Debug] AutoLoadQuitVia=console: the engine's "quit" command (normal shutdown)
// [Debug] AutoLoadConsole=frame:command|frame:command: engine console lines run at world frames (F5.0: renderer
// variables such as ModelShadowProj 1 set for one run, without touching autoexec.cfg).
struct ConsoleCmd {
  uint32_t frame;
  std::string line;
};
std::vector<ConsoleCmd> g_console;
bool g_census = false;
// lithtech.exe 0x419726: runs one console command line (docs/research/camera.md, F4.1).
constexpr uintptr_t kConsoleRun = 0x419726;
constexpr uint8_t kConsoleRunBytes[] = {0xff, 0x74, 0x24, 0x04, 0x68, 0xf8, 0x6e, 0x49, 0x00};
// AutoLoadKeys=frame:scan[:hold],...: a game key (DirectInput scan code, e.g. 67 = F9 quick load, 203 = left
// arrow) pressed at a world frame and released `hold` frames later (default 3) through SendInput, as if typed
// (F3.6b quick load runs; F5.3b holds an arrow key to turn the camera). Scan 1000 + c: the letter c (Windows code
// page) posted as typed text, whatever the keyboard layout (map notes, G2b3).
struct KeyPress {
  uint32_t frame;
  WORD scan;
  uint32_t hold;
};
std::vector<KeyPress> g_keys;
// AutoLoadClicks=frame:L|R:x:y,...: a mouse click at logical screen (x, y) (the mode's size) at a world frame:
// move + button down, button up 3 frames later, posted to the game window (F4.2 HUD edge checks). U|D: one wheel
// notch up/down at (x, y) instead (G1b1 save list scroll; no button up). H|V|E: hold the left button, move, let go
// (a drag in steps, G2b1).
struct Click {
  uint32_t frame;
  bool right;
  int x, y;
  int wheel = 0;  // +1 up, -1 down; 0 = a button click
  char drag = 0;  // 'H', 'V', 'E' or 0
};
std::vector<Click> g_clicks;

void send_click(const Click& c, bool up, uint32_t frame) {
  if (c.wheel) {
    if (up) return;
    const bool ok = window_map::post_mouse(WM_MOUSEWHEEL, MAKEWPARAM(0, c.wheel * WHEEL_DELTA), c.x, c.y);
    CORE_LOG("auto_load: world frame %u: wheel %s at (%d,%d)%s", frame, c.wheel > 0 ? "up" : "down", c.x, c.y,
             ok ? "" : " (not posted: no display mode)");
    return;
  }
  if (c.drag) {
    if (up) return;
    const UINT dm = c.drag == 'H' ? WM_LBUTTONDOWN : (c.drag == 'E' ? WM_LBUTTONUP : WM_MOUSEMOVE);
    bool sent = window_map::post_mouse(WM_MOUSEMOVE, c.drag == 'V' ? MK_LBUTTON : 0, c.x, c.y);
    if (dm != WM_MOUSEMOVE) sent = window_map::post_mouse(dm, dm == WM_LBUTTONDOWN ? MK_LBUTTON : 0, c.x, c.y) && sent;
    CORE_LOG("auto_load: world frame %u: drag %c at (%d,%d)%s", frame, c.drag, c.x, c.y,
             sent ? "" : " (not posted: no display mode)");
    return;
  }
  bool ok = true;
  if (!up) ok = window_map::post_mouse(WM_MOUSEMOVE, 0, c.x, c.y);
  const UINT m = c.right ? (up ? WM_RBUTTONUP : WM_RBUTTONDOWN) : (up ? WM_LBUTTONUP : WM_LBUTTONDOWN);
  const WPARAM wp = up ? 0 : (c.right ? MK_RBUTTON : MK_LBUTTON);
  ok = window_map::post_mouse(m, wp, c.x, c.y) && ok;
  CORE_LOG("auto_load: world frame %u: %s %s at (%d,%d)%s", frame, c.right ? "right" : "left", up ? "up" : "down", c.x,
           c.y, ok ? "" : " (not posted: no display mode)");
}

// AutoLoadReturnSec=N: when a window of the game is minimized (e.g. by an Alt+Tab from AutoLoadKeys), wait N s
// and press Alt+Tab to come back (F3.6b: focus lost -> renderer restart -> return -> quick load).
uint32_t g_return_sec = 0;

BOOL CALLBACK find_iconic(HWND w, LPARAM out) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid == GetCurrentProcessId() && IsWindowVisible(w) && IsIconic(w)) {
    *reinterpret_cast<HWND*>(out) = w;
    return FALSE;
  }
  return TRUE;
}

DWORD WINAPI return_thread(void*) {
  for (int n = 0; n < 8;) {
    HWND w = nullptr;
    EnumWindows(&find_iconic, reinterpret_cast<LPARAM>(&w));
    if (!w) {
      Sleep(100);
      continue;
    }
    ++n;
    CORE_LOG("auto_load: game window minimized; Alt+Tab back in %u s", g_return_sec);
    Sleep(g_return_sec * 1000u);
    INPUT in[4] = {};
    const WORD sc[4] = {56, 15, 15, 56};
    for (int i = 0; i < 4; ++i) {
      in[i].type = INPUT_KEYBOARD;
      in[i].ki.wScan = sc[i];
      in[i].ki.dwFlags = KEYEVENTF_SCANCODE | (i >= 2 ? KEYEVENTF_KEYUP : 0);
    }
    const UINT sent = SendInput(4, in, sizeof(INPUT));
    Sleep(1500);
    CORE_LOG("auto_load: Alt+Tab sent (%u events); window %s", sent, IsIconic(w) ? "still minimized" : "restored");
  }
  return 0;
}

BOOL CALLBACK find_visible(HWND w, LPARAM out) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid == GetCurrentProcessId() && IsWindowVisible(w) && !IsIconic(w) && !GetWindow(w, GW_OWNER)) {
    *reinterpret_cast<HWND*>(out) = w;
    return FALSE;
  }
  return TRUE;
}

// SendInput reaches only the foreground window, and Windows refuses SetForegroundWindow to a process that did not
// get the last input (the game launched by a script while another window keeps focus). Joining the foreground
// thread's input state first is the documented way the call is accepted (F5.3a: keys lost in run f53a_m2).
bool ensure_foreground() {
  const HWND fg = GetForegroundWindow();
  DWORD fg_pid = 0;
  const DWORD fg_tid = fg ? GetWindowThreadProcessId(fg, &fg_pid) : 0;
  if (fg && fg_pid == GetCurrentProcessId()) return true;
  HWND w = nullptr;
  EnumWindows(&find_visible, reinterpret_cast<LPARAM>(&w));
  if (!w) return false;
  const DWORD me = GetCurrentThreadId();
  const bool joined = fg_tid && fg_tid != me && AttachThreadInput(me, fg_tid, TRUE);
  BringWindowToTop(w);
  const BOOL ok = SetForegroundWindow(w);
  if (joined) AttachThreadInput(me, fg_tid, FALSE);
  CORE_LOG("auto_load: game window brought to the foreground (%s, joined input %s)", ok ? "accepted" : "refused",
           joined ? "yes" : "no");
  return ok != FALSE;
}

void send_scan(WORD scan, bool up, uint32_t frame) {
  if (scan > 1000) {
    if (!up)
      CORE_LOG("auto_load: letter %u at world frame %u%s", scan - 1000u, frame,
               window_map::post_char(static_cast<uint8_t>(scan - 1000)) ? "" : " (not posted: no display mode)");
    return;
  }
  if (!up) ensure_foreground();
  INPUT in = {};
  in.type = INPUT_KEYBOARD;
  in.ki.wScan = static_cast<WORD>(scan & 0x7f);
  in.ki.dwFlags = KEYEVENTF_SCANCODE | (up ? KEYEVENTF_KEYUP : 0) | ((scan & 0x80) ? KEYEVENTF_EXTENDEDKEY : 0);
  const UINT n = SendInput(1, &in, sizeof in);
  // SendInput goes to the foreground window: say whether it is the game's (another window steals the keys).
  DWORD pid = 0;
  const HWND fg = GetForegroundWindow();
  if (fg) GetWindowThreadProcessId(fg, &pid);
  CORE_LOG("auto_load: key scan %u %s at world frame %u (SendInput %u, foreground %s)", scan, up ? "up" : "down",
           frame, n, !fg ? "none" : pid == GetCurrentProcessId() ? "game" : "OTHER PROCESS (keys lost)");
}
// AutoLoadTurn=frame:dx:frames[:dy],... (or / between turns): from a world frame on, a relative mouse move of dx (mickeys) each frame for
// `frames` frames through SendInput (mouse look turns the camera; F5.3b2 360-degree camera turns). The camera yaw
// is logged every 15 frames of a turn and at its end (from the last world scene's rotation).
struct Turn {
  uint32_t frame;
  int dx;
  uint32_t frames;
  int dy;  // optional 4th field: mouse move down per frame (look up / down)
};
std::vector<Turn> g_turns;

float cam_yaw_deg() {
  const render_attach::Camera c = render_attach::last_camera();
  const float x = c.rot[0], y = c.rot[1], z = c.rot[2], w = c.rot[3];
  // Forward (local +z) of the rotation, yaw around y.
  const float fx = 2 * (x * z + w * y), fz = 1 - 2 * (x * x + y * y);
  return std::atan2(fx, fz) * 57.29578f;
}

void turn_step(const Turn& t, uint32_t frame) {
  if (frame == t.frame) ensure_foreground();
  if (frame < t.frame || frame > t.frame + t.frames) return;
  const uint32_t k = frame - t.frame;
  if (k % 15 == 0 || k == t.frames)
    CORE_LOG("auto_load: turn dx %d frame %u/%u yaw %.1f deg", t.dx, k, t.frames, cam_yaw_deg());
  if (k == t.frames) return;
  INPUT in = {};
  in.type = INPUT_MOUSE;
  in.mi.dx = t.dx;
  in.mi.dy = t.dy;
  in.mi.dwFlags = MOUSEEVENTF_MOVE;
  SendInput(1, &in, sizeof in);
}

DWORD g_start = 0;
uint32_t g_menu_frames = 0, g_world_frames = 0, g_last_scenes = 0;
bool g_loaded = false, g_done = false;
bool g_skip_on = false;      // [Game] SkipIntro: skip the start movies until the main menu shows
bool g_skip_ok = false;      // movie skip code checked
bool g_intro_done = false;   // the main menu was current once: movies after it (new game, ending) play
uint32_t g_skips = 0;
constexpr uint32_t kMenuFrames = 60;  // main menu on screen this many frames before the load (fade-in done)
int g_slot = 0;                       // [Debug] AutoLoadSlot: slot argument of auto_load's load
// AutoLoad=@menu (F4.3b): no save; "world frames" are every frame from the main menu on, so keys, clicks and
// shots drive the menus themselves (new game, character creation).
bool g_menu_mode = false;
bool g_saved_ok = false;              // LoadSavedGame (menu load) code checked

// Load meter (F3.4c): every LoadGame call (menu, quick load, auto_load) with its arguments and caller, and the
// camera at world frames 1 and 120 after it, so a menu load and an auto_load of the same save can be compared.
LoadGameFn g_load_orig = nullptr, g_saved_orig = nullptr;
bool g_load_hooked = false;
uint32_t g_load_scenes = 0, g_load_frames = 0;
bool g_load_watch = false;

bool read_bytes(uintptr_t addr, void* out, size_t n) {
  __try {
    std::memcpy(out, reinterpret_cast<const void*>(addr), n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

bool read_u32(uintptr_t addr, uint32_t* out) { return read_bytes(addr, out, 4); }

// The instruction at rva has `op` opcode bytes followed by the relocated absolute address of target_rva.
bool refers(uintptr_t base, uintptr_t rva, const uint8_t* op, size_t n, uintptr_t target_rva) {
  uint8_t b[8] = {};
  uint32_t v = 0;
  if (!read_bytes(base + rva, b, n) || std::memcmp(b, op, n) != 0) return false;
  return read_u32(base + rva + n, &v) && v == base + target_rva;
}

bool check(uintptr_t base) {
  uint8_t head[sizeof(kLoadGameHead)] = {};
  const bool load_ok = read_bytes(base + kLoadGameRva, head, sizeof(head)) &&
                       std::memcmp(head, kLoadGameHead, sizeof(head)) == 0;
  // push 0 (6a 00); push "quicksave" (68 imm32); call rel32 -> LoadGame
  uint8_t q[12] = {};
  bool quick_ok = read_bytes(base + kQuickLoadCallRva, q, sizeof(q)) && q[0] == 0x6a && q[1] == 0 && q[2] == 0x68 &&
                  q[7] == 0xe8;
  if (quick_ok) {
    uint32_t str = 0;
    int32_t rel = 0;
    std::memcpy(&str, q + 3, 4);
    std::memcpy(&rel, q + 8, 4);
    char name[10] = {};
    quick_ok = str == base + kQuickSaveStrRva && read_bytes(base + kQuickSaveStrRva, name, sizeof(name)) &&
               std::memcmp(name, "quicksave", 10) == 0 &&
               base + kQuickLoadCallRva + 12 + static_cast<uintptr_t>(rel) == base + kLoadGameRva;
  }
  const uint8_t op_mov_eax[] = {0xa3}, op_mov_esi[] = {0xc7, 0x06}, op_push[] = {0x68};
  const bool mgr_ok = refers(base, kScreenMgrRefRva, op_mov_eax, 1, kScreenMgrRva);
  const bool menu_ok = refers(base, kMainMenuRefRva, op_mov_esi, 2, kMainMenuVtblRva);
  const bool world_ok = refers(base, kWorldNameRefRva, op_push, 1, kWorldNameRva);
  uint8_t sk[sizeof(kMovieSkipHead)] = {};
  g_skip_ok = read_bytes(base + kMovieSkipRva, sk, sizeof(sk)) && std::memcmp(sk, kMovieSkipHead, sizeof(sk)) == 0;
  CORE_LOG("auto_load: cshell at %08x checks: LoadGame %s, quick load call %s, screen manager %s, main menu %s, "
           "world name %s, movie skip %s",
           static_cast<unsigned>(base), load_ok ? "ok" : "MISMATCH", quick_ok ? "ok" : "MISMATCH",
           mgr_ok ? "ok" : "MISMATCH", menu_ok ? "ok" : "MISMATCH", world_ok ? "ok" : "MISMATCH",
           g_skip_ok ? "ok" : "MISMATCH");
  uint8_t h1[sizeof(kLoadSavedHead)] = {}, h2[sizeof(kLoadSavedHead2)] = {}, call[5] = {};
  bool saved_ok = read_bytes(base + kLoadSavedRva, h1, sizeof h1) && std::memcmp(h1, kLoadSavedHead, sizeof h1) == 0 &&
                  read_bytes(base + kLoadSavedRva + 0xd, h2, sizeof h2) &&
                  std::memcmp(h2, kLoadSavedHead2, sizeof h2) == 0 && read_bytes(base + kLoadSavedCallRva, call, 5) &&
                  call[0] == 0xe8;
  if (saved_ok) {
    int32_t rel = 0;
    std::memcpy(&rel, call + 1, 4);
    saved_ok = base + kLoadSavedCallRva + 5 + static_cast<uintptr_t>(rel) == base + kLoadSavedRva;
  }
  g_saved_ok = saved_ok;
  CORE_LOG("auto_load: LoadSavedGame (menu load) %s", saved_ok ? "ok" : "MISMATCH (LoadGame used)");
  return load_ok && quick_ok && mgr_ok && menu_ok && world_ok;
}

bool logged_load(LoadGameFn fn, const char* what, const char* name, char slot, void* ret) {
  slot = save_list::screen_load_slot(name, slot, ret);  // the load screen passes its row (G1b1)
  char by[96];
  core::pe::where(reinterpret_cast<uintptr_t>(ret), by, sizeof by);
  CORE_LOG("load: %s(\"%s\", slot %d) called from %s", what, name ? name : "(null)", static_cast<int>(slot), by);
  map_fog::load_begin();
  const bool r = fn(name, slot);
  map_fog::load_end(name, r);
  CORE_LOG("load: %s -> %s; world \"%s\"", what, r ? "true" : "false", world_name());
  if (r) {
    g_load_watch = true;
    g_load_frames = 0;
    g_load_scenes = render_attach::scenes();
  }
  return r;
}

bool __cdecl load_game_detour(const char* name, char slot) {
  return logged_load(g_load_orig, "LoadGame", name, slot, _ReturnAddress());
}
bool __cdecl load_saved_detour(const char* name, char slot) {
  return logged_load(g_saved_orig, "LoadSavedGame", name, slot, _ReturnAddress());
}

void watch_load() {
  if (!g_load_watch) return;
  const uint32_t sc = render_attach::scenes();
  if (sc == g_load_scenes) return;
  g_load_scenes = sc;
  ++g_load_frames;
  if (g_load_frames != 1 && g_load_frames != 120) return;
  const render_attach::Camera c = render_attach::last_camera();
  CORE_LOG("load: world frame %u world \"%s\" cam pos (%.2f,%.2f,%.2f) rot (%.4f,%.4f,%.4f,%.4f)", g_load_frames,
           world_name(), c.pos[0], c.pos[1], c.pos[2], c.rot[0], c.rot[1], c.rot[2], c.rot[3]);
  if (g_load_frames == 120) g_load_watch = false;
}

// The main menu is the current screen of the screen manager.
bool main_menu_current() {
  uint32_t mgr = 0, mgr_vt = 0, cur = 0, vt = 0;
  if (!read_u32(g_cshell + kScreenMgrRva, &mgr) || !mgr) return false;
  if (!read_u32(mgr, &mgr_vt) || mgr_vt != g_cshell + kScreenMgrVtblRva) return false;
  if (!read_u32(mgr + 4, &cur) || !cur) return false;
  return read_u32(cur, &vt) && vt == g_cshell + kMainMenuVtblRva;
}

// Current screen pointer and its vtable, 0 when unknown.
bool current_screen(uint32_t* screen, uint32_t* vt) {
  uint32_t mgr = 0, mgr_vt = 0;
  if (!read_u32(g_cshell + kScreenMgrRva, &mgr) || !mgr) return false;
  if (!read_u32(mgr, &mgr_vt) || mgr_vt != g_cshell + kScreenMgrVtblRva) return false;
  return read_u32(mgr + 4, screen) && *screen && read_u32(*screen, vt) && *vt;
}

// A movie screen with its video playing: call its skip slot (what a key press does).
void skip_movie() {
  uint32_t scr = 0, vt = 0, update = 0, skip = 0, video = 0;
  uint8_t started = 0;
  if (!current_screen(&scr, &vt)) return;
  if (!read_u32(vt + 85 * 4, &update) || update != g_cshell + kMovieUpdateRva) return;
  if (!read_u32(vt + 86 * 4, &skip)) return;
  if (skip != g_cshell + kMovieSkipRva) {  // accept only a 5-byte jmp straight to the checked skip function
    uint8_t j[5] = {};
    int32_t rel = 0;
    if (!read_bytes(skip, j, 5) || j[0] != 0xe9) return;
    std::memcpy(&rel, j + 1, 4);
    if (skip + 5 + static_cast<uint32_t>(rel) != g_cshell + kMovieSkipRva) return;
  }
  if (!read_u32(scr + 0x7c, &video) || !video || !read_bytes(scr + 0x8a, &started, 1) || !started) return;
  ++g_skips;
  CORE_LOG("auto_load: movie screen %08x (vtable rva %05x) skipped, %lu ms after start", scr,
           static_cast<unsigned>(vt - g_cshell), GetTickCount() - g_start);
  reinterpret_cast<ScreenMethodFn>(skip)(reinterpret_cast<void*>(scr), nullptr);
}

void tag_for(uint32_t frame, char* out, size_t n) {
  std::string s = g_save;
  for (char& ch : s)
    if (ch == ' ' || ch == '\\' || ch == '/' || ch == ':') ch = '_';
  std::snprintf(out, n, "%s_w%05u", s.c_str(), frame);
}

void finish_run(const char* why, UINT code) {
  CORE_LOG("auto_load: %s, process exits (code %u)", why, code);
  ExitProcess(code);
}

void on_frame_end() {
  if (g_done) return;
  if (!g_checked) {
    if (g_timeout_ms && GetTickCount() - g_start > g_timeout_ms) finish_run("timeout before cshell.dll", 3);
    HMODULE m = GetModuleHandleW(L"cshell.dll");
    if (!m) return;
    g_checked = true;
    g_ok = check(reinterpret_cast<uintptr_t>(m));
    if (!g_ok) {
      g_done = true;
      CORE_LOG("auto_load: off (game code differs)");
      return;
    }
    g_cshell = reinterpret_cast<uintptr_t>(m);
  }
  if (!g_load_hooked) {
    g_load_hooked = true;
    core::hook::install(g_cshell + kLoadGameRva, kLoadGameHead, reinterpret_cast<void*>(&load_game_detour),
                        reinterpret_cast<void**>(&g_load_orig), "cshell LoadGame (load meter)");
    if (g_saved_ok)
      core::hook::install(g_cshell + kLoadSavedRva, kLoadSavedHead, reinterpret_cast<void*>(&load_saved_detour),
                          reinterpret_cast<void**>(&g_saved_orig), "cshell LoadSavedGame (load meter)");
  }
  watch_load();
  if (g_skip_on && g_skip_ok && !g_intro_done) {
    if (main_menu_current()) {
      g_intro_done = true;
      CORE_LOG("auto_load: main menu after %lu ms, %u movies skipped", GetTickCount() - g_start, g_skips);
    } else {
      skip_movie();
    }
  }
  if (g_save.empty()) return;
  if (!g_loaded) {
    if (g_timeout_ms && GetTickCount() - g_start > g_timeout_ms) finish_run("timeout waiting for the main menu", 3);
    g_menu_frames = main_menu_current() ? g_menu_frames + 1 : 0;
    if (g_menu_frames < kMenuFrames) return;
    g_loaded = true;
    if (g_menu_mode) {
      CORE_LOG("auto_load: menu run: frames count from the main menu on (no save loaded)");
      g_start = GetTickCount();
      return;
    }
    const DWORD t0 = GetTickCount();
    const int slot = g_slot;
    // As the load screen does when no game runs (LoadSavedGame); LoadGame only if that code differs.
    const LoadGameFn fn = reinterpret_cast<LoadGameFn>(g_cshell + (g_saved_ok ? kLoadSavedRva : kLoadGameRva));
    const bool r = fn(g_save.c_str(), static_cast<char>(slot));
    CORE_LOG("auto_load: %s(\"%s\", slot %d) from the main menu -> %s (%lu ms); world \"%s\"",
             g_saved_ok ? "LoadSavedGame" : "LoadGame", g_save.c_str(), slot, r ? "true" : "false",
             GetTickCount() - t0, world_name());
    if (!r) finish_run("save not loaded", 4);
    g_last_scenes = render_attach::scenes();
    g_start = GetTickCount();
    return;
  }
  // World frames: from the first world scene on, every frame counts (a full-screen menu such as the inventory
  // draws no scene, F4.1).
  const uint32_t sc = render_attach::scenes();
  if (!g_menu_mode && sc == g_last_scenes && !g_world_frames) {
    if (g_timeout_ms && !g_world_frames && GetTickCount() - g_start > g_timeout_ms)
      finish_run("timeout waiting for the world", 3);
    return;
  }
  g_last_scenes = sc;
  ++g_world_frames;
  if (g_world_frames == 1 && !g_menu_mode) CORE_LOG("auto_load: first world frame, world \"%s\"", world_name());
  for (uint32_t f : g_shots) {
    if (f != g_world_frames) continue;
    char tag[96];
    tag_for(f, tag, sizeof(tag));
    shot::request(tag);
    // The shot is the next frame: the pick meter covers exactly the draws of that frame (ours backend only).
    if (!g_pick.empty()) ddraw11::pick(g_pick.data(), static_cast<int>(g_pick.size() / 2));
    // [Debug] AutoLoadCensus=1: the shot frame's draws grouped by pass (F5.0, ours backend only).
    if (g_census) ddraw11::census();
  }
  for (const KeyPress& k : g_keys) {
    if (k.frame == g_world_frames) send_scan(k.scan, false, g_world_frames);
    if (k.frame + k.hold == g_world_frames) send_scan(k.scan, true, g_world_frames);
  }
  for (const Turn& t : g_turns) turn_step(t, g_world_frames);
  for (const Click& c : g_clicks) {
    if (c.frame == g_world_frames) send_click(c, false, g_world_frames);
    if (c.frame + 3 == g_world_frames) send_click(c, true, g_world_frames);
  }
  for (const ConsoleCmd& c : g_console) {
    if (c.frame != g_world_frames) continue;
    if (std::memcmp(reinterpret_cast<void*>(kConsoleRun), kConsoleRunBytes, sizeof(kConsoleRunBytes)) != 0) {
      CORE_LOG("auto_load: console \"%s\" skipped at world frame %u: console code differs", c.line.c_str(),
               g_world_frames);
      continue;
    }
    CORE_LOG("auto_load: console \"%s\" at world frame %u", c.line.c_str(), g_world_frames);
    reinterpret_cast<void(__cdecl*)(const char*)>(kConsoleRun)(c.line.c_str());
  }
  // The shot is taken at the next swap: quit one frame later.
  if (g_quit && g_world_frames >= g_quit + 1) {
    g_done = true;
    if (g_quit_console && std::memcmp(reinterpret_cast<void*>(kConsoleRun), kConsoleRunBytes, sizeof(kConsoleRunBytes)) == 0) {
      CORE_LOG("auto_load: AutoLoadQuit reached, console 'quit' (normal shutdown)");
      reinterpret_cast<void(__cdecl*)(const char*)>(kConsoleRun)("quit");
      return;
    }
    finish_run("AutoLoadQuit reached", 0);
  }
}

}  // namespace

bool movie_screen_current() {
  uint32_t scr = 0, vt = 0, update = 0;
  return g_cshell && current_screen(&scr, &vt) && read_u32(vt + 85 * 4, &update) && update == g_cshell + kMovieUpdateRva;
}

bool loot_screen_current() {
  constexpr uintptr_t kTreasureVtblRva = 0xc13a0, kTreasureInitRva = 0x2cf30;
  uint32_t scr = 0, vt = 0, init = 0;
  return g_cshell && current_screen(&scr, &vt) && vt == g_cshell + kTreasureVtblRva && read_u32(vt + 68 * 4, &init) &&
         init == g_cshell + kTreasureInitRva;
}

const char* world_name() {
  static char buf[96];
  buf[0] = 0;
  if (!g_checked) {
    HMODULE m = GetModuleHandleW(L"cshell.dll");
    if (!m) return buf;
    g_checked = true;
    g_ok = check(reinterpret_cast<uintptr_t>(m));
    if (g_ok) g_cshell = reinterpret_cast<uintptr_t>(m);
    else g_done = true;
  }
  if (!g_ok || !g_cshell) return buf;
  if (!read_bytes(g_cshell + kWorldNameRva, buf, sizeof(buf) - 1)) buf[0] = 0;
  buf[sizeof(buf) - 1] = 0;
  return buf;
}

void install() {
  g_save = core::ini::get_str("Debug", "AutoLoad", "");
  g_skip_on = core::ini::get_bool("Game", "SkipIntro", false);
  g_start = GetTickCount();
  if (g_skip_on) CORE_LOG("auto_load: SkipIntro on (start movies skipped as soon as each plays)");
  // Always on: the load meter hooks LoadGame once cshell.dll is checked.
  frame_cap::on_frame_end(&on_frame_end);
  if (g_save.empty()) return;
  g_menu_mode = g_save == "@menu";
  g_slot = core::ini::get_int("Debug", "AutoLoadSlot", 0);
  const std::string list = core::ini::get_str("Debug", "AutoLoadShots", "180,600");
  for (const char* p = list.c_str(); *p;) {
    char* end = nullptr;
    const unsigned long v = std::strtoul(p, &end, 10);
    if (end == p) break;
    if (v) g_shots.push_back(static_cast<uint32_t>(v));
    p = (*end == ',') ? end + 1 : end;
  }
  // AutoLoadPick=x,y,x,y (commas only: ";" starts an INI comment; up to 4 pixels of the 800x600 game image).
  const std::string pk = core::ini::get_str("Debug", "AutoLoadPick", "");
  for (const char* p = pk.c_str(); *p && g_pick.size() < 8;) {
    char* end = nullptr;
    const long v = std::strtol(p, &end, 10);
    if (end == p) break;
    g_pick.push_back(static_cast<int>(v));
    p = (*end == ',' || *end == ';') ? end + 1 : end;
  }
  if (g_pick.size() & 1) g_pick.pop_back();
  const std::string keys = core::ini::get_str("Debug", "AutoLoadKeys", "");
  for (const char* p = keys.c_str(); *p;) {
    char* end = nullptr;
    const unsigned long f = std::strtoul(p, &end, 10);
    if (end == p || *end != ':') break;
    const char* q = end + 1;
    const unsigned long sc = std::strtoul(q, &end, 10);
    if (end == q || !f || !sc || (sc > 0xff && (sc <= 1000 || sc > 1255))) break;
    unsigned long hold = 3;
    if (*end == ':') {
      const char* h = end + 1;
      hold = std::strtoul(h, &end, 10);
      if (end == h || !hold) break;
    }
    g_keys.push_back({static_cast<uint32_t>(f), static_cast<WORD>(sc), static_cast<uint32_t>(hold)});
    p = (*end == ',') ? end + 1 : end;
  }
  const std::string turns = core::ini::get_str("Debug", "AutoLoadTurn", "");
  for (const char* p = turns.c_str(); *p;) {
    char* end = nullptr;
    const unsigned long f = std::strtoul(p, &end, 10);
    if (end == p || *end != ':') break;
    const char* q = end + 1;
    const long dx = std::strtol(q, &end, 10);
    if (end == q || *end != ':' || !f) break;
    const char* h = end + 1;
    const unsigned long n = std::strtoul(h, &end, 10);
    if (end == h || !n) break;
    long dy = 0;
    if (*end == ':') dy = std::strtol(end + 1, &end, 10);
    g_turns.push_back({static_cast<uint32_t>(f), static_cast<int>(dx), static_cast<uint32_t>(n), static_cast<int>(dy)});
    p = (*end == ',' || *end == '/') ? end + 1 : end;  // '/' too: ab_run -IniExtra splits keys on commas
  }
  const std::string clicks = core::ini::get_str("Debug", "AutoLoadClicks", "");
  for (const char* p = clicks.c_str(); *p;) {
    char* end = nullptr;
    const unsigned long f = std::strtoul(p, &end, 10);
    if (end == p || *end != ':' || !std::strchr("LRUDHVE", end[1]) || !end[1] || end[2] != ':') break;
    const bool right = end[1] == 'R';
    const int wheel = end[1] == 'U' ? 1 : (end[1] == 'D' ? -1 : 0);
    const char drag = std::strchr("HVE", end[1]) ? end[1] : 0;
    const char* q = end + 3;
    const long x = std::strtol(q, &end, 10);
    if (end == q || *end != ':') break;
    q = end + 1;
    const long y = std::strtol(q, &end, 10);
    if (end == q || !f) break;
    g_clicks.push_back({static_cast<uint32_t>(f), right, static_cast<int>(x), static_cast<int>(y), wheel, drag});
    p = (*end == ',') ? end + 1 : end;
  }
  g_census = core::ini::get_bool("Debug", "AutoLoadCensus", false);
  const std::string cons = core::ini::get_str("Debug", "AutoLoadConsole", "");
  for (size_t pos = 0; pos < cons.size();) {
    size_t bar = cons.find('|', pos);
    if (bar == std::string::npos) bar = cons.size();
    const std::string item = cons.substr(pos, bar - pos);
    pos = bar + 1;
    const size_t colon = item.find(':');
    if (colon == std::string::npos) continue;
    const unsigned long f = std::strtoul(item.c_str(), nullptr, 10);
    if (f && colon + 1 < item.size()) g_console.push_back({static_cast<uint32_t>(f), item.substr(colon + 1)});
  }
  g_return_sec = static_cast<uint32_t>(core::ini::get_int("Debug", "AutoLoadReturnSec", 0));
  if (g_return_sec) {
    HANDLE th = CreateThread(nullptr, 0, &return_thread, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
  }
  g_quit = static_cast<uint32_t>(core::ini::get_int("Debug", "AutoLoadQuit", 0));
  g_quit_console = _stricmp(core::ini::get_str("Debug", "AutoLoadQuitVia", "exit").c_str(), "console") == 0;
  g_timeout_ms = static_cast<uint32_t>(core::ini::get_int("Debug", "AutoLoadTimeoutSec", 180)) * 1000u;
  g_start = GetTickCount();
  CORE_LOG("auto_load: save \"%s\", %zu shots, %zu keys, %zu clicks, %zu console lines, quit after %u world "
           "frames, timeout %u s",
           g_save.c_str(), g_shots.size(), g_keys.size(), g_clicks.size(), g_console.size(), g_quit,
           g_timeout_ms / 1000u);
}

unsigned world_frames() { return g_world_frames; }

}  // namespace mm9r::auto_load
