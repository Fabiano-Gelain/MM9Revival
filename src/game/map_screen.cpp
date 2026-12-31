#include "game/map_screen.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <string>
#include <vector>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/map_flags.h"
#include "core/map_view.h"
#include "core/rez.h"
#include "ddraw11/ddraw11.h"
#include "game/map_fog.h"
#include "game/render_attach.h"
#include "game/window_map.h"

namespace mm9r::map_screen {
namespace {

namespace mv = core::map_view;
namespace fl = core::map_flags;

// cshell.dll RVAs (preferred base 0x10000000); docs/research/map_screen.md.
constexpr uintptr_t kVtRva = 0xc03b4;
constexpr uintptr_t kBaseDrawRva = 0x333f0;  // thiscall: the screen's background and child controls
constexpr uint8_t kBaseDrawHead[] = {0x56, 0x8b, 0xf1, 0x8b, 0x06, 0xff, 0x90, 0x5c, 0x01, 0x00, 0x00, 0x8b, 0xce};
constexpr uintptr_t kLoadArtRva = 0xa3f00;   // cdecl load(path under art\, char, color, float) -> surface
constexpr uintptr_t kPosRva = 0x9ab10;       // thiscall(player, float pos[3])
constexpr uintptr_t kPlayerRva = 0xe02e8;    // -> +0x84 player
constexpr uintptr_t kHeadingRva = 0xd9f70;   // -> +0xdc8 compass heading, degrees clockwise from north
constexpr uintptr_t kWorldRva = 0x173620;    // "worlds\<name>"
// The game loads the map image with this call; its return address tells it from other loads.
constexpr uintptr_t kRetMapLoad = 0x20684;

struct Slot {
  int off;
  uintptr_t rva;
};
constexpr Slot kDraw{0x08, 0x20aa0}, kDown{0x20, 0x331c0}, kUp{0x24, 0x331e0}, kMove{0x30, 0x33190},
    kWheel{0x34, 0x84800}, kRight{0x28, 0x33220}, kAction{0x128, 0x20b80}, kMessage{0x134, 0x20540};

// Screen fields.
constexpr uintptr_t kPartyX = 0xa0, kPartyY = 0xa4, kImage = 0xa8;

// 800x600 layout (G2a mockup, D430).
constexpr int kViewX = 69, kViewY = 159, kViewW = 545, kViewH = 380;
constexpr int kBarX0 = 476, kBarX1 = 592, kBarY = 578;
constexpr int kMinusX = kBarX0 - 24, kPlusX = kBarX1 + 7, kButtonY = kBarY - 9, kButton = 18;
constexpr int kHandleW = 9, kHandleH = 20;
constexpr int kArrow = 17;
// Row of flags to pick from (D428, D434): flag c at (kRowX + c * kRowStep, kRowY), its frame 2 px left and 3 px up.
constexpr int kRowX = 56, kRowY = 568, kRowStep = 26, kFrameW = 24, kFrameH = 27;
// Sheet of the flags: 24x26 cells (2 px of air, for the filter), the frame, a solid dark cell (the caret).
constexpr int kCellW = fl::kW + 4, kCellH = fl::kH + 4, kFrameAt = fl::kColors * kCellW + 2, kSolidAt = kFrameAt + kFrameW + 4;
constexpr int kFlagSheetW = kSolidAt + 6, kFlagSheetH = 30;
constexpr int kNotePad = 6, kNoteMaxW = 520;  // text margin; widest note paper
constexpr int kClickSlop = 3;                 // a press that moves no more than this is a click, not a drag

enum Art { kArtMap, kArtSky, kArtOverlay, kArtHandle, kArtArrow, kArtFlags, kArtNote };

using ThisFn = uint32_t(__fastcall*)(void* self, void* edx);
using PointFn = uint32_t(__fastcall*)(void* self, void* edx, const int* pt);
using WheelFn = uint32_t(__fastcall*)(void* self, void* edx, const int* pt, uint32_t delta);
using MessageFn = uint32_t(__fastcall*)(void* self, void* edx, uint32_t id, void* msg);
using PosFn = void(__fastcall*)(void* player, void* edx, float* pos);
using ReadFn = void(__fastcall*)(void* msg, void* edx, void* out, int size);
using ActionFn = void(__fastcall*)(void* self, void* edx, int action);
using LoadArtFn = int(__cdecl*)(const char* path, char flag, uint32_t color, uint32_t scale);

bool g_meter = false, g_flag_meter = false, g_hooked = false, g_art_ok = false;
uintptr_t g_base = 0;
ThisFn g_draw = nullptr, g_base_draw = nullptr;
PointFn g_down = nullptr, g_up = nullptr, g_move = nullptr, g_right = nullptr;
WheelFn g_wheel = nullptr;
MessageFn g_message = nullptr;
LoadArtFn g_load = nullptr;
ActionFn g_action = nullptr;

// One opening of the screen (game thread).
void* g_screen = nullptr;  // the screen whose map we hold; null = the stock draw
mv::View g_view;
bool g_fog = false;  // the map image has transparent (unexplored) parts
float g_party_x = 0, g_party_y = 0;
float g_last_zoom = 1;  // kept between openings while the game runs
std::string g_image;    // path of the last map image the game loaded
enum class Hold { none, map, bar } g_hold = Hold::none;
int g_mx = 0, g_my = 0;
LARGE_INTEGER g_last_frame = {};
uint32_t g_frames = 0, g_fallbacks = 0;
float g_logged_zoom = 0;

// Flags (G2b3). g_press = where the left button went down on the map; a click when it never left the slop.
bool g_flags_on = false;       // this map shows flags (art read, record on, keys can be held back)
int32_t g_box[4] = {};         // world limits of the open map
bool g_flip = false;
core::map_fog::Key g_key;      // the open map and floor
int g_tool = -1;               // color picked from the row; -1 = none (D438)
int g_press_x = 0, g_press_y = 0;
bool g_dragged = false, g_may_place = false;
struct Typing {
  bool on = false;
  size_t flag = 0;  // index in map_fog::flags()
  fl::Edit edit;
} g_typing;
DWORD g_draw_tick = 0;
std::string g_note_text;  // what kArtNote holds
int g_note_w = 0, g_note_h = 0;

template <class T>
T& field(void* obj, uintptr_t off) {
  return *reinterpret_cast<T*>(static_cast<char*>(obj) + off);
}
void* vfn(void* obj, int off) { return (*reinterpret_cast<void***>(obj))[off / 4]; }

std::wstring data_dir() {
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring d = exe;
  const size_t s = d.find_last_of(L"\\/");
  d.resize(s == std::wstring::npos ? 0 : s);
  return d + L"\\data\\";
}

struct Image {
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  uint32_t at(int x, int y) const { return px[static_cast<size_t>(y) * w + x]; }
};

// Same search as the game's loader (0x100a3f00): art\, then localart\.
bool read_image(const std::string& path, Image* out) {
  const wchar_t* const archives[] = {L"ART.REZ", L"LOCALART.REZ"};
  const char* const roots[] = {"ART\\", "LOCALART\\"};
  std::vector<uint8_t> data;
  for (int i = 0; i < 2; ++i)
    if (core::rez::read((data_dir() + archives[i]).c_str(), (roots[i] + path).c_str(), &data) &&
        core::rez::decode_pcx(data.data(), data.size(), &out->px, &out->w, &out->h))
      return true;
  CORE_LOG("map: %s not found or not a PCX we read", path.c_str());
  return false;
}

// Color key of the game's art: cyan.
void key_out(Image* im) {
  for (uint32_t& c : im->px)
    if (((c >> 16) & 255) < 40 && ((c >> 8) & 255) > 215 && (c & 255) > 215) c = 0;
}

// The static pieces on a transparent 800x600 sheet, in two strips: background patches over the painted arrows, and
// the zoom bar's line and buttons.
constexpr int kSheetW = 800, kTopY = 26, kTopH = 62, kLowY = 566, kLowH = 30;

bool build_art() {
  static bool tried = false;
  if (tried) return g_art_ok;
  tried = true;
  Image bg, minus, plus, handle;
  if (!read_image("interfacescreens\\mapscreens\\MapBG.pcx", &bg) ||
      !read_image("interfacescreens\\charactercreation\\CreateMinus-normal.pcx", &minus) ||
      !read_image("interfacescreens\\charactercreation\\CreatePlus-normal.pcx", &plus) ||
      !read_image("interfacescreens\\optionsscreen\\OptionsSliderHandle.pcx", &handle))
    return false;
  if (bg.w < 800 || bg.h < 600 || minus.w != kButton || minus.h != kButton || plus.w != kButton ||
      plus.h != kButton || handle.w != kHandleW || handle.h != 30) {
    CORE_LOG("map: off: art sizes differ (background %dx%d, buttons %dx%d %dx%d, handle %dx%d)", bg.w, bg.h, minus.w,
             minus.h, plus.w, plus.h, handle.w, handle.h);
    return false;
  }
  key_out(&minus), key_out(&plus), key_out(&handle);
  std::vector<uint32_t> sheet(static_cast<size_t>(kSheetW) * (kTopH + kLowH), 0);
  // Plain parchment from beside each arrow, faded over 6 pixels at its border.
  const int patch[2][2] = {{40, 100}, {592, 470}};  // x, source x
  constexpr int kPatchW = 54, kFade = 6;
  for (const auto& p : patch)
    for (int y = 0; y < kTopH; ++y)
      for (int x = 0; x < kPatchW; ++x) {
        const int e = std::min(std::min(x, kPatchW - 1 - x), std::min(y, kTopH - 1 - y));
        const uint32_t a = static_cast<uint32_t>(std::min(255, 255 * (e + 1) / (kFade + 1)));
        sheet[static_cast<size_t>(y) * kSheetW + p[0] + x] = (bg.at(p[1] + x, kTopY + y) & 0xffffff) | a << 24;
      }
  auto put = [&sheet](int x, int y, uint32_t c) {
    if (c >> 24) sheet[static_cast<size_t>(y - kLowY + kTopH) * kSheetW + x] = c;
  };
  for (int y = 0; y < kButton; ++y)
    for (int x = 0; x < kButton; ++x) {
      put(kMinusX + x, kButtonY + y, minus.at(x, y));
      put(kPlusX + x, kButtonY + y, plus.at(x, y));
    }
  for (int x = kBarX0; x <= kBarX1; ++x) {
    put(x, kBarY - 1, 0xff341806);
    put(x, kBarY, 0xff78542c);
    put(x, kBarY + 1, 0xfff4e2b4);
  }
  ddraw11::set_art(kArtOverlay, sheet.data(), kSheetW, kTopH + kLowH);
  // The options handle shortened to 20 rows: its two ends and middle.
  std::vector<uint32_t> hd;
  const int part[3][2] = {{0, 6}, {11, 19}, {24, 30}};
  for (const auto& r : part)
    for (int y = r[0]; y < r[1]; ++y)
      for (int x = 0; x < kHandleW; ++x) hd.push_back(handle.at(x, y));
  ddraw11::set_art(kArtHandle, hd.data(), kHandleW, kHandleH);
  // The game's own night stars (D458).
  std::vector<uint8_t> dtx;
  Image star;
  const bool own = core::rez::read((data_dir() + L"TEXTURES.REZ").c_str(), "TEXTURES\\SKYBOX\\STARFIELD.DTX", &dtx) &&
                   core::rez::decode_dtx(dtx.data(), dtx.size(), &star.px, &star.w, &star.h) && star.w == star.h;
  CORE_LOG("map: sky: %s", own ? "game's star texture" : "star texture not read, drawn by us");
  const std::vector<uint32_t> sky =
      own ? mv::tile_sky(star.px, star.w, kViewW, kViewH) : mv::night_sky(kViewW, kViewH);
  ddraw11::set_art(kArtSky, sky.data(), kViewW, kViewH);
  g_art_ok = true;
  return true;
}

// ---- Flags and notes ----

bool inside(const int* p, int x, int y, int w, int h) { return p[0] >= x && p[0] < x + w && p[1] >= y && p[1] < y + h; }

struct Font {
  Image low, high;  // characters 33-127 and 128-255
  std::vector<fl::Glyph> low_g, high_g;
  int space = 0;
  // Null when the letter has no picture.
  const fl::Glyph* glyph(uint8_t c, const Image** im) const {
    if (c >= 33 && c < 127) return *im = &low, &low_g[c - 33u];
    if (c >= 161) return *im = &high, &high_g[c - 128u];
    return nullptr;
  }
  int advance(uint8_t c) const {
    const Image* im;
    const fl::Glyph* g = glyph(c, &im);
    return g ? g->w + 1 : space;
  }
  int width(const std::string& s) const {
    int w = 0;
    for (char c : s) w += advance(static_cast<uint8_t>(c));
    return w;
  }
};
Font g_font;
Image g_paper;

bool build_flag_art() {
  static bool tried = false, ok = false;
  if (tried) return ok;
  tried = true;
  if (!read_image("fonts\\SmallFont128.pcx", &g_font.low) || !read_image("fonts\\SmallFont256.pcx", &g_font.high) ||
      !read_image("interfacescreens\\popup\\PopUp300x100.pcx", &g_paper))
    return false;
  key_out(&g_font.low), key_out(&g_font.high);
  g_font.low_g = fl::runs(g_font.low.px.data(), g_font.low.w, g_font.low.h);
  g_font.high_g = fl::runs(g_font.high.px.data(), g_font.high.w, g_font.high.h);
  if (g_font.low_g.size() != 95 || g_font.high_g.size() != 128 || g_font.low.h != g_font.high.h || g_paper.w != 300 ||
      g_paper.h != 100) {
    CORE_LOG("map_flags: off: font or paper differ (%zu + %zu letters, heights %d %d, paper %dx%d)",
             g_font.low_g.size(), g_font.high_g.size(), g_font.low.h, g_font.high.h, g_paper.w, g_paper.h);
    return false;
  }
  g_font.space = std::max(4, g_font.low_g['n' - 33].w * 2 / 3);
  std::vector<uint32_t> s(static_cast<size_t>(kFlagSheetW) * kFlagSheetH, 0);
  for (int c = 0; c < fl::kColors; ++c)
    for (int y = 0; y < fl::kH; ++y)
      for (int x = 0; x < fl::kW; ++x) s[static_cast<size_t>(y + 2) * kFlagSheetW + c * kCellW + 2 + x] = fl::pixel(c, x, y);
  for (int y = 0; y < kFrameH; ++y)
    for (int x = 0; x < kFrameW; ++x)
      s[static_cast<size_t>(y) * kFlagSheetW + kFrameAt + x] =
          x == 0 || y == 0 || x == kFrameW - 1 || y == kFrameH - 1 ? fl::kOutline : 0x6e966c3a;
  for (int y = 0; y < kFlagSheetH; ++y)
    for (int x = kSolidAt; x < kFlagSheetW; ++x) s[static_cast<size_t>(y) * kFlagSheetW + x] = fl::kOutline;
  ddraw11::set_art(kArtFlags, s.data(), kFlagSheetW, kFlagSheetH);
  return ok = true;
}

// The note on its paper: the popup's middle (mirrored where the note is longer), a dark and a red line around it.
void build_note(const std::string& text, int min_w) {
  g_note_w = std::max(min_w, g_font.width(text) + 2 * kNotePad);
  g_note_h = g_font.low.h + 6;
  std::vector<uint32_t> px(static_cast<size_t>(g_note_w) * g_note_h);
  for (int y = 0; y < g_note_h; ++y)
    for (int x = 0; x < g_note_w; ++x) {
      const int e = std::min(std::min(x, g_note_w - 1 - x), std::min(y, g_note_h - 1 - y));
      const int u = x % 520;
      px[static_cast<size_t>(y) * g_note_w + x] =
          e == 0 ? fl::kOutline : e == 1 ? 0xffb25c32 : g_paper.at(20 + (u < 260 ? u : 519 - u), 20 + y) | 0xff000000u;
    }
  int at = kNotePad;
  for (char ch : text) {
    const Image* im = nullptr;
    const fl::Glyph* g = g_font.glyph(static_cast<uint8_t>(ch), &im);
    for (int y = 0; g && y < im->h; ++y)
      for (int x = 0; x < g->w && at + x < g_note_w; ++x)
        if (const uint32_t c = im->at(g->x + x, y); c >> 24) px[static_cast<size_t>(y + 3) * g_note_w + at + x] = c;
    at += g_font.advance(static_cast<uint8_t>(ch));
  }
  ddraw11::set_art(kArtNote, px.data(), g_note_w, g_note_h);
}

// Flags of the open map: index in the record and where their foot is in the view.
struct Shown {
  std::vector<size_t> index;
  std::vector<fl::Point> feet;
};
Shown shown_flags() {
  Shown s;
  const fl::Flags* all = g_flags_on ? map_fog::flags() : nullptr;
  for (size_t i = 0; all && i < all->size(); ++i) {
    const fl::Flag& f = (*all)[i];
    if (!(f.key == g_key)) continue;
    float x = 0, y = 0;
    fl::to_image(g_box, static_cast<int>(g_view.img_w), static_cast<int>(g_view.img_h), g_flip, f.x, f.z, &x, &y);
    s.index.push_back(i);
    s.feet.push_back({mv::to_view_x(g_view, x), mv::to_view_y(g_view, y)});
  }
  return s;
}

void end_typing(bool keep, const char* why) {
  if (!g_typing.on) return;
  g_typing.on = false;
  fl::Flags* all = map_fog::flags();
  if (!all || g_typing.flag >= all->size()) return;
  fl::Flag& f = (*all)[g_typing.flag];
  if (keep) f.note = fl::trim(g_typing.edit.text);
  if (g_flag_meter) CORE_LOG("map_flags: note of flag %zu %s (%s): \"%s\"", g_typing.flag, keep ? "kept" : "unchanged", why, f.note.c_str());
}

// Typing ends by itself when the screen is no longer drawn, so the keys always come back to the game.
bool typing() {
  if (g_typing.on && GetTickCount() - g_draw_tick > 1000) end_typing(true, "screen gone");
  return g_typing.on;
}

void start_typing(size_t flag) {
  g_typing.on = true;
  g_typing.flag = flag;
  g_typing.edit.text = (*map_fog::flags())[flag].note;
  g_typing.edit.at = g_typing.edit.text.size();
}

// A still click on the map at canvas p: a flag there opens its note; else the picked color is placed (D438, D439).
void click_map(const int* p) {
  fl::Flags* all = map_fog::flags();
  if (!g_flags_on || !all) return;
  const float vx = static_cast<float>(p[0] - kViewX), vy = static_cast<float>(p[1] - kViewY);
  const Shown s = shown_flags();
  const int h = fl::hit(s.feet, vx, vy);
  if (h >= 0) {
    start_typing(s.index[static_cast<size_t>(h)]);
    if (g_flag_meter) CORE_LOG("map_flags: flag %zu clicked: note \"%s\"", g_typing.flag, g_typing.edit.text.c_str());
    return;
  }
  const float ix = mv::to_image_x(g_view, vx + 0.5f), iy = mv::to_image_y(g_view, vy + 0.5f);
  if (g_tool < 0 || ix < 0 || iy < 0 || ix >= g_view.img_w || iy >= g_view.img_h || all->size() >= fl::kMaxFlags) return;
  fl::Flag f;
  f.key = g_key;
  f.color = g_tool;
  fl::to_world(g_box, static_cast<int>(g_view.img_w), static_cast<int>(g_view.img_h), g_flip, ix, iy, &f.x, &f.z);
  all->push_back(f);
  start_typing(all->size() - 1);
  if (g_flag_meter)
    CORE_LOG("map_flags: flag %zu placed: %s floor %c color %d at (%d,%d), image %.1f %.1f, world %.1f %.1f",
             all->size() - 1, f.key.map.c_str(), f.key.floor ? f.key.floor : '-', f.color, p[0], p[1], ix, iy, f.x, f.z);
}

// Keyboard messages while a note is typed: none reaches the game.
bool key_filter(UINT m, WPARAM wp) {
  if (!typing()) return false;
  if (m == WM_KEYDOWN) {
    switch (wp) {
      case VK_LEFT: fl::edit(g_typing.edit, fl::Move::left); break;
      case VK_RIGHT: fl::edit(g_typing.edit, fl::Move::right); break;
      case VK_HOME: fl::edit(g_typing.edit, fl::Move::home); break;
      case VK_END: fl::edit(g_typing.edit, fl::Move::end); break;
      case VK_DELETE: fl::edit(g_typing.edit, fl::Move::del); break;
    }
  } else if (m == WM_CHAR) {
    if (wp == '\r') end_typing(true, "Enter");
    else if (wp == 27) end_typing(false, "Esc");
    else if (wp == '\b') fl::edit(g_typing.edit, fl::Move::back);
    else if (wp >= 32 && wp <= 255) {
      // The font's order is Windows-1252, the message's the system's own code page.
      const char in = static_cast<char>(wp);
      wchar_t w = 0;
      char c = 0;
      const Image* im;
      if (MultiByteToWideChar(CP_ACP, 0, &in, 1, &w, 1) == 1 &&
          WideCharToMultiByte(1252, 0, &w, 1, &c, 1, nullptr, nullptr) == 1 &&
          (c == ' ' || g_font.glyph(static_cast<uint8_t>(c), &im)) &&
          g_font.width(g_typing.edit.text) + g_font.advance(static_cast<uint8_t>(c)) + 2 * kNotePad <= kNoteMaxW)
        fl::insert(g_typing.edit, c);
    }
  }
  return true;
}

// Key actions (M, I, ...) reach the current screen here from DirectInput, apart from the messages: held back too.
void __fastcall action_detour(void* self, void*, int action) {
  if (typing()) {
    if (g_flag_meter) CORE_LOG("map_flags: key action %d held back while typing", action);
    return;
  }
  g_action(self, nullptr, action);
}

std::string world_name() {
  const char* s = reinterpret_cast<const char*>(g_base + kWorldRva);
  const char* b = std::strchr(s, '\\');
  return b ? b + 1 : s;
}

// Worlds whose image is turned half a turn (cshell 0x10020210).
bool flipped_world(const std::string& w) {
  static const char* const names[] = {"Sturmford",     "Drangheim",    "Guberland",     "IsleOfAshes", "Thjorgard",
                                      "Frosgard",      "Thronheim",    "Lindisfarne",   "Yorwick",     "DrangheimCity",
                                      "FrosgardCity",  "SturmfordCity", "ThronheimCity"};
  for (const char* n : names)
    if (_stricmp(n, w.c_str()) == 0) return true;
  return false;
}

int __cdecl load_detour(const char* path, char flag, uint32_t color, uint32_t scale) {
  if (path && reinterpret_cast<uintptr_t>(_ReturnAddress()) == g_base + kRetMapLoad) g_image = path;
  return g_load(path, flag, color, scale);
}

// The server's answer to the opening: the stock handler loads the image and places the party; then ours takes over.
uint32_t __fastcall message_detour(void* self, void*, uint32_t id, void* msg) {
  if ((id & 0xff) == 0x86) g_image.clear();
  const uint32_t r = g_message(self, nullptr, id, msg);
  if ((id & 0xff) != 0x86 || g_image.empty()) return r;
  g_screen = nullptr;
  g_hold = Hold::none;
  Image im;
  if (!build_art() || !read_image(g_image, &im)) return r;
  const std::string world = world_name();
  const bool flip = flipped_world(world);
  int32_t box[4] = {};
  reinterpret_cast<ThisFn>(vfn(msg, 0x84))(msg, nullptr);  // read position back to the start, as the handler does
  reinterpret_cast<ReadFn>(vfn(msg, 0x20))(msg, nullptr, box, sizeof box);
  // Unexplored parts are transparent: the sky drawn under the map shows there (G2b2).
  const std::vector<uint8_t> fog = map_fog::alpha(world, g_image, box, im.w, im.h, flip);
  g_fog = !fog.empty();
  for (size_t i = 0; i < im.px.size(); ++i)
    im.px[i] = (im.px[i] & 0xffffffu) | static_cast<uint32_t>(g_fog ? fog[i] : 255) << 24;
  ddraw11::set_art(kArtMap, im.px.data(), im.w, im.h);
  std::memcpy(g_box, box, sizeof g_box);
  g_flip = flip;
  g_key = map_fog::here(world);
  g_tool = -1;
  g_typing.on = false;
  g_note_text.clear();
  g_note_w = 0;
  g_flags_on = map_fog::flags() && build_flag_art();

  float heading = static_cast<float>(*reinterpret_cast<int*>(*reinterpret_cast<uintptr_t*>(g_base + kHeadingRva) + 0xdc8));
  if (_stricmp(world.c_str(), "ThjorgardCity") == 0) heading += 90;  // as the stock picks its picture (0x1001ff20)
  // The two blues of the stock 6x6 arrow.
  const std::vector<uint32_t> a = mv::arrow(kArrow, -heading, 0x16d4ff, 0x00b2e9, 0x341806);
  ddraw11::set_art(kArtArrow, a.data(), kArrow, kArrow);

  g_party_x = static_cast<float>(field<int>(self, kPartyX));
  g_party_y = static_cast<float>(field<int>(self, kPartyY));
  g_view = mv::open(static_cast<float>(kViewW), static_cast<float>(kViewH), static_cast<float>(im.w),
                    static_cast<float>(im.h), g_party_x, g_party_y, g_last_zoom);
  g_screen = self;
  g_last_frame.QuadPart = 0;
  CORE_LOG("map: opened %s %dx%d, zoom %.2f (%.2f..%.2f)", g_image.c_str(), im.w, im.h, g_view.zoom,
           mv::min_zoom(g_view), mv::kMaxZoom);
  if (g_flag_meter) {
    const Shown s = shown_flags();
    CORE_LOG("map_flags: %s floor %c: %zu flags here, %zu in all%s", g_key.map.c_str(), g_key.floor ? g_key.floor : '-',
             s.index.size(), map_fog::flags() ? map_fog::flags()->size() : 0, g_flags_on ? "" : " (off)");
    for (size_t i : s.index) {
      const fl::Flag& f = (*map_fog::flags())[i];
      CORE_LOG("map_flags:   flag %zu color %d world %.1f %.1f \"%s\"", i, f.color, f.x, f.z, f.note.c_str());
    }
  }
  if (!g_meter) return r;

  void* player = field<void*>(*reinterpret_cast<void**>(g_base + kPlayerRva), 0x84);
  float pos[3] = {};
  if (player) reinterpret_cast<PosFn>(g_base + kPosRva)(player, nullptr, pos);
  int px = 0, py = 0;
  mv::world_to_image(box, im.w, im.h, flip, pos[0], pos[2], &px, &py);
  // Where the camera looks on the image, as a compass heading, against the one the arrow shows.
  const render_attach::Camera c = render_attach::last_camera();
  const float fx = 2 * (c.rot[0] * c.rot[2] + c.rot[3] * c.rot[1]);
  const float fz = 1 - 2 * (c.rot[0] * c.rot[0] + c.rot[1] * c.rot[1]);
  const float look = std::atan2(flip ? -fx : fx, flip ? -fz : fz) * 57.29578f;
  const int sx = field<int>(self, kPartyX), sy = field<int>(self, kPartyY);
  CORE_LOG("map_pos: %s world %s box %d %d %d %d%s pos %.1f %.1f %.1f: ours (%d,%d) screen (%d,%d); arrow %.0f, camera "
           "on the image %.0f",
           std::abs(px - sx) <= 1 && std::abs(py - sy) <= 1 ? "ok" : "DIFFERS", world.c_str(), box[0], box[1], box[2],
           box[3], flip ? " flipped" : "", pos[0], pos[1], pos[2], px, py, sx, sy, heading,
           look < 0 ? look + 360 : look);
  return r;
}

bool draw_map() {
  const float dx = static_cast<float>(render_attach::blit_offset());
  auto put = [dx](int art, mv::Rect s, float x, float y, float w, float h) {
    return ddraw11::draw_art(art, {s.x, s.y, s.w, s.h}, {x + dx, y, w, h});
  };
  LARGE_INTEGER now, f;
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&f);
  if (g_last_frame.QuadPart)
    mv::step(g_view, static_cast<float>(now.QuadPart - g_last_frame.QuadPart) / static_cast<float>(f.QuadPart));
  g_last_frame = now;
  g_last_zoom = g_view.target;

