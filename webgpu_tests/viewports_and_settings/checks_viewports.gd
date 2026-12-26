extends RefCounted
## Viewport chaining, update/clear modes, live resizing, and many-viewport checks.


static func check_viewport_chain(ctx) -> bool:
	# Three-stage chain: VP1 (2D source) -> VP2 (Sprite2D) -> VP3 (3D albedo + emission).
	var c0_a := Color(0.85, 0.2, 0.15, 1.0)
	var c1_a := Color(0.15, 0.75, 0.3, 1.0)
	var c0_b := Color(0.2, 0.3, 0.9, 1.0)
	var c1_b := Color(0.95, 0.8, 0.1, 1.0)
	var bg_col := Color(0.1, 0.1, 0.2, 1.0)

	var vp1: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	var r_left: ColorRect = ctx.add_rect(vp1, Vector2(0, 0), Vector2(16, 32), c0_a)
	var r_right: ColorRect = ctx.add_rect(vp1, Vector2(16, 0), Vector2(16, 32), c1_a)

	var vp2: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	var sp := Sprite2D.new()
	sp.texture = vp1.get_texture()
	sp.centered = false
	sp.position = Vector2.ZERO
	sp.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp2.add_child(sp)

	var vp3: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_world_env(vp3, ctx.make_flat_env(bg_col))
	vp3.add_child(ctx.make_ortho_camera(2.0, 5.0))

	# Left quad: 3D unshaded albedo_texture reading VP2.
	var mat_albedo := StandardMaterial3D.new()
	mat_albedo.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_albedo.albedo_color = Color.WHITE
	mat_albedo.albedo_texture = vp2.get_texture()
	mat_albedo.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	mat_albedo.cull_mode = BaseMaterial3D.CULL_DISABLED

	var q_albedo := MeshInstance3D.new()
	q_albedo.mesh = ctx.make_quad_mesh(1.6, 1.6)
	q_albedo.position = Vector3(-1.0, 0.0, 0.0)
	q_albedo.material_override = mat_albedo
	vp3.add_child(q_albedo)

	# Right quad: 3D lit-mode material with black albedo and emission_texture reading VP2.
	var mat_emit := StandardMaterial3D.new()
	mat_emit.albedo_color = Color.BLACK
	mat_emit.roughness = 1.0
	mat_emit.metallic = 0.0
	mat_emit.metallic_specular = 0.0
	mat_emit.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	mat_emit.emission_enabled = true
	mat_emit.emission = Color.BLACK
	mat_emit.emission_texture = vp2.get_texture()
	mat_emit.emission_energy_multiplier = 1.0
	mat_emit.emission_operator = BaseMaterial3D.EMISSION_OP_ADD
	mat_emit.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	mat_emit.cull_mode = BaseMaterial3D.CULL_DISABLED

	var q_emit := MeshInstance3D.new()
	q_emit.mesh = ctx.make_quad_mesh(1.6, 1.6)
	q_emit.position = Vector3(1.0, 0.0, 0.0)
	q_emit.material_override = mat_emit
	vp3.add_child(q_emit)

	# 3-viewport chain propagation + settle frames.
	await ctx.wait_frames(ctx.SETTLE_FRAMES + 4)
	var img2_a: Image = await ctx.read_viewport(vp2, 0)
	var img3_a: Image = await ctx.read_viewport(vp3, 0)

	# In VP3 (64x32, ortho size 2.0 -> X in [-2, 2], 16 px per unit):
	# Left quad spans X in [-1.8, -0.2] -> x in [3..29], left half ~10, right half ~22.
	# Right quad spans X in [0.2, 1.8] -> x in [35..61], left half ~42, right half ~54.
	ctx.expect_pixel_rgb("chain_init_vp2_left", img2_a, 8, 16, c0_a)
	ctx.expect_pixel_rgb("chain_init_vp2_right", img2_a, 24, 16, c1_a)
	ctx.expect_pixel_rgb("chain_init_vp3_bg", img3_a, 32, 16, bg_col)
	ctx.expect_pixel_rgb("chain_init_vp3_albedo_left", img3_a, 10, 16, c0_a)
	ctx.expect_pixel_rgb("chain_init_vp3_albedo_right", img3_a, 22, 16, c1_a)
	ctx.expect_pixel_rgb("chain_init_vp3_emit_left", img3_a, 42, 16, c0_a)
	ctx.expect_pixel_rgb("chain_init_vp3_emit_right", img3_a, 54, 16, c1_a)

	# Mutate the innermost viewport and verify propagation through the chain.
	r_left.color = c0_b
	r_right.color = c1_b
	await ctx.wait_frames(ctx.SETTLE_FRAMES + 4)
	var img2_b: Image = await ctx.read_viewport(vp2, 0)
	var img3_b: Image = await ctx.read_viewport(vp3, 0)

	ctx.expect_pixel_rgb("chain_upd_vp2_left", img2_b, 8, 16, c0_b)
	ctx.expect_pixel_rgb("chain_upd_vp2_right", img2_b, 24, 16, c1_b)
	ctx.expect_pixel_rgb("chain_upd_vp3_albedo_left", img3_b, 10, 16, c0_b)
	ctx.expect_pixel_rgb("chain_upd_vp3_albedo_right", img3_b, 22, 16, c1_b)
	ctx.expect_pixel_rgb("chain_upd_vp3_emit_left", img3_b, 42, 16, c0_b)
	ctx.expect_pixel_rgb("chain_upd_vp3_emit_right", img3_b, 54, 16, c1_b)
	return true


