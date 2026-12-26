extends RefCounted
## GUI and 2D drawing checks: RichTextLabel, StyleBox variants, CanvasItem
## draw_* calls, and generated/gradient/atlas/mipmapped/viewport textures.

const RTL_MIN_COLOR_PIXELS := 30
const RTL_MIN_BG_PIXELS := 120
const RTL_MIN_IMG_PIXELS := 180
const RTL_MIN_UNDERLINE_EXTRA := 15

const SB_AA_MIN_MID_PIXELS := 8
const SB_SHADOW_MIN_PIXELS := 40

const GRAD_TOL := 0.04
const MIP_MEAN_TOL := 0.08


static func _make_quadrant_image(
	sz: int, tl: Color, tr: Color, bl: Color, br: Color
) -> Image:
	var img := Image.create(sz, sz, false, Image.FORMAT_RGBA8)
	var half := sz / 2
	img.fill_rect(Rect2i(0, 0, half, half), tl)
	img.fill_rect(Rect2i(half, 0, sz - half, half), tr)
	img.fill_rect(Rect2i(0, half, half, sz - half), bl)
	img.fill_rect(Rect2i(half, half, sz - half, sz - half), br)
	return img


static func check_rich_text(ctx) -> bool:
	var vp: SubViewport = ctx.make_viewport(Vector2i(256, 96))
	ctx.add_rect(vp, Vector2.ZERO, Vector2(256, 96), Color.BLACK)

	var col_red := Color(0.95, 0.15, 0.15, 1.0)
	var col_green := Color(0.15, 0.95, 0.2, 1.0)
	var col_bg := Color(0.9, 0.85, 0.1, 1.0)
	var col_blue := Color(0.1, 0.2, 0.9, 1.0)
	var col_img := Color(0.95, 0.15, 0.9, 1.0)
	var col_cyan := Color(0.1, 0.9, 0.95, 1.0)

	var inline_tex := ImageTexture.create_from_image(
		ctx.make_solid_image(16, 16, Image.FORMAT_RGBA8, col_img)
	)

	var rtl := RichTextLabel.new()
	rtl.position = Vector2(4, 4)
	rtl.size = Vector2(248, 44)
	rtl.scroll_active = false
	rtl.fit_content = false
	rtl.add_theme_font_size_override("normal_font_size", 22)
	rtl.push_color(col_red)
	rtl.add_text("HH")
	rtl.pop()
	rtl.push_color(col_green)
	rtl.add_text("MM")
	rtl.pop()
	rtl.push_bgcolor(col_bg)
	rtl.push_color(col_blue)
	rtl.add_text("WW")
	rtl.pop()
	rtl.pop()
	rtl.add_image(inline_tex, 16, 16)
	vp.add_child(rtl)

	# Second row: compare underlined "TTTT" (left) vs non-underlined "TTTT" (right)
	# so underline pixels are cleanly distinguished from glyph strokes.
	var rtl_u := RichTextLabel.new()
	rtl_u.position = Vector2(4, 52)
	rtl_u.size = Vector2(120, 40)
	rtl_u.scroll_active = false
	rtl_u.add_theme_font_size_override("normal_font_size", 22)
	rtl_u.push_color(col_cyan)
	rtl_u.push_underline()
	rtl_u.add_text("TTTT")
	rtl_u.pop()
	rtl_u.pop()
	vp.add_child(rtl_u)

	var rtl_plain := RichTextLabel.new()
	rtl_plain.position = Vector2(132, 52)
	rtl_plain.size = Vector2(120, 40)
	rtl_plain.scroll_active = false
	rtl_plain.add_theme_font_size_override("normal_font_size", 22)
	rtl_plain.push_color(col_cyan)
	rtl_plain.add_text("TTTT")
	rtl_plain.pop()
	vp.add_child(rtl_plain)

	var img_all: Image = await ctx.read_viewport(vp)
	if not ctx.expect_image_valid("rtl_all_image", img_all):
		return true

	var count_top := func(img: Image) -> Dictionary:
		var red_n := 0
		var green_n := 0
		var bg_n := 0
		var img_n := 0
		for y in range(0, 48):
			for x in range(0, 256):
				var c := img.get_pixel(x, y)
				if c.r > 0.7 and c.g < 0.35 and c.b < 0.35:
					red_n += 1
				elif c.g > 0.7 and c.r < 0.35 and c.b < 0.35:
					green_n += 1
				elif c.r > 0.75 and c.g > 0.7 and c.b < 0.3:
					bg_n += 1
				elif c.r > 0.75 and c.b > 0.7 and c.g < 0.35:
					img_n += 1
		return {"red": red_n, "green": green_n, "bg": bg_n, "img": img_n}

	var c_all: Dictionary = count_top.call(img_all)
	ctx.expect_true(
		"rtl_red_text", c_all["red"] >= RTL_MIN_COLOR_PIXELS, str(c_all["red"]), ">= %d" % RTL_MIN_COLOR_PIXELS
	)
	ctx.expect_true(
		"rtl_green_text",
		c_all["green"] >= RTL_MIN_COLOR_PIXELS,
		str(c_all["green"]),
		">= %d" % RTL_MIN_COLOR_PIXELS
	)
	ctx.expect_true(
		"rtl_bgcolor", c_all["bg"] >= RTL_MIN_BG_PIXELS, str(c_all["bg"]), ">= %d" % RTL_MIN_BG_PIXELS
	)
	ctx.expect_true(
		"rtl_inline_image",
		c_all["img"] >= RTL_MIN_IMG_PIXELS,
		str(c_all["img"]),
		">= %d" % RTL_MIN_IMG_PIXELS
	)

	# Underline adds cyan pixels compared to the identical plain text beside it
	# (RichTextLabel draws default underlines at underline_alpha=50%).
	var cyan_u := 0
	var cyan_p := 0
	for y in range(52, 92):
		for dx in range(116):
			var cu := img_all.get_pixel(4 + dx, y)
			var cp := img_all.get_pixel(132 + dx, y)
			if cu.g > 0.25 and cu.b > 0.25 and cu.r < 0.35:
				cyan_u += 1
			if cp.g > 0.25 and cp.b > 0.25 and cp.r < 0.35:
				cyan_p += 1
	ctx.expect_true(
		"rtl_underline_extra_pixels",
		cyan_u - cyan_p >= RTL_MIN_UNDERLINE_EXTRA,
		"underlined=%d plain=%d diff=%d" % [cyan_u, cyan_p, cyan_u - cyan_p],
		"diff >= %d" % RTL_MIN_UNDERLINE_EXTRA
	)

	# visible_characters = 2 keeps only the red "HH" and hides green, bgcolor, and inline image.
	rtl.visible_characters = 2
	var img_vis: Image = await ctx.read_viewport(vp)
	var c_vis: Dictionary = count_top.call(img_vis)
	ctx.expect_true(
		"rtl_visible_chars_keeps_red",
		c_vis["red"] >= RTL_MIN_COLOR_PIXELS,
		str(c_vis["red"]),
		">= %d" % RTL_MIN_COLOR_PIXELS
	)
	ctx.expect_int("rtl_visible_chars_hides_green", c_vis["green"], 0)
	ctx.expect_int("rtl_visible_chars_hides_bg", c_vis["bg"], 0)
	ctx.expect_int("rtl_visible_chars_hides_image", c_vis["img"], 0)
	return true


