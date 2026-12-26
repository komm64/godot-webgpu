# Camera and combined effects check

Exercises camera attributes, temporal and post-process antialiasing,
subsurface scattering, 2D lighting, and all effects together in the Forward+
renderer. Because these effects have no exact analytical per-pixel
formula, each check compares effect-on against an effect-off baseline for
expected direction and margin (set to roughly half of Vulkan's response),
checks that unaffected distant or flat regions stay within tolerance, and verifies
that switching the effect off restores the baseline image within `2/255`:

- `depth_of_field`: `CameraAttributesPractical` far blur softens a distant
  sharp edge while keeping a near in-focus edge sharp; `CameraAttributesPhysical`
  auto exposure brightens a dark scene over frames.
- `taa_and_fsr2`: TAA mixing colours along box edges that are hard without it, and
  FSR 2 keeping them sharper than bilinear scaling; still scene settling with TAA and with FSR 2 at scale 0.5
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
- `all_together`: SSAO, SSR, glow, depth and volumetric fog, SDFGI (where the
  device supports it), TAA, and shadows enabled together in one HDR viewport resized
  through five sizes, checking
  at every size that no pixel is NaN, infinite or negative, and known flat reference areas within a wide
  tolerance at the final size. It does not check that each effect is visible;
  the other checks and `../scene_effects` do that.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>`,
`skipped part: <name>: <what>: <reason>`, or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Camera and combined effects check: passed` or `Camera and combined effects check: FAILED (<names>)`.

Notes on coverage:
- `DirectionalLight2D` does not support `CanvasItem.light_mask` culling in
  Godot (only `shadow_item_cull_mask`), so light cull masking is checked on
  `PointLight2D` and shadow cull masking on `DirectionalLight2D`.
- FSR 2 runs in a `256x128` viewport (internal `128x64` at scale 0.5) because
  its SPD luminance mip chain requires at least 128 pixels on the long axis.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
