#include "core/rez.h"

#include <windows.h>

#include <cstring>

namespace core::rez {
namespace {

// Header: CR LF, 60-char file type, CR LF, 60-char title, CR LF, 0x1A, then 10 dwords (version, root dir pos,
// root dir size, ...) and one byte IsSorted (tools/rez.py).
constexpr size_t kHeaderText = 2 + 60 + 2 + 60 + 2 + 1;
constexpr size_t kHeaderSize = kHeaderText + 10 * 4 + 1;
constexpr uint32_t kMaxDirBlock = 64u << 20;
constexpr int kMaxDepth = 32;

struct File {
  HANDLE h = INVALID_HANDLE_VALUE;
  ~File() {
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
  }
  bool read_at(uint32_t pos, void* dst, uint32_t size) const {
    LARGE_INTEGER li;
    li.QuadPart = pos;
    DWORD got = 0;
    return SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && ReadFile(h, dst, size, &got, nullptr) && got == size;
  }
};

uint32_t u32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

bool same_ci(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char x = a[i], y = b[i];
    if (x >= 'a' && x <= 'z') x = static_cast<char>(x - 32);
    if (y >= 'a' && y <= 'z') y = static_cast<char>(y - 32);
    if (x != y) return false;
  }
  return true;
}

// Walks a directory block; true when `want` was found (pos/size set).
bool walk(const File& f, uint32_t pos, uint32_t size, const std::string& prefix, const std::string& want, int depth,
          uint32_t* rpos, uint32_t* rsize) {
  if (depth > kMaxDepth || size > kMaxDirBlock) return false;
  std::vector<uint8_t> buf(size);
  if (size && !f.read_at(pos, buf.data(), size)) return false;
  size_t off = 0;
  auto cstr = [&](std::string* s) {
    const void* end = std::memchr(buf.data() + off, 0, buf.size() - off);
    if (!end) return false;
    const size_t n = static_cast<const uint8_t*>(end) - (buf.data() + off);
    s->assign(reinterpret_cast<const char*>(buf.data() + off), n);
    off += n + 1;
    return true;
  };
  while (off + 16 <= buf.size()) {
    const uint32_t kind = u32(&buf[off]), epos = u32(&buf[off + 4]), esize = u32(&buf[off + 8]);
    off += 16;
    std::string name;
    if (kind == 1) {
      if (!cstr(&name)) return false;
      const std::string sub = prefix + name + "/";
      // Only folders on the way to the wanted path.
      if (want.size() > sub.size() && same_ci(want.substr(0, sub.size()), sub) &&
          walk(f, epos, esize, sub, want, depth + 1, rpos, rsize))
        return true;
    } else if (kind == 0) {
      if (off + 12 > buf.size()) return false;
      const uint8_t* type = &buf[off + 4];
      const uint32_t keys = u32(&buf[off + 8]);
      off += 12;
      std::string comment;
      if (!cstr(&name) || !cstr(&comment)) return false;
      off += static_cast<size_t>(keys) * 4;
      std::string ext;  // stored reversed, zero padded
      for (int i = 3; i >= 0; --i)
        if (type[i]) ext += static_cast<char>(type[i]);
      const std::string full = prefix + name + (ext.empty() ? "" : "." + ext);
      if (same_ci(full, want)) {
        *rpos = epos;
        *rsize = esize;
        return true;
      }
    } else {
      return false;
    }
  }
  return false;
}

}  // namespace

