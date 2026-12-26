# Godot shader check

Exercises Godot's user shading language (`.gdshader` / `Shader.code`) in real
2D and 3D scenes under the Forward+ renderer, checking rendered pixels against
expected values computed in GDScript:

- `canvas_builtins`: `UV`, `VERTEX`, `COLOR`, `TEXTURE`, `TEXTURE_PIXEL_SIZE`,
  `SCREEN_UV`, `FRAGCOORD`, and `INSTANCE_CUSTOM` in a `MultiMeshInstance2D`.
- `canvas_screen_texture`: `hint_screen_texture` with `BackBufferCopy`, both at
  mip 0 and at explicit mip levels (`filter_linear_mipmap` over a constant
  colour).
- `canvas_light`: `light()` with a `DirectionalLight2D`, contrasted with
  `render_mode unshaded`.
- `spatial_builtins`: `MODEL_MATRIX`, `VIEW_MATRIX`, `INV_VIEW_MATRIX`,
  `PROJECTION_MATRIX`, `CAMERA_POSITION_WORLD`, `NODE_POSITION_WORLD`,
  `INSTANCE_ID`, `VERTEX_ID`, `FRONT_FACING`, and `VIEWPORT_SIZE`.
- `spatial_screen_and_depth`: `hint_screen_texture`, `hint_depth_texture`
  (reversed depth and view-space distance reconstruction), and
  `hint_normal_roughness_texture`.
- `uniform_types`: every scalar, vector, matrix, and array uniform type
  (including std140 padding), updated at run time.
- `sampler_uniforms`: `sampler2D`, `sampler2DArray`, `sampler3D`,
  `samplerCube`, sampler arrays, `repeat_enable`/`repeat_disable`,
  `filter_nearest`/`filter_linear`, `source_color`, and default textures
  (`hint_default_black`, `hint_default_white`, `hint_default_transparent`,
  `hint_normal`).
- `integer_samplers`: `usampler2D` with `texelFetch` and `textureSize` (backed
  by `Image.FORMAT_RGBA16I`).
- `integer_texture_function`: `usampler2D` with `texture()`.
- `global_and_instance_uniforms`: `global uniform` (values and texture) and
  `instance uniform` across multiple instances, updated at run time.
- `varyings`: `flat`, `smooth`, array, and matrix varyings across `vertex`,
  `fragment`, and `light`.
- `functions_and_structs`: structs, constant arrays, `inout`, loops, `switch`,
  `modf`/`frexp`/`ldexp`, `packHalf2x16`/`unpackHalf2x16`, `#if`, and
  `#include` from a `ShaderInclude`.
- `render_modes`: `blend_mix`, `blend_add`, `blend_sub`, `blend_mul`,
  `blend_premul_alpha`, `depth_test_disabled`, `cull_front`, `cull_disabled`,
  `ALPHA_SCISSOR_THRESHOLD`, `DEPTH`, and `stencil_mode`.
- `sky_shader`: a `sky` shader driven solely by `EYEDIR`, sampled across
  multiple camera orientations.
- `particle_shader`: a `particles` shader writing `TRANSFORM`, `COLOR`, and
  `CUSTOM` to fixed positions in a `GPUParticles3D` with a fixed seed.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check renders its scene for several frames before reading back pixels and
prints `ok: <name>`, `skipped: <name>: ...`, or `FAILED: <name>: ...`, followed
by `Godot shader check: passed` or `Godot shader check: FAILED (<names>)`.

Notes on coverage:
- Only deterministic Forward+ behaviour promised by the Godot documentation is
  checked; noise, temporal effects, screen-space blur kernels, and imprecise
  lighting/post-processing effects are left out.
- `isampler2D` is left out because Godot 4.7.2's `TextureStorage` exposes only
  unsigned integer texture formats (`Image.FORMAT_R16I`..`FORMAT_RGBA16I` /
  `R16*_UINT`) and rejects signed integer (`*_SINT`) `RenderingDevice` textures.
- `integer_texture_function` prints `skipped:` on the web because WGSL does not
  allow sampling integer textures with `texture()`.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