static func check_update_modes(ctx) -> bool:
	# 1. UPDATE_ONCE, UPDATE_DISABLED, and UPDATE_ALWAYS.
	var col_a := Color(0.8, 0.2, 0.25, 1.0)
	var col_b := Color(0.2, 0.8, 0.3, 1.0)
	var col_c := Color(0.2, 0.3, 0.85, 1.0)
	var col_d := Color(0.9, 0.75, 0.15, 1.0)
	var col_e := Color(0.75, 0.2, 0.85, 1.0)

	var vp: SubViewport = ctx.make_viewport(
		Vector2i(32, 16), {"update_mode": SubViewport.UPDATE_ONCE}
	)
	var rect: ColorRect = ctx.add_rect(vp, Vector2.ZERO, Vector2(32, 16), col_a)

	var img0: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("update_once_initial", img0, 16, 8, col_a)

	# After UPDATE_ONCE finishes, further edits must not redraw.
	rect.color = col_b
	var img1: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("update_once_stays_frozen", img1, 16, 8, col_a)

	# Explicit UPDATE_DISABLED also retains previous contents.
	vp.render_target_update_mode = SubViewport.UPDATE_DISABLED
	rect.color = col_c
	var img2: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("update_disabled_keeps", img2, 16, 8, col_a)

	# Retrigger UPDATE_ONCE to capture col_c.
	vp.render_target_update_mode = SubViewport.UPDATE_ONCE
	var img3: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("update_once_retrigger", img3, 16, 8, col_c)

	# Switch to UPDATE_ALWAYS and verify consecutive edits both appear.
	vp.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	rect.color = col_d
	var img4: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("update_always_first", img4, 16, 8, col_d)

	rect.color = col_e
	var img5: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("update_always_second", img5, 16, 8, col_e)

	# 2. UPDATE_WHEN_VISIBLE driven by a TextureRect in the main window.
	var col_v1 := Color(0.15, 0.85, 0.7, 1.0)
	var col_v2 := Color(0.9, 0.4, 0.15, 1.0)
	var vp_vis: SubViewport = ctx.make_viewport(
		Vector2i(32, 16), {"update_mode": SubViewport.UPDATE_WHEN_VISIBLE}
	)
	var vis_rect: ColorRect = ctx.add_rect(vp_vis, Vector2.ZERO, Vector2(32, 16), col_v1)

	var tr := TextureRect.new()
	tr.texture = vp_vis.get_texture()
	tr.position = Vector2(4, 4)
	tr.size = Vector2(32, 16)
	tr.visible = true
	ctx.get_root().add_child(tr)

	var img_v1: Image = await ctx.read_viewport(vp_vis, ctx.SETTLE_FRAMES + 2)
	ctx.expect_pixel_rgb("when_visible_shown", img_v1, 16, 8, col_v1)

	# Hide the display node, let visibility settle, then change content: must not update.
	tr.visible = false
	await ctx.wait_frames(3)
	vis_rect.color = col_v2
	var img_v_hidden: Image = await ctx.read_viewport(vp_vis)
	ctx.expect_pixel_rgb("when_visible_hidden_frozen", img_v_hidden, 16, 8, col_v1)

	# Show the display node again: new content must appear.
	tr.visible = true
	var img_v2: Image = await ctx.read_viewport(vp_vis, ctx.SETTLE_FRAMES + 2)
	ctx.expect_pixel_rgb("when_visible_reshown", img_v2, 16, 8, col_v2)

	# 3. Clear modes: ALWAYS, NEVER (accumulating), and ONCE.
	var clear_zero := Color(0.0, 0.0, 0.0, 0.0)
	var c_m1 := Color(0.9, 0.2, 0.2, 1.0)
	var c_m2 := Color(0.2, 0.85, 0.25, 1.0)
	var c_m3 := Color(0.2, 0.35, 0.95, 1.0)
	var c_m4 := Color(0.95, 0.8, 0.15, 1.0)
	var c_m5 := Color(0.85, 0.25, 0.8, 1.0)

	var vp_clr: SubViewport = ctx.make_viewport(
		Vector2i(48, 16),
		{"transparent_bg": true, "clear_mode": SubViewport.CLEAR_MODE_ALWAYS}
	)
	var move_rect: ColorRect = ctx.add_rect(vp_clr, Vector2(0, 0), Vector2(16, 16), c_m1)

	var img_ca1: Image = await ctx.read_viewport(vp_clr)
	ctx.expect_pixel_rgba("clear_always_pos1_drawn", img_ca1, 8, 8, c_m1)
	ctx.expect_pixel_rgba("clear_always_pos1_empty", img_ca1, 40, 8, clear_zero)

	move_rect.position = Vector2(32, 0)
	move_rect.color = c_m2
	var img_ca2: Image = await ctx.read_viewport(vp_clr)
	ctx.expect_pixel_rgba("clear_always_old_cleared", img_ca2, 8, 8, clear_zero)
	ctx.expect_pixel_rgba("clear_always_new_drawn", img_ca2, 40, 8, c_m2)

	# Switch to CLEAR_MODE_NEVER: previous right rect stays while left and center accumulate.
	vp_clr.render_target_clear_mode = SubViewport.CLEAR_MODE_NEVER
	move_rect.position = Vector2(0, 0)
	move_rect.color = c_m1
	var img_cn1: Image = await ctx.read_viewport(vp_clr)
	ctx.expect_pixel_rgba("clear_never_left_new", img_cn1, 8, 8, c_m1)
	ctx.expect_pixel_rgba("clear_never_center_empty", img_cn1, 24, 8, clear_zero)
	ctx.expect_pixel_rgba("clear_never_right_kept", img_cn1, 40, 8, c_m2)

	move_rect.position = Vector2(16, 0)
	move_rect.color = c_m3
	var img_cn2: Image = await ctx.read_viewport(vp_clr)
	ctx.expect_pixel_rgba("clear_never_accum_left", img_cn2, 8, 8, c_m1)
	ctx.expect_pixel_rgba("clear_never_accum_center", img_cn2, 24, 8, c_m3)
	ctx.expect_pixel_rgba("clear_never_accum_right", img_cn2, 40, 8, c_m2)

	# Switch to CLEAR_MODE_ONCE: clears once, then stops clearing on subsequent frames.
	vp_clr.render_target_clear_mode = SubViewport.CLEAR_MODE_ONCE
	move_rect.position = Vector2(0, 0)
	move_rect.color = c_m4
	var img_co1: Image = await ctx.read_viewport(vp_clr)
	ctx.expect_pixel_rgba("clear_once_left_drawn", img_co1, 8, 8, c_m4)
	ctx.expect_pixel_rgba("clear_once_center_cleared", img_co1, 24, 8, clear_zero)
	ctx.expect_pixel_rgba("clear_once_right_cleared", img_co1, 40, 8, clear_zero)

	move_rect.position = Vector2(32, 0)
	move_rect.color = c_m5
	var img_co2: Image = await ctx.read_viewport(vp_clr)
	ctx.expect_pixel_rgba("clear_once_after_left_kept", img_co2, 8, 8, c_m4)
	ctx.expect_pixel_rgba("clear_once_after_center_empty", img_co2, 24, 8, clear_zero)
	ctx.expect_pixel_rgba("clear_once_after_right_drawn", img_co2, 40, 8, c_m5)
	return true


