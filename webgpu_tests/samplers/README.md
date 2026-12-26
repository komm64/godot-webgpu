# Sampler check

Exercises `RenderingDevice` sampler state and texture sampling functions
(magnification and minification nearest/linear filtering separately, sRGB
linear filtering, 3D repeat/mirrored-repeat/clamp-to-edge modes per axis,
clamp to border with every border colour and mirror clamp to edge, nearest and
linear mipmap filtering with `min_lod`/`max_lod` clamping plus
`textureQueryLevels` and `textureSize`, sampler `lod_bias`, fragment shader
`texture()` LOD bias, anisotropic filtering where the result is fixed by the
specification, all depth compare operators on `sampler2DShadow`,
`sampler2DArrayShadow` and `samplerCubeShadow`, `textureOffset`,
`textureLodOffset`, `textureGather`, `textureGatherOffset` and depth-compare
`textureGather`, cube maps, cube arrays and 2D arrays with layer rounding and
clamping, separate `texture2D`/`sampler` bindings and constant-indexed sampler
arrays, nearest sampling of `uint`/`sint` textures, and `unnormalized_uvw`),
comparing async readback values against expected values computed in GDScript
from the Vulkan specification.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check runs in its own frame and prints `ok: <name>`,
`skipped: <name>: ...`, or `FAILED: <name>: ...` for every wrong case,
followed by `Sampler check: passed` or `Sampler check: FAILED (<names>)`.

Notes on coverage and specification limits:
- `repeat_border_and_mirror_clamp` prints `skipped:` on the web because WebGPU
  has no clamp to border or mirror clamp to edge and replaces both with clamp
  to edge.
- `lod_bias` prints `skipped:` on the web because WebGPU ignores sampler
  `lod_bias`. Fragment shader bias (`texture(tex, uv, bias)`) is covered
  separately by `shader_bias` and is not skipped.
- `integer_textures` prints `skipped:` on the web because WGSL can only fetch
  texels from integer textures (`texelFetch`), not sample them.
- `unnormalized` prints `skipped:` on the web because WebGPU samplers require
  normalized coordinates.
- Nearest texel rounding at exact half-way boundaries (and mip/array-layer
  rounding at exact `.5` ties) is left out because tie-breaking varies across
  implementations and specifications.
- Linear filtering is checked at exact multiples of 1/4 with tolerance 1/255 of
  the value range to allow 8-bit quantized filter weights.
- `anisotropy` only checks constant-colour mip levels under axis-aligned
  gradients and exact texel centres; the exact anisotropic filter kernel and
  diagonal-gradient tap weights are left open by the specification and are not
  tested.
- `compare` linear filtering only tests footprints where all four sampled
  texels yield the same comparison result, since PCF weight quantization and
  filtering details are left open.
- `textureGatherOffsets` (four per-texel offsets) is left out because WGSL has
  no equivalent.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
