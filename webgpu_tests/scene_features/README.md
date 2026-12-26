# Scene feature check

Exercises high-level 2D and 3D scene nodes and viewport settings in the
Forward+ renderer, comparing readback pixels from `ViewportTexture.get_image()`
against expected values computed in GDScript:

- `sub_viewports`: multiple odd-sized `SubViewport` nodes, `UPDATE_ONCE`,
  `UPDATE_DISABLED` retaining its previous image, `transparent_bg`, nested
  viewports, runtime resizing, and `use_hdr_2d`.
- `viewport_readback`: 20 consecutive `get_image()` readbacks of both 8-bit and
  HDR 2D viewports checking size, image format, and exact pixel colours.
- `texture_updates`: `ImageTexture.update`, `ImageTexture.set_image` with a new
  size, `Texture2DArray.update_layer`, `ImageTexture3D.update`,
  `RenderingServer.texture_2d_update`, and initial upload plus update across
  formats `L8`, `LA8`, `R8`, `RG8`, `RGB8`, `RGBA8`, `RGBA4444`, `RGB565`,
  `RF`, `RGF`, `RGBF`, `RGBAF`, `RH`, `RGH`, `RGBH`, `RGBAH`, and `RGBE9995`.
- `mesh_surfaces`: `ArrayMesh` with positions only, normals only, `SurfaceTool`
  with `UV2` and vertex colours, all 8 `ARRAY_CUSTOM_*` vertex formats
  (`ARRAY_CUSTOM_RGBA8_UNORM` through `ARRAY_CUSTOM_RGBA_FLOAT`), 16-bit and
  32-bit indices, compressed vertex attributes, `surface_update_vertex_region`,
  `ImmediateMesh` rebuilt every frame, and `PRIMITIVE_POINTS`/`PRIMITIVE_LINES`.
- `multimesh`: 2D and 3D transforms, instance colours and custom data,
  `visible_instance_count`, runtime colour updates, bulk `buffer` updates, and
  zero instances.
- `skeleton_and_blend_shapes`: `Skeleton3D` with 4 and 8 bone weights,
  normalized and relative blend shapes, skeleton and blend shape combined, and
  `Polygon2D` deformed by a `Skeleton2D`.
- `canvas_items`: rectangles, `StyleBoxFlat` without antialiasing,
  `NinePatchRect`, `Polygon2D`, `Line2D`, `clip_children`, `CanvasGroup`,
  `z_index`, `y_sort_enabled`, `modulate` and `self_modulate`,
  `Control.clip_contents`, item texture repeat (`DISABLED`, `ENABLED`, `MIRROR`)
  and filter (`NEAREST`, `LINEAR`) modes, and 500 items with alternating
  textures.
- `msaa_and_scaling`: 4x MSAA in 2D and 3D (exact interior/exterior pixels and
  an edge pixel strictly between), plus `scaling_3d_scale = 0.5` with bilinear
  and FSR 1.0 on constant colours.
- `lights_and_shadows`: `DirectionalLight3D`, `OmniLight3D`, and `SpotLight3D`
  with hard shadows (shadowed pixel matches unlit value, unblocked pixel is
  lit), layers and light cull masks, and absence of shadows from
  alpha-transparent casters.
- `environment`: background colour, ambient colour, linear tonemapper exact
  response with exposure, monotonic order/range and exposure response for
  Reinhardt, Filmic, ACES, and AgX, brightness/contrast/saturation adjustments,
  and 1D gradient colour correction.
- `decals_and_fog`: unshadowed `Decal` with constant albedo on a plane, and
  depth fog with a known curve checked at two distances.
- `occlusion_and_visibility`: `visibility_range` begin/end boundaries,
  `OccluderInstance3D` hiding a mesh only when enabled, and `Camera3D` cull
  masks.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>`,
`skipped part: <name>: <what>: <reason>`, or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Scene feature check: passed` or `Scene feature check: FAILED (<names>)`.

Notes on coverage:
- `demo_sweep` runs this project with the Mobile renderer, on the web and in CI
  (it is not in `FORWARD_PLUS_CHECKS`). The first line of the output names the
  renderer that ran.
- Effects without exact per-pixel specification (procedural noise, temporal
  effects such as TAA/FSR2/occlusion jitter, soft shadow penumbra blur, bloom
  blur kernels, volumetric fog scattering, GI/SSAO/SSIL/SSR, and non-linear
  tonemapper exact curves) are left out.
- `PRIMITIVE_POINTS` is tested at 1x1 pixel size without `POINT_SIZE > 1.0`,
  since WebGPU point primitives are fixed to 1 pixel.
- `rendering/occlusion_culling/use_occlusion_culling` is enabled in
  `project.godot` (with `jitter_projection=false` for deterministic single-frame
  culling) because `OccluderInstance3D` requires it; individual check viewports
  keep `use_occlusion_culling = false` except in `occlusion_and_visibility`.
- Web templates have no occlusion culling (no raycast module), so the web run
  does not expect the occluder to hide the mesh.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