static func _has_any_color(img: Image, target: Color, tol: float) -> bool:
	var w := img.get_width()
	var h := img.get_height()
	var step_x := maxi(1, w / 64)
	var step_y := maxi(1, h / 64)
	for y in range(0, h, step_y):
		for x in range(0, w, step_x):
			var c := img.get_pixel(x, y)
			if (
				absf(c.r - target.r) <= tol
				and absf(c.g - target.g) <= tol
				and absf(c.b - target.b) <= tol
			):
				return true
	return false


static func check_resize_live(ctx) -> bool:
	# 3D SubViewport resized for 20 consecutive frames including odd sizes,
	# followed by checkpoint reads verifying new size, new colours, and no stale content.
	var vp: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	var env: Environment = ctx.make_flat_env(Color(0.1, 0.1, 0.1, 1.0))
	ctx.add_world_env(vp, env)
	vp.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var q_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color(0.9, 0.1, 0.1, 1.0))
	var q := MeshInstance3D.new()
	q.mesh = ctx.make_quad_mesh(0.4, 0.4)
	q.material_override = q_mat
	vp.add_child(q)

	await ctx.wait_frames(2)

	var burst_sizes: Array[Vector2i] = [
		Vector2i(1, 1),
		Vector2i(17, 33),
		Vector2i(255, 129),
		Vector2i(3, 5),
		Vector2i(64, 19),
		Vector2i(13, 47),
		Vector2i(129, 65),
		Vector2i(1, 1),
		Vector2i(33, 17),
		Vector2i(99, 51),
		Vector2i(7, 11),
		Vector2i(255, 129),
		Vector2i(41, 29),
		Vector2i(17, 33),
		Vector2i(83, 37),
		Vector2i(5, 3),
		Vector2i(111, 77),
		Vector2i(23, 61),
		Vector2i(193, 97),
		Vector2i(73, 41),
	]

	var stale_bg := Color(0.0, 0.0, 0.0, 1.0)
	var stale_fg := Color(0.0, 0.0, 0.0, 1.0)
	for i in range(burst_sizes.size()):
		vp.size = burst_sizes[i]
		var t := float(i + 1) / float(burst_sizes.size() + 1)
		stale_bg = Color(0.1 + 0.3 * t, 0.5 - 0.3 * t, 0.2 + 0.4 * t, 1.0)
		stale_fg = Color(0.9 - 0.4 * t, 0.2 + 0.5 * t, 0.8 - 0.5 * t, 1.0)
		env.background_color = stale_bg
		q_mat.albedo_color = stale_fg
		await ctx.wait_frames(1)

	# Checkpoints with sharply distinct colour pairs so stale content from the previous
	# step would immediately fail both exact checks and the stale-colour scan.
	# Note: Godot's SubViewport clamps size to a documented minimum of (2, 2), so
	# requesting (1, 1) produces a (2, 2) viewport; we also verify odd (3, 3), (17, 33),
	# and (255, 129).
	var checkpoints: Array[Dictionary] = [
		{
			"name": "post_burst_73x41",
			"req_size": Vector2i(73, 41),
			"exp_size": Vector2i(73, 41),
			"bg": Color(0.15, 0.7, 0.25, 1.0),
			"fg": Color(0.9, 0.15, 0.2, 1.0),
		},
		{
			"name": "min_from_1x1",
			"req_size": Vector2i(1, 1),
			"exp_size": Vector2i(2, 2),
			"bg": Color(0.1, 0.2, 0.85, 1.0),
			"fg": Color(0.95, 0.85, 0.1, 1.0),
		},
		{
			"name": "odd_3x3",
			"req_size": Vector2i(3, 3),
			"exp_size": Vector2i(3, 3),
			"bg": Color(0.25, 0.1, 0.6, 1.0),
			"fg": Color(0.15, 0.9, 0.25, 1.0),
		},
		{
			"name": "odd_17x33",
			"req_size": Vector2i(17, 33),
			"exp_size": Vector2i(17, 33),
			"bg": Color(0.85, 0.2, 0.75, 1.0),
			"fg": Color(0.15, 0.9, 0.85, 1.0),
		},
		{
			"name": "odd_255x129",
			"req_size": Vector2i(255, 129),
			"exp_size": Vector2i(255, 129),
			"bg": Color(0.2, 0.35, 0.8, 1.0),
			"fg": Color(0.95, 0.5, 0.15, 1.0),
		},
	]

	var prev_bg := stale_bg
	var prev_fg := stale_fg
	for cp in checkpoints:
		var req_sz: Vector2i = cp["req_size"]
		var exp_sz: Vector2i = cp["exp_size"]
		var bg: Color = cp["bg"]
		var fg: Color = cp["fg"]
		var label: String = cp["name"]

		vp.size = req_sz
		env.background_color = bg
		q_mat.albedo_color = fg
		var img: Image = await ctx.read_viewport(vp)
		if ctx.expect_size("%s_size" % label, img, exp_sz):
			if exp_sz.x <= 3 or exp_sz.y <= 3:
				if exp_sz == Vector2i(2, 2):
					# At 2x2 the 0.4x0.4 central quad is smaller than the pixel centers at +-0.5,
					# so all 4 pixels show the new background colour (no old content).
					ctx.expect_pixel_rgb("%s_pixel" % label, img, 0, 0, bg)
				else:
					# At 3x3 pixel (1,1) is centered at (0,0) -> fg; corner (0,0) -> bg.
					ctx.expect_pixel_rgb("%s_corner_bg" % label, img, 0, 0, bg)
					ctx.expect_pixel_rgb("%s_center_fg" % label, img, 1, 1, fg)
				ctx.expect_true(
					"%s_no_old_bg" % label,
					not _has_any_color(img, prev_bg, 0.03),
					"found previous bg %s" % ctx.fmt_color(prev_bg),
					"no previous bg pixels"
				)
				ctx.expect_true(
					"%s_no_old_fg" % label,
					not _has_any_color(img, prev_fg, 0.03),
					"found previous fg %s" % ctx.fmt_color(prev_fg),
					"no previous fg pixels"
				)
			else:
				ctx.expect_pixel_rgb("%s_tl_bg" % label, img, 1, 1, bg)
				ctx.expect_pixel_rgb("%s_br_bg" % label, img, exp_sz.x - 2, exp_sz.y - 2, bg)
				ctx.expect_pixel_rgb("%s_center_fg" % label, img, exp_sz.x / 2, exp_sz.y / 2, fg)
				ctx.expect_true(
					"%s_no_old_bg" % label,
					not _has_any_color(img, prev_bg, 0.03),
					"found previous bg %s" % ctx.fmt_color(prev_bg),
					"no previous bg pixels"
				)
				ctx.expect_true(
					"%s_no_old_fg" % label,
					not _has_any_color(img, prev_fg, 0.03),
					"found previous fg %s" % ctx.fmt_color(prev_fg),
					"no previous fg pixels"
				)
		prev_bg = bg
		prev_fg = fg
	return true