  mv::Rect src, dst;
  mv::visible(g_view, &src, &dst);
  if (g_fog || dst.w < kViewW - 0.01f || dst.h < kViewH - 0.01f)
    if (!put(kArtSky, {0, 0, kViewW, kViewH}, kViewX, kViewY, kViewW, kViewH)) return false;
  if (!put(kArtMap, src, kViewX + dst.x, kViewY + dst.y, dst.w, dst.h)) return false;
  const Shown flags = shown_flags();
  for (size_t i = 0; i < flags.feet.size(); ++i) {
    // The cell cut at the frame's edges.
    const float l = flags.feet[i].x - fl::kFootX - 2, t = flags.feet[i].y - fl::kFootY - 2;
    const float x0 = std::max(l, 0.0f), y0 = std::max(t, 0.0f);
    const float x1 = std::min(l + kCellW, static_cast<float>(kViewW)), y1 = std::min(t + kCellH, static_cast<float>(kViewH));
    if (x1 <= x0 || y1 <= y0) continue;
    const float cell = static_cast<float>((*map_fog::flags())[flags.index[i]].color * kCellW);
    put(kArtFlags, {cell + x0 - l, y0 - t, x1 - x0, y1 - y0}, kViewX + x0, kViewY + y0, x1 - x0, y1 - y0);
  }
  put(kArtOverlay, {0, 0, kSheetW, kTopH}, 0, kTopY, kSheetW, kTopH);
  put(kArtOverlay, {0, kTopH, kSheetW, kLowH}, 0, kLowY, kSheetW, kLowH);
  const float s = mv::slider_of(g_view, g_view.zoom);
  put(kArtHandle, {0, 0, kHandleW, kHandleH}, kBarX0 + (kBarX1 - kBarX0) * s - kHandleW / 2, kBarY - kHandleH / 2,
      kHandleW, kHandleH);
  // Center of the party's pixel; gone once it leaves the frame.
  const float ax = mv::to_view_x(g_view, g_party_x + 0.5f), ay = mv::to_view_y(g_view, g_party_y + 0.5f);
  constexpr float kHalf = kArrow / 2.0f;
  if (ax >= kHalf && ay >= kHalf && ax <= kViewW - kHalf && ay <= kViewH - kHalf)
    put(kArtArrow, {0, 0, kArrow, kArrow}, kViewX + ax - kHalf, kViewY + ay - kHalf, kArrow, kArrow);
  if (!g_flags_on) return true;

