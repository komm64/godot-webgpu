# Scene effects check

Exercises global illumination and screen-space effects in the Forward+
renderer. The camera, antialiasing and combined checks are in
`../camera_and_combined_effects`, so that each project finishes in time on
a software renderer. Because these effects have no exact analytical per-pixel
formula, each check compares effect-on against an effect-off baseline for
expected direction and margin (set to roughly half of Vulkan's response),
checks that unaffected distant or flat regions stay within tolerance, and verifies
that switching the effect off restores the baseline image within `2/255`:

- `ssao_and_ssil`: a 90-degree corner of two matte planes under ambient light
  darkens with SSAO; a matte floor next to a red emissive box takes red bounce
  light with SSIL.
- `ssr`: a smooth metallic floor in front of a bright green emissive box
  reflects the box colour while distant floor areas stay unchanged.
- `contact_shadows`: a box that casts no shadow map shadow still darkens the floor
  next to it with screen-space contact shadows, at all three shadow lengths.
- `glow`: all five blend modes (`ADDITIVE`, `SCREEN`, `SOFTLIGHT`, `REPLACE`,
  `MIX`) across levels 0..2 with `glow_map` unset, checking brightness
  increase near a bright HDR quad and monotonic falloff with distance.
- `volumetric_fog`: a `FogVolume` in the left half of the view with a constant
  `FogMaterial` and with a custom `fog` shader, while the right half stays
  clear.
- `sdfgi`: an emissive green box above a static matte white floor lights the
  floor green after 50 frames. Skipped where the device has
  fewer than 512 compute invocations per workgroup (SwiftShader).
- `voxel_gi`: bakes a small `VoxelGI` at run time with `bake()` for the same
  emissive-box-over-floor test; skips if the build has no `bake()`, and fails if
  `bake()` gives no data.
- `reflection_probe_and_sky`: constant-colour custom `sky` shader reflections
  and radiance across `PROCESS_MODE_REALTIME`, `PROCESS_MODE_QUALITY`, and
  `PROCESS_MODE_INCREMENTAL`, plus `ReflectionProbe` with `UPDATE_ONCE`
  (retaining its first capture) and `UPDATE_ALWAYS` (tracking colour changes).

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>`, `skipped: <name>: ...`, or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Scene effects check: passed` or `Scene effects check: FAILED (<names>)`.

Notes on coverage:
- `Sky.radiance_size` is `RADIANCE_SIZE_256` for `PROCESS_MODE_REALTIME`, which
  only supports 256, and 64 for the other modes, which are slow at 256 on
  SwiftShader.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