static func check_pause_and_many_viewports(ctx) -> bool:
	# 24 small SubViewports with distinct clear colours and 3D content updated in the
	# same frame (including while SceneTree is paused), then half freed.
	var count := 24
	var vps: Array[SubViewport] = []
	var envs: Array[Environment] = []
	var mats: Array[StandardMaterial3D] = []
	var bg_cols: Array[Color] = []
	var fg_cols: Array[Color] = []

	for i in range(count):
		var bg := Color(
			0.1 + 0.7 * float(i % 4) / 3.0,
			0.1 + 0.7 * float((i / 4) % 3) / 2.0,
			0.15 + 0.65 * float(i / 12),
			1.0
		)
		var fg := Color(1.0 - bg.r, 1.0 - bg.g, 1.0 - bg.b, 1.0)
		bg_cols.append(bg)
		fg_cols.append(fg)

		var vp: SubViewport = ctx.make_viewport(Vector2i(16, 16))
		var env: Environment = ctx.make_flat_env(bg)
		ctx.add_world_env(vp, env)
		vp.add_child(ctx.make_ortho_camera(2.0, 5.0))
		var mat: StandardMaterial3D = ctx.make_unshaded_mat(fg)
		var mi := MeshInstance3D.new()
		mi.mesh = ctx.make_quad_mesh(0.8, 0.8)
		mi.material_override = mat
		vp.add_child(mi)

		vps.append(vp)
		envs.append(env)
		mats.append(mat)

	await ctx.wait_frames()
	for i in range(count):
		var img: Image = vps[i].get_texture().get_image()
		if ctx.expect_size("many24_init_%d_size" % i, img, Vector2i(16, 16)):
			ctx.expect_pixel_rgb("many24_init_%d_bg" % i, img, 1, 1, bg_cols[i])
			ctx.expect_pixel_rgb("many24_init_%d_fg" % i, img, 8, 8, fg_cols[i])

	# Pause the scene tree and update all 24 viewports in the same frame;
	# RenderingServer continues drawing all viewports while paused.
	ctx.get_tree().paused = true
	for i in range(count):
		var new_bg := Color(bg_cols[i].b, bg_cols[i].r, bg_cols[i].g, 1.0)
		var new_fg := Color(fg_cols[i].g, fg_cols[i].b, fg_cols[i].r, 1.0)
		bg_cols[i] = new_bg
		fg_cols[i] = new_fg
		envs[i].background_color = new_bg
		mats[i].albedo_color = new_fg

	await ctx.wait_frames()
	for i in range(count):
		var img: Image = vps[i].get_texture().get_image()
		ctx.expect_pixel_rgb("many24_paused_%d_bg" % i, img, 1, 1, bg_cols[i])
		ctx.expect_pixel_rgb("many24_paused_%d_fg" % i, img, 8, 8, fg_cols[i])
	ctx.get_tree().paused = false

	# Free half (even indices) and verify the remaining 12 stay exact.
	for i in range(0, count, 2):
		vps[i].queue_free()

	await ctx.wait_frames(ctx.SETTLE_FRAMES + 2)
	for i in range(1, count, 2):
		var img: Image = vps[i].get_texture().get_image()
		if ctx.expect_size("many12_rem_%d_size" % i, img, Vector2i(16, 16)):
			ctx.expect_pixel_rgb("many12_rem_%d_bg" % i, img, 1, 1, bg_cols[i])
			ctx.expect_pixel_rgb("many12_rem_%d_fg" % i, img, 8, 8, fg_cols[i])
	return true
