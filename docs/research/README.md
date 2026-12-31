# Research index

Format: `- [file](file.md) — subsystem — status (todo|partial|done)`. One file per subsystem.

- [sources.md](sources.md) — community work, references, tools — partial
- [binaries.md](binaries.md) — exe/DLL versions, hashes, imports, protection — partial
- [crashes_guards.md](crashes_guards.md) — known crash sites and guards (startup DINPUT crash: mechanism known, guard proven) — partial
- [main_loop_timing.md](main_loop_timing.md) — frame loop and timers — partial
- [rendering.md](rendering.md) — d3d.ren renderer interface, frame structure, GOG ddraw wrapper — partial
- [hud_ui.md](hud_ui.md) — HUD, party portraits, menus: how 2D is drawn and laid out, hit-testing — partial
- [hud_ui_layout.md](hud_ui_layout.md) — HUD and menu layout measured in game (generated from ui2d, per screen) — partial
- [map_screen.md](map_screen.md) — map screen: image per world, world to pixel, floors (G2a) — partial
- [input_window.md](input_window.md) — window, DirectInput, focus, fullscreen, DPI — partial
- [audio.md](audio.md) — Miles Sound System, Bink movies — partial
- [files_formats.md](files_formats.md) — REZ archives, DTX textures, models, worlds — partial
- [saves_state.md](saves_state.md) — save format, game state in RAM — partial
- [world_streaming.md](world_streaming.md) — world loading — partial
- [objects_actors.md](objects_actors.md) — object/actor lists — todo
- [camera.md](camera.md) — camera, projection, FOV — partial
- [visibility.md](visibility.md) — world visibility: leaves, door portals, doorway bug (F5.8) — partial
- [scripting_quests.md](scripting_quests.md) — scripts and quest flags — partial
- [functions.md](functions.md) — functions we call or hook — partial
- [our_layer.md](our_layer.md) — facts our code relies on (entry DLL, crash handling) — partial
- [performance.md](performance.md) — profiles and numbers — partial
- [effects.md](effects.md) — lighting, model shadows, water; where effect passes fit (F5) — partial
- [sun_lighting.md](sun_lighting.md) — dynamic sun: map suns, day/night, camera-independent casters and world, design steps — partial
- [sun_indoor.md](sun_indoor.md) — shadows through walls, maps lit per vertex — partial
- [sun_props.md](sun_props.md) — characters vs props, prop shadows through the static layer (F5.5) — partial
- [sun_far.md](sun_far.md) — shadow LOD: far characters in a combined layer, hills cascade (F5.6e) — done
- [world_sun_normals.md](world_sun_normals.md) — world sun normals, light changing with the camera (F5.6b2d) — partial
- [day_night.md](day_night.md) — day and night: game clock, light scale path, stock night tint (F5.6b1) — partial
- [world_light.md](world_light.md) — world light: baked lightmaps (format, load, pages), light objects, bake model (F5.6a) — partial
- [point_lights.md](point_lights.md) — point and dynamic lights: light objects, dynamic light list, per-pixel options (F5.6d) — partial
- [gpu_tiles.md](gpu_tiles.md) — lamp shadow tiles drawn on the GPU from one pose per frame (F5.6j2b2) — done
- [indoor_shadows.md](indoor_shadows.md) — indoor lamp shadow faults: which lamps cast, panes, cubes, open faults (F5.6j2d on) — partial
- [water_gpu.md](water_gpu.md) — water mirror drawn by us on the GPU instead of the engine's RenderCamera (F5.7h) — partial
- [emulate_heap.md](emulate_heap.md) — GOG's EmulateHeap shim: hooks, one heap lock, turning its allocation side off (F5.5 freezes) — partial
- [items.md](items.md) — items, identify rule, loot screen flow (G3) — partial
- [launcher_package.md](launcher_package.md) — launcher and package: game start, Galaxy, first-start shaders, options shown (F6) — done
