#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

// Tracks sound instances a game starts and stops, to find the one that never stops: a looping instance that
// stays alive too long, or the same sound restarted in a burst. Generic: ids are opaque (instance pointers),
// names are whatever the caller has (file names); times in ms from any clock.
namespace core::sound_track {

struct Live {
  uintptr_t id = 0;
  std::string name;
  bool loop = false;
  double start_ms = 0.0;
  uintptr_t caller = 0;
  bool reported = false;  // already returned once as a long loop
};

struct Gone {
  Live live;
  double age_ms = 0.0;
};

struct NameTotals {
  int starts = 0;
  int loops = 0;
  int stops = 0;     // stopped by a call the caller reported (kill, end loop)
  int long_loops = 0;
  int bursts = 0;
};

class Tracker {
 public:
  // long_loop_ms: a loop alive this long is reported once; a burst = burst_count starts of one name within
  // burst_window_ms (reported once per window).
  Tracker(double long_loop_ms, double burst_window_ms, int burst_count)
      : long_ms_(long_loop_ms), window_ms_(burst_window_ms), burst_count_(burst_count) {}

  // A new instance. Returns the number of starts of this name inside the window when that number just reached
  // burst_count (a burst to report), else 0.
  int start(uintptr_t id, const std::string& name, bool loop, double now, uintptr_t caller) {
    Live l;
    l.id = id;
    l.name = name;
    l.loop = loop;
    l.start_ms = now;
    l.caller = caller;
    live_[id] = l;
    NameTotals& t = totals_[name];
    ++t.starts;
    if (loop) ++t.loops;
    std::vector<double>& times = recent_[name];
    times.push_back(now);
    size_t keep = 0;
    while (keep < times.size() && now - times[keep] > window_ms_) ++keep;
    times.erase(times.begin(), times.begin() + static_cast<std::ptrdiff_t>(keep));
    if (static_cast<int>(times.size()) == burst_count_) {
      ++t.bursts;
      return burst_count_;
    }
    return 0;
  }

  // An explicit stop (kill or end of loop) of a tracked instance; false if the id is unknown. `remove` drops it
  // (killed); an end-of-loop keeps it until it vanishes from a scan.
  bool stop(uintptr_t id, double now, bool remove, Gone* out) {
    auto it = live_.find(id);
    if (it == live_.end()) return false;
    ++totals_[it->second.name].stops;
    if (out) {
      out->live = it->second;
      out->age_ms = now - it->second.start_ms;
    }
    if (remove) live_.erase(it);
    return true;
  }

  // The ids alive now (the game's own list). Tracked ids missing from it are dropped and returned in `gone`;
  // loops alive for long_loop_ms or more are returned once in `long_loops`.
  void scan(const std::vector<uintptr_t>& alive, double now, std::vector<Gone>* gone, std::vector<Gone>* long_loops) {
    std::map<uintptr_t, bool> present;
    for (uintptr_t a : alive) present[a] = true;
    for (auto it = live_.begin(); it != live_.end();) {
      if (!present.count(it->first)) {
        if (gone) gone->push_back({it->second, now - it->second.start_ms});
        it = live_.erase(it);
        continue;
      }
      Live& l = it->second;
      if (l.loop && !l.reported && now - l.start_ms >= long_ms_) {
        l.reported = true;
        ++totals_[l.name].long_loops;
        if (long_loops) long_loops->push_back({l, now - l.start_ms});
      }
      ++it;
    }
  }

  const std::map<uintptr_t, Live>& live() const { return live_; }
  const std::map<std::string, NameTotals>& totals() const { return totals_; }

 private:
  double long_ms_, window_ms_;
  int burst_count_;
  std::map<uintptr_t, Live> live_;
  std::map<std::string, NameTotals> totals_;
  std::map<std::string, std::vector<double>> recent_;
};

}  // namespace core::sound_track
