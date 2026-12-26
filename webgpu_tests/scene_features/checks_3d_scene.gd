extends RefCounted
## 3D lights & shadows, environment, decals & fog, and occlusion & visibility checks.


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


static func _make_shadow_scene(ctx, unlit_col: Color, blocker_transparent: bool = false) -> Dictionary:
	# Horizontal floor receiver at y = 0, ortho camera looking straight down from y = 4.
	# Ortho view sees X in [-2, 2], Z in [-1, 1] on a 64x32 viewport.
	# Lights shine diagonally from (0, 3, 3) toward (0, 0, 0). Blocker sits at (-1.8, 1.5, 1.8)
	# (Z in [1.1, 2.5], outside camera's Z in [-1, 1] frustum), casting a hard shadow over the
	# left half of the visible floor while leaving the right half completely lit.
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
	if blocker_transparent:
		bmat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
		bmat.albedo_color = Color(1.0, 1.0, 1.0, 0.4)
	else:
		bmat.albedo_color = Color(0.5, 0.5, 0.5, 1.0)
	blocker.material_override = bmat
	vp.add_child(blocker)

	return {"vp": vp, "cam": cam, "receiver": receiver, "blocker": blocker}


static func check_lights_and_shadows(ctx) -> bool:
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	RenderingServer.positional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)

	var unlit := Color(0.2, 0.15, 0.25, 1.0)
	# Shadowed sample at left (x=10, y=16 -> world X ~ -1.34), lit sample at right (x=54, y=16 -> world X ~ +1.34).

	# 1. DirectionalLight3D with hard shadow.
	var sd := _make_shadow_scene(ctx, unlit, false)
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

	# 2. OmniLight3D with hard shadow.
	var so := _make_shadow_scene(ctx, unlit, false)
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

	# 3. SpotLight3D with hard shadow.
	var ss := _make_shadow_scene(ctx, unlit, false)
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

	# 4. Layers and light masks.
	var vp_mask: SubViewport = ctx.make_viewport(Vector2i(32, 16))
	ctx.add_world_env(vp_mask, ctx.make_flat_env(Color.BLACK))
	var cam_m: Camera3D = ctx.make_ortho_camera(2.0, 5.0)
	cam_m.cull_mask = 3
	vp_mask.add_child(cam_m)

	var q_lit := MeshInstance3D.new()
	q_lit.mesh = ctx.make_quad_mesh(1.6, 1.6)
	q_lit.position = Vector3(-1.0, 0.0, 0.0)
	q_lit.layers = 1
	q_lit.material_override = _make_lit_receiver_mat(unlit)
	vp_mask.add_child(q_lit)

	var q_unlit := MeshInstance3D.new()
	q_unlit.mesh = ctx.make_quad_mesh(1.6, 1.6)
	q_unlit.position = Vector3(1.0, 0.0, 0.0)
	q_unlit.layers = 2
	q_unlit.material_override = _make_lit_receiver_mat(unlit)
	vp_mask.add_child(q_unlit)

	var mlight := DirectionalLight3D.new()
	mlight.light_color = Color.WHITE
	mlight.light_energy = 1.5
	mlight.light_cull_mask = 1
	vp_mask.add_child(mlight)

	var img_m: Image = await ctx.read_viewport(vp_mask)
	var m_left := img_m.get_pixel(8, 8)
	ctx.expect_true(
		"light_mask_layer1_lit",
		m_left.r > unlit.r + 0.35 and m_left.g > unlit.g + 0.35,
		ctx.fmt_color(m_left),
		"each channel > unlit + 0.35"
	)
	ctx.expect_pixel_rgb("light_mask_layer2_unlit", img_m, 24, 8, unlit)

	# 5. Shadow of a transparent object is absent.
	var st := _make_shadow_scene(ctx, unlit, true)
	var tlight := DirectionalLight3D.new()
	tlight.light_color = Color.WHITE
	tlight.light_energy = 1.5
	tlight.shadow_enabled = true
	tlight.shadow_blur = 0.0
	tlight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	st["vp"].add_child(tlight)
	tlight.look_at_from_position(Vector3(0.0, 3.0, 3.0), Vector3.ZERO, Vector3.UP)

	var img_t: Image = await ctx.read_viewport(st["vp"])
	var under_trans := img_t.get_pixel(10, 16)
	var clear_side := img_t.get_pixel(54, 16)
	ctx.expect_color_rgb("transparent_casts_no_shadow", under_trans, clear_side)
	ctx.expect_true(
		"transparent_area_is_lit",
		under_trans.r > unlit.r + 0.35,
		ctx.fmt_color(under_trans),
		"red > unlit.r + 0.35"
	)
	return true


