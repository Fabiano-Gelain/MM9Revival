#pragma once

#include <cstdint>

namespace core {

// Remembers 64-bit keys so a meter logs each distinct item once (a draw rectangle, a call site).
// Fixed capacity, no allocation after construction; once full, new keys are counted as dropped.
// Not thread-safe: one instance per thread.
class FirstSeen {
 public:
  explicit FirstSeen(uint32_t capacity_pow2 = 4096);
  ~FirstSeen();
  FirstSeen(const FirstSeen&) = delete;
  FirstSeen& operator=(const FirstSeen&) = delete;

  // True the first time `key` is seen while there is room; false when already seen or full (dropped).
  bool insert(uint64_t key);
  // True when `key` was inserted before (no change).
  bool contains(uint64_t key) const;
  uint32_t size() const { return size_; }
  uint32_t dropped() const { return dropped_; }
  void clear();

 private:
  uint64_t* slots_;
  uint32_t mask_;
  uint32_t size_ = 0;
  uint32_t dropped_ = 0;
  bool has_zero_ = false;
};

// FNV-1a over 32-bit words, for building keys from small structs.
uint64_t hash_words(const int32_t* words, int count);

}  // namespace core
