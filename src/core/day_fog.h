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

// Dawn (5:00 to 6:00) and dusk (17:00 to 18:00): the game blends its light over these hours but swaps the two fogs at
// once. Share of the day fog, 0..1.
constexpr float day_weight(int hour, int minute, int second) {
  if (hour != 5 && hour != 17) return hour > 5 && hour < 17 ? 1.0f : 0.0f;
  const float t = (float(minute) * 60.0f + float(second)) / 3600.0f;
  const float in = t < 0 ? 0.0f : t > 1 ? 1.0f : t;
  return hour == 5 ? in : 1.0f - in;
}

struct Fog {
  float start = 0, end = 0, sky_start = 0, sky_end = 0;
  float rgb[3] = {};  // 0..255
};

// Color of the haze halfway through, and how much of it is mixed in there. In the dark half it fades sooner:
// far land in a warm haze seems to glow under a black sky.
struct Glow {
  float rgb[3];
  float amount;
};
constexpr Glow kDawn = {{150.0f, 104.0f, 104.0f}, 0.65f};
constexpr Glow kDusk = {{172.0f, 98.0f, 58.0f}, 0.7f};

// Fog at day share w. The sky fog goes by the sky polygons' depth, which says nothing about how covered the sky looks:
// a range far longer than any depth gives the whole sky the same cover instead.
constexpr float kSkyRange = 1.0e6f;
constexpr Fog blend(const Fog& night, const Fog& day, float w, const Glow* glow) {
  Fog f;
  f.start = night.start + (day.start - night.start) * w;
  f.end = night.end + (day.end - night.end) * w;
  const float cover = (day.sky_start < kSkyClear ? w : 0.0f) + (night.sky_start < kSkyClear ? 1.0f - w : 0.0f);
  f.sky_start = -cover * kSkyRange;
  f.sky_end = f.sky_start + kSkyRange;
  const float n = w < 0.5f ? 2.0f * w : 1.0f;
  const float dark = n * n * (3.0f - 2.0f * n);
  const float g = glow ? glow->amount * 4.0f * w * (1.0f - w) * dark : 0.0f;
  for (int i = 0; i < 3; ++i) {
    const float c = night.rgb[i] + (day.rgb[i] - night.rgb[i]) * w;
    f.rgb[i] = c + (glow ? (glow->rgb[i] - c) * g : 0.0f);
  }
  return f;
}

}  // namespace core::day_fog
