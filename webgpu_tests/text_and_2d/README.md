# Text and 2D check

Exercises font rendering, GUI drawing, and 2D scene nodes in the Forward+
renderer, comparing readback pixels from `ViewportTexture.get_image()` against
expected values computed in GDScript (exact values where documented, named
direction and margin constants otherwise):

- `font_glyphs`: generated bitmap `FontFile`s (`set_texture_image` /
  `set_glyph_*`) drawn with `draw_string`, checking exact pixels and placement
  for monochrome glyphs (`Image.FORMAT_LA8`), colour modulation, and an RGBA
  colour glyph image keeping its colours.
- `font_rasterised`: the built-in fallback font at sizes 8, 16, and 64
  (non-empty pixels lying inside `get_string_size`, second frame identical),
  and 8 new glyphs added every frame for 20 frames in the same font-size cache
  so the glyph atlas grows while earlier anchor text stays intact.
- `font_msdf`: `FontFile` with `multichannel_signed_distance_field` enabled,
  drawn at 1x and 8x scale (verifying the large glyph edge stays sharp with low
  intermediate-pixel ratio) and with a coloured `draw_string_outline`
  surrounding the fill.
- `font_modes`: `FONT_ANTIALIASING_NONE` (only full or empty pixels),
  `FONT_ANTIALIASING_GRAY` (intermediate grayscale edge pixels with equal RGB
  channels), `FONT_ANTIALIASING_LCD` on an opaque background (differing RGB
  channels at glyph edges under HRGB subpixel layout), and `Label` with
  `outline_size` and offset shadow.
- `rich_text`: `RichTextLabel` with per-span colours, background colour
  (`push_bgcolor`), an inline `ImageTexture` (`add_image`), underline
  (`push_underline`), and `visible_characters` clipping.
- `style_boxes`: `StyleBoxFlat` with corner radius, border, `border_blend`,
  drop shadow, and `anti_aliasing`; `StyleBoxTexture` with `STRETCH` vs `TILE`
  axes; and horizontal and vertical `StyleBoxLine`.
- `draw_calls`: `CanvasItem` custom drawing calls — `draw_circle` (filled and
  outline), `draw_arc`, `draw_line`, `draw_ellipse`, `draw_ellipse_arc`,
  `draw_polyline`, `draw_polyline_colors`, `draw_multiline`,
  `draw_multiline_colors`, `draw_dashed_line`, `draw_polygon` with UVs and
  per-vertex colours, `draw_colored_polygon`, `draw_primitive` with 1 to 4
  points, `draw_texture`, `draw_texture_rect_region` (`src_rect`),
  `draw_texture_rect` with `transpose`, negative size, and `tile = true`,
  `draw_mesh`, `draw_multimesh`, `draw_set_transform` with rotation, and
  `draw_set_transform_matrix` with skew.
- `gradients_and_generated_textures`: `GradientTexture1D` (LDR and `use_hdr` in
  a `use_hdr_2d` viewport with NaN/negative check), `GradientTexture2D` (linear
  with `REPEAT_NONE`, `REPEAT`, and `REPEAT_MIRROR`, plus `FILL_RADIAL`),
  `CurveTexture`, `AtlasTexture` with `region` and `margin`, a mipmapped
  checkerboard texture with `TEXTURE_FILTER_LINEAR_WITH_MIPMAPS` drawn at
  quarter size, and a `ViewportTexture` shown in another viewport.
- `tile_map`: `TileMapLayer` with a `TileSet` / `TileSetAtlasSource` built in
  code — horizontal/vertical flips and transpose, a modulated alternative tile,
  runtime `set_cell` and `erase_cell`, a 64x64 tile grid with a `Camera2D`
  offset, and `y_sort_enabled` against child `Node2D`s above and below the
  tile's Y.
- `canvas_layers_and_cameras`: `CanvasLayer` with `offset`, `scale`, and
  `follow_viewport_enabled`, `Camera2D` with `zoom` and `rotation`,
  `Parallax2D` with `repeat_size` and `repeat_times`, `CanvasModulate`, and
  `CanvasItem.visibility_layer` against `Viewport.canvas_cull_mask`.
- `back_buffer`: `BackBufferCopy` in `COPY_MODE_RECT` (which leaves the rest of
  the back buffer as it was) and `COPY_MODE_VIEWPORT` with a screen-reading shader,
  two sequential copies one after the other, and
  a `textureLod` mipmap read after a full copy blurring a high-contrast
  checkerboard towards its mean colour.
- `viewport_containers`: `SubViewportContainer` with `stretch = true` and
  `stretch_shrink = 2`, `SubViewport.size_2d_override` with
  `size_2d_override_stretch = true`, `Viewport.canvas_transform`, and
  `Viewport.snap_2d_transforms_to_pixel`.
- `many_batches`: 3000 `Sprite2D` items cycling across 8 textures, 3 materials
  (2 blend modes: `BLEND_MODE_MIX`, `BLEND_MODE_ADD`, and an unshaded RB-swap
  shader) in a known order across 256 cells, checking every cell against the
  simulated final colour.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check draws for several frames before reading back so async web readback
can settle, and prints `ok: <name>` or
`FAILED: <name>: <case>: got ... expected ...`, followed by
`Text and 2D check: passed` or `Text and 2D check: FAILED (<names>)`.

Notes on coverage:
- `demo_sweep` runs this project with the Mobile renderer, on the web and in CI
  (it is not in `FORWARD_PLUS_CHECKS`). The first line of the output names the
  renderer that ran.
- `draw_animation_slice` is left out (depends on wall-clock animation time).
- Features already covered by `scene_features` (`canvas_items`), `godot_shaders`
  (`canvas_builtins`), and `scene_effects` (`lights_2d`) are not repeated.
- `gui/theme/lcd_subpixel_layout=1` (HRGB) is set in `project.godot` so
  `FONT_ANTIALIASING_LCD` uses a deterministic subpixel layout.
- NaN/infinity/negative checks are run only on `use_hdr_2d` viewports.
- On the desktop the project quits by itself with exit code 0 on pass or 1 on
  failure.
- On the web it keeps running so the console output stays readable.
