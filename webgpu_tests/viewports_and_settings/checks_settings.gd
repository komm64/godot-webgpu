extends RefCounted
## Runtime render settings, shared World3D, camera attributes, and debug draw checks.


static func _count_intermediate(img: Image, bg_luma: float, fg_luma: float) -> int:
	var n := 0
	var w := img.get_width()
	var h := img.get_height()
	for y in range(2, h - 2):
		for x in range(2, w - 2):
			var c := img.get_pixel(x, y)
			var l := (c.r + c.g + c.b) / 3.0
			if l > bg_luma + 0.04 and l < fg_luma - 0.04:
				n += 1
	return n


# Number of pixels in which two images of one size differ clearly.
static func _count_differing(a: Image, b: Image, tol: float) -> int:
	var n := 0
	for y in range(a.get_height()):
		for x in range(a.get_width()):
			var ca := a.get_pixel(x, y)
			var cb := b.get_pixel(x, y)
			if maxf(maxf(absf(ca.r - cb.r), absf(ca.g - cb.g)), absf(ca.b - cb.b)) > tol:
				n += 1
	return n


# Number of distinct values between background and foreground: 1 with 2 samples, 3 with 4.
static func _count_mid_levels(img: Image, bg_col: Color, fg_col: Color) -> int:
	var levels := {}
	for y in range(2, img.get_height() - 2):
		for x in range(2, img.get_width() - 2):
			var t := inverse_lerp(bg_col.r, fg_col.r, img.get_pixel(x, y).r)
			if t > 0.05 and t < 0.95:
				levels[roundi(t * 20.0)] = true
	return levels.size()


