#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace core {

// A set of memory bytes named during one frame (F5.5ib2): add() names a range, any() tells whether a range holds a
// named byte. Replaces lists of ranges that were walked whole per vertex, clip and draw. One bit per 4 bytes (vertex
// data is 4-byte aligned; an unaligned end rounds outward), kept by 4 KB page in a hash table; clear() is a counter
// step. A full table (kSlots * 3/4 pages = 12 MB named in a frame) falls back to a list, so nothing is ever lost.
class ByteMarks {
 public:
  ByteMarks() : slots_(kSlots) {}

  void clear() {
    if (++gen_ == 0) {
      for (Page& p : slots_) p.gen = 0;
      gen_ = 1;
    }
    used_ = 0;
    last_ = nullptr;
    rest_.clear();
  }

  void add(const void* p, size_t bytes) {
    if (!bytes) return;
    uintptr_t a = reinterpret_cast<uintptr_t>(p) >> 2;
    const uintptr_t e = (reinterpret_cast<uintptr_t>(p) + bytes - 1) >> 2;  // last unit
    while (a <= e) {
      const uintptr_t page = a >> kShift, end = e >> kShift == page ? e : (page << kShift) + kUnits - 1;
      Page* s = slot(page, true);
      if (s) set(*s, uint32_t(a & (kUnits - 1)), uint32_t(end & (kUnits - 1)));
      else rest_.push_back({a, end});
      if (end == e) break;
      a = end + 1;
    }
  }

  bool any(const void* p, size_t bytes) const {
    if (!bytes || (!used_ && rest_.empty())) return false;
    uintptr_t a = reinterpret_cast<uintptr_t>(p) >> 2;
    const uintptr_t e = (reinterpret_cast<uintptr_t>(p) + bytes - 1) >> 2;
    for (const Units& r : rest_)
      if (r.first <= e && a <= r.last) return true;
    while (a <= e) {
      const uintptr_t page = a >> kShift, end = e >> kShift == page ? e : (page << kShift) + kUnits - 1;
      const Page* s = const_cast<ByteMarks*>(this)->slot(page, false);
      if (s && test(*s, uint32_t(a & (kUnits - 1)), uint32_t(end & (kUnits - 1)))) return true;
      if (end == e) break;
      a = end + 1;
    }
    return false;
  }

  size_t pages() const { return used_; }

 private:
  static constexpr uint32_t kShift = 10, kUnits = 1u << kShift, kSlots = 4096;
  struct Page {
    uintptr_t key = 0;
    uint32_t gen = 0;
    uint32_t bits[kUnits / 32] = {};
  };
  struct Units {
    uintptr_t first, last;
  };

  // Bits of word w that lie in [lo, hi].
  static uint32_t mask(uint32_t w, uint32_t lo, uint32_t hi) {
    uint32_t m = ~0u;
    if (w == lo >> 5) m &= ~0u << (lo & 31);
    if (w == hi >> 5) m &= ~0u >> (31 - (hi & 31));
    return m;
  }
  static void set(Page& s, uint32_t lo, uint32_t hi) {
    for (uint32_t w = lo >> 5; w <= hi >> 5; ++w) s.bits[w] |= mask(w, lo, hi);
  }
  static bool test(const Page& s, uint32_t lo, uint32_t hi) {
    for (uint32_t w = lo >> 5; w <= hi >> 5; ++w)
      if (s.bits[w] & mask(w, lo, hi)) return true;
    return false;
  }

  Page* slot(uintptr_t page, bool insert) {
    if (last_ && last_->key == page) return last_;  // vertices come in runs
    const uint32_t h = static_cast<uint32_t>(page) * 2654435761u >> 20;
    for (uint32_t i = 0; i < kSlots; ++i) {
      Page& s = slots_[(h + i) & (kSlots - 1)];
      if (s.gen != gen_) {
        if (!insert || used_ * 4 >= kSlots * 3) return nullptr;
        s.gen = gen_, s.key = page, ++used_;
        std::memset(s.bits, 0, sizeof s.bits);
        return last_ = &s;
      }
      if (s.key == page) return last_ = &s;
    }
    return nullptr;
  }

  std::vector<Page> slots_;
  std::vector<Units> rest_;
  Page* last_ = nullptr;
  uint32_t gen_ = 1, used_ = 0;
};

}  // namespace core
