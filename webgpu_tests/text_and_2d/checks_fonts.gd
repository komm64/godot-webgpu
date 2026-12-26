extends RefCounted
## Font checks: generated bitmap glyphs (exact pixels, modulate, RGBA colour),
## rasterised fallback font (sizes 8/16/64, stability, 20-frame atlas growth),
## MSDF rendering (1x and 8x sharpness, coloured outline), and font antialiasing
## modes (none, grey, LCD) plus Label outline and shadow.

# Named margin constants (calibrated to roughly half of Vulkan's observed values).
const RASTER_MIN_PIXELS_8 := 10
const RASTER_MIN_PIXELS_16 := 40
const RASTER_MIN_PIXELS_64 := 400
const RASTER_BOUNDS_PAD := 3
const ATLAS_GROWTH_MIN_PIXELS := 80

const MSDF_MIN_1X_PIXELS := 12
const MSDF_MIN_8X_FG_PIXELS := 600
const MSDF_MAX_8X_EDGE_RATIO := 0.35
const MSDF_MIN_FILL_PIXELS := 150
const MSDF_MIN_OUTLINE_PIXELS := 150

const MODE_MIN_FG_PIXELS := 80
const MODE_GRAY_MIN_MID_PIXELS := 30
const MODE_LCD_MIN_CHROMA_PIXELS := 25
const MODE_LCD_CHROMA_THRESHOLD := 0.10

const LABEL_MIN_FG_PIXELS := 120
const LABEL_MIN_OUTLINE_PIXELS := 150
const LABEL_MIN_SHADOW_PIXELS := 100
const LABEL_MIN_SHADOW_SHIFT := 2.0


static func _get_fallback_font_data() -> PackedByteArray:
	var fb := ThemeDB.fallback_font
	if fb is FontFile:
		return (fb as FontFile).data
	return PackedByteArray()


static func _make_bitmap_mono_font(glyph_a: Array[String], glyph_b: Array[String]) -> FontFile:
	var img := Image.create(16, 8, false, Image.FORMAT_LA8)
	img.fill(Color(0.0, 0.0, 0.0, 0.0))
	for y in range(8):
		for x in range(8):
			if glyph_a[y][x] == "#":
				img.set_pixel(x, y, Color(1.0, 1.0, 1.0, 1.0))
			if glyph_b[y][x] == "#":
				img.set_pixel(8 + x, y, Color(1.0, 1.0, 1.0, 1.0))

	var font := FontFile.new()
	font.fixed_size = 8
	font.antialiasing = TextServer.FONT_ANTIALIASING_NONE
	font.subpixel_positioning = TextServer.SUBPIXEL_POSITIONING_DISABLED
	font.set_cache_ascent(0, 8, 8.0)
	font.set_cache_descent(0, 8, 0.0)
	font.set_texture_image(0, Vector2i(8, 0), 0, img)

	for i in range(2):
		var code := 65 + i # 'A', 'B'
		font.set_glyph_advance(0, 8, code, Vector2(10.0, 0.0))
		font.set_glyph_offset(0, Vector2i(8, 0), code, Vector2(0.0, -8.0))
		font.set_glyph_size(0, Vector2i(8, 0), code, Vector2(8.0, 8.0))
		font.set_glyph_texture_idx(0, Vector2i(8, 0), code, 0)
		font.set_glyph_uv_rect(0, Vector2i(8, 0), code, Rect2(i * 8, 0, 8, 8))
	return font


