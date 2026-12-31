#pragma once

#include <cstdint>
#include <unordered_map>

namespace core::color_carry {

// Byte-stored colors written from floats. Some engines keep an object's color as 4 bytes and convert on the
// way in (byte = chop(value * 255)) and out (value = byte / 255). Code that fades a color step by step
// ("alpha += dt * rate" through get/set) loses every change smaller than 1/255 per step: with short steps
// (high frame rates) the fade stops. A Table remembers the exact float last written per object and channel
// and hands it back on the next read while the stored byte still matches it (nobody else changed it).

// The byte an engine stores for a value: chop(value * 255) in double (a float times 255 is exact in double,
// as in x87 extended precision), kept to 0..255 as an 8-bit store of a small int would wrap otherwise.
inline uint8_t to_byte(float v) {
  const double s = static_cast<double>(v) * 255.0;
  const long long i = static_cast<long long>(s);  // chop toward zero
  return static_cast<uint8_t>(i);                 // low 8 bits, as the engine's byte store
}

struct Entry {
  float exact[4];
  uint8_t bytes[4];
};

class Table {
 public:
  explicit Table(size_t max_entries = 8192) : max_(max_entries) {}

  // After the engine stored `in` (r, g, b, a) as `stored` bytes for object `key`.
  void on_set(uintptr_t key, const float* in, const uint8_t* stored) {
    bool frac = false;
    for (int k = 0; k < 4; ++k) frac |= static_cast<double>(in[k]) * 255.0 != static_cast<double>(stored[k]);
    if (!frac) {  // whole bytes: nothing to carry
      map_.erase(key);
      return;
    }
    if (map_.size() >= max_ && map_.find(key) == map_.end()) map_.clear();
    Entry& e = map_[key];
    for (int k = 0; k < 4; ++k) e.exact[k] = in[k], e.bytes[k] = stored[k];
  }

  // A read of object `key` whose bytes are `current`; `out` holds the engine's byte / 255 values and gets the
  // exact ones for channels whose byte is still the one stored with them. Returns the channels replaced.
  int on_get(uintptr_t key, const uint8_t* current, float* out) const {
    const auto it = map_.find(key);
    if (it == map_.end()) return 0;
    int n = 0;
    for (int k = 0; k < 4; ++k) {
      if (current[k] == it->second.bytes[k] && to_byte(it->second.exact[k]) == current[k]) {
        out[k] = it->second.exact[k];
        ++n;
      }
    }
    return n;
  }

  void clear() { map_.clear(); }
  size_t size() const { return map_.size(); }

 private:
  size_t max_;
  std::unordered_map<uintptr_t, Entry> map_;
};

}  // namespace core::color_carry
