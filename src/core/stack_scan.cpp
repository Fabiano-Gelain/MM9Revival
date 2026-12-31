#include "core/stack_scan.h"

#include <intrin.h>

namespace core::stack_scan {

bool after_call(uintptr_t a, uintptr_t lo) {
  const uint8_t* p = reinterpret_cast<const uint8_t*>(a);
  if (a >= lo + 5 && p[-5] == 0xe8) return true;  // call rel32
  if (a >= lo + 2 && p[-2] == 0xff) {
    const uint8_t m = p[-1];
    if ((m & 0xf8) == 0xd0) return true;                                     // call reg
    if ((m & 0xf8) == 0x10 && (m & 7) != 4 && (m & 7) != 5) return true;    // call [reg]
  }
  if (a >= lo + 3 && p[-3] == 0xff && (p[-2] & 0xf8) == 0x50 && (p[-2] & 7) != 4) return true;  // call [reg+d8]
  if (a >= lo + 6 && p[-6] == 0xff && ((p[-5] & 0xf8) == 0x90 || p[-5] == 0x15)) return true;  // [reg+d32], [abs]
  return false;
}

int find_returns(const void* from, uint32_t max_bytes, uintptr_t lo, uintptr_t hi, bool (*skip)(uintptr_t),
                 uintptr_t* out, int max) {
  const uintptr_t* sp = static_cast<const uintptr_t*>(from);
  const uintptr_t base = __readfsdword(4);  // TEB StackBase (x86)
  int n = 0;
  for (uint32_t i = 0; i < max_bytes / 4 && n < max; ++i) {
    if (reinterpret_cast<uintptr_t>(sp + i) + 4 > base) break;
    const uintptr_t v = sp[i];
    if (v < lo + 2 || v >= hi || (skip && skip(v)) || !after_call(v, lo)) continue;
    bool dup = false;
    for (int k = 0; k < n; ++k) dup |= out[k] == v;
    if (!dup) out[n++] = v;
  }
  return n;
}

}  // namespace core::stack_scan
