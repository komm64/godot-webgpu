extends RefCounted
## Checks for Mobile colour buffers/range, lights/shadows, and transparency/order.


static func check_colours(ctx) -> bool:
	# 1. Unshaded colours and background colour in an 8-bit viewport.
	# In Mobile without use_hdr_2d, the 3D colour buffer is RGB10A2 UNORM scaled
	# by luminance_multiplier = 2.0, so linear values up to 2.0 are preserved.
	var bg_col := Color(0.2, 0.45, 0.75, 1.0)
	var quad_col := Color(0.85, 0.3, 0.15, 1.0)
	var vp8: SubViewport = ctx.make_viewport(Vector2i(48, 16), {"use_hdr_2d": false})
	var env8: Environment = ctx.make_flat_env(bg_col)
	ctx.add_world_env(vp8, env8)
	vp8.add_child(ctx.make_ortho_camera(2.0, 5.0))
	# Aspect 3:1 with ortho_size=2 -> X in [-3, 3], Y in [-1, 1].
	# Left slot x=-2 (px=8): StandardMaterial3D unshaded color in [0, 1].
	vp8.add_child(ctx.make_quad_node(1.4, 1.4, ctx.make_unshaded_mat(quad_col), Vector3(-2.0, 0.0, 0.0)))
	# Right slot x=+2 (px=40): linear shader output > 1.0 within Mobile's [0, 2] range.
	var hdr_lin := Color(1.6, 1.2, 0.4, 1.0)
	var sh_lin: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
uniform vec3 lin_col;
void fragment() { ALBEDO = lin_col; }
""")
	sh_lin.set_shader_parameter("lin_col", Vector3(hdr_lin.r, hdr_lin.g, hdr_lin.b))
	vp8.add_child(ctx.make_quad_node(1.4, 1.4, sh_lin, Vector3(2.0, 0.0, 0.0)))

	# Exposure 1.0: background and standard unshaded quad match exact sRGB colours;
	# values > 1.0 clamp at 1.0 in the 8-bit output.
	var img8_e1: Image = await ctx.read_viewport(vp8)
	if ctx.expect_size("ldr_size", img8_e1, Vector2i(48, 16)):
		ctx.expect_int("ldr_format", img8_e1.get_format(), Image.FORMAT_RGB8)
		ctx.expect_pixel_rgb("ldr_unshaded", img8_e1, 8, 8, quad_col)
		ctx.expect_pixel_rgb("ldr_background", img8_e1, 24, 8, bg_col)
		var clamped_exp: Color = ctx.color_linear_to_srgb(
			Color(minf(hdr_lin.r, 1.0), minf(hdr_lin.g, 1.0), minf(hdr_lin.b, 1.0))
		)
		ctx.expect_pixel_rgb("ldr_over1_exp1_clamped", img8_e1, 40, 8, clamped_exp)

	# Exposure 0.5: linear 1.6 and 1.2 survive the Mobile RGB10A2 buffer (0..2 range)
	# and scale down to 0.8 and 0.6 linear before sRGB conversion.
	env8.tonemap_exposure = 0.5
	var img8_e05: Image = await ctx.read_viewport(vp8)
	var exp_over1_half: Color = ctx.color_linear_to_srgb(
		Color(hdr_lin.r * 0.5, hdr_lin.g * 0.5, hdr_lin.b * 0.5)
	)
	ctx.expect_pixel_rgb("ldr_mobile_range_up_to_2", img8_e05, 40, 8, exp_over1_half)

	# 2. Unshaded colours, background colour, and values > 1.0 in a use_hdr_2d viewport.
	# With use_hdr_2d = true, Mobile switches to RGBA16F (force_hdr = true,
	# luminance_multiplier = 1.0) and outputs linear RGBH preserving values > 2.0.
	var hdr_val_a := Color(0.4, 0.75, 0.25, 1.0)
	var hdr_val_b := Color(1.75, 0.5, 3.25, 1.0)
	var vp_hdr: SubViewport = ctx.make_viewport(Vector2i(48, 16), {"use_hdr_2d": true})
	ctx.add_world_env(vp_hdr, ctx.make_flat_env(bg_col))
	vp_hdr.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var sh_a: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(0.4, 0.75, 0.25); }
""")
	var sh_b: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(1.75, 0.5, 3.25); }
