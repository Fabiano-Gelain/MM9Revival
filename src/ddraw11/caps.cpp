// Reference answers copied from a working DirectDraw 7 implementation (a D3D7-on-D3D9 wrapper), dumped
// with tools/ddcaps into re/captures/ddcaps_gog.txt. Clients choose their code paths from these values, so
// copying them keeps the client on the same paths it takes with that implementation.
#include <cstring>

#include "ddraw11/objects.h"

namespace ddraw11 {
namespace {

// DDCAPS (380 bytes); non-zero dwords only: {dword index, value}.
constexpr DWORD kDdCaps[][2] = {
    {0, 0x0000017c},  {1, 0x94408241},  {2, 0x000a0001},  {3, 0x00000201},  {4, 0x000154c0},
    {6, 0x00000044},  {14, 0x00000600}, {15, 0x10000000}, {16, 0x10000000}, {91, 0x04427b7e},
    {92, 0x00000200},
};

// D3DDEVICEDESC7 (236 bytes = 59 dwords) of the enumerated HAL device, the enumerated T&L HAL device and
// IDirect3DDevice7::GetCaps of a T&L HAL device.
constexpr DWORD kHalEnum[59] = {
    0x00081ff1, 0x00000038, 0x00000070, 0x003301b0, 0x000000ff, 0x00001fff, 0x00001fff, 0x000000ff,
    0x00015aaa, 0x00000005, 0x0700073f, 0x00001fff, 0x0000000f, 0x00000000, 0x00000000, 0x00000038,
    0x00000070, 0x003301b0, 0x000000ff, 0x00001fff, 0x00001fff, 0x000000ff, 0x00015aaa, 0x00000005,
    0x0700073f, 0x00001fff, 0x0000000f, 0x00000000, 0x00000000, 0x00000d00, 0x00000600, 0x00000001,
    0x00000001, 0x00000800, 0x00000800, 0x00000800, 0x00000800, 0x00000010, 0xdd5e0b6b, 0xdd5e0b6b,
    0x5d5e0b6b, 0x5d5e0b6b, 0x00000000, 0x000000ff, 0x00000000, 0x009fffff, 0x00080008, 0x00000008,
    0x501502f9, 0x84e63de0, 0x11cf46aa, 0x00006f81, 0x6e1520c0, 0x00040006, 0x00000018, 0x00000000,
    0x00000000, 0x00000000, 0x00000000};
constexpr DWORD kTnlEnum[59] = {
    0x000b1ff1, 0x00000038, 0x00000070, 0x003301b0, 0x000000ff, 0x00001fff, 0x00001fff, 0x000000ff,
    0x00015aaa, 0x00000005, 0x0700073f, 0x00001fff, 0x0000000f, 0x00000000, 0x00000000, 0x00000038,
    0x00000070, 0x003301b0, 0x000000ff, 0x00001fff, 0x00001fff, 0x000000ff, 0x00015aaa, 0x00000005,
    0x0700073f, 0x00001fff, 0x0000000f, 0x00000000, 0x00000000, 0x00000d00, 0x00000600, 0x00000001,
    0x00000001, 0x00000800, 0x00000800, 0x00000800, 0x00000800, 0x00000010, 0xdd5e0b6b, 0xdd5e0b6b,
    0x5d5e0b6b, 0x5d5e0b6b, 0x00000000, 0x000000ff, 0x00000000, 0x009fffff, 0x00080008, 0x00000008,
    0x501502f9, 0xf5049e78, 0x11d24861, 0xa00007a4, 0xa82906c9, 0x00040006, 0x00000018, 0x00000000,
    0x00000000, 0x00000000, 0x00000000};
constexpr DWORD kTnlDevice[59] = {
    0x000b1ff1, 0x00000038, 0x00000070, 0x003301b0, 0x000000ff, 0x00001fff, 0x00001fff, 0x000000ff,
    0x00015aaa, 0x00000805, 0x0000003f, 0x00001fff, 0x0000000f, 0x00000000, 0x00000000, 0x00000038,
    0x00000070, 0x003301b0, 0x000000ff, 0x00001fff, 0x00001fff, 0x000000ff, 0x00015aaa, 0x00000805,
    0x0000003f, 0x00001fff, 0x0000000f, 0x00000000, 0x00000000, 0x00000d00, 0x00000600, 0x00000001,
    0x00000001, 0x00000800, 0x00000800, 0x00000800, 0x00000800, 0x00000010, 0xdd5e0b6b, 0xdd5e0b6b,
    0x5d5e0b6b, 0x5d5e0b6b, 0x00000000, 0x000000ff, 0x00000000, 0x00ffffff, 0x00080008, 0x00000008,
    0x501502f9, 0xf5049e78, 0x11d24861, 0xa00007a4, 0xa82906c9, 0x00040006, 0x00000018, 0x00000000,
    0x00000000, 0x00000000, 0x00000000};

// Texture formats in the reference order: {flags, fourcc, bits, r, g, b, a}.
constexpr DWORD kTexFormats[][7] = {
    {DDPF_RGB, 0, 16, 0xf800, 0x07e0, 0x001f, 0},
    {DDPF_RGB, 0, 16, 0x7c00, 0x03e0, 0x001f, 0},
    {DDPF_RGB | DDPF_ALPHAPIXELS, 0, 16, 0x7c00, 0x03e0, 0x001f, 0x8000},
    {DDPF_RGB | DDPF_ALPHAPIXELS, 0, 16, 0x0f00, 0x00f0, 0x000f, 0xf000},
    {DDPF_RGB, 0, 32, 0xff0000, 0xff00, 0xff, 0},
    {DDPF_RGB | DDPF_ALPHAPIXELS, 0, 32, 0xff0000, 0xff00, 0xff, 0xff000000},
    {DDPF_FOURCC, MAKEFOURCC('D', 'X', 'T', '1'), 0, 0, 0, 0, 0},
    {DDPF_FOURCC, MAKEFOURCC('D', 'X', 'T', '2'), 0, 0, 0, 0, 0},
    {DDPF_FOURCC, MAKEFOURCC('D', 'X', 'T', '3'), 0, 0, 0, 0, 0},
    {DDPF_FOURCC, MAKEFOURCC('D', 'X', 'T', '4'), 0, 0, 0, 0, 0},
    {DDPF_FOURCC, MAKEFOURCC('D', 'X', 'T', '5'), 0, 0, 0, 0, 0},
};

static_assert(sizeof(D3DDEVICEDESC7) == sizeof(kHalEnum), "D3DDEVICEDESC7 size");
static_assert(sizeof(DDCAPS) == 380, "DDCAPS size");

}  // namespace

const DWORD kTextureFormatCount = sizeof(kTexFormats) / sizeof(kTexFormats[0]);

void reference_ddcaps(DDCAPS* caps) {
  DWORD raw[95] = {};
  for (const auto& e : kDdCaps) raw[e[0]] = e[1];
  std::memcpy(caps, raw, sizeof(raw));
}

void reference_device_desc(D3DDEVICEDESC7* desc, const GUID& guid, bool from_device) {
  const DWORD* src = IsEqualGUID(guid, IID_IDirect3DTnLHalDevice) ? (from_device ? kTnlDevice : kTnlEnum) : kHalEnum;
  std::memcpy(desc, src, sizeof(*desc));
}

void reference_texture_format(DWORD i, DDPIXELFORMAT* pf) {
  std::memset(pf, 0, sizeof(*pf));
  pf->dwSize = sizeof(*pf);
  pf->dwFlags = kTexFormats[i][0];
  pf->dwFourCC = kTexFormats[i][1];
  pf->dwRGBBitCount = kTexFormats[i][2];
  pf->dwRBitMask = kTexFormats[i][3];
  pf->dwGBitMask = kTexFormats[i][4];
  pf->dwBBitMask = kTexFormats[i][5];
  pf->dwRGBAlphaBitMask = kTexFormats[i][6];
}

}  // namespace ddraw11
