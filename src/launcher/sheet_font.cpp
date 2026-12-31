#include "launcher/sheet_font.h"

#include <algorithm>

namespace launcher {

SheetFont::SheetFont(Image sheet, std::vector<int> map, int space, int gap)
    : sheet_(std::move(sheet)), map_(std::move(map)), space_(space), gap_(gap) {
  bool prev = false;
  int start = 0;
  for (int x = 0; x <= sheet_.w; ++x) {
    bool ink = false;
    if (x < sheet_.w) {
      bool any = false, all = true;
      for (int y = 0; y < sheet_.h; ++y) {
        const bool on = sheet_.at(x, y).a > 0;
        any |= on;
        all &= on;
      }
      ink = any && !all;
    }
    if (ink && !prev) start = x;
    if (!ink && prev) runs_.emplace_back(start, x);
    prev = ink;
  }
  if (space_ <= 0) {  // two thirds of an 'n', at least 4
    const int n = glyph('n');
    space_ = n >= 0 ? std::max(4, (runs_[n].second - runs_[n].first) * 2 / 3) : 4;
  }
}

std::vector<int> SheetFont::ascii_map() {
  std::vector<int> m(256, -1);
  for (int c = 33; c <= 126; ++c) m[c] = c - 33;
  return m;
}

int SheetFont::glyph(char c) const {
  const int i = map_[static_cast<unsigned char>(c)];
  return c != ' ' && i >= 0 && i < glyphs() ? i : -1;
}

int SheetFont::advance(char c) const {
  const int g = glyph(c);
  return g < 0 ? space_ : runs_[g].second - runs_[g].first + gap_;
}

int SheetFont::width(const std::string& text, float scale) const {
  int sum = 0;
  for (char c : text) sum += advance(c);
  return static_cast<int>(sum * scale);
}

Image SheetFont::render(const std::string& text, float scale, float alpha) const {
  Image im(width(text) + 2, sheet_.h);
  int x = 0;
  for (char c : text) {
    const int g = glyph(c);
    if (g >= 0) over(im, crop(sheet_, runs_[g].first, 0, runs_[g].second, sheet_.h), x, 0);
    x += advance(c);
  }
  if (scale != 1.0f) im = resize(im, static_cast<int>(im.w * scale), static_cast<int>(im.h * scale));
  if (alpha != 1.0f) fade(im, alpha);
  return im;
}

}  // namespace launcher
