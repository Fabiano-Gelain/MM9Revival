#include "game/side_art.h"

#include <windows.h>

#include <cstdlib>
#include <string>
#include <vector>

#include "core/ini.h"
#include "core/log.h"
#include "core/rez.h"
#include "core/seamless_strip.h"
#include "ddraw11/ddraw11.h"
#include "game/auto_load.h"
#include "game/render_attach.h"

namespace mm9r::side_art {
namespace {

constexpr int kUiW = 800, kUiH = 600;
// The parchment (D91): the note-page background's plain area inside its frame (ART.REZ, 800x600, 8-bit PCX);
// the crop was picked on the offline mockups (F4.3 sideart v2-v6).
constexpr char kArchive[] = "\\data\\ART.REZ";
constexpr char kImage[] = "ART/INTERFACESCREENS/SCROLLS/NOTEPAGEBG.PCX";
constexpr RECT kCrop = {60, 160, 740, 560};
constexpr uint32_t kRuleRgb = 0x5d4d3a;  // light brown (93, 77, 58): x2.2 = 0.80 0.66 0.50 (D149)
// Loot screen wood (D366): the wooden table left of the party-order page (plain planks in columns 0-135 on every
// row), made seamless over 40 columns and darkened; picked on the offline mockups (F4.x loot mock_wood2).
constexpr char kWoodImage[] = "ART/INTERFACESCREENS/FORMATION/PARTYORDERBG.PCX";
constexpr int kWoodStrip = 136, kWoodOverlap = 40;

bool g_meter = false;
bool g_ready = false;  // texture loaded and panels set
int g_dx = 0;
ddraw11::SidePanels g_panels;
// Art is drawn when the full-screen background is blitted (the start of the screen's frame), so the screen's
// own 2D (controls, mouse cursor) lands on top of it, and every present path shows it.
// Menu backgrounds (0x10033370 via +333e6, blit flags 1) are drawn every frame: their art is cleared after each
// present. The loading screen (0x10034cf0 via +34d1b, flags 0 = opaque) draws its background once, then only the
// boat, and the load presents it through another path while the world loads (F4.3: 597 presents for 567 swaps;
// art seen ~1 s): its art is kept until a 3D scene starts or a movie screen is current (D93).
bool g_bg = false;    // art drawn this frame for a full-screen background
bool g_hold = false;  // art kept in the target (loading screen)
bool g_on = false;    // the last frame had art
uint32_t g_frame = 0, g_frames_on = 0, g_frames_off = 0, g_switches = 0, g_fail = 0, g_lines = 0;
uint32_t g_end_scene = 0, g_end_movie = 0;
// The loot screen's background is a photo of the screen taken when it opens (cshell 0x1002cf44): in widescreen
// its transparent pixels showed a 3D image that was not the world (user shot, F4.x loot). The wood goes under it.
bool g_wood = false;     // wood loaded
bool g_wood_bg = false;  // wood drawn this frame
bool g_wood_on = false;  // the last frame had wood
uint32_t g_wood_frames = 0, g_wood_fail = 0, g_photo_skipped = 0;
bool g_skip_next = false;  // the blit on_blit just saw is the loot photo: not drawn

bool skip_blit(render_attach::BlitRequest*) {
  if (!g_skip_next) return false;
  g_skip_next = false;
  ++g_photo_skipped;
  return true;
}
constexpr uint32_t kMaxLines = 300;

float ini_float(const char* key, float def, float lo, float hi) {
  const std::string s = core::ini::get_str("Render", key, "");
  if (s.empty()) return def;
  const float v = static_cast<float>(std::atof(s.c_str()));
  return (v >= lo && v <= hi) ? v : def;
}

void on_blit(render_attach::BlitRequest* r, bool) {
  if (!g_ready || g_dx <= 0 || !r || !r->dst) return;
  const render_attach::LTRect& d = *r->dst;
  if (d.t != 0 || d.b - d.t != kUiH || d.r - d.l != kUiW) return;
  const bool opaque = (r->f04 & 1) == 0;
  // The loot photo is opaque where it shows the wrong 3D (F4.x loot: wood drawn under it 1428 frames, never seen):
  // the wood replaces the photo, which is not drawn (skip_blit).
  if (g_wood && auto_load::loot_screen_current()) {
    if (ddraw11::draw_side_fill()) g_wood_bg = g_skip_next = true;
    else ++g_wood_fail;
  }
  if (!ddraw11::draw_side_panels(opaque)) {
    ++g_fail;
    return;
  }
  g_bg = true;
  g_hold = opaque;
}

// Called before the renderer draws the scene: the kept art goes, the 3D fills the whole wide screen.
void on_scene(uint8_t*) {
  if (!g_hold) return;
  g_hold = false;
  ++g_end_scene;
  ddraw11::clear_side_panels();
}

void first_before_swap() {
  if (GetCurrentThreadId() != render_attach::render_thread()) return;
  ++g_frame;
  if (g_hold && auto_load::movie_screen_current()) {
    g_hold = false;
    ++g_end_movie;
    ddraw11::clear_side_panels();
  }
  const bool drawn = g_bg || g_hold;
  const bool held = !g_bg && g_hold;
  g_bg = false;
  if (g_wood_bg) ++g_wood_frames;
  if (g_wood_bg != g_wood_on) {
    if (g_meter && g_lines < kMaxLines) {
      ++g_lines;
      CORE_LOG("side: loot wood %s at frame %u", g_wood_bg ? "on" : "off", g_frame);
    }
    g_wood_on = g_wood_bg;
  }
  g_wood_bg = false;
  drawn ? ++g_frames_on : ++g_frames_off;
  if (drawn != g_on) {
    ++g_switches;
    if (g_meter && g_lines < kMaxLines) {
      ++g_lines;
      CORE_LOG("side: %s at frame %u", drawn ? (held ? "on (kept: loading screen)" : "on (full-screen background)")
                                             : "off",
               g_frame);
    }
    g_on = drawn;
  }
}

// An image of the game's ART.REZ decoded to B8G8R8A8; logs why not.
bool read_art(const char* image, std::vector<uint32_t>* px, int* w, int* h) {
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring dir = exe;
  dir.resize(dir.find_last_of(L"\\/") == std::wstring::npos ? 0 : dir.find_last_of(L"\\/"));
  const std::wstring archive = dir + std::wstring(kArchive, kArchive + sizeof(kArchive) - 1);
  std::vector<uint8_t> data;
  std::string err;
  if (!core::rez::read(archive.c_str(), image, &data, &err)) {
    CORE_LOG("side: %s: %s", image, err.c_str());
    return false;
  }
  if (!core::rez::decode_pcx(data.data(), data.size(), px, w, h)) {
    CORE_LOG("side: %s: not a PCX we read", image);
    return false;
  }
  return true;
}

// Loot screen wood (D366): [Render] LootWood=0 leaves the loot background as the game draws it.
void load_wood() {
  if (core::ini::get_int("Render", "LootWood", 1) == 0) {
    CORE_LOG("side: loot wood off ([Render] LootWood=0)");
    return;
  }
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  if (!read_art(kWoodImage, &px, &w, &h)) return;
  const float dark = ini_float("LootWoodDark", 0.80f, 0.0f, 1.0f);
  if (h != kUiH || !core::seamless_strip::build(px.data(), w, h, kWoodStrip, kWoodOverlap, dark, &g_panels.fill,
                                                &g_panels.fill_w)) {
    CORE_LOG("side: loot wood off (%s %dx%d, need %d rows)", kWoodImage, w, h, kUiH);
    g_panels.fill.clear();
    return;
  }
  g_panels.fill_h = h;
  g_wood = true;
  CORE_LOG("side: loot wood %s columns 0-%d, seamless over %d, tile %dx%d, dark %.2f (D366)", kWoodImage,
           kWoodStrip - 1, kWoodOverlap, g_panels.fill_w, g_panels.fill_h, dark);
}

bool load_texture() {
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  if (!read_art(kImage, &px, &w, &h)) {
    CORE_LOG("side: off (no parchment)");
    return false;
  }
  if (w < kCrop.right || h < kCrop.bottom) {
    CORE_LOG("side: off (%s: not a %dx%d-or-larger PCX we read, got %dx%d)", kImage, kCrop.right, kCrop.bottom, w, h);
    return false;
  }
  g_panels.tex_w = kCrop.right - kCrop.left;
  g_panels.tex_h = kCrop.bottom - kCrop.top;
  g_panels.tex.resize(static_cast<size_t>(g_panels.tex_w) * g_panels.tex_h);
  for (int y = 0; y < g_panels.tex_h; ++y)
    for (int x = 0; x < g_panels.tex_w; ++x)
      g_panels.tex[static_cast<size_t>(y) * g_panels.tex_w + x] =
          px[static_cast<size_t>(y + kCrop.top) * w + x + kCrop.left];
  CORE_LOG("side: parchment %s %dx%d, crop (%ld,%ld)-(%ld,%ld) = %dx%d", kImage, w, h, kCrop.left, kCrop.top,
           kCrop.right, kCrop.bottom, g_panels.tex_w, g_panels.tex_h);
  return true;
}

}  // namespace

void install(bool meter) {
  g_meter = meter;
  if (core::ini::get_int("Render", "SideArt", 1) == 0) {
    CORE_LOG("side: off ([Render] SideArt=0): black sides in menus");
    return;
  }
  if (!load_texture()) return;
  g_panels.edge_dark = ini_float("SideEdge", 0.72f, 0.0f, 1.0f);
  g_panels.shadow = ini_float("SideShadow", 0.45f, 0.0f, 1.0f);
  g_panels.shadow_px = 25.0f;
  g_panels.rule_rgb = kRuleRgb;
  g_panels.rule_alpha = ini_float("SideRuleAlpha", 1.0f, 0.0f, 1.0f);  // solid (D147)
  g_panels.rule_px = 0.835f;  // half the D91 width (D147)
  load_wood();
  g_ready = true;
  CORE_LOG("side: on: edge %.2f shadow %.2f over %.0f px, rule %06x alpha %.2f %.2f px (D91)", g_panels.edge_dark,
           g_panels.shadow, g_panels.shadow_px, g_panels.rule_rgb, g_panels.rule_alpha, g_panels.rule_px);
  render_attach::on_blit(&on_blit);
  if (g_wood) render_attach::set_blit_skip(&skip_blit);
  render_attach::on_scene(&on_scene);
  render_attach::on_swap_first(&first_before_swap);
}

void set_dx(int dx) {
  g_dx = dx;
  if (!g_ready) return;
  g_panels.x0 = dx;
  g_panels.x1 = dx + kUiW;
  ddraw11::set_side_panels(g_panels);
}

void finish() {
  if (!g_ready) return;
  CORE_LOG("side totals: %u frames with art, %u without, %u switches, %u draws failed; kept art ended by a 3D scene "
           "%u, by a movie %u", g_frames_on, g_frames_off, g_switches, g_fail, g_end_scene, g_end_movie);
  if (g_wood)
    CORE_LOG("side totals: loot wood %u frames, %u draws failed, %u photo blits not drawn", g_wood_frames, g_wood_fail,
             g_photo_skipped);
}

}  // namespace mm9r::side_art
