#include "game/shot_meter.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/hotkey.h"
#include "core/ini.h"
#include "core/log.h"
#include "ddraw11/ddraw11.h"
#include "game/auto_load.h"
#include "game/pace_meter.h"
#include "game/render_attach.h"
#include "game/render_backend.h"
#include "game/water_mirror.h"
#include "game/window_map.h"

namespace mm9r::shot {
namespace {

// RenderStruct slots (docs/research/rendering.md; cdecl, set by d3d.ren RenderDLLSetup).
constexpr size_t kMakeScreenShot = 0xf4;
using MakeScreenShotFn = void(__cdecl*)(const char*);
MakeScreenShotFn g_shot = nullptr;

std::vector<uint32_t> g_frames;
std::vector<int> g_pick;  // [Debug] ShotPick logical x,y pairs
uint32_t g_quit_after = 0;
uint32_t g_frame = 0;
core::Hotkey g_key;
core::HotkeyEdge g_edge;
std::string g_dir, g_backend;

std::string g_pending;  // tag of a requested shot (request()), taken at the next swap

// Key probe (F4.5, ours): the frame after a ShotKey shot gets a census and a pick at the cursor (logical pixel and
// 3 neighbors 6 px left/right/up), and its 2D path counters are logged at its swap: which draws make the pixels
// around a hovered item.
bool g_probe_arm = false;  // arm at the next after_swap
bool g_probe_on = false;   // the probed frame is being drawn
ddraw11::Stats g_probe_s0 = {};

// 24-bit BMP of B8G8R8A8 rows (top-down input).
bool write_bmp(const char* path, const std::vector<uint32_t>& px, int w, int h) {
  const int row = (w * 3 + 3) & ~3;
  BITMAPFILEHEADER fh = {};
  BITMAPINFOHEADER ih = {};
  fh.bfType = 0x4d42;
  fh.bfOffBits = sizeof(fh) + sizeof(ih);
  fh.bfSize = fh.bfOffBits + static_cast<DWORD>(row) * h;
  ih.biSize = sizeof(ih);
  ih.biWidth = w;
  ih.biHeight = h;  // bottom-up
  ih.biPlanes = 1;
  ih.biBitCount = 24;
  FILE* f = std::fopen(path, "wb");
  if (!f) return false;
  std::fwrite(&fh, sizeof(fh), 1, f);
  std::fwrite(&ih, sizeof(ih), 1, f);
  std::vector<uint8_t> line(static_cast<size_t>(row), 0);
  for (int y = h - 1; y >= 0; --y) {
    const uint32_t* s = px.data() + static_cast<size_t>(y) * w;
    for (int x = 0; x < w; ++x) {
      line[x * 3] = static_cast<uint8_t>(s[x]);
      line[x * 3 + 1] = static_cast<uint8_t>(s[x] >> 8);
      line[x * 3 + 2] = static_cast<uint8_t>(s[x] >> 16);
    }
    std::fwrite(line.data(), 1, line.size(), f);
  }
  return std::fclose(f) == 0;
}

// Our renderer at a scale above 1 (F3.4a): the game's shot is the 800x600 image the CPU sees; the internal
// image is saved next to it as <name>_hi.bmp.
void take_hi(const char* path) {
  if (!render_backend::ours()) return;
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  if (!ddraw11::read_target(&px, &w, &h) || w <= 800) return;
  std::string hi = path;
  if (hi.size() > 4) hi.resize(hi.size() - 4);
  hi += "_hi.bmp";
  CORE_LOG("shot: internal image %dx%d -> %s%s", w, h, hi.c_str(), write_bmp(hi.c_str(), px, w, h) ? "" : " (write failed)");
}

// Located shot (D22): the log line carries the world and the camera of the last scene.
void take(const char* why, const char* tag) {
  if (!g_shot) return;
  char path[MAX_PATH];
  if (tag && *tag)
    std::snprintf(path, sizeof(path), "%s\\%s_%s.bmp", g_dir.c_str(), g_backend.c_str(), tag);
  else
    std::snprintf(path, sizeof(path), "%s\\%s_f%06u.bmp", g_dir.c_str(), g_backend.c_str(), g_frame);
  g_shot(path);
  take_hi(path);
  const render_attach::Camera c = render_attach::last_camera();
  CORE_LOG("shot: frame %u (%s) -> %s; world \"%s\" scenes %u cam pos (%.2f,%.2f,%.2f) rot (%.4f,%.4f,%.4f,%.4f) "
           "fov x %.2f y %.2f deg; clock client %.3f game %.3f s",
           g_frame, why, path, auto_load::world_name(), render_attach::scenes(), c.pos[0], c.pos[1], c.pos[2],
           c.rot[0], c.rot[1], c.rot[2], c.rot[3], c.fov_x * 57.29578f, c.fov_y * 57.29578f, pace::last_client_time(),
           pace::last_game_time());
  water_mirror::log_state(why);
}

void before_swap() {
  if (GetCurrentThreadId() != render_attach::render_thread()) return;
  ++g_frame;
  for (uint32_t f : g_frames)
    if (f == g_frame) take("ShotFrames", nullptr);
  if (g_probe_on) {
    g_probe_on = false;
    const ddraw11::Stats s = ddraw11::stats();
    CORE_LOG("shot: probe frame %u 2D paths: draws %llu quads2d %llu rects filtered %llu point %llu changed %llu | "
             "px filtered %llu point %llu changed %llu | ui filter %s",
             g_frame, s.draws - g_probe_s0.draws, s.draws_2d - g_probe_s0.draws_2d,
             s.rects_linear - g_probe_s0.rects_linear, s.rects_point - g_probe_s0.rects_point,
             s.rects_changed - g_probe_s0.rects_changed, s.px_linear - g_probe_s0.px_linear,
             s.px_point - g_probe_s0.px_point, s.px_changed - g_probe_s0.px_changed,
             ddraw11::ui_filter_name(ddraw11::ui_filter()));
  }
  if (g_key.vk && g_edge.pressed(core::hotkey_held(g_key))) {
    take("key", nullptr);
    g_probe_arm = render_backend::ours();
  }
  if (!g_pending.empty()) {
    take("request", g_pending.c_str());
    g_pending.clear();
  }
}

void after_swap() {
  // [Debug] ShotPick=x,y,...: the pick meter covers the frame of each ShotFrames shot (ours; no auto_load needed).
  if (!g_pick.empty())
    for (uint32_t f : g_frames)
      if (f == g_frame + 1) ddraw11::pick(g_pick.data(), static_cast<int>(g_pick.size() / 2));
  if (g_probe_arm) {
    g_probe_arm = false;
    POINT c = {};
    if (window_map::cursor_logical(&c)) {
      const int xy[8] = {c.x, c.y, c.x - 6, c.y, c.x + 6, c.y, c.x, c.y - 6};
      CORE_LOG("shot: probe frame %u at cursor logical (%ld,%ld)", g_frame + 1, c.x, c.y);
      ddraw11::census();
      ddraw11::pick(xy, 4);
      g_probe_s0 = ddraw11::stats();
      g_probe_on = true;
    } else {
      CORE_LOG("shot: probe skipped (cursor not on the image)");
    }
  }
  if (g_quit_after && g_frame >= g_quit_after) {
    CORE_LOG("shot: QuitAfterFrames=%u reached, process exits", g_quit_after);
    ExitProcess(0);
  }
}

void attached(uint8_t* rs) { g_shot = *reinterpret_cast<MakeScreenShotFn*>(rs + kMakeScreenShot); }

}  // namespace

void request(const char* tag) {
  if (tag && *tag) g_pending = tag;
}

bool internal_now(const char* tag) {
  if (g_dir.empty() || !render_backend::ours() || !tag || !*tag) return false;
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  if (!ddraw11::read_target(&px, &w, &h)) return false;
  char path[MAX_PATH];
  std::snprintf(path, sizeof(path), "%s\\%s_%s_hi.bmp", g_dir.c_str(), g_backend.c_str(), tag);
  const bool ok = write_bmp(path, px, w, h);
  CORE_LOG("shot: internal image %dx%d -> %s%s", w, h, path, ok ? "" : " (write failed)");
  return ok;
}

void install(const char* backend) {
  g_backend = backend;
  const std::string list = core::ini::get_str("Debug", "ShotFrames", "");
  for (const char* p = list.c_str(); *p;) {
    char* end = nullptr;
    const unsigned long v = std::strtoul(p, &end, 10);
    if (end == p) break;
    if (v) g_frames.push_back(static_cast<uint32_t>(v));
    p = (*end == ',') ? end + 1 : end;
  }
  g_quit_after = static_cast<uint32_t>(core::ini::get_int("Debug", "QuitAfterFrames", 0));
  if (_stricmp(backend, "ours") == 0) {
    const std::string pk = core::ini::get_str("Debug", "ShotPick", "");
    for (const char* p = pk.c_str(); *p;) {
      char* end = nullptr;
      const long v = std::strtol(p, &end, 10);
      if (end == p) break;
      g_pick.push_back(static_cast<int>(v));
      p = (*end == ',') ? end + 1 : end;
    }
    if (g_pick.size() % 2) g_pick.pop_back();
  }
  g_key = core::parse_hotkey(core::ini::get_str("Debug", "ShotKey", "Num8").c_str());
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (wchar_t* slash = wcsrchr(exe, L'\\')) *slash = 0;
  const std::wstring wdir = std::wstring(exe) + L"\\mm9revival\\shots";
  CreateDirectoryW(wdir.c_str(), nullptr);
  char dir[MAX_PATH * 2];
  WideCharToMultiByte(CP_ACP, 0, wdir.c_str(), -1, dir, sizeof(dir), nullptr, nullptr);
  g_dir = dir;
  CORE_LOG("shot: %zu scheduled frames, key %s, quit after %u frames", g_frames.size(),
           g_key.vk ? "set" : "none", g_quit_after);
  render_attach::on_attach(&attached);
  render_attach::on_swap(&before_swap, &after_swap);
  render_attach::install();
}

bool save_bmp(const char* file, const std::vector<uint32_t>& px, int w, int h) {
  if (!file || w <= 0 || h <= 0 || px.size() < static_cast<size_t>(w) * h) return false;
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (wchar_t* slash = wcsrchr(exe, L'\\')) *slash = 0;
  const std::wstring wdir = std::wstring(exe) + L"\\mm9revival\\shots";
  CreateDirectoryW(wdir.c_str(), nullptr);
  char dir[MAX_PATH * 2];
  WideCharToMultiByte(CP_ACP, 0, wdir.c_str(), -1, dir, sizeof(dir), nullptr, nullptr);
  const std::string path = std::string(dir) + "\\" + file;
  return write_bmp(path.c_str(), px, w, h);
}

}  // namespace mm9r::shot
