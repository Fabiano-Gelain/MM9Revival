#include "game/save_list.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <string>
#include <vector>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/pe.h"
#include "core/save_list.h"
#include "game/map_fog.h"
#include "game/render_attach.h"
#include "game/save_meter.h"
#include "game/window_map.h"

namespace mm9r::save_list {
namespace {

namespace sl = core::save_list;

// cshell.dll RVAs (preferred base 0x10000000); docs/research/saves_state.md "Slots" and "Save list".
constexpr uintptr_t kFillRva = 0x38730;  // void __thiscall SaveLoadScreen::FillList(), ret
constexpr uint8_t kFillHead[] = {0x6a, 0xff, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x68};
constexpr uintptr_t kDeleteRva = 0x38cf0;  // void __thiscall SaveLoadScreen::DeleteSelected(), ret
constexpr uint8_t kDeleteHead[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68};
constexpr uintptr_t kThumbRva = 0x38e90;   // __thiscall SaveLoadScreen::ShowSelected(): thumbnail of row +0xb8
constexpr uint8_t kThumbHead[] = {0x6a, 0xff, 0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x68};
constexpr uintptr_t kSaveGameRva = 0xa80e0;  // char __cdecl SaveGame(const char* name, char slot)
constexpr uint8_t kSaveGameHead[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
constexpr uintptr_t kLoadRunningRva = 0xa8690;  // char __cdecl LoadGameRunning(const char* name, char slot)
constexpr uint8_t kLoadRunningHead[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff, 0x68};
// Game heap pair (mov eax, [heap]; test eax, eax; je ...; checked from +5, past the relocated address).
constexpr uintptr_t kAllocRva = 0x8d320;  // void* __cdecl alloc(size, file, line)
constexpr uint8_t kAllocAt5[] = {0x85, 0xc0, 0x74, 0x1d, 0x8b, 0x44, 0x24, 0x0c};
constexpr uintptr_t kFreeRva = 0x8d3a0;  // void __cdecl free(p)
constexpr uint8_t kFreeAt5[] = {0x85, 0xc0, 0x74, 0x13, 0x8b, 0x44, 0x24, 0x04};
constexpr uintptr_t kScreenMgrRva = 0x173608;  // screen manager*; +4 current screen
constexpr uintptr_t kLoadVtRva = 0xc46c4, kSaveVtRva = 0xc4944;  // load / save screen vtables
// Return addresses of the screen's calls: SaveGame (0x10039da8), LoadGame (0x10039747), LoadGameRunning
// (0x10039786), LoadSavedGame (0x100397dc).
constexpr uintptr_t kRetSave = 0x39dad, kRetLoadGame = 0x3974c, kRetLoadRunning = 0x3978b, kRetLoadSaved = 0x397e1;
constexpr uint8_t kRetSaveBytes[] = {0x83, 0xc4, 0x0c, 0x68, 0xe8, 0x03};  // add esp,0xc; push 1000 (Sleep)

// Screen fields (FillList, 0x100385f0): +0x88 save mode (char), +0x90 row controls[10], +0xb8 selected row,
// +0xd0 row save file names[10] ("<name>.hdr", 0x104-byte game heap buffers, freed by the destructor 0x100381f0).
// Row control vtable: +0x48 enable, +0x4c disable, +0xd4 set text (text, 0). Screen vtable +0xf8 set focus.
constexpr uintptr_t kModeOff = 0x88, kRowsOff = 0x90, kSelOff = 0xb8, kNamesOff = 0xd0;
constexpr int kNameCap = 0x104;

// Labels (G1b3, D416-D417): the game's text label factory 0x10030b50 (cdecl: id 0x41, int rect[4] {x, y, w, h},
// text, font, color, command -1; the screen's own details use it), the font table 0x100df8a8 (font = __thiscall
// 0x100a2050(id): 0x41 rows/details, 0x42, 0x43) and its color table (+0x324, 26 dwords). Label vtable: +0xd4 set text
// (text, length), +0xec justify (1/2/4 horizontal, 8/0x10/0x20 vertical), +0xa4 hide, +0xa8 show. Screen vtable +0xd0
// adds a child (the screen owns it). Rows (0x100391f0 / 0x10039840): x 0x11f, y 0x6c + 0x2d * row, 0xe0 x 0x28.
constexpr uintptr_t kLabelRva = 0x30b50;
constexpr uint8_t kLabelHead[] = {0x53, 0x56, 0x57, 0x68, 0x04, 0x03, 0x00, 0x00, 0x68};
constexpr uintptr_t kFontRva = 0xa2050;
constexpr uint8_t kFontHead[] = {0x51, 0x56, 0x57, 0x8b, 0x7c, 0x24, 0x10, 0x8b, 0xf1};
constexpr uintptr_t kFontTableRva = 0xdf8a8, kColorsOff = 0x324;
constexpr int kColors = 26;
constexpr int kRowX = 0x11f, kRowY = 0x6c, kRowStep = 0x2d, kRowW = 0xe0, kRowH = 0x28;
// Scroll bar (D418): an indicator right of the scrolled rows 2-9, drawn with the engine FillRect like the game's
// edit caret; hidden while a popup is up (this+0xf8, set by 0x10038b30). Colors: game table 0x18 / 0x16.
constexpr uintptr_t kPopupOff = 0xf8;
constexpr int kBarX = 524, kBarW = 4;  // against the frame's inner edge (x 528; shot 20261219_154241)
constexpr int kBarTop = kRowY + kRowStep * 2;
constexpr int kBarBottom = kRowY + kRowStep * 9 + kRowH, kThumbMin = 12;
int g_track_color = 0x18, g_thumb_color = 0x16;

using VoidThisFn = void(__fastcall*)(void* self, void* edx);
using SetTextFn = void(__fastcall*)(void* self, void* edx, const char* text, int flag);
using FocusFn = void(__fastcall*)(void* self, void* edx, void* control);
using AllocFn = void*(__cdecl*)(size_t, const char*, int);
using LabelFn = void*(__cdecl*)(int id, int* rect, const char* text, void* font, uint32_t color, int command);
using FontFn = void*(__fastcall*)(void* table, void* edx, int id);
// Font loader `0x100a1890` thiscall(table, pcx under art\, id (default color), flag, 256-color pcx or null): the
// game's A-font family also ships at 14/12/10/9/8 pt (ART.REZ) though no id uses them; the date uses the 12 pt
// copy of the row font (A18pt, ids 0x41-0x43).
using FontLoadFn = void*(__fastcall*)(void* table, void* edx, const char* pcx, int id, int flag, const char* pcx256);
constexpr uintptr_t kFontLoadRva = 0xa1890;
using ColorFn = void(__fastcall*)(void* font, void* edx, uint32_t rgb);
constexpr uint32_t kDateRgb = 0xa08f68;  // ~73% of the row font's dbc795
constexpr uint8_t kFontLoadHead[] = {0x81, 0xec, 0x04, 0x01, 0x00, 0x00, 0x8d, 0x44, 0x24, 0x00, 0x53, 0x8b};
constexpr const char* kDatePcx = "fonts\\A12ptFont.PCX";
constexpr const char* kDatePcx256 = "fonts\\A12ptFont 256.pcx";
using LabelTextFn = void(__fastcall*)(void* self, void* edx, const char* text, int length);
using IntArgFn = void(__fastcall*)(void* self, void* edx, int v);
using ChildFn = void(__fastcall*)(void* self, void* edx, void* child);
using FreeFn = void(__cdecl*)(void*);

bool g_meter = false;
bool g_hooked = false;
uintptr_t g_base = 0;
VoidThisFn g_fill_orig = nullptr, g_delete_orig = nullptr, g_thumb = nullptr;
SaveGameFn g_save_orig = nullptr, g_running_orig = nullptr;
AllocFn g_alloc = nullptr;
FreeFn g_free = nullptr;
bool g_ret_save_ok = false;
LabelFn g_label = nullptr;
FontFn g_font = nullptr;
FontLoadFn g_font_load = nullptr;
void* g_small_font = nullptr;
bool g_labels_ok = false;
// Indexes into the game's font and color tables (the meter logs the 26 colors).
int g_date_font = 0x43, g_date_color = 1, g_new_font = 0x41, g_new_color = 0x16;

// Our labels on the current screen (made at each fill: a screen is built once per opening and owns them).
void* g_date[sl::kRows] = {};
void* g_new_label = nullptr;  // on row 2: the new-save entry is the first scrolled one (offset 0)
bool g_new_shown = false;
int g_logged_sel = -1;  // meter: last selected row logged

// Screen state (game thread: fill, delete, save and the swap callback all run there).
void* g_screen = nullptr;
std::vector<sl::Save> g_saves;
sl::Layout g_layout;
int g_offset = 0;
int g_row_save[sl::kRows] = {};
std::atomic<int> g_pending{0};  // scroll rows asked by the window procedure
unsigned g_scrolls = 0;

template <class T>
T field(void* obj, uintptr_t off) {
  return *reinterpret_cast<T*>(static_cast<char*>(obj) + off);
}
template <class T>
T* field_ptr(void* obj, uintptr_t off) {
  return reinterpret_cast<T*>(static_cast<char*>(obj) + off);
}
void* vfn(void* obj, int off) { return (*reinterpret_cast<void***>(obj))[off / 4]; }

bool read_bytes(uintptr_t a, void* out, size_t n) {
  SIZE_T got = 0;
  return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), out, n, &got) && got == n;
}
bool head_ok(uintptr_t a, const uint8_t* h, size_t n) {
  uint8_t b[16] = {};
  return n <= sizeof b && read_bytes(a, b, n) && std::memcmp(b, h, n) == 0;
}

std::string save_dir() {
  char cwd[MAX_PATH] = {};
  GetCurrentDirectoryA(MAX_PATH, cwd);
  return std::string(cwd) + "\\savegames\\";
}

// .HDR +0x50 slot; -1 when the file is missing or short.
int read_hdr_slot(const std::string& path) {
  HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                         nullptr);
  if (f == INVALID_HANDLE_VALUE) return -1;
  uint8_t h[0x54] = {};
  DWORD got = 0;
  const BOOL ok = ReadFile(f, h, sizeof h, &got, nullptr);
  CloseHandle(f);
  if (!ok || got != sizeof h) return -1;
  uint32_t v = 0;
  std::memcpy(&v, h + 0x50, 4);
  return sl::slot_ok(v) ? static_cast<int>(v) : -1;
}

