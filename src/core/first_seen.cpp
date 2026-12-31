#include "core/first_seen.h"

#include <cstring>

namespace core {

FirstSeen::FirstSeen(uint32_t capacity_pow2) {
  uint32_t n = 16;
  while (n < capacity_pow2) n <<= 1;
  slots_ = new uint64_t[n];
  mask_ = n - 1;
  clear();
}

FirstSeen::~FirstSeen() { delete[] slots_; }

void FirstSeen::clear() {
  std::memset(slots_, 0, sizeof(uint64_t) * (mask_ + 1));
  size_ = 0;
  dropped_ = 0;
  has_zero_ = false;
}

bool FirstSeen::insert(uint64_t key) {
  if (key == 0) {  // 0 marks an empty slot; tracked apart
    if (has_zero_) return false;
    if (size_ >= (mask_ + 1) / 2) return ++dropped_, false;
    has_zero_ = true;
    ++size_;
    return true;
  }
  uint32_t i = static_cast<uint32_t>(key ^ (key >> 32)) & mask_;
  while (slots_[i] != 0) {
    if (slots_[i] == key) return false;
    i = (i + 1) & mask_;
  }
  if (size_ >= (mask_ + 1) / 2) {  // keep probing short: at most half full
    ++dropped_;
    return false;
  }
  slots_[i] = key;
  ++size_;
  return true;
}

bool FirstSeen::contains(uint64_t key) const {
  if (key == 0) return has_zero_;
  uint32_t i = static_cast<uint32_t>(key ^ (key >> 32)) & mask_;
  while (slots_[i] != 0) {
    if (slots_[i] == key) return true;
    i = (i + 1) & mask_;
  }
  return false;
}

uint64_t hash_words(const int32_t* words, int count) {
  uint64_t h = 1469598103934665603ull;
  for (int i = 0; i < count; ++i) {
    uint32_t w = static_cast<uint32_t>(words[i]);
    for (int b = 0; b < 4; ++b) {
      h ^= (w >> (8 * b)) & 0xff;
      h *= 1099511628211ull;
    }
  }
  return h;
}

}  // namespace core