static func check_environment(ctx) -> bool:
	# 1. Background colour.
	var bg_col := Color(0.25, 0.55, 0.8, 1.0)
	var vp_bg: SubViewport = ctx.make_viewport(Vector2i(16, 16))
	ctx.add_world_env(vp_bg, ctx.make_flat_env(bg_col))
	vp_bg.add_child(ctx.make_ortho_camera(2.0, 5.0))
	var img_bg: Image = await ctx.read_viewport(vp_bg)
	ctx.expect_pixel_rgb("background_color", img_bg, 8, 8, bg_col)

	# 2. Ambient colour on a white diffuse plane with metallic_specular = 0.
	var amb_col := Color(0.35, 0.65, 0.25, 1.0)
	var vp_amb: SubViewport = ctx.make_viewport(Vector2i(16, 16))
	var env_amb: Environment = ctx.make_flat_env(Color.BLACK)
	env_amb.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env_amb.ambient_light_color = amb_col
	env_amb.ambient_light_energy = 1.0
	ctx.add_world_env(vp_amb, env_amb)
	vp_amb.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var amb_quad := MeshInstance3D.new()
	amb_quad.mesh = ctx.make_quad_mesh(4.0, 4.0)
	var amb_mat := StandardMaterial3D.new()
	amb_mat.albedo_color = Color.WHITE
	amb_mat.roughness = 1.0
	amb_mat.metallic = 0.0
	amb_mat.metallic_specular = 0.0
	amb_mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	amb_quad.material_override = amb_mat
	vp_amb.add_child(amb_quad)

	var img_amb: Image = await ctx.read_viewport(vp_amb)
	ctx.expect_pixel_rgb("ambient_color", img_amb, 8, 8, amb_col)

	# 3. Exposure and each tonemapper on 4 constant linear intensities.
	var linear_vals: Array[float] = [0.08, 0.35, 1.2, 4.0]
	var vp_tm: SubViewport = ctx.make_viewport(Vector2i(64, 16))
	var env_tm: Environment = ctx.make_flat_env(Color.BLACK)
	ctx.add_world_env(vp_tm, env_tm)
	vp_tm.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var sh_val := Shader.new()
	sh_val.code = """
shader_type spatial;
render_mode unshaded, cull_disabled;
uniform vec3 lin_col;
void fragment() { ALBEDO = lin_col; }
"""
	for i in range(4):
		var q := MeshInstance3D.new()
		q.mesh = ctx.make_quad_mesh(1.8, 1.8)
		q.position = Vector3(-3.0 + float(i) * 2.0, 0.0, 0.0)
		var mat := ShaderMaterial.new()
		mat.shader = sh_val
		var v := linear_vals[i]
		mat.set_shader_parameter("lin_col", Vector3(v, v, v))
		q.material_override = mat
		vp_tm.add_child(q)

	# Linear tonemapper exact check at exposure 1.0 and 0.5.
	for exp_val in [1.0, 0.5]:
		env_tm.tonemap_mode = Environment.TONE_MAPPER_LINEAR
		env_tm.tonemap_exposure = exp_val
		var img_lin: Image = await ctx.read_viewport(vp_tm)
		for i in range(4):
			var expected_srgb := float(ctx.linear_channel_to_srgb(linear_vals[i] * exp_val))
			ctx.expect_pixel_rgb(
				"tonemap_linear_exp%.1f_v%d" % [exp_val, i],
				img_lin,
				8 + i * 16,
				8,
				Color(expected_srgb, expected_srgb, expected_srgb)
			)

	# Non-linear tonemappers: verify strict monotonic order, valid range, and exposure response.
	env_tm.tonemap_white = 6.0
	var tonemappers: Array[Dictionary] = [
		{"name": "reinhardt", "mode": Environment.TONE_MAPPER_REINHARDT},
		{"name": "filmic", "mode": Environment.TONE_MAPPER_FILMIC},
		{"name": "aces", "mode": Environment.TONE_MAPPER_ACES},
		{"name": "agx", "mode": Environment.TONE_MAPPER_AGX},
	]
	for tm in tonemappers:
		env_tm.tonemap_mode = tm["mode"]
		env_tm.tonemap_exposure = 1.0
		var img_t1: Image = await ctx.read_viewport(vp_tm)
		var outs: Array[float] = []
		for i in range(4):
			outs.append(img_t1.get_pixel(8 + i * 16, 8).r)
		ctx.expect_true(
			"tonemap_%s_order" % tm["name"],
			outs[0] > 0.0 and outs[0] < outs[1] and outs[1] < outs[2] and outs[2] < outs[3] and outs[3] <= 1.0,
			"[%.3f, %.3f, %.3f, %.3f]" % [outs[0], outs[1], outs[2], outs[3]],
			"0 < v0 < v1 < v2 < v3 <= 1"
		)

		env_tm.tonemap_exposure = 2.0
		var img_t2: Image = await ctx.read_viewport(vp_tm)
		var mid_hi := img_t2.get_pixel(8 + 16, 8).r
		ctx.expect_true(
			"tonemap_%s_exposure" % tm["name"],
			mid_hi > outs[1] + 0.05,
			"%.4f (at exp 1.0: %.4f)" % [mid_hi, outs[1]],
			"> %.4f" % (outs[1] + 0.05)
		)

	# 4. Brightness, contrast, saturation, and 1D gradient colour correction.
	var base_srgb := Color(0.6, 0.4, 0.2, 1.0)
	var vp_adj: SubViewport = ctx.make_viewport(Vector2i(16, 16))
	var env_adj: Environment = ctx.make_flat_env(base_srgb)
	env_adj.adjustment_enabled = true
	ctx.add_world_env(vp_adj, env_adj)
	vp_adj.add_child(ctx.make_ortho_camera(2.0, 5.0))

	# Brightness 1.5 applies sRGB-to-linear transfer to the brightness parameter and
	# multiplies linear color before sRGB conversion.
	env_adj.adjustment_brightness = 1.5
	env_adj.adjustment_contrast = 1.0
	env_adj.adjustment_saturation = 1.0
	env_adj.adjustment_color_correction = null
	var img_br: Image = await ctx.read_viewport(vp_adj)
	var base_lin: Color = ctx.color_srgb_to_linear(base_srgb)
	var br_scale: float = ctx.srgb_channel_to_linear(1.5)
	var exp_br: Color = ctx.color_linear_to_srgb(
		Color(base_lin.r * br_scale, base_lin.g * br_scale, base_lin.b * br_scale, 1.0)
	)
	ctx.expect_pixel_rgb("adjustment_brightness", img_br, 8, 8, exp_br)

	# Contrast 2.0 applies mix(0.5, srgb, 2.0) in sRGB space.
	env_adj.adjustment_brightness = 1.0
	env_adj.adjustment_contrast = 2.0
	env_adj.adjustment_saturation = 1.0
	var img_ct: Image = await ctx.read_viewport(vp_adj)
	var exp_ct := Color(
		clampf(lerpf(0.5, base_srgb.r, 2.0), 0.0, 1.0),
		clampf(lerpf(0.5, base_srgb.g, 2.0), 0.0, 1.0),
		clampf(lerpf(0.5, base_srgb.b, 2.0), 0.0, 1.0),
		1.0
	)
	ctx.expect_pixel_rgb("adjustment_contrast", img_ct, 8, 8, exp_ct)

	# Saturation 0.0 averages sRGB channels equally: (r + g + b) / 3.
	env_adj.adjustment_brightness = 1.0
	env_adj.adjustment_contrast = 1.0
	env_adj.adjustment_saturation = 0.0
	var img_sat: Image = await ctx.read_viewport(vp_adj)
	var avg := (base_srgb.r + base_srgb.g + base_srgb.b) / 3.0
	ctx.expect_pixel_rgb("adjustment_saturation_0", img_sat, 8, 8, Color(avg, avg, avg, 1.0))

	# 1D gradient colour correction: linear inversion gradient (1 -> 0).
	env_adj.adjustment_brightness = 1.0
	env_adj.adjustment_contrast = 1.0
	env_adj.adjustment_saturation = 1.0
	var grad := Gradient.new()
	grad.set_offset(0, 0.0)
	grad.set_color(0, Color(1.0, 1.0, 1.0, 1.0))
	grad.set_offset(1, 1.0)
	grad.set_color(1, Color(0.0, 0.0, 0.0, 1.0))
	var grad_tex := GradientTexture1D.new()
	grad_tex.gradient = grad
	grad_tex.width = 256
	env_adj.adjustment_color_correction = grad_tex

	var img_cc: Image = await ctx.read_viewport(vp_adj)
	var exp_cc := Color(1.0 - base_srgb.r, 1.0 - base_srgb.g, 1.0 - base_srgb.b, 1.0)
	ctx.expect_pixel_rgb("adjustment_color_correction_1d", img_cc, 8, 8, exp_cc)
	return true


