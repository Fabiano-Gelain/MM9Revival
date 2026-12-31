#pragma once

#include <cstdint>
#include <vector>

// A horizontally seamless tile from a strip of an image (F4.x loot, D366): columns [0, strip_w) of a B8G8R8A8
// image; the tile is strip_w - overlap wide, its first `overlap` columns blend the strip's tail into its head, so
// tile copies placed side by side show no seam. Every color channel is scaled by `dark` (alpha set to 255).
namespace core::seamless_strip {

inline bool build(const uint32_t* px, int w, int h, int strip_w, int overlap, float dark, std::vector<uint32_t>* out,
                  int* out_w) {
  if (!px || !out || !out_w || w <= 0 || h <= 0 || strip_w > w || overlap < 1 || strip_w <= 2 * overlap)
    return false;
  const int step = strip_w - overlap;
  out->assign(static_cast<size_t>(step) * h, 0);
  auto ch = [](uint32_t c, int s) { return static_cast<float>((c >> s) & 255); };
  for (int y = 0; y < h; ++y) {
    const uint32_t* row = px + static_cast<size_t>(y) * w;
    for (int x = 0; x < step; ++x) {
      const float wt = x < overlap ? static_cast<float>(x + 1) / (overlap + 1) : 1.0f;  // weight of the head
      const uint32_t head = row[x], tail = x < overlap ? row[step + x] : row[x];
      uint32_t v = 0xff000000u;
      for (int s = 0; s <= 16; s += 8) {
        float c = (ch(head, s) * wt + ch(tail, s) * (1.0f - wt)) * dark;
        c = c < 0 ? 0 : (c > 255 ? 255 : c);
        v |= static_cast<uint32_t>(c + 0.5f) << s;
      }
      (*out)[static_cast<size_t>(y) * step + x] = v;
    }
  }
  *out_w = step;
  return true;
}

}  // namespace core::seamless_strip