std::vector<sl::Save> scan() {
  std::vector<sl::Save> out;
  const std::string dir = save_dir();
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((dir + "*.hdr").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return out;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    std::string n = fd.cFileName;
    if (n.size() < 5) continue;
    n.resize(n.size() - 4);  // ".hdr"
    sl::Save s;
    s.name = n;
    s.slot = read_hdr_slot(dir + fd.cFileName);
    s.time = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
    out.push_back(s);
  } while (FindNextFileA(h, &fd));
  FindClose(h);
  return out;
}

void* row_control(void* screen, int row) { return field_ptr<void*>(screen, kRowsOff)[row]; }

uint32_t game_color(int i) {
  return *reinterpret_cast<uint32_t*>(g_base + kFontTableRva + kColorsOff + 4 * static_cast<uintptr_t>(i));
}

// "<short date> <short time>" of a file time in the Windows user's format (D416).
std::string date_text(uint64_t ft) {
  FILETIME f, lf;
  f.dwLowDateTime = static_cast<DWORD>(ft);
  f.dwHighDateTime = static_cast<DWORD>(ft >> 32);
  SYSTEMTIME st;
  if (!ft || !FileTimeToLocalFileTime(&f, &lf) || !FileTimeToSystemTime(&lf, &st)) return "";
  char d[64] = {}, t[64] = {};
  GetDateFormatA(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, d, sizeof d);
  GetTimeFormatA(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, t, sizeof t);
  return std::string(d) + " " + t;
}

