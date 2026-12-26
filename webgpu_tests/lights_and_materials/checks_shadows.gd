extends RefCounted
## Shadow variant checks (directional splits & blend_splits, omni cube & dual paraboloid
## in all six directions, 12-light shared atlas, shadow opacity, moving caster) and
## soft shadow filter quality / contact hardening (light_size & light_angular_distance).


static func _make_shadow_floor(unlit: Color, size: Vector2) -> MeshInstance3D:
	var mi := MeshInstance3D.new()
	var pl := PlaneMesh.new()
	pl.size = size
	mi.mesh = pl
	mi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.85, 0.85, 0.85, 1.0)
	mat.roughness = 1.0
	mat.metallic = 0.0
	mat.metallic_specular = 0.0
	mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	mat.emission_enabled = true
	mat.emission = unlit
	mat.emission_energy_multiplier = 1.0
	mi.material_override = mat
	return mi


static func _make_shadow_blocker(size: Vector3, pos: Vector3, shadows_only: bool = true) -> MeshInstance3D:
	var mi := MeshInstance3D.new()
	var box := BoxMesh.new()
	box.size = size
	mi.mesh = box
	mi.position = pos
	if shadows_only:
		mi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_SHADOWS_ONLY
	return mi


static func check_shadow_variants(ctx) -> bool:
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	RenderingServer.positional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)

	var unlit := Color(0.15, 0.18, 0.22, 1.0)

	# 1. Directional light: orthogonal, 2 splits, 4 splits, and blend_splits.
	# Perspective camera looking down a long floor from z = 2 toward -Z.
	# Near occluder casts shadow onto (x=-1.0, z=-4.0), far occluder onto (x=+2.0, z=-28.0).
	var vp_dir: SubViewport = ctx.make_viewport(Vector2i(128, 96))
	ctx.add_world_env(vp_dir, ctx.make_flat_env(Color.BLACK))

	var cam_dir: Camera3D = ctx.make_persp_camera(
		55.0, Vector3(0.0, 4.0, 2.0), Vector3(0.0, 0.0, -14.0)
	)
	vp_dir.add_child(cam_dir)

	var floor_dir := _make_shadow_floor(unlit, Vector2(30.0, 80.0))
	floor_dir.position = Vector3(0.0, 0.0, -25.0)
	vp_dir.add_child(floor_dir)

	# Light shines straight down (-Y) so shadows fall directly under the shadows-only blockers.
	var near_blocker := _make_shadow_blocker(Vector3(1.6, 0.4, 1.8), Vector3(-1.2, 1.5, -4.0))
	var far_blocker := _make_shadow_blocker(Vector3(4.5, 0.4, 6.0), Vector3(2.8, 2.0, -28.0))
	vp_dir.add_child(near_blocker)
	vp_dir.add_child(far_blocker)

	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 1.6
	dlight.shadow_enabled = true
	dlight.shadow_blur = 0.0
	dlight.directional_shadow_max_distance = 60.0
	dlight.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	vp_dir.add_child(dlight)

	var p_near_sh := cam_dir.unproject_position(Vector3(-1.2, 0.0, -4.0))
	var p_near_lit := cam_dir.unproject_position(Vector3(1.2, 0.0, -4.0))
	var p_far_sh := cam_dir.unproject_position(Vector3(2.8, 0.0, -28.0))
	var p_far_lit := cam_dir.unproject_position(Vector3(-2.8, 0.0, -28.0))

	var dir_modes: Array[Dictionary] = [
		{"name": "dir_ortho", "mode": DirectionalLight3D.SHADOW_ORTHOGONAL, "blend": false},
		{"name": "dir_2splits", "mode": DirectionalLight3D.SHADOW_PARALLEL_2_SPLITS, "blend": false},
		{"name": "dir_4splits", "mode": DirectionalLight3D.SHADOW_PARALLEL_4_SPLITS, "blend": false},
		{"name": "dir_4splits_blend", "mode": DirectionalLight3D.SHADOW_PARALLEL_4_SPLITS, "blend": true},
	]
	for dm in dir_modes:
		dlight.directional_shadow_mode = dm["mode"]
		dlight.directional_shadow_blend_splits = dm["blend"]
		dlight.directional_shadow_split_1 = 0.12
		dlight.directional_shadow_split_2 = 0.30
		dlight.directional_shadow_split_3 = 0.55
		var img_d: Image = await ctx.read_viewport(vp_dir)
		ctx.expect_pixel_rgb(
			"%s_near_shadow" % dm["name"], img_d, int(p_near_sh.x), int(p_near_sh.y), unlit
		)
		var nl := img_d.get_pixel(int(p_near_lit.x), int(p_near_lit.y))
		ctx.expect_true(
			"%s_near_lit" % dm["name"],
			nl.r > unlit.r + 0.35,
			ctx.fmt_color(nl),
			"r > %.3f" % (unlit.r + 0.35)
		)
		ctx.expect_pixel_rgb(
			"%s_far_shadow" % dm["name"], img_d, int(p_far_sh.x), int(p_far_sh.y), unlit
		)
		var fl := img_d.get_pixel(int(p_far_lit.x), int(p_far_lit.y))
		ctx.expect_true(
			"%s_far_lit" % dm["name"],
			fl.r > unlit.r + 0.35,
			ctx.fmt_color(fl),
			"r > %.3f" % (unlit.r + 0.35)
		)

	# 2. Shadow opacity 0.5 and moving caster (old shadow is gone).
	dlight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	dlight.directional_shadow_blend_splits = false
	dlight.shadow_opacity = 0.5
	var img_op: Image = await ctx.read_viewport(vp_dir)
	var op_sh := img_op.get_pixel(int(p_near_sh.x), int(p_near_sh.y))
	var op_lit := img_op.get_pixel(int(p_near_lit.x), int(p_near_lit.y))
	ctx.expect_true(
		"shadow_opacity_0_5",
		op_sh.r > unlit.r + 0.10 and op_sh.r < op_lit.r - 0.10,
		"shadow=%.4f unlit=%.4f lit=%.4f" % [op_sh.r, unlit.r, op_lit.r],
		"strictly between unlit+0.10 and lit-0.10"
	)

	dlight.shadow_opacity = 1.0
	near_blocker.position = Vector3(1.2, 1.5, -4.0)
	var img_moved: Image = await ctx.read_viewport(vp_dir)
	var old_spot := img_moved.get_pixel(int(p_near_sh.x), int(p_near_sh.y))
	ctx.expect_true(
		"moving_caster_old_shadow_gone",
		old_spot.r > unlit.r + 0.35,
		ctx.fmt_color(old_spot),
		"r > %.3f (lit)" % (unlit.r + 0.35)
	)
	ctx.expect_pixel_rgb(
		"moving_caster_new_shadow", img_moved, int(p_near_lit.x), int(p_near_lit.y), unlit
	)

	# 3. OmniLight3D with CUBE and DUAL_PARABOLOID shadows in all six directions.
	var vp_omni: SubViewport = ctx.make_viewport(
		Vector2i(64, 32), {"positional_shadow_atlas_size": 2048}
	)
	ctx.add_world_env(vp_omni, ctx.make_flat_env(Color.BLACK))

	var cam_omni := Camera3D.new()
	cam_omni.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam_omni.fov = 70.0
	cam_omni.near = 0.1
	cam_omni.far = 20.0
	cam_omni.current = true
	vp_omni.add_child(cam_omni)

	var olight := OmniLight3D.new()
	olight.position = Vector3.ZERO
	olight.omni_range = 10.0
	olight.omni_attenuation = 0.3
	olight.light_energy = 3.5
	olight.shadow_enabled = true
	olight.shadow_blur = 0.0
	vp_omni.add_child(olight)

	var wall_mat := StandardMaterial3D.new()
	wall_mat.albedo_color = Color(0.85, 0.85, 0.85, 1.0)
	wall_mat.roughness = 1.0
	wall_mat.metallic = 0.0
	wall_mat.metallic_specular = 0.0
	wall_mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	wall_mat.emission_enabled = true
	wall_mat.emission = unlit
	wall_mat.emission_energy_multiplier = 1.0

	var dirs: Array[Dictionary] = [
		{"name": "px", "dir": Vector3.RIGHT, "up": Vector3.UP},
		{"name": "nx", "dir": Vector3.LEFT, "up": Vector3.UP},
		{"name": "py", "dir": Vector3.UP, "up": Vector3.BACK},
		{"name": "ny", "dir": Vector3.DOWN, "up": Vector3.FORWARD},
		{"name": "pz", "dir": Vector3.BACK, "up": Vector3.UP},
		{"name": "nz", "dir": Vector3.FORWARD, "up": Vector3.UP},
	]
	for d in dirs:
		var dir_v: Vector3 = d["dir"]
		var up_v: Vector3 = d["up"]
		var left_v: Vector3 = -dir_v.cross(up_v)

		# Inward-facing wall at dir * 3.0.
		var wall := MeshInstance3D.new()
		wall.mesh = ctx.make_quad_mesh(6.0, 6.0)
		wall.material_override = wall_mat
		wall.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
		vp_omni.add_child(wall)
		# QuadMesh faces +Z, so look away from the origin to turn the front face toward it.
		wall.look_at_from_position(dir_v * 3.0, dir_v * 6.0, up_v)

		# Shadows-only blocker on the left side of the camera's view of this wall.
		var blk := _make_shadow_blocker(
			Vector3(0.75, 0.75, 0.75), dir_v * 1.35 + left_v * 0.55, true
		)
		vp_omni.add_child(blk)

	var omni_modes: Array[Dictionary] = [
		{"name": "cube", "mode": OmniLight3D.SHADOW_CUBE},
		{"name": "dual_paraboloid", "mode": OmniLight3D.SHADOW_DUAL_PARABOLOID},
	]
	for om in omni_modes:
		olight.omni_shadow_mode = om["mode"]
		for d in dirs:
			var dir_v: Vector3 = d["dir"]
			var up_v: Vector3 = d["up"]
			cam_omni.look_at_from_position(Vector3.ZERO, dir_v * 3.0, up_v)
			var img_o: Image = await ctx.read_viewport(vp_omni)
			# Left half (x=14) is in shadow; right half (x=50) is lit.
			ctx.expect_pixel_rgb(
				"omni_%s_%s_shadow" % [om["name"], d["name"]], img_o, 14, 16, unlit
			)
			var lit_c := img_o.get_pixel(50, 16)
			ctx.expect_true(
				"omni_%s_%s_lit" % [om["name"], d["name"]],
				lit_c.r > unlit.r + 0.25,
				ctx.fmt_color(lit_c),
				"r > %.3f" % (unlit.r + 0.25)
			)

	# 4. 12 shadow-casting lights sharing the positional shadow atlas (4x3 grid).
	var vp_atlas: SubViewport = ctx.make_viewport(
		Vector2i(160, 120), {"positional_shadow_atlas_size": 2048}
	)
	ctx.add_world_env(vp_atlas, ctx.make_flat_env(Color.BLACK))

	var cam_a := Camera3D.new()
	cam_a.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_a.size = 9.0
	cam_a.near = 0.1
	cam_a.far = 40.0
	cam_a.position = Vector3(0.0, 10.0, 0.0)
	cam_a.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	cam_a.current = true
	vp_atlas.add_child(cam_a)

	var floor_a := _make_shadow_floor(unlit, Vector2(24.0, 20.0))
	vp_atlas.add_child(floor_a)

	var cell_positions: Array[Vector3] = []
	for row in range(3):
		for col in range(4):
			var cx := (float(col) - 1.5) * 3.0
			var cz := (float(row) - 1.0) * 3.0
			cell_positions.append(Vector3(cx, 0.0, cz))

			var idx := row * 4 + col
			if idx % 2 == 0:
				var sl := SpotLight3D.new()
				sl.position = Vector3(cx, 1.2, cz)
				sl.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
				sl.spot_range = 1.75
				sl.spot_angle = 48.0
				sl.spot_attenuation = 0.2
				sl.spot_angle_attenuation = 0.2
				sl.light_energy = 4.0
				sl.shadow_enabled = true
				sl.shadow_blur = 0.0
				vp_atlas.add_child(sl)
			else:
				var ol := OmniLight3D.new()
				ol.position = Vector3(cx, 0.9, cz)
				ol.omni_range = 1.45
				ol.omni_attenuation = 0.2
				ol.light_energy = 4.0
				ol.shadow_enabled = true
				ol.shadow_blur = 0.0
				vp_atlas.add_child(ol)

			# Shadows-only blocker covers the left half of each cell (x in [cx-0.9, cx-0.1]).
			var blk := _make_shadow_blocker(
				Vector3(0.55, 0.15, 1.2), Vector3(cx - 0.35, 0.55, cz), true
			)
			vp_atlas.add_child(blk)

	var img_a: Image = await ctx.read_viewport(vp_atlas)
	for i in range(cell_positions.size()):
		var cpos := cell_positions[i]
		var sh_px := cam_a.unproject_position(cpos + Vector3(-0.6, 0.0, 0.0))
		var lit_px := cam_a.unproject_position(cpos + Vector3(0.55, 0.0, 0.0))
		ctx.expect_pixel_rgb(
			"atlas_light_%d_shadow" % i, img_a, int(sh_px.x), int(sh_px.y), unlit
		)
		var lcol := img_a.get_pixel(int(lit_px.x), int(lit_px.y))
		ctx.expect_true(
			"atlas_light_%d_lit" % i,
			lcol.r > unlit.r + 0.20,
			ctx.fmt_color(lcol),
			"r > %.3f" % (unlit.r + 0.20)
		)
	return true


