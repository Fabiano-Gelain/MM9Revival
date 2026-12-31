#include "launcher/page.h"

#include <algorithm>
#include <cmath>

#include "core/rez.h"

namespace launcher {

namespace {

// Mock v8 geometry (launcher_mock8.py).
constexpr int kX0 = 92, kX1 = 708;                              // row text from x0, values right-aligned to x1
constexpr int kHX0 = 53, kHY0 = 31, kHX1 = 747, kHY1 = 131;     // inside the header frame's red line
constexpr int kRow = 24, kRowsY = 216, kDividerStep = 18;
constexpr int kArrowGap = 10, kBandRight = 26;                  // selected row: arrows beside the value
constexpr int kTabY = 168, kTabGap = 40, kTabRuleY = 195;
constexpr int kPlayW = 120, kPlayH = 38, kPlayY = 160;
constexpr int kFootY = 542;
constexpr float kTabScale = 1.3f, kBigScale = 1.5f, kTitleScale = 1.15f;

// Game art: ART.REZ unless noted; the key color (cyan) is transparent.
constexpr char kText[] = "ART/FONTS/MAINTEXTE128.PCX";          // dark brown serif written on parchment
constexpr char kLight[] = "ART/FONTS/MAINTEXTLIGHT128.PCX";
constexpr char kName[] = "ART/FONTS/NAMEFONTA-128.PCX";         // illuminated capitals (character names)
constexpr char kPage[] = "ART/INTERFACESCREENS/SCROLLS/NOTEPAGEBG.PCX";
constexpr char kDivider[] = "ART/INTERFACESCREENS/SCROLLS/NOTEPAGEDIVIDER.PCX";
constexpr char kMainMenu[] = "LOCALART/INTERFACESCREENS/MAINMENU/MAINMENUBG.PCX";  // LOCALART.REZ

bool read_art(const std::wstring& archive, const char* name, Image* out, std::string* error) {
  std::vector<uint8_t> data;
  std::string err;
  if (!core::rez::read(archive.c_str(), name, &data, &err)) {
    if (error) *error = std::string(name) + ": " + err;
    return false;
  }
  std::vector<uint32_t> px;
  int w = 0, h = 0;
  if (!core::rez::decode_pcx(data.data(), data.size(), &px, &w, &h)) {
    if (error) *error = std::string(name) + ": not a PCX this program reads";
    return false;
  }
  *out = from_bgra(px, w, h);
  for (Rgba& p : out->px)
    if (p.r < 40 && p.g > 215 && p.b > 215) p.a = 0;
  return true;
}

// Name font strip: '*' has no glyph (a separator line), 26 illuminated capitals, then a..z after a separator.
std::vector<int> name_map() {
  std::vector<int> m(256, -1);
  for (int c = 33; c < 65; ++c) m[c] = c < 42 ? c - 33 : c - 34;
  for (int i = 0; i < 26; ++i) {
    m['A' + i] = 31 + i;
    m['a' + i] = 62 + i;
  }
  return m;
}

uint8_t trunc8(float v) { return static_cast<uint8_t>(std::clamp(v, 0.f, 255.f)); }

void fill(Image& can, int x, int y, int w, int h, Rgba c) { over(can, Image(w, h, c), x, y); }

}  // namespace

Image halo(const Image& im, float radius, float strength, int dx, int dy) {
  const Image g = blur_alpha(im, radius);
  Image sh(im.w, im.h);
  for (size_t i = 0; i < sh.px.size(); ++i) sh.px[i] = {20, 10, 4, static_cast<float>(trunc8(std::min(g.px[i].a * strength, 235.f)))};
  Image out(im.w + 16, im.h + 16);
  over(out, sh, 8 + dx, 8 + dy);
  over(out, sh, 8, 8);
  over(out, im, 8, 8);
  return out;
}

bool Page::load(const std::wstring& game_dir, std::string* error) {
  const std::wstring art = game_dir + L"\\data\\ART.REZ";
  const std::wstring local = game_dir + L"\\data\\LOCALART.REZ";
  Image text, light, name;
  if (!read_art(art, kText, &text, error) || !read_art(art, kLight, &light, error) ||
      !read_art(art, kName, &name, error) || !read_art(art, kPage, &page_, error) ||
      !read_art(art, kDivider, &divider_, error) || !read_art(local, kMainMenu, &mainmenu_, error))
    return false;
  if (page_.w != kPageW || page_.h != kPageH) {
    if (error) *error = std::string(kPage) + ": not 800x600";
    return false;
  }
  text_ = std::make_unique<SheetFont>(std::move(text), SheetFont::ascii_map());
  light_ = std::make_unique<SheetFont>(std::move(light), SheetFont::ascii_map());
  name_ = std::make_unique<SheetFont>(std::move(name), name_map(), 22);
  return true;
}

// A small framed panel like the page's own: dark brown line, blue-grey band, red line, darker parchment.
Image Page::button(int w, int h, const std::string& label, bool hot) const {
  Image im = crop(page_, 300, 300, 300 + w, 300 + h);
  const float k = hot ? .80f : .88f;
  for (Rgba& p : im.px) p = {static_cast<float>(trunc8(p.r * k)), static_cast<float>(trunc8(p.g * k)),
                             static_cast<float>(trunc8(p.b * k)), p.a};
  const Rgba ring[4] = {{73, 32, 16, 255}, {119, 145, 143, 255}, {119, 145, 143, 255}, {168, 88, 56, 255}};
  for (int r = 0; r < 4; ++r) {
    for (int x = r; x < w - r; ++x) im.at(x, r) = im.at(x, h - 1 - r) = ring[r];
    for (int y = r; y < h - r; ++y) im.at(r, y) = im.at(w - 1 - r, y) = ring[r];
  }
  const Image t = text_->render(label, kBigScale);
  over(im, t, (w - t.w) / 2, (h - t.h) / 2 + 1);
  return im;
}

// "Revival" in the name font, letter fill lifted to cream, cropped to its ink, with a dark halo.
Image Page::title_art(float scale) const {
  Image t = name_->render("Revival", scale);
  for (Rgba& p : t.px)
    if ((p.r + p.g + p.b) / 3 > 90) {
      p.r = trunc8(p.r * .35f + 250 * .65f);
      p.g = trunc8(p.g * .35f + 232 * .65f);
      p.b = trunc8(p.b * .35f + 190 * .65f);
    }
  int x0, y0, x1, y1;
  if (alpha_box(t, &x0, &y0, &x1, &y1)) t = crop(t, x0, y0, x1, y1);
  return halo(t, 4, 2.6f, 1, 3);
}

Image Page::small_text(const std::string& t) const { return halo(light_->render(t), 2, 2.6f, 0, 1); }

void Page::header(Image& can) const {
  // Main-menu map in the header frame, darker toward the edges.
  const int w = kHX1 - kHX0, h = kHY1 - kHY0;
  Image m = resize(crop(mainmenu_, 250, 205, 250 + 480, 205 + 480 * h / w), w, h);
  const float cx = .5f, cy = .55f, rx = .34f, ry = .9f;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const float dx = (x - cx * w) / (w * rx), dy = (y - cy * h) / (h * ry);
      const float k = 0.5f + 0.5f * std::clamp(std::sqrt(dx * dx + dy * dy), 0.f, 1.f);
      Rgba& p = m.at(x, y);
      p = {static_cast<float>(trunc8(p.r * k)), static_cast<float>(trunc8(p.g * k)),
           static_cast<float>(trunc8(p.b * k)), p.a};
    }
  paste(can, m, kHX0, kHY0);
  const Image t = title_art(kTitleScale);
  const int x = (kPageW - t.w) / 2, y = kHY1 - t.h + 2;
  over(can, t, x, y);
  const int rw = static_cast<int>(name_->advance('R') * kTitleScale);  // the illuminated capital's width
  over(can, small_text("Might and Magic IX"), x + rw + 2, y + 2);
}

