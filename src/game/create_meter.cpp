#include "game/create_meter.h"

#include <windows.h>

#include <cstring>

#include "core/hook.h"
#include "core/log.h"
#include "core/pe.h"
#include "game/frame_cap.h"

namespace mm9r::create_meter {
namespace {

// cshell.dll RVAs (image base 0x10000000; disassembly F4.3b, docs/research/hud_ui.md).
constexpr uintptr_t kScreenVtRva = 0xbe9bc;     // character creation screen vtable
constexpr uintptr_t kScreenVtRefRva = 0x1424a;  // ctor 0x10014240: mov dword [esi], vtable (c7 06 imm32)
constexpr uintptr_t kCommandRva = 0x15ec0;      // screen command handler (vtable +0x5c), thiscall(control)
constexpr uint8_t kCommandHead[] = {0x83, 0xec, 0x30, 0x56, 0x57, 0x8b, 0x7c, 0x24, 0x3c, 0x8b, 0xf1};
constexpr uintptr_t kHotspotVtRva = 0xbeb24;    // click hotspot class (the faces; keys 1-4 are class 0xbce74)
constexpr uintptr_t kCurCharRva = 0xe0358;      // selected character index (int)
constexpr uintptr_t kCurCharRefRva = 0x16034;   // mov eax, [cur char] (a1 imm32) in the select command
constexpr uintptr_t kDownRva = 0x83c90;         // control base left down, thiscall(int* point) -> bool
constexpr uint8_t kDownHead[] = {0x56, 0x8b, 0xf1, 0x8b, 0x06, 0xff, 0x90, 0xac, 0x00, 0x00, 0x00};
constexpr uintptr_t kUpRva = 0x83cd0;           // control base left up, thiscall(int* point) -> bool
constexpr uint8_t kUpHead[] = {0x56, 0x8b, 0xf1, 0x8a, 0x46, 0x11, 0x84, 0xc0};
constexpr uintptr_t kScreenMgrRva = 0x173608;   // screen manager; +4 = current screen (checked by auto_load)
constexpr int kLinesMax = 400;

using CommandFn = uint32_t(__thiscall*)(void*, void*);
using MouseFn = uint32_t(__thiscall*)(void*, int*);
using IdFn = int(__thiscall*)(void*);
using RectFn = int*(__thiscall*)(void*, int*);

uintptr_t g_base = 0;
bool g_tried = false;
CommandFn g_cmd_orig = nullptr;
MouseFn g_down_orig = nullptr, g_up_orig = nullptr;
int g_lines = 0;
uint32_t g_cmds = 0, g_downs = 0, g_ups = 0, g_frame = 0;
uint32_t g_selects[4] = {};  // character i selected by command 0x3fd + i
uint32_t g_face_clicks = 0;  // of those, from a face hotspot (not keys 1-4)

bool read(uintptr_t addr, void* out, size_t n) {
  __try {
    std::memcpy(out, reinterpret_cast<const void*>(addr), n);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

uint32_t u32(uintptr_t addr) {
  uint32_t v = 0;
  read(addr, &v, 4);
  return v;
}

uintptr_t creation_screen() {
  const uint32_t mgr = u32(g_base + kScreenMgrRva);
  if (!mgr) return 0;
  const uint32_t cur = u32(mgr + 4);
  return cur && u32(cur) == g_base + kScreenVtRva ? cur : 0;
}

int cur_char() { return static_cast<int>(u32(g_base + kCurCharRva)); }

// The control's id (vtable +0x3c) and rect (vtable +0x04, {x, y, w, h}) through its own methods, under SEH.
bool control_info(void* c, int* id, int* r) {
  __try {
    void** vt = *static_cast<void***>(c);
    *id = reinterpret_cast<IdFn>(vt[0x3c / 4])(c);
    int tmp[4] = {};
    const int* p = reinterpret_cast<RectFn>(vt[1])(c, tmp);
    std::memcpy(r, p, 16);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

uint32_t __fastcall command_detour(void* self, void*, void* control) {
  const int before = cur_char();
  int id = -1, r[4] = {};
  const bool ok = control && control_info(control, &id, r);
  const uint32_t res = g_cmd_orig(self, control);
  ++g_cmds;
  // Face selects (0x3fd-0x400, clicks and keys 1-4) are counted for the totals even when the line budget is spent.
  if (id >= 0x3fd && id <= 0x400 && (res & 0xff) && cur_char() == id - 0x3fd) {
    ++g_selects[id - 0x3fd];
    if (u32(reinterpret_cast<uintptr_t>(control)) == g_base + kHotspotVtRva) ++g_face_clicks;
  }
  if (g_lines < kLinesMax) {
    ++g_lines;
    CORE_LOG("create: cmd frame %u id 0x%x (control vt rva %05x rect %d,%d %dx%d%s) char %d -> %d, result %u",
             g_frame, id, ok ? static_cast<unsigned>(u32(reinterpret_cast<uintptr_t>(control)) - g_base) : 0u, r[0],
             r[1], r[2], r[3], ok ? "" : ", unreadable", before, cur_char(), res & 0xff);
  }
  return res;
}

// The screen's children as its mouse dispatch (container 0x100844e0) sees them: the focus child +0x68 first,
// then the list +0x38 (circular; node +0x08 = next, node +0x00 = child), skipping a child whose byte +4 is set.
void dump_children(uintptr_t scr, const char* why) {
  const uint32_t focus = u32(scr + 0x68);
  const uint32_t list = u32(scr + 0x38);
  uint32_t node = list ? u32(list + 8) : 0;
  const uint32_t first = node ? u32(node) : 0;
  CORE_LOG("create: children (%s) focus %08x first %08x", why, focus, first);
  for (int n = 0; node && n < 64 && g_lines < kLinesMax; ++n) {
    const uint32_t c = u32(node);
    if (!c) break;
    int id = -1, r[4] = {};
    control_info(reinterpret_cast<void*>(c), &id, r);
    uint8_t skip = 0, fl[2] = {};
    read(c + 4, &skip, 1);
    read(c + 0x10, fl, 2);
    ++g_lines;
    CORE_LOG("create: child %d %08x vt rva %05x id 0x%x rect %d,%d %dx%d skip %u active %u", n, c,
             static_cast<unsigned>(u32(c) - g_base), id, r[0], r[1], r[2], r[3], skip, fl[0]);
    node = u32(node + 8);
    if (!node || u32(node) == first) break;
  }
}

void log_mouse(const char* what, void* self, int* pt, uint32_t res) {
  // While the creation screen is current, only the controls that matter: one took the event, or the point lies
  // in its rect (parent +0x08 logged; "screen" = a direct child).
  const uintptr_t scr = creation_screen();
  if (!scr || g_lines >= kLinesMax) return;
  int id = -1, r[4] = {}, p[2] = {};
  read(reinterpret_cast<uintptr_t>(pt), p, 8);
  const bool ok = control_info(self, &id, r);
  const bool inside = ok && p[0] >= r[0] && p[0] < r[0] + r[2] && p[1] >= r[1] && p[1] < r[1] + r[3];
  if (!(res & 0xff) && !inside) return;
  ++g_lines;
  uint8_t flags[2] = {};
  read(reinterpret_cast<uintptr_t>(self) + 0x10, flags, 2);
  const uint32_t parent = u32(reinterpret_cast<uintptr_t>(self) + 8);
  CORE_LOG("create: mouse %s frame %u at (%d,%d) control %08x vt rva %05x id 0x%x rect %d,%d %dx%d active %u pressed "
           "%u parent %s%08x -> %s",
           what, g_frame, p[0], p[1], static_cast<unsigned>(reinterpret_cast<uintptr_t>(self)),
           static_cast<unsigned>(u32(reinterpret_cast<uintptr_t>(self)) - g_base), id, r[0], r[1], r[2], r[3],
           flags[0], flags[1], parent == scr ? "screen " : "", parent, (res & 0xff) ? "taken" : "refused");
}

uint32_t __fastcall down_detour(void* self, void*, int* pt) {
  const uint32_t res = g_down_orig(self, pt);
  if (g_base) {
    ++g_downs;
    log_mouse("down", self, pt, res);
  }
  return res;
}

uint32_t __fastcall up_detour(void* self, void*, int* pt) {
  const uint32_t res = g_up_orig(self, pt);
  if (g_base) {
    ++g_ups;
    log_mouse("up", self, pt, res);
  }
  return res;
}

// Name edit state (screen +0xa0): logged when it changes.
struct NameState {
  int align = -1, caret = -1, text_x = 0, caret_x = 0, caret_y = 0, rect[4] = {};
  char text[24] = {};
  bool operator==(const NameState& o) const { return std::memcmp(this, &o, sizeof o) == 0; }
};
NameState g_last;
bool g_seen = false;

void watch_name() {
  const uintptr_t scr = creation_screen();
  if (!scr) {
    if (g_seen) CORE_LOG("create: screen left at frame %u", g_frame);
    g_seen = false;
    return;
  }
  if (!g_seen) {
    CORE_LOG("create: screen %08x current at frame %u, char %d", static_cast<unsigned>(scr), g_frame, cur_char());
    dump_children(scr, "screen shown");
    const uint32_t ed = u32(scr + 0xa0), font = ed ? u32(ed + 0x48) : 0, fvt = font ? u32(font) : 0;
    // The text draw 0x10087430: align +0x64 == 2 -> font +0x28(+0x60, text, len, rect, &text x at +0xa4), else
    // font +0x24(+0x60, text, len, rect); the caret 0x10087000 centers only for align 2.
    CORE_LOG("create: name edit %08x vt rva %05x +0x60 %u font %08x vt %08x (+0x08 %08x +0x24 %08x +0x28 %08x)", ed,
             ed ? static_cast<unsigned>(u32(ed) - g_base) : 0u, ed ? u32(ed + 0x60) : 0u, font, fvt,
             fvt ? u32(fvt + 8) : 0u, fvt ? u32(fvt + 0x24) : 0u, fvt ? u32(fvt + 0x28) : 0u);
    // The caret (edit +0x94, class 0x100c82c4) draws through 0x10086300: obj = caret +0x04;
    // obj->vtable[+0x58](color +0x30, &rect +0x10, 0) then obj->vtable[+0x14](result).
    const uint32_t car = ed ? u32(ed + 0x94) : 0, obj = car ? u32(car + 4) : 0, ovt = obj ? u32(obj) : 0;
    char w58[96] = "-", w14[96] = "-";
    if (ovt) {
      core::pe::where(u32(ovt + 0x58), w58, sizeof w58);
      core::pe::where(u32(ovt + 0x14), w14, sizeof w14);
    }
    // The UI draw object's client interface (obj +0x04): +0x15c screen surface, +0x1c4 the fill/draw it calls.
    // The client interface is a table of function pointers (called as [cli + n], 0x1008c72d), not a vtable.
    const uint32_t cli = obj ? u32(obj + 4) : 0;
    char c15c[96] = "-", c1c4[96] = "-";
    if (cli) {
      core::pe::where(u32(cli + 0x15c), c15c, sizeof c15c);
      core::pe::where(u32(cli + 0x1c4), c1c4, sizeof c1c4);
    }
    CORE_LOG("create: caret %08x vt rva %05x color %08x obj %08x +0x58 %s +0x14 %s; client %08x +0x15c %s +0x1c4 %s",
             car, car ? static_cast<unsigned>(u32(car) - g_base) : 0u, car ? u32(car + 0x30) : 0u, obj, w58, w14, cli,
             c15c, c1c4);
  }
  g_seen = true;
  const uint32_t edit = u32(scr + 0xa0);
  if (!edit) return;
  NameState s;
  std::memset(&s, 0, sizeof s);
  read(edit + 0x64, &s.align, 4);
  read(edit + 0x84, &s.caret, 4);
  read(edit + 0xa4, &s.text_x, 4);
  const uint32_t txt = u32(edit + 0x98);
  if (txt) read(txt, s.text, sizeof(s.text) - 1);
  s.text[sizeof(s.text) - 1] = 0;
  const uint32_t caret = u32(edit + 0x94);
  if (caret) {
    read(caret + 0x10, &s.caret_x, 4);
    read(caret + 0x14, &s.caret_y, 4);
  }
  int id = 0;
  control_info(reinterpret_cast<void*>(edit), &id, s.rect);
  if (s == g_last || g_lines >= kLinesMax) return;
  g_last = s;
  ++g_lines;
  CORE_LOG("create: name frame %u char %d text \"%s\" align %d caret index %d caret at (%d,%d) text x %d edit rect "
           "%d,%d %dx%d",
           g_frame, cur_char(), s.text, s.align, s.caret, s.caret_x, s.caret_y, s.text_x, s.rect[0], s.rect[1],
           s.rect[2], s.rect[3]);
}

bool refers(uintptr_t rva, const uint8_t* op, size_t n, uintptr_t target_rva) {
  uint8_t b[4] = {};
  return read(g_base + rva, b, n) && std::memcmp(b, op, n) == 0 && u32(g_base + rva + n) == g_base + target_rva;
}

void try_install() {
  g_tried = true;
  const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"cshell.dll"));
  g_base = base;
  const uint8_t mov_esi[] = {0xc7, 0x06}, mov_eax[] = {0xa1};
  const bool vt_ok = refers(kScreenVtRefRva, mov_esi, 2, kScreenVtRva);
  const bool cur_ok = refers(kCurCharRefRva, mov_eax, 1, kCurCharRva);
  if (!vt_ok || !cur_ok) {
    CORE_LOG("create: off (game code differs: screen vtable %s, selected char %s)", vt_ok ? "ok" : "MISMATCH",
             cur_ok ? "ok" : "MISMATCH");
    g_base = 0;
    return;
  }
  core::hook::install(base + kCommandRva, kCommandHead, reinterpret_cast<void*>(&command_detour),
                      reinterpret_cast<void**>(&g_cmd_orig), "cshell creation screen command (create meter)");
  core::hook::install(base + kDownRva, kDownHead, reinterpret_cast<void*>(&down_detour),
                      reinterpret_cast<void**>(&g_down_orig), "cshell control left down (create meter)");
  core::hook::install(base + kUpRva, kUpHead, reinterpret_cast<void*>(&up_detour),
                      reinterpret_cast<void**>(&g_up_orig), "cshell control left up (create meter)");
  CORE_LOG("create: on (cshell at %08x)", static_cast<unsigned>(base));
}

void on_frame_end() {
  ++g_frame;
  if (!g_tried) {
    if (!GetModuleHandleW(L"cshell.dll")) return;
    try_install();
  }
  if (g_base) watch_name();
}

}  // namespace

void install() { frame_cap::on_frame_end(&on_frame_end); }

void finish() {
  if (g_base)
    CORE_LOG("create totals: %u commands (character selects 1-4: %u %u %u %u, %u by face clicks), %u left downs, %u left "
             "ups seen", g_cmds, g_selects[0], g_selects[1], g_selects[2], g_selects[3], g_face_clicks, g_downs, g_ups);
}

}  // namespace mm9r::create_meter