""")
	vp_hdr.add_child(ctx.make_quad_node(1.4, 1.4, sh_a, Vector3(-2.0, 0.0, 0.0)))
	vp_hdr.add_child(ctx.make_quad_node(1.4, 1.4, sh_b, Vector3(2.0, 0.0, 0.0)))

	var img_hdr: Image = await ctx.read_viewport(vp_hdr)
	if ctx.expect_size("hdr_size", img_hdr, Vector2i(48, 16)):
		ctx.expect_int("hdr_format", img_hdr.get_format(), Image.FORMAT_RGBH)
		ctx.expect_pixel_rgb("hdr_unshaded", img_hdr, 8, 8, hdr_val_a, ctx.TOL_HDR)
		ctx.expect_pixel_rgb("hdr_background", img_hdr, 24, 8, ctx.color_srgb_to_linear(bg_col), ctx.TOL_HDR)
		ctx.expect_pixel_rgb("hdr_over1", img_hdr, 40, 8, hdr_val_b, ctx.TOL_HDR)

	# 3. Sky shader driven by EYEDIR across cardinal and diagonal view directions.
	var vp_sky: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"use_hdr_2d": true})
	var env_sky: Environment = ctx.make_flat_env(Color.BLACK)
	var sky_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type sky;
void sky() {
	COLOR = clamp(EYEDIR * 0.5 + vec3(0.5), vec3(0.0), vec3(1.0));
}
""")
	var sky := Sky.new()
	sky.sky_material = sky_mat
	sky.process_mode = Sky.PROCESS_MODE_REALTIME
	env_sky.background_mode = Environment.BG_SKY
	env_sky.sky = sky
	ctx.add_world_env(vp_sky, env_sky)

	var cam_sky: Camera3D = ctx.make_perspective_camera(60.0, 0.1, 20.0)
	vp_sky.add_child(cam_sky)

	var dirs: Array[Dictionary] = [
		{"name": "neg_z", "dir": Vector3(0.0, 0.0, -1.0), "up": Vector3(0.0, 1.0, 0.0)},
		{"name": "pos_z", "dir": Vector3(0.0, 0.0, 1.0), "up": Vector3(0.0, 1.0, 0.0)},
		{"name": "pos_x", "dir": Vector3(1.0, 0.0, 0.0), "up": Vector3(0.0, 1.0, 0.0)},
		{"name": "neg_x", "dir": Vector3(-1.0, 0.0, 0.0), "up": Vector3(0.0, 1.0, 0.0)},
		{"name": "pos_y", "dir": Vector3(0.0, 1.0, 0.0), "up": Vector3(0.0, 0.0, 1.0)},
		{"name": "neg_y", "dir": Vector3(0.0, -1.0, 0.0), "up": Vector3(0.0, 0.0, -1.0)},
		{"name": "diag", "dir": Vector3(1.0, 2.0, -2.0).normalized(), "up": Vector3(0.0, 1.0, 0.0)},
	]
	for entry in dirs:
		var d: Vector3 = entry["dir"]
		var u: Vector3 = entry["up"]
		cam_sky.look_at(d, u)
		var img_sky: Image = await ctx.read_viewport(vp_sky)
		var exp := Color(d.x * 0.5 + 0.5, d.y * 0.5 + 0.5, d.z * 0.5 + 0.5)
		ctx.expect_pixel_rgb("sky_%s" % entry["name"], img_sky, 16, 16, exp, 0.02)
	return true


static func _make_lit_receiver_mat(emission_col: Color) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.85, 0.85, 0.85, 1.0)
	mat.roughness = 1.0
	mat.metallic = 0.0
	mat.metallic_specular = 0.0
	mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	mat.emission_enabled = true
	mat.emission = emission_col
	mat.emission_energy_multiplier = 1.0
	return mat