static func _make_bitmap_color_font(
	c_tl: Color, c_tr: Color, c_bl: Color, c_br: Color
) -> FontFile:
	var img := Image.create(8, 8, false, Image.FORMAT_RGBA8)
	img.fill(Color(0.0, 0.0, 0.0, 0.0))
	for y in range(8):
		for x in range(8):
			if x >= 3 and x <= 4 and y >= 3 and y <= 4:
				continue
			if x < 4 and y < 4:
				img.set_pixel(x, y, c_tl)
			elif x >= 4 and y < 4:
				img.set_pixel(x, y, c_tr)
			elif x < 4 and y >= 4:
				img.set_pixel(x, y, c_bl)
			else:
				img.set_pixel(x, y, c_br)

	var font := FontFile.new()
	font.fixed_size = 8
	font.antialiasing = TextServer.FONT_ANTIALIASING_NONE
	font.subpixel_positioning = TextServer.SUBPIXEL_POSITIONING_DISABLED
	font.set_cache_ascent(0, 8, 8.0)
	font.set_cache_descent(0, 8, 0.0)
	font.set_texture_image(0, Vector2i(8, 0), 0, img)

	var code := 67 # 'C'
	font.set_glyph_advance(0, 8, code, Vector2(8.0, 0.0))
	font.set_glyph_offset(0, Vector2i(8, 0), code, Vector2(0.0, -8.0))
	font.set_glyph_size(0, Vector2i(8, 0), code, Vector2(8.0, 8.0))
	font.set_glyph_texture_idx(0, Vector2i(8, 0), code, 0)
	font.set_glyph_uv_rect(0, Vector2i(8, 0), code, Rect2(0, 0, 8, 8))
	return font


static func check_font_glyphs(ctx) -> bool:
	var glyph_a: Array[String] = [
		"..####..",
		".##..##.",
		"##....##",
		"########",
		"##....##",
		"##....##",
		"##....##",
		"........",
	]
	var glyph_b: Array[String] = [
		"######..",
		"##...##.",
		"##...##.",
		"######..",
		"##...##.",
		"##...##.",
		"######..",
		"........",
	]
	var mono_font := _make_bitmap_mono_font(glyph_a, glyph_b)
	var c_tl := Color(0.9, 0.15, 0.15, 1.0)
	var c_tr := Color(0.15, 0.85, 0.25, 1.0)
	var c_bl := Color(0.15, 0.3, 0.95, 1.0)
	var c_br := Color(0.95, 0.8, 0.1, 1.0)
	var color_font := _make_bitmap_color_font(c_tl, c_tr, c_bl, c_br)

	var bg := Color(0.08, 0.1, 0.12, 1.0)
	var mod_col := Color(0.85, 0.3, 0.55, 1.0)

	var vp: SubViewport = ctx.make_viewport(Vector2i(48, 32))
	ctx.add_rect(vp, Vector2.ZERO, Vector2(48, 32), bg)
	var draw_fn := func(canvas: CanvasItem) -> void:
		canvas.draw_string(mono_font, Vector2(4, 12), "AB", HORIZONTAL_ALIGNMENT_LEFT, -1, 8, Color.WHITE)
		canvas.draw_string(mono_font, Vector2(4, 24), "AB", HORIZONTAL_ALIGNMENT_LEFT, -1, 8, mod_col)
		canvas.draw_string(color_font, Vector2(32, 12), "C", HORIZONTAL_ALIGNMENT_LEFT, -1, 8, Color.WHITE)
	ctx.make_draw_node(vp, draw_fn, [mono_font, color_font])

	var img: Image = await ctx.read_viewport(vp)
	if not ctx.expect_image_valid("glyphs_image", img):
		return true

	# Check every pixel of 'A' and 'B' unmodulated and modulated, plus the 2px gap.
	var mono_mismatches := 0
	var mono_first := ""
	for row in range(2):
		var y0 := 4 if row == 0 else 16
		var fg := Color.WHITE if row == 0 else mod_col
		for g_idx in range(2):
			var pat := glyph_a if g_idx == 0 else glyph_b
			var x0 := 4 + g_idx * 10
			for dy in range(8):
				for dx in range(8):
					var exp := fg if pat[dy][dx] == "#" else bg
					var got := img.get_pixel(x0 + dx, y0 + dy)
					if (
						not (absf(got.r - exp.r) <= ctx.TOL_8BIT)
						or not (absf(got.g - exp.g) <= ctx.TOL_8BIT)
						or not (absf(got.b - exp.b) <= ctx.TOL_8BIT)
					):
						mono_mismatches += 1
						if mono_first.is_empty():
							mono_first = "row%d g%d (%d,%d) got %s exp %s" % [
								row, g_idx, x0 + dx, y0 + dy, ctx.fmt_color(got), ctx.fmt_color(exp)
							]
		# Gap between 'A' (4..11) and 'B' (14..21) at x=12..13 must be background.
		for dy in range(8):
			for dx in range(2):
				var got := img.get_pixel(12 + dx, y0 + dy)
				if (
					not (absf(got.r - bg.r) <= ctx.TOL_8BIT)
					or not (absf(got.g - bg.g) <= ctx.TOL_8BIT)
					or not (absf(got.b - bg.b) <= ctx.TOL_8BIT)
				):
					mono_mismatches += 1
					if mono_first.is_empty():
						mono_first = "gap row%d (%d,%d) got %s exp %s" % [
							row, 12 + dx, y0 + dy, ctx.fmt_color(got), ctx.fmt_color(bg)
						]
	ctx.expect_true(
		"bitmap_mono_and_modulate_exact",
		mono_mismatches == 0,
		"%d mismatches (%s)" % [mono_mismatches, mono_first],
		"0 mismatches across 288 pixels"
	)

	# Check every pixel of the 8x8 RGBA colour glyph at (32..39, 4..11).
	var col_mismatches := 0
	var col_first := ""
	for dy in range(8):
		for dx in range(8):
			var exp: Color
			if dx >= 3 and dx <= 4 and dy >= 3 and dy <= 4:
				exp = bg
			elif dx < 4 and dy < 4:
				exp = c_tl
			elif dx >= 4 and dy < 4:
				exp = c_tr
			elif dx < 4 and dy >= 4:
				exp = c_bl
			else:
				exp = c_br
			var got := img.get_pixel(32 + dx, 4 + dy)
			if (
				not (absf(got.r - exp.r) <= ctx.TOL_8BIT)
				or not (absf(got.g - exp.g) <= ctx.TOL_8BIT)
				or not (absf(got.b - exp.b) <= ctx.TOL_8BIT)
			):
				col_mismatches += 1
				if col_first.is_empty():
					col_first = "(%d,%d) got %s exp %s" % [
						32 + dx, 4 + dy, ctx.fmt_color(got), ctx.fmt_color(exp)
					]
	ctx.expect_true(
		"bitmap_rgba_color_glyph_exact",
		col_mismatches == 0,
		"%d mismatches (%s)" % [col_mismatches, col_first],
		"0 mismatches across 64 pixels"
	)
	return true