static func check_settings_live(ctx) -> bool:
	# All render settings switched at run time in both directions inside ONE SubViewport.
	var bg_col := Color(0.1, 0.15, 0.25, 1.0)
	var fg_col := Color(0.9, 0.85, 0.8, 1.0)
	var bg_luma: float = ctx.luma(bg_col)
	var fg_luma: float = ctx.luma(fg_col)

	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var env: Environment = ctx.make_flat_env(bg_col)
	ctx.add_world_env(vp, env)
	vp.add_child(ctx.make_ortho_camera(2.0, 5.0))

	# Diagonal 3D triangle with edge running bottom-left to top-right so it crosses
	# 2x MSAA sample pairs perpendicularly as well as 4x MSAA, FXAA, SMAA, and TAA.
	var tri := ArrayMesh.new()
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = PackedVector3Array([
		Vector3(-1.0, -1.0, 0.0),
		Vector3(-1.0, 1.0, 0.0),
		Vector3(0.6, 1.0, 0.0),
	])
	tri.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)

	var mat_3d: StandardMaterial3D = ctx.make_unshaded_mat(fg_col)
	var mi := MeshInstance3D.new()
	mi.mesh = tri
	mi.material_override = mat_3d
	vp.add_child(mi)

	# Separate HDR linear material used only during the use_hdr_2d sub-step.
	var hdr_sh := Shader.new()
	hdr_sh.code = """
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(2.5, 0.5, 0.25); }
"""
	var mat_hdr := ShaderMaterial.new()
	mat_hdr.shader = hdr_sh

	# Separate 2D diagonal overlay hidden except during the MSAA 2D sub-step.
	var overlay_2d := Node2D.new()
	overlay_2d.visible = false
	vp.add_child(overlay_2d)
	ctx.add_rect(overlay_2d, Vector2.ZERO, Vector2(64, 64), bg_col)
	var poly := Polygon2D.new()
	poly.polygon = PackedVector2Array([Vector2(0, 64), Vector2(0, 0), Vector2(51, 0)])
	poly.color = fg_col
	overlay_2d.add_child(poly)

	# Flat interior (top-left) and flat exterior (bottom-right) sample coordinates.
	var fg_x := 8
	var fg_y := 8
	var bg_x := 54
	var bg_y := 54

	# 1. Baseline: all settings off -> exact flat regions, 0 intermediate edge pixels.
	var img_base: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("base_fg", img_base, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("base_bg", img_base, bg_x, bg_y, bg_col)
	ctx.expect_int("base_no_mid", _count_intermediate(img_base, bg_luma, fg_luma), 0)

	# 2. MSAA 3D: off -> 2x -> 4x -> 2x -> off.
	var msaa3_steps: Array[Dictionary] = [
		{"name": "msaa3d_2x_up", "mode": Viewport.MSAA_2X, "expect_mid": true},
		{"name": "msaa3d_4x", "mode": Viewport.MSAA_4X, "expect_mid": true},
		{"name": "msaa3d_2x_down", "mode": Viewport.MSAA_2X, "expect_mid": true},
		{"name": "msaa3d_off", "mode": Viewport.MSAA_DISABLED, "expect_mid": false},
	]
	for st in msaa3_steps:
		vp.msaa_3d = st["mode"]
		var img: Image = await ctx.read_viewport(vp)
		ctx.expect_pixel_rgb("%s_fg" % st["name"], img, fg_x, fg_y, fg_col)
		ctx.expect_pixel_rgb("%s_bg" % st["name"], img, bg_x, bg_y, bg_col)
		var mid := _count_intermediate(img, bg_luma, fg_luma)
		if st["expect_mid"]:
			ctx.expect_true("%s_edge_mid" % st["name"], mid > 0, str(mid), "> 0")
			if st["mode"] == Viewport.MSAA_4X:
				var levels := _count_mid_levels(img, bg_col, fg_col)
				ctx.expect_true("%s_levels" % st["name"], levels >= 3, "%d levels" % levels, ">= 3 (2x has 1)")
		else:
			ctx.expect_int("%s_no_mid" % st["name"], mid, 0)

	# 3. MSAA 2D: off -> 2x -> 4x -> off.
	overlay_2d.visible = true
	var msaa2_steps: Array[Dictionary] = [
		{"name": "msaa2d_off0", "mode": Viewport.MSAA_DISABLED, "expect_mid": false},
		{"name": "msaa2d_2x", "mode": Viewport.MSAA_2X, "expect_mid": true},
		{"name": "msaa2d_4x", "mode": Viewport.MSAA_4X, "expect_mid": true},
		{"name": "msaa2d_off1", "mode": Viewport.MSAA_DISABLED, "expect_mid": false},
	]
	for st in msaa2_steps:
		vp.msaa_2d = st["mode"]
		var img: Image = await ctx.read_viewport(vp)
		ctx.expect_pixel_rgb("%s_fg" % st["name"], img, fg_x, fg_y, fg_col)
		ctx.expect_pixel_rgb("%s_bg" % st["name"], img, bg_x, bg_y, bg_col)
		var mid := _count_intermediate(img, bg_luma, fg_luma)
		if st["expect_mid"]:
			ctx.expect_true("%s_edge_mid" % st["name"], mid > 0, str(mid), "> 0")
			if st["mode"] == Viewport.MSAA_4X:
				var levels := _count_mid_levels(img, bg_col, fg_col)
				ctx.expect_true("%s_levels" % st["name"], levels >= 3, "%d levels" % levels, ">= 3 (2x has 1)")
		else:
			ctx.expect_int("%s_no_mid" % st["name"], mid, 0)
	overlay_2d.visible = false

	# 4. FXAA: off -> on -> off.
	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_FXAA
	var img_fxaa: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("fxaa_on_fg", img_fxaa, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("fxaa_on_bg", img_fxaa, bg_x, bg_y, bg_col)
	var fxaa_mid := _count_intermediate(img_fxaa, bg_luma, fg_luma)
	ctx.expect_true("fxaa_on_edge_mid", fxaa_mid > 0, str(fxaa_mid), "> 0")

	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	var img_fxaa_off: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("fxaa_off_fg", img_fxaa_off, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("fxaa_off_bg", img_fxaa_off, bg_x, bg_y, bg_col)
	ctx.expect_int("fxaa_off_no_mid", _count_intermediate(img_fxaa_off, bg_luma, fg_luma), 0)

	# 5. SMAA: off -> on -> off.
	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_SMAA
	var img_smaa: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("smaa_on_fg", img_smaa, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("smaa_on_bg", img_smaa, bg_x, bg_y, bg_col)
	var smaa_mid := _count_intermediate(img_smaa, bg_luma, fg_luma)
	ctx.expect_true("smaa_on_edge_mid", smaa_mid > 0, str(smaa_mid), "> 0")

	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	var img_smaa_off: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("smaa_off_fg", img_smaa_off, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("smaa_off_bg", img_smaa_off, bg_x, bg_y, bg_col)
	ctx.expect_int("smaa_off_no_mid", _count_intermediate(img_smaa_off, bg_luma, fg_luma), 0)

	var smaa_diff := _count_differing(img_fxaa, img_smaa, 0.03)
	ctx.expect_true("smaa_is_not_fxaa", smaa_diff >= 20, "%d pixels differ" % smaa_diff, ">= 20")

	# 6. TAA: off -> on -> off.
	vp.use_taa = true
	var img_taa: Image = await ctx.read_viewport(vp, 12)
	ctx.expect_pixel_rgb("taa_on_fg", img_taa, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("taa_on_bg", img_taa, bg_x, bg_y, bg_col)
	var taa_mid := _count_intermediate(img_taa, bg_luma, fg_luma)
	ctx.expect_true("taa_on_edge_mid", taa_mid > 0, str(taa_mid), "> 0")

	vp.use_taa = false
	var img_taa_off: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("taa_off_fg", img_taa_off, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("taa_off_bg", img_taa_off, bg_x, bg_y, bg_col)
	ctx.expect_int("taa_off_no_mid", _count_intermediate(img_taa_off, bg_luma, fg_luma), 0)

	# 7. 3D scaling bilinear: 0.5 -> 1.0 -> 2.0 -> 1.0, and FSR 1: 0.5 -> bilinear 1.0.
	var scale_steps: Array[Dictionary] = [
		{"name": "bilinear_05", "mode": Viewport.SCALING_3D_MODE_BILINEAR, "scale": 0.5, "expect_mid": true},
		{"name": "bilinear_10a", "mode": Viewport.SCALING_3D_MODE_BILINEAR, "scale": 1.0, "expect_mid": false},
		{"name": "bilinear_20", "mode": Viewport.SCALING_3D_MODE_BILINEAR, "scale": 2.0, "expect_mid": true},
		{"name": "bilinear_10b", "mode": Viewport.SCALING_3D_MODE_BILINEAR, "scale": 1.0, "expect_mid": false},
		{"name": "fsr1_05", "mode": Viewport.SCALING_3D_MODE_FSR, "scale": 0.5, "expect_mid": true},
		{"name": "fsr1_off", "mode": Viewport.SCALING_3D_MODE_BILINEAR, "scale": 1.0, "expect_mid": false},
	]
	var scale_imgs := {}
	for st in scale_steps:
		vp.scaling_3d_mode = st["mode"]
		vp.scaling_3d_scale = st["scale"]
		var img: Image = await ctx.read_viewport(vp)
		scale_imgs[st["name"]] = img
		ctx.expect_pixel_rgb("%s_fg" % st["name"], img, fg_x, fg_y, fg_col)
		ctx.expect_pixel_rgb("%s_bg" % st["name"], img, bg_x, bg_y, bg_col)
		var mid := _count_intermediate(img, bg_luma, fg_luma)
		if st["expect_mid"]:
			ctx.expect_true("%s_edge_mid" % st["name"], mid > 0, str(mid), "> 0")
		else:
			ctx.expect_int("%s_no_mid" % st["name"], mid, 0)

	var fsr1_diff := _count_differing(scale_imgs["fsr1_05"], scale_imgs["bilinear_05"], 0.03)
	ctx.expect_true("fsr1_is_not_bilinear", fsr1_diff >= 40, "%d pixels differ" % fsr1_diff, ">= 40")

	# 8. HDR 2D: false -> true (linear float, values > 1.0, finite & >= 0) -> false.
	vp.use_hdr_2d = true
	mi.material_override = mat_hdr
	var img_hdr: Image = await ctx.read_viewport(vp)
	ctx.expect_all_hdr_pixels_valid("hdr2d_on_valid", img_hdr)
	ctx.expect_int("hdr2d_on_format", img_hdr.get_format(), Image.FORMAT_RGBH)
	ctx.expect_pixel_rgb("hdr2d_on_fg", img_hdr, fg_x, fg_y, Color(2.5, 0.5, 0.25), ctx.TOL_HDR)
	ctx.expect_pixel_rgb("hdr2d_on_bg", img_hdr, bg_x, bg_y, ctx.color_srgb_to_linear(bg_col), ctx.TOL_HDR)

	vp.use_hdr_2d = false
	mi.material_override = mat_3d
	var img_hdr_off: Image = await ctx.read_viewport(vp)
	ctx.expect_int("hdr2d_off_format", img_hdr_off.get_format(), Image.FORMAT_RGB8)
	ctx.expect_pixel_rgb("hdr2d_off_fg", img_hdr_off, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgb("hdr2d_off_bg", img_hdr_off, bg_x, bg_y, bg_col)
	ctx.expect_int("hdr2d_off_no_mid", _count_intermediate(img_hdr_off, bg_luma, fg_luma), 0)

	# 9. Transparent background: false -> true -> false.
	# With BG_COLOR and transparent_bg = true, Godot outputs RGBA8 with alpha = 0 on background.
	vp.transparent_bg = true
	var img_tr: Image = await ctx.read_viewport(vp)
	ctx.expect_int("trans_on_format", img_tr.get_format(), Image.FORMAT_RGBA8)
	ctx.expect_pixel_rgba("trans_on_fg", img_tr, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgba("trans_on_bg", img_tr, bg_x, bg_y, Color(bg_col.r, bg_col.g, bg_col.b, 0.0))

	vp.transparent_bg = false
	var img_tr_off: Image = await ctx.read_viewport(vp)
	ctx.expect_int("trans_off_format", img_tr_off.get_format(), Image.FORMAT_RGB8)
	ctx.expect_pixel_rgba("trans_off_fg", img_tr_off, fg_x, fg_y, fg_col)
	ctx.expect_pixel_rgba("trans_off_bg", img_tr_off, bg_x, bg_y, bg_col)
	ctx.expect_int("trans_off_no_mid", _count_intermediate(img_tr_off, bg_luma, fg_luma), 0)
	return true


static func check_shared_world(ctx) -> bool:
	# Two SubViewports sharing one World3D with different cameras and camera environments;
	# then toggle own_world_3d on the second viewport at run time in both directions.
	var c_bg_a := Color(0.1, 0.6, 0.25, 1.0)
	var c_bg_b := Color(0.75, 0.65, 0.1, 1.0)
	var c_red := Color(0.9, 0.15, 0.15, 1.0)
	var c_blue := Color(0.15, 0.25, 0.9, 1.0)
	var c_purple := Color(0.8, 0.2, 0.85, 1.0)

	var shared_world := World3D.new()
	var vp_a: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"own_world_3d": false})
	vp_a.world_3d = shared_world
	var cam_a := Camera3D.new()
	cam_a.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_a.size = 2.0
	cam_a.near = 0.05
	cam_a.far = 50.0
	cam_a.position = Vector3.ZERO
	cam_a.environment = ctx.make_flat_env(c_bg_a)
	cam_a.current = true
	vp_a.add_child(cam_a)

	# Shared red quad in front of cam_a (-Z) and shared blue quad in front of cam_b (+Z).
	var q_red := MeshInstance3D.new()
	q_red.mesh = ctx.make_quad_mesh(0.8, 0.8)
	q_red.position = Vector3(0.0, 0.0, -2.0)
	q_red.material_override = ctx.make_unshaded_mat(c_red)
	vp_a.add_child(q_red)

	var q_blue := MeshInstance3D.new()
	q_blue.mesh = ctx.make_quad_mesh(0.8, 0.8)
	q_blue.position = Vector3(0.0, 0.0, 2.0)
	q_blue.material_override = ctx.make_unshaded_mat(c_blue)
	vp_a.add_child(q_blue)

	# Second viewport starts sharing shared_world with a camera facing +Z and its own environment.
	var vp_b: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"own_world_3d": false})
	vp_b.world_3d = shared_world

	var cam_b := Camera3D.new()
	cam_b.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_b.size = 2.0
	cam_b.near = 0.05
	cam_b.far = 50.0
	cam_b.transform = Transform3D().looking_at(Vector3(0.0, 0.0, 1.0), Vector3.UP)
	cam_b.position = Vector3.ZERO
	cam_b.environment = ctx.make_flat_env(c_bg_b)
	cam_b.current = true
	vp_b.add_child(cam_b)

	# Child mesh of vp_b placed behind shared q_blue (at z = +3.0): hidden behind q_blue while
	# sharing shared_world, exposed when vp_b switches to own_world_3d = true.
	var q_purple := MeshInstance3D.new()
	q_purple.mesh = ctx.make_quad_mesh(0.8, 0.8)
	q_purple.position = Vector3(0.0, 0.0, 3.0)
	q_purple.material_override = ctx.make_unshaded_mat(c_purple)
	vp_b.add_child(q_purple)

	await ctx.wait_frames()
	var img_a1: Image = vp_a.get_texture().get_image()
	var img_b1: Image = vp_b.get_texture().get_image()
	ctx.expect_pixel_rgb("shared_a_bg", img_a1, 2, 2, c_bg_a)
	ctx.expect_pixel_rgb("shared_a_center", img_a1, 16, 16, c_red)
	ctx.expect_pixel_rgb("shared_b_bg", img_b1, 2, 2, c_bg_b)
	ctx.expect_pixel_rgb("shared_b_center", img_b1, 16, 16, c_blue)

	# Isolate vp_b into its own World3D at run time: q_blue disappears, q_purple appears.
	vp_b.own_world_3d = true
	await ctx.wait_frames()
	var img_a2: Image = vp_a.get_texture().get_image()
	var img_b2: Image = vp_b.get_texture().get_image()
	ctx.expect_pixel_rgb("own_a_unchanged_bg", img_a2, 2, 2, c_bg_a)
	ctx.expect_pixel_rgb("own_a_unchanged_center", img_a2, 16, 16, c_red)
	ctx.expect_pixel_rgb("own_b_bg", img_b2, 2, 2, c_bg_b)
	ctx.expect_pixel_rgb("own_b_sees_own_mesh", img_b2, 16, 16, c_purple)

	# Return vp_b to the shared World3D: hold a reference across the switch so the
	# temporary own_world_3d scenario stays alive until viewport_set_scenario detaches it.
	var keep_own: World3D = vp_b.find_world_3d()
	vp_b.own_world_3d = false
	keep_own = null
	await ctx.wait_frames()
	var img_b3: Image = vp_b.get_texture().get_image()
	ctx.expect_pixel_rgb("rejoined_b_bg", img_b3, 2, 2, c_bg_b)
	ctx.expect_pixel_rgb("rejoined_b_sees_shared", img_b3, 16, 16, c_blue)
	return true


static func check_camera_attributes(ctx) -> bool:
	# CameraAttributesPractical exposure_multiplier, Camera3D.environment overriding
	# WorldEnvironment, and runtime tonemap mode & exposure changes.
	var bg_world := Color(0.15, 0.3, 0.6, 1.0)
	var bg_cam := Color(0.5, 0.2, 0.35, 1.0)
	var linear_vals: Array[float] = [0.08, 0.35, 1.2, 4.0]

	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var env_world: Environment = ctx.make_flat_env(bg_world)
	ctx.add_world_env(vp, env_world)

	var cam: Camera3D = ctx.make_ortho_camera(2.0, 5.0)
	var attrs := CameraAttributesPractical.new()
	attrs.exposure_multiplier = 1.0
	cam.attributes = attrs
	vp.add_child(cam)

	# Four constant-linear emissive patches (shaded mode so CameraAttributes exposure_multiplier
	# scales EMISSION as well as Environment.tonemap_exposure).
	var sh_val := Shader.new()
	sh_val.code = """
shader_type spatial;
render_mode cull_disabled;
uniform vec3 lin_col;
void fragment() {
	ALBEDO = vec3(0.0);
	EMISSION = lin_col;
}
"""
	for i in range(4):
		var q := MeshInstance3D.new()
		q.mesh = ctx.make_quad_mesh(0.9, 1.0)
		q.position = Vector3(-1.5 + float(i) * 1.0, -0.5, 0.0)
		var mat := ShaderMaterial.new()
		mat.shader = sh_val
		var v := linear_vals[i]
		mat.set_shader_parameter("lin_col", Vector3(v, v, v))
		q.material_override = mat
		vp.add_child(q)

	# 1. Exact linear output across CameraAttributesPractical.exposure_multiplier values.
	for mult in [1.0, 0.5, 2.0, 0.25]:
		attrs.exposure_multiplier = mult
		var img: Image = await ctx.read_viewport(vp)
		for i in range(4):
			var exp_srgb: float = ctx.linear_channel_to_srgb(linear_vals[i] * mult)
			ctx.expect_pixel_rgb(
				"attr_mult%.2f_p%d" % [mult, i],
				img,
				8 + i * 16,
				24,
				Color(exp_srgb, exp_srgb, exp_srgb)
			)

	# 2. Camera3D.environment overrides WorldEnvironment.
	attrs.exposure_multiplier = 1.0
	var img_world_env: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("world_env_bg", img_world_env, 32, 4, bg_world)

	var env_cam: Environment = ctx.make_flat_env(bg_cam)
	cam.environment = env_cam
	var img_cam_env: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("cam_env_override_bg", img_cam_env, 32, 4, bg_cam)

	# Combined env_cam.tonemap_exposure * attrs.exposure_multiplier in linear mode.
	env_cam.tonemap_exposure = 0.5
	attrs.exposure_multiplier = 0.5
	var img_comb: Image = await ctx.read_viewport(vp)
	for i in range(4):
		var exp_srgb: float = ctx.linear_channel_to_srgb(linear_vals[i] * 0.25)
		ctx.expect_pixel_rgb(
			"combined_exp025_p%d" % i,
			img_comb,
			8 + i * 16,
			24,
			Color(exp_srgb, exp_srgb, exp_srgb)
		)

	# 3. Switch tonemap modes and exposure on camera environment at run time.
	attrs.exposure_multiplier = 1.0
	env_cam.tonemap_white = 6.0
	var modes: Array[Dictionary] = [
		{"name": "reinhardt", "mode": Environment.TONE_MAPPER_REINHARDT},
		{"name": "filmic", "mode": Environment.TONE_MAPPER_FILMIC},
		{"name": "aces", "mode": Environment.TONE_MAPPER_ACES},
		{"name": "agx", "mode": Environment.TONE_MAPPER_AGX},
	]
	var mode_vals: Array[Array] = []
	for tm in modes:
		env_cam.tonemap_mode = tm["mode"]
		env_cam.tonemap_exposure = 1.0
		var img_t1: Image = await ctx.read_viewport(vp)
		var vals: Array[float] = []
		for i in range(4):
			vals.append(img_t1.get_pixel(8 + i * 16, 24).r)
		for j in range(mode_vals.size()):
			var tm_diff := 0.0
			for i in range(4):
				tm_diff = maxf(tm_diff, absf(vals[i] - mode_vals[j][i]))
			ctx.expect_true(
				"cam_tm_%s_is_not_%s" % [tm["name"], modes[j]["name"]],
				tm_diff > 0.02,
				"largest difference %.4f" % tm_diff,
				"> 0.02"
			)
		mode_vals.append(vals)
		ctx.expect_true(
			"cam_tm_%s_order" % tm["name"],
			vals[0] > 0.0 and vals[0] < vals[1] and vals[1] < vals[2] and vals[2] < vals[3] and vals[3] <= 1.0,
			"[%.3f, %.3f, %.3f, %.3f]" % [vals[0], vals[1], vals[2], vals[3]],
			"0 < v0 < v1 < v2 < v3 <= 1"
		)

		env_cam.tonemap_exposure = 2.0
		var img_t2: Image = await ctx.read_viewport(vp)
		var mid_hi := img_t2.get_pixel(24, 24).r
		ctx.expect_true(
			"cam_tm_%s_exp_up" % tm["name"],
			mid_hi > vals[1] + 0.05,
			"%.4f (exp 1.0: %.4f)" % [mid_hi, vals[1]],
			"> %.4f" % (vals[1] + 0.05)
		)

	# 4. Restore linear tonemapper and remove camera environment override.
	env_cam.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	env_cam.tonemap_exposure = 1.0
	var img_lin_back: Image = await ctx.read_viewport(vp)
	var exp_p1: float = ctx.linear_channel_to_srgb(linear_vals[1])
	ctx.expect_pixel_rgb("cam_tm_linear_restored", img_lin_back, 24, 24, Color(exp_p1, exp_p1, exp_p1))

	cam.environment = null
	var img_world_back: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("cam_env_cleared_bg", img_world_back, 32, 4, bg_world)
	return true


static func check_debug_draw(ctx) -> bool:
	# Generate wireframe indices at run time so DEBUG_DRAW_WIREFRAME needs no CLI flag.
	RenderingServer.set_debug_generate_wireframes(true)

	var bg_col := Color(0.05, 0.05, 0.08, 1.0)
	var albedo_col := Color(0.8, 0.3, 0.2, 1.0)

	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	ctx.add_world_env(vp, ctx.make_flat_env(bg_col))
	vp.add_child(ctx.make_ortho_camera(3.0, 5.0))

	# Dim angled directional light so lit diffuse differs clearly from unshaded albedo.
	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 0.45
	dlight.rotation_degrees = Vector3(-25.0, 20.0, 0.0)
	vp.add_child(dlight)

	# Left side: 3 overlapping diffuse quads facing +Z (overdraw depth = 3).
	var mat_diff: StandardMaterial3D = ctx.make_diffuse_mat(albedo_col)
	mat_diff.cull_mode = BaseMaterial3D.CULL_DISABLED
	for layer in range(3):
		var q := MeshInstance3D.new()
		q.mesh = ctx.make_quad_mesh(1.1, 1.8)
		q.position = Vector3(-0.75, 0.0, -float(layer) * 0.2)
		q.material_override = mat_diff
		vp.add_child(q)

	# Right side: single diffuse quad tilted so its normal differs sharply from +Z (overdraw = 1).
	var q_tilt := MeshInstance3D.new()
	q_tilt.mesh = ctx.make_quad_mesh(1.1, 1.8)
	q_tilt.position = Vector3(0.75, 0.0, 0.0)
	q_tilt.rotation_degrees = Vector3(30.0, -35.0, 0.0)
	q_tilt.material_override = mat_diff
	vp.add_child(q_tilt)

	# 1. Baseline: DEBUG_DRAW_DISABLED.
	vp.debug_draw = Viewport.DEBUG_DRAW_DISABLED
	var img_base: Image = await ctx.read_viewport(vp)
	var base_left := img_base.get_pixel(16, 32)
	ctx.expect_pixel_rgb("base_bg", img_base, 2, 2, bg_col)
	ctx.expect_true(
		"base_lit_darker_than_albedo",
		base_left.r < albedo_col.r - 0.15,
		ctx.fmt_color(base_left),
		"r < %.3f" % (albedo_col.r - 0.15)
	)

	# 2. DEBUG_DRAW_UNSHADED: ignores lighting and renders raw albedo.
	vp.debug_draw = Viewport.DEBUG_DRAW_UNSHADED
	var img_unshaded: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("unshaded_left_albedo", img_unshaded, 16, 32, albedo_col)
	ctx.expect_pixel_rgb("unshaded_right_albedo", img_unshaded, 48, 32, albedo_col)

	# 3. DEBUG_DRAW_OVERDRAW: 3 overlapping quads > 1 quad > background (0 draws).
	# Release builds have no overdraw material and draw black, with every driver.
	if OS.is_debug_build():
		vp.debug_draw = Viewport.DEBUG_DRAW_OVERDRAW
		var img_overdraw: Image = await ctx.read_viewport(vp)
		var od_bg: float = ctx.luma(img_overdraw.get_pixel(2, 2))
		var od_one: float = ctx.luma(img_overdraw.get_pixel(48, 32))
		var od_three: float = ctx.luma(img_overdraw.get_pixel(16, 32))
		ctx.expect_true(
			"overdraw_ordering",
			od_bg < 0.02 and od_one > od_bg + 0.02 and od_three > od_one + 0.05,
			"bg=%.4f one=%.4f three=%.4f" % [od_bg, od_one, od_three],
			"bg < 0.02 < one < three"
		)
	else:
		ctx.skip_part("overdraw", "release builds have no overdraw material")

	# 4. DEBUG_DRAW_NORMAL_BUFFER: surfaces with different normals have distinct colours.
	vp.debug_draw = Viewport.DEBUG_DRAW_NORMAL_BUFFER
	var img_norm: Image = await ctx.read_viewport(vp)
	var n_left := img_norm.get_pixel(16, 32)
	var n_right := img_norm.get_pixel(48, 32)
	var base_right := img_base.get_pixel(48, 32)
	var n_diff := absf(n_left.r - n_right.r) + absf(n_left.g - n_right.g) + absf(n_left.b - n_right.b)
	ctx.expect_true(
		"normal_buffer_differs_by_orientation",
		n_diff > 0.25,
		"left=%s right=%s diff=%.4f" % [ctx.fmt_color(n_left), ctx.fmt_color(n_right), n_diff],
		"L1 diff > 0.25"
	)
	for pair in [["left", n_left, base_left], ["right", n_right, base_right]]:
		var n: Color = pair[1]
		var lit: Color = pair[2]
		var d := absf(n.r - lit.r) + absf(n.g - lit.g) + absf(n.b - lit.b)
		ctx.expect_true(
			"normal_buffer_%s_is_not_the_lit_image" % pair[0],
			d > 0.5,
			"normal=%s lit=%s diff=%.4f" % [ctx.fmt_color(n), ctx.fmt_color(lit), d],
			"L1 diff > 0.5"
		)

	# 5. DEBUG_DRAW_WIREFRAME: quad interior clears to background while edges draw lines.
	# WebGPU has no wireframe polygon mode.
	if not OS.has_feature("web"):
		vp.debug_draw = Viewport.DEBUG_DRAW_WIREFRAME
		var img_wire: Image = await ctx.read_viewport(vp)
		var wire_interior := img_wire.get_pixel(12, 24)
		var wire_edge_hits := 0
		for y in range(10, 54):
			for x in range(4, 28):
				var c := img_wire.get_pixel(x, y)
				if (
					absf(c.r - bg_col.r) > 0.08
					or absf(c.g - bg_col.g) > 0.08
					or absf(c.b - bg_col.b) > 0.08
				):
					wire_edge_hits += 1
		ctx.expect_color_rgb("wireframe_interior_is_bg", wire_interior, bg_col)
		ctx.expect_true(
			"wireframe_draws_edges",
			wire_edge_hits >= 40 and wire_edge_hits < 600,
			"%d non-bg pixels in left quad region" % wire_edge_hits,
			"between 40 and 600 edge pixels"
		)
	else:
		ctx.skip_part("wireframe", "WebGPU has no wireframe polygon mode")

	# 6. Return to DEBUG_DRAW_DISABLED: exact match to original baseline.
	vp.debug_draw = Viewport.DEBUG_DRAW_DISABLED
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("debug_draw_disabled_restored", img_restored, img_base, ctx.TOL_8BIT)
	RenderingServer.set_debug_generate_wireframes(false)
	return true
