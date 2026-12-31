#include "core/frametime_stats.h"

#include <cmath>
#include <cstring>

#include "core/log.h"

namespace core::frametime_stats {
namespace {

constexpr double kBinMs = 0.05;
constexpr int kBins = 2000;  // 0..100 ms; longer intervals land in the last bin (max is exact)

struct Acc {
  const char* label;
  uint32_t frames;
  double sum, sumsq, max;
  uint32_t over20;
  uint32_t waits;
  double over_sum, over_max;
  uint32_t bins[kBins];
};

double g_window_ms = 60000.0;
const char* g_label = "-";
Acc g_win;
Acc g_tot[kMaxLabels];
int g_ntot = 0;

void clear(Acc& a, const char* label) {
  std::memset(&a, 0, sizeof a);
  a.label = label;
}

void add(Acc& a, double interval_ms, double overshoot_ms) {
  ++a.frames;
  a.sum += interval_ms;
  a.sumsq += interval_ms * interval_ms;
  if (interval_ms > a.max) a.max = interval_ms;
  if (interval_ms > 20.0) ++a.over20;
  int bin = static_cast<int>(interval_ms / kBinMs);
  if (bin < 0) bin = 0;
  if (bin >= kBins) bin = kBins - 1;
  ++a.bins[bin];
  if (overshoot_ms >= 0.0) {
    ++a.waits;
    a.over_sum += overshoot_ms;
    if (overshoot_ms > a.over_max) a.over_max = overshoot_ms;
  }
}

double percentile(const Acc& a, double q) {
  const uint32_t need = static_cast<uint32_t>(std::ceil(q * a.frames));
  uint32_t seen = 0;
  for (int i = 0; i < kBins; ++i) {
    seen += a.bins[i];
    if (seen >= need && seen) return (i + 0.5) * kBinMs;
  }
  return a.max;
}

Summary summarize(const Acc& a) {
  Summary s{};
  s.frames = a.frames;
  if (!a.frames) return s;
  s.avg_ms = a.sum / a.frames;
  const double var = a.sumsq / a.frames - s.avg_ms * s.avg_ms;
  s.sd_ms = var > 0.0 ? std::sqrt(var) : 0.0;
  s.p50_ms = percentile(a, 0.50);
  s.p99_ms = percentile(a, 0.99);
  s.max_ms = a.max;
  s.over_20ms = a.over20;
  s.waits = a.waits;
  s.overshoot_avg_ms = a.waits ? a.over_sum / a.waits : 0.0;
  s.overshoot_max_ms = a.over_max;
  return s;
}

void log_acc(const char* what, const Acc& a) {
  if (!a.frames) return;
  const Summary s = summarize(a);
  CORE_LOG("%s: %s: %u frames in %.1f s (%.2f fps), interval avg %.2f p50 %.2f p99 %.2f max %.1f sd %.2f ms, "
           "> 20 ms %u; limiter waits %u, overshoot avg %.3f max %.3f ms",
           what, a.label, s.frames, a.sum / 1000.0, 1000.0 * s.frames / a.sum, s.avg_ms, s.p50_ms, s.p99_ms,
           s.max_ms, s.sd_ms, s.over_20ms, s.waits, s.overshoot_avg_ms, s.overshoot_max_ms);
}

Acc* total_for(const char* label) {
  for (int i = 0; i < g_ntot; ++i)
    if (std::strcmp(g_tot[i].label, label) == 0) return &g_tot[i];
  if (g_ntot == kMaxLabels) return nullptr;
  clear(g_tot[g_ntot], label);
  return &g_tot[g_ntot++];
}

struct Init {
  Init() { clear(g_win, g_label); }
} g_init;

}  // namespace

void configure(double window_ms) { g_window_ms = window_ms; }

void set_label(const char* label) {
  if (std::strcmp(label, g_label) == 0) return;
  flush();
  g_label = label;
  g_win.label = label;
}

void frame(double interval_ms, double overshoot_ms) {
  if (interval_ms < 0.0) return;
  add(g_win, interval_ms, overshoot_ms);
  if (Acc* t = total_for(g_label)) add(*t, interval_ms, overshoot_ms);
  if (g_win.sum >= g_window_ms) flush();
}

void flush() {
  log_acc("frametime", g_win);
  clear(g_win, g_label);
}

void log_totals() {
  for (int i = 0; i < g_ntot; ++i) log_acc("frametime totals", g_tot[i]);
}

Summary current() { return summarize(g_win); }

Summary totals(const char* label) {
  for (int i = 0; i < g_ntot; ++i)
    if (std::strcmp(g_tot[i].label, label) == 0) return summarize(g_tot[i]);
  return Summary{};
}

void reset() {
  g_label = "-";
  clear(g_win, g_label);
  g_ntot = 0;
}

}  // namespace core::frametime_stats
