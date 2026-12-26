# Lights and materials check

Exercises clustered lighting, shadow variants and filter qualities, light
projectors and parameters, specular response, full `StandardMaterial3D` and
`ORMMaterial3D` features, transparency and sorting modes, multi-pass/stencil
materials, `LightmapGI`, mesh LODs, culling, and camera projections in the
Forward+ renderer, comparing readback pixels from `ViewportTexture.get_image()`
against exact computed values where defined and against effect-off baselines
with direction and margin otherwise:

- `many_lights`: 200 `OmniLight3D` and 100 `SpotLight3D` nodes with small ranges
  over a matte floor grid with reserved dark cells, checking each cell's colour
  and dark cells before and after moving and turning the camera.
- `shadow_variants`: `DirectionalLight3D` with `SHADOW_ORTHOGONAL`,
  `SHADOW_PARALLEL_2_SPLITS`, `SHADOW_PARALLEL_4_SPLITS`, and
  `directional_shadow_blend_splits` (both near and far occluders casting
  shadows); `OmniLight3D` with `SHADOW_CUBE` and `SHADOW_DUAL_PARABOLOID` across
  all six cardinal directions; 12 shadow-casting positional lights sharing the
  shadow atlas; `shadow_opacity = 0.5`; and a moving caster clearing its old
  shadow.
- `shadow_quality`: all `RenderingServer.ShadowQuality` levels
  (`SHADOW_QUALITY_HARD` through `SHADOW_QUALITY_SOFT_ULTRA`) for both
  directional and positional lights, plus `light_angular_distance > 0` and
  `light_size > 0` contact hardening, checking shadow interiors, lit exteriors,
  and wider intermediate border bands than hard shadows (for contact hardening
  also wider than the same filter with a light of size 0).
- `projectors`: `SpotLight3D` and `OmniLight3D` with procedural two-colour
  projector textures landing on the expected halves of a white matte wall.
- `light_parameters`: `light_energy` linear scaling in an HDR 2D viewport,
  `light_negative`, `light_specular = 0`, distance attenuation and attenuation
  exponent, and `distance_fade`.
- `area_and_specular`: smooth surface highlight at the mirror reflection
  direction in an HDR 2D viewport, absence of highlight with specular disabled,
  and roughness lowering the peak while spreading intensity into the wing.
- `material_features`: `StandardMaterial3D` rim, clearcoat, anisotropy,
  heightmap, detail (multiply), backlight, refraction (screen texture shift),
  proximity fade, pixel-alpha distance fade, triplanar UV, metallic tinting,
  `ORMMaterial3D` (AO, roughness, metallic channels), ambient occlusion with
  `ao_light_affect`, grow, and `fixed_size` (on against off in the expected
  direction).
- `transparency_modes`: standard alpha, premultiplied alpha, alpha scissor,
  alpha depth pre-pass, `no_depth_test`, `render_priority`, `sorting_offset`,
  and exact back-to-front blending order of 5 overlapping transparent quads
  before and after moving the camera to the opposite side.
- `next_pass_and_overlay`: `next_pass`, `material_overlay`, `material_override`
  over multi-surface materials (and restoration on clear), and
  `StandardMaterial3D` `STENCIL_MODE_OUTLINE` and `STENCIL_MODE_XRAY`.
- `lightmap_and_baked`: `LightmapGI` with `LightmapGIData` constructed in code
  (`set_lightmap_textures` on a 2-slice `Texture2DArray` and `add_user`),
  checked against exact linear-to-sRGB colours and clean removal when cleared.
- `lod_and_culling`: mesh LODs generated at run time via
  `ImporterMesh.generate_lods` drawing fewer primitives with silhouette bounds
  within a few pixels of LOD 0, `visibility_parent` (HLOD) switching and high-bit layer masks, and
  1000 out-of-view instances neither appearing nor counted as drawn objects.
- `orthogonal_and_oblique_cameras`: orthogonal projection (depth-invariant
  size), `PROJECTION_FRUSTUM` with `frustum_offset`, `KEEP_HEIGHT` vs
  `KEEP_WIDTH`, near and far clipping boundaries, and switching between two
  cameras at run time.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>` or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Lights and materials check: passed` or
`Lights and materials check: FAILED (<names>)`.

Notes on coverage:
- `light_indirect_energy`, dithered distance fade, and point size are left out
  by design (no indirect bounce GI in `light_parameters`, dither patterns are
  not per-pixel deterministic, and WebGPU point primitives are fixed to 1 pixel).
- `shadow_enabled = true` is set on projector lights because Godot requires
  shadows to be enabled for `light_projector`.
- HDR 2D viewports (`use_hdr_2d = true`) are used where highlights or linear
  energy ratios exceed 8-bit range and are checked for finite, non-negative
  pixels.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
