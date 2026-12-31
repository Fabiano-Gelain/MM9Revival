#include "core/frame_stats.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "core/log.h"

namespace core::frame_stats {
namespace {

struct Counter {
  char name[24];
  uint32_t calls;
  double ms;
  uint64_t amount;
  uint32_t total_calls;
  double total_ms;
  uint64_t total_amount;
};

Counter g_counters[kMaxCounters];
int g_count = 0;
double g_threshold = 100.0;
double g_frame_start = -1.0;
std::atomic<uint32_t> g_frames{0};  // read by frames() from other threads
uint32_t g_stalls = 0;
double g_worst = 0.0;
double g_stall_ms = 0.0;

}  // namespace

void configure(double threshold_ms) { g_threshold = threshold_ms; }

double now_ms() {
  static const double freq = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(f.QuadPart) / 1000.0;
  }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return static_cast<double>(t.QuadPart) / freq;
}

int counter(const char* name) {
  for (int i = 0; i < g_count; ++i)
    if (std::strcmp(g_counters[i].name, name) == 0) return i;
  if (g_count == kMaxCounters) return -1;
  Counter& c = g_counters[g_count];
  std::memset(&c, 0, sizeof(c));
  std::snprintf(c.name, sizeof(c.name), "%s", name);
  return g_count++;
}

void add(int id, double ms, uint64_t amount) {
  if (id < 0 || id >= g_count) return;
  Counter& c = g_counters[id];
  ++c.calls;
  c.ms += ms;
  c.amount += amount;
}

bool frame_end(double now) {
  bool logged = false;
  if (g_frame_start >= 0.0) {
    const double ms = now - g_frame_start;
    ++g_frames;
    if (ms > g_worst) g_worst = ms;
    if (ms >= g_threshold) {
      ++g_stalls;
      g_stall_ms += ms;
      char line[1024];
      int len = std::snprintf(line, sizeof(line), "stall: frame %u took %.0f ms", g_frames.load(), ms);
      double counted = 0.0;
      for (int i = 0; i < g_count && len > 0 && len < int(sizeof(line)); ++i) {
        const Counter& c = g_counters[i];
        if (!c.calls) continue;
        counted += c.ms;
        len += std::snprintf(line + len, sizeof(line) - len, "; %s %u calls %.1f ms", c.name, c.calls, c.ms);
        if (c.amount && len < int(sizeof(line)))
          len += std::snprintf(line + len, sizeof(line) - len, " (%llu)", static_cast<unsigned long long>(c.amount));
      }
      if (len > 0 && len < int(sizeof(line)))
        std::snprintf(line + len, sizeof(line) - len, "; other %.1f ms", ms > counted ? ms - counted : 0.0);
      CORE_LOG("%s", line);
      logged = true;
    }
  }
  for (int i = 0; i < g_count; ++i) {
    Counter& c = g_counters[i];
    c.total_calls += c.calls;
    c.total_ms += c.ms;
    c.total_amount += c.amount;
    c.calls = 0;
    c.ms = 0.0;
    c.amount = 0;
  }
  g_frame_start = now;
  return logged;
}

uint32_t frames() { return g_frames.load(); }

void log_totals() {
  CORE_LOG("stall totals: %u frames, %u stalls (%.0f ms in stalls), worst frame %.0f ms", g_frames.load(), g_stalls,
           g_stall_ms, g_worst);
  for (int i = 0; i < g_count; ++i) {
    const Counter& c = g_counters[i];
    const uint32_t calls = c.total_calls + c.calls;
    if (!calls) continue;
    CORE_LOG("stall totals: %s %u calls %.1f ms (%llu)", c.name, calls, c.total_ms + c.ms,
             static_cast<unsigned long long>(c.total_amount + c.amount));
  }
}

void reset() {
  g_count = 0;
  g_frame_start = -1.0;
  g_frames = 0;
  g_stalls = 0;
  g_worst = g_stall_ms = 0.0;
}

}  // namespace core::frame_stats
