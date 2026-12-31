#pragma once

#include <cstdint>
#include <vector>

// Straight-alpha RGBA float image and the few operations a software-composed page needs (crop, high-quality
// resize, Gaussian blur, "over" compositing). Generic: knows no game. Channel values are 0..255.
namespace launcher {

struct Rgba {
  float r = 0, g = 0, b = 0, a = 0;
};

struct Image {
  int w = 0, h = 0;
  std::vector<Rgba> px;

  Image() = default;
  Image(int width, int height, Rgba fill = {});
  Rgba& at(int x, int y) { return px[static_cast<size_t>(y) * w + x]; }
  const Rgba& at(int x, int y) const { return px[static_cast<size_t>(y) * w + x]; }
  bool empty() const { return w <= 0 || h <= 0; }
};

// From B8G8R8A8 rows (core::rez decoders).
Image from_bgra(const std::vector<uint32_t>& bgra, int w, int h);
// To B8G8R8A8 rows, alpha dropped to 255 (a finished page).
std::vector<uint32_t> to_bgra(const Image& im);

// Pixels outside the image are left out (empty result for an empty overlap).
Image crop(const Image& im, int x0, int y0, int x1, int y1);
// Lanczos-3 resample of premultiplied color (the PIL LANCZOS rule: support grows with the shrink factor).
Image resize(const Image& im, int w, int h);
// Gaussian blur of the alpha channel only (sigma = radius), returned as a single-channel image in .a.
Image blur_alpha(const Image& im, float radius);
// Composites src over dst at (x, y), clipped to dst (straight alpha "over").
void over(Image& dst, const Image& src, int x, int y);
// Replaces dst pixels with src at (x, y), clipped.
void paste(Image& dst, const Image& src, int x, int y);
// Multiplies alpha by k.
void fade(Image& im, float k);
// Smallest rectangle holding every pixel with alpha > 0; false if none.
bool alpha_box(const Image& im, int* x0, int* y0, int* x1, int* y1);

}  // namespace launcher
