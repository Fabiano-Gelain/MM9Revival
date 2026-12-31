#pragma once

namespace mm9r::cpu_profile {

// cpu_profile meter (F5.5b): samples the render thread about every millisecond while frames are flowing (last swap
// < 50 ms ago) and counts where it is: module of the instruction pointer, the address (16-byte bucket) and the
// innermost return address inside our DLL (which of our functions led into the driver / runtime). At exit:
// "cpu_profile:" lines, top buckets as module+offset (name ours with tools/pdbsyms.py and build/.../dinput.pdb).
// [Debug] ProfileMirror=1: only samples inside the water mirror pass are named; the rest still counts in the totals.
void install();
void finish();

}  // namespace mm9r::cpu_profile
