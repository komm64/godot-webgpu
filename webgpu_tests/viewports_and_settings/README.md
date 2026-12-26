# Viewports and settings check

Exercises viewport composition, live resizing, runtime render settings, shared
worlds, camera attributes, debug draw modes, 2D canvas transforms, container
and root-window scaling, direct `RenderingServer` scenes, and multi-viewport
updates in the Forward+ renderer, comparing readback pixels from
`ViewportTexture.get_image()` / `RenderingServer.texture_2d_get()` against
exact values computed in GDScript where defined and against baselines with
expected direction otherwise:

- `viewport_chain`: three-stage `SubViewport` chain (inner 2D source -> middle
  `Sprite2D` -> outer 3D unshaded `albedo_texture` and lit `emission_texture`),
  verifying exact colour arrival and propagation when the innermost scene
  changes.
- `update_modes`: `UPDATE_DISABLED`, `UPDATE_ONCE`, `UPDATE_ALWAYS`, and
  `UPDATE_WHEN_VISIBLE` (toggling visibility of a displaying `TextureRect`),
  plus `CLEAR_MODE_ALWAYS`, `CLEAR_MODE_NEVER` (accumulating across frames),
  and `CLEAR_MODE_ONCE`.
- `resize_live`: a 3D `SubViewport` resized for 20 consecutive frames through
  odd sizes, then checked at `73x41`, `1x1` (clamped by `SubViewport` to its
  documented `2x2` minimum), `3x3`, `17x33`, and `255x129` for exact size,
  exact new colours, and absence of previous-step pixels.
- `settings_live`: MSAA 3D (`DISABLED` / `2X` / `4X`), MSAA 2D (`DISABLED` /
  `2X` / `4X`), FXAA, SMAA, TAA, 3D bilinear scaling (`0.5` / `1.0` / `2.0`),
  FSR 1 (`0.5`), `use_hdr_2d` (float format, values > `1.0`, and finite
  non-negative pixels), and `transparent_bg` switched at run time in both
  directions inside one `SubViewport`, verifying exact flat areas and edge
  intermediate pixels only when enabled. 4x MSAA must give more edge levels than
  2x can, and SMAA and FSR 1 must differ from FXAA and bilinear scaling.
- `shared_world`: two `SubViewport`s sharing one `World3D` with different
  cameras and `Camera3D.environment` overrides, then switching `own_world_3d`
  on one viewport from `false` to `true` and back at run time.
- `camera_attributes`: `CameraAttributesPractical.exposure_multiplier` (exact
  linear response), `Camera3D.environment` overriding `WorldEnvironment`, and
  runtime tonemap mode (`LINEAR`, `REINHARDT`, `FILMIC`, `ACES`, `AGX`) and
  exposure changes, with each tonemapper differing from the others.
- `debug_draw`: `DEBUG_DRAW_UNSHADED`, `DEBUG_DRAW_OVERDRAW`,
  `DEBUG_DRAW_NORMAL_BUFFER` (also differing from the lit image),
  `DEBUG_DRAW_WIREFRAME` (enabled at run time via
  `RenderingServer.set_debug_generate_wireframes(true)`), and returning to
  `DEBUG_DRAW_DISABLED` matching the baseline exactly.
- `canvas_transforms`: `Viewport.canvas_transform`,
  `Viewport.global_canvas_transform`, `CanvasLayer` `offset` / `scale` /
  `rotation` / `follow_viewport_enabled` / `follow_viewport_scale`, and
  `size_2d_override` with `size_2d_override_stretch` on and off.
- `container_and_window_scale`: `SubViewportContainer` with `stretch` and
  `stretch_shrink` (`1`, `2`, `4`) verified via main-window readback, plus
  root `Window` `content_scale_factor`, `CONTENT_SCALE_MODE_CANVAS_ITEMS`, and
  `CONTENT_SCALE_MODE_VIEWPORT` changed and restored.
- `render_server_direct`: a 3D + 2D scene built purely with `RenderingServer`
  calls (viewport, scenario, environment, camera, mesh, material, directional
  light, instances, canvas, and canvas item), read back via
  `RenderingServer.texture_2d_get()`, mutated, re-verified, and freed.
- `pause_and_many_viewports`: 24 small `SubViewport`s with distinct clear
  colours and 3D content updated in the same frame (including while
  `SceneTree.paused = true`), then half freed while the remaining 12 stay
  exact.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for at least 4 frames before reading back so async web
readback can settle, and prints `ok: <name>`,
`skipped part: <name>: <what>: <reason>`, or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Viewports and settings check: passed` or
`Viewports and settings check: FAILED (<names>)`.

Notes on coverage:
- `SubViewport.size` clamps dimensions below 2 to its documented minimum of
  `(2, 2)`, so requesting `(1, 1)` in `resize_live` verifies the resulting
  `(2, 2)` image alongside odd sizes `(3, 3)`, `(17, 33)`, and `(255, 129)`.
- `debug_draw` leaves out overdraw in release builds, where Godot has no overdraw
  material and draws black, and wireframe on the web, which WebGPU cannot draw.
- MSAA is tested up to 4x because 8x MSAA is not universally supported.
- NaN/infinity/negative pixel checks run only on `use_hdr_2d` viewports.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
