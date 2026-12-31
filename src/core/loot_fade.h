#pragma once

namespace core::loot_fade {

// Fade-in of a dropped loot bag (docs/research/items.md "Loot bags"). The game adds step * 0.5 per update, but an
// object is updated only when 0.01 s have been counted down in whole steps, so short steps make the fade slower.
constexpr float kUpdateEvery = 0.01f, kGameRate = 0.5f;
constexpr float kFadeSeconds = 0.5f;

// Time from one update to the next.
constexpr float between_updates(float step) {
  if (step <= 0) return 0;
  int steps = 1;
  while (steps < 100 && steps * step < kUpdateEvery * 0.999f) ++steps;
  return steps * step;
}

// Alpha to set before the game's own update adds its step * 0.5.
constexpr float before_update(float alpha, float step) {
  const float next = alpha + between_updates(step) / kFadeSeconds - step * kGameRate;
  return next <= alpha ? alpha : next < 1.0f ? next : 1.0f;
}

}  // namespace core::loot_fade
