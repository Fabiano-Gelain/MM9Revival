#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

// Hidden scenery census (F5.5ib6): which drawn things (models, world polygons) leave no sample in the final depth of a
// view, over several frames, and how often a hidden one shows up in the next frame. No engine or GPU code here.
namespace core::occl_items {

enum Kind : uint32_t { kChar, kProp, kLightmapped, kOnePass, kOther, kKinds };

struct Item {
  Kind kind = kOther;
  uint32_t frames = 0, visible = 0;  // frames drawn, frames with a sample
  uint32_t last = 0;                 // last frame drawn (1 = first)
  uint32_t hidden_run = 0;           // frames hidden in a row, up to the last one
  uint32_t draws = 0, tris = 0;      // of the frame under way
  uint64_t samples = 0;
};

struct Totals {
  uint64_t items = 0, hidden = 0, draws = 0, draws_hidden = 0, tris = 0, tris_hidden = 0;
  // Things hidden the frame before (pop) or for kLong frames and more (pop_long) that show samples now.
  uint64_t pop = 0, pop_samples = 0, pop_long = 0, pop_long_samples = 0, samples = 0;
};

class Table {
 public:
  static constexpr uint32_t kLong = 8;
  void add(const void* p, Kind kind, uint64_t samples, uint32_t tris) {
    Item& it = items_[p];
    if (it.last != frame_) {
      if (it.last + 1 != frame_) it.hidden_run = 0;  // not drawn the frame before: nothing known about it
      it.last = frame_, it.kind = kind, it.draws = it.tris = 0, it.samples = 0;
      seen_.push_back(p);
    }
    ++it.draws, it.tris += tris, it.samples += samples;
  }
  // Draws of no known thing: counted one by one, never hidden as a thing.
  void add_other(uint64_t samples, uint32_t tris) {
    Totals& t = totals_[kOther];
    ++t.items, ++t.draws, t.tris += tris, t.samples += samples;
    if (!samples) ++t.hidden, ++t.draws_hidden, t.tris_hidden += tris;
  }
  void end_frame() {
    for (const void* p : seen_) {
      Item& it = items_[p];
      Totals& t = totals_[it.kind];
      ++it.frames, ++t.items, t.draws += it.draws, t.tris += it.tris, t.samples += it.samples;
      if (it.samples) {
        ++it.visible;
        if (it.hidden_run) ++t.pop, t.pop_samples += it.samples;
        if (it.hidden_run >= kLong) ++t.pop_long, t.pop_long_samples += it.samples;
        it.hidden_run = 0;
      } else {
        ++it.hidden_run, ++t.hidden, t.draws_hidden += it.draws, t.tris_hidden += it.tris;
      }
    }
    seen_.clear();
    ++frame_;
  }
  uint32_t frames() const { return frame_ - 1; }
  const Totals& totals(Kind k) const { return totals_[k]; }
  // Things drawn in at least min_frames frames and hidden in all of them.
  template <class F>
  void each_hidden(uint32_t min_frames, F&& fn) const {
    for (const auto& i : items_)
      if (i.second.frames >= min_frames && !i.second.visible) fn(i.first, i.second.kind);
  }

 private:
  std::unordered_map<const void*, Item> items_;
  std::vector<const void*> seen_;
  Totals totals_[kKinds];
  uint32_t frame_ = 1;
};

// Set of pointers, one or two memory reads per question (asked for every polygon of the visible list).
class PtrSet {
 public:
  void build(const std::vector<const void*>& v) {
    size_t n = 64;
    while (n < v.size() * 4) n *= 2;
    slots_.assign(n, 0), count_ = 0;
    for (const void* p : v) {
      if (!p || has(p)) continue;
      size_t i = home(p);
      while (slots_[i]) i = (i + 1) & (n - 1);
      slots_[i] = reinterpret_cast<uintptr_t>(p), ++count_;
    }
  }
  bool has(const void* p) const {
    if (slots_.empty()) return false;
    for (size_t i = home(p);; i = (i + 1) & (slots_.size() - 1)) {
      if (slots_[i] == reinterpret_cast<uintptr_t>(p)) return p != nullptr;
      if (!slots_[i]) return false;
    }
  }
  size_t size() const { return count_; }

 private:
  size_t home(const void* p) const {
    return ((static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)) >> 2) * 2654435761u >> 8) & (slots_.size() - 1);
  }
  std::vector<uintptr_t> slots_;
  size_t count_ = 0;
};

}  // namespace core::occl_items
