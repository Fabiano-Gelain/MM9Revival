#include "game/save_meter.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "core/hook.h"
#include "core/log.h"
#include "ddraw11/ddraw11.h"
#include "game/render_attach.h"
#include "game/render_backend.h"
#include "game/save_list.h"
#include "game/shot_meter.h"

namespace mm9r::save_meter {

Paths diff(const Paths& a, const Paths& b) {
  return Paths{a.draws - b.draws,           a.draws_2d - b.draws_2d,       a.rects_linear - b.rects_linear,
               a.rects_point - b.rects_point, a.rects_changed - b.rects_changed, a.px_linear - b.px_linear,
               a.px_point - b.px_point,     a.px_changed - b.px_changed,   a.readbacks - b.readbacks,
               a.presents - b.presents};
}

int format(const Paths& d, char* out, int cap) {
  return std::snprintf(out, cap,
                       "draws %llu (2d %llu) rects linear %llu (%llu px) point %llu (%llu px) changed %llu (%llu px) "
                       "readbacks %llu presents %llu",
                       d.draws, d.draws_2d, d.rects_linear, d.px_linear, d.rects_point, d.px_point, d.rects_changed,
                       d.px_changed, d.readbacks, d.presents);
}

namespace {

// cshell.dll RVAs (preferred base 0x10000000); docs/research/saves_state.md "Save path".
constexpr uintptr_t kSaveButtonRva = 0x39d20;  // char __thiscall SaveScreen::Save(char ask), ret 4
constexpr uint8_t kSaveButtonHead[] = {0x8a, 0x44, 0x24, 0x04, 0x56, 0x84, 0xc0, 0x8b, 0xf1};
constexpr uintptr_t kSaveGameRva = 0xa80e0;  // char __cdecl SaveGame(const char* name, char slot), ret
constexpr uint8_t kSaveGameHead[] = {0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x6a, 0xff};
constexpr uintptr_t kThumbRva = 0xa7cb0;  // void* __cdecl MakeThumbnail(), ret; then mov ecx, [iface]
constexpr uint8_t kThumbHead[] = {0x83, 0xec, 0x0c, 0x8b, 0x0d};

using SaveButtonFn = char(__fastcall*)(void*, void*, char);
using SaveGameFn = save_list::SaveGameFn;
using ThumbFn = void*(__cdecl*)();
SaveButtonFn g_button_orig = nullptr;
ThumbFn g_thumb_orig = nullptr;

bool g_hooked = false;
bool g_installed = false;  // meter on: SaveGame calls are wrapped (the detour belongs to save_list)
constexpr int kRing = 3, kFramesAfter = 4;
Paths g_ring[kRing] = {};  // deltas of the last frames (render thread)
int g_ring_n = 0;
Paths g_last = {};         // counters at the last swap
Paths g_mark = {};         // counters at the last logged event
int g_save_n = 0;          // saves seen
int g_after = 0;           // frames still to log after a save
bool g_in_save = false;
unsigned g_frame = 0;      // frames since the save began

Paths now() {
  if (!render_backend::ours()) return Paths{};
  const ddraw11::Stats s = ddraw11::stats();
  return Paths{s.draws,     s.draws_2d, s.rects_linear, s.rects_point, s.rects_changed, s.px_linear,
               s.px_point, s.px_changed, s.readbacks,  s.presents};
}

void log_span(const char* what, const Paths& d, double ms) {
  char body[384];
  format(d, body, sizeof(body));
  const ddraw11::UiFilter f = render_backend::ours() ? ddraw11::ui_filter() : ddraw11::UiFilter{};
  char took[32] = "";
  if (ms >= 0) std::snprintf(took, sizeof(took), " %.0f ms", ms);
  CORE_LOG("save: #%d %s%s | %s | ui filter %s", g_save_n, what, took, body,
           render_backend::ours() ? ddraw11::ui_filter_name(f) : "-");
}

void log_event(const char* what, double ms) {
  const Paths n = now();
  log_span(what, diff(n, g_mark), ms);
  g_mark = n;
}

void shot(const char* when) {
  char tag[64];
  std::snprintf(tag, sizeof(tag), "save%d_%s", g_save_n, when);
  shot::internal_now(tag);
}

double ms_since(LARGE_INTEGER t0) {
  LARGE_INTEGER t1, f;
  QueryPerformanceCounter(&t1);
  QueryPerformanceFrequency(&f);
  return (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
}

void begin(const char* who) {
  if (g_in_save) return;
  g_in_save = true;
  ++g_save_n;
  g_frame = 0;
  CORE_LOG("save: #%d begins (%s); last %d frames before it:", g_save_n, who, g_ring_n);
  for (int i = 0; i < g_ring_n; ++i) {
    char what[32];
    std::snprintf(what, sizeof(what), "frame -%d", g_ring_n - i);
    log_span(what, g_ring[i], -1);
  }
  shot("before");  // the last frame shown before the save
  g_mark = now();
}

char __fastcall button_detour(void* self, void* edx, char ask) {
  begin("save screen button");
  LARGE_INTEGER t0;
  QueryPerformanceCounter(&t0);
  const char r = g_button_orig(self, edx, ask);
  log_event("button returns (save screen draw, SaveGame, Sleep 1000)", ms_since(t0));
  g_after = kFramesAfter;
  g_in_save = false;
  return r;
}

char wrapped_save(SaveGameFn orig, const char* name, char slot) {
  const bool outer = !g_in_save;
  if (outer) begin("SaveGame");
  char nm[64] = {};
  SIZE_T got = 0;
  if (name) ReadProcessMemory(GetCurrentProcess(), name, nm, sizeof(nm) - 1, &got);
  char what[128];
  std::snprintf(what, sizeof(what), "SaveGame(\"%.60s\", %d) enter: since begin", nm, slot);
  log_event(what, -1);
  shot("savegame_enter");  // what is on the target while the file is written
  LARGE_INTEGER t0;
  QueryPerformanceCounter(&t0);
  const char r = orig(name, slot);
  std::snprintf(what, sizeof(what), "SaveGame returns %d", r);
  log_event(what, ms_since(t0));
  shot("savegame_exit");
  if (outer) {
    g_after = kFramesAfter;
    g_in_save = false;
  }
  return r;
}

void* __cdecl thumb_detour() {
  LARGE_INTEGER t0;
  QueryPerformanceCounter(&t0);
  const Paths b = now();
  void* r = g_thumb_orig();
  const double ms = ms_since(t0);
  char body[384];
  format(diff(now(), b), body, sizeof(body));
  CORE_LOG("save: thumbnail %p %.0f ms (%s) | %s", r, ms, g_in_save ? "in save" : "menu open", body);
  return r;
}

bool head_ok(uintptr_t a, const uint8_t* h, size_t n) {
  uint8_t b[16] = {};
  SIZE_T got = 0;
  return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), b, n, &got) && got == n &&
         std::memcmp(b, h, n) == 0;
}

void try_hook() {
  HMODULE m = GetModuleHandleW(L"cshell.dll");
  if (!m) return;
  g_hooked = true;
  const uintptr_t base = reinterpret_cast<uintptr_t>(m);
  const bool b = head_ok(base + kSaveButtonRva, kSaveButtonHead, sizeof kSaveButtonHead);
  const bool s = head_ok(base + kSaveGameRva, kSaveGameHead, sizeof kSaveGameHead);
  const bool t = head_ok(base + kThumbRva, kThumbHead, sizeof kThumbHead);
  CORE_LOG("save: cshell at %08x checks: save button %s, SaveGame %s, thumbnail %s", static_cast<unsigned>(base),
           b ? "ok" : "differs", s ? "ok" : "differs", t ? "ok" : "differs");
  if (b)
    core::hook::install(base + kSaveButtonRva, kSaveButtonHead, reinterpret_cast<void*>(&button_detour),
                        reinterpret_cast<void**>(&g_button_orig), "cshell SaveScreen::Save (save meter)");
  if (t)
    core::hook::install(base + kThumbRva, kThumbHead, reinterpret_cast<void*>(&thumb_detour),
                        reinterpret_cast<void**>(&g_thumb_orig), "cshell MakeThumbnail (save meter)");
}

void before_swap() {
  if (GetCurrentThreadId() != render_attach::render_thread()) return;
  if (g_in_save || g_after > 0) {
    char tag[32];
    std::snprintf(tag, sizeof(tag), "f%u", ++g_frame);
    shot(tag);  // the frame about to be shown
  }
}

void after_swap() {
  if (GetCurrentThreadId() != render_attach::render_thread()) return;
  if (!g_hooked) try_hook();
  const Paths n = now();
  const Paths d = diff(n, g_last);
  g_last = n;
  if (g_in_save || g_after > 0) {
    char what[48];
    std::snprintf(what, sizeof(what), "frame +%u%s", g_frame, g_in_save ? " (inside the save)" : "");
    log_span(what, d, -1);
    g_mark = n;
    if (!g_in_save) --g_after;
    return;
  }
  if (g_ring_n == kRing) {
    for (int i = 1; i < kRing; ++i) g_ring[i - 1] = g_ring[i];
    --g_ring_n;
  }
  g_ring[g_ring_n++] = d;
}

}  // namespace

char wrap_save(save_list::SaveGameFn orig, const char* name, char slot) {
  return g_installed ? wrapped_save(orig, name, slot) : orig(name, slot);
}

void install() {
  g_installed = true;
  render_attach::on_swap(&before_swap, &after_swap);
  render_attach::install();
}

}  // namespace mm9r::save_meter