void label_text(void* label, const char* text) {
  reinterpret_cast<LabelTextFn>(vfn(label, 0xd4))(label, nullptr, text, static_cast<int>(std::strlen(text)));
}
void label_shown(void* label, bool on) { reinterpret_cast<VoidThisFn>(vfn(label, on ? 0xa8 : 0xa4))(label, nullptr); }

void* table_font(int id) { return g_font(reinterpret_cast<void*>(g_base + kFontTableRva), nullptr, id); }

// The 12 pt row font, loaded once (the game keeps its table fonts for the session too); else the 18 pt one.
void* date_font() {
  static bool tried = false;
  if (!tried && g_font_load) {
    tried = true;
    g_small_font = g_font_load(reinterpret_cast<void*>(g_base + kFontTableRva), nullptr, kDatePcx, 0x41, 0, kDatePcx256);
    // Font vtable +0x58 recolors the glyphs (the loader gives id 0x41 color 0x16, drawn d6c694): a darker tan.
    if (g_small_font) reinterpret_cast<ColorFn>(vfn(g_small_font, 0x58))(g_small_font, nullptr, kDateRgb);
    CORE_LOG("save_list: date font %s %s", kDatePcx, g_small_font ? "loaded" : "not loaded (18 pt used)");
  }
  return g_small_font ? g_small_font : table_font(g_date_font);
}

