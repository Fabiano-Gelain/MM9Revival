#include "launcher/canvas.h"

#include <algorithm>
#include <cmath>

namespace launcher {

Image::Image(int width, int height, Rgba fill) : w(width), h(height), px(static_cast<size_t>(width) * height, fill) {}

Image from_bgra(const std::vector<uint32_t>& bgra, int w, int h) {
  Image im(w, h);
  for (size_t i = 0; i < im.px.size() && i < bgra.size(); ++i) {
    const uint32_t v = bgra[i];
    im.px[i] = {static_cast<float>((v >> 16) & 0xff), static_cast<float>((v >> 8) & 0xff),
                static_cast<float>(v & 0xff), static_cast<float>(v >> 24)};
  }
  return im;
}

static uint32_t byte(float v) {
  return static_cast<uint32_t>(std::clamp(std::lround(v), 0L, 255L));
}

std::vector<uint32_t> to_bgra(const Image& im) {
  std::vector<uint32_t> out(im.px.size());
  for (size_t i = 0; i < out.size(); ++i) {
    const Rgba& p = im.px[i];
    out[i] = 0xff000000u | (byte(p.r) << 16) | (byte(p.g) << 8) | byte(p.b);
  }
  return out;
}

Image crop(const Image& im, int x0, int y0, int x1, int y1) {
  x0 = std::max(x0, 0);
  y0 = std::max(y0, 0);
  x1 = std::min(x1, im.w);
  y1 = std::min(y1, im.h);
  if (x1 <= x0 || y1 <= y0) return {};
  Image out(x1 - x0, y1 - y0);
  for (int y = y0; y < y1; ++y)
    std::copy(&im.at(x0, y), &im.at(x0, y) + out.w, &out.at(0, y - y0));
  return out;
}

namespace {

double lanczos(double x) {
  if (x == 0) return 1;
  if (x <= -3 || x >= 3) return 0;
  const double px = 3.14159265358979323846 * x;
  return 3 * std::sin(px) * std::sin(px / 3) / (px * px);
}

struct Taps {
  std::vector<int> first, count;
  std::vector<double> w;  // count[i] weights from first[i], packed at i * stride
  int stride = 0;
};

// Weights for one axis, as PIL precomputes them (center at (i + 0.5) * scale, filter widened when shrinking).
Taps taps(int in, int out) {
  Taps t;
  const double scale = static_cast<double>(in) / out;
  const double fs = std::max(scale, 1.0);
  const double support = 3 * fs;
  t.stride = static_cast<int>(std::ceil(support)) * 2 + 1;
  t.first.resize(out);
  t.count.resize(out);
  t.w.assign(static_cast<size_t>(out) * t.stride, 0);
  for (int i = 0; i < out; ++i) {
    const double c = (i + 0.5) * scale;
    int a = static_cast<int>(c - support + 0.5);
    int b = static_cast<int>(c + support + 0.5);
    a = std::max(a, 0);
    b = std::min(b, in);
    b = std::min(b, a + t.stride);
    double sum = 0;
    for (int j = a; j < b; ++j) {
      const double k = lanczos((j - c + 0.5) / fs);
      t.w[static_cast<size_t>(i) * t.stride + (j - a)] = k;
      sum += k;
    }
    if (sum != 0)
      for (int j = a; j < b; ++j) t.w[static_cast<size_t>(i) * t.stride + (j - a)] /= sum;
    t.first[i] = a;
    t.count[i] = b - a;
  }
  return t;
}

}  // namespace

Image resize(const Image& im, int w, int h) {
  if (im.empty() || w <= 0 || h <= 0) return {};
  // Premultiplied, horizontal pass then vertical (PIL converts RGBA to RGBa and back).
  std::vector<double> pm(im.px.size() * 4);
  for (size_t i = 0; i < im.px.size(); ++i) {
    const Rgba& p = im.px[i];
    const double a = p.a / 255.0;
    pm[i * 4 + 0] = p.r * a;
    pm[i * 4 + 1] = p.g * a;
    pm[i * 4 + 2] = p.b * a;
    pm[i * 4 + 3] = p.a;
  }
  const Taps tx = taps(im.w, w), ty = taps(im.h, h);
  std::vector<double> mid(static_cast<size_t>(w) * im.h * 4, 0);
  for (int y = 0; y < im.h; ++y)
    for (int x = 0; x < w; ++x) {
      double acc[4] = {};
      const double* wt = &tx.w[static_cast<size_t>(x) * tx.stride];
      for (int k = 0; k < tx.count[x]; ++k) {
        const double* s = &pm[(static_cast<size_t>(y) * im.w + tx.first[x] + k) * 4];
        for (int c = 0; c < 4; ++c) acc[c] += s[c] * wt[k];
      }
      // PIL rounds and clamps each pass to bytes.
      for (int c = 0; c < 4; ++c)
        mid[(static_cast<size_t>(y) * w + x) * 4 + c] = std::clamp(std::round(acc[c]), 0.0, 255.0);
    }
  Image out(w, h);
  for (int y = 0; y < h; ++y) {
    const double* wt = &ty.w[static_cast<size_t>(y) * ty.stride];
    for (int x = 0; x < w; ++x) {
      double acc[4] = {};
      for (int k = 0; k < ty.count[y]; ++k) {
        const double* s = &mid[(static_cast<size_t>(ty.first[y] + k) * w + x) * 4];
        for (int c = 0; c < 4; ++c) acc[c] += s[c] * wt[k];
      }
      for (double& v : acc) v = std::clamp(std::round(v), 0.0, 255.0);
      Rgba& o = out.at(x, y);
      o.a = static_cast<float>(acc[3]);
      if (acc[3] > 0) {
        const double inv = 255.0 / acc[3];
        o.r = static_cast<float>(std::min(255.0, std::round(acc[0] * inv)));
        o.g = static_cast<float>(std::min(255.0, std::round(acc[1] * inv)));
        o.b = static_cast<float>(std::min(255.0, std::round(acc[2] * inv)));
      }
    }
  }
  return out;
}

Image blur_alpha(const Image& im, float radius) {
  Image out(im.w, im.h);
  if (im.empty()) return out;
  const int r = std::max(1, static_cast<int>(std::ceil(radius * 3)));
  std::vector<float> k(2 * r + 1);
  float sum = 0;
  for (int i = -r; i <= r; ++i) sum += k[i + r] = std::exp(-0.5f * i * i / (radius * radius));
  for (float& v : k) v /= sum;
  std::vector<float> tmp(im.px.size());
  for (int y = 0; y < im.h; ++y)
    for (int x = 0; x < im.w; ++x) {
      float acc = 0;
      for (int i = -r; i <= r; ++i) acc += k[i + r] * im.at(std::clamp(x + i, 0, im.w - 1), y).a;
      tmp[static_cast<size_t>(y) * im.w + x] = acc;
    }
  for (int y = 0; y < im.h; ++y)
    for (int x = 0; x < im.w; ++x) {
      float acc = 0;
      for (int i = -r; i <= r; ++i) acc += k[i + r] * tmp[static_cast<size_t>(std::clamp(y + i, 0, im.h - 1)) * im.w + x];
      out.at(x, y).a = acc;
    }
  return out;
}

void over(Image& dst, const Image& src, int x, int y) {
  const int x0 = std::max(0, -x), y0 = std::max(0, -y);
  const int x1 = std::min(src.w, dst.w - x), y1 = std::min(src.h, dst.h - y);
  for (int sy = y0; sy < y1; ++sy)
    for (int sx = x0; sx < x1; ++sx) {
      const Rgba& s = src.at(sx, sy);
      if (s.a <= 0) continue;
      Rgba& d = dst.at(sx + x, sy + y);
      const float sa = s.a / 255.f, da = d.a / 255.f;
      const float oa = sa + da * (1 - sa);
      const float kd = da * (1 - sa);
      d.r = (s.r * sa + d.r * kd) / oa;
      d.g = (s.g * sa + d.g * kd) / oa;
      d.b = (s.b * sa + d.b * kd) / oa;
      d.a = oa * 255.f;
    }
}

void paste(Image& dst, const Image& src, int x, int y) {
  const int x0 = std::max(0, -x), y0 = std::max(0, -y);
  const int x1 = std::min(src.w, dst.w - x), y1 = std::min(src.h, dst.h - y);
  for (int sy = y0; sy < y1; ++sy)
    for (int sx = x0; sx < x1; ++sx) dst.at(sx + x, sy + y) = src.at(sx, sy);
}

void fade(Image& im, float k) {
  for (Rgba& p : im.px) p.a *= k;
}

bool alpha_box(const Image& im, int* x0, int* y0, int* x1, int* y1) {
  int ax = im.w, ay = im.h, bx = -1, by = -1;
  for (int y = 0; y < im.h; ++y)
    for (int x = 0; x < im.w; ++x)
      if (im.at(x, y).a > 0) {
        ax = std::min(ax, x);
        ay = std::min(ay, y);
        bx = std::max(bx, x);
        by = std::max(by, y);
      }
  if (bx < 0) return false;
  *x0 = ax;
  *y0 = ay;
  *x1 = bx + 1;
  *y1 = by + 1;
  return true;
}

}  // namespace launcher
