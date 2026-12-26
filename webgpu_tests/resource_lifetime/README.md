# Resource lifetime check

Exercises creating, mutating, replacing, and freeing GPU and scene resources
while drawing under the Forward+ renderer. Each check finishes by drawing a
deterministic scene and verifying its readback pixels (or RenderingDevice
readback bytes) against expected values computed in GDScript:

- `textures`: creates, displays for one frame, and frees 200 textures across
  changing sizes and formats; frees and replaces a texture in the frame it is
  drawn in; ends by verifying a 4-quadrant texture grid.
- `materials_and_shaders`: rewrites `Shader.code` of a shader in use 20 times
  (each version outputting a distinct colour), replaces materials every frame,
  and shares one shader across 50 distinct `ShaderMaterial` instances.
- `meshes`: repeatedly adds and clears surfaces of an `ArrayMesh` in use, and
  varies a `MultiMesh`'s `instance_count` up and down every frame before
  checking final surfaces and instances.
- `viewports`: resizes a `SubViewport` every frame for 30 frames through odd
  dimensions (`1x1`, `3x7`, `257x129`, ...) while changing `msaa_3d`,
  `use_hdr_2d`, `scaling_3d_scale`, and `transparent_bg`; creates and frees 30
  `SubViewport`s; verifies final viewport size and pixels.
- `scenes`: builds, draws, and frees a 3D scene containing shadowed lights, an
  environment with glow, and deterministic GPU particles 10 times, verifying
  that the 10th image matches the 1st and that glow brightens the floor next to
  the bright quad.
- `lights_and_shadows`: ramps shadowed `OmniLight3D` and `SpotLight3D` counts
  from 0 to 16 and back to 0 while resizing both the positional shadow atlas
  and the directional shadow atlas at run time, then verifies hard shadows for
  directional, omni, and spot lights.
- `particles`: mutates `amount`, `process_material`, trails, and sub-emitters
  of a running `GPUParticles3D`, calls `restart()`, and frees it while emitting,
  then verifies a deterministic particle render.
- `rd_resources`: on the main `RenderingDevice`, frees buffers, textures,
  samplers, vertex arrays, framebuffers, and uniform sets immediately after the
  compute dispatch or draw list that uses them is recorded; frees a parent
  texture with dependent shared views and uniform sets; creates, dispatches,
  and frees 1000 small buffers in one frame.
- `no_leaks`: repeats a create/draw/free cycle of textures and meshes 50 times
  and verifies via `RenderingServer.get_rendering_info` that the texture and
  buffer totals return to their baseline values. These totals are kept by
  `RenderingDevice`: they show resources that the engine did not free, not GPU
  memory that the driver failed to release.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check settles for several frames before reading back pixels and prints
`ok: <name>` or `FAILED: <name>: ...`, followed by
`Resource lifetime check: passed` or `Resource lifetime check: FAILED (<names>)`.

Notes on coverage:
- `demo_sweep` runs this project with the Mobile renderer, on the web and in CI
  (it is not in `FORWARD_PLUS_CHECKS`). The first line of the output names the
  renderer that ran.
- Only deterministic Forward+ behaviour promised by the Godot documentation is
  checked; noise, temporal effects, soft shadow penumbra blur, and exact bloom
  kernel values are left out.
- In `scenes`, glow is enabled mainly to exercise environment resource rebuilds, and
  equality is verified by comparing the 10th rebuild directly against the 1st
  rebuild on the same device.
- `no_leaks` runs warm-up cycles before capturing its baseline so one-time
  renderer allocations do not skew the delta, and waits several frames after
  freeing so deferred GPU deletions complete before reading memory totals.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
