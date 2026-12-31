#pragma once

#include <cstdint>

namespace core::day_fog {

// Day and night fog of a map (docs/research/day_night.md "Day and night fog"). The game compares the 12-hour clock
// with 5, so 12:xx counts as night and 0:xx as day; here the same hours (5 to 16 = day) on the 24-hour clock.
constexpr bool is_night(int hour) { return hour < 5 || hour >= 17; }

enum class Switch { none, on, off };

// What the map's weather object has to do now: on = its day fog, off = its night fog.
constexpr Switch decide(bool on, bool off_at_night, bool on_at_night, int hour) {
  if (hour < 0 || hour > 23) return Switch::none;
  const bool night = is_night(hour);
  if (off_at_night && on == night) return on ? Switch::off : Switch::on;
  if (on_at_night && !off_at_night && on != night) return on ? Switch::off : Switch::on;
  return Switch::none;
}

// Far clip distance: a fog that covers the sky too hides the cut, so its end is enough; under a clear sky the land is
// drawn up to `draw_far`. Never nearer than the game's own distance. draw_far 0 = the game's.
constexpr float kSkyClear = 1000.0f;  // sky fog that starts from here on leaves the sky clear
constexpr float far_z(float game_far, bool fog_on, float fog_end, float sky_fog_start, float draw_far) {
  if (draw_far <= 0) return game_far;
  const float want = fog_on && sky_fog_start < kSkyClear ? (fog_end < draw_far ? fog_end : draw_far) : draw_far;
  return want > game_far ? want : game_far;
}

}  // namespace core::day_fog
