#pragma once

namespace mm9r::model_light {

// Model lighting as the renderer computes it (F5.0, docs/research/effects.md): after d3d.ren's model light setup
// (0x10078ca4, relocated with the module) one line per model with its file name, position, distance to the camera,
// flags, object color, grid color, sun color/direction/visibility, global add and each light picked for it
// (model-space position, color, radius). Each model is logged the first time and then every [Debug]
// ModelLightEvery scenes (default 300); at most [Debug] ModelLightMax lines (default 4000). The hook is removed in
// the renderer's Term slot, before the engine unloads d3d.ren, and installed again at the next attach.
// caster_class (F5.3a): one line per (model data, object flags) with the model's node/animation/child counts
// and raw object dwords, to tell characters from props. Either part may be on; the hook is placed if any is.
void install(bool model_light_lines, bool caster_class);

}  // namespace mm9r::model_light