static func _count_border_intermediate(
	img: Image, dark_val: float, lit_val: float
) -> int:
	# Average across interior rows per column so 1-sample dithered soft shadow
	# (SHADOW_QUALITY_SOFT_VERY_LOW) as well as multi-sample PCF produce a clear
	# band of intermediate columns strictly between dark and lit.
	var lo := dark_val + 0.04
	var hi := lit_val - 0.04
	var y0 := 2
	var y1 := img.get_height() - 2
	var row_count := float(y1 - y0)
	var count := 0
	for x in range(img.get_width()):
		var sum_r := 0.0
		for y in range(y0, y1):
			sum_r += img.get_pixel(x, y).r
		var avg_r := sum_r / row_count
		if avg_r > lo and avg_r < hi:
			count += 1
	return count


static func check_shadow_quality(ctx) -> bool:
	var unlit := Color(0.15, 0.15, 0.18, 1.0)

	# 128x32 ortho viewport over X in [-2, 2] so the vertical shadow edge at X=0 spans many pixels.
	var vp: SubViewport = ctx.make_viewport(
		Vector2i(128, 32), {"positional_shadow_atlas_size": 2048}
	)
	ctx.add_world_env(vp, ctx.make_flat_env(Color.BLACK))

	var cam := Camera3D.new()
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 0.5
	cam.near = 0.1
	cam.far = 30.0
	cam.position = Vector3(0.0, 5.0, 0.0)
	cam.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	cam.current = true
	vp.add_child(cam)

	var floor_mi := _make_shadow_floor(unlit, Vector2(12.0, 12.0))
	vp.add_child(floor_mi)

	var blocker := _make_shadow_blocker(Vector3(3.0, 0.2, 6.0), Vector3(-1.5, 2.0, 0.0), true)
	vp.add_child(blocker)

	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 1.6
	dlight.shadow_enabled = true
	dlight.shadow_blur = 8.0
	dlight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	dlight.directional_shadow_max_distance = 35.0
	dlight.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	vp.add_child(dlight)

	var qualities: Array[Dictionary] = [
		{"name": "hard", "q": RenderingServer.SHADOW_QUALITY_HARD},
		{"name": "soft_very_low", "q": RenderingServer.SHADOW_QUALITY_SOFT_VERY_LOW},
		{"name": "soft_low", "q": RenderingServer.SHADOW_QUALITY_SOFT_LOW},
		{"name": "soft_medium", "q": RenderingServer.SHADOW_QUALITY_SOFT_MEDIUM},
		{"name": "soft_high", "q": RenderingServer.SHADOW_QUALITY_SOFT_HIGH},
		{"name": "soft_ultra", "q": RenderingServer.SHADOW_QUALITY_SOFT_ULTRA},
	]

	# A. Directional soft shadow filter qualities.
	var dir_hard_mid := -1
	for item in qualities:
		RenderingServer.directional_soft_shadow_filter_set_quality(item["q"])
		var img: Image = await ctx.read_viewport(vp)
		var inside := img.get_pixel(8, 16)
		var outside := img.get_pixel(120, 16)
		ctx.expect_color_rgb("dir_%s_inside_dark" % item["name"], inside, unlit)
		ctx.expect_true(
			"dir_%s_outside_lit" % item["name"],
			outside.r > unlit.r + 0.35,
			ctx.fmt_color(outside),
			"r > %.3f" % (unlit.r + 0.35)
		)
		var mid_count := _count_border_intermediate(img, inside.r, outside.r)
		if item["q"] == RenderingServer.SHADOW_QUALITY_HARD:
			dir_hard_mid = mid_count
		else:
			ctx.expect_true(
				"dir_%s_softer_than_hard" % item["name"],
				mid_count > dir_hard_mid,
				"mid=%d (hard=%d)" % [mid_count, dir_hard_mid],
				"> %d" % dir_hard_mid
			)

	# B. Directional contact hardening with light_angular_distance > 0.
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_SOFT_MEDIUM)
	dlight.shadow_blur = 1.0
	dlight.light_angular_distance = 0.0
	var img_ang0: Image = await ctx.read_viewport(vp)
	var ang0_mid := _count_border_intermediate(img_ang0, img_ang0.get_pixel(8, 16).r, img_ang0.get_pixel(120, 16).r)
	dlight.light_angular_distance = 8.0
	var img_ang: Image = await ctx.read_viewport(vp)
	var ang_in := img_ang.get_pixel(8, 16)
	var ang_out := img_ang.get_pixel(120, 16)
	ctx.expect_color_rgb("dir_angular_inside_dark", ang_in, unlit)
	ctx.expect_true(
		"dir_angular_outside_lit",
		ang_out.r > unlit.r + 0.35,
		ctx.fmt_color(ang_out),
		"r > %.3f" % (unlit.r + 0.35)
	)
	var ang_mid := _count_border_intermediate(img_ang, ang_in.r, ang_out.r)
	ctx.expect_true(
		"dir_angular_softer_than_filter_alone",
		ang_mid >= ang0_mid + 8,
		"mid=%d (angular distance 0: %d)" % [ang_mid, ang0_mid],
		">= %d" % (ang0_mid + 8)
	)
	ctx.expect_true(
		"dir_angular_softer_than_hard",
		ang_mid > dir_hard_mid,
		"mid=%d (hard=%d)" % [ang_mid, dir_hard_mid],
		"> %d" % dir_hard_mid
	)

	# C. Positional soft shadow filter qualities + light_size > 0 (contact hardening).
	dlight.visible = false
	var slight := SpotLight3D.new()
	slight.position = Vector3(0.0, 5.0, 0.0)
	slight.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	slight.spot_range = 15.0
	slight.spot_angle = 45.0
	slight.spot_attenuation = 0.1
	slight.spot_angle_attenuation = 0.1
	slight.light_energy = 2.5
	slight.shadow_enabled = true
	slight.shadow_blur = 8.0
	slight.light_size = 0.0
	vp.add_child(slight)

	var pos_hard_mid := -1
	for item in qualities:
		RenderingServer.positional_soft_shadow_filter_set_quality(item["q"])
		var img: Image = await ctx.read_viewport(vp)
		var inside := img.get_pixel(8, 16)
		var outside := img.get_pixel(120, 16)
		ctx.expect_color_rgb("pos_%s_inside_dark" % item["name"], inside, unlit)
		ctx.expect_true(
			"pos_%s_outside_lit" % item["name"],
			outside.r > unlit.r + 0.25,
			ctx.fmt_color(outside),
			"r > %.3f" % (unlit.r + 0.25)
		)
		var mid_count := _count_border_intermediate(img, inside.r, outside.r)
		if item["q"] == RenderingServer.SHADOW_QUALITY_HARD:
			pos_hard_mid = mid_count
		else:
			ctx.expect_true(
				"pos_%s_softer_than_hard" % item["name"],
				mid_count > pos_hard_mid,
				"mid=%d (hard=%d)" % [mid_count, pos_hard_mid],
				"> %d" % pos_hard_mid
			)

	# Positional contact hardening with light_size > 0.
	RenderingServer.positional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_SOFT_MEDIUM)
	slight.shadow_blur = 1.0
	var img_ls0: Image = await ctx.read_viewport(vp)
	var ls0_mid := _count_border_intermediate(img_ls0, img_ls0.get_pixel(8, 16).r, img_ls0.get_pixel(120, 16).r)
	slight.light_size = 0.6
	var img_ls: Image = await ctx.read_viewport(vp)
	var ls_in := img_ls.get_pixel(8, 16)
	var ls_out := img_ls.get_pixel(120, 16)
	ctx.expect_color_rgb("pos_light_size_inside_dark", ls_in, unlit)
	ctx.expect_true(
		"pos_light_size_outside_lit",
		ls_out.r > unlit.r + 0.25,
		ctx.fmt_color(ls_out),
		"r > %.3f" % (unlit.r + 0.25)
	)
	var ls_mid := _count_border_intermediate(img_ls, ls_in.r, ls_out.r)
	ctx.expect_true(
		"pos_light_size_softer_than_hard",
		ls_mid > pos_hard_mid,
		"mid=%d (hard=%d)" % [ls_mid, pos_hard_mid],
		"> %d" % pos_hard_mid
	)

	# A large light widens the border well beyond what the filter does alone.
	slight.light_size = 6.0
	var img_big: Image = await ctx.read_viewport(vp)
	var big_mid := _count_border_intermediate(img_big, img_big.get_pixel(8, 16).r, img_big.get_pixel(120, 16).r)
	ctx.expect_true(
		"pos_light_size_softer_than_filter_alone",
		big_mid >= ls0_mid + 6,
		"mid=%d (light size 0: %d)" % [big_mid, ls0_mid],
		">= %d" % (ls0_mid + 6)
	)

	# Restore hard shadow quality for subsequent checks.
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	RenderingServer.positional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	return true
