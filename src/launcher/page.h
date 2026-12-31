#pragma once

#include <memory>
#include <string>
#include <vector>

#include "launcher/canvas.h"
#include "launcher/sheet_font.h"

// The launcher page (D472, mock v8: re/captures/f6a_launcher/launcher_mock8.py), composed at 800x600 from the
// game's own art, read from its REZ files at run time (nothing of the game is shipped).
namespace launcher {

constexpr int kPageW = 800, kPageH = 600;

struct RowView {
  std::string name, value;  // name empty = divider
};

struct View {
  std::vector<std::string> tabs;
  int tab = 0;
  std::vector<RowView> rows;
  int selected = -1;     // row with the band and "<  value  >"
  bool play_hot = false;  // pointer over Play
  bool quit_hot = false;
  bool starting = false;  // after Play, while the game comes up
  int tab_hot = -1;
  int preparing = -1;     // 0..100: shaders are being compiled, a bar in place of tabs, rows and Play (D469, D477)
  std::string link, version;
};

struct Rect {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool has(int x, int y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
};

// Where things are on the page for a view (drawing and clicks share it).
struct Layout {
  std::vector<Rect> tabs, rows;  // rows: one per view row, dividers included (empty rect)
  std::vector<int> row_y;        // text top of each row (a divider's running y)
  Rect play, quit, header;
};

class Page {
 public:
  // Reads the art from <game>\data\ART.REZ and LOCALART.REZ; false with a reason when any piece is missing.
  bool load(const std::wstring& game_dir, std::string* error);
  Layout layout(const View& v) const;
  Image draw(const View& v) const;

 private:
  Image button(int w, int h, const std::string& label, bool hot) const;
  Image title_art(float scale) const;
  Image small_text(const std::string& t) const;
  void header(Image& can) const;
  void footer(Image& can, const View& v) const;

  Image page_, divider_, mainmenu_;
  mutable Image base_;          // page + header + footer (they never change while the window is open)
  mutable std::string base_key_;
  std::unique_ptr<SheetFont> text_, light_, name_;
};

// Dark soft outline behind text on the map (mock halo()).
Image halo(const Image& im, float radius, float strength, int dx, int dy);

}  // namespace launcher
