extends RefCounted
## 2D CanvasItem features, batching, MSAA 4x, and 3D scaling checks.


static func _add_rect(parent: Node, pos: Vector2, sz: Vector2, col: Color) -> ColorRect:
	var r := ColorRect.new()
	r.position = pos
	r.size = sz
	r.color = col
	parent.add_child(r)
	return r


static func check_canvas_items(ctx) -> bool:
	# 1. Rectangles, StyleBoxFlat (no AA), NinePatchRect, Polygon2D, Line2D.
	var vp1: SubViewport = ctx.make_viewport(Vector2i(160, 48))
	var bg := Color(0.05, 0.05, 0.05, 1.0)
	_add_rect(vp1, Vector2.ZERO, Vector2(160, 48), bg)

	# (a) Rectangle at (4, 4) size 20x20.
	var col_rect := Color(0.85, 0.2, 0.25, 1.0)
	_add_rect(vp1, Vector2(4, 4), Vector2(20, 20), col_rect)

	# (b) StyleBoxFlat without antialiasing at (30, 4) size 24x24, 4px border.
	var col_sb_bg := Color(0.2, 0.75, 0.3, 1.0)
	var col_sb_border := Color(0.9, 0.8, 0.1, 1.0)
	var panel := Panel.new()
	panel.position = Vector2(30, 4)
	panel.size = Vector2(24, 24)
	var sb := StyleBoxFlat.new()
	sb.anti_aliasing = false
	sb.bg_color = col_sb_bg
	sb.border_color = col_sb_border
	sb.border_width_left = 4
	sb.border_width_right = 4
	sb.border_width_top = 4
	sb.border_width_bottom = 4
	panel.add_theme_stylebox_override("panel", sb)
	vp1.add_child(panel)

	# (c) NinePatchRect at (60, 4) size 36x24 from a 12x12 texture (4px margins).
	var col_np_corner := Color(0.9, 0.15, 0.8, 1.0)
	var col_np_edge := Color(0.15, 0.7, 0.9, 1.0)
	var col_np_center := Color(0.95, 0.5, 0.15, 1.0)
	var np_img := Image.create(12, 12, false, Image.FORMAT_RGBA8)
	np_img.fill(col_np_edge)
	np_img.fill_rect(Rect2i(0, 0, 4, 4), col_np_corner)
	np_img.fill_rect(Rect2i(8, 0, 4, 4), col_np_corner)
	np_img.fill_rect(Rect2i(0, 8, 4, 4), col_np_corner)
	np_img.fill_rect(Rect2i(8, 8, 4, 4), col_np_corner)
	np_img.fill_rect(Rect2i(4, 4, 4, 4), col_np_center)
	var np := NinePatchRect.new()
	np.texture = ImageTexture.create_from_image(np_img)
	np.position = Vector2(60, 4)
	np.size = Vector2(36, 24)
	np.patch_margin_left = 4
	np.patch_margin_right = 4
	np.patch_margin_top = 4
	np.patch_margin_bottom = 4
	np.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp1.add_child(np)

	# (d) Polygon2D at (102, 4)..(126, 28).
	var col_poly := Color(0.35, 0.4, 0.95, 1.0)
	var poly := Polygon2D.new()
	poly.polygon = PackedVector2Array([
		Vector2(102, 4),
		Vector2(126, 4),
		Vector2(126, 28),
		Vector2(102, 28),
	])
	poly.color = col_poly
	vp1.add_child(poly)

	# (e) Line2D horizontal segment y=16, x=132..156, width=4, antialiased=false.
	var col_line := Color(0.1, 0.95, 0.7, 1.0)
	var line := Line2D.new()
	line.add_point(Vector2(132, 16))
	line.add_point(Vector2(156, 16))
	line.width = 4.0
	line.default_color = col_line
	line.antialiased = false
	vp1.add_child(line)

	var img1: Image = await ctx.read_viewport(vp1)
	ctx.expect_pixel_rgb("rect_inside", img1, 14, 14, col_rect)
	ctx.expect_pixel_rgb("rect_outside", img1, 2, 2, bg)
	ctx.expect_pixel_rgb("stylebox_border", img1, 32, 16, col_sb_border)
	ctx.expect_pixel_rgb("stylebox_interior", img1, 42, 16, col_sb_bg)
	ctx.expect_pixel_rgb("ninepatch_corner", img1, 62, 6, col_np_corner)
	ctx.expect_pixel_rgb("ninepatch_top_edge", img1, 78, 6, col_np_edge)
	ctx.expect_pixel_rgb("ninepatch_center", img1, 78, 16, col_np_center)
	ctx.expect_pixel_rgb("ninepatch_br_corner", img1, 94, 26, col_np_corner)
	ctx.expect_pixel_rgb("polygon_inside", img1, 114, 16, col_poly)
	ctx.expect_pixel_rgb("polygon_outside", img1, 114, 34, bg)
	ctx.expect_pixel_rgb("line_on", img1, 144, 16, col_line)
	ctx.expect_pixel_rgb("line_off", img1, 144, 24, bg)

	# 2. clip_children, CanvasGroup, z_index, y_sort_enabled, modulate, clip_contents.
	var vp2: SubViewport = ctx.make_viewport(Vector2i(160, 48))
	_add_rect(vp2, Vector2.ZERO, Vector2(160, 48), Color.BLACK)

	# (a) clip_children = CLIP_CHILDREN_ONLY at (4, 4) size 16x16; child spans 32x16.
	var col_clip_child := Color(0.9, 0.3, 0.2, 1.0)
	var clip_parent := _add_rect(vp2, Vector2(4, 4), Vector2(16, 16), Color.WHITE)
	clip_parent.clip_children = CanvasItem.CLIP_CHILDREN_ONLY
	_add_rect(clip_parent, Vector2(0, 0), Vector2(32, 16), col_clip_child)

	# (b) CanvasGroup with alpha 0.5 over black containing red and overlapping blue.
	# Flattened group produces (0, 0, 0.5) in the overlap instead of (0.25, 0, 0.5).
	var cg := CanvasGroup.new()
	cg.position = Vector2(42, 4)
	cg.self_modulate = Color(1.0, 1.0, 1.0, 0.5)
	vp2.add_child(cg)
	_add_rect(cg, Vector2(0, 0), Vector2(20, 20), Color(1.0, 0.0, 0.0, 1.0))
	_add_rect(cg, Vector2(8, 0), Vector2(12, 20), Color(0.0, 0.0, 1.0, 1.0))

	# (c) z_index: first node has z_index = 2, second has z_index = 1 -> first wins.
	var col_z_hi := Color(0.15, 0.9, 0.3, 1.0)
	var col_z_lo := Color(0.9, 0.15, 0.3, 1.0)
	var zr_hi := _add_rect(vp2, Vector2(68, 4), Vector2(16, 16), col_z_hi)
	zr_hi.z_index = 2
	var zr_lo := _add_rect(vp2, Vector2(68, 4), Vector2(16, 16), col_z_lo)
	zr_lo.z_index = 1

	# (d) y_sort_enabled: first child at y=20 draws above second child at y=10.
	var col_y_front := Color(0.95, 0.75, 0.1, 1.0)
	var col_y_back := Color(0.2, 0.25, 0.9, 1.0)
	var yroot := Node2D.new()
	yroot.position = Vector2(96, 4)
	yroot.y_sort_enabled = true
	vp2.add_child(yroot)
	var yc_front := Node2D.new()
	yc_front.position = Vector2(8, 20)
	yroot.add_child(yc_front)
	_add_rect(yc_front, Vector2(-8, -16), Vector2(16, 20), col_y_front)
	var yc_back := Node2D.new()
	yc_back.position = Vector2(8, 10)
	yroot.add_child(yc_back)
	_add_rect(yc_back, Vector2(-8, -6), Vector2(16, 20), col_y_back)

	# (e) modulate vs self_modulate.
	var mod_parent := _add_rect(vp2, Vector2(118, 4), Vector2(12, 24), Color.WHITE)
	mod_parent.modulate = Color(0.5, 1.0, 1.0, 1.0)
	mod_parent.self_modulate = Color(1.0, 0.4, 1.0, 1.0)
	_add_rect(mod_parent, Vector2(0, 12), Vector2(12, 12), Color.WHITE)

	# (f) Control.clip_contents = true.
	var col_cc := Color(0.75, 0.2, 0.85, 1.0)
	var cc_ctrl := Control.new()
	cc_ctrl.position = Vector2(136, 4)
	cc_ctrl.size = Vector2(12, 16)
	cc_ctrl.clip_contents = true
	vp2.add_child(cc_ctrl)
	_add_rect(cc_ctrl, Vector2(0, 0), Vector2(24, 16), col_cc)

	var img2: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgb("clip_children_inside", img2, 12, 12, col_clip_child)
	ctx.expect_pixel_rgb("clip_children_clipped", img2, 26, 12, Color.BLACK)
	ctx.expect_pixel_rgb("canvas_group_red_only", img2, 46, 14, Color(0.5, 0.0, 0.0))
	ctx.expect_pixel_rgb("canvas_group_overlap_flattened", img2, 56, 14, Color(0.0, 0.0, 0.5))
	ctx.expect_pixel_rgb("z_index_higher_on_top", img2, 76, 12, col_z_hi)
	ctx.expect_pixel_rgb("y_sort_larger_y_on_top", img2, 104, 14, col_y_front)
	ctx.expect_pixel_rgb("self_modulate_and_modulate", img2, 124, 8, Color(0.5, 0.4, 1.0))
	ctx.expect_pixel_rgb("modulate_inherited_by_child", img2, 124, 22, Color(0.5, 1.0, 1.0))
	ctx.expect_pixel_rgb("clip_contents_inside", img2, 142, 12, col_cc)
	ctx.expect_pixel_rgb("clip_contents_clipped", img2, 154, 12, Color.BLACK)

	# 3. Texture repeat (DISABLED, ENABLED, MIRROR) and filter (NEAREST, LINEAR).
	var vp3: SubViewport = ctx.make_viewport(Vector2i(100, 24))
	_add_rect(vp3, Vector2.ZERO, Vector2(100, 24), Color.BLACK)

	var stripe_img := Image.create(8, 8, false, Image.FORMAT_RGBA8)
	stripe_img.fill_rect(Rect2i(0, 0, 4, 8), Color(1.0, 0.0, 0.0, 1.0))
	stripe_img.fill_rect(Rect2i(4, 0, 4, 8), Color(0.0, 0.0, 1.0, 1.0))
	var stripe_tex := ImageTexture.create_from_image(stripe_img)

	var rep_modes: Array[Dictionary] = [
		{"name": "repeat_disabled", "mode": CanvasItem.TEXTURE_REPEAT_DISABLED, "x": 4},
		{"name": "repeat_enabled", "mode": CanvasItem.TEXTURE_REPEAT_ENABLED, "x": 24},
		{"name": "repeat_mirror", "mode": CanvasItem.TEXTURE_REPEAT_MIRROR, "x": 44},
	]
	for rm in rep_modes:
		var sp := Sprite2D.new()
		sp.texture = stripe_tex
		sp.centered = false
		sp.position = Vector2(rm["x"], 4)
		sp.region_enabled = true
		sp.region_rect = Rect2(0, 0, 16, 8)
		sp.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		sp.texture_repeat = rm["mode"]
		vp3.add_child(sp)

	var bw_img := Image.create(2, 1, false, Image.FORMAT_RGBA8)
	bw_img.set_pixel(0, 0, Color(0.0, 0.0, 0.0, 1.0))
	bw_img.set_pixel(1, 0, Color(1.0, 1.0, 1.0, 1.0))
	var bw_tex := ImageTexture.create_from_image(bw_img)

	var sp_near := Sprite2D.new()
	sp_near.texture = bw_tex
	sp_near.centered = false
	sp_near.position = Vector2(64, 4)
	sp_near.scale = Vector2(8.0, 16.0)
	sp_near.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp3.add_child(sp_near)

	var sp_lin := Sprite2D.new()
	sp_lin.texture = bw_tex
	sp_lin.centered = false
	sp_lin.position = Vector2(82, 4)
	sp_lin.scale = Vector2(8.0, 16.0)
	sp_lin.texture_filter = CanvasItem.TEXTURE_FILTER_LINEAR
	vp3.add_child(sp_lin)

	var img3: Image = await ctx.read_viewport(vp3)
	# Repeat DISABLED clamps x>=8 to blue.
	ctx.expect_pixel_rgb("repeat_disabled_first", img3, 6, 8, Color(1.0, 0.0, 0.0))
	ctx.expect_pixel_rgb("repeat_disabled_clamp", img3, 14, 8, Color(0.0, 0.0, 1.0))
	# Repeat ENABLED wraps x=8..11 back to red, x=12..15 to blue.
	ctx.expect_pixel_rgb("repeat_enabled_wrap_r", img3, 34, 8, Color(1.0, 0.0, 0.0))
	ctx.expect_pixel_rgb("repeat_enabled_wrap_b", img3, 38, 8, Color(0.0, 0.0, 1.0))
	# Repeat MIRROR flips second tile to [blue, red].
	ctx.expect_pixel_rgb("repeat_mirror_b", img3, 54, 8, Color(0.0, 0.0, 1.0))
	ctx.expect_pixel_rgb("repeat_mirror_r", img3, 58, 8, Color(1.0, 0.0, 0.0))
	# Filter NEAREST has sharp boundary between x=71 (black) and x=72 (white).
	ctx.expect_pixel_rgb("filter_nearest_left", img3, 71, 12, Color.BLACK)
	ctx.expect_pixel_rgb("filter_nearest_right", img3, 72, 12, Color.WHITE)
	# Filter LINEAR blends across the center boundary x=89..90 (strictly between 0.2 and 0.8).
	var lin_mid: Color = img3.get_pixel(89, 12)
	ctx.expect_true(
		"filter_linear_blend",
		lin_mid.r > 0.2 and lin_mid.r < 0.8,
		"%.4f" % lin_mid.r,
		"strictly in (0.2, 0.8)"
	)

	# 4. 500 items with alternating textures (batching stress).
	var cols := 25
	var rows := 20
	var cell := 2
	var vp4: SubViewport = ctx.make_viewport(Vector2i(cols * cell, rows * cell))
	var col_a := Color(0.9, 0.2, 0.15, 1.0)
	var col_b := Color(0.15, 0.85, 0.3, 1.0)
	var tex_a := ImageTexture.create_from_image(
		ctx.make_solid_image(2, 2, Image.FORMAT_RGBA8, col_a)
	)
	var tex_b := ImageTexture.create_from_image(
		ctx.make_solid_image(2, 2, Image.FORMAT_RGBA8, col_b)
	)
	for i in range(cols * rows):
		var cx := i % cols
		var cy := i / cols
		var sp := Sprite2D.new()
		sp.texture = tex_a if (i % 2 == 0) else tex_b
		sp.centered = false
		sp.position = Vector2(cx * cell, cy * cell)
		sp.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		vp4.add_child(sp)

	var img4: Image = await ctx.read_viewport(vp4)
	var batch_wrong := 0
	var first_bad_desc := ""
	for i in range(cols * rows):
		var cx := i % cols
		var cy := i / cols
		var exp := col_a if (i % 2 == 0) else col_b
		var got := img4.get_pixel(cx * cell, cy * cell)
		if (
			not (absf(got.r - exp.r) <= ctx.TOL_8BIT)
			or not (absf(got.g - exp.g) <= ctx.TOL_8BIT)
			or not (absf(got.b - exp.b) <= ctx.TOL_8BIT)
		):
			batch_wrong += 1
			if first_bad_desc.is_empty():
				first_bad_desc = "item %d (%d,%d) got %s exp %s" % [
					i, cx, cy, ctx.fmt_color(got), ctx.fmt_color(exp)
				]
	ctx.expect_true(
		"batch_500_alternating",
		batch_wrong == 0,
		"%d wrong (%s)" % [batch_wrong, first_bad_desc],
		"0 wrong out of 500"
	)
	return true