  for (int c = 0; c < fl::kColors; ++c) {
    const float x = static_cast<float>(kRowX + c * kRowStep);
    if (c == g_tool) put(kArtFlags, {kFrameAt, 0, kFrameW, kFrameH}, x - 2, kRowY - 3, kFrameW, kFrameH);
    put(kArtFlags, {static_cast<float>(c * kCellW), 0, kCellW, kCellH}, x - 2, kRowY - 2, kCellW, kCellH);
  }
  // The note being typed, else the one under the mouse.
  const bool edit = typing();
  int h = -1;
  if (edit) {
    for (size_t i = 0; i < flags.index.size(); ++i)
      if (flags.index[i] == g_typing.flag) h = static_cast<int>(i);
  } else if (const int at[2] = {g_mx, g_my}; inside(at, kViewX, kViewY, kViewW, kViewH)) {
    h = fl::hit(flags.feet, static_cast<float>(g_mx - kViewX), static_cast<float>(g_my - kViewY));
  }
  if (h < 0) return true;
  const std::string& note = edit ? g_typing.edit.text : (*map_fog::flags())[flags.index[static_cast<size_t>(h)]].note;
  if (!edit && note.empty()) return true;
  const std::string id = (edit ? "e" : "n") + note;
  if (id != g_note_text || !g_note_w) {
    build_note(note, edit ? 120 : 0);
    g_note_text = id;
  }
  const fl::Point n = fl::note_at(flags.feet[static_cast<size_t>(h)], static_cast<float>(g_note_w),
                                  static_cast<float>(g_note_h), kViewW, kViewH);
  put(kArtNote, {0, 0, static_cast<float>(g_note_w), static_cast<float>(g_note_h)}, kViewX + n.x, kViewY + n.y,
      static_cast<float>(g_note_w), static_cast<float>(g_note_h));
  if (edit && GetTickCount() / 500 % 2 == 0)
    put(kArtFlags, {kSolidAt + 2, 4, 1, 1},
        kViewX + n.x + kNotePad - 1 + static_cast<float>(g_font.width(note.substr(0, g_typing.edit.at))),
        kViewY + n.y + 4, 1, static_cast<float>(g_note_h - 8));
  return true;
}

uint32_t __fastcall draw_detour(void* self, void*) {
  if (self != g_screen || !field<void*>(self, kImage)) return g_draw(self, nullptr);
  g_base_draw(self, nullptr);
  g_draw_tick = GetTickCount();
  if (!draw_map()) {
    // No target of ours this frame: the stock map (its view never moves).
    if (++g_fallbacks == 1) CORE_LOG("map: not drawn by us: stock draw");
    return g_draw(self, nullptr);
  }
  ++g_frames;
  if (g_meter && g_view.zoom == g_view.target && g_view.zoom != g_logged_zoom) {
    g_logged_zoom = g_view.zoom;
    CORE_LOG("map: zoom %.3f center (%.1f,%.1f), frame %u", g_view.zoom, g_view.cx, g_view.cy, g_frames);
  }
  return 1;
}

void bar_to(int x) {
  const float s = static_cast<float>(x - kBarX0) / (kBarX1 - kBarX0);
  mv::zoom_to(g_view, mv::zoom_of(g_view, s), kViewW / 2.0f, kViewH / 2.0f);
}

uint32_t __fastcall down_detour(void* self, void*, const int* p) {
  if (self != g_screen) return g_down(self, nullptr, p);
  g_mx = p[0], g_my = p[1];
  const bool typed = typing();
  end_typing(true, "click");  // a click elsewhere keeps the note and does only that on the map
  if (inside(p, kViewX, kViewY, kViewW, kViewH)) {
    g_hold = Hold::map;
    g_press_x = p[0], g_press_y = p[1];
    g_dragged = false;
    g_may_place = !typed;
  } else if (g_flags_on && inside(p, kRowX - 3, kRowY - 3, fl::kColors * kRowStep, kFrameH)) {
    const int c = (p[0] - kRowX + 3) / kRowStep;
    g_tool = c == g_tool ? -1 : c;
    if (g_flag_meter) CORE_LOG("map_flags: color %d %s", c, g_tool < 0 ? "put away" : "picked");
  } else if (inside(p, kMinusX, kButtonY, kButton, kButton))
    mv::zoom_to(g_view, g_view.target / mv::kWheelStep, kViewW / 2.0f, kViewH / 2.0f);
  else if (inside(p, kPlusX, kButtonY, kButton, kButton))
    mv::zoom_to(g_view, g_view.target * mv::kWheelStep, kViewW / 2.0f, kViewH / 2.0f);
  else if (inside(p, kBarX0 - 4, kBarY - 10, kBarX1 - kBarX0 + 9, 20)) {
    g_hold = Hold::bar;
    bar_to(p[0]);
  } else return g_down(self, nullptr, p);
  return 1;
}

uint32_t __fastcall up_detour(void* self, void*, const int* p) {
  if (self == g_screen && g_hold != Hold::none) {
    if (g_meter)
      CORE_LOG("map: %s released at (%d,%d): zoom %.3f center (%.1f,%.1f)", g_hold == Hold::map ? "map" : "bar", p[0],
               p[1], g_view.target, g_view.cx, g_view.cy);
    const bool click = g_hold == Hold::map && !g_dragged && g_may_place;
    g_hold = Hold::none;
    if (click) click_map(p);
    return 1;
  }
  return g_up(self, nullptr, p);
}

uint32_t __fastcall move_detour(void* self, void*, const int* p) {
  if (self == g_screen) {
    if (g_hold == Hold::map && !g_dragged &&
        std::max(std::abs(p[0] - g_press_x), std::abs(p[1] - g_press_y)) <= kClickSlop) {
      return g_move(self, nullptr, p);  // still a click: the map waits, then catches up
    }
    if (g_hold == Hold::map) {
      g_dragged = true;
      g_view.target = g_view.zoom;  // a zoom still easing would pull the map from under the hand
      mv::drag(g_view, static_cast<float>(p[0] - g_mx), static_cast<float>(p[1] - g_my));
    } else if (g_hold == Hold::bar) {
      bar_to(p[0]);
    }
    g_mx = p[0], g_my = p[1];
  }
  return g_move(self, nullptr, p);  // also moves the cursor
}

// Right click on a flag deletes it, at once (D442).
uint32_t __fastcall right_detour(void* self, void*, const int* p) {
  if (self != g_screen || !g_flags_on || !inside(p, kViewX, kViewY, kViewW, kViewH)) return g_right(self, nullptr, p);
  if (g_hold != Hold::none) return 1;
  end_typing(true, "right click");
  const Shown s = shown_flags();
  const int h = fl::hit(s.feet, static_cast<float>(p[0] - kViewX), static_cast<float>(p[1] - kViewY));
  if (h < 0) return g_right(self, nullptr, p);
  fl::Flags& all = *map_fog::flags();
  const size_t i = s.index[static_cast<size_t>(h)];
  if (g_flag_meter) CORE_LOG("map_flags: flag %zu deleted, %zu left", i, all.size() - 1);
  all.erase(all.begin() + static_cast<ptrdiff_t>(i));
  return 1;
}

// The wheel's own point is in screen coordinates: the last move's is used.
uint32_t __fastcall wheel_detour(void* self, void*, const int* p, uint32_t delta) {
  if (self != g_screen) return g_wheel(self, nullptr, p, delta);
  const int at[2] = {g_mx, g_my};
  const bool over = inside(at, kViewX, kViewY, kViewW, kViewH);
  const float n = static_cast<float>(static_cast<int16_t>(delta & 0xffff)) / WHEEL_DELTA;
  mv::zoom_to(g_view, g_view.target * std::pow(mv::kWheelStep, n),
              over ? static_cast<float>(g_mx - kViewX) : kViewW / 2.0f,
              over ? static_cast<float>(g_my - kViewY) : kViewH / 2.0f);
  return 1;
}

void try_hook() {
  HMODULE m = GetModuleHandleW(L"cshell.dll");
  if (!m) return;
  g_hooked = true;
  const uintptr_t b = reinterpret_cast<uintptr_t>(m);
  void** vt = reinterpret_cast<void**>(b + kVtRva);
  for (const Slot& s : {kDraw, kDown, kUp, kMove, kWheel, kRight, kAction, kMessage})
    if (reinterpret_cast<uintptr_t>(vt[s.off / 4]) != b + s.rva) {
      CORE_LOG("map: off: cshell differs (slot +%x is %p)", s.off, vt[s.off / 4]);
      return;
    }
  if (std::memcmp(reinterpret_cast<void*>(b + kBaseDrawRva), kBaseDrawHead, sizeof kBaseDrawHead) != 0) {
    CORE_LOG("map: off: cshell differs (base draw)");
    return;
  }
  g_base = b;
  g_base_draw = reinterpret_cast<ThisFn>(b + kBaseDrawRva);
  static constexpr uint8_t kLoadHead[] = {0x81, 0xec, 0x04, 0x01, 0x00, 0x00, 0x53, 0x55, 0x8b, 0xac};
  if (!core::hook::install(b + kLoadArtRva, kLoadHead, reinterpret_cast<void*>(&load_detour),
                           reinterpret_cast<void**>(&g_load), "cshell art loader (map image name)"))
    return;
  auto swap = [vt](const Slot& s, void* fn, void** orig, const char* name) {
    core::hook::swap_table(vt + s.off / 4, 1, &fn, orig, "cshell.dll", name);  // unprotects the read-only vtable
  };
  swap(kDown, reinterpret_cast<void*>(&down_detour), reinterpret_cast<void**>(&g_down), "MapScreen left down");
  swap(kUp, reinterpret_cast<void*>(&up_detour), reinterpret_cast<void**>(&g_up), "MapScreen left up");
  swap(kMove, reinterpret_cast<void*>(&move_detour), reinterpret_cast<void**>(&g_move), "MapScreen move");
  swap(kWheel, reinterpret_cast<void*>(&wheel_detour), reinterpret_cast<void**>(&g_wheel), "MapScreen wheel");
  swap(kRight, reinterpret_cast<void*>(&right_detour), reinterpret_cast<void**>(&g_right), "MapScreen right down");
  swap(kAction, reinterpret_cast<void*>(&action_detour), reinterpret_cast<void**>(&g_action), "MapScreen key action");
  window_map::filter_keys(&key_filter);
  swap(kDraw, reinterpret_cast<void*>(&draw_detour), reinterpret_cast<void**>(&g_draw), "MapScreen draw");
  swap(kMessage, reinterpret_cast<void*>(&message_detour), reinterpret_cast<void**>(&g_message), "MapScreen message");
}

void after_swap() {
  if (!g_hooked && GetCurrentThreadId() == render_attach::render_thread()) try_hook();
}

}  // namespace

void install(bool meter, bool flag_meter) {
  g_meter = meter;
  g_flag_meter = flag_meter;
  if (!core::ini::get_bool("Game", "MapZoom", true)) {
    CORE_LOG("map: off ([Game] MapZoom=0): the stock map screen");
    return;
  }
  render_attach::on_swap(nullptr, &after_swap);
  render_attach::install();
}

}  // namespace mm9r::map_screen