bool read(const wchar_t* archive, const char* path, std::vector<uint8_t>* out, std::string* error) {
  auto fail = [&](const char* why) {
    if (error) *error = why;
    return false;
  };
  if (!archive || !path || !out) return fail("bad arguments");
  File f;
  f.h = CreateFileW(archive, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f.h == INVALID_HANDLE_VALUE) return fail("archive not found");
  uint8_t head[kHeaderSize];
  if (!f.read_at(0, head, kHeaderSize) || std::memcmp(head + 2, "RezMgr", 6) != 0 || head[kHeaderText - 1] != 0x1a)
    return fail("not a RezMgr archive");
  if (u32(head + kHeaderText) != 1) return fail("RezMgr version is not 1");
  std::string want = path;
  for (char& c : want)
    if (c == '\\') c = '/';
  uint32_t pos = 0, size = 0;
  if (!walk(f, u32(head + kHeaderText + 4), u32(head + kHeaderText + 8), "", want, 0, &pos, &size))
    return fail("resource not found");
  out->resize(size);
  if (size && !f.read_at(pos, out->data(), size)) return fail("resource data truncated");
  return true;
}

bool decode_pcx(const uint8_t* d, size_t size, std::vector<uint32_t>* px, int* w, int* h) {
  if (!d || size < 128 || d[0] != 0x0a || d[3] != 8 || !px || !w || !h) return false;
  uint16_t x0, y0, x1, y1, bpl;
  std::memcpy(&x0, d + 4, 2);
  std::memcpy(&y0, d + 6, 2);
  std::memcpy(&x1, d + 8, 2);
  std::memcpy(&y1, d + 10, 2);
  std::memcpy(&bpl, d + 66, 2);
  const int planes = d[65];
  if (x1 < x0 || y1 < y0 || (planes != 1 && planes != 3)) return false;
  const int pw = x1 - x0 + 1, ph = y1 - y0 + 1;
  if (bpl < pw || pw > 16384 || ph > 16384) return false;
  const uint8_t* pal = nullptr;
  if (planes == 1) {
    if (size < 128 + 769 || d[size - 769] != 0x0c) return false;
    pal = d + size - 768;
  }
  const size_t line = static_cast<size_t>(bpl) * planes, total = line * ph;
  const size_t end = planes == 1 ? size - 769 : size;
  std::vector<uint8_t> raw(total);
  size_t i = 128, o = 0;
  if (d[2] == 1) {
    while (o < total && i < end) {
      const uint8_t b = d[i++];
      if ((b & 0xc0) == 0xc0) {
        if (i >= end) return false;
        const uint8_t v = d[i++];
        for (int n = b & 0x3f; n > 0 && o < total; --n) raw[o++] = v;
      } else {
        raw[o++] = b;
      }
    }
  } else {
    if (end - 128 < total) return false;
    std::memcpy(raw.data(), d + 128, total);
    o = total;
  }
  if (o < total) return false;
  px->resize(static_cast<size_t>(pw) * ph);
  for (int y = 0; y < ph; ++y) {
    const uint8_t* r = raw.data() + y * line;
    uint32_t* out = px->data() + static_cast<size_t>(y) * pw;
    for (int x = 0; x < pw; ++x) {
      uint32_t R, G, B;
      if (planes == 1) {
        const uint8_t* c = pal + r[x] * 3;
        R = c[0], G = c[1], B = c[2];
      } else {
        R = r[x], G = r[bpl + x], B = r[2 * bpl + x];
      }
      out[x] = 0xff000000u | (R << 16) | (G << 8) | B;
    }
  }
  *w = pw;
  *h = ph;
  return true;
}

bool decode_dtx(const uint8_t* d, size_t size, std::vector<uint32_t>* px, int* w, int* h) {
  constexpr size_t kHead = 164;
  if (!d || size < kHead || !px || !w || !h) return false;
  if (u32(d) != 0 || u32(d + 4) != 0xfffffffbu || d[26] != 3) return false;
  const int pw = d[8] | d[9] << 8, ph = d[10] | d[11] << 8;
  if (pw <= 0 || ph <= 0 || pw > 4096 || ph > 4096) return false;
  const size_t n = static_cast<size_t>(pw) * ph;
  if ((size - kHead) / 4 < n) return false;
  px->resize(n);
  std::memcpy(px->data(), d + kHead, n * 4);
  *w = pw;
  *h = ph;
  return true;
}

}  // namespace core::rez
