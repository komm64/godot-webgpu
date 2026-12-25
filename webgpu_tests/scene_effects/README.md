# Scene effects check

Exercises global illumination, screen-space effects, temporal and post-process
antialiasing, camera attributes, subsurface scattering, and 2D lighting in the
Forward+ renderer. Because these effects have no exact analytical per-pixel
formula, each check compares effect-on against an effect-off baseline for
expected direction and margin (set to roughly half of Vulkan's response),
checks that unaffected distant or flat regions stay within tolerance, and verifies
that switching the effect off restores the baseline image within `2/255`:

- `ssao_and_ssil`: a 90-degree corner of two matte planes under ambient light
  darkens with SSAO; a matte floor next to a red emissive box takes red bounce
  light with SSIL.
- `ssr`: a smooth metallic floor in front of a bright green emissive box
  reflects the box colour while distant floor areas stay unchanged.
- `glow`: all five blend modes (`ADDITIVE`, `SCREEN`, `SOFTLIGHT`, `REPLACE`,
  `MIX`) across levels 0..2 with `glow_map` unset, checking brightness
  increase near a bright HDR quad and monotonic falloff with distance.
- `volumetric_fog`: a `FogVolume` in the left half of the view with a constant
  `FogMaterial` and with a custom `fog` shader, while the right half stays
  clear.
- `sdfgi`: an emissive green box above a static matte white floor lights the
  floor green after 50 frames.
- `voxel_gi`: bakes a small `VoxelGI` at run time with `bake()` for the same
  emissive-box-over-floor test; skips if runtime baking is unavailable in the
  build.
- `reflection_probe_and_sky`: constant-colour custom `sky` shader reflections
  and radiance across `PROCESS_MODE_REALTIME`, `PROCESS_MODE_QUALITY`, and
  `PROCESS_MODE_INCREMENTAL`, plus `ReflectionProbe` with `UPDATE_ONCE`
  (retaining its first capture) and `UPDATE_ALWAYS` (tracking colour changes).
- `depth_of_field`: `CameraAttributesPractical` far blur softens a distant
  sharp edge while keeping a near in-focus edge sharp; `CameraAttributesPhysical`
  auto exposure brightens a dark scene over frames.
- `taa_and_fsr2`: still scene settling with TAA and with FSR 2 at scale 0.5
  (exact flat interior colours, small difference 5 frames apart, and old box
  position matching the background with no smear 30 frames after moving).
- `fxaa_and_smaa`: diagonal high-contrast edge gains intermediate values while
  flat interior and exterior regions stay exact.
- `subsurface_and_transmittance`: screen-space subsurface scattering softens a
  hard shadow border while flat lit and shadowed regions stay close to off;
  backlit thin slab glows through in the transmittance colour.
- `lights_2d`: `PointLight2D` and `DirectionalLight2D` with `LightOccluder2D`
  shadows (`SHADOW_FILTER_NONE`, `SHADOW_FILTER_PCF5`, `SHADOW_FILTER_PCF13`),
  light masks (`PointLight2D` item cull mask and `DirectionalLight2D` shadow
  cull mask), a `CanvasTexture` normal map, `GPUParticles2D` with a
  deterministic particles shader, and `Label` text with both the default font
  and an MSDF `FontFile` built in code.
- `all_together`: SSAO, SSR, glow, depth and volumetric fog, SDFGI, TAA, and
  shadows enabled together in one HDR viewport resized through five sizes, checking
  at every size that no pixel is NaN, infinite or negative, and known flat reference areas within a wide
  tolerance at the final size.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>`, `skipped: <name>: ...`, or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Scene effects check: passed` or `Scene effects check: FAILED (<names>)`.

Notes on coverage:
- `DirectionalLight2D` does not support `CanvasItem.light_mask` culling in
  Godot (only `shadow_item_cull_mask`), so light cull masking is checked on
  `PointLight2D` and shadow cull masking on `DirectionalLight2D`.
- FSR 2 runs in a `256x128` viewport (internal `128x64` at scale 0.5) because
  its SPD luminance mip chain requires at least 128 pixels on the long axis.
- `Sky.radiance_size` is set to `RADIANCE_SIZE_256` because `PROCESS_MODE_REALTIME`
  only supports 256.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
