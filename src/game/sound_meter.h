#pragma once

namespace mm9r::sound_meter {

// F5.9 sound meter (docs/research/audio.md), read-only. Finds the sound that never stops:
// - engine side (lithtech.exe client sound manager): each instance created (file name, PlaySound flags, loop),
//   killed (server message) or told to end its loop; the manager's live list scanned once a second: loops alive
//   >= [Debug] SoundLongLoopMs (10000) and one file started SoundBurst (4) times within 2 s are logged with the
//   caller; every live instance is listed at each mark key.
// - Miles side (mss32 imports of lithtech.exe): loop counts, start/resume/stop/end per sample handle; a sample
//   that plays a loop with no live engine instance owning it is logged as an orphan.
void install();
void finish();

}  // namespace mm9r::sound_meter