static func check_style_boxes(ctx) -> bool:
	var vp: SubViewport = ctx.make_viewport(Vector2i(256, 112))
	ctx.add_rect(vp, Vector2.ZERO, Vector2(256, 112), Color.BLACK)

	# (a) StyleBoxFlat: corner radius, border, and antialiasing at (8, 8) size 44x44.
	var col_a_bg := Color(0.2, 0.75, 0.3, 1.0)
	var col_a_bd := Color(0.95, 0.85, 0.15, 1.0)
	var sb_round := StyleBoxFlat.new()
	sb_round.bg_color = col_a_bg
	sb_round.border_color = col_a_bd
	sb_round.set_border_width_all(6)
	sb_round.set_corner_radius_all(14)
	sb_round.corner_detail = 12
	sb_round.anti_aliasing = true
	sb_round.anti_aliasing_size = 1.5
	var p_round := Panel.new()
	p_round.position = Vector2(8, 8)
	p_round.size = Vector2(44, 44)
	p_round.add_theme_stylebox_override("panel", sb_round)
	vp.add_child(p_round)

	# (b) StyleBoxFlat: border_blend = true at (64, 8) size 44x44.
	var col_b_bg := Color(0.1, 0.15, 0.9, 1.0)
	var col_b_bd := Color(0.9, 0.15, 0.1, 1.0)
	var sb_blend := StyleBoxFlat.new()
	sb_blend.bg_color = col_b_bg
	sb_blend.border_color = col_b_bd
	sb_blend.set_border_width_all(12)
	sb_blend.border_blend = true
	sb_blend.anti_aliasing = false
	var p_blend := Panel.new()
	p_blend.position = Vector2(64, 8)
	p_blend.size = Vector2(44, 44)
	p_blend.add_theme_stylebox_override("panel", sb_blend)
	vp.add_child(p_blend)

	# (c) StyleBoxFlat: shadow at (124, 8) size 32x32 with bright green shadow offset (+8, +8).
	var col_c_bg := Color(0.85, 0.2, 0.75, 1.0)
	var col_c_shad := Color(0.1, 0.9, 0.2, 0.9)
	var sb_shad := StyleBoxFlat.new()
	sb_shad.bg_color = col_c_bg
	sb_shad.anti_aliasing = false
	sb_shad.shadow_color = col_c_shad
	sb_shad.shadow_size = 6
	sb_shad.shadow_offset = Vector2(8, 8)
	var p_shad := Panel.new()
	p_shad.position = Vector2(124, 8)
	p_shad.size = Vector2(32, 32)
	p_shad.add_theme_stylebox_override("panel", sb_shad)
	vp.add_child(p_shad)

	# (d) StyleBoxTexture: STRETCH vs TILE axes from a 12x12 texture (4px margin, 4x4 4-quadrant center).
	var c_corner := Color(0.9, 0.1, 0.9, 1.0)
	var c_edge := Color(0.1, 0.85, 0.9, 1.0)
	var c_tl := Color(0.95, 0.15, 0.15, 1.0)
	var c_tr := Color(0.15, 0.9, 0.2, 1.0)
	var c_bl := Color(0.15, 0.25, 0.95, 1.0)
	var c_br := Color(0.95, 0.85, 0.1, 1.0)
	var sbt_img := Image.create(12, 12, false, Image.FORMAT_RGBA8)
	sbt_img.fill(c_edge)
	sbt_img.fill_rect(Rect2i(0, 0, 4, 4), c_corner)
	sbt_img.fill_rect(Rect2i(8, 0, 4, 4), c_corner)
	sbt_img.fill_rect(Rect2i(0, 8, 4, 4), c_corner)
	sbt_img.fill_rect(Rect2i(8, 8, 4, 4), c_corner)
	sbt_img.fill_rect(Rect2i(4, 4, 2, 2), c_tl)
	sbt_img.fill_rect(Rect2i(6, 4, 2, 2), c_tr)
	sbt_img.fill_rect(Rect2i(4, 6, 2, 2), c_bl)
	sbt_img.fill_rect(Rect2i(6, 6, 2, 2), c_br)
	var sbt_tex := ImageTexture.create_from_image(sbt_img)

	var sb_stretch := StyleBoxTexture.new()
	sb_stretch.texture = sbt_tex
	sb_stretch.set_texture_margin_all(4.0)
	sb_stretch.axis_stretch_horizontal = StyleBoxTexture.AXIS_STRETCH_MODE_STRETCH
	sb_stretch.axis_stretch_vertical = StyleBoxTexture.AXIS_STRETCH_MODE_STRETCH
	var p_stretch := Panel.new()
	p_stretch.position = Vector2(176, 8)
	p_stretch.size = Vector2(32, 32)
	p_stretch.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	p_stretch.add_theme_stylebox_override("panel", sb_stretch)
	vp.add_child(p_stretch)

	var sb_tile := StyleBoxTexture.new()
	sb_tile.texture = sbt_tex
	sb_tile.set_texture_margin_all(4.0)
	sb_tile.axis_stretch_horizontal = StyleBoxTexture.AXIS_STRETCH_MODE_TILE
	sb_tile.axis_stretch_vertical = StyleBoxTexture.AXIS_STRETCH_MODE_TILE
	var p_tile := Panel.new()
	p_tile.position = Vector2(216, 8)
	p_tile.size = Vector2(32, 32)
	p_tile.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	p_tile.add_theme_stylebox_override("panel", sb_tile)
	vp.add_child(p_tile)

	# (e) StyleBoxLine horizontal and vertical drawn on bottom row.
	var col_hline := Color(0.95, 0.5, 0.1, 1.0)
	var col_vline := Color(0.2, 0.9, 0.9, 1.0)
	var sb_hline := StyleBoxLine.new()
	sb_hline.color = col_hline
	sb_hline.thickness = 4
	sb_hline.vertical = false
	sb_hline.grow_begin = 0.0
	sb_hline.grow_end = 0.0

	var sb_vline := StyleBoxLine.new()
	sb_vline.color = col_vline
	sb_vline.thickness = 4
	sb_vline.vertical = true
	sb_vline.grow_begin = 0.0
	sb_vline.grow_end = 0.0

	var draw_lines := func(canvas: CanvasItem) -> void:
		canvas.draw_style_box(sb_hline, Rect2(16, 80, 80, 12))
		canvas.draw_style_box(sb_vline, Rect2(120, 64, 12, 40))
	ctx.make_draw_node(vp, draw_lines, [sb_hline, sb_vline])

	var img: Image = await ctx.read_viewport(vp)
	if not ctx.expect_image_valid("style_boxes_image", img):
		return true

	# (a) Rounded corner clipped, interior, border, and AA intermediate pixels on corner arc.
	ctx.expect_pixel_rgb("sb_round_corner_clipped", img, 9, 9, Color.BLACK)
	ctx.expect_pixel_rgb("sb_round_border", img, 30, 10, col_a_bd)
	ctx.expect_pixel_rgb("sb_round_interior", img, 30, 30, col_a_bg)
	var aa_mid := 0
	for y in range(6, 24):
		for x in range(6, 24):
			var c := img.get_pixel(x, y)
			var near_bg := maxf(maxf(c.r, c.g), c.b) <= 0.05
			var near_bd := (
				absf(c.r - col_a_bd.r) <= 0.05
				and absf(c.g - col_a_bd.g) <= 0.05
				and absf(c.b - col_a_bd.b) <= 0.05
			)
			var near_fill := (
				absf(c.r - col_a_bg.r) <= 0.05
				and absf(c.g - col_a_bg.g) <= 0.05
				and absf(c.b - col_a_bg.b) <= 0.05
			)
			if not near_bg and not near_bd and not near_fill:
				aa_mid += 1
	ctx.expect_true(
		"sb_round_aa_intermediate",
		aa_mid >= SB_AA_MIN_MID_PIXELS,
		str(aa_mid),
		">= %d" % SB_AA_MIN_MID_PIXELS
	)

	# (b) Border blend: outer edge red, interior blue, mid-border blended red+blue.
	ctx.expect_pixel_rgb("sb_blend_interior", img, 86, 30, col_b_bg)
	var outer_px := img.get_pixel(64, 30)
	ctx.expect_true(
		"sb_blend_outer_red",
		outer_px.r > 0.7 and outer_px.b < 0.3,
		ctx.fmt_color(outer_px),
		"r > 0.7 and b < 0.3"
	)
	var mid_px := img.get_pixel(70, 30)
	ctx.expect_true(
		"sb_blend_midpoint",
		mid_px.r > 0.3 and mid_px.b > 0.3,
		ctx.fmt_color(mid_px),
		"both r > 0.3 and b > 0.3"
	)

	# (c) Shadow: green shadow below/right of box, black above/left.
	ctx.expect_pixel_rgb("sb_shadow_box_center", img, 140, 24, col_c_bg)
	ctx.expect_pixel_rgb("sb_shadow_topleft_clear", img, 118, 4, Color.BLACK)
	var shad_px := 0
	for y in range(41, 56):
		for x in range(132, 168):
			var c := img.get_pixel(x, y)
			if c.g > 0.25 and c.r < 0.2:
				shad_px += 1
	ctx.expect_true(
		"sb_shadow_visible",
		shad_px >= SB_SHADOW_MIN_PIXELS,
		str(shad_px),
		">= %d" % SB_SHADOW_MIN_PIXELS
	)

	# (d) StyleBoxTexture stretch vs tile.
	# Stretch: inner 24x24 at (180..203, 12..35) -> left half (x=180..191) top=red, right half (x=192..203) top=green.
	ctx.expect_pixel_rgb("sb_tex_stretch_corner", img, 178, 10, c_corner)
	ctx.expect_pixel_rgb("sb_tex_stretch_tl_a", img, 182, 14, c_tl)
	ctx.expect_pixel_rgb("sb_tex_stretch_tl_b", img, 188, 14, c_tl)
	ctx.expect_pixel_rgb("sb_tex_stretch_tr", img, 198, 14, c_tr)
	# Tile: inner 24x24 at (220..243, 12..35) repeats 4x4 pattern -> (220..221)=TL, (222..223)=TR, (224..225)=TL, (226..227)=TR.
	ctx.expect_pixel_rgb("sb_tex_tile_corner", img, 218, 10, c_corner)
	ctx.expect_pixel_rgb("sb_tex_tile_0_tl", img, 221, 13, c_tl)
	ctx.expect_pixel_rgb("sb_tex_tile_0_tr", img, 223, 13, c_tr)
	ctx.expect_pixel_rgb("sb_tex_tile_1_tl", img, 225, 13, c_tl)
	ctx.expect_pixel_rgb("sb_tex_tile_1_tr", img, 227, 13, c_tr)
	ctx.expect_pixel_rgb("sb_tex_tile_1_bl", img, 225, 15, c_bl)

	# (e) StyleBoxLine horizontal and vertical.
	ctx.expect_pixel_rgb("sb_hline_on", img, 56, 81, col_hline)
	ctx.expect_pixel_rgb("sb_hline_off", img, 56, 72, Color.BLACK)
	ctx.expect_pixel_rgb("sb_vline_on", img, 121, 84, col_vline)
	ctx.expect_pixel_rgb("sb_vline_off", img, 112, 84, Color.BLACK)
	return true