static func _make_shadow_scene(ctx, unlit_col: Color) -> Dictionary:
	# Horizontal floor receiver at y = 0, ortho camera looking down from y = 4.
	# Ortho view sees X in [-2, 2], Z in [-1, 1] on a 64x32 viewport.
	# Lights shine diagonally from (0, 3, 3) toward (0, 0, 0). Blocker at (-1.8, 1.5, 1.8)
	# sits outside the camera frustum and casts a hard shadow over the left half of the floor.
	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_world_env(vp, ctx.make_flat_env(Color.BLACK))

	var cam := Camera3D.new()
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 2.0
	cam.near = 0.1
	cam.far = 50.0
	cam.position = Vector3(0.0, 4.0, 0.0)
	cam.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	cam.cull_mask = 1
	cam.current = true
	vp.add_child(cam)

	var receiver := MeshInstance3D.new()
	var plane := PlaneMesh.new()
	plane.size = Vector2(12.0, 12.0)
	receiver.mesh = plane
	receiver.layers = 1
	receiver.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	receiver.material_override = _make_lit_receiver_mat(unlit_col)
	vp.add_child(receiver)

	var blocker := MeshInstance3D.new()
	var box := BoxMesh.new()
	box.size = Vector3(3.0, 0.3, 1.4)
	blocker.mesh = box
	blocker.position = Vector3(-1.8, 1.5, 1.8)
	blocker.layers = 1
	var bmat := StandardMaterial3D.new()
	bmat.albedo_color = Color(0.5, 0.5, 0.5, 1.0)
	blocker.material_override = bmat
	vp.add_child(blocker)

	return {"vp": vp, "cam": cam, "receiver": receiver, "blocker": blocker}


# A different colour for each of 7 lights; the 8th repeats the first.
static func _light_colour(idx: int) -> Color:
	var bits := idx % 7 + 1
	return Color(float(bits & 1), float((bits >> 1) & 1), float((bits >> 2) & 1), 1.0)


