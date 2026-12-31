#include "core/mark.h"

#include <windows.h>

#include <atomic>

#include "core/frame_stats.h"
#include "core/hotkey.h"
#include "core/log.h"
#include "core/memory_log.h"

namespace core::mark {
namespace {

std::atomic<int> g_marks{0};

void on_mark_key() {
  record();
  MessageBeep(MB_ICONASTERISK);
}

}  // namespace

int record() {
  const int n = ++g_marks;
  const memory_log::Sample m = memory_log::sample();
  CORE_LOG("mark %d: frame %u; private=%u MB virtual=%u MB largest_free=%u MB", n, frame_stats::frames(), m.private_mb,
           m.virtual_used_mb, m.largest_free_mb);
  return n;
}

int count() { return g_marks.load(); }

bool start(const char* key_text) {
  if (!key_text || !*key_text) return false;  // test keys off
  if (!watch_hotkey(parse_hotkey(key_text), on_mark_key)) {
    CORE_LOG("mark: key '%s' not understood, mark key off", key_text ? key_text : "");
    return false;
  }
  CORE_LOG("mark: key %s", key_text);
  return true;
}

}  // namespace core::mark
