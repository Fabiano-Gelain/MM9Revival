#include "game/hud_edges.h"

#include <windows.h>

#include <cstring>

#include "core/hook.h"
#include "core/hud_edges.h"
#include "core/log.h"
#include "core/pe.h"
#include "game/render_attach.h"
#include "game/window_map.h"

namespace mm9r::hud_edges {
namespace {

namespace he = core::hud_edges;
using he::Group;

// cshell.dll RVAs (image base 0x10000000; hud_ui.md, F4.2).
constexpr uintptr_t kAddChildRva = 0x84ac0;  // container AddChild (thiscall, child): push esi; mov esi,ecx; push edi;
constexpr uint8_t kAddChildBytes[] = {0x56, 0x8b, 0xf1, 0x57, 0x8b, 0x7c, 0x24, 0x0c};  // mov edi,[esp+0xc]
constexpr uintptr_t kHudVtableRva = 0xbf3f0;  // HUD class (ctor 0x10019c70, built by 0x1001a1a0)
constexpr size_t kHudPanel = 0x18c;           // the HUD's panel: party slots, gold, turn markers, breath meter
constexpr uintptr_t kCursorRva = 0x173604;    // the cursor object

constexpr int kSlots = 0x100;  // entries copied per class vtable (the largest slot used on HUD classes is 0x110)
// +0x08 draw (the UI root calls it between the 2D begin/end, 0x100334a0); +0x14 is the update tick (0x10083ff0).
constexpr int kGetRect = 0x04 / 4, kDraw = 0x08 / 4, kCursorDraw = 0x28 / 4;

struct Rect {
  int x, y, w, h;
};
using GetRectFn = Rect*(__thiscall*)(void*, Rect*);
using DrawFn = uint32_t(__thiscall*)(void*);
using MouseFn = uint32_t(__thiscall*)(void*, int*);
using AddChildFn = uint32_t(__thiscall*)(void*, void*);

struct Clone {
  void** orig;  // the class vtable (entry 0)
  void** copy;  // our copy (entry 0; entry -1 = the RTTI locator, copied too)
};
constexpr int kMaxHud = 96, kMaxCursor = 8;
Clone g_hud[kMaxHud];
int g_hud_n = 0;
Clone g_cursor[kMaxCursor];
int g_cursor_n = 0;

bool g_meter = false;
uintptr_t g_base = 0, g_end = 0;
int g_dx = 0;
AddChildFn g_add_orig = nullptr;
uintptr_t g_hud_obj = 0;
Group g_draw_group = Group::center;  // the side group being drawn (screen reads inside it)

// Side-group rects drawn in the frame being built / the last frame (canvas coordinates; for SetCursorPos).
struct Drawn {
  Rect r;
  Group g;
};
constexpr int kMaxDrawn = 96;
Drawn g_drawn[2][kMaxDrawn];
int g_drawn_n[2] = {};
int g_cur = 0;

bool g_clip_logged = false;  // cursor clip rect logged once (meter)
uint32_t g_wrapped = 0, g_side_draws = 0, g_side_taken = 0, g_cursor_moved = 0, g_refused = 0;
uint32_t g_ctl_lines = 0, g_click_lines = 0;
uint32_t g_mouse_calls[5] = {}, g_mouse_side[5] = {};  // per slot +0x20..+0x30: calls, calls on a side group
constexpr uint32_t kMaxCtlLines = 300, kMaxClickLines = 300;

const char* name(Group g) { return g == Group::left ? "left" : (g == Group::right ? "right" : "center"); }

void** vt_of(void* self) { return *static_cast<void***>(self); }

void** orig_of(const Clone* pool, int n, void** vt) {
  for (int i = 0; i < n; ++i)
    if (pool[i].copy == vt) return pool[i].orig;
  return nullptr;
}

bool in_image(const void* p, size_t len) {
  const uintptr_t a = reinterpret_cast<uintptr_t>(p);
  return a >= g_base && a + len <= g_end;
}

Group group_of(void* self, void** ov) {
  Rect r = {};
  const Rect* p = reinterpret_cast<GetRectFn>(ov[kGetRect])(self, &r);
  return p ? he::classify(p->x, p->w) : Group::center;
}

// Wrapped controls being drawn / handling a mouse event that have a real rect (he::placed): their nested children
// inherit their group instead of deciding by their own rect (F4.2b). Game thread only.
int g_draw_placed = 0, g_mouse_placed = 0;
bool is_placed(void* self, void** ov) {
  Rect r = {};
  const Rect* p = reinterpret_cast<GetRectFn>(ov[kGetRect])(self, &r);
  return p && he::placed(p->w, p->h);
}
struct PlacedScope {
  int& n;
  bool on;
  PlacedScope(int& c, bool b) : n(c), on(b) { n += on; }
  ~PlacedScope() { n -= on; }
};

// Meter: one line per control and rect (a control can be placed after it is added).
struct Seen {
  void* self;
  Rect r;
};
Seen g_seen[256];
int g_seen_n = 0;
void log_control(void* self, void** ov, const char* why) {
  if (!g_meter || g_ctl_lines >= kMaxCtlLines) return;
  Rect r = {};
  const Rect* p = reinterpret_cast<GetRectFn>(ov[kGetRect])(self, &r);
  if (!p) return;
  for (int i = 0; i < g_seen_n; ++i)
    if (g_seen[i].self == self && std::memcmp(&g_seen[i].r, p, sizeof(Rect)) == 0) return;
  if (g_seen_n < 256) g_seen[g_seen_n++] = Seen{self, *p};
  ++g_ctl_lines;
  char vt[96], draw[96];
  core::pe::where(reinterpret_cast<uintptr_t>(ov), vt, sizeof(vt));
  core::pe::where(reinterpret_cast<uintptr_t>(ov[kDraw]), draw, sizeof(draw));
  CORE_LOG("hud: %s control %p vt %s draw %s rect (%d,%d %dx%d) -> %s", why, self, vt, draw, p->x, p->y, p->w, p->h,
           name(he::classify(p->x, p->w)));
}

uint32_t __fastcall draw_wrap(void* self, void*) {
  void** ov = orig_of(g_hud, g_hud_n, vt_of(self));
  const auto fn = reinterpret_cast<DrawFn>(ov[kDraw]);
  if (!g_dx) return fn(self);
  if (!he::child_decides(g_draw_placed)) {  // inside a placed control: its group (blit extra) already applies
    PlacedScope ps(g_draw_placed, true);
    return fn(self);
  }
  log_control(self, ov, "draw");
  PlacedScope ps(g_draw_placed, is_placed(self, ov));
  const Group g = group_of(self, ov);
  if (g == Group::center) return fn(self);
  ++g_side_draws;
  if (g_drawn_n[g_cur] < kMaxDrawn) {
    Rect r = {};
    if (const Rect* p = reinterpret_cast<GetRectFn>(ov[kGetRect])(self, &r)) g_drawn[g_cur][g_drawn_n[g_cur]++] = {*p, g};
  }
  const int prev = render_attach::set_blit_extra(he::blit_extra(g, g_dx));
  const Group prev_g = g_draw_group;
  g_draw_group = g;
  const uint32_t r = fn(self);
  g_draw_group = prev_g;
  render_attach::set_blit_extra(prev);
  return r;
}

template <int Off>
uint32_t __fastcall mouse_wrap(void* self, void*, int* pt) {
  void** ov = orig_of(g_hud, g_hud_n, vt_of(self));
  const auto fn = reinterpret_cast<MouseFn>(ov[Off / 4]);
  ++g_mouse_calls[(Off - 0x20) / 4];
  if (!g_dx || !pt) return fn(self, pt);
  if (!he::child_decides(g_mouse_placed)) {  // inside a placed control: the point was already mapped for its group
    PlacedScope ps(g_mouse_placed, true);
    return fn(self, pt);
  }
  PlacedScope ps(g_mouse_placed, is_placed(self, ov));
  const Group g = group_of(self, ov);
  if (g == Group::center) return fn(self, pt);
  ++g_mouse_side[(Off - 0x20) / 4];
  // The game got the clamped canvas x; the side groups need where the mouse really is.
  const window_map::CanvasX c = window_map::last_canvas_x();
  const int canvas = pt[0] == c.sent ? c.raw : pt[0];
  const int saved = pt[0];
  pt[0] = he::point_for(g, canvas, g_dx);
  const int seen = pt[0];
  const uint32_t r = fn(self, pt);
  pt[0] = saved;
  if (static_cast<uint8_t>(r) && Off != 0x30) {
    ++g_side_taken;
    if (g_meter && g_click_lines < kMaxClickLines) {
      ++g_click_lines;
      char vt[96];
      core::pe::where(reinterpret_cast<uintptr_t>(ov), vt, sizeof(vt));
      CORE_LOG("hud: mouse +%02x taken by %s control %p vt %s: game x %d (canvas %d) -> it saw (%d,%d)", Off, name(g),
               self, vt, saved, canvas, seen, pt[1]);
    }
  }
  return r;
}

void** make_clone(Clone* pool, int& n, int max, void** orig, const char* what) {
  for (int i = 0; i < n; ++i)
    if (pool[i].orig == orig) return pool[i].copy;
  if (n >= max || !in_image(orig - 1, (kSlots + 1) * sizeof(void*))) {
    ++g_refused;
    CORE_LOG_RATE(10000, "hud: %s vtable %p not copied (%s)", what, static_cast<void*>(orig),
                  n >= max ? "table full" : "outside cshell.dll");
    return nullptr;
  }
  void** mem = static_cast<void**>(
      VirtualAlloc(nullptr, (kSlots + 1) * sizeof(void*), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (!mem) return nullptr;
  std::memcpy(mem, orig - 1, (kSlots + 1) * sizeof(void*));
  pool[n] = Clone{orig, mem + 1};
  return pool[n++].copy;
}

bool readable(uintptr_t p, size_t n);
void wrap_child(void* child, int depth = 0);

// Children a container already holds when it joins the HUD (F4.2b: the Wizard Eye radar panel gets its frame and
// dots before the HUD adopts it). Container list (cshell 0x10084ac0): +0x38 head node, +0x40 count; node +0 child,
// +4 next (circular). Every read is checked; a child whose vtable is outside cshell is refused by make_clone.
constexpr size_t kChildHead = 0x38, kChildCount = 0x40;
constexpr uint32_t kMaxChildren = 512;
void wrap_existing(void* parent, int depth) {
  const uintptr_t c = reinterpret_cast<uintptr_t>(parent);
  if (depth > 4 || !readable(c + kChildHead, 12)) return;
  const uintptr_t head = *reinterpret_cast<const uintptr_t*>(c + kChildHead);
  const uint32_t n = *reinterpret_cast<const uint32_t*>(c + kChildCount);
  if (!head || n == 0 || n > kMaxChildren) return;
  uintptr_t node = head;
  for (uint32_t i = 0; i < n; ++i) {
    if (!readable(node, 8)) return;
    const uintptr_t kid = *reinterpret_cast<const uintptr_t*>(node);
    if (kid && readable(kid, 4) && in_image(*reinterpret_cast<void* const*>(kid), 4)) wrap_child(reinterpret_cast<void*>(kid), depth + 1);
    node = *reinterpret_cast<const uintptr_t*>(node + 4);
    if (node == head) return;
  }
}

void wrap_child(void* child, int depth) {
  void** vt = vt_of(child);
  if (orig_of(g_hud, g_hud_n, vt)) return;  // already wrapped
  const bool fresh = [&] {
    for (int i = 0; i < g_hud_n; ++i)
      if (g_hud[i].orig == vt) return false;
    return true;
  }();
  void** copy = make_clone(g_hud, g_hud_n, kMaxHud, vt, "HUD control");
  if (!copy) return;
  if (fresh) {
    copy[kDraw] = reinterpret_cast<void*>(&draw_wrap);
    copy[0x20 / 4] = reinterpret_cast<void*>(&mouse_wrap<0x20>);
    copy[0x24 / 4] = reinterpret_cast<void*>(&mouse_wrap<0x24>);
    copy[0x28 / 4] = reinterpret_cast<void*>(&mouse_wrap<0x28>);
    copy[0x2c / 4] = reinterpret_cast<void*>(&mouse_wrap<0x2c>);
    copy[0x30 / 4] = reinterpret_cast<void*>(&mouse_wrap<0x30>);
  }
  *static_cast<void***>(child) = copy;
  ++g_wrapped;
  log_control(child, vt, depth ? "nested" : "added");
  wrap_existing(child, depth);
}

// The HUD object seen last may be gone: loading a save, back to the main menu, then a new game frees it before
// the new HUD exists, and AddChild calls of other screens came here with the freed pointer (access violation
// reading it, two user crashes, F4.3 dumps 20261206_0928/0929). Read its vtable and panel under SEH; any
// value that is not the HUD's vtable means it is gone.
// Readable committed memory for [p, p + n) (one region query).
bool readable(uintptr_t p, size_t n) {
  MEMORY_BASIC_INFORMATION mi = {};
  if (!VirtualQuery(reinterpret_cast<void*>(p), &mi, sizeof(mi)) || mi.State != MEM_COMMIT) return false;
  if (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
  const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                   PAGE_EXECUTE_WRITECOPY;
  if (!(mi.Protect & ok)) return false;
  return p + n <= reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize;
}

bool read_hud(uintptr_t obj, uintptr_t want_vt, uintptr_t* panel) {
  // Checked first so a freed (decommitted) HUD is told without an access violation in the log (user, F4.7 triage);
  // the SEH stays for a page freed between the check and the read.
  if (!readable(obj, sizeof(uintptr_t)) || !readable(obj + kHudPanel, sizeof(uintptr_t))) return false;
  __try {
    if (*reinterpret_cast<volatile uintptr_t*>(obj) != want_vt) return false;
    *panel = *reinterpret_cast<volatile uintptr_t*>(obj + kHudPanel);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

bool is_hud_container(void* self) {
  const uintptr_t vt = reinterpret_cast<uintptr_t>(vt_of(self));
  if (vt == g_base + kHudVtableRva) {
    if (g_hud_obj != reinterpret_cast<uintptr_t>(self)) {
      g_hud_obj = reinterpret_cast<uintptr_t>(self);
      CORE_LOG("hud: HUD object %p", self);
    }
    return true;
  }
  if (!g_hud_obj) return false;
  uintptr_t panel = 0;
  if (!read_hud(g_hud_obj, g_base + kHudVtableRva, &panel)) {
    CORE_LOG("hud: HUD object %p gone (freed), forgotten until the next HUD", reinterpret_cast<void*>(g_hud_obj));
    g_hud_obj = 0;
    return false;
  }
  return panel && panel == reinterpret_cast<uintptr_t>(self);
}

uint32_t __fastcall add_child_detour(void* self, void*, void* child) {
  const uint32_t r = g_add_orig(self, child);
  // Children of the HUD, of its panel and of any wrapped HUD control (nested: Wizard Eye radar, F4.2b).
  if (child && (orig_of(g_hud, g_hud_n, vt_of(self)) || is_hud_container(self))) wrap_child(child);
  return r;
}

// The cursor: drawn at the canvas x the game got; when the clamp moved it, the blits go where the mouse is.
uint32_t __fastcall cursor_draw_wrap(void* self, void*) {
  void** ov = orig_of(g_cursor, g_cursor_n, vt_of(self));
  const auto fn = reinterpret_cast<DrawFn>(ov[kCursorDraw]);
  const window_map::CanvasX c = window_map::last_canvas_x();
  const int extra = g_dx ? c.raw - c.sent : 0;
  // The cursor's own clip rect {x, y, w, h} at +0x08 (0x1008dc40 -> 0x1008dd40 clips the sprite to it) is the
  // 800-wide canvas: near or past its right edge the sprite was cut there and only the rest moved into the wide
  // area (user, F4.7). On a wide screen its width grows by the side width while the cursor draws.
  int* const clip = static_cast<int*>(self) + 2;
  const int saved_w = clip[2];
  if (g_dx > 0) {
    if (g_meter && !g_clip_logged) {
      g_clip_logged = true;
      CORE_LOG("hud: cursor clip rect (%d,%d %dx%d) widened by %d while drawn", clip[0], clip[1], clip[2], clip[3], g_dx);
    }
    clip[2] = saved_w + g_dx;
  }
  int prev = 0;
  if (extra) {
    ++g_cursor_moved;
    prev = render_attach::set_blit_extra(extra);
  }
  const uint32_t r = fn(self);
  if (extra) render_attach::set_blit_extra(prev);
  if (g_dx > 0) clip[2] = saved_w;
  return r;
}

void before_swap() {
  g_cur ^= 1;
  g_drawn_n[g_cur] = 0;
  if (!g_dx) return;
  void* cur = *reinterpret_cast<void**>(g_base + kCursorRva);
  if (!cur) return;
  void** vt = vt_of(cur);
  if (orig_of(g_cursor, g_cursor_n, vt)) return;
  if (orig_of(g_hud, g_hud_n, vt)) return;  // a HUD control as cursor owner: left alone
  const bool fresh = [&] {
    for (int i = 0; i < g_cursor_n; ++i)
      if (g_cursor[i].orig == vt) return false;
    return true;
  }();
  void** copy = make_clone(g_cursor, g_cursor_n, kMaxCursor, vt, "cursor");
  if (!copy) return;
  if (fresh) {
    copy[kCursorDraw] = reinterpret_cast<void*>(&cursor_draw_wrap);
    char a[96], d[96], b[96];
    core::pe::where(reinterpret_cast<uintptr_t>(vt), a, sizeof(a));
    core::pe::where(reinterpret_cast<uintptr_t>(vt[kCursorDraw]), d, sizeof(d));
    core::pe::where(reinterpret_cast<uintptr_t>(vt[0x20 / 4]), b, sizeof(b));
    CORE_LOG("hud: cursor object %p vt %s draw %s bounds %s", cur, a, d, b);
  }
  *static_cast<void***>(cur) = copy;
}

}  // namespace

void install(uintptr_t base, bool meter) {
  g_meter = meter;
  g_base = base;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
  g_end = base + nt->OptionalHeader.SizeOfImage;
  if (!core::hook::install(base + kAddChildRva, kAddChildBytes, reinterpret_cast<void*>(&add_child_detour),
                           reinterpret_cast<void**>(&g_add_orig), "cshell container AddChild (HUD edge groups)")) {
    CORE_LOG("hud: edge groups off (AddChild hook skipped)");
    return;
  }
  render_attach::on_swap(&before_swap, nullptr);
  CORE_LOG("hud: edge groups on: left group at the left screen edge, right group at the right edge (D88)");
}

void set_dx(int dx) { g_dx = dx; }

int extra_at(int x, int y) {
  if (!g_dx) return 0;
  const int last = g_cur ^ 1;
  for (int i = 0; i < g_drawn_n[last]; ++i) {
    const Rect& r = g_drawn[last][i].r;
    if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return he::blit_extra(g_drawn[last][i].g, g_dx);
  }
  return 0;
}

int screen_read_extra() { return g_dx ? he::blit_extra(g_draw_group, g_dx) : 0; }

void finish() {
  if (!g_base) return;
  CORE_LOG("hud mouse calls +20..+30: %u/%u/%u/%u/%u (side groups %u/%u/%u/%u/%u)", g_mouse_calls[0], g_mouse_calls[1],
           g_mouse_calls[2], g_mouse_calls[3], g_mouse_calls[4], g_mouse_side[0], g_mouse_side[1], g_mouse_side[2],
           g_mouse_side[3], g_mouse_side[4]);
  CORE_LOG("hud totals: %u controls wrapped (%d classes), %u side-group draws, %u side-group mouse events taken, "
           "%u cursor draws moved (%d cursor classes), %u vtables refused", g_wrapped, g_hud_n, g_side_draws,
           g_side_taken, g_cursor_moved, g_cursor_n, g_refused);
}

}  // namespace mm9r::hud_edges
