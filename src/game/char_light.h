#pragma once

#include <cstddef>

namespace mm9r::char_light {

// Model vertex lighting probe (F5.3c1, docs/research/sun_lighting.md "World shadows on characters"): d3d.ren
// 0x1003d724 (thiscall, ecx = model draw context, 5 stack args) skins a model piece and writes each output vertex
// (0x20 bytes: x y z rhw, diffuse +0x10, specular +0x14, u v) with diffuse = lerp(grid, sun, N.L x sun visibility
// (+0x654)) + lights; the per-vertex callback writes u/v only. Meter `char_light` (or [Debug] CharLight=1): calls,
// vertices, the engine sun visibility seen (0, 1, between), the specular dwords found after the call;
// [Debug] CharSpecMark=1 writes the marker RGB (ddraw11::kSpecMarker, alpha kept) into every output vertex and turns
// on the ddraw11 specular probe, which counts the marker at the draws.
// World shadows on characters (F5.3c2, D184, D188-D190): with [Render] Shadows=1 on our renderer ([Debug]
// CharShadow=0 turns it off) the main model draw's call (return 0x1003d68a) for an object with a shadow tile
// (sun_view::char_tile) runs twice, visibility 0 and 1: diffuse = lit color, specular RGB = the sun's share, carried
// to the draws by the emit wrappers; ddraw11 takes the share away per pixel where the uncut world layer blocks the
// sun. Other calls get their specular RGB cleared. "char_shadow:" summary at renderer Term (calls, vertices, time).
void install();
// On-screen counter line (F5.3c2 session): shadows on characters on/off with its key, characters with a tile, and
// those at a shadow edge (engine sun visibility between 0 and 1: where the per-pixel shade shows). "" when off.
void overlay_line(char* out, size_t cap);
// Process exit without a renderer Term: writes the summary lines (share meter, per model) if still hooked.
void log_exit();
// CPU ms spent so far in the model vertex light calls (shaded and plain; 0 with shadows off): fps_drops.
double light_ms();

}  // namespace mm9r::char_light