static func check_lights(ctx) -> bool:
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	RenderingServer.positional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)

	var unlit := Color(0.2, 0.15, 0.25, 1.0)

	# 1. Directional, omni, and spot lights toggled on and off.
	var vp_tog: SubViewport = ctx.make_viewport(Vector2i(24, 24))
	ctx.add_world_env(vp_tog, ctx.make_flat_env(Color.BLACK))
	vp_tog.add_child(ctx.make_ortho_camera(2.0, 5.0))
	vp_tog.add_child(ctx.make_quad_node(2.0, 2.0, _make_lit_receiver_mat(unlit), Vector3.ZERO))

	var dl := DirectionalLight3D.new()
	dl.light_color = Color.WHITE
	dl.light_energy = 1.5
	dl.visible = true
	vp_tog.add_child(dl)

	var ol := OmniLight3D.new()
	ol.position = Vector3(0.0, 0.0, 1.5)
	ol.omni_range = 10.0
	ol.omni_attenuation = 0.5
	ol.light_color = Color.WHITE
	ol.light_energy = 3.0
	ol.visible = false
	vp_tog.add_child(ol)

	var sl := SpotLight3D.new()
	sl.position = Vector3(0.0, 0.0, 2.0)
	sl.spot_range = 10.0
	sl.spot_angle = 45.0
	sl.spot_attenuation = 0.5
	sl.light_color = Color.WHITE
	sl.light_energy = 3.0
	sl.visible = false
	vp_tog.add_child(sl)

	var img_d_on: Image = await ctx.read_viewport(vp_tog)
	var px_d_on := img_d_on.get_pixel(12, 12)
	ctx.expect_true(
		"dir_on",
		px_d_on.r > unlit.r + 0.35 and px_d_on.g > unlit.g + 0.35 and px_d_on.b > unlit.b + 0.35,
		ctx.fmt_color(px_d_on),
		"each channel > unlit + 0.35"
	)
	dl.visible = false
	var img_d_off: Image = await ctx.read_viewport(vp_tog)
	ctx.expect_pixel_rgb("dir_off", img_d_off, 12, 12, unlit)

	ol.visible = true
	var img_o_on: Image = await ctx.read_viewport(vp_tog)
	var px_o_on := img_o_on.get_pixel(12, 12)
	ctx.expect_true(
		"omni_on",
		px_o_on.r > unlit.r + 0.35 and px_o_on.g > unlit.g + 0.35 and px_o_on.b > unlit.b + 0.35,
		ctx.fmt_color(px_o_on),
		"each channel > unlit + 0.35"
	)
	ol.visible = false
	var img_o_off: Image = await ctx.read_viewport(vp_tog)
	ctx.expect_pixel_rgb("omni_off", img_o_off, 12, 12, unlit)

	sl.visible = true
	var img_s_on: Image = await ctx.read_viewport(vp_tog)
	var px_s_on := img_s_on.get_pixel(12, 12)
	ctx.expect_true(
		"spot_on",
		px_s_on.r > unlit.r + 0.35 and px_s_on.g > unlit.g + 0.35 and px_s_on.b > unlit.b + 0.35,
		ctx.fmt_color(px_s_on),
		"each channel > unlit + 0.35"
	)
	sl.visible = false
	var img_s_off: Image = await ctx.read_viewport(vp_tog)
	ctx.expect_pixel_rgb("spot_off", img_s_off, 12, 12, unlit)

	# 2. More omni lights than fit on one object (16 omni lights, > 8 per-mesh limit)
	# spread over 16 separate meshes in a 4x4 grid. Each light's range covers only its
	# own quad so every mesh pairs with 1 light while 16 lights are active in the frame.
	var grid := 4
	var spacing := 3.0
	var vp_many: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	ctx.add_world_env(vp_many, ctx.make_flat_env(Color.BLACK))
	vp_many.add_child(ctx.make_ortho_camera(float(grid) * spacing, 5.0))

	var palette: Array[Color] = [
		Color(1.0, 0.0, 0.0, 1.0),
		Color(0.0, 1.0, 0.0, 1.0),
		Color(0.0, 0.0, 1.0, 1.0),
		Color(1.0, 1.0, 0.0, 1.0),
	]
	var base_dark := Color(0.1, 0.1, 0.1, 1.0)
	for cy in range(grid):
		for cx in range(grid):
			var idx := cy * grid + cx
			var wx := (float(cx) - 1.5) * spacing
			var wy := (1.5 - float(cy)) * spacing
			var q: MeshInstance3D = ctx.make_quad_node(
				1.2, 1.2, _make_lit_receiver_mat(base_dark), Vector3(wx, wy, 0.0)
			)
			vp_many.add_child(q)

			var light := OmniLight3D.new()
			light.position = Vector3(wx, wy, 0.6)
			light.omni_range = 1.2
			light.omni_attenuation = 0.5
			light.light_color = palette[idx % palette.size()]
			light.light_energy = 4.0
			vp_many.add_child(light)

	var img_many: Image = await ctx.read_viewport(vp_many)
	var bad_cells := 0
	var first_bad := ""
	for cy in range(grid):
		for cx in range(grid):
			var idx := cy * grid + cx
			var px_x := cx * 16 + 8
			var px_y := cy * 16 + 8
			var got := img_many.get_pixel(px_x, px_y)
			var lc: Color = palette[idx % palette.size()]
			var tol: float = ctx.TOL_8BIT
			var ok_r: bool = (got.r > base_dark.r + 0.35) if lc.r > 0.5 else (absf(got.r - base_dark.r) <= tol)
			var ok_g: bool = (got.g > base_dark.g + 0.35) if lc.g > 0.5 else (absf(got.g - base_dark.g) <= tol)
			var ok_b: bool = (got.b > base_dark.b + 0.35) if lc.b > 0.5 else (absf(got.b - base_dark.b) <= tol)
			if not (ok_r and ok_g and ok_b):
				bad_cells += 1
				if first_bad.is_empty():
					first_bad = "cell %d got %s for light %s" % [idx, ctx.fmt_color(got), ctx.fmt_color(lc)]
	ctx.expect_true(
		"omni_16_across_16_meshes",
		bad_cells == 0,
		"%d failed (%s)" % [bad_cells, first_bad],
		"0 failed out of 16"
	)

	# One mesh lit by 8 omni lights, the Mobile limit per mesh. Each light reaches only its
	# own part of the mesh, so a wrong entry in the light list shows as a dark or wrong cell.
	var vp_one: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_world_env(vp_one, ctx.make_flat_env(Color.BLACK))
	vp_one.add_child(ctx.make_ortho_camera(2.0 * spacing, 5.0))
	vp_one.add_child(ctx.make_quad_node(4.0 * spacing, 2.0 * spacing, _make_lit_receiver_mat(base_dark)))
	for idx in range(8):
		var light := OmniLight3D.new()
		light.position = Vector3((float(idx % 4) - 1.5) * spacing, (0.5 - float(idx / 4)) * spacing, 0.6)
		light.omni_range = 1.2
		light.omni_attenuation = 0.5
		light.light_color = _light_colour(idx)
		light.light_energy = 4.0
		vp_one.add_child(light)

	var img_one: Image = await ctx.read_viewport(vp_one)
	for idx in range(8):
		var got := img_one.get_pixel((idx % 4) * 16 + 8, (idx / 4) * 16 + 8)
		var lc := _light_colour(idx)
		var ok := true
		for ch in range(3):
			ok = ok and (got[ch] > base_dark[ch] + 0.35 if lc[ch] > 0.5 else absf(got[ch] - base_dark[ch]) <= ctx.TOL_8BIT)
		ctx.expect_true(
			"omni_8_on_one_mesh_%d" % idx,
			ok,
			ctx.fmt_color(got),
			"lit by %s only" % ctx.fmt_color(lc)
		)

	# 3. Light cull masks.
	var vp_mask: SubViewport = ctx.make_viewport(Vector2i(32, 16))
	ctx.add_world_env(vp_mask, ctx.make_flat_env(Color.BLACK))
	var cam_m: Camera3D = ctx.make_ortho_camera(2.0, 5.0)
	cam_m.cull_mask = 3
	vp_mask.add_child(cam_m)

	var q_l1: MeshInstance3D = ctx.make_quad_node(1.6, 1.6, _make_lit_receiver_mat(unlit), Vector3(-1.0, 0.0, 0.0))
	q_l1.layers = 1
	vp_mask.add_child(q_l1)

	var q_l2: MeshInstance3D = ctx.make_quad_node(1.6, 1.6, _make_lit_receiver_mat(unlit), Vector3(1.0, 0.0, 0.0))
	q_l2.layers = 2
	vp_mask.add_child(q_l2)

	var mlight := DirectionalLight3D.new()
	mlight.light_color = Color.WHITE
	mlight.light_energy = 1.5
	mlight.light_cull_mask = 1
	vp_mask.add_child(mlight)

	var img_m1: Image = await ctx.read_viewport(vp_mask)
	var m1_left := img_m1.get_pixel(8, 8)
	ctx.expect_true(
		"light_mask1_layer1_lit",
		m1_left.r > unlit.r + 0.35 and m1_left.g > unlit.g + 0.35,
		ctx.fmt_color(m1_left),
		"each channel > unlit + 0.35"
	)
	ctx.expect_pixel_rgb("light_mask1_layer2_unlit", img_m1, 24, 8, unlit)

	mlight.light_cull_mask = 2
	var img_m2: Image = await ctx.read_viewport(vp_mask)
	ctx.expect_pixel_rgb("light_mask2_layer1_unlit", img_m2, 8, 8, unlit)
	var m2_right := img_m2.get_pixel(24, 8)
	ctx.expect_true(
		"light_mask2_layer2_lit",
		m2_right.r > unlit.r + 0.35 and m2_right.g > unlit.g + 0.35,
		ctx.fmt_color(m2_right),
		"each channel > unlit + 0.35"
	)

	# 4. Hard shadows for DirectionalLight3D, OmniLight3D, and SpotLight3D.
	var sd := _make_shadow_scene(ctx, unlit)
	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 1.5
	dlight.shadow_enabled = true
	dlight.shadow_blur = 0.0
	dlight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	sd["vp"].add_child(dlight)
	dlight.look_at_from_position(Vector3(0.0, 3.0, 3.0), Vector3.ZERO, Vector3.UP)

	var img_d: Image = await ctx.read_viewport(sd["vp"])
	ctx.expect_pixel_rgb("dir_shadow_inside", img_d, 10, 16, unlit)
	var dir_lit := img_d.get_pixel(54, 16)
	ctx.expect_true(
		"dir_shadow_outside_lit",
		dir_lit.r > unlit.r + 0.35 and dir_lit.g > unlit.g + 0.35 and dir_lit.b > unlit.b + 0.35,
		ctx.fmt_color(dir_lit),
		"each channel > unlit + 0.35"
	)

	var so := _make_shadow_scene(ctx, unlit)
	var olight := OmniLight3D.new()
	olight.position = Vector3(0.0, 3.0, 3.0)
	olight.omni_range = 20.0
	olight.omni_attenuation = 0.2
	olight.light_color = Color.WHITE
	olight.light_energy = 5.0
	olight.shadow_enabled = true
	olight.shadow_blur = 0.0
	so["vp"].add_child(olight)

	var img_o: Image = await ctx.read_viewport(so["vp"])
	ctx.expect_pixel_rgb("omni_shadow_inside", img_o, 10, 16, unlit)
	var omni_lit := img_o.get_pixel(54, 16)
	ctx.expect_true(
		"omni_shadow_outside_lit",
		omni_lit.r > unlit.r + 0.25 and omni_lit.g > unlit.g + 0.25 and omni_lit.b > unlit.b + 0.25,
		ctx.fmt_color(omni_lit),
		"each channel > unlit + 0.25"
	)

	var ss := _make_shadow_scene(ctx, unlit)
	var slight := SpotLight3D.new()
	slight.spot_range = 20.0
	slight.spot_angle = 60.0
	slight.spot_angle_attenuation = 0.2
	slight.spot_attenuation = 0.2
	slight.light_color = Color.WHITE
	slight.light_energy = 5.0
	slight.shadow_enabled = true
	slight.shadow_blur = 0.0
	ss["vp"].add_child(slight)
	slight.look_at_from_position(Vector3(0.0, 3.0, 3.0), Vector3.ZERO, Vector3.UP)

	var img_s: Image = await ctx.read_viewport(ss["vp"])
	ctx.expect_pixel_rgb("spot_shadow_inside", img_s, 10, 16, unlit)
	var spot_lit := img_s.get_pixel(54, 16)
	ctx.expect_true(
		"spot_shadow_outside_lit",
		spot_lit.r > unlit.r + 0.25 and spot_lit.g > unlit.g + 0.25 and spot_lit.b > unlit.b + 0.25,
		ctx.fmt_color(spot_lit),
		"each channel > unlit + 0.25"
	)
	return true


