# Skies and content check

Exercises sky materials, sky shaders, sky-driven lighting and reflections,
runtime glTF round-trip, runtime image decoding/compression, VisualShaders,
CSG and GridMap, 2D shape/sprite/clipping nodes, 3D sprites/labels/sorting,
procedural noise and drawable textures, and repeated scene swaps with threaded
`PackedScene` loading in the Forward+ renderer. Readback pixels from
`ViewportTexture.get_image()` are compared against exact values computed in
GDScript where defined, or against directional/comparative invariants otherwise:

- `sky_materials`: `ProceduralSkyMaterial` (sky top, horizon, ground colours by
  direction and `DirectionalLight3D` sun disk), `PanoramaSkyMaterial` with a
  generated 6-direction panorama (exact colours per cardinal direction),
  `PhysicalSkyMaterial` (bluer overhead than near the horizon, darker with the
  sun below the horizon), `background_energy_multiplier`, and `sky_rotation`.
- `sky_shader`: custom `sky` shader using `EYEDIR`, `LIGHT0_*`, half and
  quarter resolution passes (`use_half_res_pass`, `use_quarter_res_pass`), and
  `AT_CUBEMAP_PASS` (distinct ambient light on a diffuse sphere), plus a
  `TIME`-dependent sky with `PROCESS_MODE_REALTIME` (`RADIANCE_SIZE_256`)
  changing ambient light over frames.
- `sky_lighting`: directional panorama ambient light on a white diffuse sphere,
  metal sphere reflections at roughness `0.0` and `0.6`, radiance sizes `32`,
  `128`, and `256` with `PROCESS_MODE_QUALITY` and `PROCESS_MODE_INCREMENTAL`,
  and runtime sky updates reaching the reflection.
- `gltf_runtime`: `GLTFDocument` round-trip via `append_from_scene` /
  `generate_buffer` and `append_from_buffer` / `generate_scene` for a mesh with
  vertex colours, a PNG texture, a second UV set (`UV2` with AO), a blend
  shape, and a skinned mesh with an `AnimationPlayer` animation, verified
  against the source scene.
- `image_loading`: PNG, JPG, and WebP (lossless and lossy) encoded via
  `Image.save_*_to_buffer` and decoded via `load_*_from_buffer` into
  `ImageTexture` (including a mipmapped PNG checkerboard),
  `PortableCompressedTexture2D` (lossless and lossy), and `ImageTexture.update`
  across 10 consecutive frames, with exact colours for lossless formats.
- `visual_shader`: spatial and `canvas_item` `VisualShader` graphs built in
  code (colour constant, `UV`, texture lookup, vector multiply, `mix`, and a
  colour uniform), verifying exact output colours before and after changing the
  uniform at run time.
- `csg_and_gridmap`: `CSGBox3D` minus `CSGSphere3D` and an L-shaped
  `CSGPolygon3D` (hole and silhouette at computed positions), CSG operation
  switched at run time (`SUBTRACTION` -> `UNION` -> `INTERSECTION`), and a
  `GridMap` with a `MeshLibrary` built in code (rotated cells, runtime cell
  update and erase, spanning multiple octants).
- `nodes_2d_shapes`: `Line2D` (width curve, gradient, texture, sharp/bevel/round
  joints, none/box/round caps), `Polygon2D` (UV, vertex colours, `Skeleton2D`
  with `Bone2D`), `MeshInstance2D`, `MultiMeshInstance2D`, `NinePatchRect`,
  `AnimatedSprite2D` frames set by hand, and `clip_children` (`CLIP_CHILDREN_ONLY`
  and `CLIP_CHILDREN_AND_DRAW`).
- `sprites_and_text_3d`: `Sprite3D` (billboard `DISABLED`/`ENABLED`/`FIXED_Y`,
  alpha cut `DISABLED`/`DISCARD`/`OPAQUE_PREPASS`/`HASH`, with
  `HASH` mixing kept and dropped pixels at partial alpha, `no_depth_test`,
  `fixed_size`), `Label3D` with outline (enabled and disabled),
  `AnimatedSprite3D` frame set by hand, and transparent draw order by
  `render_priority` and `sorting_offset`.
- `noise_and_drawable`: seamless `NoiseTexture2D` and `NoiseTexture3D` matching
  `FastNoiseLite.get_seamless_image` / `get_seamless_image_3d`, and
  `DrawableTexture2D` blits (when the class is present) with exact colours.
- `scene_swap`: three distinct 3D scenes built, displayed, and freed in turn
  for 6 rounds, with the third loaded each round via
  `ResourceLoader.load_threaded_request` from a `PackedScene` saved in `user://`,
  verifying every round matches round 0 pixel-for-pixel.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>`,
`skipped part: <name>: <what>: <reason>`, or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Skies and content check: passed` or `Skies and content check: FAILED (<names>)`.

Notes on coverage:
- In `gltf_runtime`, Godot 4.7.2's `GLTFDocument::_parse_meshes` checks
  `has_vertex_color` before decoding `COLOR_0` on primitive 0, so `ARRAY_COLOR`
  is preserved on the imported `ArrayMesh` while `vertex_color_use_as_albedo` is
  not auto-enabled on surface 0; the check verifies `ARRAY_COLOR` survived and
  enables `vertex_color_use_as_albedo` on the imported surface material before
  rendering.
- HDR 2D viewports (`use_hdr_2d = true`) are used for HDR sky checks and
  validated for finite, non-negative pixels; 8-bit viewports are not checked for
  NaN or negative values.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