static func _has_color_in_rect(
	img: Image, rect: Rect2i, exp: Color, tol: float
) -> bool:
	for y in range(rect.position.y, rect.position.y + rect.size.y):
		for x in range(rect.position.x, rect.position.x + rect.size.x):
			var c := img.get_pixel(x, y)
			if (
				absf(c.r - exp.r) <= tol
				and absf(c.g - exp.g) <= tol
				and absf(c.b - exp.b) <= tol
			):
				return true
	return false


static func check_draw_calls(ctx) -> bool:
	var vp: SubViewport = ctx.make_viewport(
		Vector2i(256, 196),
		{
			"texture_filter": Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_FILTER_NEAREST,
			"texture_repeat": Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_REPEAT_ENABLED,
		}
	)
	ctx.add_rect(vp, Vector2.ZERO, Vector2(256, 196), Color.BLACK)

	var col_circ_fill := Color(0.9, 0.15, 0.15, 1.0)
	var col_circ_out := Color(0.15, 0.9, 0.25, 1.0)
	var col_arc := Color(0.15, 0.85, 0.95, 1.0)
	var col_poly_line := Color(0.95, 0.85, 0.1, 1.0)
	var col_multi := Color(0.9, 0.2, 0.85, 1.0)
	var col_dash := Color(0.95, 0.5, 0.1, 1.0)

	# 2x1 texture for draw_polygon UV * vertex colour verification.
	var poly_img := Image.create(2, 1, false, Image.FORMAT_RGBA8)
	poly_img.set_pixel(0, 0, Color(1.0, 0.5, 1.0, 1.0))
	poly_img.set_pixel(1, 0, Color(0.5, 1.0, 1.0, 1.0))
	var poly_tex := ImageTexture.create_from_image(poly_img)

	# 4x4 4-quadrant texture for texture rect region, transpose, negative size, and tile.
	var q_tl := Color(0.95, 0.15, 0.15, 1.0)
	var q_tr := Color(0.15, 0.9, 0.2, 1.0)
	var q_bl := Color(0.15, 0.25, 0.95, 1.0)
	var q_br := Color(0.95, 0.85, 0.1, 1.0)
	var quad_tex := ImageTexture.create_from_image(_make_quadrant_image(4, q_tl, q_tr, q_bl, q_br))
	var white_tex := ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color.WHITE)
	)

	# 2D ArrayMesh (20x20 quad) for draw_mesh.
	var mesh_2d := ArrayMesh.new()
	var m_arr := []
	m_arr.resize(Mesh.ARRAY_MAX)
	m_arr[Mesh.ARRAY_VERTEX] = PackedVector2Array([
		Vector2(0, 0), Vector2(20, 0), Vector2(20, 20),
		Vector2(0, 0), Vector2(20, 20), Vector2(0, 20),
	])
	m_arr[Mesh.ARRAY_TEX_UV] = PackedVector2Array([
		Vector2(0, 0), Vector2(1, 0), Vector2(1, 1),
		Vector2(0, 0), Vector2(1, 1), Vector2(0, 1),
	])
	mesh_2d.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, m_arr)

	# 2D MultiMesh (2 coloured quads) for draw_multimesh.
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_2D
	mm.use_colors = true
	mm.mesh = mesh_2d
	mm.instance_count = 2
	var col_mm0 := Color(0.25, 0.9, 0.6, 1.0)
	var col_mm1 := Color(0.85, 0.4, 0.95, 1.0)
	mm.set_instance_transform_2d(0, Transform2D(0.0, Vector2(36, 124)))
	mm.set_instance_color(0, col_mm0)
	mm.set_instance_transform_2d(1, Transform2D(0.0, Vector2(64, 124)))
	mm.set_instance_color(1, col_mm1)

	var col_p1 := Color(0.95, 0.95, 0.95, 1.0)
	var col_p2 := Color(0.4, 0.95, 0.4, 1.0)
	var col_p3 := Color(0.95, 0.4, 0.4, 1.0)
	var col_p4 := Color(0.4, 0.5, 0.95, 1.0)
	var col_mesh := Color(0.75, 0.9, 0.25, 1.0)
	var col_rot := Color(0.95, 0.3, 0.5, 1.0)
	var col_skew := Color(0.3, 0.85, 0.95, 1.0)
	var col_line := Color(0.9, 0.65, 0.2, 1.0)
	var col_ellipse := Color(0.6, 0.95, 0.35, 1.0)
	var col_ell_arc := Color(0.95, 0.4, 0.75, 1.0)
	var col_cpoly := Color(0.35, 0.65, 0.95, 1.0)
	var col_plc_a := Color(0.95, 0.2, 0.2, 1.0)
	var col_plc_b := Color(0.2, 0.95, 0.2, 1.0)
	var col_mlc_a := Color(0.2, 0.4, 0.95, 1.0)
	var col_mlc_b := Color(0.95, 0.9, 0.2, 1.0)
	var skew_xform := Transform2D(0.0, Vector2.ONE, 0.5, Vector2(148, 124))

	var draw_fn := func(canvas: CanvasItem) -> void:
		# Row 0 (y=4..40): circle filled, circle outline, arc, polyline, multiline, dashed line.
		canvas.draw_circle(Vector2(20, 20), 12.0, col_circ_fill, true)
		canvas.draw_circle(Vector2(56, 20), 12.0, col_circ_out, false, 3.0)
		canvas.draw_arc(Vector2(92, 20), 12.0, 0.0, PI * 0.5, 16, col_arc, 3.0)
		canvas.draw_polyline(
			PackedVector2Array([Vector2(116, 10), Vector2(138, 10), Vector2(138, 32)]),
			col_poly_line,
			4.0
		)
		canvas.draw_multiline(
			PackedVector2Array([
				Vector2(150, 12), Vector2(174, 12),
				Vector2(150, 28), Vector2(174, 28),
			]),
			col_multi,
			4.0
		)
		canvas.draw_dashed_line(Vector2(184, 20), Vector2(248, 20), col_dash, 4.0, 8.0, false)

		# Row 1 (y=48..84): polygon with UV+colours, draw_primitive 1..4 points.
		canvas.draw_polygon(
			PackedVector2Array([
				Vector2(8, 48), Vector2(40, 48), Vector2(40, 80), Vector2(8, 80),
			]),
			PackedColorArray([
				Color(1.0, 1.0, 0.2, 1.0),
				Color(1.0, 1.0, 0.2, 1.0),
				Color(1.0, 1.0, 0.8, 1.0),
				Color(1.0, 1.0, 0.8, 1.0),
			]),
			PackedVector2Array([Vector2(0, 0), Vector2(1, 0), Vector2(1, 1), Vector2(0, 1)]),
			poly_tex
		)
		canvas.draw_primitive(
			PackedVector2Array([Vector2(56.5, 64.5)]),
			PackedColorArray([col_p1]),
			PackedVector2Array([Vector2.ZERO])
		)
		canvas.draw_primitive(
			PackedVector2Array([Vector2(68, 64.5), Vector2(88, 64.5)]),
			PackedColorArray([col_p2, col_p2]),
			PackedVector2Array([Vector2.ZERO, Vector2.RIGHT])
		)
		canvas.draw_primitive(
			PackedVector2Array([Vector2(96, 52), Vector2(120, 52), Vector2(96, 76)]),
			PackedColorArray([col_p3, col_p3, col_p3]),
			PackedVector2Array([Vector2.ZERO, Vector2.RIGHT, Vector2.DOWN])
		)
		canvas.draw_primitive(
			PackedVector2Array([
				Vector2(128, 52), Vector2(152, 52), Vector2(152, 76), Vector2(128, 76),
			]),
			PackedColorArray([col_p4, col_p4, col_p4, col_p4]),
			PackedVector2Array([Vector2.ZERO, Vector2.RIGHT, Vector2.ONE, Vector2.DOWN])
		)

		# Row 2 (y=92..116): texture rect region, transpose, negative size, tiled.
		canvas.draw_texture_rect_region(
			quad_tex, Rect2(8, 92, 16, 16), Rect2(2, 0, 2, 2)
		)
		canvas.draw_texture_rect(quad_tex, Rect2(32, 92, 16, 16), false, Color.WHITE, true)
		canvas.draw_texture_rect(quad_tex, Rect2(56, 92, -16, 16), false, Color.WHITE, false)
		canvas.draw_texture_rect(quad_tex, Rect2(84, 92, 16, 16), true, Color.WHITE, false)

		# Row 3 (y=124..152): draw_mesh, draw_multimesh, draw_set_transform (rotation) & skew.
		canvas.draw_mesh(mesh_2d, white_tex, Transform2D(0.0, Vector2(8, 124)), col_mesh)
		canvas.draw_multimesh(mm, white_tex)

		# Rotation 90 deg CW around (108, 124): local Rect2(0, -4, 24, 8) maps to x=104..112, y=124..148.
		canvas.draw_set_transform(Vector2(108, 124), PI * 0.5, Vector2.ONE)
		canvas.draw_rect(Rect2(0, -4, 24, 8), col_rot, true)

		# Skew via draw_set_transform_matrix.
		canvas.draw_set_transform_matrix(skew_xform)
		canvas.draw_rect(Rect2(0, 0, 16, 20), col_skew, true)
		canvas.draw_set_transform_matrix(Transform2D.IDENTITY)

		# Row 4 (y=160..192): draw_line, draw_ellipse, draw_ellipse_arc, draw_colored_polygon,
		# draw_polyline_colors, draw_multiline_colors, draw_texture.
		canvas.draw_line(Vector2(8, 176), Vector2(36, 176), col_line, 4.0)
		canvas.draw_ellipse(Vector2(56, 176), 12.0, 6.0, col_ellipse, true)
		canvas.draw_ellipse_arc(Vector2(88, 176), 12.0, 8.0, 0.0, PI * 0.5, 16, col_ell_arc, 3.0)
		canvas.draw_colored_polygon(
			PackedVector2Array([
				Vector2(110, 164), Vector2(130, 164), Vector2(130, 184), Vector2(110, 184),
			]),
			col_cpoly
		)
		canvas.draw_polyline_colors(
			PackedVector2Array([Vector2(140, 168), Vector2(160, 168), Vector2(160, 188)]),
			PackedColorArray([col_plc_a, col_plc_a, col_plc_b]),
			4.0
		)
		canvas.draw_multiline_colors(
			PackedVector2Array([
				Vector2(172, 168), Vector2(196, 168),
				Vector2(172, 184), Vector2(196, 184),
			]),
			PackedColorArray([col_mlc_a, col_mlc_b]),
			4.0
		)
		canvas.draw_texture(quad_tex, Vector2(208, 172))

	var node: Node2D = ctx.make_draw_node(
		vp, draw_fn, [poly_tex, quad_tex, white_tex, mesh_2d, mm]
	)
	node.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	node.texture_repeat = CanvasItem.TEXTURE_REPEAT_ENABLED

	var img: Image = await ctx.read_viewport(vp)
	if not ctx.expect_image_valid("draw_calls_image", img):
		return true

	# Circles, arc, polyline, multiline, dashed line.
	ctx.expect_pixel_rgb("circle_filled_in", img, 20, 20, col_circ_fill)
	ctx.expect_pixel_rgb("circle_filled_out", img, 6, 6, Color.BLACK)
	ctx.expect_pixel_rgb("circle_outline_center_empty", img, 56, 20, Color.BLACK)
	ctx.expect_pixel_rgb("circle_outline_rim", img, 68, 20, col_circ_out)
	ctx.expect_pixel_rgb("arc_on", img, 100, 28, col_arc)
	ctx.expect_pixel_rgb("arc_off_opposite", img, 84, 12, Color.BLACK)
	ctx.expect_pixel_rgb("polyline_leg1", img, 126, 10, col_poly_line)
	ctx.expect_pixel_rgb("polyline_leg2", img, 138, 22, col_poly_line)
	ctx.expect_pixel_rgb("polyline_inside_empty", img, 124, 24, Color.BLACK)
	ctx.expect_pixel_rgb("multiline_seg1", img, 162, 12, col_multi)
	ctx.expect_pixel_rgb("multiline_seg2", img, 162, 28, col_multi)
	ctx.expect_pixel_rgb("multiline_gap", img, 162, 20, Color.BLACK)
	ctx.expect_pixel_rgb("dashed_dash0", img, 188, 20, col_dash)
	ctx.expect_pixel_rgb("dashed_gap0", img, 196, 20, Color.BLACK)
	ctx.expect_pixel_rgb("dashed_dash1", img, 204, 20, col_dash)

	# draw_polygon with UV and interpolated vertex colours.
	# At (14, 52): left texel (1, 0.5, 1), v=(52.5-48)/32=0.140625 -> blue=lerp(0.2,0.8,v)=0.2844.
	var v_top := (52.5 - 48.0) / 32.0
	var v_bot := (76.5 - 48.0) / 32.0
	ctx.expect_pixel_rgb(
		"polygon_uv_color_tl", img, 14, 52, Color(1.0, 0.5, lerpf(0.2, 0.8, v_top)), 0.02
	)
	ctx.expect_pixel_rgb(
		"polygon_uv_color_br", img, 34, 76, Color(0.5, 1.0, lerpf(0.2, 0.8, v_bot)), 0.02
	)

	# draw_primitive 1..4 points.
	ctx.expect_true(
		"primitive_1_point",
		_has_color_in_rect(img, Rect2i(55, 63, 3, 3), col_p1, ctx.TOL_8BIT),
		"not found in 3x3 around (56,64)",
		ctx.fmt_color(col_p1)
	)
	ctx.expect_pixel_rgb("primitive_1_outside", img, 50, 64, Color.BLACK)
	ctx.expect_true(
		"primitive_2_line",
		_has_color_in_rect(img, Rect2i(76, 63, 3, 3), col_p2, ctx.TOL_8BIT),
		"not found along (68..88, 64)",
		ctx.fmt_color(col_p2)
	)
	ctx.expect_pixel_rgb("primitive_2_off", img, 76, 74, Color.BLACK)
	ctx.expect_pixel_rgb("primitive_3_tri_in", img, 102, 58, col_p3)
	ctx.expect_pixel_rgb("primitive_3_tri_out", img, 114, 72, Color.BLACK)
	ctx.expect_pixel_rgb("primitive_4_quad_in", img, 140, 64, col_p4)

	# Texture rect region, transpose, negative size, tiled.
	ctx.expect_pixel_rgb("tex_rect_region", img, 16, 100, q_tr)
	# Transpose swaps TR (green) and BL (blue).
	ctx.expect_pixel_rgb("tex_rect_transpose_tl", img, 36, 96, q_tl)
	ctx.expect_pixel_rgb("tex_rect_transpose_tr", img, 44, 96, q_bl)
	ctx.expect_pixel_rgb("tex_rect_transpose_bl", img, 36, 104, q_tr)
	# Negative width Rect2(72, 92, -16, 16) occupies x=56..72 flipped horizontally: left=TR(green), right=TL(red).
	ctx.expect_pixel_rgb("tex_rect_neg_size_left", img, 60, 96, q_tr)
	ctx.expect_pixel_rgb("tex_rect_neg_size_right", img, 68, 96, q_tl)
	# Tiled 4x4 texture into (84..100, 92..108) repeats every 4px.
	ctx.expect_pixel_rgb("tex_rect_tile_0_tl", img, 85, 93, q_tl)
	ctx.expect_pixel_rgb("tex_rect_tile_0_tr", img, 87, 93, q_tr)
	ctx.expect_pixel_rgb("tex_rect_tile_2_tl", img, 93, 101, q_tl)
	ctx.expect_pixel_rgb("tex_rect_tile_2_br", img, 95, 103, q_br)

	# draw_mesh and draw_multimesh.
	ctx.expect_pixel_rgb("draw_mesh_interior", img, 18, 134, col_mesh)
	ctx.expect_pixel_rgb("draw_multimesh_0", img, 46, 134, col_mm0)
	ctx.expect_pixel_rgb("draw_multimesh_1", img, 74, 134, col_mm1)

	# draw_set_transform rotation (vertical strip at x=108, y=124..148; horizontal (124, 124) empty).
	ctx.expect_pixel_rgb("transform_rot_on", img, 108, 140, col_rot)
	ctx.expect_pixel_rgb("transform_rot_off", img, 124, 124, Color.BLACK)

	# draw_set_transform_matrix skew: compute exact transformed point of local (8, 16) and unskewed empty corner.
	var skewed_pt: Vector2 = skew_xform * Vector2(8.0, 16.0)
	ctx.expect_pixel_rgb(
		"transform_skew_on", img, int(round(skewed_pt.x)), int(round(skewed_pt.y)), col_skew
	)
	# Local (0, 16) shifts in X by skew; verify the opposite side outside the skewed quad is black.
	var unskew_outside: Vector2 = skew_xform * Vector2(-6.0, 16.0)
	ctx.expect_pixel_rgb(
		"transform_skew_off",
		img,
		int(round(unskew_outside.x)),
		int(round(unskew_outside.y)),
		Color.BLACK
	)

	# Row 4: draw_line, draw_ellipse, draw_ellipse_arc, draw_colored_polygon,
	# draw_polyline_colors, draw_multiline_colors, draw_texture.
	ctx.expect_pixel_rgb("draw_line_on", img, 22, 176, col_line)
	ctx.expect_pixel_rgb("draw_line_off", img, 22, 166, Color.BLACK)
	ctx.expect_pixel_rgb("draw_ellipse_in", img, 56, 176, col_ellipse)
	ctx.expect_pixel_rgb("draw_ellipse_out_minor", img, 56, 164, Color.BLACK)
	ctx.expect_pixel_rgb("draw_ellipse_arc_on", img, 96, 182, col_ell_arc)
	ctx.expect_pixel_rgb("draw_ellipse_arc_off", img, 80, 170, Color.BLACK)
	ctx.expect_pixel_rgb("draw_colored_polygon_in", img, 120, 174, col_cpoly)
	ctx.expect_pixel_rgb("draw_polyline_colors_seg0", img, 150, 168, col_plc_a)
	ctx.expect_pixel_rgb("draw_polyline_colors_seg1_end", img, 160, 186, col_plc_b, 0.15)
	ctx.expect_pixel_rgb("draw_multiline_colors_seg0", img, 184, 168, col_mlc_a)
	ctx.expect_pixel_rgb("draw_multiline_colors_seg1", img, 184, 184, col_mlc_b)
	ctx.expect_pixel_rgb("draw_texture_tl", img, 209, 173, q_tl)
	ctx.expect_pixel_rgb("draw_texture_br", img, 211, 175, q_br)
	return true