static func _scan_lit_bounds(img: Image, rect: Rect2i, threshold: float = 0.08) -> Dictionary:
	var x0 := maxi(rect.position.x, 0)
	var y0 := maxi(rect.position.y, 0)
	var x1 := mini(rect.position.x + rect.size.x, img.get_width())
	var y1 := mini(rect.position.y + rect.size.y, img.get_height())
	var count := 0
	var min_x := x1
	var max_x := -1
	var min_y := y1
	var max_y := -1
	for y in range(y0, y1):
		for x in range(x0, x1):
			var c := img.get_pixel(x, y)
			if maxf(maxf(c.r, c.g), c.b) > threshold:
				count += 1
				min_x = mini(min_x, x)
				max_x = maxi(max_x, x)
				min_y = mini(min_y, y)
				max_y = maxi(max_y, y)
	return {
		"count": count,
		"min_x": min_x,
		"max_x": max_x,
		"min_y": min_y,
		"max_y": max_y,
	}


static func check_font_rasterised(ctx) -> bool:
	var fb_font: Font = ThemeDB.fallback_font
	var text := "HM8W"

	# 1. Sizes 8, 16, and 64 in separate vertical bands of one viewport.
	var vp: SubViewport = ctx.make_viewport(Vector2i(280, 160))
	ctx.add_rect(vp, Vector2.ZERO, Vector2(280, 160), Color.BLACK)

	var entries: Array[Dictionary] = [
		{"size": 8, "pos": Vector2(10, 18), "band": Rect2i(0, 0, 280, 28), "min_px": RASTER_MIN_PIXELS_8},
		{"size": 16, "pos": Vector2(10, 52), "band": Rect2i(0, 30, 280, 34), "min_px": RASTER_MIN_PIXELS_16},
		{"size": 64, "pos": Vector2(10, 134), "band": Rect2i(0, 66, 280, 94), "min_px": RASTER_MIN_PIXELS_64},
	]

	var draw_sizes := func(canvas: CanvasItem) -> void:
		for e in entries:
			canvas.draw_string(
				fb_font, e["pos"], text, HORIZONTAL_ALIGNMENT_LEFT, -1, e["size"], Color.WHITE
			)
	ctx.make_draw_node(vp, draw_sizes, [fb_font])

	var img1: Image = await ctx.read_viewport(vp)
	var img2: Image = await ctx.read_viewport(vp, 2)
	if not ctx.expect_image_valid("raster_frame1", img1):
		return true

	for e in entries:
		var fsize: int = e["size"]
		var pos: Vector2 = e["pos"]
		var band: Rect2i = e["band"]
		var min_px: int = e["min_px"]
		var str_sz: Vector2 = fb_font.get_string_size(text, HORIZONTAL_ALIGNMENT_LEFT, -1, fsize)
		var ascent: float = fb_font.get_ascent(fsize)
		var descent: float = fb_font.get_descent(fsize)

		var b := _scan_lit_bounds(img1, band)
		ctx.expect_true(
			"raster_size_%d_non_empty" % fsize,
			b["count"] >= min_px,
			str(b["count"]),
			">= %d" % min_px
		)
		var exp_min_x := int(floor(pos.x)) - RASTER_BOUNDS_PAD
		var exp_max_x := int(ceil(pos.x + str_sz.x)) + RASTER_BOUNDS_PAD
		var exp_min_y := int(floor(pos.y - ascent)) - RASTER_BOUNDS_PAD
		var exp_max_y := int(ceil(pos.y + descent)) + RASTER_BOUNDS_PAD
		var inside: bool = (
			b["count"] > 0
			and b["min_x"] >= exp_min_x
			and b["max_x"] <= exp_max_x
			and b["min_y"] >= exp_min_y
			and b["max_y"] <= exp_max_y
		)
		ctx.expect_true(
			"raster_size_%d_inside_get_string_size" % fsize,
			inside,
			"bounds=(%d..%d, %d..%d)" % [b["min_x"], b["max_x"], b["min_y"], b["max_y"]],
			"within (%d..%d, %d..%d) (str_sz=%s)" % [
				exp_min_x, exp_max_x, exp_min_y, exp_max_y, str(str_sz)
			]
		)

	# Second frame must produce the exact same picture.
	ctx.expect_images_close("raster_second_frame_identical", img1, img2)

	# 2. Atlas growth over 20 frames while old anchor text stays intact.
	var font_data := _get_fallback_font_data()
	if font_data.is_empty():
		ctx.record_error("atlas_growth_setup", "empty fallback font data", "non-empty font data")
		return true

	var grow_font := FontFile.new()
	grow_font.data = font_data
	const ATLAS_FONT_SIZE := 40
	var vp_grow: SubViewport = ctx.make_viewport(Vector2i(280, 120))
	ctx.add_rect(vp_grow, Vector2.ZERO, Vector2(280, 120), Color.BLACK)

	var anchor_col := Color(0.2, 0.9, 0.95, 1.0)
	var batch_state := {"line": ""}
	var draw_grow := func(canvas: CanvasItem) -> void:
		canvas.draw_string(
			grow_font, Vector2(8, 42), "INIT", HORIZONTAL_ALIGNMENT_LEFT, -1, ATLAS_FONT_SIZE, anchor_col
		)
		if not batch_state["line"].is_empty():
			canvas.draw_string(
				grow_font,
				Vector2(8, 102),
				batch_state["line"],
				HORIZONTAL_ALIGNMENT_LEFT,
				-1,
				ATLAS_FONT_SIZE,
				Color.WHITE
			)
	var grow_node: Node2D = ctx.make_draw_node(vp_grow, draw_grow, [grow_font])

	var anchor_rect := Rect2i(0, 0, 140, 52)
	var img_initial: Image = await ctx.read_viewport(vp_grow)
	var initial_anchor := _scan_lit_bounds(img_initial, anchor_rect)
	ctx.expect_true(
		"atlas_growth_anchor_initial",
		initial_anchor["count"] >= RASTER_MIN_PIXELS_16,
		str(initial_anchor["count"]),
		">= %d" % RASTER_MIN_PIXELS_16
	)
	var init_glyphs: int = grow_font.get_glyph_list(0, Vector2i(ATLAS_FONT_SIZE, 0)).size()

	# Pool of 160 distinct ASCII + Latin-1 characters (8 new glyphs per frame for 20 frames)
	# in the same font size cache so the glyph atlas grows while "INIT" stays rendered.
	var pool := ""
	for cp in range(33, 127): # 94 printable ASCII
		pool += char(cp)
	for cp in range(192, 256): # 64 Latin-1 letters
		pool += char(cp)
	pool += "01234567" # pad to >= 160

	for frame_i in range(20):
		var start_idx := frame_i * 8
		batch_state["line"] = pool.substr(start_idx, 8)
		grow_node.queue_redraw()
		await ctx.wait_frames(1)

	var img_final: Image = await ctx.read_viewport(vp_grow)
	ctx.expect_images_close("atlas_growth_old_text_preserved", img_initial, img_final, anchor_rect)

	var final_glyphs: int = grow_font.get_glyph_list(0, Vector2i(ATLAS_FONT_SIZE, 0)).size()
	ctx.expect_true(
		"atlas_growth_glyph_cache_grew",
		final_glyphs >= init_glyphs + 100,
		"initial=%d final=%d" % [init_glyphs, final_glyphs],
		"final >= initial + 100"
	)

	var new_bounds := _scan_lit_bounds(img_final, Rect2i(0, 56, 280, 64))
	ctx.expect_true(
		"atlas_growth_new_glyphs_visible",
		new_bounds["count"] >= ATLAS_GROWTH_MIN_PIXELS,
		str(new_bounds["count"]),
		">= %d" % ATLAS_GROWTH_MIN_PIXELS
	)
	return true


