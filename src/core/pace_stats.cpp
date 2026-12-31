#include "core/pace_stats.h"

#include "core/log.h"

#include <cmath>
#include <cstdio>

namespace core::pace_stats {
namespace {

double g_window_ms = 60000.0;
double g_short_ms = 10.0;
Window g_win{};
Window g_tot{};

void clear(Window& w) {
  w = Window{};
  w.min_ms = 1e30;
}

void add(Window& w, double wall_ms, double game_s) {
  if (game_s <= 0.0) {
    ++w.idle_steps;
    w.idle_ms += wall_ms;
    return;
  }
  if (wall_ms > kStallMs) {
    ++w.stall_steps;
    w.stall_ms += wall_ms;
    return;
  }
  ++w.steps;
  w.wall_ms += wall_ms;
  w.game_s += game_s;
  if (wall_ms < g_short_ms) ++w.short_steps;
  if (wall_ms < w.min_ms) w.min_ms = wall_ms;
  if (wall_ms > w.max_ms) w.max_ms = wall_ms;
  const double g_ms = game_s * 1000.0;
  w.game_sq_ms += g_ms * g_ms;
  const double r = std::floor(g_ms + 0.5);
  ++w.hist[r >= Window::kHistLast ? Window::kHistLast : static_cast<int>(r)];
}

void log_window(const char* what, const Window& w) {
  if (w.stall_steps)
    CORE_LOG("%s stalls: %u steps > %.0f ms, %.1f s wall left out of the ratio", what, w.stall_steps, kStallMs,
             w.stall_ms / 1000.0);
  if (!w.steps || w.wall_ms <= 0.0) {
    if (w.idle_steps)
      CORE_LOG("%s: %.1f s idle (%u steps, game time stopped)", what, w.idle_ms / 1000.0, w.idle_steps);
    return;
  }
  const double wall_s = w.wall_ms / 1000.0;
  CORE_LOG("%s: %.1f s wall + %.1f s idle, %u steps (%.1f/s), game time %.2f s (x%.3f), steps < %.0f ms %.1f%%, "
           "step min %.2f avg %.2f max %.1f ms",
           what, wall_s, w.idle_ms / 1000.0, w.steps, w.steps / wall_s, w.game_s, w.game_s / wall_s, g_short_ms,
           100.0 * w.short_steps / w.steps, w.min_ms, w.wall_ms / w.steps, w.max_ms);
  // Game steps: spread and the whole-ms buckets holding >= 0.5% of them.
  char buf[400];
  int n = std::snprintf(buf, sizeof buf, "%s steps: game step avg %.3f sd %.3f ms;", what, 1000.0 * w.game_s / w.steps,
                        game_step_sd_ms(w));
  for (int i = 0; i <= Window::kHistLast && n > 0 && n < static_cast<int>(sizeof buf) - 24; ++i) {
    if (200.0 * w.hist[i] < w.steps) continue;
    n += std::snprintf(buf + n, sizeof buf - n, " %s%d ms %.1f%%", i == Window::kHistLast ? ">=" : "", i,
                       100.0 * w.hist[i] / w.steps);
  }
  CORE_LOG("%s", buf);
}

struct Init {
  Init() {
    clear(g_win);
    clear(g_tot);
  }
} g_init;

}  // namespace

void configure(double window_ms, double short_step_ms) {
  g_window_ms = window_ms;
  g_short_ms = short_step_ms;
}

void step(double wall_ms, double game_s) {
  if (wall_ms < 0.0) return;
  add(g_win, wall_ms, game_s);
  add(g_tot, wall_ms, game_s);
  if (g_win.wall_ms + g_win.idle_ms + g_win.stall_ms >= g_window_ms) {
    log_window("pace", g_win);
    clear(g_win);
  }
}

void flush() {
  log_window("pace", g_win);
  clear(g_win);
}

void log_totals() { log_window("pace totals", g_tot); }

double game_step_sd_ms(const Window& w) {
  if (w.steps < 2) return 0.0;
  const double mean = 1000.0 * w.game_s / w.steps;
  const double var = w.game_sq_ms / w.steps - mean * mean;
  return var > 0.0 ? std::sqrt(var) : 0.0;
}

Window current() { return g_win; }
Window totals() { return g_tot; }

void reset() {
  clear(g_win);
  clear(g_tot);
}

}  // namespace core::pace_stats
