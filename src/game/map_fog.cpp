#include "game/map_fog.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "core/hook.h"
#include "core/ini.h"
#include "core/log.h"
#include "core/map_fog.h"
#include "core/map_view.h"
#include "game/auto_load.h"
#include "game/render_attach.h"

namespace mm9r::map_fog {
namespace {

namespace mf = core::map_fog;

// cshell.dll RVAs (preferred base 0x10000000); docs/research/map_screen.md, saves_state.md.
constexpr uintptr_t kNewGameRva = 0xa7a20;  // cdecl(world): wipes minisaves *.min, starts the world (new game, runworld)
constexpr uint8_t kNewGameHead[] = {0x6a, 0xff, 0xe8, 0x19, 0x03, 0x00, 0x00, 0x8b, 0x44, 0x24, 0x08, 0x83, 0xc4, 0x04};
constexpr uintptr_t kPosRva = 0x9ab10;  // thiscall(player, float pos[3])
constexpr uint8_t kPosHead[] = {0x8b, 0x44, 0x24, 0x04, 0x8b, 0x49, 0x04, 0x8b, 0x15};
constexpr uintptr_t kPlayScreenRva = 0xe02e8;  // -> +0x84 player

// Reveal radius: 36 image pixels (the approved mockup), at least 350 world units on maps drawn at a large scale.
constexpr float kRadiusPixels = 36, kRadiusUnits = 350;

// Floors by party height (cshell 0x100208a0): limits top down, letters top down.
struct Floors {
  const char* world;
  int n;
  float limit[3];
  const char* letters;
};
constexpr Floors kFloors[] = {
    {"traininghall", 2, {1521, -105}, "BAB"},          {"klusoshouse", 2, {144, -32}, "BAB"},
    {"bathhouse", 2, {400, -384}, "BAB"},              {"beethoven", 2, {768, -128}, "BAB"},
    {"1000terrors", 3, {1728, 512, -256}, "CABC"},     {"drangheimprison", 3, {176, -416, -1024}, "CABC"},
    {"lichlab", 3, {1448, 656, 256}, "CABC"},
};

using NewGameFn = void(__cdecl*)(const char* world);
using PosFn = void(__fastcall*)(void* player, void* edx, float* pos);

bool g_meter = false, g_show = true, g_hooked = false;
uintptr_t g_base = 0;
NewGameFn g_new_game = nullptr;

// Game thread.
mf::Record g_record;
core::map_flags::Flags g_flags;
uint32_t g_contexts = 0, g_need = 1;  // world loads seen; recording waits for load number g_need
std::string g_world;                  // world of the last load
uint32_t g_scenes = 0;
mf::Key g_key;         // where the last position went
mf::Cell g_cell = {};  // and its cell
bool g_have_cell = false;
float g_pos[3] = {};
uint32_t g_samples = 0, g_added = 0;

std::string maps_dir() {
  char exe[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
  std::string d = exe;
  const size_t s = d.find_last_of("\\/");
  d.resize(s == std::string::npos ? 0 : s);
  return d + "\\mm9revival\\maps\\";
}

std::string current_world() {
  const char* s = auto_load::world_name();
  const char* b = std::strrchr(s, '\\');
  return b ? b + 1 : s;
}

mf::Key key_for(const std::string& world, float y) {
  mf::Key k = mf::key(world.c_str(), 0);
  for (const Floors& f : kFloors)
    if (k.map == f.world) k.floor = mf::floor_at(f.limit, f.n, f.letters, y);
  return k;
}

size_t cells(const mf::Record& r) {
  size_t n = 0;
  for (const auto& e : r) n += e.second.size();
  return n;
}

// The play screen or its player may be gone around world changes: the read is guarded.
bool party_position(float pos[3]) {
  pos[0] = pos[1] = pos[2] = std::numeric_limits<float>::quiet_NaN();
  __try {
    char* screen = *reinterpret_cast<char**>(g_base + kPlayScreenRva);
    void* player = screen ? *reinterpret_cast<void**>(screen + 0x84) : nullptr;
    if (!player) return false;
    reinterpret_cast<PosFn>(g_base + kPosRva)(player, nullptr, pos);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
  return std::isfinite(pos[0]) && std::isfinite(pos[1]) && std::isfinite(pos[2]);
}

void sample() {
  const uint32_t sc = render_attach::scenes();
  if (sc == g_scenes) return;  // no world drawn since: menus, loading
  g_scenes = sc;
  if (g_contexts < g_need) return;
  const std::string world = current_world();
  if (world.empty() || world != g_world) return;  // the name already changed, the new world is not up yet
  float p[3];
  if (!party_position(p)) return;
  ++g_samples;
  if (g_meter && (g_samples <= 3 || g_samples == 60)) {
    const render_attach::Camera c = render_attach::last_camera();
    CORE_LOG("map_fog: %s sample %u pos %.1f %.1f %.1f, camera %.1f %.1f %.1f", world.c_str(), g_samples, p[0], p[1],
             p[2], c.pos[0], c.pos[1], c.pos[2]);
  }
  std::memcpy(g_pos, p, sizeof p);
  const mf::Cell cell = {mf::cell_of(p[0]), mf::cell_of(p[2])};
  const mf::Key k = key_for(world, p[1]);
  if (g_have_cell && cell == g_cell && k == g_key) return;
  if (g_meter && g_have_cell && !(k == g_key))
    CORE_LOG("map_fog: now on %s floor %c, y %.1f", k.map.c_str(), k.floor ? k.floor : '-', p[1]);
  g_cell = cell, g_key = k, g_have_cell = true;
  if (mf::visit(g_record, k, p[0], p[2])) ++g_added;
}

void on_context(uint8_t*, uint8_t*) {
  ++g_contexts;
  g_world = current_world();
  g_have_cell = false;
  g_samples = 0;
}

void __cdecl new_game_detour(const char* world) {
  g_record.clear();
  g_flags.clear();
  g_need = g_contexts + 1;
  CORE_LOG("map_fog: new game: nothing explored");
  g_new_game(world);
}

bool read_file(const std::string& path, std::vector<uint8_t>* out) {
  HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  out->resize(GetFileSize(f, nullptr) < (64u << 20) ? GetFileSize(f, nullptr) : 0);
  DWORD got = 0;
  const BOOL ok = out->empty() || ReadFile(f, out->data(), static_cast<DWORD>(out->size()), &got, nullptr);
  CloseHandle(f);
  return ok && got == out->size();
}

// Through a temporary file: a crash in the middle leaves the old record.
bool write_file(const std::string& path, const std::vector<uint8_t>& d) {
  const std::string tmp = path + ".tmp";
  HANDLE f = CreateFileA(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD put = 0;
  const BOOL ok = WriteFile(f, d.data(), static_cast<DWORD>(d.size()), &put, nullptr) && put == d.size();
  CloseHandle(f);
  if (ok && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
  DeleteFileA(tmp.c_str());
  return false;
}

bool exists(const std::string& path) { return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Records of saves deleted or overwritten under another name. Only called right after a save: the folder holds one.
void drop_orphans(const std::string& dir) {
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((dir + "*.map").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    std::string n = fd.cFileName;
    n.resize(n.size() - 4);
    if (exists("savegames\\" + n + ".hdr")) continue;
    const BOOL ok = DeleteFileA((dir + fd.cFileName).c_str());
    CORE_LOG("map_fog: %s: save is gone, record %s", fd.cFileName, ok ? "deleted" : "not deleted");
  } while (FindNextFileA(h, &fd));
  FindClose(h);
}

void try_hook() {
  HMODULE m = GetModuleHandleW(L"cshell.dll");
  if (!m) return;
  g_hooked = true;
  const uintptr_t b = reinterpret_cast<uintptr_t>(m);
  if (std::memcmp(reinterpret_cast<void*>(b + kPosRva), kPosHead, sizeof kPosHead) != 0 ||
      !core::hook::install(b + kNewGameRva, kNewGameHead, reinterpret_cast<void*>(&new_game_detour),
                           reinterpret_cast<void**>(&g_new_game), "cshell new game (map fog)")) {
    CORE_LOG("map_fog: off: cshell differs");
    g_show = false;
    return;
  }
  g_base = b;
}

void after_swap() {
  if (GetCurrentThreadId() != render_attach::render_thread()) return;
  if (!g_hooked) try_hook();
  if (g_base) sample();
}

}  // namespace

void load_begin() { g_need = g_contexts + 1; }

void load_end(const char* name, bool ok) {
  if (!ok || !name) {
    g_need = g_contexts;  // still in the old world, or in none
    return;
  }
  std::vector<uint8_t> d;
  const std::string path = maps_dir() + name + ".map";
  size_t tail = 0;
  const bool have = read_file(path, &d), good = have && mf::read(d, &g_record, &tail);
  g_flags.clear();
  if (!good) g_record.clear();
  else if (!core::map_flags::read(d, tail, &g_flags)) CORE_LOG("map_flags: \"%s\": flags damaged, none read", name);
  g_have_cell = false;  // a world that came up inside the load call: its first cell goes to this record
  CORE_LOG("map_fog: load \"%s\": %s, %zu maps, %zu cells, %zu flags", name,
           good ? "read" : (have ? "file damaged, nothing explored" : "no record, nothing explored"), g_record.size(),
           cells(g_record), g_flags.size());
}

void saved(const char* name) {
  if (!g_base || !name || !*name) return;
  const std::string dir = maps_dir();
  CreateDirectoryA(dir.c_str(), nullptr);
  std::vector<uint8_t> d = mf::write(g_record);
  core::map_flags::append(g_flags, &d);
  const bool ok = write_file(dir + name + ".map", d);
  CORE_LOG("map_fog: save \"%s\": %s, %zu maps, %zu cells, %zu flags, %zu bytes", name, ok ? "written" : "NOT written",
           g_record.size(), cells(g_record), g_flags.size(), d.size());
  drop_orphans(dir);
}

std::vector<uint8_t> alpha(const std::string& world, const std::string& image, const int32_t box[4], int w, int h,
                           bool flipped) {
  if (!g_show || !g_base || w <= 0 || h <= 0) return {};
  LARGE_INTEGER t0, t1, f;
  QueryPerformanceCounter(&t0);
  float p[3];
  if (!party_position(p)) std::memcpy(p, g_pos, sizeof p);
  const mf::Key k = key_for(world, p[1]);
  mf::visit(g_record, k, p[0], p[2]);
  const std::set<mf::Cell>& seen = g_record[k];
  std::vector<std::pair<int, int>> pts;
  pts.reserve(seen.size() + 1);
  auto add = [&](float x, float z) {
    int px = 0, py = 0;
    core::map_view::world_to_image(box, w, h, flipped, x, z, &px, &py);
    pts.push_back({px, py});
  };
  add(p[0], p[2]);
  for (const mf::Cell& c : seen) add(mf::cell_center(c.first), mf::cell_center(c.second));
  const float upp = (static_cast<float>(std::abs(box[0])) + static_cast<float>(box[1])) / static_cast<float>(w);
  const float r = mf::radius(upp, kRadiusPixels, kRadiusUnits);
  std::vector<uint8_t> a = mf::reveal(w, h, pts, r);
  QueryPerformanceCounter(&t1);
  QueryPerformanceFrequency(&f);
  if (g_meter) {
    size_t shown = 0, off = 0, hidden = 0;
    for (uint8_t v : a) shown += v > 127;
    for (const auto& [x, y] : pts) {
      if (x < 0 || y < 0 || x >= w || y >= h) ++off;
      else hidden += a[static_cast<size_t>(y) * w + x] != 255;
    }
    // The floor letter ends the picture's name ("...\BeetHovenA.pcx"); a one-floor map is named as its world.
    const size_t dot = image.find_last_of('.');
    const char last = dot != std::string::npos && dot > 0 ? image[dot - 1] : 0;
    const bool same = !k.floor || (last & ~0x20) == k.floor;
    CORE_LOG("map_fog: %s %s floor %c (image %s): %zu cells, %u new this session, radius %.1f px, %.1f%% shown, "
             "%zu path points hidden, %zu off the image, %.1f ms",
             same && !hidden ? "ok" : "DIFFERS", k.map.c_str(), k.floor ? k.floor : '-', image.c_str(), seen.size(),
             g_added, r, 100.0 * static_cast<double>(shown) / static_cast<double>(a.size()), hidden, off,
             static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000 / static_cast<double>(f.QuadPart));
  }
  return a;
}

core::map_flags::Flags* flags() { return g_base ? &g_flags : nullptr; }

mf::Key here(const std::string& world) {
  float p[3];
  if (!party_position(p)) std::memcpy(p, g_pos, sizeof p);
  return key_for(world, p[1]);
}

void install(bool meter) {
  g_meter = meter;
  g_show = core::ini::get_bool("Game", "MapFog", true);
  if (!g_show) CORE_LOG("map_fog: not shown ([Game] MapFog=0); still recorded");
  render_attach::on_context(&on_context);
  render_attach::on_swap(nullptr, &after_swap);
  render_attach::install();
}

}  // namespace mm9r::map_fog