static func check_font_msdf(ctx) -> bool:
	var font_data := _get_fallback_font_data()
	if font_data.is_empty():
		ctx.record_error("msdf_setup", "empty fallback font data", "non-empty font data")
		return true

	var msdf_font := FontFile.new()
	msdf_font.data = font_data
	msdf_font.multichannel_signed_distance_field = true
	msdf_font.msdf_pixel_range = 24
	msdf_font.msdf_size = 48

	var vp: SubViewport = ctx.make_viewport(Vector2i(256, 160))
	ctx.add_rect(vp, Vector2.ZERO, Vector2(256, 160), Color.BLACK)

	var fill_col := Color(0.95, 0.9, 0.15, 1.0)
	var out_col := Color(0.1, 0.3, 0.95, 1.0)

	var draw_fn := func(canvas: CanvasItem) -> void:
		# (a) 1x scale 'A' at top-left.
		canvas.draw_set_transform(Vector2(8, 28), 0.0, Vector2.ONE)
		canvas.draw_string(msdf_font, Vector2.ZERO, "A", HORIZONTAL_ALIGNMENT_LEFT, -1, 16, Color.WHITE)
		# (b) 8x scale 'A' in middle (16px font scaled 8x = 128px tall).
		canvas.draw_set_transform(Vector2(36, 136), 0.0, Vector2(8.0, 8.0))
		canvas.draw_string(msdf_font, Vector2.ZERO, "A", HORIZONTAL_ALIGNMENT_LEFT, -1, 16, Color.WHITE)
		# (c) MSDF outline + fill on right.
		canvas.draw_set_transform(Vector2(180, 108), 0.0, Vector2.ONE)
		canvas.draw_string_outline(
			msdf_font, Vector2.ZERO, "H", HORIZONTAL_ALIGNMENT_LEFT, -1, 48, 10, out_col
		)
		canvas.draw_string(
			msdf_font, Vector2.ZERO, "H", HORIZONTAL_ALIGNMENT_LEFT, -1, 48, fill_col
		)
		canvas.draw_set_transform(Vector2.ZERO, 0.0, Vector2.ONE)
	ctx.make_draw_node(vp, draw_fn, [msdf_font])

	var img: Image = await ctx.read_viewport(vp)
	if not ctx.expect_image_valid("msdf_image", img):
		return true

	# (a) 1x scale glyph is visible.
	var b1x := _scan_lit_bounds(img, Rect2i(0, 0, 32, 40))
	ctx.expect_true(
		"msdf_1x_non_empty", b1x["count"] >= MSDF_MIN_1X_PIXELS, str(b1x["count"]), ">= %d" % MSDF_MIN_1X_PIXELS
	)

	# (b) 8x scale glyph stays sharp: count solid white pixels vs intermediate edge pixels.
	var fg_8x := 0
	var mid_8x := 0
	for y in range(8, 152):
		for x in range(32, 164):
			var c := img.get_pixel(x, y)
			var v := (c.r + c.g + c.b) / 3.0
			if v >= 0.9:
				fg_8x += 1
			elif v >= 0.1:
				mid_8x += 1
	ctx.expect_true(
		"msdf_8x_fg_pixels",
		fg_8x >= MSDF_MIN_8X_FG_PIXELS,
		str(fg_8x),
		">= %d" % MSDF_MIN_8X_FG_PIXELS
	)
	var edge_ratio := float(mid_8x) / float(maxi(fg_8x, 1))
	ctx.expect_true(
		"msdf_8x_edge_sharp",
		edge_ratio <= MSDF_MAX_8X_EDGE_RATIO,
		"ratio=%.4f (mid=%d fg=%d)" % [edge_ratio, mid_8x, fg_8x],
		"<= %.4f" % MSDF_MAX_8X_EDGE_RATIO
	)

	# (c) Outline in its own colour surrounding fill.
	var fill_n := 0
	var out_n := 0
	var fill_min_x := 256
	var fill_max_x := -1
	var out_min_x := 256
	var out_max_x := -1
	for y in range(20, 140):
		for x in range(166, 250):
			var c := img.get_pixel(x, y)
			if c.r > 0.7 and c.g > 0.7 and c.b < 0.35:
				fill_n += 1
				fill_min_x = mini(fill_min_x, x)
				fill_max_x = maxi(fill_max_x, x)
			elif c.b > 0.4 and c.r < 0.35:
				out_n += 1
				out_min_x = mini(out_min_x, x)
				out_max_x = maxi(out_max_x, x)
	ctx.expect_true(
		"msdf_outline_fill_present",
		fill_n >= MSDF_MIN_FILL_PIXELS,
		str(fill_n),
		">= %d" % MSDF_MIN_FILL_PIXELS
	)
	ctx.expect_true(
		"msdf_outline_color_present",
		out_n >= MSDF_MIN_OUTLINE_PIXELS,
		str(out_n),
		">= %d" % MSDF_MIN_OUTLINE_PIXELS
	)
	ctx.expect_true(
		"msdf_outline_surrounds_fill",
		out_min_x < fill_min_x and out_max_x > fill_max_x,
		"out_x=%d..%d fill_x=%d..%d" % [out_min_x, out_max_x, fill_min_x, fill_max_x],
		"outline extends past fill on both sides"
	)
	return true


