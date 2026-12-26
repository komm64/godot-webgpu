# Mobile renderer check

Exercises the Mobile renderer (subpasses, Mobile scene shader, RGB10A2 colour
buffer with 0..2 range, and per-object light lists), comparing readback pixels
from `ViewportTexture.get_image()` against expected values computed in GDScript.
Stops immediately with a single `FAILED` line if
`RenderingServer.get_current_rendering_method()` is not `mobile`.

Checks:

- `colours`: unshaded colours and background colour in 8-bit (`RGB8`) and
  `use_hdr_2d` (`RGBH`) viewports, linear values over `1.0` within the Mobile
  RGB10A2 `0..2` range (checked at exposure `0.5`) and above `2.0` in
  `use_hdr_2d`, and a `sky` shader driven by `EYEDIR` across 7 directions.
- `lights`: `DirectionalLight3D`, `OmniLight3D`, and `SpotLight3D` toggled on
  and off, 16 omni lights (more than the Mobile 8-per-mesh limit) spread across
  16 meshes, 8 omni lights on different parts of one mesh, light cull masks, and
  hard shadows for all three light types
  (shadowed pixel matches the unlit value, unblocked pixel is lit).
- `transparency_and_order`: `blend_mix`, `blend_add`, `blend_sub`, and
  `blend_mul` in a linear `use_hdr_2d` viewport, `render_priority` ordering,
  and `TRANSPARENCY_ALPHA_SCISSOR`.
- `screen_and_depth`: `hint_screen_texture` and `hint_depth_texture` in a
  spatial shader (forcing a copy and breaking the Mobile subpass chain), both
  without MSAA and with 4x MSAA.
- `msaa_and_scaling`: 2x and 4x MSAA 3D (interior, exterior, and an edge pixel
  strictly between), `scaling_3d_scale = 0.5` with bilinear filtering (softening
  an edge), and changing `msaa_3d` and `scaling_3d_scale` at run time, where 4x
  must give more edge levels than 2x can.
- `environment`: linear tonemapper with exposure (`1.0` and `0.5` on values
  within Mobile's `0..2` range), brightness, contrast, saturation, 1D gradient
  colour correction, depth fog at two distances, and glow making a pixel next
  to a bright quad brighter than with glow disabled.
- `materials`: `StandardMaterial3D` with albedo colour and texture, normal map,
  emission, vertex colours, `UV2` (via detail albedo), and billboard mode; a
  `ShaderMaterial` with `instance uniform` parameters; and 200 meshes with 200
  distinct materials in one frame.
- `meshes`: `MultiMeshInstance3D` with instance colours, `Skeleton3D`, relative
  blend shapes, `GPUParticles3D` with a deterministic particle shader, a
  `Decal`, and a `ReflectionProbe` (checking colour change direction).
- `multiple_viewports`: three `SubViewport` nodes of different sizes, HDR,
  MSAA, and `transparent_bg` settings drawn and read in the same frame, then
  resized while drawing.

Run the project with Vulkan (`--rendering-method mobile --rendering-driver vulkan`,
or without `--rendering-driver` so `project.godot`'s `mobile` setting applies;
passing `--rendering-driver vulkan` alone forces Forward+ in Godot), which is
the reference, or export it with the WebGPU template and run it in the browser.
Each check draws for at least 5 frames before reading back so async web
readback can settle, and prints `ok: <name>` or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Mobile renderer check: passed` or `Mobile renderer check: FAILED (<names>)`.

Notes on coverage:
- Alpha hash (`TRANSPARENCY_ALPHA_HASH`) is left out because it depends on
  dithered/screen-space hashing rather than a deterministic per-pixel value.
- Effects without an exact per-pixel specification (procedural noise, temporal
  effects, exact glow blur kernels, soft shadow penumbra blur, and non-linear
  tonemapper exact curves) are left out; glow, decals, normal maps, and
  `ReflectionProbe` check directional change rather than exact filtered values.
- In 8-bit viewports (`use_hdr_2d = false`), Mobile stores 3D colour in an
  `RGB10A2` UNORM buffer scaled by `luminance_multiplier = 2.0`, so values
  over `1.0` are tested only up to `2.0` there; values above `2.0` and exact
  `blend_mul` math are tested in `use_hdr_2d` viewports (`RGBA16F`).
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