void* make_label(void* screen, int x, int y, int w, int h, void* font, int color_i, int justify) {
  int rect[4] = {x, y, w, h};
  void* l = g_label(0x41, rect, "", font, game_color(color_i), -1);
  if (!l) return nullptr;
  reinterpret_cast<IntArgFn>(vfn(l, 0xec))(l, nullptr, justify);
  reinterpret_cast<ChildFn>(vfn(screen, 0xd0))(screen, nullptr, l);
  return l;
}

void make_labels(void* screen) {
  for (void*& d : g_date) d = nullptr;
  g_new_label = nullptr;
  g_new_shown = false;
  if (!g_labels_ok) return;
  for (int row = 0; row < sl::kRows; ++row)
    g_date[row] = make_label(screen, kRowX, kRowY + kRowStep * row, kRowW + 2, kRowH - 4, date_font(), g_date_color,
                             4 | 0x20);  // right, bottom
  g_new_label = make_label(screen, kRowX + 4, kRowY + kRowStep * sl::kFixed, kRowW - 8, kRowH, table_font(g_new_font),
                           g_new_color, 1 | 0x10);  // left, middle
  if (g_new_label) {
    label_text(g_new_label, "New save");
    label_shown(g_new_label, false);
  }
}

// The new-save label: shown in save mode while row 2 shows the new-save entry and is not selected (typing there).
void update_new_label(void* screen) {
  if (!g_new_label) return;
  const bool save_mode = field<char>(screen, kModeOff) != 0;
  const bool show = save_mode && sl::new_save_row(g_layout, g_offset) == sl::kFixed &&
                    field<int>(screen, kSelOff) != sl::kFixed;
  if (show != g_new_shown) {
    label_shown(g_new_label, show);
    g_new_shown = show;
  }
}

// Rows from g_layout at g_offset: text, name buffer, enabled state (load mode; save mode keeps the stock rule:
// rows 0-1 disabled, 2-9 enabled, whatever they show).
void apply_rows(void* screen) {
  const bool save_mode = field<char>(screen, kModeOff) != 0;
  char** names = field_ptr<char*>(screen, kNamesOff);
  for (int row = 0; row < sl::kRows; ++row) {
    const int e = sl::row_entry(g_layout, g_offset, row);
    g_row_save[row] = e >= 0 ? e : -1;
    const char* text = e >= 0 ? g_saves[static_cast<size_t>(e)].name.c_str() : "";
    if (e >= 0) {
      if (!names[row]) names[row] = static_cast<char*>(g_alloc(kNameCap, "mm9revival save_list", __LINE__));
      // The stock keeps the file name with its extension here (FindFirstFile cFileName): the save check 0x10039fc0
      // opens savegames\<it> to ask before an overwrite, and 0x10039de0 cuts it at the '.' to delete .HDR/.MM9.
      if (names[row]) std::snprintf(names[row], kNameCap, "%s.hdr", text);
    } else if (names[row]) {
      g_free(names[row]);
      names[row] = nullptr;
    }
    if (g_date[row]) label_text(g_date[row], e >= 0 ? date_text(g_saves[static_cast<size_t>(e)].time).c_str() : "");
    void* c = row_control(screen, row);
    if (!c) continue;
    reinterpret_cast<SetTextFn>(vfn(c, 0xd4))(c, nullptr, text, 0);
    if (!save_mode) reinterpret_cast<VoidThisFn>(vfn(c, e >= 0 ? 0x48 : 0x4c))(c, nullptr);
  }
}