void Page::footer(Image& can, const View& v) const {
  const int lw = text_->width(v.link);
  const int x = (kPageW - lw) / 2;
  over(can, text_->render(v.link, 1.f, .6f), x, kFootY);
  fill(can, x, kFootY + 15, lw, 1, {60, 34, 14, 110});
  over(can, text_->render(v.version, 1.f, .45f), kX1 - text_->width(v.version), kFootY);
}

Layout Page::layout(const View& v) const {
  Layout l;
  l.header = {0, 0, kPageW, kHY1 + 8};
  l.play = {kX1 - kPlayW + 6, kPlayY, kX1 + 6, kPlayY + kPlayH};
  // Quit at the foot, left, far from Play (D491).
  l.quit = {kX0 - 8, kFootY - 6, kX0 + text_->width("Quit") + 8, kFootY + 20};
  int x = kX0;
  for (const std::string& t : v.tabs) {
    const int w = text_->width(t, kTabScale);
    l.tabs.push_back({x - 8, kPlayY + 4, x + w + 8, kTabRuleY + 6});
    x += w + kTabGap;
  }
  int y = kRowsY;
  for (const RowView& r : v.rows) {
    l.row_y.push_back(y);
    if (r.name.empty()) {
      l.rows.push_back({});
      y += kDividerStep;
      continue;
    }
    l.rows.push_back({kX0 - 10, y - 5, kX1 + kBandRight, y - 5 + kRow - 4});
    y += kRow;
  }
  return l;
}

