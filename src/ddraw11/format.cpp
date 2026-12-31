#include "ddraw11/format.h"

#include <cstring>
#include <vector>

namespace ddraw11 {
namespace {

constexpr DWORD fourcc(char a, char b, char c, char d) {
  return static_cast<DWORD>(a) | (static_cast<DWORD>(b) << 8) | (static_cast<DWORD>(c) << 16) |
         (static_cast<DWORD>(d) << 24);
}

uint32_t expand(uint32_t v, int bits) {
  switch (bits) {
    case 1: return v ? 255 : 0;
    case 4: return v * 17;
    case 5: return (v << 3) | (v >> 2);
    case 6: return (v << 2) | (v >> 4);
    default: return v;
  }
}

uint32_t pack(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return (a << 24) | (r << 16) | (g << 8) | b; }

uint32_t rgb565(uint16_t c) { return pack(expand(c >> 11, 5), expand((c >> 5) & 63, 6), expand(c & 31, 5), 255); }

// Decodes one DXT color block (8 bytes) into 16 pixels; dxt1 enables the 3-color + transparent mode.
void color_block(const uint8_t* b, bool dxt1, uint32_t out[16]) {
  const uint16_t c0 = static_cast<uint16_t>(b[0] | (b[1] << 8));
  const uint16_t c1 = static_cast<uint16_t>(b[2] | (b[3] << 8));
  uint32_t pal[4];
  pal[0] = rgb565(c0);
  pal[1] = rgb565(c1);
  auto ch = [](uint32_t c, int s) { return (c >> s) & 255; };
  if (c0 > c1 || !dxt1) {
    pal[2] = pack((2 * ch(pal[0], 16) + ch(pal[1], 16)) / 3, (2 * ch(pal[0], 8) + ch(pal[1], 8)) / 3,
                  (2 * ch(pal[0], 0) + ch(pal[1], 0)) / 3, 255);
    pal[3] = pack((ch(pal[0], 16) + 2 * ch(pal[1], 16)) / 3, (ch(pal[0], 8) + 2 * ch(pal[1], 8)) / 3,
                  (ch(pal[0], 0) + 2 * ch(pal[1], 0)) / 3, 255);
  } else {
    pal[2] = pack((ch(pal[0], 16) + ch(pal[1], 16)) / 2, (ch(pal[0], 8) + ch(pal[1], 8)) / 2,
                  (ch(pal[0], 0) + ch(pal[1], 0)) / 2, 255);
    pal[3] = 0;
  }
  const uint32_t idx = b[4] | (b[5] << 8) | (b[6] << 16) | (static_cast<uint32_t>(b[7]) << 24);
  for (int i = 0; i < 16; ++i) out[i] = pal[(idx >> (2 * i)) & 3];
}

void alpha_explicit(const uint8_t* b, uint32_t px[16]) {
  for (int i = 0; i < 16; ++i) {
    const uint32_t a = (b[i / 2] >> ((i & 1) * 4)) & 15;
    px[i] = (px[i] & 0x00ffffff) | (expand(a, 4) << 24);
  }
}

void alpha_interpolated(const uint8_t* b, uint32_t px[16]) {
  uint32_t a[8];
  a[0] = b[0];
  a[1] = b[1];
  if (a[0] > a[1]) {
    for (int i = 1; i < 7; ++i) a[i + 1] = ((7 - i) * a[0] + i * a[1]) / 7;
  } else {
    for (int i = 1; i < 5; ++i) a[i + 1] = ((5 - i) * a[0] + i * a[1]) / 5;
    a[6] = 0;
    a[7] = 255;
  }
  uint64_t bits = 0;
  for (int i = 0; i < 6; ++i) bits |= static_cast<uint64_t>(b[2 + i]) << (8 * i);
  for (int i = 0; i < 16; ++i) px[i] = (px[i] & 0x00ffffff) | (a[(bits >> (3 * i)) & 7] << 24);
}

}  // namespace

Fmt from_ddpf(const DDPIXELFORMAT& pf) {
  if (pf.dwFlags & DDPF_FOURCC) {
    switch (pf.dwFourCC) {
      case fourcc('D', 'X', 'T', '1'): return Fmt::dxt1;
      case fourcc('D', 'X', 'T', '2'): return Fmt::dxt2;
      case fourcc('D', 'X', 'T', '3'): return Fmt::dxt3;
      case fourcc('D', 'X', 'T', '4'): return Fmt::dxt4;
      case fourcc('D', 'X', 'T', '5'): return Fmt::dxt5;
      default: return Fmt::unknown;
    }
  }
  if (pf.dwFlags & DDPF_ZBUFFER) {
    if (pf.dwZBufferBitDepth == 16) return Fmt::d16;
    if (pf.dwZBufferBitDepth == 32 && pf.dwZBitMask == 0xffffff00) return Fmt::d24s8;
    return Fmt::unknown;
  }
  if (!(pf.dwFlags & DDPF_RGB)) return Fmt::unknown;
  const bool alpha = (pf.dwFlags & DDPF_ALPHAPIXELS) != 0;
  if (pf.dwRGBBitCount == 32 && pf.dwRBitMask == 0xff0000 && pf.dwGBitMask == 0xff00 && pf.dwBBitMask == 0xff)
    return alpha && pf.dwRGBAlphaBitMask == 0xff000000 ? Fmt::a8r8g8b8 : Fmt::x8r8g8b8;
  if (pf.dwRGBBitCount == 16) {
    if (pf.dwRBitMask == 0xf800 && pf.dwGBitMask == 0x7e0 && pf.dwBBitMask == 0x1f) return Fmt::r5g6b5;
    if (pf.dwRBitMask == 0x7c00 && pf.dwGBitMask == 0x3e0 && pf.dwBBitMask == 0x1f)
      return alpha && pf.dwRGBAlphaBitMask == 0x8000 ? Fmt::a1r5g5b5 : Fmt::x1r5g5b5;
    if (pf.dwRBitMask == 0xf00 && pf.dwGBitMask == 0xf0 && pf.dwBBitMask == 0xf && alpha &&
        pf.dwRGBAlphaBitMask == 0xf000)
      return Fmt::a4r4g4b4;
  }
  return Fmt::unknown;
}

void to_ddpf(Fmt f, DDPIXELFORMAT* pf) {
  std::memset(pf, 0, sizeof(*pf));
  pf->dwSize = sizeof(*pf);
  auto rgb = [pf](DWORD bits, DWORD r, DWORD g, DWORD b, DWORD a) {
    pf->dwFlags = DDPF_RGB | (a ? DDPF_ALPHAPIXELS : 0);
    pf->dwRGBBitCount = bits;
    pf->dwRBitMask = r;
    pf->dwGBitMask = g;
    pf->dwBBitMask = b;
    pf->dwRGBAlphaBitMask = a;
  };
  switch (f) {
    case Fmt::x8r8g8b8: rgb(32, 0xff0000, 0xff00, 0xff, 0); break;
    case Fmt::a8r8g8b8: rgb(32, 0xff0000, 0xff00, 0xff, 0xff000000); break;
    case Fmt::r5g6b5: rgb(16, 0xf800, 0x7e0, 0x1f, 0); break;
    case Fmt::x1r5g5b5: rgb(16, 0x7c00, 0x3e0, 0x1f, 0); break;
    case Fmt::a1r5g5b5: rgb(16, 0x7c00, 0x3e0, 0x1f, 0x8000); break;
    case Fmt::a4r4g4b4: rgb(16, 0xf00, 0xf0, 0xf, 0xf000); break;
    case Fmt::dxt1: pf->dwFlags = DDPF_FOURCC; pf->dwFourCC = fourcc('D', 'X', 'T', '1'); break;
    case Fmt::dxt2: pf->dwFlags = DDPF_FOURCC; pf->dwFourCC = fourcc('D', 'X', 'T', '2'); break;
    case Fmt::dxt3: pf->dwFlags = DDPF_FOURCC; pf->dwFourCC = fourcc('D', 'X', 'T', '3'); break;
    case Fmt::dxt4: pf->dwFlags = DDPF_FOURCC; pf->dwFourCC = fourcc('D', 'X', 'T', '4'); break;
    case Fmt::dxt5: pf->dwFlags = DDPF_FOURCC; pf->dwFourCC = fourcc('D', 'X', 'T', '5'); break;
    case Fmt::d16:
      pf->dwFlags = DDPF_ZBUFFER;
      pf->dwZBufferBitDepth = 16;
      pf->dwZBitMask = 0xffff;
      break;
    case Fmt::d24s8:
      // As the reference implementation reports it (re/captures/ddcaps_gog.txt): DDPF_ZBUFFER only, 32 bits,
      // 8 stencil bits.
      pf->dwFlags = DDPF_ZBUFFER;
      pf->dwZBufferBitDepth = 32;
      pf->dwStencilBitDepth = 8;
      pf->dwZBitMask = 0xffffff00;
      pf->dwStencilBitMask = 0xff;
      break;
    default: break;
  }
}

const char* name(Fmt f) {
  static const char* const names[] = {"unknown", "X8R8G8B8", "A8R8G8B8", "R5G6B5", "X1R5G5B5", "A1R5G5B5", "A4R4G4B4",
                                      "DXT1",    "DXT2",     "DXT3",     "DXT4",   "DXT5",     "D16",      "D24S8"};
  return names[static_cast<int>(f)];
}

bool is_block(Fmt f) { return f >= Fmt::dxt1 && f <= Fmt::dxt5; }
bool is_depth(Fmt f) { return f == Fmt::d16 || f == Fmt::d24s8; }

int bytes_per_pixel(Fmt f) {
  switch (f) {
    case Fmt::x8r8g8b8:
    case Fmt::a8r8g8b8:
    case Fmt::d24s8: return 4;
    case Fmt::r5g6b5:
    case Fmt::x1r5g5b5:
    case Fmt::a1r5g5b5:
    case Fmt::a4r4g4b4:
    case Fmt::d16: return 2;
    default: return 0;
  }
}

int block_bytes(Fmt f) {
  if (f == Fmt::dxt1) return 8;
  return is_block(f) ? 16 : 0;
}

int pitch_of(Fmt f, int width) {
  if (is_block(f)) return ((width + 3) / 4) * block_bytes(f);
  return ((width * bytes_per_pixel(f)) + 3) & ~3;
}

int rows_of(Fmt f, int height) { return is_block(f) ? (height + 3) / 4 : height; }

int size_of(Fmt f, int width, int height) { return pitch_of(f, width) * rows_of(f, height); }

DXGI_FORMAT gpu_format(Fmt f) {
  switch (f) {
    case Fmt::dxt1: return DXGI_FORMAT_BC1_UNORM;
    case Fmt::dxt2:
    case Fmt::dxt3: return DXGI_FORMAT_BC2_UNORM;
    case Fmt::dxt4:
    case Fmt::dxt5: return DXGI_FORMAT_BC3_UNORM;
    case Fmt::d16: return DXGI_FORMAT_D16_UNORM;
    case Fmt::d24s8: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case Fmt::unknown: return DXGI_FORMAT_UNKNOWN;
    default: return DXGI_FORMAT_B8G8R8A8_UNORM;
  }
}

uint32_t pixel_to_bgra8(Fmt f, uint32_t v) {
  switch (f) {
    case Fmt::x8r8g8b8: return v | 0xff000000u;
    case Fmt::a8r8g8b8: return v;
    case Fmt::r5g6b5: return rgb565(static_cast<uint16_t>(v));
    case Fmt::x1r5g5b5: return pack(expand((v >> 10) & 31, 5), expand((v >> 5) & 31, 5), expand(v & 31, 5), 255);
    case Fmt::a1r5g5b5:
      return pack(expand((v >> 10) & 31, 5), expand((v >> 5) & 31, 5), expand(v & 31, 5), (v & 0x8000) ? 255 : 0);
    case Fmt::a4r4g4b4: return pack(expand((v >> 8) & 15, 4), expand((v >> 4) & 15, 4), expand(v & 15, 4), expand(v >> 12, 4));
    default: return v;
  }
}

bool mean_rgb(Fmt f, const uint8_t* src, int src_pitch, int width, int height, double out[3]) {
  if (!src || width <= 0 || height <= 0 || is_depth(f) || f == Fmt::unknown) return false;
  std::vector<uint32_t> px(static_cast<size_t>(width) * height);
  to_bgra8(f, src, src_pitch, width, height, px.data(), width * 4);
  double s[3] = {};
  for (uint32_t c : px) s[0] += (c >> 16) & 255, s[1] += (c >> 8) & 255, s[2] += c & 255;
  const double n = double(px.size());
  for (int k = 0; k < 3; ++k) out[k] = s[k] / n;
  return true;
}

uint32_t bgra8_to_pixel(Fmt f, uint32_t c) {
  const uint32_t a = c >> 24, r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;
  switch (f) {
    case Fmt::x8r8g8b8: return c & 0x00ffffff;
    case Fmt::a8r8g8b8: return c;
    case Fmt::r5g6b5: return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
    case Fmt::x1r5g5b5: return ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
    case Fmt::a1r5g5b5: return (a >= 128 ? 0x8000 : 0) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
    case Fmt::a4r4g4b4: return ((a >> 4) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
    default: return c;
  }
}

void to_bgra8(Fmt f, const uint8_t* src, int src_pitch, int width, int height, uint32_t* dst, int dst_pitch_bytes) {
  auto row = [&](int y) { return reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(dst) + y * dst_pitch_bytes); };
  if (is_block(f)) {
    const int bb = block_bytes(f);
    for (int by = 0; by < (height + 3) / 4; ++by) {
      for (int bx = 0; bx < (width + 3) / 4; ++bx) {
        const uint8_t* blk = src + by * src_pitch + bx * bb;
        uint32_t px[16];
        if (f == Fmt::dxt1) {
          color_block(blk, true, px);
        } else {
          color_block(blk + 8, false, px);
          if (f == Fmt::dxt2 || f == Fmt::dxt3) alpha_explicit(blk, px);
          else alpha_interpolated(blk, px);
        }
        for (int y = 0; y < 4 && by * 4 + y < height; ++y)
          for (int x = 0; x < 4 && bx * 4 + x < width; ++x) row(by * 4 + y)[bx * 4 + x] = px[y * 4 + x];
      }
    }
    return;
  }
  const int bpp = bytes_per_pixel(f);
  for (int y = 0; y < height; ++y) {
    const uint8_t* s = src + y * src_pitch;
    uint32_t* d = row(y);
    if (bpp == 4) {
      const uint32_t* s32 = reinterpret_cast<const uint32_t*>(s);
      if (f == Fmt::a8r8g8b8) std::memcpy(d, s32, width * 4);
      else for (int x = 0; x < width; ++x) d[x] = s32[x] | 0xff000000u;
    } else {
      const uint16_t* s16 = reinterpret_cast<const uint16_t*>(s);
      for (int x = 0; x < width; ++x) d[x] = pixel_to_bgra8(f, s16[x]);
    }
  }
}

}  // namespace ddraw11
