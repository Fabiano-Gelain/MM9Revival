#include "game/loot_identify.h"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/ini.h"
#include "core/item_rule.h"
#include "core/log.h"
#include "game/item_meter.h"
#include "game/render_backend.h"

namespace mm9r::loot_identify {
namespace {

namespace ir = core::item_rule;

// cshell.dll loot screen (vtable 0x100c13a0): fills the chest list from the container at +0xb0 (once, when the
// screen is built); right button down (base handler 0x10033220, then the description of the row under the mouse).
constexpr uintptr_t kFillChestRva = 0x2da00, kRightDownRva = 0x2e190, kBaseRightRva = 0x33220;
constexpr uintptr_t kDescriptionRva = 0x2eb80;
constexpr uint8_t kFillChestHead[10] = {0x83, 0xec, 0x28, 0x53, 0x8b, 0xd9, 0x89, 0x5c, 0x24, 0x08};
constexpr uint8_t kRightDownHead[9] = {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x0c, 0x8b, 0xf1, 0x57};
// Item description popup (thiscall loot screen; item).
constexpr uint8_t kDescriptionHead[10] = {0x81, 0xec, 0x30, 0x08, 0x00, 0x00, 0x53, 0x55, 0x8b, 0xac};
// The inventory's own pieces (docs/research/items.md): right click dispatch (thiscall inventory screen; item),
// row refresh (cdecl row, item), shown name (cdecl item), font by id (thiscall font table; id), the inventory
// screen object, the font table.
constexpr uintptr_t kDispatchRva = 0x11900, kRowRefreshRva = 0x13f30, kShownNameRva = 0x13e90, kFontRva = 0xa2050;
constexpr uintptr_t kInvScreenRva = 0xd9e28, kFontTableRva = 0xdf8a8, kFontGetRva = 0xa1a90, kColorRva = 0xa1a70;
constexpr uint8_t kFontGetHead[8] = {0x56, 0x57, 0x8b, 0x7c, 0x24, 0x0c, 0x8b, 0xf1};
constexpr uint8_t kColorHead[8] = {0x8b, 0x44, 0x24, 0x04, 0x83, 0xf8, 0x1a, 0x7c};
constexpr uint8_t kDispatchHead[9] = {0x56, 0x57, 0x8b, 0xf9, 0xe8, 0xc7, 0x1f, 0x00, 0x00};
constexpr uint8_t kRowRefreshHead[10] = {0x8b, 0x4c, 0x24, 0x04, 0x53, 0x85, 0xc9, 0x56, 0x74, 0x5e};
constexpr uint8_t kShownNameHead[10] = {0x56, 0x8b, 0x74, 0x24, 0x08, 0x8b, 0xce, 0x8a, 0x46, 0x08};
constexpr uint8_t kFontHead[10] = {0x51, 0x56, 0x57, 0x8b, 0x7c, 0x24, 0x10, 0x8b, 0xf1, 0x57};
// 0x10033220 starts with mov eax,[abs] (relocated); the bytes after it.
constexpr uint8_t kBaseRightTail[4] = {0x85, 0xc0, 0x75, 0x05};
// Loot screen: the character's list +0x98, the chest's +0xa0, the container +0xb0. List control: Contains +0x10,
// selected row +0x118, row by index +0x120; a row's item +0x1c, its text child = row vcall +0xc (1); text control:
// set text +0xd4 (text, 0), set font +0x100 (font).
constexpr size_t kBookList = 0x98, kChestList = 0xa0, kContainer = 0xb0, kRowItem = 0x1c;

using FillFn = uint32_t(__fastcall*)(void*, void*);
using RightDownFn = uint32_t(__fastcall*)(void*, void*, void*);
FillFn g_fill = nullptr;
RightDownFn g_right = nullptr;
uintptr_t g_cshell = 0;
bool g_on = false;     // LootIdentify
bool g_calls = false;  // the game functions we call matched their bytes

template <class T>
T rd(const void* base, size_t off) {
  T v{};
  std::memcpy(&v, static_cast<const uint8_t*>(base) + off, sizeof v);
  return v;
}

template <class R, class... A>
R vcall(void* obj, size_t slot, A... a) {
  void** vt = *static_cast<void***>(obj);
  return reinterpret_cast<R(__fastcall*)(void*, void*, A...)>(vt[slot / 4])(obj, nullptr, a...);
}

bool same(uintptr_t addr, const uint8_t* bytes, size_t n) {
  return std::memcmp(reinterpret_cast<const void*>(addr), bytes, n) == 0;
}

struct Hit {
  void* row = nullptr;
  uint8_t* item = nullptr;
  bool chest = false;
};

// The row the stock handler takes: the character's list first, then the chest's, its selected row.
Hit hit(void* screen, void* point) {
  Hit h;
  for (size_t off : {kBookList, kChestList}) {
    void* list = rd<void*>(screen, off);
    if (!list || !(vcall<uint32_t>(list, 0x10, point) & 0xff)) continue;
    const int row = vcall<int>(list, 0x118);
    if (row == -1) return h;
    h.row = vcall<void*>(list, 0x120, row);
    h.item = h.row ? rd<uint8_t*>(h.row, kRowItem) : nullptr;
    h.chest = off == kChestList;
    return h;
  }
  return h;
}

void* fonts() { return reinterpret_cast<void*>(g_cshell + kFontTableRva); }

// Font object by id: 0x100a2050 loads it if needed, 0x100a1a90 returns it.
void* font(int id) {
  reinterpret_cast<void*(__fastcall*)(void*, void*, int)>(g_cshell + kFontRva)(fonts(), nullptr, id);
  return reinterpret_cast<void*(__fastcall*)(void*, void*, int)>(g_cshell + kFontGetRva)(fonts(), nullptr, id);
}

// Text color by index (0x100a1a70): the chest list uses 0 with the tan font, the character's list 1 with the green,
// normal and red fonts (0x1002da00, 0x1002dcf0).
uint32_t color(int index) {
  return reinterpret_cast<uint32_t(__fastcall*)(void*, void*, int)>(g_cshell + kColorRva)(fonts(), nullptr, index);
}

// A chest row as the game makes the character's rows: the text control set up again (+0xd0: its rect +0x38..+0x44,
// font, color, no second color) with the chest font and its color, then the shown name (D463).
void chest_row(void* row, const uint8_t* item) {
  void* text = vcall<void*>(row, 0xc, 1);
  if (!text) return;
  const bool id = item[ir::kItemIdentified] != 0;
  const int font_id = ir::chest_font(id);
  void* f = font(font_id);
  const uint32_t c = color(font_id == ir::kFontTan ? 0 : 1);
  const uint8_t* t = static_cast<const uint8_t*>(text);
  static int logged = 0;
  if (logged++ < 8)
    CORE_LOG("loot_identify: chest row font 0x%x %p color %08x (was id 0x%x font %p color %08x)", font_id, f, c,
             rd<int>(t, 0x70), rd<void*>(t, 0x48), rd<uint32_t>(t, 0x54));
  if (!f) return;
  // The id the control was made with (0x10030b50 -> +0x70), as the character's rows have their own font's.
  *reinterpret_cast<int*>(static_cast<uint8_t*>(text) + 0x70) = font_id;
  vcall<void>(text, 0xd0, rd<int>(t, 0x38), rd<int>(t, 0x3c), rd<int>(t, 0x40), rd<int>(t, 0x44), f, c, -1, 0);
  const char* name = reinterpret_cast<const char*(__cdecl*)(const uint8_t*)>(g_cshell + kShownNameRva)(item);
  vcall<void>(text, 0xd4, name, 0);
}

uint32_t __fastcall fill_detour(void* screen, void* edx) {
  const uint32_t r = g_fill(screen, edx);
  int green = -1;
  if (g_on && g_calls) {
    green = 0;
    const uint8_t* inv = rd<const uint8_t*>(screen, kContainer);
    void* list = rd<void*>(screen, kChestList);
    // Rows were added in the container walk order, one per item still there; each is checked by its item pointer.
    if (inv && list) {
      const int n = rd<int>(inv, ir::kInvCount);
      for (int i = 0, row = 0; i < n && i < ir::kInvMax; ++i) {
        if (inv[ir::kInvRemoved + i]) continue;
        const uint8_t* it = rd<const uint8_t*>(inv, size_t(i) * 4);
        void* rw = vcall<void*>(list, 0x120, row++);
        if (!rw || rd<const uint8_t*>(rw, kRowItem) != it) {
          CORE_LOG("loot_identify: chest row %d does not hold item %d, rows left as they are", row - 1, i);
          break;
        }
        if (!it[ir::kItemIdentified]) chest_row(rw, it), ++green;
      }
    }
  }
  item_meter::loot_opened(screen, green);
  return r;
}

// The stock handler's order (0x1002e190): the base handler first (it selects the row under the mouse), then the
// row, then the description. Ours puts the inventory's dispatch before the description.
uint32_t __fastcall right_down_detour(void* screen, void* edx, void* point) {
  void* inv_screen = g_cshell ? *reinterpret_cast<void**>(g_cshell + kInvScreenRva) : nullptr;
  if (!g_on || !g_calls || !inv_screen) {
    const uint32_t r = g_right(screen, edx, point);
    const Hit h = hit(screen, point);
    if (h.item) item_meter::right_click(h.chest, h.item, g_on ? "description (stock)" : "description (stock, off)");
    return r;
  }
  reinterpret_cast<int(__fastcall*)(void*, void*, void*)>(g_cshell + kBaseRightRva)(screen, nullptr, point);
  const Hit h = hit(screen, point);
  if (!h.item) return 1;
  const bool was_id = h.item[ir::kItemIdentified] != 0, was_broken = h.item[ir::kItemBroken] != 0;
  const bool handled = reinterpret_cast<uint32_t(__fastcall*)(void*, void*, void*)>(g_cshell + kDispatchRva)(
                           inv_screen, nullptr, h.item) & 0xff;
  const char* what = !handled && !was_id ? "character cannot act, description"
                     : !was_id ? (h.item[ir::kItemIdentified] ? "identify: identified" : "identify: not skilled")
                     : was_broken ? (h.item[ir::kItemBroken] ? "repair: not skilled, description" : "repair: repaired")
                                  : "description";
  if (!handled) {
    // As the inventory: the description after an unhandled click.
    reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(g_cshell + kDescriptionRva)(screen, nullptr, h.item);
  } else if (h.chest) {
    chest_row(h.row, h.item);
  } else {
    reinterpret_cast<void(__cdecl*)(void*, void*)>(g_cshell + kRowRefreshRva)(h.row, h.item);
  }
  item_meter::right_click(h.chest, h.item, what);
  return 1;
}

void on_module(HMODULE m, const char* name) {
  const size_t n = std::strlen(name);
  if (n < 10 || _stricmp(name + n - 10, "cshell.dll") != 0) return;
  const uintptr_t base = reinterpret_cast<uintptr_t>(m);
  if (base == g_cshell) return;
  g_cshell = base;
  item_meter::set_cshell(base);
  g_calls = same(base + kDispatchRva, kDispatchHead, sizeof kDispatchHead) &&
            same(base + kRowRefreshRva, kRowRefreshHead, sizeof kRowRefreshHead) &&
            same(base + kShownNameRva, kShownNameHead, sizeof kShownNameHead) &&
            same(base + kFontRva, kFontHead, sizeof kFontHead) &&
            same(base + kFontGetRva, kFontGetHead, sizeof kFontGetHead) &&
            same(base + kColorRva, kColorHead, sizeof kColorHead) &&
            same(base + kDescriptionRva, kDescriptionHead, sizeof kDescriptionHead) &&
            *reinterpret_cast<const uint8_t*>(base + kBaseRightRva) == 0xa1 &&
            same(base + kBaseRightRva + 5, kBaseRightTail, sizeof kBaseRightTail);
  CORE_LOG("loot_identify: %s, game functions %s", g_on ? "on" : "off (LootIdentify=0)",
           g_calls ? "matched" : "differ: stock loot screen");
  core::hook::install(base + kFillChestRva, kFillChestHead, reinterpret_cast<void*>(&fill_detour),
                      reinterpret_cast<void**>(&g_fill), "cshell loot list fill (loot_identify)");
  core::hook::install(base + kRightDownRva, kRightDownHead, reinterpret_cast<void*>(&right_down_detour),
                      reinterpret_cast<void**>(&g_right), "cshell loot right click (loot_identify)");
}

}  // namespace

void install() {
  g_on = core::ini::get_bool("Game", "LootIdentify", true);
  if (g_on || item_meter::on()) render_backend::on_module_loaded(&on_module);
}

}  // namespace mm9r::loot_identify
