#pragma once

#include <string>
#include <utility>
#include <vector>

#include "launcher/canvas.h"

// A bitmap font drawn as one strip: each glyph is a run of columns that hold ink (a column that is fully opaque is
// a separator, not ink). Glyph i of the strip stands for a character through `map`. Generic: knows no game.
namespace launcher {

class SheetFont {
 public:
  // map[c] = glyph index of character c, -1 = none (drawn as a space).
  SheetFont(Image sheet, std::vector<int> map, int space = 0, int gap = 1);
  // Strip of printable ASCII '!'..'~' in order.
  static std::vector<int> ascii_map();

  int glyphs() const { return static_cast<int>(runs_.size()); }
  std::pair<int, int> run(int glyph) const { return runs_[glyph]; }
  int height() const { return sheet_.h; }
  // Advance in sheet pixels.
  int advance(char c) const;
  // Width at a scale, as drawn by draw() (int of the scaled sum).
  int width(const std::string& text, float scale = 1.0f) const;
  // The text at a scale (Lanczos when scale != 1), alpha times `alpha`.
  Image render(const std::string& text, float scale = 1.0f, float alpha = 1.0f) const;

 private:
  int glyph(char c) const;
  Image sheet_;
  std::vector<int> map_;
  std::vector<std::pair<int, int>> runs_;
  int space_, gap_;
};

}  // namespace launcher
