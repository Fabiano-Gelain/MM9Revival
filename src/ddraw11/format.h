#pragma once

#include <windows.h>
#include <ddraw.h>
#include <dxgi.h>

#include <cstdint>

// Pixel formats of DirectDraw 7 surfaces and how each one is stored on the GPU (Direct3D 11).
namespace ddraw11 {

enum class Fmt : uint8_t {
  unknown,
  x8r8g8b8,
  a8r8g8b8,
  r5g6b5,
  x1r5g5b5,
  a1r5g5b5,
  a4r4g4b4,
  dxt1,
  dxt2,
  dxt3,
  dxt4,
  dxt5,
  d16,
  d24s8,
};

Fmt from_ddpf(const DDPIXELFORMAT& pf);
void to_ddpf(Fmt f, DDPIXELFORMAT* pf);
const char* name(Fmt f);

bool is_block(Fmt f);   // DXT: 4x4 blocks
bool is_depth(Fmt f);
int bytes_per_pixel(Fmt f);  // 0 for block formats
int block_bytes(Fmt f);      // 8 (DXT1) or 16; 0 otherwise

// Row pitch of a level (block formats: bytes per row of blocks) and its total size.
int pitch_of(Fmt f, int width);
int rows_of(Fmt f, int height);  // rows of pixels or of blocks
int size_of(Fmt f, int width, int height);

// GPU storage: DXT1/3/5 stay compressed (BC1/2/3) when the level is a multiple of 4 in both sizes; every
// other color format is converted to B8G8R8A8 on upload.
DXGI_FORMAT gpu_format(Fmt f);

// Converts one rectangle of a color surface to B8G8R8A8 (alpha 0xff for formats without alpha).
// Block formats are decoded (rect in pixels, aligned to the 4x4 grid by the caller).
void to_bgra8(Fmt f, const uint8_t* src, int src_pitch, int width, int height, uint32_t* dst, int dst_pitch_bytes);

// One pixel of a 16/32-bit format as B8G8R8A8 and back (color keys, color fills).
uint32_t pixel_to_bgra8(Fmt f, uint32_t value);
// Mean R, G, B (0..255) of a color surface, block formats decoded (census/pick meters, F5.7b2c). False for depth
// formats or an empty surface.
bool mean_rgb(Fmt f, const uint8_t* src, int src_pitch, int width, int height, double out[3]);
uint32_t bgra8_to_pixel(Fmt f, uint32_t bgra);

}  // namespace ddraw11