void log_list(const char* why) {
  if (!g_meter) return;
  CORE_LOG("save_list: %s: %u saves, %s mode, scroll %d of %d, offset %d", why, static_cast<unsigned>(g_saves.size()),
           g_screen && field<char>(g_screen, kModeOff) ? "save" : "load", static_cast<int>(g_layout.scroll.size()),
           sl::max_offset(g_layout), g_offset);
  for (int row = 0; row < sl::kRows; ++row) {
    const int e = g_row_save[row];
    if (e >= 0)
      CORE_LOG("save_list:   row %d \"%s\" slot %d", row, g_saves[static_cast<size_t>(e)].name.c_str(),
               g_saves[static_cast<size_t>(e)].slot);
    else
      CORE_LOG("save_list:   row %d %s", row,
               sl::row_entry(g_layout, g_offset, row) == sl::kNewSave ? "(new save)" : "(empty)");
  }
}

void refill(void* screen, bool keep_offset) {
  g_screen = screen;
  g_saves = scan();
  g_layout = sl::layout(g_saves, field<char>(screen, kModeOff) != 0);
  g_offset = keep_offset ? sl::clamp_offset(g_layout, g_offset) : 0;
  g_pending = 0;
  apply_rows(screen);
}

// Clears the selection as the stock delete does (focus none, row -1, thumbnail and date cleared).
void deselect(void* screen) {
  reinterpret_cast<FocusFn>(vfn(screen, 0xf8))(screen, nullptr, nullptr);
  *field_ptr<int>(screen, kSelOff) = -1;
  g_thumb(screen, nullptr);
}

void log_colors() {
  static bool done = false;
  if (!g_meter || done) return;
  done = true;
  char line[kColors * 10 + 1] = {};
  int n = 0;
  for (int i = 0; i < kColors; ++i) n += std::snprintf(line + n, sizeof line - n, " %08x", game_color(i));
  CORE_LOG("save_list: game colors (table +0x324, index 0..%d):%s", kColors - 1, line);
}

void __fastcall fill_detour(void* self, void*) {
  log_colors();
  make_labels(self);
  refill(self, false);
  *field_ptr<int>(self, kSelOff) = -1;  // as the stock fill ends
  update_new_label(self);
  log_list("fill");
}

void __fastcall delete_detour(void* self, void*) {
  g_delete_orig(self, nullptr);
  if (self != g_screen) return;
  refill(self, true);
  deselect(self);
  log_list("after delete");
}

bool screen_current() {
  if (!g_screen || !g_base) return false;
  void* mgr = *reinterpret_cast<void**>(g_base + kScreenMgrRva);
  if (!mgr || field<void*>(mgr, 4) != g_screen) return false;
  const uintptr_t vt = *reinterpret_cast<uintptr_t*>(g_screen);
  return vt == g_base + kLoadVtRva || vt == g_base + kSaveVtRva;
}

void apply_scroll() {
  const int d = g_pending.exchange(0);
  if (!screen_current()) {
    if (d) g_screen = nullptr;  // that screen is gone (or another one is on top)
    return;
  }
  const int sel = field<int>(g_screen, kSelOff);
  if (g_meter && sel != g_logged_sel) {
    CORE_LOG("save_list: selected row %d", sel);
    g_logged_sel = sel;
  }
  update_new_label(g_screen);
  if (!d) return;
  const int off = sl::clamp_offset(g_layout, g_offset + d);
  if (off == g_offset) return;
  g_offset = off;
  deselect(g_screen);
  apply_rows(g_screen);
  update_new_label(g_screen);
  ++g_scrolls;
  if (g_meter && g_scrolls <= 200) {
    const int top = g_row_save[sl::kFixed];
    CORE_LOG("save_list: scroll %+d -> offset %d of %d; row 2 \"%s\"", d, g_offset, sl::max_offset(g_layout),
             top >= 0 ? g_saves[static_cast<size_t>(top)].name.c_str() : "(new save)");
  }
}

