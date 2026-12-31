#pragma once
// Latest writer of an output buffer (F5.6j1 lamp fix): the engine reuses its model vertex output buffers between
// light calls of different models, so a record "this range holds vertices of call X" is only true until another
// call writes into it. Every call is recorded; a new range cuts the older ones it covers, so find() always names the
// last call that wrote an address. A range with set < 0 is a call without lamps (its vertices take none).
#include <cstddef>
#include <cstdint>
#include <vector>

namespace core::write_ranges {

struct Range {
  uintptr_t lo, hi;      // output bytes [lo, hi)
  const uint8_t* src;    // source vertex of the vertex at lo (src_stride apart), may be null
  float set;             // lamp set id; < 0 = none
};

// Records r: older ranges inside it are dropped, ones that overlap one end are trimmed (their src moved along), one
// that holds it whole is split in two. A part that would not start on a vertex of its own stride is dropped.
inline void add(std::vector<Range>& v, const Range& r, size_t stride, size_t src_stride) {
  if (r.hi <= r.lo) return;
  const size_t n = v.size();
  for (size_t i = 0; i < n; ++i) {
    Range& o = v[i];
    if (o.hi <= r.lo || o.lo >= r.hi) continue;
    if (o.lo >= r.lo && o.hi <= r.hi) {
      o.lo = o.hi = 0;
      continue;
    }
    if (o.lo < r.lo && o.hi > r.hi) {  // split: the right part after r
      const uintptr_t skip = r.hi - o.lo;
      if (skip % stride == 0) {
        Range right = o;
        right.lo = r.hi;
        if (right.src) right.src += skip / stride * src_stride;
        v.push_back(right);
      }
      v[i].hi = r.lo;
      continue;
    }
    if (o.lo < r.lo) {
      o.hi = r.lo;
    } else {  // o.hi > r.hi: its front is covered
      const uintptr_t skip = r.hi - o.lo;
      if (skip % stride) {
        o.lo = o.hi = 0;
        continue;
      }
      if (o.src) o.src += skip / stride * src_stride;
      o.lo = r.hi;
    }
  }
  v.push_back(r);
}

// Index of the range that holds a (only one can, once add() has run), or -1.
inline int find(const std::vector<Range>& v, uintptr_t a) {
  for (size_t k = v.size(); k-- > 0;)
    if (a >= v[k].lo && a < v[k].hi) return static_cast<int>(k);
  return -1;
}

}  // namespace core::write_ranges
