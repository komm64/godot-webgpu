extends RefCounted
## Checks for screen/depth texture subpass breaks, MSAA & 3D scaling, and environment.


static func _run_screen_and_depth_case(ctx, label: String, msaa: Viewport.MSAA) -> bool:
	# Perspective camera looking down -Z (near=0.5, far=20.0).
	# Two opaque quads at Z=-4 (left) and Z=-8 (right), plus a fullscreen transparent
	# quad sampling hint_screen_texture and hint_depth_texture, which forces a copy and
	# breaks the Mobile subpass chain.
	var vp: SubViewport = ctx.make_viewport(
		Vector2i(64, 48), {"use_hdr_2d": false, "msaa_3d": msaa}
	)
	ctx.add_world_env(vp, ctx.make_flat_env(Color.BLACK))
	vp.add_child(ctx.make_perspective_camera(60.0, 0.5, 20.0))

	var left_lin := Color(0.2, 0.6, 0.8)
	var right_lin := Color(0.7, 0.3, 0.1)

	var left_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(0.2, 0.6, 0.8); }
""")
	var right_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(0.7, 0.3, 0.1); }
""")
	vp.add_child(ctx.make_quad_node(8.0, 12.0, left_mat, Vector3(-4.0, 0.0, -4.0)))
	vp.add_child(ctx.make_quad_node(14.0, 20.0, right_mat, Vector3(7.0, 0.0, -8.0)))

	var post_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled, depth_test_disabled, depth_draw_never;
