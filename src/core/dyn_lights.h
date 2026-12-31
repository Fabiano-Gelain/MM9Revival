#pragma once
// Per-scene light list census: an engine fills a capped list of light objects once per rendered scene. The
// tracker keeps, per pass (game view and the extra passes we render), the last list, whether it changed, the largest
// count, how often the cap was hit, and every light object seen once (for one line per new light).

#include <cstdint>
#include <unordered_set>
#include <vector>

namespace core::dyn_lights {

enum Pass : int { game = 0, sun = 1, mirror = 2, passes = 3 };
constexpr uint32_t kCap = 40;  // the engine's list size

struct PassStats {
  uint64_t calls = 0, nonempty = 0, changes = 0, at_cap = 0, sum = 0;
  uint32_t max = 0;
  std::vector<uintptr_t> last;
};

class Tracker {
 public:
  // One list as the engine left it. Returns true when it differs from the last list of the same pass (order kept).
  // `fresh` receives the objects never seen before in any pass.
  bool update(Pass p, const uintptr_t* list, uint32_t n, std::vector<uintptr_t>* fresh) {
    PassStats& s = st_[p];
    ++s.calls;
    if (n) ++s.nonempty;
    if (n >= kCap) ++s.at_cap;
    if (n > s.max) s.max = n;
    s.sum += n;
    bool changed = s.last.size() != n;
    for (uint32_t i = 0; !changed && i < n; ++i) changed = s.last[i] != list[i];
    if (changed) {
      ++s.changes;
      s.last.assign(list, list + n);
    }
    if (fresh) {
      fresh->clear();
      for (uint32_t i = 0; i < n; ++i)
        if (seen_.insert(list[i]).second) fresh->push_back(list[i]);
    }
    return changed;
  }
  const PassStats& stats(Pass p) const { return st_[p]; }
  size_t distinct() const { return seen_.size(); }
  void reset() {
    for (auto& s : st_) s = PassStats{};
    seen_.clear();
  }

 private:
  PassStats st_[passes];
  std::unordered_set<uintptr_t> seen_;
};

inline const char* pass_name(Pass p) { return p == game ? "game" : p == sun ? "sun" : "mirror"; }

}  // namespace core::dyn_lights