static func check_decals_and_fog(ctx) -> bool:
	# 1. Unshadowed Decal with a constant albedo on a plane (pure white ambient lighting).
	var plane_col := Color(0.2, 0.25, 0.8, 1.0)
	var decal_col := Color(0.9, 0.25, 0.15, 1.0)

	var vp_dec: SubViewport = ctx.make_viewport(Vector2i(48, 24))
	var env_dec: Environment = ctx.make_flat_env(Color.BLACK)
	env_dec.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env_dec.ambient_light_color = Color.WHITE
	env_dec.ambient_light_energy = 1.0
	ctx.add_world_env(vp_dec, env_dec)

	var cam_dec := Camera3D.new()
	cam_dec.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_dec.size = 2.0
	cam_dec.near = 0.1
	cam_dec.far = 50.0
	cam_dec.position = Vector3(0.0, 4.0, 0.0)
	cam_dec.rotation_degrees = Vector3(-90.0, 0.0, 0.0)
	cam_dec.current = true
	vp_dec.add_child(cam_dec)

	var floor_mi := MeshInstance3D.new()
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(8.0, 8.0)
	floor_mi.mesh = floor_mesh
	var floor_mat := StandardMaterial3D.new()
	floor_mat.albedo_color = plane_col
	floor_mat.roughness = 1.0
	floor_mat.metallic = 0.0
	floor_mat.metallic_specular = 0.0
	floor_mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	floor_mi.material_override = floor_mat
	vp_dec.add_child(floor_mi)

	var decal := Decal.new()
	decal.position = Vector3(-1.0, 0.0, 0.0)
	decal.size = Vector3(1.6, 1.0, 1.6)
	decal.texture_albedo = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, decal_col)
	)
	decal.upper_fade = 0.0001
	decal.lower_fade = 0.0001
	decal.normal_fade = 0.0
	decal.albedo_mix = 1.0
	vp_dec.add_child(decal)

	var img_dec: Image = await ctx.read_viewport(vp_dec)
	# Viewport 48x24, ortho_size=2 -> X in [-2, 2]. x=12 is world X=-1.0 (inside decal), x=36 is X=+1.0 (outside).
	ctx.expect_pixel_rgb("decal_inside", img_dec, 12, 12, decal_col)
	ctx.expect_pixel_rgb("decal_outside", img_dec, 36, 12, plane_col)

	# 2. Depth fog with a known curve at two distances.
	var fog_col := Color(0.8, 0.9, 1.0, 1.0)
	var obj_col := Color(0.85, 0.2, 0.15, 1.0)
	var fog_begin := 2.0
	var fog_end := 10.0
	var fog_curve := 1.5
	var d1 := 4.0
	var d2 := 8.0

	var vp_fog: SubViewport = ctx.make_viewport(Vector2i(48, 24))
	var env_fog: Environment = ctx.make_flat_env(Color.BLACK)
	env_fog.fog_enabled = true
	env_fog.fog_mode = Environment.FOG_MODE_DEPTH
	env_fog.fog_light_color = fog_col
	env_fog.fog_light_energy = 1.0
	env_fog.fog_density = 1.0
	env_fog.fog_depth_begin = fog_begin
	env_fog.fog_depth_end = fog_end
	env_fog.fog_depth_curve = fog_curve
	env_fog.fog_aerial_perspective = 0.0
	env_fog.fog_sky_affect = 0.0
	ctx.add_world_env(vp_fog, env_fog)

	var cam_fog := Camera3D.new()
	cam_fog.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_fog.size = 2.0
	cam_fog.near = 0.1
	cam_fog.far = 50.0
	cam_fog.position = Vector3(0.0, 0.0, 0.0)
	cam_fog.current = true
	vp_fog.add_child(cam_fog)

	# Two quads at z = -d1 and z = -d2; sample their centers at x = -1.0 (px=12) and x = +1.0 (px=36).
	# Note: Forward+ depth fog uses length(vertex) in view space: sqrt(x^2 + y^2 + z^2).
	var q1 := MeshInstance3D.new()
	q1.mesh = ctx.make_quad_mesh(1.6, 1.6)
	q1.position = Vector3(-1.0, 0.0, -d1)
	q1.material_override = ctx.make_unshaded_mat(obj_col)
	vp_fog.add_child(q1)

	var q2 := MeshInstance3D.new()
	q2.mesh = ctx.make_quad_mesh(1.6, 1.6)
	q2.position = Vector3(1.0, 0.0, -d2)
	q2.material_override = ctx.make_unshaded_mat(obj_col)
	vp_fog.add_child(q2)

	var img_fog: Image = await ctx.read_viewport(vp_fog)
	var obj_lin: Color = ctx.color_srgb_to_linear(obj_col)
	var fog_lin: Color = ctx.color_srgb_to_linear(fog_col)

	var compute_fog := func(view_pos: Vector3) -> Color:
		var dist := view_pos.length()
		var fog_z := smoothstep(fog_begin, fog_end, dist)
		var amount := pow(fog_z, fog_curve) * 1.0
		var mixed := Color(
			lerpf(obj_lin.r, fog_lin.r, amount),
			lerpf(obj_lin.g, fog_lin.g, amount),
			lerpf(obj_lin.b, fog_lin.b, amount),
			1.0
		)
		return ctx.color_linear_to_srgb(mixed)

	# Pixel (12, 12) on 48x24 ortho size=2 has world X = -2 + 12.5/48*4 = -0.9583, Y = 1 - 12.5/24*2 = -0.0417.
	var exp_f1: Color = compute_fog.call(Vector3(-0.9583, -0.0417, -d1))
	var exp_f2: Color = compute_fog.call(Vector3(1.0417, -0.0417, -d2))
	ctx.expect_pixel_rgb("depth_fog_near", img_fog, 12, 12, exp_f1)
	ctx.expect_pixel_rgb("depth_fog_far", img_fog, 36, 12, exp_f2)
	return true


