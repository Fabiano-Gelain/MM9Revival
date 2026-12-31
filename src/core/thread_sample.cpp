#include "core/thread_sample.h"

#include <cstring>
#include <vector>

#include "core/stack_scan.h"

namespace core::thread_sample {
namespace {

// Base of the executable image holding a, or 0.
uintptr_t image_code_base(uintptr_t a) {
  MEMORY_BASIC_INFORMATION mi;
  if (a < 0x10000 || !VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof(mi))) return 0;
  if (mi.Type != MEM_IMAGE || mi.State != MEM_COMMIT) return 0;
  const DWORD exec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  if (!(mi.Protect & exec)) return 0;
  return reinterpret_cast<uintptr_t>(mi.AllocationBase);
}

}  // namespace

bool take(HANDLE thread, uint32_t max_bytes, Sample* out) {
  *out = Sample{};
  static std::vector<uintptr_t> buf;
  buf.resize(max_bytes / 4);
  CONTEXT ctx = {};
  ctx.ContextFlags = CONTEXT_CONTROL;
  if (SuspendThread(thread) == static_cast<DWORD>(-1)) return false;
  size_t words = 0;
  if (GetThreadContext(thread, &ctx)) {
    // The committed stack region above esp (VirtualQuery is a system call: safe while suspended).
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery(reinterpret_cast<void*>(ctx.Esp), &mi, sizeof(mi))) {
      const uintptr_t end = reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize;
      words = (end - ctx.Esp) / 4;
      if (words > buf.size()) words = buf.size();
      std::memcpy(buf.data(), reinterpret_cast<void*>(ctx.Esp), words * 4);
    }
  }
  ResumeThread(thread);
  if (!ctx.Eip) return false;
  out->eip = ctx.Eip;
  for (size_t i = 0; i < words && out->count < 16; ++i) {
    const uintptr_t v = buf[i];
    const uintptr_t lo = image_code_base(v);
    if (!lo || !core::stack_scan::after_call(v, lo)) continue;
    bool dup = false;
    for (int k = 0; k < out->count; ++k) dup |= out->returns[k] == v;
    if (!dup) out->returns[out->count++] = v;
  }
  return true;
}

}  // namespace core::thread_sample