static func check_msaa_and_scaling(ctx) -> bool:
	# 1. MSAA 4x in 2D: diagonal edge y = x passes through center of pixel (16, 16).
	var vp2: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"msaa_2d": Viewport.MSAA_4X})
	_add_rect(vp2, Vector2.ZERO, Vector2(32, 32), Color.BLACK)
	var tri2 := Polygon2D.new()
	tri2.polygon = PackedVector2Array([Vector2(0, 0), Vector2(32, 32), Vector2(0, 32)])
	tri2.color = Color.WHITE
	vp2.add_child(tri2)

	var img2: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgb("msaa_2d_interior", img2, 6, 24, Color.WHITE)
	ctx.expect_pixel_rgb("msaa_2d_exterior", img2, 24, 6, Color.BLACK)
	var edge2 := img2.get_pixel(16, 16)
	ctx.expect_true(
		"msaa_2d_edge",
		edge2.r > 0.05 and edge2.r < 0.95,
		"%.4f" % edge2.r,
		"strictly in (0.05, 0.95)"
	)

	# 2. MSAA 4x in 3D: diagonal triangle edge y = -x passes through center of pixel (16, 16).
	var vp3: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"msaa_3d": Viewport.MSAA_4X})
	ctx.add_world_env(vp3, ctx.make_flat_env(Color.BLACK))
	vp3.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var tri_mesh := ArrayMesh.new()
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = PackedVector3Array([
		Vector3(-1.0, -1.0, 0.0),
		Vector3(1.0, -1.0, 0.0),
		Vector3(-1.0, 1.0, 0.0),
	])
	tri_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
	var mi := MeshInstance3D.new()
	mi.mesh = tri_mesh
	mi.material_override = ctx.make_unshaded_mat(Color.WHITE)
	vp3.add_child(mi)

	var img3: Image = await ctx.read_viewport(vp3)
	ctx.expect_pixel_rgb("msaa_3d_interior", img3, 6, 24, Color.WHITE)
	ctx.expect_pixel_rgb("msaa_3d_exterior", img3, 24, 6, Color.BLACK)
	var edge3 := img3.get_pixel(16, 16)
	ctx.expect_true(
		"msaa_3d_edge",
		edge3.r > 0.05 and edge3.r < 0.95,
		"%.4f" % edge3.r,
		"strictly in (0.05, 0.95)"
	)

	# 3. scaling_3d_scale 0.5 with BILINEAR and FSR1 on constant colours.
	var bg_col := Color(0.2, 0.45, 0.75, 1.0)
	var fg_col := Color(0.8, 0.3, 0.2, 1.0)
	var scale_modes: Array[Dictionary] = [
		{"name": "bilinear", "mode": Viewport.SCALING_3D_MODE_BILINEAR},
		{"name": "fsr1", "mode": Viewport.SCALING_3D_MODE_FSR},
	]
	for sm in scale_modes:
		var vps: SubViewport = ctx.make_viewport(
			Vector2i(64, 64),
			{"scaling_3d_mode": sm["mode"], "scaling_3d_scale": 0.5}
		)
		ctx.add_world_env(vps, ctx.make_flat_env(bg_col))
		vps.add_child(ctx.make_ortho_camera(2.0, 5.0))
		var qmi := MeshInstance3D.new()
		qmi.mesh = ctx.make_quad_mesh(1.0, 1.0)
		qmi.material_override = ctx.make_unshaded_mat(fg_col)
		vps.add_child(qmi)

		var imgs: Image = await ctx.read_viewport(vps)
		if ctx.expect_size("scale_%s_size" % sm["name"], imgs, Vector2i(64, 64)):
			ctx.expect_pixel_rgb("scale_%s_fg" % sm["name"], imgs, 32, 32, fg_col)
			ctx.expect_pixel_rgb("scale_%s_bg" % sm["name"], imgs, 4, 4, bg_col)
	return true