void on_message(UINT m, WPARAM wp, LPARAM) {
  if (!g_screen) return;
  int d = 0;
  if (m == WM_MOUSEWHEEL) d = -GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
  else if (wp == VK_UP) d = -1;
  else if (wp == VK_DOWN) d = 1;
  else if (wp == VK_PRIOR) d = -sl::kScrollRows;
  else if (wp == VK_NEXT) d = sl::kScrollRows;
  if (d) g_pending += d;
}

// Save from the save screen: a slot of its own (D413). Others = the saves on disk now (the overwritten one is
// already deleted by 0x10039de0) except one with the typed name (that file is about to be replaced).
char __cdecl save_detour(const char* name, char slot) {
  const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
  char use = slot;
  if (g_ret_save_ok && ret == g_base + kRetSave && name) {
    const int row = static_cast<unsigned char>(slot);
    const int e = row < sl::kRows ? g_row_save[row] : -1;
    const int old_slot = e >= 0 ? g_saves[static_cast<size_t>(e)].slot : -1;
    std::vector<sl::Save> others;
    for (const sl::Save& s : scan())
      if (!sl::same_name(s.name, name)) others.push_back(s);
    const int pick = sl::pick_slot(others, old_slot);
    if (pick >= 0) use = static_cast<char>(pick);
    if (g_meter)
      CORE_LOG("save_list: save \"%s\" row %d (was \"%s\" slot %d) -> slot %d%s", name, row,
               e >= 0 ? g_saves[static_cast<size_t>(e)].name.c_str() : "", old_slot, static_cast<int>(use),
               pick < 0 ? " (no free slot: row kept)" : "");
  }
  const char r = save_meter::wrap_save(g_save_orig, name, use);
  if (r) map_fog::saved(name);
  return r;
}

char __cdecl running_detour(const char* name, char slot) {
  const char use = screen_load_slot(name, slot, _ReturnAddress());
  map_fog::load_begin();
  const char r = g_running_orig(name, use);
  map_fog::load_end(name, r != 0);
  return r;
}

void try_hook() {
  HMODULE m = GetModuleHandleW(L"cshell.dll");
  if (!m) return;
  g_hooked = true;
  const uintptr_t b = reinterpret_cast<uintptr_t>(m);
  const bool fill = head_ok(b + kFillRva, kFillHead, sizeof kFillHead);
  const bool del = head_ok(b + kDeleteRva, kDeleteHead, sizeof kDeleteHead);
  const bool thumb = head_ok(b + kThumbRva, kThumbHead, sizeof kThumbHead);
  const bool save = head_ok(b + kSaveGameRva, kSaveGameHead, sizeof kSaveGameHead);
  const bool run = head_ok(b + kLoadRunningRva, kLoadRunningHead, sizeof kLoadRunningHead);
  const bool mem = head_ok(b + kAllocRva + 5, kAllocAt5, sizeof kAllocAt5) &&
                   head_ok(b + kFreeRva + 5, kFreeAt5, sizeof kFreeAt5);
  g_ret_save_ok = head_ok(b + kRetSave, kRetSaveBytes, sizeof kRetSaveBytes);
  CORE_LOG("save_list: cshell at %08x checks: fill %s, delete %s, show %s, SaveGame %s, load running %s, heap %s, "
           "save call %s",
           static_cast<unsigned>(b), fill ? "ok" : "differs", del ? "ok" : "differs", thumb ? "ok" : "differs",
           save ? "ok" : "differs", run ? "ok" : "differs", mem ? "ok" : "differs", g_ret_save_ok ? "ok" : "differs");
  g_alloc = reinterpret_cast<AllocFn>(b + kAllocRva);
  g_free = reinterpret_cast<FreeFn>(b + kFreeRva);
  g_thumb = reinterpret_cast<VoidThisFn>(b + kThumbRva);
  // The list and the slots go together: all or none (a list by file with stock row slots would mix minisaves).
  if (!(fill && del && thumb && save && run && mem && g_ret_save_ok)) {
    CORE_LOG("save_list: off (cshell differs)");
    return;
  }
  g_base = b;
  g_label = reinterpret_cast<LabelFn>(b + kLabelRva);
  g_font = reinterpret_cast<FontFn>(b + kFontRva);
  g_labels_ok = head_ok(b + kLabelRva, kLabelHead, sizeof kLabelHead) && head_ok(b + kFontRva, kFontHead, sizeof kFontHead);
  if (head_ok(b + kFontLoadRva, kFontLoadHead, sizeof kFontLoadHead)) g_font_load = reinterpret_cast<FontLoadFn>(b + kFontLoadRva);
  CORE_LOG("save_list: labels %s (date font 0x%x color %d, new save font 0x%x color %d)",
           g_labels_ok ? "ok" : "off (cshell differs)", g_date_font, g_date_color, g_new_font, g_new_color);
  core::hook::install(b + kSaveGameRva, kSaveGameHead, reinterpret_cast<void*>(&save_detour),
                      reinterpret_cast<void**>(&g_save_orig), "cshell SaveGame (save_list)");
  core::hook::install(b + kLoadRunningRva, kLoadRunningHead, reinterpret_cast<void*>(&running_detour),
                      reinterpret_cast<void**>(&g_running_orig), "cshell LoadGameRunning (save_list)");
  core::hook::install(b + kDeleteRva, kDeleteHead, reinterpret_cast<void*>(&delete_detour),
                      reinterpret_cast<void**>(&g_delete_orig), "cshell SaveLoadScreen::Delete (save_list)");
  core::hook::install(b + kFillRva, kFillHead, reinterpret_cast<void*>(&fill_detour),
                      reinterpret_cast<void**>(&g_fill_orig), "cshell SaveLoadScreen::FillList (save_list)");
  window_map::watch_messages(&on_message);
}