static func check_font_modes(ctx) -> bool:
	var font_data := _get_fallback_font_data()
	if font_data.is_empty():
		ctx.record_error("modes_setup", "empty fallback font data", "non-empty font data")
		return true

	# 1. Antialiasing NONE, GRAY, LCD on an opaque black background.
	var font_none := FontFile.new()
	font_none.data = font_data
	font_none.antialiasing = TextServer.FONT_ANTIALIASING_NONE
	font_none.subpixel_positioning = TextServer.SUBPIXEL_POSITIONING_DISABLED

	var font_gray := FontFile.new()
	font_gray.data = font_data
	font_gray.antialiasing = TextServer.FONT_ANTIALIASING_GRAY
	font_gray.subpixel_positioning = TextServer.SUBPIXEL_POSITIONING_DISABLED

	var font_lcd := FontFile.new()
	font_lcd.data = font_data
	font_lcd.antialiasing = TextServer.FONT_ANTIALIASING_LCD
	font_lcd.subpixel_positioning = TextServer.SUBPIXEL_POSITIONING_DISABLED

	var vp_aa: SubViewport = ctx.make_viewport(Vector2i(140, 128))
	ctx.add_rect(vp_aa, Vector2.ZERO, Vector2(140, 128), Color.BLACK)

	var sample_str := "OAX"
	var draw_aa := func(canvas: CanvasItem) -> void:
		canvas.draw_string(font_none, Vector2(8, 32), sample_str, HORIZONTAL_ALIGNMENT_LEFT, -1, 28, Color.WHITE)
		canvas.draw_string(font_gray, Vector2(8, 72), sample_str, HORIZONTAL_ALIGNMENT_LEFT, -1, 28, Color.WHITE)
		canvas.draw_string(font_lcd, Vector2(8, 112), sample_str, HORIZONTAL_ALIGNMENT_LEFT, -1, 28, Color.WHITE)
	ctx.make_draw_node(vp_aa, draw_aa, [font_none, font_gray, font_lcd])

	var img_aa: Image = await ctx.read_viewport(vp_aa)
	if not ctx.expect_image_valid("modes_aa_image", img_aa):
		return true

	# (a) NONE: only pure black (0) or pure white (1) pixels.
	var none_fg := 0
	var none_mid := 0
	for y in range(2, 42):
		for x in range(2, 136):
			var c := img_aa.get_pixel(x, y)
			var is_zero: bool = c.r <= ctx.TOL_8BIT and c.g <= ctx.TOL_8BIT and c.b <= ctx.TOL_8BIT
			var is_one: bool = (
				c.r >= 1.0 - ctx.TOL_8BIT
				and c.g >= 1.0 - ctx.TOL_8BIT
				and c.b >= 1.0 - ctx.TOL_8BIT
			)
			if is_one:
				none_fg += 1
			elif not is_zero:
				none_mid += 1
	ctx.expect_true(
		"aa_none_fg_pixels", none_fg >= MODE_MIN_FG_PIXELS, str(none_fg), ">= %d" % MODE_MIN_FG_PIXELS
	)
	ctx.expect_int("aa_none_no_intermediate_pixels", none_mid, 0)

	# (b) GRAY: intermediate grayscale pixels, zero coloured subpixels.
	var gray_fg := 0
	var gray_mid := 0
	var gray_chroma := 0
	for y in range(42, 82):
		for x in range(2, 136):
			var c := img_aa.get_pixel(x, y)
			var mx := maxf(maxf(c.r, c.g), c.b)
			var mn := minf(minf(c.r, c.g), c.b)
			if mx - mn > ctx.TOL_8BIT:
				gray_chroma += 1
			if mx >= 0.9:
				gray_fg += 1
			elif mx >= 0.08:
				gray_mid += 1
	ctx.expect_true(
		"aa_gray_fg_pixels", gray_fg >= MODE_MIN_FG_PIXELS, str(gray_fg), ">= %d" % MODE_MIN_FG_PIXELS
	)
	ctx.expect_true(
		"aa_gray_intermediate_pixels",
		gray_mid >= MODE_GRAY_MIN_MID_PIXELS,
		str(gray_mid),
		">= %d" % MODE_GRAY_MIN_MID_PIXELS
	)
	ctx.expect_int("aa_gray_channels_equal", gray_chroma, 0)

	# (c) LCD: edge pixels have differing R/G/B channels on opaque background.
	var lcd_fg := 0
	var lcd_chroma := 0
	for y in range(82, 124):
		for x in range(2, 136):
			var c := img_aa.get_pixel(x, y)
			var mx := maxf(maxf(c.r, c.g), c.b)
			var mn := minf(minf(c.r, c.g), c.b)
			if mn >= 0.9:
				lcd_fg += 1
			if mx - mn >= MODE_LCD_CHROMA_THRESHOLD:
				lcd_chroma += 1
	ctx.expect_true(
		"aa_lcd_fg_pixels", lcd_fg >= MODE_MIN_FG_PIXELS, str(lcd_fg), ">= %d" % MODE_MIN_FG_PIXELS
	)
	ctx.expect_true(
		"aa_lcd_differing_edge_channels",
		lcd_chroma >= MODE_LCD_MIN_CHROMA_PIXELS,
		str(lcd_chroma),
		">= %d (delta >= %.2f)" % [MODE_LCD_MIN_CHROMA_PIXELS, MODE_LCD_CHROMA_THRESHOLD]
	)

	# 2. Label with outline_size and shadow.
	var vp_lbl: SubViewport = ctx.make_viewport(Vector2i(140, 80))
	ctx.add_rect(vp_lbl, Vector2.ZERO, Vector2(140, 80), Color.BLACK)

	var lbl := Label.new()
	lbl.text = "HM"
	lbl.position = Vector2(14, 10)
	lbl.size = Vector2(116, 60)
	lbl.add_theme_font_size_override("font_size", 36)
	lbl.add_theme_color_override("font_color", Color(0.95, 0.95, 0.95, 1.0))
	lbl.add_theme_color_override("font_outline_color", Color(0.95, 0.15, 0.15, 1.0))
	lbl.add_theme_constant_override("outline_size", 6)
	lbl.add_theme_color_override("font_shadow_color", Color(0.15, 0.25, 0.95, 1.0))
	lbl.add_theme_constant_override("shadow_offset_x", 8)
	lbl.add_theme_constant_override("shadow_offset_y", 8)
	lbl.add_theme_constant_override("shadow_outline_size", 0)
	vp_lbl.add_child(lbl)

	var img_lbl: Image = await ctx.read_viewport(vp_lbl)
	if not ctx.expect_image_valid("label_image", img_lbl):
		return true

	var fg_n := 0
	var fg_sx := 0.0
	var fg_sy := 0.0
	var out_n := 0
	var shad_n := 0
	var shad_sx := 0.0
	var shad_sy := 0.0
	for y in range(80):
		for x in range(140):
			var c := img_lbl.get_pixel(x, y)
			if c.r > 0.75 and c.g > 0.75 and c.b > 0.75:
				fg_n += 1
				fg_sx += float(x)
				fg_sy += float(y)
			elif c.r > 0.65 and c.g < 0.35 and c.b < 0.35:
				out_n += 1
			elif c.b > 0.65 and c.r < 0.35 and c.g < 0.45:
				shad_n += 1
				shad_sx += float(x)
				shad_sy += float(y)
	ctx.expect_true(
		"label_fg_present", fg_n >= LABEL_MIN_FG_PIXELS, str(fg_n), ">= %d" % LABEL_MIN_FG_PIXELS
	)
	ctx.expect_true(
		"label_outline_present",
		out_n >= LABEL_MIN_OUTLINE_PIXELS,
		str(out_n),
		">= %d" % LABEL_MIN_OUTLINE_PIXELS
	)
	ctx.expect_true(
		"label_shadow_present",
		shad_n >= LABEL_MIN_SHADOW_PIXELS,
		str(shad_n),
		">= %d" % LABEL_MIN_SHADOW_PIXELS
	)
	if fg_n > 0 and shad_n > 0:
		var dx := (shad_sx / float(shad_n)) - (fg_sx / float(fg_n))
		var dy := (shad_sy / float(shad_n)) - (fg_sy / float(fg_n))
		ctx.expect_true(
			"label_shadow_offset_direction",
			dx >= LABEL_MIN_SHADOW_SHIFT and dy >= LABEL_MIN_SHADOW_SHIFT,
			"shift=(%.2f, %.2f)" % [dx, dy],
			"dx >= %.1f and dy >= %.1f" % [LABEL_MIN_SHADOW_SHIFT, LABEL_MIN_SHADOW_SHIFT]
		)
	return true