static func check_gradients_and_generated_textures(ctx) -> bool:
	# 1. GradientTexture1D (LDR + HDR), GradientTexture2D (linear repeat modes & radial),
	# CurveTexture, AtlasTexture with margin, and mipmapped texture at quarter size.
	var vp: SubViewport = ctx.make_viewport(Vector2i(256, 160))
	ctx.add_rect(vp, Vector2.ZERO, Vector2(256, 160), Color.BLACK)

	var grad := Gradient.new()
	grad.offsets = PackedFloat32Array([0.0, 1.0])
	grad.colors = PackedColorArray([Color(0.0, 0.0, 0.0, 1.0), Color(1.0, 0.5, 0.0, 1.0)])

	var g1d := GradientTexture1D.new()
	g1d.gradient = grad
	g1d.width = 64
	var tr_g1d := TextureRect.new()
	tr_g1d.texture = g1d
	tr_g1d.position = Vector2(4, 4)
	tr_g1d.size = Vector2(64, 16)
	tr_g1d.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	tr_g1d.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp.add_child(tr_g1d)

	var grad_rb := Gradient.new()
	grad_rb.offsets = PackedFloat32Array([0.0, 1.0])
	grad_rb.colors = PackedColorArray([Color(1.0, 0.0, 0.0, 1.0), Color(0.0, 0.0, 1.0, 1.0)])

	var repeat_modes: Array[Dictionary] = [
		{"name": "none", "mode": GradientTexture2D.REPEAT_NONE, "x": 4, "y": 26},
		{"name": "repeat", "mode": GradientTexture2D.REPEAT, "x": 74, "y": 26},
		{"name": "mirror", "mode": GradientTexture2D.REPEAT_MIRROR, "x": 144, "y": 26},
	]
	for rm in repeat_modes:
		var g2d := GradientTexture2D.new()
		g2d.gradient = grad_rb
		g2d.width = 64
		g2d.height = 16
		g2d.fill = GradientTexture2D.FILL_LINEAR
		g2d.fill_from = Vector2(0.0, 0.0)
		g2d.fill_to = Vector2(0.5, 0.0)
		g2d.repeat = rm["mode"]
		var tr := TextureRect.new()
		tr.texture = g2d
		tr.position = Vector2(rm["x"], rm["y"])
		tr.size = Vector2(64, 16)
		tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		vp.add_child(tr)

	var g2d_rad := GradientTexture2D.new()
	g2d_rad.gradient = grad_rb
	g2d_rad.width = 48
	g2d_rad.height = 48
	g2d_rad.fill = GradientTexture2D.FILL_RADIAL
	g2d_rad.fill_from = Vector2(0.5, 0.5)
	g2d_rad.fill_to = Vector2(1.0, 0.5)
	g2d_rad.repeat = GradientTexture2D.REPEAT_NONE
	var tr_rad := TextureRect.new()
	tr_rad.texture = g2d_rad
	tr_rad.position = Vector2(4, 52)
	tr_rad.size = Vector2(48, 48)
	tr_rad.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp.add_child(tr_rad)

	# CurveTexture: linear ramp from 0.2 to 0.8 in RGB mode.
	var curve := Curve.new()
	curve.add_point(Vector2(0.0, 0.2), 0.0, 0.6, Curve.TANGENT_LINEAR, Curve.TANGENT_LINEAR)
	curve.add_point(Vector2(1.0, 0.8), 0.6, 0.0, Curve.TANGENT_LINEAR, Curve.TANGENT_LINEAR)
	curve.bake()
	var ctex := CurveTexture.new()
	ctex.curve = curve
	ctex.width = 64
	ctex.texture_mode = CurveTexture.TEXTURE_MODE_RGB
	var tr_curve := TextureRect.new()
	tr_curve.texture = ctex
	tr_curve.position = Vector2(74, 52)
	tr_curve.size = Vector2(64, 16)
	tr_curve.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	tr_curve.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp.add_child(tr_curve)

	# AtlasTexture with region and margin.
	var atlas_src := Image.create(16, 16, false, Image.FORMAT_RGBA8)
	atlas_src.fill(Color(0.95, 0.1, 0.1, 1.0))
	var col_atlas_region := Color(0.1, 0.9, 0.25, 1.0)
	atlas_src.fill_rect(Rect2i(4, 4, 8, 8), col_atlas_region)
	var atlas_tex := AtlasTexture.new()
	atlas_tex.atlas = ImageTexture.create_from_image(atlas_src)
	atlas_tex.region = Rect2(4, 4, 8, 8)
	atlas_tex.margin = Rect2(4, 4, 8, 8)
	var sp_atlas := Sprite2D.new()
	sp_atlas.texture = atlas_tex
	sp_atlas.centered = false
	sp_atlas.position = Vector2(150, 52)
	sp_atlas.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp.add_child(sp_atlas)

	# Mipmapped 32x32 texture (2x2 red/blue checkerboard -> mip 2 is uniform (0.5, 0, 0.5))
	# drawn at quarter size (8x8) with LINEAR_WITH_MIPMAPS.
	var mip_img := Image.create(32, 32, false, Image.FORMAT_RGBA8)
	for y in range(32):
		for x in range(32):
			var even := (((x / 2) + (y / 2)) % 2) == 0
			mip_img.set_pixel(x, y, Color(1.0, 0.0, 0.0, 1.0) if even else Color(0.0, 0.0, 1.0, 1.0))
	mip_img.generate_mipmaps()
	var mip_tex := ImageTexture.create_from_image(mip_img)
	var sp_mip := Sprite2D.new()
	sp_mip.texture = mip_tex
	sp_mip.centered = false
	sp_mip.position = Vector2(180, 52)
	sp_mip.scale = Vector2(0.25, 0.25)
	sp_mip.texture_filter = CanvasItem.TEXTURE_FILTER_LINEAR_WITH_MIPMAPS
	vp.add_child(sp_mip)

	var img: Image = await ctx.read_viewport(vp)
	if not ctx.expect_image_valid("gen_tex_image", img):
		return true

	# GradientTexture1D assertions.
	ctx.expect_pixel_rgb("grad1d_left", img, 5, 12, Color(0.0, 0.0, 0.0), GRAD_TOL)
	ctx.expect_pixel_rgb("grad1d_mid", img, 36, 12, Color(0.5, 0.25, 0.0), GRAD_TOL)
	ctx.expect_pixel_rgb("grad1d_right", img, 66, 12, Color(1.0, 0.5, 0.0), GRAD_TOL)

	# GradientTexture2D linear repeat modes (ramp runs from x=0 to x=32 inside each 64px strip).
	ctx.expect_pixel_rgb("grad2d_none_start", img, 5, 34, Color(1.0, 0.0, 0.0), GRAD_TOL)
	ctx.expect_pixel_rgb("grad2d_none_clamped", img, 56, 34, Color(0.0, 0.0, 1.0), GRAD_TOL)
	ctx.expect_pixel_rgb("grad2d_repeat_wrap_start", img, 74 + 34, 34, Color(1.0, 0.0, 0.0), 0.12)
	ctx.expect_pixel_rgb("grad2d_repeat_wrap_end", img, 74 + 62, 34, Color(0.0, 0.0, 1.0), 0.12)
	ctx.expect_pixel_rgb("grad2d_mirror_after_mid", img, 144 + 34, 34, Color(0.0, 0.0, 1.0), 0.12)
	ctx.expect_pixel_rgb("grad2d_mirror_end", img, 144 + 62, 34, Color(1.0, 0.0, 0.0), 0.12)

	# GradientTexture2D radial.
	ctx.expect_pixel_rgb("grad2d_radial_center", img, 28, 76, Color(1.0, 0.0, 0.0), 0.08)
	ctx.expect_pixel_rgb("grad2d_radial_mid", img, 40, 76, Color(0.5, 0.0, 0.5), 0.08)
	ctx.expect_pixel_rgb("grad2d_radial_corner", img, 6, 54, Color(0.0, 0.0, 1.0), GRAD_TOL)

	# CurveTexture assertions.
	ctx.expect_pixel_rgb("curve_left", img, 75, 60, Color(0.2, 0.2, 0.2), GRAD_TOL)
	ctx.expect_pixel_rgb("curve_mid", img, 106, 60, Color(0.5, 0.5, 0.5), GRAD_TOL)
	ctx.expect_pixel_rgb("curve_right", img, 136, 60, Color(0.8, 0.8, 0.8), GRAD_TOL)

	# AtlasTexture with margin assertions (16x16 at 150,52 -> 4px transparent margin, 8x8 green interior).
	ctx.expect_pixel_rgb("atlas_margin_tl", img, 152, 54, Color.BLACK)
	ctx.expect_pixel_rgb("atlas_region_center", img, 158, 60, col_atlas_region)
	ctx.expect_pixel_rgb("atlas_margin_br", img, 164, 66, Color.BLACK)

	# Mipmapped texture at quarter size averages red+blue to purple (0.5, 0.0, 0.5).
	ctx.expect_pixel_rgb("mip_quarter_center", img, 184, 56, Color(0.5, 0.0, 0.5), MIP_MEAN_TOL)
	ctx.expect_pixel_rgb("mip_quarter_inner", img, 182, 54, Color(0.5, 0.0, 0.5), MIP_MEAN_TOL)

	# 2. HDR GradientTexture1D in a use_hdr_2d viewport (checks >1.0 values and no NaN/negative).
	var vp_hdr: SubViewport = ctx.make_viewport(Vector2i(32, 16), {"use_hdr_2d": true})
	var g_hdr := Gradient.new()
	g_hdr.offsets = PackedFloat32Array([0.0, 1.0])
	g_hdr.colors = PackedColorArray([Color(0.2, 0.1, 0.0, 1.0), Color(2.0, 1.0, 0.5, 1.0)])
	var g1d_hdr := GradientTexture1D.new()
	g1d_hdr.gradient = g_hdr
	g1d_hdr.width = 32
	g1d_hdr.use_hdr = true
	var tr_hdr := TextureRect.new()
	tr_hdr.texture = g1d_hdr
	tr_hdr.size = Vector2(32, 16)
	tr_hdr.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	tr_hdr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_hdr.add_child(tr_hdr)

	var img_hdr: Image = await ctx.read_viewport(vp_hdr)
	ctx.expect_all_pixels_valid_hdr("grad1d_hdr_valid", img_hdr)
	var hdr_right := img_hdr.get_pixel(31, 8)
	ctx.expect_true(
		"grad1d_hdr_overbright",
		hdr_right.r > 1.5,
		ctx.fmt_color(hdr_right),
		"r > 1.5 in HDR viewport"
	)

	# 3. ViewportTexture shown in another viewport.
	var src_vp: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	var col_left := Color(0.95, 0.5, 0.1, 1.0)
	var col_right := Color(0.1, 0.85, 0.75, 1.0)
	ctx.add_rect(src_vp, Vector2(0, 0), Vector2(16, 32), col_left)
	ctx.add_rect(src_vp, Vector2(16, 0), Vector2(16, 32), col_right)

	var dst_vp: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_rect(dst_vp, Vector2.ZERO, Vector2(64, 32), Color.BLACK)
	var tr_vp := TextureRect.new()
	tr_vp.texture = src_vp.get_texture()
	tr_vp.position = Vector2(16, 0)
	tr_vp.size = Vector2(32, 32)
	tr_vp.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	dst_vp.add_child(tr_vp)

	var img_dst: Image = await ctx.read_viewport(dst_vp, 7)
	ctx.expect_pixel_rgb("vptex_bg_left", img_dst, 6, 16, Color.BLACK)
	ctx.expect_pixel_rgb("vptex_shown_left", img_dst, 24, 16, col_left)
	ctx.expect_pixel_rgb("vptex_shown_right", img_dst, 40, 16, col_right)
	ctx.expect_pixel_rgb("vptex_bg_right", img_dst, 56, 16, Color.BLACK)
	return true
