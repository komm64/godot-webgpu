# Compositor effect check

Exercises `CompositorEffect` and main-device `RenderingDevice` work inside the
Forward+ scene renderer, comparing readback pixels and buffers against expected
values computed in GDScript:

- `compute_on_color`: a `POST_TRANSPARENT` `CompositorEffect` running a GLSL
  compute shader compiled at run time with `shader_compile_spirv_from_source`
  that applies a known affine formula to the colour texture of
  `RenderSceneBuffersRD`.
- `callback_stages`: five effects registered out of order across `PRE_OPAQUE`,
  `POST_OPAQUE`, `POST_SKY`, `PRE_TRANSPARENT`, and `POST_TRANSPARENT`,
  checking invocation order and visible stage interactions with opaque
  geometry, sky, `hint_screen_texture` backbuffer copy, and alpha blending.
- `raster_in_effect`: a draw list bound to a framebuffer wrapping the scene's
  colour and depth textures, depth-testing against the scene's reversed-Z depth.
- `read_depth`: a compute shader in a `CompositorEffect` sampling the scene
  depth texture and writing a colour derived from it.
- `buffers_and_context`: `RenderSceneBuffersRD.create_texture` under a custom
  context and name, verifying persistence across frames, recreation on viewport
  resize, and removal via `clear_context`.
- `texture_2d_rd`: `Texture2DRD`, `Texture2DArrayRD`, and `Texture3DRD` created
  on the main `RenderingDevice` on the render thread, filled by compute shaders,
  displayed by ordinary materials (`TextureRect` and `ShaderMaterial`), and
  updated every frame.
- `async_readback`: `buffer_get_data_async` and `texture_get_data_async` on the
  main device with multiple requests in flight (including two snapshots of a
  buffer mutated between requests), checking each callback fires exactly once
  with the data of its own request.
- `ping_pong`: two storage textures swapping source and destination roles every
  frame for 20 frames in a diffusion step, compared cell-by-cell against the
  same 20 steps computed in GDScript.
- `indirect`: a compute shader writing indirect dispatch and draw arguments
  consumed by `compute_list_dispatch_indirect` and `draw_list_draw_indirect`
  in the same frame.
- `push_constants_and_sets`: many dispatches inside a single compute list with
  changing push constants and uniform sets, both without
  `compute_list_add_barrier` for disjoint writes and with
  `compute_list_add_barrier` for a dependent read-after-write chain.
- `msaa_effect`: a 4x MSAA viewport with `access_resolved_color` effects at
  `POST_OPAQUE` and `POST_TRANSPARENT` reading and transforming the resolved
  colour, checking interior, exterior, and partially covered edge pixels.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check renders its scene for several frames before reading back pixels and
prints `ok: <name>`, `skipped: <name>: ...`, or `FAILED: <name>: ...`, followed
by `Compositor effect check: passed` or
`Compositor effect check: FAILED (<names>)`.

Notes on coverage:
- Only deterministic Forward+ behaviour promised by the Godot documentation is
  checked; noise, temporal effects, screen-space blur kernels, and imprecise
  post-processing effects are left out.
- `PRE_OPAQUE` writes to the colour buffer are not expected to survive the
  opaque pass clear, so `callback_stages` checks `PRE_OPAQUE` execution order
  and checks visible pixel effects for `POST_OPAQUE`, `POST_SKY`,
  `PRE_TRANSPARENT`, and `POST_TRANSPARENT`.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