static func check_transparency_and_order(ctx) -> bool:
	# 1. blend_mix, blend_add, blend_sub, blend_mul in a linear HDR 2D viewport.
	# Using use_hdr_2d = true sets Mobile luminance_multiplier = 1.0 so multiplicative
	# blending computes src * dst directly without UNORM luminance scaling.
	var vp_b: SubViewport = ctx.make_viewport(Vector2i(128, 32), {"use_hdr_2d": true})
	ctx.add_world_env(vp_b, ctx.make_flat_env(Color.BLACK))
	vp_b.add_child(ctx.make_ortho_camera(2.0, 5.0))
	# Aspect 4:1, ortho_size=2 -> X in [-4, 4], 4 slots at x = -3, -1, +1, +3 (px = 16, 48, 80, 112).

	var dst := Color(0.4, 0.6, 0.5)
	var src := Color(0.2, 0.3, 0.4)
	var alpha := 0.5

	var bg_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(0.4, 0.6, 0.5); }
""")
	vp_b.add_child(ctx.make_quad_node(8.0, 2.0, bg_mat, Vector3(0.0, 0.0, -2.0)))

	var modes: Array[Dictionary] = [
		{
			"name": "blend_mix",
			"mode": "blend_mix",
			"exp": Color(
				src.r * alpha + dst.r * (1.0 - alpha),
				src.g * alpha + dst.g * (1.0 - alpha),
				src.b * alpha + dst.b * (1.0 - alpha)
			),
		},
		{
			"name": "blend_add",
			"mode": "blend_add",
			"exp": Color(src.r * alpha + dst.r, src.g * alpha + dst.g, src.b * alpha + dst.b),
		},
		{
			"name": "blend_sub",
			"mode": "blend_sub",
			"exp": Color(dst.r - src.r * alpha, dst.g - src.g * alpha, dst.b - src.b * alpha),
		},
		{
			"name": "blend_mul",
			"mode": "blend_mul",
			"exp": Color(src.r * dst.r, src.g * dst.g, src.b * dst.b),
		},
	]
	for i in range(modes.size()):
		var mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled, %s;
void fragment() {
	ALBEDO = vec3(0.2, 0.3, 0.4);
	ALPHA = 0.5;
}
""" % modes[i]["mode"])
		vp_b.add_child(ctx.make_quad_node(1.6, 1.6, mat, Vector3(-3.0 + float(i) * 2.0, 0.0, -1.0)))

	var img_b: Image = await ctx.read_viewport(vp_b)
	for i in range(modes.size()):
		ctx.expect_pixel_rgb(modes[i]["name"], img_b, i * 32 + 16, 16, modes[i]["exp"], ctx.TOL_HDR)

	# 2. render_priority and alpha scissor in an 8-bit viewport.
	var bg_ord := Color(0.1, 0.15, 0.2, 1.0)
	var vp_o: SubViewport = ctx.make_viewport(Vector2i(64, 32), {"use_hdr_2d": false})
	ctx.add_world_env(vp_o, ctx.make_flat_env(bg_ord))
	vp_o.add_child(ctx.make_ortho_camera(2.0, 5.0))
	# Aspect 2:1 -> X in [-2, 2]. Left half (x=-1, px=16): render_priority; right half (x=+1, px=48): alpha scissor.

	# render_priority: two coplanar/depth-disabled transparent quads at different Z;
	# higher render_priority draws after lower even though it is farther from camera.
	var col_low := Color(0.9, 0.15, 0.15, 1.0)
	var col_high := Color(0.15, 0.85, 0.3, 1.0)
	var mat_low := StandardMaterial3D.new()
	mat_low.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_low.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	mat_low.no_depth_test = true
	mat_low.albedo_color = col_low
	mat_low.render_priority = 1
	mat_low.cull_mode = BaseMaterial3D.CULL_DISABLED

	var mat_high := StandardMaterial3D.new()
	mat_high.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_high.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	mat_high.no_depth_test = true
	mat_high.albedo_color = col_high
	mat_high.render_priority = 2
	mat_high.cull_mode = BaseMaterial3D.CULL_DISABLED

	# Closer quad has lower priority; farther quad has higher priority -> higher priority wins.
	vp_o.add_child(ctx.make_quad_node(1.6, 1.6, mat_low, Vector3(-1.0, 0.0, 0.0)))
	vp_o.add_child(ctx.make_quad_node(1.6, 1.6, mat_high, Vector3(-1.0, 0.0, -1.0)))

	# Alpha scissor: quad with left-half alpha 0.2 (< threshold 0.5 -> discarded, shows background)
	# and right-half alpha 0.8 (>= threshold 0.5 -> kept opaque, shows albedo color).
	var col_sc := Color(0.85, 0.65, 0.15, 1.0)
	var sc_img := Image.create(8, 8, false, Image.FORMAT_RGBA8)
	sc_img.fill_rect(Rect2i(0, 0, 4, 8), Color(col_sc.r, col_sc.g, col_sc.b, 0.2))
	sc_img.fill_rect(Rect2i(4, 0, 4, 8), Color(col_sc.r, col_sc.g, col_sc.b, 0.8))
	var mat_sc := StandardMaterial3D.new()
	mat_sc.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_sc.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA_SCISSOR
	mat_sc.alpha_scissor_threshold = 0.5
	mat_sc.albedo_texture = ImageTexture.create_from_image(sc_img)
	mat_sc.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	mat_sc.cull_mode = BaseMaterial3D.CULL_DISABLED
	vp_o.add_child(ctx.make_quad_node(1.6, 1.6, mat_sc, Vector3(1.0, 0.0, 0.0)))

	var img_o: Image = await ctx.read_viewport(vp_o)
	ctx.expect_pixel_rgb("render_priority_higher_on_top", img_o, 16, 16, col_high)
	# Quad at x=+1.0, width 1.6 spans world X in [0.2, 1.8] -> px in [35, 61];
	# left half around px=42 (discarded), right half around px=54 (kept).
	ctx.expect_pixel_rgb("alpha_scissor_discarded", img_o, 42, 16, bg_ord)
	ctx.expect_pixel_rgb("alpha_scissor_kept", img_o, 54, 16, col_sc)
	return true
