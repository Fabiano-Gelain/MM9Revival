#pragma once

namespace mm9r::sun_clock {

// Sun by the game clock (F5.6b1, docs/research/day_night.md): on maps with day and night (the world's
// NightLightScale, from the object cshell's day/night step
// 0x100a7240 runs with, hooked) whose engine sun is off (no StaticSunLight: color 0 at
// the world's first scene), the engine sun (RenderStruct +0x130 direction, +0x13c color) is written before every
// scene from the clock: core::sun_rule path (D228), 0.25-degree steps blended (D229, D237), color x day weight (night 0,
// D235); at night the moon instead (F5.6b2b: the arc 12 h later; [Render] Moon, MoonColor, MoonStrength,
// MoonAmbient). Character light and our shadows read the engine sun, so they follow. What the engine had is put
// back when a world ends while our value is still there.
// F5.6z (D271-D279): the clock sun is archived ([Render] SunClock 0 by default); on the same maps a fixed sun per world
// is written instead ([Render] FixedSun 1, FixedSunNight 75, FixedSunLow 30, FixedSunHigh 65): one direction, color
// and shadows x 1 by day and x 0.75 at night.
// [Render] SunClock (0), SunColor (255,240,215), SunStrength (60, percent), SunRise (5), SunSet (18),
// SunHigh (65 deg), SunTiltZ (1 or -1), SunBlendMs (1000),
// SunStep100 (25 = 0.25 deg; 0 = continuous). [Debug] SunClockKey (F2: our sun off/on),
// ClockStepKey (F3: game clock +1 hour). Log: `sun_clock:` lines.
void install();
// F5.6b2 (D230, D241): the day ambient of our sun (core::sun_rule::day_ambient: 1 at night, [Render] SunAmbient
// percent at full day; 1 when our sun is off): the floor's baked light and the characters' light grid are scaled by it.
// The per-pixel world sun goes to ddraw11::set_world_sun before every scene ([Render] WorldSun, 1).
float day_ambient();
// F5.6b2b: the moon's weight (core::sun_rule::moon_weight) while the moon is our light, else 0.
float moon_weight();
// F5.6z (D276): the current world has day and night (its NightLightScale is not white); dungeons and interiors keep
// the day's shadow strength at every hour.
bool day_night_world();

}  // namespace mm9r::sun_clock