Image Page::draw(const View& v) const {
  const std::string key = v.link + '\n' + v.version;
  if (base_.empty() || base_key_ != key) {
    base_ = page_;
    header(base_);
    footer(base_, v);
    base_key_ = key;
  }
  Image can = base_;
  const Layout l = layout(v);
  over(can, text_->render("Quit", 1.f, v.quit_hot ? .9f : .55f), kX0, kFootY);
  if (v.preparing >= 0) {
    const std::string t = "Preparing shaders...", p = std::to_string(v.preparing) + "%";
    over(can, text_->render(t, kTabScale), (kPageW - text_->width(t, kTabScale)) / 2, 250);
    const int w = 420, x = (kPageW - w) / 2, y = 310;
    fill(can, x, y, w, 14, {60, 34, 14, 255});
    fill(can, x + 2, y + 2, w - 4, 10, {196, 160, 110, 255});
    fill(can, x + 2, y + 2, (w - 4) * v.preparing / 100, 10, {110, 52, 22, 255});
    over(can, text_->render(p, 1.f, .7f), (kPageW - text_->width(p)) / 2, 336);
    return can;
  }
  over(can, button(kPlayW, kPlayH, v.starting ? "Starting" : "Play", v.play_hot && !v.starting), l.play.x0, l.play.y0);
  for (size_t i = 0; i < v.tabs.size(); ++i) {
    const int x = l.tabs[i].x0 + 8;
    const bool on = static_cast<int>(i) == v.tab;
    const float a = on ? 1.f : (static_cast<int>(i) == v.tab_hot ? .7f : .42f);
    over(can, text_->render(v.tabs[i], kTabScale, a), x, kTabY);
    if (on) over(can, resize(divider_, text_->width(v.tabs[i], kTabScale) + 16, 4), x - 8, kTabRuleY);
  }
  for (size_t i = 0; i < v.rows.size(); ++i) {
    const RowView& r = v.rows[i];
    if (r.name.empty()) {
      Image d = resize(divider_, kX1 - kX0, 4);
      for (Rgba& p : d.px) p.a = trunc8(p.a * .55f);
      over(can, d, kX0, l.row_y[i] + 6);
      continue;
    }
    const int y = l.row_y[i];
    const bool sel = static_cast<int>(i) == v.selected;
    if (sel) fill(can, kX0 - 10, y - 5, kX1 - kX0 + 10 + kBandRight, kRow - 4, {90, 50, 20, 38});
    over(can, text_->render(r.name), kX0, y);
    // The value never moves; the selected row adds arrows on both sides of it (user: no shift when selected).
    const int vx = kX1 - text_->width(r.value);
    over(can, text_->render(r.value), vx, y);
    if (sel) {
      over(can, text_->render("<"), vx - kArrowGap - text_->width("<"), y);
      over(can, text_->render(">"), kX1 + kArrowGap, y);
    }
  }
  return can;
}

}  // namespace launcher
