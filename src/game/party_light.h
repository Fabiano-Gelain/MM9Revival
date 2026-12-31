#pragma once

namespace mm9r::party_light {

// F5.6d3 (D395-D397): Torchlight state read from the client's party (core/party_light.h). After every HUD update
// (cshell 0x1001cd50, runs each frame the HUD is up) each member's effect list is read; the `party_light` meter logs
// the party, every effect entry of every member once and on change, and each Torchlight start/stop.
void install();

}  // namespace mm9r::party_light
