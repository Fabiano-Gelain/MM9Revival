#pragma once

namespace mm9r::map_screen {

// Map screen with zoom and drag (G2b1, D424, D427, D429; docs/research/map_screen.md). Our renderer only. The map
// screen's own vtable slots are replaced (draw, left button, mouse move, wheel, server message), checked against the
// known functions: the image is drawn by us at any zoom instead of the stock 1:1 copy, with a night sky around it, a
// zoom bar under it, the two painted arrows of the background covered and a larger party arrow.
// Flags (G2b3, D422, D426, D428, D438-D442): a color picked from the row under the map, a still click places it and
// opens its note (Enter keeps, Esc leaves), a click on a flag edits the note, a right click deletes it; kept in the
// save's map record (map_fog). While a note is typed no key reaches the game.
// meter (`map_pos`): at each opening, our world-to-pixel result against the screen's own.
// flag_meter (`map_flags`): flags shown at each opening, placed, edited, deleted; key actions held back.
void install(bool meter, bool flag_meter);

}  // namespace mm9r::map_screen
