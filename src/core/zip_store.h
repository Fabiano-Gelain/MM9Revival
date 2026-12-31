#pragma once
// Writes a .zip without a library, for a small helper process: deflate with the fixed code table and one match candidate
// per position (a memory dump shrinks to about a third), stored when that is smaller. Entry names are ASCII, entries
// under 4 GB each and in all.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace core::zip_store {

inline uint32_t crc32(const uint8_t* p, size_t n) {
  uint32_t t[256];
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    t[i] = c;
  }
  uint32_t c = 0xffffffffu;
  for (size_t i = 0; i < n; ++i) c = (c >> 8) ^ t[(c ^ p[i]) & 0xff];
  return ~c;
}

// One final deflate block with the fixed codes (RFC 1951, 3.2.6).
inline std::vector<uint8_t> deflate(const uint8_t* p, size_t n) {
  std::vector<uint8_t> out;
  out.reserve(n / 3 + 64);
  uint64_t acc = 0;
  int fill = 0;
  auto bits = [&](uint32_t v, int c) {
    acc |= static_cast<uint64_t>(v) << fill;
    for (fill += c; fill >= 8; fill -= 8, acc >>= 8) out.push_back(static_cast<uint8_t>(acc));
  };
  auto code = [&](uint32_t v, int c) {  // Huffman codes go most significant bit first
    uint32_t r = 0;
    for (int i = 0; i < c; ++i) r |= ((v >> i) & 1) << (c - 1 - i);
    bits(r, c);
  };
  auto symbol = [&](int s) {
    if (s < 144) code(0x30 + s, 8);
    else if (s < 256) code(0x190 + s - 144, 9);
    else if (s < 280) code(s - 256, 7);
    else code(0xc0 + s - 280, 8);
  };
  // Base value and extra bits of each length and distance code.
  int len_base[29], len_extra[29], dist_base[30], dist_extra[30];
  for (int i = 0, v = 3; i < 28; ++i) len_base[i] = v, len_extra[i] = i < 8 ? 0 : i / 4 - 1, v += 1 << len_extra[i];
  len_base[28] = 258, len_extra[28] = 0;
  for (int i = 0, v = 1; i < 30; ++i) dist_base[i] = v, dist_extra[i] = i < 4 ? 0 : i / 2 - 1, v += 1 << dist_extra[i];
  constexpr size_t kNone = static_cast<size_t>(-1);
  std::vector<size_t> last(1 << 16, kNone);  // latest position of each hash of 4 bytes
  auto hash = [&](size_t i) {
    uint32_t v;
    std::memcpy(&v, p + i, 4);
    return v * 2654435761u >> 16;
  };
  bits(1, 1), bits(1, 2);
  for (size_t i = 0; i < n;) {
    size_t len = 0, dist = 0;
    if (i + 4 <= n) {
      size_t& slot = last[hash(i)];
      if (slot != kNone && i - slot <= 32768) {
        const size_t max = n - i < 258 ? n - i : 258;
        while (len < max && p[slot + len] == p[i + len]) ++len;
        dist = i - slot;
      }
      slot = i;
    }
    if (len < 4) {
      symbol(p[i++]);
      continue;
    }
    int l = 28, d = 29;
    while (len_base[l] > static_cast<int>(len)) --l;
    while (dist_base[d] > static_cast<int>(dist)) --d;
    symbol(257 + l), bits(static_cast<uint32_t>(len) - len_base[l], len_extra[l]);
    code(d, 5), bits(static_cast<uint32_t>(dist) - dist_base[d], dist_extra[d]);
    for (size_t k = 1; k < len && i + k + 4 <= n; ++k) last[hash(i + k)] = i + k;
    i += len;
  }
  symbol(256);
  if (fill) bits(0, 8 - fill);
  return out;
}

struct Entry {
  std::string name;
  std::vector<uint8_t> data;
};

inline bool write(const wchar_t* path, const std::vector<Entry>& entries) {
  std::vector<uint8_t> head, dir;
  auto put = [](std::vector<uint8_t>& v, uint32_t x, int bytes) {
    for (int i = 0; i < bytes; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
  };
  SYSTEMTIME t;
  GetLocalTime(&t);
  const uint32_t dos_time = t.wHour << 11 | t.wMinute << 5 | t.wSecond / 2;
  const uint32_t dos_date = (t.wYear - 1980) << 9 | t.wMonth << 5 | t.wDay;
  HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  bool ok = true;
  uint32_t at = 0;
  auto out = [&](const void* p, size_t n) {
    DWORD done = 0;
    ok = ok && WriteFile(f, p, static_cast<DWORD>(n), &done, nullptr) && done == n;
    at += static_cast<uint32_t>(n);
  };
  for (const Entry& e : entries) {
    const uint32_t crc = crc32(e.data.data(), e.data.size()), size = static_cast<uint32_t>(e.data.size()), start = at;
    const std::vector<uint8_t> packed = deflate(e.data.data(), e.data.size());
    const bool pack = packed.size() < e.data.size();
    const std::vector<uint8_t>& body = pack ? packed : e.data;
    const uint32_t stored = static_cast<uint32_t>(body.size());
    auto common = [&](std::vector<uint8_t>& v) {  // version needed .. extra length: the same in both headers
      put(v, 20, 2), put(v, 0, 2), put(v, pack ? 8 : 0, 2), put(v, dos_time, 2), put(v, dos_date, 2);
      put(v, crc, 4), put(v, stored, 4), put(v, size, 4), put(v, static_cast<uint32_t>(e.name.size()), 2), put(v, 0, 2);
    };
    head.clear();
    put(head, 0x04034b50, 4);
    common(head);
    out(head.data(), head.size());
    out(e.name.data(), e.name.size());
    if (stored) out(body.data(), stored);
    put(dir, 0x02014b50, 4), put(dir, 20, 2);
    common(dir);
    put(dir, 0, 2), put(dir, 0, 2), put(dir, 0, 2), put(dir, 0, 4), put(dir, start, 4);
    dir.insert(dir.end(), e.name.begin(), e.name.end());
  }
  const uint32_t dir_at = at, dir_size = static_cast<uint32_t>(dir.size()), n = static_cast<uint32_t>(entries.size());
  put(dir, 0x06054b50, 4), put(dir, 0, 2), put(dir, 0, 2), put(dir, n, 2), put(dir, n, 2);
  put(dir, dir_size, 4), put(dir, dir_at, 4), put(dir, 0, 2);
  out(dir.data(), dir.size());
  CloseHandle(f);
  if (!ok) DeleteFileW(path);
  return ok;
}

}  // namespace core::zip_store
