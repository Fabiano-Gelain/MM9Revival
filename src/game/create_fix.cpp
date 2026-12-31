#include "game/create_fix.h"

#include <windows.h>

#include <cstring>

#include "core/ini.h"
#include "core/log.h"
#include "game/frame_cap.h"

namespace mm9r::create_fix {
namespace {

// cshell.dll RVAs (image base 0x10000000; disassembly F4.3b).
constexpr uintptr_t kScreenVtRva = 0xbe9bc;     // character creation screen vtable
constexpr uintptr_t kScreenVtRefRva = 0x1424a;  // ctor: mov dword [esi], vtable (c7 06 imm32)
constexpr uintptr_t kHotspotVtRva = 0xbeb24;    // click hotspot class (ctor 0x10015090)
constexpr uintptr_t kHotspotVtRefRva = 0x1509d;  // hotspot ctor 0x10015090: mov dword [esi], vtable (c7 06 imm32)
constexpr uintptr_t kSetRectRva = 0x85400;      // hotspot SetRect (vtable +0xd0): copies {x, y, w, h} to +0x34
constexpr uintptr_t kScreenMgrRva = 0x173608;   // screen manager; +4 = current screen
constexpr int kFaceX = 703, kFaceY0 = 13, kFaceStep = 100, kFaceW = 60, kFaceH = 80;
constexpr int kFirstId = 0x3fd;

using SetRectFn = uint32_t(__thiscall*)(void*, const int*);

uintptr_t g_base = 0;
bool g_tried = false;
uint32_t g_done_for = 0;  // screen already fixed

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

bool refers(uintptr_t base, uintptr_t rva, uintptr_t target_rva) {
  uint8_t b[2] = {};
  return read(base + rva, b, 2) && b[0] == 0xc7 && b[1] == 0x06 && u32(base + rva + 2) == base + target_rva;
}

bool check(uintptr_t base) {
  const bool scr = refers(base, kScreenVtRefRva, kScreenVtRva);
  const bool hs = refers(base, kHotspotVtRefRva, kHotspotVtRva);
  const bool set = u32(base + kHotspotVtRva + 0xd0) == base + kSetRectRva;
  CORE_LOG("create_fix: checks: screen vtable %s, hotspot vtable %s, hotspot SetRect %s", scr ? "ok" : "MISMATCH",
           hs ? "ok" : "MISMATCH", set ? "ok" : "MISMATCH");
  return scr && hs && set;
}

void fix_faces(uint32_t scr) {
  // The screen's children list (+0x38, circular: node +0x08 next, node +0x00 child), as its mouse dispatch walks it.
  const uint32_t list = u32(scr + 0x38);
  uint32_t node = list ? u32(list + 8) : 0;
  const uint32_t first = node ? u32(node) : 0;
  int fixed = 0, odd = 0;
  for (int n = 0; node && n < 256; ++n) {
    const uint32_t c = u32(node);
    if (!c) break;
    if (u32(c) == g_base + kHotspotVtRva) {
      int r[4] = {};
      read(c + 0x34, r, 16);
      // The face hotspots are known by their stock place (x 703, y 13 + 100 i) and empty size, without a call.
      const int i = (r[1] - kFaceY0) / kFaceStep;
      if (r[0] == kFaceX && r[2] == 0 && r[3] == 0 && i >= 0 && i < 4 && r[1] == kFaceY0 + i * kFaceStep) {
        const int nr[4] = {kFaceX, r[1], kFaceW, kFaceH};
        reinterpret_cast<SetRectFn>(g_base + kSetRectRva)(reinterpret_cast<void*>(c), nr);
        ++fixed;
      } else if (r[0] == kFaceX) {
        ++odd;
      }
    }
    node = u32(node + 8);
    if (!node || u32(node) == first) break;
  }
  CORE_LOG("create_fix: creation screen %08x: %d face hotspots sized %dx%d%s", scr, fixed, kFaceW, kFaceH,
           odd ? " (others at x 703 left as they are)" : "");
}

void on_frame_end() {
  if (!g_tried) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"cshell.dll"));
    if (!base) return;
    g_tried = true;
    if (check(base)) g_base = base;
    else CORE_LOG("create_fix: off (game code differs)");
  }
  if (!g_base) return;
  const uint32_t mgr = u32(g_base + kScreenMgrRva);
  const uint32_t cur = mgr ? u32(mgr + 4) : 0;
  if (!cur || u32(cur) != g_base + kScreenVtRva) {
    g_done_for = 0;
    return;
  }
  if (cur == g_done_for) return;
  g_done_for = cur;
  fix_faces(cur);
}

}  // namespace

void install() {
  const bool on = core::ini::get_bool("Fixes", "CreationFaces", true);
  CORE_LOG("create_fix: faces %s ([Fixes] CreationFaces)", on ? "on" : "OFF: stock (faces not clickable)");
  if (on) frame_cap::on_frame_end(&on_frame_end);
}

}  // namespace mm9r::create_fix
