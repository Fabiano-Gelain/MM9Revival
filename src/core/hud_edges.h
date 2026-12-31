#pragma once

// Widescreen HUD edge groups (F4.2, D88): pure arithmetic, tested in memory.
// The game's UI stays on its stock 800x600 canvas, shown at screen x + dx with dx = (W - 800) / 2 (F4.1b).
// The HUD's left group (party slots, gold) is shown flush with the screen's left edge (screen x = stock x) and
// its right group (NPC portraits, combat light, Wizard Eye / compass) flush with the right edge
// (screen x = stock x + 2 dx); every other HUD element stays centered (screen x = stock x + dx).
namespace core::hud_edges {

enum class Group { center = 0, left = 1, right = 2 };

constexpr int kCanvasW = 800;
// A control belongs to a side group when its rect's center lies in the outer part of the canvas: the stock left
// column ends at x 166 (gold text) and the right column starts at x 640 (hud_ui.md, ui2d session 3).
constexpr int kLeftMaxCenter = 200;
constexpr int kRightMinCenter = 600;

inline Group classify(int x, int w) {
  const int cx = x + w / 2;
  if (w <= 0) return Group::center;
  if (x >= kRightMinCenter) return Group::right;  // the compass's direction strip is 450 wide, clipped (706,27)
  if (w >= kCanvasW / 2) return Group::center;    // a panel spanning the screen
  if (cx < kLeftMaxCenter) return Group::left;
  if (cx >= kRightMinCenter) return Group::right;
  return Group::center;
}

// Nested controls (Wizard Eye, F4.2b): a HUD container with a real rect decides the group of everything drawn
// inside it (its children inherit); one without a rect (0x0: the Wizard Eye radar panel, cshell+c0198, whose frame
// (662,8) and 150 dots are its children) leaves each child to decide by its own rect.
inline bool placed(int w, int h) { return w > 0 && h > 0; }
inline bool child_decides(int placed_ancestors) { return placed_ancestors == 0; }

// Extra x added to a blit already moved by dx (the canvas offset): left -dx, right +dx, center 0.
inline int blit_extra(Group g, int dx) { return g == Group::left ? -dx : (g == Group::right ? dx : 0); }

// The canvas x a control of group g must see for a mouse at canvas x `canvas_x` (unclamped: screen x - dx), so
// that its stock rect is hit where it is shown: screen x - group offset (left 0, right 2 dx, center dx).
inline int point_for(Group g, int canvas_x, int dx) { return canvas_x - blit_extra(g, dx); }

}  // namespace core::hud_edges
