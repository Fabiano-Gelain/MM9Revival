// Runs the game's own text table loaders (cshell.dll, object.lto) on a real table over a small heap of ours, with and
// without the fix (F2.6). The modules are mapped without running their entry points, so only the loader code runs.
// text_table_tests <cshell.dll> <object.lto> <table file> <rows>. Exit 0 = stock damages a block header and the fixed
// loader damages nothing.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "game/text_table_fix.h"

namespace {

int g_failed = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    const bool ok_ = (cond);                     \
    std::printf(ok_ ? "ok   " : "FAIL ");        \
    std::printf(__VA_ARGS__);                    \
    std::printf("\n");                           \
    if (!ok_) ++g_failed;                        \
  } while (0)

// Blocks back to back, each behind a 4-byte header a0000000 | size, as the emulated heap of the game lays them out.
struct Arena {
  alignas(16) uint8_t mem[1 << 20];
  size_t top = 0;
  std::vector<uint32_t*> headers;
  std::vector<uint32_t> values;
} g_arena;

void* __cdecl arena_alloc(size_t n) {
  const uint32_t size = uint32_t((n + 3) & ~size_t(3)) + 4;
  auto* h = reinterpret_cast<uint32_t*>(g_arena.mem + g_arena.top);
  *h = 0xa0000000u | size;
  std::memset(h + 1, 0x05, size - 4);  // what an old block leaves: no zero, no line feed
  g_arena.top += size;
  g_arena.headers.push_back(h);
  g_arena.values.push_back(*h);
  return h + 1;
}

int damaged() {
  int n = 0;
  for (size_t i = 0; i < g_arena.headers.size(); ++i)
    if (*g_arena.headers[i] != g_arena.values[i]) {
      std::printf("     block %zu header %08x -> %08x\n", i, g_arena.values[i], *g_arena.headers[i]);
      ++n;
    }
  return n;
}

std::vector<uint8_t> g_file;

// The engine stream: +4 Release, +8 Read, +1c GetLen (thiscall).
struct Stream {
  void** vt;
};
uint32_t __fastcall st_release(void*, void*) { return 0; }
uint32_t __fastcall st_read(void*, void*, void* out, uint32_t n) {
  std::memcpy(out, g_file.data(), n);
  return 0;
}
uint32_t __fastcall st_len(void*, void*, uint32_t* out) {
  *out = uint32_t(g_file.size());
  return 0;
}
void* g_stream_vt[16];
Stream g_stream{g_stream_vt};
uint32_t __fastcall open_file(void*, void*, const char*, void** out) {
  *out = &g_stream;
  return 0;
}

void poke(uintptr_t at, const void* p, size_t n) {
  DWORD old;
  VirtualProtect(reinterpret_cast<void*>(at), n, PAGE_EXECUTE_READWRITE, &old);
  std::memcpy(reinterpret_cast<void*>(at), p, n);
}

struct Target {
  const wchar_t* file;
  const char* name;
  uintptr_t loader, alloc, engine_ptr, open_slot, dbg_flag;
};

void run(const wchar_t* path, const Target& t, int rows) {
  HMODULE m = LoadLibraryExW(path, nullptr, DONT_RESOLVE_DLL_REFERENCES);
  CHECK(m != nullptr, "%s mapped", t.name);
  if (!m) return;
  const uintptr_t b = reinterpret_cast<uintptr_t>(m);

  uint8_t jmp[5] = {0xe9};
  const int32_t rel = int32_t(reinterpret_cast<uintptr_t>(&arena_alloc) - (b + t.alloc + 5));
  std::memcpy(jmp + 1, &rel, 4);
  poke(b + t.alloc, jmp, 5);

  static void* engine_vt[256];
  static void* engine = engine_vt;
  engine_vt[t.open_slot / 4] = reinterpret_cast<void*>(&open_file);
  void* ep = &engine;
  poke(b + t.engine_ptr, &ep, 4);

  // The debug allocator of cshell (flag, then object): empty lists, guard pattern ab at +18.
  static uint32_t dbg[14];
  std::memset(dbg, 0, sizeof dbg);
  std::memset(dbg + 6, 0xab, 16);
  if (t.dbg_flag) {
    const uint32_t v[2] = {1, uint32_t(reinterpret_cast<uintptr_t>(dbg))};
    poke(b + t.dbg_flag, v, 8);
  }

  using Loader = char(__cdecl*)(const char*, void**, void**);
  const auto load = reinterpret_cast<Loader>(b + t.loader);
  for (int fixed = 0; fixed < 2; ++fixed) {
    if (fixed) CHECK(mm9r::text_table_fix::patch_module(m, t.file), "%s patched", t.name);
    g_arena.top = 0;
    g_arena.headers.clear();
    g_arena.values.clear();
    std::memset(g_arena.mem, 0, sizeof g_arena.mem);
    uint32_t* table = nullptr;
    char* text = nullptr;
    load("x", reinterpret_cast<void**>(&table), reinterpret_cast<void**>(&text));
    const int bad = damaged();
    if (fixed) {
      CHECK(bad == 0 && int(table[3]) == rows, "%s fixed: %d headers damaged, %u rows of %d", t.name, bad, table[3],
            rows);
      CHECK(table[2] == 30, "%s fixed: %u columns of 30", t.name, table[2]);
    } else {
      CHECK(bad > 0 && int(table[3]) == rows + 1, "%s stock shows the bug: %d headers damaged, %u rows of %d", t.name,
            bad, table[3], rows);
    }
  }
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 5) return 2;
  if (FILE* f = _wfopen(argv[3], L"rb")) {
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) g_file.insert(g_file.end(), buf, buf + n);
    fclose(f);
  }
  g_stream_vt[1] = reinterpret_cast<void*>(&st_release);
  g_stream_vt[2] = reinterpret_cast<void*>(&st_read);
  g_stream_vt[7] = reinterpret_cast<void*>(&st_len);
  const int rows = _wtoi(argv[4]);
  run(argv[1], {L"cshell.dll", "cshell.dll", 0x55e40, 0xae6ba, 0xdfc4c, 0xc4, 0xdf790}, rows);
  run(argv[2], {L"object.lto", "object.lto", 0x57390, 0xdab2d, 0x2babe8, 0x184, 0}, rows);
  std::printf("%s\n", g_failed ? "FAILED" : "all passed");
  return g_failed ? 1 : 0;
}
