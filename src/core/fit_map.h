#pragma once

#include <windows.h>

#include <cstdint>

// An image of game_w x game_h shown "fitted" (aspect kept, centered) in a window client of out_w x out_h,
// and the mapping of mouse coordinates between the two. The arithmetic reproduces a reference DirectDraw
// wrapper bit for bit (docs/research/input_window.md): float32 scales, offsets truncated, coordinates
// differences loaded as unsigned 32-bit values (a point left of / above the image maps to a huge value),
// results truncated toward zero. x87 code with 53-bit precision: double arithmetic gives the same results.
namespace core::fit_map {

struct Fit {
  int game_w = 0, game_h = 0;
  float sx = 1, sy = 1;  // client pixels per game pixel
  int ox = 0, oy = 0;    // image top-left in client pixels
};

inline int64_t trunc64(double v) { return static_cast<int64_t>(v); }

inline Fit fit(int out_w, int out_h, int game_w, int game_h) {
  Fit f;
  f.game_w = game_w;
  f.game_h = game_h;
  if (out_w <= 0 || out_h <= 0 || game_w <= 0 || game_h <= 0) return f;
  f.sx = static_cast<float>(out_w) / static_cast<float>(game_w);
  f.sy = static_cast<float>(out_h) / static_cast<float>(game_h);
  const float out_aspect = static_cast<float>(out_w) / static_cast<float>(out_h);
  const float game_aspect = static_cast<float>(game_w) / static_cast<float>(game_h);
  if (out_aspect > game_aspect) {  // wider: bars left and right
    f.sx = f.sy;
    f.ox = static_cast<int>(trunc64((out_w - static_cast<double>(game_w) * f.sy) * 0.5));
  } else if (out_aspect < game_aspect) {  // taller: bars top and bottom
    f.sy = f.sx;
    f.oy = static_cast<int>(trunc64((out_h - static_cast<double>(game_h) * f.sx) * 0.5));
  }
  return f;
}

// One axis client -> game: (uint32)(v - offset) / scale, truncated, low 32 bits.
inline int32_t to_game(int32_t v, int offset, float scale) {
  const uint32_t d = static_cast<uint32_t>(v - offset);
  return static_cast<int32_t>(static_cast<uint32_t>(trunc64(static_cast<double>(d) / scale)));
}

// Mouse message lParam (client coordinates, 16-bit unsigned each) -> game coordinates. The x result is
// not masked to 16 bits before the y half is or-ed in (reference behavior).
inline LPARAM map_lparam(const Fit& f, LPARAM lp) {
  const uint32_t v = static_cast<uint32_t>(lp);
  const uint32_t x = static_cast<uint32_t>(to_game(static_cast<int32_t>(v & 0xffff), f.ox, f.sx));
  const uint32_t y = static_cast<uint32_t>(to_game(static_cast<int32_t>((v >> 16) & 0xffff), f.oy, f.sy));
  return static_cast<LPARAM>((y << 16) | x);
}

// SetCursorPos from the game: the reference applies the same client -> game division to (v - offset -
// client origin) instead of the inverse; reproduced as is.
inline POINT set_cursor_target(const Fit& f, POINT game, POINT client_origin) {
  return POINT{to_game(game.x - client_origin.x, f.ox, f.sx), to_game(game.y - client_origin.y, f.oy, f.sy)};
}

// Widescreen UI canvas (F4.2): where the stock 4:3 game would see the cursor after a SetCursorPos(target) (the
// engine parks it so in mouse look; with the reference's division it lands on the first party frame, e.g. (33,125)
// on a 2560x1440 client, where the spell cursor then appears). Canvas coordinates of the stock_w x stock_h UI.
inline POINT stock_parked_point(int client_w, int client_h, int stock_w, int stock_h, POINT target, POINT origin) {
  const Fit f43 = fit(client_w, client_h, stock_w, stock_h);
  const POINT t = set_cursor_target(f43, target, origin);
  return POINT{to_game(t.x, f43.ox, f43.sx), to_game(t.y, f43.oy, f43.sy)};
}

// Cursor clip rectangle in client coordinates: [offset, game * scale + offset + 0.5).
inline RECT clip_rect(const Fit& f) {
  RECT r;
  r.left = f.ox;
  r.top = f.oy;
  r.right = static_cast<LONG>(trunc64(static_cast<double>(f.game_w) * f.sx + f.ox + 0.5));
  r.bottom = static_cast<LONG>(trunc64(static_cast<double>(f.game_h) * f.sy + f.oy + 0.5));
  return r;
}

}  // namespace core::fit_map
