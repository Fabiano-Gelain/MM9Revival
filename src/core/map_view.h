#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// Zoomable view of a map image in a fixed window (G2b1, D424, D427). Generic: knows no game.
// Image pixels are continuous coordinates (0..w, 0..h); window pixels are the UI's logical pixels, 0..view_w/h.
namespace core::map_view {

constexpr float kMaxZoom = 3.0f;
constexpr float kWheelStep = 1.25f;  // zoom factor of one wheel notch or button click

struct Rect {
  float x = 0, y = 0, w = 0, h = 0;
};

struct View {
  float view_w = 0, view_h = 0;  // window
  float img_w = 0, img_h = 0;    // image
  float zoom = 1;                // window pixels per image pixel
  float cx = 0, cy = 0;          // image point at the window's center
  float target = 1;              // zoom being eased to; (ax, ay) = the window point that stays still meanwhile
  float ax = 0, ay = 0;
};

// Smallest zoom: the whole image fits the window (never above 1, the stock size).
inline float min_zoom(const View& v) {
  if (v.img_w <= 0 || v.img_h <= 0) return 1;
  return std::min(1.0f, std::min(v.view_w / v.img_w, v.view_h / v.img_h));
}
inline float clamp_zoom(const View& v, float z) { return std::clamp(z, min_zoom(v), kMaxZoom); }

// An axis larger than the window never shows past the image's edge; a smaller one stays centered.
inline float clamp_axis(float c, float view, float img, float zoom) {
  const float half = view / zoom / 2;
  return 2 * half >= img ? img / 2 : std::clamp(c, half, img - half);
}
inline void clamp_view(View& v) {
  v.zoom = clamp_zoom(v, v.zoom);
  v.cx = clamp_axis(v.cx, v.view_w, v.img_w, v.zoom);
  v.cy = clamp_axis(v.cy, v.view_h, v.img_h, v.zoom);
}

inline float to_view_x(const View& v, float ix) { return (ix - v.cx) * v.zoom + v.view_w / 2; }
inline float to_view_y(const View& v, float iy) { return (iy - v.cy) * v.zoom + v.view_h / 2; }
inline float to_image_x(const View& v, float x) { return (x - v.view_w / 2) / v.zoom + v.cx; }
inline float to_image_y(const View& v, float y) { return (y - v.view_h / 2) / v.zoom + v.cy; }

// Opens centered on image point (ix, iy).
inline View open(float view_w, float view_h, float img_w, float img_h, float ix, float iy, float zoom) {
  View v;
  v.view_w = view_w, v.view_h = view_h, v.img_w = img_w, v.img_h = img_h;
  v.zoom = zoom, v.cx = ix, v.cy = iy;
  clamp_view(v);
  v.target = v.zoom;
  v.ax = view_w / 2, v.ay = view_h / 2;
  return v;
}

// Zoom at once, keeping the image point under window point (x, y) where it is (until an edge clamps).
inline void zoom_now(View& v, float zoom, float x, float y) {
  const float ix = to_image_x(v, x), iy = to_image_y(v, y);
  v.zoom = clamp_zoom(v, zoom);
  v.cx = ix - (x - v.view_w / 2) / v.zoom;
  v.cy = iy - (y - v.view_h / 2) / v.zoom;
  clamp_view(v);
}
// Asks for a zoom; step() eases to it around (x, y).
inline void zoom_to(View& v, float zoom, float x, float y) {
  v.target = clamp_zoom(v, zoom);
  v.ax = x, v.ay = y;
}
inline void step(View& v, float seconds) {
  if (v.target == v.zoom) return;
  // In log space, so zooming in and out look alike; 60 ms time constant.
  const float k = 1 - std::exp(-std::max(seconds, 0.0f) / 0.06f);
  const float d = std::log(v.target / v.zoom);
  zoom_now(v, std::fabs(d) < 0.002f ? v.target : v.zoom * std::exp(d * k), v.ax, v.ay);
}
// The image follows the mouse: dx, dy window pixels.
inline void drag(View& v, float dx, float dy) {
  v.cx -= dx / v.zoom;
  v.cy -= dy / v.zoom;
  clamp_view(v);
}

// Slider 0..1 <-> zoom, logarithmic (equal travel = equal factor).
inline float slider_of(const View& v, float zoom) {
  const float lo = min_zoom(v);
  return std::clamp(std::log(zoom / lo) / std::log(kMaxZoom / lo), 0.0f, 1.0f);
}
inline float zoom_of(const View& v, float slider) {
  const float lo = min_zoom(v);
  return lo * std::pow(kMaxZoom / lo, std::clamp(slider, 0.0f, 1.0f));
}

// What to draw: src = image pixels shown, dst = where in the window (smaller than it when the image is).
inline void visible(const View& v, Rect* src, Rect* dst) {
  const float l = std::max(0.0f, to_image_x(v, 0)), t = std::max(0.0f, to_image_y(v, 0));
  const float r = std::min(v.img_w, to_image_x(v, v.view_w)), b = std::min(v.img_h, to_image_y(v, v.view_h));
  *src = Rect{l, t, r - l, b - t};
  *dst = Rect{to_view_x(v, l), to_view_y(v, t), (r - l) * v.zoom, (b - t) * v.zoom};
}

// World point -> image pixel. box = min x, max x, min z, max z as integers; abs(min) is used whatever its sign (the
// images were drawn for that); flipped = the image is turned half a turn.
inline void world_to_image(const int32_t box[4], int w, int h, bool flipped, float x, float z, int* px, int* py) {
  const int ax = std::abs(box[0]), az = std::abs(box[2]);
  const double dx = static_cast<double>(ax) + box[1], dz = static_cast<double>(az) + box[3];
  const int a = dx != 0 ? static_cast<int>((x + ax) * (w / dx)) : 0;
  const int b = dz != 0 ? static_cast<int>((z + az) * (h / dz)) : 0;
  *px = flipped ? w - a : a;
  *py = flipped ? b : h - b;
}

// ---- Art made by us, B8G8R8A8, one pixel per logical pixel ----

// Night sky (used when the game's own star texture cannot be read): dark blue with faint clouds and stars of three tints. Same image every time.
inline std::vector<uint32_t> night_sky(int w, int h) {
  uint32_t s = 0x9e3779b9u;
  auto rnd = [&s] {
    s ^= s << 13, s ^= s >> 17, s ^= s << 5;
    return static_cast<float>(s >> 8) / 16777216.0f;
  };
  std::vector<float> n(static_cast<size_t>(w) * h, 0.0f);
  const int cells[3] = {90, 45, 22};
  const float amp[3] = {1.0f, 0.6f, 0.35f};
  for (int o = 0; o < 3; ++o) {
    const int c = cells[o], gw = w / c + 2, gh = h / c + 2;
    std::vector<float> g(static_cast<size_t>(gw) * gh);
    for (float& f : g) f = rnd() - 0.5f;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) {
        float u = static_cast<float>(x % c) / c, v = static_cast<float>(y % c) / c;
        u = u * u * (3 - 2 * u), v = v * v * (3 - 2 * v);
        const float* p = &g[static_cast<size_t>(y / c) * gw + x / c];
        n[static_cast<size_t>(y) * w + x] +=
            amp[o] * ((p[0] * (1 - u) + p[1] * u) * (1 - v) + (p[gw] * (1 - u) + p[gw + 1] * u) * v);
      }
  }
  auto rgb = [](float r, float g, float b) {
    auto c = [](float f) { return static_cast<uint32_t>(std::clamp(f, 0.0f, 255.0f)); };
    return 0xff000000u | c(r) << 16 | c(g) << 8 | c(b);
  };
  std::vector<uint32_t> px(n.size());
  for (size_t i = 0; i < n.size(); ++i) {
    const float f = std::clamp(n[i], 0.0f, 1.0f);
    px[i] = rgb(7 + 16 * f, 9 + 14 * f, 26 + 44 * f);
  }
  const float tint[3][3] = {{255, 255, 255}, {190, 210, 255}, {255, 230, 190}};
  for (int k = w * h / 520; k > 0; --k) {
    const int x = static_cast<int>(rnd() * w), y = static_cast<int>(rnd() * h);
    const float* t = tint[static_cast<int>(rnd() * 3) % 3];
    const float r = rnd(), b = 0.3f + 0.7f * r * r * r;
    px[static_cast<size_t>(y) * w + x] = rgb(t[0] * b, t[1] * b, t[2] * b);
  }
  return px;
}

