#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace core {

// Memo of a pure per-call computation keyed by its exact input bytes (F5.5d): a static prop gets the same model
// light every frame, so the second time the same inputs come the stored outputs are given back unchanged. The key is
// compared byte for byte (never a hash alone), so a hit gives exactly what the computation would give again. Inputs
// that change (a walking character, a flickering light) only cost the compare and a copy.
class InputMemo {
 public:
  struct Span {
    const void* p;
    size_t n;
  };

  explicit InputMemo(size_t max_entries = 2048) : max_(max_entries) {}

  // Outputs (n_out words) stored for `id`. hit = they were made from the same key bytes and are valid as they are;
  // otherwise the key is stored and the caller must fill all n_out words before the next get.
  uint32_t* get(uint64_t id, const Span* key, int nkey, size_t n_out, bool& hit) {
    size_t len = 0;
    for (int i = 0; i < nkey; ++i) len += key[i].n;
    auto it = map_.find(id);
    if (it != map_.end()) {
      Entry& e = it->second;
      if (e.key.size() == len && e.out.size() == n_out && same(e.key.data(), key, nkey)) {
        ++hits;
        hit = true;
        return e.out.data();
      }
    } else {
      if (map_.size() >= max_) {
        map_.clear();
        ++resets;
      }
      it = map_.emplace(id, Entry{}).first;
    }
    Entry& e = it->second;
    e.key.resize(len);
    size_t at = 0;
    for (int i = 0; i < nkey; ++i) {
      if (key[i].n) std::memcpy(e.key.data() + at, key[i].p, key[i].n);
      at += key[i].n;
    }
    e.out.resize(n_out);
    ++misses;
    hit = false;
    return e.out.data();
  }

  void clear() { map_.clear(); }
  size_t size() const { return map_.size(); }

  uint64_t hits = 0, misses = 0, resets = 0;

 private:
  struct Entry {
    std::vector<uint8_t> key;
    std::vector<uint32_t> out;
  };

  static bool same(const uint8_t* stored, const Span* key, int nkey) {
    for (int i = 0; i < nkey; ++i) {
      if (key[i].n && std::memcmp(stored, key[i].p, key[i].n)) return false;
      stored += key[i].n;
    }
    return true;
  }

  size_t max_;
  std::unordered_map<uint64_t, Entry> map_;
};

}  // namespace core