static func check_occlusion_and_visibility(ctx) -> bool:
	var bg := Color(0.05, 0.05, 0.1, 1.0)

	# 1. visibility_range begin and end.
	var col_vis := Color(0.85, 0.25, 0.2, 1.0)
	var vp_vis: SubViewport = ctx.make_viewport(Vector2i(24, 24))
	ctx.add_world_env(vp_vis, ctx.make_flat_env(bg))
	var cam_vis: Camera3D = ctx.make_ortho_camera(2.0, 2.0)
	vp_vis.add_child(cam_vis)

	var mi_vis := MeshInstance3D.new()
	mi_vis.mesh = ctx.make_quad_mesh(1.6, 1.6)
	mi_vis.position = Vector3(0.0, 0.0, 0.0)
	mi_vis.visibility_range_begin = 4.0
	mi_vis.visibility_range_end = 8.0
	mi_vis.visibility_range_begin_margin = 0.0
	mi_vis.visibility_range_end_margin = 0.0
	mi_vis.visibility_range_fade_mode = GeometryInstance3D.VISIBILITY_RANGE_FADE_DISABLED
	mi_vis.material_override = ctx.make_unshaded_mat(col_vis)
	vp_vis.add_child(mi_vis)

	# d = 2.0 (< begin) -> hidden.
	var img_v_near: Image = await ctx.read_viewport(vp_vis)
	ctx.expect_pixel_rgb("visibility_range_below_begin", img_v_near, 12, 12, bg)

	# d = 6.0 (between begin and end) -> visible.
	cam_vis.position = Vector3(0.0, 0.0, 6.0)
	var img_v_mid: Image = await ctx.read_viewport(vp_vis)
	ctx.expect_pixel_rgb("visibility_range_in_range", img_v_mid, 12, 12, col_vis)

	# d = 10.0 (> end) -> hidden.
	cam_vis.position = Vector3(0.0, 0.0, 10.0)
	var img_v_far: Image = await ctx.read_viewport(vp_vis)
	ctx.expect_pixel_rgb("visibility_range_above_end", img_v_far, 12, 12, bg)

	# 2. OccluderInstance3D hides an object only when enabled.
	var col_occ := Color(0.2, 0.85, 0.35, 1.0)
	var vp_occ: SubViewport = ctx.make_viewport(
		Vector2i(128, 128), {"use_occlusion_culling": true}
	)
	ctx.add_world_env(vp_occ, ctx.make_flat_env(bg))

	var cam_occ := Camera3D.new()
	cam_occ.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam_occ.fov = 60.0
	cam_occ.near = 0.1
	cam_occ.far = 50.0
	cam_occ.position = Vector3(0.0, 0.0, 0.0)
	cam_occ.current = true
	vp_occ.add_child(cam_occ)

	var target := MeshInstance3D.new()
	target.mesh = ctx.make_quad_mesh(1.0, 1.0)
	target.position = Vector3(0.0, 0.0, -5.0)
	target.material_override = ctx.make_unshaded_mat(col_occ)
	vp_occ.add_child(target)

	var occ := OccluderInstance3D.new()
	var box_occ := BoxOccluder3D.new()
	box_occ.size = Vector3(6.0, 6.0, 0.5)
	occ.occluder = box_occ
	occ.position = Vector3(0.0, 0.0, -2.0)
	vp_occ.add_child(occ)

	# Occluder enabled + viewport occlusion culling enabled -> target is culled.
	# Embree commits occluder geometry on a background thread; give it time to swap.
	await ctx.wait_frames(ctx.SETTLE_FRAMES)
	await ctx.get_tree().create_timer(0.15).timeout
	var img_occ_on: Image = await ctx.read_viewport(vp_occ)
	# Web templates are built without the raycast module, so nothing is culled there.
	if not OS.has_feature("web"):
		ctx.expect_pixel_rgb("occluder_enabled_hides_target", img_occ_on, 64, 64, bg)
	else:
		ctx.skip_part("occluder hides its target", "web templates have no raycast module")

	# Occluder hidden -> target is visible.
	occ.visible = false
	await ctx.wait_frames(ctx.SETTLE_FRAMES)
	await ctx.get_tree().create_timer(0.15).timeout
	var img_occ_hid: Image = await ctx.read_viewport(vp_occ)
	ctx.expect_pixel_rgb("occluder_hidden_shows_target", img_occ_hid, 64, 64, col_occ)

	# Occluder visible again, but viewport occlusion culling disabled -> target is visible.
	occ.visible = true
	vp_occ.use_occlusion_culling = false
	var img_occ_off: Image = await ctx.read_viewport(vp_occ)
	ctx.expect_pixel_rgb("occlusion_culling_disabled_shows_target", img_occ_off, 64, 64, col_occ)

	# 3. Camera cull masks.
	var vp_cm: SubViewport = ctx.make_viewport(Vector2i(48, 16))
	ctx.add_world_env(vp_cm, ctx.make_flat_env(bg))
	var cam_cm: Camera3D = ctx.make_ortho_camera(2.0, 5.0)
	cam_cm.cull_mask = 1 | 4
	vp_cm.add_child(cam_cm)

	var layer_cols: Array[Color] = [
		Color(0.9, 0.2, 0.2, 1.0),
		Color(0.2, 0.9, 0.2, 1.0),
		Color(0.2, 0.3, 0.95, 1.0),
	]
	for i in range(3):
		var mi := MeshInstance3D.new()
		mi.mesh = ctx.make_quad_mesh(1.6, 1.6)
		mi.position = Vector3(-2.0 + float(i) * 2.0, 0.0, 0.0)
		mi.layers = 1 << i
		mi.material_override = ctx.make_unshaded_mat(layer_cols[i])
		vp_cm.add_child(mi)

	var img_cm1: Image = await ctx.read_viewport(vp_cm)
	ctx.expect_pixel_rgb("cull_mask_1_4_layer1", img_cm1, 8, 8, layer_cols[0])
	ctx.expect_pixel_rgb("cull_mask_1_4_layer2_hidden", img_cm1, 24, 8, bg)
	ctx.expect_pixel_rgb("cull_mask_1_4_layer4", img_cm1, 40, 8, layer_cols[2])

	cam_cm.cull_mask = 2
	var img_cm2: Image = await ctx.read_viewport(vp_cm)
	ctx.expect_pixel_rgb("cull_mask_2_layer1_hidden", img_cm2, 8, 8, bg)
	ctx.expect_pixel_rgb("cull_mask_2_layer2", img_cm2, 24, 8, layer_cols[1])
	ctx.expect_pixel_rgb("cull_mask_2_layer4_hidden", img_cm2, 40, 8, bg)
	return true