bool g_bar_logged = false, g_logged_popup = false;

void before_swap() {
  if (GetCurrentThreadId() != render_attach::render_thread() || !screen_current()) return;
  const bool popup = field<void*>(g_screen, kPopupOff) != nullptr;
  if (g_meter && popup != g_logged_popup) {
    CORE_LOG("save_list: popup %s", popup ? "up" : "gone");
    g_logged_popup = popup;
  }
  const sl::Thumb t = sl::thumb(g_layout, g_offset, kBarBottom - kBarTop, kThumbMin);
  if (popup || t.len <= 0) return;
  const bool ok = render_attach::fill_screen(kBarX, kBarTop, kBarX + kBarW, kBarBottom, game_color(g_track_color)) &&
                  render_attach::fill_screen(kBarX, kBarTop + t.top, kBarX + kBarW, kBarTop + t.top + t.len,
                                             game_color(g_thumb_color));
  if (g_meter && !g_bar_logged) {
    CORE_LOG("save_list: bar %s x %d..%d y %d..%d, thumb %d+%d, colors %08x/%08x", ok ? "drawn" : "off", kBarX,
             kBarX + kBarW, kBarTop, kBarBottom, t.top, t.len, game_color(g_track_color), game_color(g_thumb_color));
    g_bar_logged = true;
  }
}

void after_swap() {
  if (GetCurrentThreadId() != render_attach::render_thread()) return;
  if (!g_hooked) try_hook();
  apply_scroll();
}

}  // namespace

char screen_load_slot(const char* name, char slot, void* ret) {
  if (!g_base || !name) return slot;
  const uintptr_t r = reinterpret_cast<uintptr_t>(ret);
  if (r != g_base + kRetLoadGame && r != g_base + kRetLoadRunning && r != g_base + kRetLoadSaved) return slot;
  const int s = read_hdr_slot(save_dir() + name + ".hdr");
  if (g_meter) CORE_LOG("save_list: load \"%s\" row %d -> slot %d", name, static_cast<int>(slot), s);
  return s >= 0 ? static_cast<char>(s) : slot;
}

void install(bool meter) {
  if (!core::ini::get_bool("Debug", "SaveList", true)) {  // the stock ten rows, for the site's original picture
    CORE_LOG("save_list: off ([Debug] SaveList=0)");
    return;
  }
  g_meter = meter;
  render_attach::on_swap(&before_swap, &after_swap);
  render_attach::install();
}

}  // namespace mm9r::save_list