uniform sampler2D screen_tex : hint_screen_texture, filter_nearest;
uniform sampler2D depth_tex : hint_depth_texture, filter_nearest;
void fragment() {
	ALPHA = 1.0;
	if (SCREEN_UV.y < 0.3333) {
		ALBEDO = texture(screen_tex, SCREEN_UV).brg;
	} else if (SCREEN_UV.y < 0.6667) {
		float d = texture(depth_tex, SCREEN_UV).x;
		ALBEDO = vec3(d, d, d);
	} else {
		float d = texture(depth_tex, SCREEN_UV).x;
		vec4 view = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, d, 1.0);
		view.xyz /= view.w;
		float dist = -view.z;
		ALBEDO = vec3(dist / 10.0, 0.0, 0.0);
	}
}
""")
	vp.add_child(ctx.make_quad_node(4.0, 4.0, post_mat, Vector3(0.0, 0.0, -1.0)))

	var img: Image = await ctx.read_viewport(vp)

	# Top band (y=8): hint_screen_texture swizzled .brg -> linear to sRGB.
	var exp_scr_l: Color = ctx.color_linear_to_srgb(Color(left_lin.b, left_lin.r, left_lin.g))
	var exp_scr_r: Color = ctx.color_linear_to_srgb(Color(right_lin.b, right_lin.r, right_lin.g))
	ctx.expect_pixel_rgb("%s_screen_left" % label, img, 16, 8, exp_scr_l)
	ctx.expect_pixel_rgb("%s_screen_right" % label, img, 48, 8, exp_scr_r)

	# Middle band (y=24): reversed depth (near=0.5, far=20.0).
	var near := 0.5
	var far := 20.0
	var d_left := near * (far - 4.0) / (4.0 * (far - near))
	var d_right := near * (far - 8.0) / (8.0 * (far - near))
	var s_left: float = ctx.linear_channel_to_srgb(d_left)
	var s_right: float = ctx.linear_channel_to_srgb(d_right)
	var got_l := img.get_pixel(16, 24).r
	var got_r := img.get_pixel(48, 24).r
	ctx.expect_true(
		"%s_depth_order" % label,
		got_l > got_r + 0.1,
		"left=%.4f right=%.4f" % [got_l, got_r],
		"left > right + 0.1"
	)
	ctx.expect_pixel_rgb("%s_depth_left" % label, img, 16, 24, Color(s_left, s_left, s_left))
	ctx.expect_pixel_rgb("%s_depth_right" % label, img, 48, 24, Color(s_right, s_right, s_right))

	# Bottom band (y=40): reconstructed linear view distance / 10.0 -> 0.4 left, 0.8 right.
	var exp_lin_l := Color(ctx.linear_channel_to_srgb(0.4), 0.0, 0.0)
	var exp_lin_r := Color(ctx.linear_channel_to_srgb(0.8), 0.0, 0.0)
	ctx.expect_pixel_rgb("%s_recon_left" % label, img, 16, 40, exp_lin_l)
	ctx.expect_pixel_rgb("%s_recon_right" % label, img, 48, 40, exp_lin_r)
	return true


static func check_screen_and_depth(ctx) -> bool:
	if not await _run_screen_and_depth_case(ctx, "no_msaa", Viewport.MSAA_DISABLED):
		return false
	if not await _run_screen_and_depth_case(ctx, "msaa_4x", Viewport.MSAA_4X):
		return false
	return true


static func _make_diag_triangle_mesh() -> ArrayMesh:
	# Bottom-right half of [-1, 1]^2 bounded by y = x.
	# On a 32x32 ortho_size=2 viewport, y = x passes diagonally through pixel (16, 15)
	# with fx + fy = 1.0, separating both standard 2x MSAA sample positions (0.25, 0.25)
	# and (0.75, 0.75) as well as 4x MSAA sample positions evenly across the edge.
	var tri := ArrayMesh.new()
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = PackedVector3Array([
		Vector3(-1.0, -1.0, 0.0),
		Vector3(1.0, -1.0, 0.0),
		Vector3(1.0, 1.0, 0.0),
	])
	tri.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
	return tri


# Number of distinct values between black and white: 1 with 2 samples, 3 with 4.
static func _count_grey_levels(img: Image) -> int:
	var levels := {}
	for y in range(img.get_height()):
		for x in range(img.get_width()):
			var v := img.get_pixel(x, y).r
			if v > 0.05 and v < 0.95:
				levels[roundi(v * 20.0)] = true
	return levels.size()


static func check_msaa_and_scaling(ctx) -> bool:
	# 1. 2x MSAA 3D.
	var vp2x: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"msaa_3d": Viewport.MSAA_2X})
	ctx.add_world_env(vp2x, ctx.make_flat_env(Color.BLACK))
	vp2x.add_child(ctx.make_ortho_camera(2.0, 5.0))
	var mi2x := MeshInstance3D.new()
	mi2x.mesh = _make_diag_triangle_mesh()
	mi2x.material_override = ctx.make_unshaded_mat(Color.WHITE)
	vp2x.add_child(mi2x)

	var img2x: Image = await ctx.read_viewport(vp2x)
	ctx.expect_pixel_rgb("msaa2x_interior", img2x, 24, 24, Color.WHITE)
	ctx.expect_pixel_rgb("msaa2x_exterior", img2x, 6, 6, Color.BLACK)
	var edge2x := img2x.get_pixel(16, 15)
	ctx.expect_true(
		"msaa2x_edge",
		edge2x.r > 0.05 and edge2x.r < 0.95,
		"%.4f" % edge2x.r,
		"strictly in (0.05, 0.95)"
	)

	# 2. 4x MSAA 3D.
	var vp4x: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"msaa_3d": Viewport.MSAA_4X})
	ctx.add_world_env(vp4x, ctx.make_flat_env(Color.BLACK))
	vp4x.add_child(ctx.make_ortho_camera(2.0, 5.0))
	var mi4x := MeshInstance3D.new()
	mi4x.mesh = _make_diag_triangle_mesh()
	mi4x.material_override = ctx.make_unshaded_mat(Color.WHITE)
	vp4x.add_child(mi4x)

	var img4x: Image = await ctx.read_viewport(vp4x)
	ctx.expect_pixel_rgb("msaa4x_interior", img4x, 24, 24, Color.WHITE)
	ctx.expect_pixel_rgb("msaa4x_exterior", img4x, 6, 6, Color.BLACK)
	var edge4x := img4x.get_pixel(16, 15)
	ctx.expect_true(
		"msaa4x_edge",
		edge4x.r > 0.05 and edge4x.r < 0.95,
		"%.4f" % edge4x.r,
		"strictly in (0.05, 0.95)"
	)

	# 3. scaling_3d_scale = 0.5 bilinear on constant colours.
	var bg_col := Color(0.2, 0.45, 0.75, 1.0)
	var fg_col := Color(0.8, 0.3, 0.2, 1.0)
	var vp_sc: SubViewport = ctx.make_viewport(
		Vector2i(64, 64),
		{"scaling_3d_mode": Viewport.SCALING_3D_MODE_BILINEAR, "scaling_3d_scale": 0.5}
	)
	ctx.add_world_env(vp_sc, ctx.make_flat_env(bg_col))
	vp_sc.add_child(ctx.make_ortho_camera(2.0, 5.0))
	vp_sc.add_child(ctx.make_quad_node(1.0, 1.0, ctx.make_unshaded_mat(fg_col)))

	var img_sc: Image = await ctx.read_viewport(vp_sc)
	if ctx.expect_size("scale_bilinear_size", img_sc, Vector2i(64, 64)):
		ctx.expect_pixel_rgb("scale_bilinear_fg", img_sc, 32, 32, fg_col)
		ctx.expect_pixel_rgb("scale_bilinear_bg", img_sc, 4, 4, bg_col)
		# The quad ends exactly between two pixels, so only scaling mixes the colours there.
		var edge_sc := img_sc.get_pixel(15, 32)
		ctx.expect_true(
			"scale_bilinear_edge_is_mixed",
			edge_sc.r > bg_col.r + 0.1 and edge_sc.r < fg_col.r - 0.1,
			"%.4f" % edge_sc.r,
			"strictly between %.2f and %.2f" % [bg_col.r, fg_col.r]
		)

	# 4. Runtime changes of msaa_3d and scaling_3d_scale on a single viewport.
	var vp_dyn: SubViewport = ctx.make_viewport(
		Vector2i(32, 32),
		{
			"msaa_3d": Viewport.MSAA_DISABLED,
			"scaling_3d_mode": Viewport.SCALING_3D_MODE_BILINEAR,
			"scaling_3d_scale": 1.0,
		}
	)
	ctx.add_world_env(vp_dyn, ctx.make_flat_env(Color.BLACK))
	vp_dyn.add_child(ctx.make_ortho_camera(2.0, 5.0))
	var mi_dyn := MeshInstance3D.new()
	mi_dyn.mesh = _make_diag_triangle_mesh()
	mi_dyn.material_override = ctx.make_unshaded_mat(Color.WHITE)
	vp_dyn.add_child(mi_dyn)

	var img_off: Image = await ctx.read_viewport(vp_dyn)
	var edge_off := img_off.get_pixel(16, 15)
	ctx.expect_true(
		"runtime_msaa_off_edge_binary",
		edge_off.r < 0.05 or edge_off.r > 0.95,
		"%.4f" % edge_off.r,
		"< 0.05 or > 0.95"
	)

	vp_dyn.msaa_3d = Viewport.MSAA_2X
	var img_r2: Image = await ctx.read_viewport(vp_dyn)
	var edge_r2 := img_r2.get_pixel(16, 15)
	ctx.expect_true(
		"runtime_msaa_2x_edge",
		edge_r2.r > 0.05 and edge_r2.r < 0.95,
		"%.4f" % edge_r2.r,
		"strictly in (0.05, 0.95)"
	)

	vp_dyn.msaa_3d = Viewport.MSAA_4X
	var img_r4: Image = await ctx.read_viewport(vp_dyn)
	var edge_r4 := img_r4.get_pixel(16, 15)
	ctx.expect_true(
		"runtime_msaa_4x_edge",
		edge_r4.r > 0.05 and edge_r4.r < 0.95,
		"%.4f" % edge_r4.r,
		"strictly in (0.05, 0.95)"
	)

	# A shallow edge, to tell 4x from 2x.
	mi_dyn.rotation_degrees.z = -30.0
	var img_r4s: Image = await ctx.read_viewport(vp_dyn)
	mi_dyn.rotation_degrees.z = 0.0
	var levels := _count_grey_levels(img_r4s)
	ctx.expect_true("runtime_msaa_4x_levels", levels >= 3, "%d levels" % levels, ">= 3 (2x has 1)")

	vp_dyn.scaling_3d_scale = 0.5
	var img_rs: Image = await ctx.read_viewport(vp_dyn)
	if ctx.expect_size("runtime_scale_05_size", img_rs, Vector2i(32, 32)):
		ctx.expect_pixel_rgb("runtime_scale_05_interior", img_rs, 26, 26, Color.WHITE)
		ctx.expect_pixel_rgb("runtime_scale_05_exterior", img_rs, 4, 4, Color.BLACK)
		# Two pixels outside the edge: black at scale 1.0, mixed by the scaling at 0.5.
		var soft_10 := img_r4.get_pixel(14, 15).r
		var soft_05 := img_rs.get_pixel(14, 15).r
		ctx.expect_true(
			"runtime_scale_05_softens_edge",
			soft_10 < 0.05 and soft_05 > 0.15,
			"%.4f (scale 1.0: %.4f)" % [soft_05, soft_10],
			"> 0.15 (scale 1.0: < 0.05)"
		)

	vp_dyn.scaling_3d_scale = 1.0
	vp_dyn.msaa_3d = Viewport.MSAA_DISABLED
	var img_rb: Image = await ctx.read_viewport(vp_dyn)
	ctx.expect_pixel_rgb("runtime_restore_interior", img_rb, 24, 24, Color.WHITE)
	ctx.expect_pixel_rgb("runtime_restore_exterior", img_rb, 6, 6, Color.BLACK)
	var edge_rb := img_rb.get_pixel(16, 15)
	ctx.expect_true(
		"runtime_restore_msaa_off_edge_binary",
		edge_rb.r < 0.05 or edge_rb.r > 0.95,
		"%.4f" % edge_rb.r,
		"< 0.05 or > 0.95"
	)
	return true


static func check_environment(ctx) -> bool:
	# 1. Linear tonemapper with exposure across 3 linear intensities within Mobile's [0, 2] range.
	var linear_vals: Array[float] = [0.1, 0.4, 1.5]
	var vp_tm: SubViewport = ctx.make_viewport(Vector2i(48, 16))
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
	for i in range(linear_vals.size()):
		var mat := ShaderMaterial.new()
		mat.shader = sh_val
		var v := linear_vals[i]
		mat.set_shader_parameter("lin_col", Vector3(v, v, v))
		vp_tm.add_child(ctx.make_quad_node(1.8, 1.8, mat, Vector3(-2.0 + float(i) * 2.0, 0.0, 0.0)))

	for exp_val in [1.0, 0.5]:
		env_tm.tonemap_mode = Environment.TONE_MAPPER_LINEAR
		env_tm.tonemap_exposure = exp_val
		var img_lin: Image = await ctx.read_viewport(vp_tm)
		for i in range(linear_vals.size()):
			var expected_srgb: float = ctx.linear_channel_to_srgb(linear_vals[i] * exp_val)
			ctx.expect_pixel_rgb(
				"tonemap_linear_exp%.1f_v%d" % [exp_val, i],
				img_lin,
				8 + i * 16,
				8,
				Color(expected_srgb, expected_srgb, expected_srgb)
			)

	# 2. Brightness, contrast, saturation, and 1D colour correction.
	var base_srgb := Color(0.6, 0.4, 0.2, 1.0)
	var vp_adj: SubViewport = ctx.make_viewport(Vector2i(16, 16))
	var env_adj: Environment = ctx.make_flat_env(base_srgb)
	env_adj.adjustment_enabled = true
	ctx.add_world_env(vp_adj, env_adj)
	vp_adj.add_child(ctx.make_ortho_camera(2.0, 5.0))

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

	env_adj.adjustment_brightness = 1.0
	env_adj.adjustment_contrast = 1.0
	env_adj.adjustment_saturation = 0.0
	var img_sat: Image = await ctx.read_viewport(vp_adj)
	var avg := (base_srgb.r + base_srgb.g + base_srgb.b) / 3.0
	ctx.expect_pixel_rgb("adjustment_saturation_0", img_sat, 8, 8, Color(avg, avg, avg, 1.0))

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
	ctx.expect_pixel_rgb("adjustment_color_correction", img_cc, 8, 8, exp_cc)

	# 3. Depth fog at two distances.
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

	var cam_fog: Camera3D = ctx.make_ortho_camera(2.0, 0.0)
	vp_fog.add_child(cam_fog)
	vp_fog.add_child(ctx.make_quad_node(1.6, 1.6, ctx.make_unshaded_mat(obj_col), Vector3(-1.0, 0.0, -d1)))
	vp_fog.add_child(ctx.make_quad_node(1.6, 1.6, ctx.make_unshaded_mat(obj_col), Vector3(1.0, 0.0, -d2)))

	var img_fog: Image = await ctx.read_viewport(vp_fog)
	var obj_lin: Color = ctx.color_srgb_to_linear(obj_col)
	var fog_lin: Color = ctx.color_srgb_to_linear(fog_col)
	var compute_fog := func(view_pos: Vector3) -> Color:
		var dist := view_pos.length()
		var fog_z := smoothstep(fog_begin, fog_end, dist)
		var amount := pow(fog_z, fog_curve)
		var mixed := Color(
			lerpf(obj_lin.r, fog_lin.r, amount),
			lerpf(obj_lin.g, fog_lin.g, amount),
			lerpf(obj_lin.b, fog_lin.b, amount),
			1.0
		)
		return ctx.color_linear_to_srgb(mixed)

	var exp_f1: Color = compute_fog.call(Vector3(-0.9583, -0.0417, -d1))
	var exp_f2: Color = compute_fog.call(Vector3(1.0417, -0.0417, -d2))
	ctx.expect_pixel_rgb("depth_fog_near", img_fog, 12, 12, exp_f1)
	ctx.expect_pixel_rgb("depth_fog_far", img_fog, 36, 12, exp_f2)

	# 4. Glow on: a pixel next to a bright quad becomes brighter than without glow.
	var vp_glow: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var env_glow: Environment = ctx.make_flat_env(Color.BLACK)
	env_glow.glow_enabled = false
	env_glow.glow_bloom = 0.0
	env_glow.glow_hdr_threshold = 0.8
	env_glow.glow_hdr_scale = 2.0
	env_glow.glow_intensity = 1.5
	env_glow.glow_strength = 1.2
	env_glow.glow_blend_mode = Environment.GLOW_BLEND_MODE_ADDITIVE
	env_glow.set_glow_level(0, 1.0)
	env_glow.set_glow_level(1, 1.0)
	env_glow.set_glow_level(2, 1.0)
	ctx.add_world_env(vp_glow, env_glow)
	vp_glow.add_child(ctx.make_ortho_camera(2.0, 5.0))

	# Bright quad covering center 16x16 pixels ([-0.25, 0.25] -> px 24..40).
	var bright_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(1.8, 1.8, 1.8); }
""")
	vp_glow.add_child(ctx.make_quad_node(0.5, 0.5, bright_mat, Vector3.ZERO))

	var img_no_glow: Image = await ctx.read_viewport(vp_glow)
	var px_off := img_no_glow.get_pixel(44, 32)
	ctx.expect_pixel_rgb("glow_off_neighbor_black", img_no_glow, 44, 32, Color.BLACK)

	env_glow.glow_enabled = true
	var img_glow_on: Image = await ctx.read_viewport(vp_glow)
	var px_on := img_glow_on.get_pixel(44, 32)
	ctx.expect_true(
		"glow_on_neighbor_brighter",
		px_on.r > px_off.r + 0.05 and px_on.g > px_off.g + 0.05 and px_on.b > px_off.b + 0.05,
		"on=%s off=%s" % [ctx.fmt_color(px_on), ctx.fmt_color(px_off)],
		"each channel > off + 0.05"
	)
	return true