// A w x h sky from a square star texture (n x n), one texture pixel per pixel, opaque: each tile turned or mirrored
// another way, so the repeat does not show.
inline std::vector<uint32_t> tile_sky(const std::vector<uint32_t>& t, int n, int w, int h) {
  std::vector<uint32_t> px(static_cast<size_t>(w) * h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      const int way = (x / n + y / n * 3) & 7;
      int u = x % n, v = y % n;
      if (way & 1) u = n - 1 - u;
      if (way & 2) v = n - 1 - v;
      if (way & 4) std::swap(u, v);
      px[static_cast<size_t>(y) * w + x] = t[static_cast<size_t>(v) * n + u] | 0xff000000u;
    }
  return px;
}

// Party arrow: a notched arrowhead turned `deg` counterclockwise from up, `light` on one half and `dark` on the other,
// `line` as a 1-pixel outline; size x size pixels, edges smoothed through alpha.
inline std::vector<uint32_t> arrow(int size, float deg, uint32_t light, uint32_t dark, uint32_t line) {
  constexpr int kSub = 8;
  const float a = deg * 3.14159265f / 180, ca = std::cos(a), sa = std::sin(a);
  const float r = size / 2.0f - 1.0f;
  // Right half in arrow space (y up): tip, back corner, notch; the left half is its mirror.
  const float tx = 0, ty = r, bx = 0.72f * r, by = -0.80f * r, nx = 0, ny = -0.40f * r;
  auto edge = [](float px, float py, float x0, float y0, float x1, float y1) {  // signed distance, negative inside
    const float dx = x1 - x0, dy = y1 - y0;
    return ((px - x0) * dy - (py - y0) * dx) / std::sqrt(dx * dx + dy * dy);
  };
  std::vector<uint32_t> px(static_cast<size_t>(size) * size, 0);
  for (int y = 0; y < size; ++y)
    for (int x = 0; x < size; ++x) {
      int cover = 0, sum[3] = {};
      for (int j = 0; j < kSub; ++j)
        for (int i = 0; i < kSub; ++i) {
          const float sx = x + (i + 0.5f) / kSub - size / 2.0f, sy = size / 2.0f - (y + (j + 0.5f) / kSub);
          const float ux = sx * ca + sy * sa, uy = -sx * sa + sy * ca;  // into arrow space
          const float m = std::fabs(ux);
          const float d = std::max(edge(m, uy, bx, by, tx, ty), edge(m, uy, nx, ny, bx, by));
          if (d > 0) continue;
          const uint32_t c = d > -1.0f ? line : (ux < 0 ? light : dark);
          ++cover;
          sum[0] += (c >> 16) & 255, sum[1] += (c >> 8) & 255, sum[2] += c & 255;
        }
      if (cover)
        px[static_cast<size_t>(y) * size + x] = static_cast<uint32_t>(cover * 255 / (kSub * kSub)) << 24 |
                                                static_cast<uint32_t>(sum[0] / cover) << 16 |
                                                static_cast<uint32_t>(sum[1] / cover) << 8 |
                                                static_cast<uint32_t>(sum[2] / cover);
    }
  return px;
}

}  // namespace core::map_view
