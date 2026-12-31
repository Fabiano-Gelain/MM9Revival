#pragma once

namespace mm9r::load_anim {

// G4a: dead monsters stand up for a frame and replay their death sounds after a save load (stock bug,
// docs/research/saves_state.md "Dead monsters on load").
// Cause: models animate on a tracker of the game's own (object.lto animator +0x30), which the engine does not save;
// the engine restores only the main tracker (lithtech.exe 0x42d7e7). After the load the game asks again for the
// death animation (object.lto 0x1001f330 -> ServerModelLT::SetCurAnim): it restarts at time 0 and goes to the
// client, the first long frame plays it through with its sound keys, the body falls and sinks.
// Fix ([Fixes] LoadAnimTime, default on): the first animation the game asks for an object restored by the load,
// when it does not loop and the character's IsDead (vtable +0x25c) says dead, is set to its last keyframe on the
// game's and the main tracker (ServerModelLT::SetCurAnimTime: no keys, the client is told). Within 60 scenes of
// the world load.
// anim_set meter (heavy): logs every server animation change / time set and tracker animation set after each
// world load (first [Debug] AnimSetMax calls, 3000).
void install(bool meter);

}  // namespace mm9r::load_anim
