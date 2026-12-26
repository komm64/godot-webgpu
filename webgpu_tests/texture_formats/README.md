# Texture format check

Verifies through `RenderingDevice` that every `RenderingDevice.DATA_FORMAT_*`
the active driver reports as supported holds and returns the expected values:

1. `required` — renderer-essential formats are supported for sampling+update,
   colour attachment, and storage.
2. `upload_and_fetch_float` — UNORM, SNORM, SFLOAT, UFLOAT, SRGB, and packed
   colour formats uploaded and fetched via `texelFetch`, decoded in GDScript.
3. `upload_and_fetch_uint` — unsigned integer formats fetched via `usampler2D`.
4. `upload_and_fetch_sint` — signed integer formats fetched via `isampler2D`.
5. `readback` — `texture_get_data_async` returns the uploaded bytes unchanged
   (masking unused X padding bits on `R10X6` / `R12X4`).
6. `render_target` — colour attachment draw of an exact representable value,
   plus a second pass with additive blending on blendable formats.
7. `storage_write` — `imageStore` from compute for every format with a GLSL 450
   image layout qualifier.
8. `linear_filter` — 2x1 midpoint linear sampling for float formats that report
   `sampler_is_format_supported_for_filter(..., SAMPLER_FILTER_LINEAR)`.
9. `compressed` — solid-colour 4x4 blocks for BC1, BC3, BC4, BC5, BC6H, BC7,
   ETC2, EAC, and ASTC 4x4 fetched in compute.
10. `depth_formats` — depth clear + half-screen draw at 0.75 + compute fetch
    for D16, X8_D24, D32F, D24S8, and D32FS8.
11. `mips_and_layers` — 5x3 array with 3 layers and all 3 mip levels for 1, 2,
    4, 8, and 16 byte/texel formats, both fetched and read back.
12. `texture_types` — 1D (if supported), 2D array, cube, cube array, and 3D
    textures of `R8G8B8A8_UNORM`.
13. `webgpu_texture_shapes` — on WebGPU only: invalid 1D and multisampled
    descriptors (including supported compressed formats) must return an empty
    RID; a plain sampled 1D texture and a multisampled 2D render
    target must remain valid. The nearest supported sample count must be 4 for
    formats and usages with multisampling and 1 for others. The invalid cases
    deliberately emit engine errors.

Run with Vulkan (`--rendering-driver vulkan`), which is the reference, or
export with the WebGPU template. Each check prints a `skipped formats` summary
and `ok: <name>` or `FAILED: <name>: ...`, ending with
`Texture format check: passed` or `Texture format check: FAILED (<names>)`.

Notes on what is left out:
- `USCALED` and `SSCALED` formats are vertex-oriented and excluded from texture
  sampling checks.
- 64-bit formats (`R64*`) are excluded because GLSL `sampler2D` / `usampler2D`
  / `isampler2D` only return 32-bit `vec4` / `uvec4` / `ivec4`.
- Multi-planar and 4:2:2 YCbCr formats are excluded because `RenderingDevice`
  does not expose sampler YCbCr conversion objects.
- Multi-channel X-padded formats (`R10X6G10X6_UNORM_2PACK16`,
  `R10X6G10X6B10X6A10X6_UNORM_4PACK16`, `R12X4G12X4_UNORM_2PACK16`,
  `R12X4G12X4B12X4A12X4_UNORM_4PACK16`) are left out because stock Godot 4.7.2
  reports 2 bytes/texel for all of them in `get_image_format_pixel_size` and
  rejects valid 4- and 8-byte/texel uploads (single-channel `R10X6_UNORM_PACK16`
  and `R12X4_UNORM_PACK16` are tested).
- `render_target` blending: `RenderingDevice` has no usage flag for colour
  attachment blending (`VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT`), so the
  additive blend pass skips integer formats (blending undefined/disabled) and
  32-bit float formats (blending optional in Vulkan and WebGPU).
- `render_target` and `storage_write`: on the web, 16-bit normalized formats
  (`R16*`, `R16G16*`, `R16G16B16A16*` UNORM/SNORM) allow a tolerance of 1/2048
  plus one 16-bit step, because WebGPU may back them with half floats and GPUs
  may truncate when storing them.
- `compressed` prints `skipped:` on SwiftShader, whose software decoder returns
  wrong data for block-compressed formats.
- `mips_and_layers` readback: for the 5x3 array texture, mip 2 (1x1) is verified
  by compute `texelFetch` but left out of the `texture_get_data_async` byte
  comparison because stock Godot 4.7.2 computes `height >> mip` without
  clamping to 1 during async download unpack (`3 >> 2 == 0`), skipping mip 2.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.

The host-side `python3 webgpu_tests/texture_formats/test_texture_shapes.py`
check also exercises the driver's 1D descriptor gate using reordered mock
WebGPU enums and the engine's actual compressed block classification.
