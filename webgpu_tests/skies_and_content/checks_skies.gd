extends RefCounted
## Checks for ProceduralSkyMaterial, PanoramaSkyMaterial, PhysicalSkyMaterial,
## sky_rotation, background_energy_multiplier, custom sky shaders (EYEDIR,
## LIGHT0_*, half/quarter res passes, AT_CUBEMAP_PASS, TIME/REALTIME), and
## sky ambient + metal reflections across radiance sizes and process modes.


static func _make_directional_panorama(
	col_px: Color,
	col_nx: Color,
	col_py: Color,
	col_ny: Color,
	col_pz: Color,
	col_nz: Color,
	w: int = 128,
	h: int = 64
) -> ImageTexture:
	var img := Image.create(w, h, false, Image.FORMAT_RGBA8)
	for y in range(h):
		var v := (float(y) + 0.5) / float(h)
		var theta := v * PI
		var st := sin(theta)
		var ct := cos(theta)
		for x in range(w):
			var u := (float(x) + 0.5) / float(w)
			var phi := u * TAU
			# Inverse of Godot's SKY_COORDS:
			# u = atan2(dir.x, -dir.z) / TAU, v = acos(dir.y) / PI
			var dir := Vector3(st * sin(phi), ct, -st * cos(phi))
			var ax := absf(dir.x)
			var ay := absf(dir.y)
			var az := absf(dir.z)
			var c: Color
			if ay >= ax and ay >= az:
				c = col_py if dir.y >= 0.0 else col_ny
			elif ax >= ay and ax >= az:
				c = col_px if dir.x >= 0.0 else col_nx
			else:
				c = col_pz if dir.z >= 0.0 else col_nz
			img.set_pixel(x, y, c)
	return ImageTexture.create_from_image(img)


static func check_sky_materials(ctx) -> bool:
	# 1. ProceduralSkyMaterial: top, horizon, ground colours by direction + sun disk.
	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var cam: Camera3D = ctx.make_persp_camera(45.0, Vector3.ZERO, Vector3(0.0, 0.0, -1.0))
	vp.add_child(cam)

	var proc_mat := ProceduralSkyMaterial.new()
	proc_mat.use_debanding = false
	proc_mat.sky_top_color = Color(0.10, 0.25, 0.85, 1.0)
	proc_mat.sky_horizon_color = Color(0.20, 0.80, 0.30, 1.0)
	proc_mat.ground_horizon_color = Color(0.85, 0.75, 0.15, 1.0)
	proc_mat.ground_bottom_color = Color(0.80, 0.15, 0.15, 1.0)
	proc_mat.sky_curve = 0.15
	proc_mat.ground_curve = 0.15
	proc_mat.sun_angle_max = 10.0
	proc_mat.sun_curve = 0.15

	var sky := Sky.new()
	sky.sky_material = proc_mat
	var env: Environment = ctx.make_sky_env(sky, false)
	ctx.add_world_env(vp, env)

	# Look straight up (+Y) -> exact sky_top_color.
	ctx.look_camera_dir(cam, Vector3.UP)
	var img_up: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("proc_sky_top", img_up, 32, 32, proc_mat.sky_top_color)

	# Look straight down (-Y) -> exact ground_bottom_color.
	ctx.look_camera_dir(cam, Vector3.DOWN)
	var img_down: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("proc_ground_bottom", img_down, 32, 32, proc_mat.ground_bottom_color)

	# Look horizontally (-Z): upper half just above horizon, lower half just below horizon.
	# Center pixel (32, 32) is slightly below y=0 (v=32.5/64 -> ndc_y < 0); check a few px above/below.
	ctx.look_camera_dir(cam, Vector3(0.0, 0.0, -1.0))
	var img_hor: Image = await ctx.read_viewport(vp)
	var sky_hor_px := img_hor.get_pixel(32, 31)
	var gnd_hor_px := img_hor.get_pixel(32, 33)
	# Exact ProceduralSkyMaterial blend for small |EYEDIR.y| near horizon (tan(22.5deg)/64 ~ 0.0065).
	var tan_half := tan(deg_to_rad(22.5))
	var dy := (0.5 / 32.0) * tan_half
	var v_ang := dy / sqrt(1.0 + dy * dy)
	var w_sky := clampf(pow(1.0 - v_ang, 0.6 / proc_mat.sky_curve), 0.0, 1.0)
	var w_gnd := clampf(pow(1.0 - v_ang, 0.6 / proc_mat.ground_curve), 0.0, 1.0)
	var exp_sky_hor: Color = ctx.color_linear_to_srgb(
		ctx.color_srgb_to_linear(proc_mat.sky_top_color).lerp(
			ctx.color_srgb_to_linear(proc_mat.sky_horizon_color), w_sky
		)
	)
	var exp_gnd_hor: Color = ctx.color_linear_to_srgb(
		ctx.color_srgb_to_linear(proc_mat.ground_bottom_color).lerp(
			ctx.color_srgb_to_linear(proc_mat.ground_horizon_color), w_gnd
		)
	)
	ctx.expect_color_rgb("proc_sky_horizon", sky_hor_px, exp_sky_hor, 0.02)
	ctx.expect_color_rgb("proc_ground_horizon", gnd_hor_px, exp_gnd_hor, 0.02)

	# Add a DirectionalLight3D: light shines along -Z of its transform, so sun is at +Z.
	# Orient the light so its +Z (sun direction) points to normalize(0, 0.5, -1).
	var sun := DirectionalLight3D.new()
	sun.light_color = Color(1.0, 0.95, 0.80, 1.0)
	sun.light_energy = 1.0
	sun.light_angular_distance = 5.0
	var sun_dir := Vector3(0.0, 0.5, -1.0).normalized()
	sun.basis = Basis.looking_at(-sun_dir, Vector3.UP)
	vp.add_child(sun)

	ctx.look_camera_dir(cam, sun_dir)
	var img_sun: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("proc_sun_disk", img_sun, 32, 32, sun.light_color, 0.02)

	# Look opposite azimuth (+Z, same elevation) -> no sun disk (sky colour instead).
	var away_dir := Vector3(0.0, 0.5, 1.0).normalized()
	ctx.look_camera_dir(cam, away_dir)
	var img_away: Image = await ctx.read_viewport(vp)
	var away_px := img_away.get_pixel(32, 32)
	ctx.expect_true(
		"proc_away_from_sun_darker_red",
		away_px.r < 0.35 and img_sun.get_pixel(32, 32).r > 0.90,
		"sun=%s away=%s" % [ctx.fmt_color(img_sun.get_pixel(32, 32)), ctx.fmt_color(away_px)],
		"sun disk bright red-white and opposite side blue sky"
	)
	sun.queue_free()

	# 2. PanoramaSkyMaterial with generated 6-direction panorama (exact colours).
	var c_px := Color(0.85, 0.15, 0.15, 1.0)
	var c_nx := Color(0.15, 0.85, 0.15, 1.0)
	var c_py := Color(0.15, 0.25, 0.85, 1.0)
	var c_ny := Color(0.85, 0.80, 0.15, 1.0)
	var c_pz := Color(0.80, 0.20, 0.80, 1.0)
	var c_nz := Color(0.15, 0.80, 0.80, 1.0)

	var pano_mat := PanoramaSkyMaterial.new()
	pano_mat.filter = false
	pano_mat.panorama = _make_directional_panorama(c_px, c_nx, c_py, c_ny, c_pz, c_nz)
	sky.sky_material = pano_mat

	var dir_cases := [
		{"name": "pano_px", "dir": Vector3.RIGHT, "col": c_px},
		{"name": "pano_nx", "dir": Vector3.LEFT, "col": c_nx},
		{"name": "pano_py", "dir": Vector3.UP, "col": c_py},
		{"name": "pano_ny", "dir": Vector3.DOWN, "col": c_ny},
		{"name": "pano_pz", "dir": Vector3.BACK, "col": c_pz},
		{"name": "pano_nz", "dir": Vector3.FORWARD, "col": c_nz},
	]
	for dc in dir_cases:
		ctx.look_camera_dir(cam, dc["dir"])
		var img_d: Image = await ctx.read_viewport(vp)
		ctx.expect_pixel_rgb(dc["name"], img_d, 32, 32, dc["col"])

	# 3. Sky rotation and background_energy_multiplier (in HDR 2D viewport for >1.0 energy).
	var vp_hdr: SubViewport = ctx.make_viewport(Vector2i(32, 32), {"use_hdr_2d": true})
	var cam_hdr: Camera3D = ctx.make_persp_camera(45.0, Vector3.ZERO, Vector3(0.0, 0.0, -1.0))
	vp_hdr.add_child(cam_hdr)
	var env_hdr: Environment = ctx.make_sky_env(sky, false)
	ctx.add_world_env(vp_hdr, env_hdr)

	# Baseline at -Z with energy 1.0.
	ctx.look_camera_dir(cam_hdr, Vector3.FORWARD)
	var img_e1: Image = await ctx.read_viewport(vp_hdr)
	ctx.expect_all_hdr_pixels_valid("pano_hdr_e1_valid", img_e1)
	var lin_nz: Color = ctx.color_srgb_to_linear(c_nz)
	ctx.expect_pixel_rgb("pano_hdr_e1", img_e1, 16, 16, lin_nz, ctx.TOL_HDR)

	# Background energy multiplier = 2.0 doubles linear values.
	env_hdr.background_energy_multiplier = 2.0
	var img_e2: Image = await ctx.read_viewport(vp_hdr)
	ctx.expect_all_hdr_pixels_valid("pano_hdr_e2_valid", img_e2)
	var lin_nz_2 := Color(lin_nz.r * 2.0, lin_nz.g * 2.0, lin_nz.b * 2.0, 1.0)
	ctx.expect_pixel_rgb("pano_hdr_e2", img_e2, 16, 16, lin_nz_2, ctx.TOL_HDR * 2.0)

	# Sky rotation by +90 deg around Y (energy back to 1.0): looking along -Z samples rotated axis.
	env_hdr.background_energy_multiplier = 1.0
	env_hdr.sky_rotation = Vector3(0.0, PI * 0.5, 0.0)
	var img_rot: Image = await ctx.read_viewport(vp_hdr)
	ctx.expect_all_hdr_pixels_valid("pano_hdr_rot_valid", img_rot)
	# Godot rotates the sky by Basis.from_euler(sky_rotation); looking at -Z hits +X or -X.
	# In Godot sky_rotation rotates the sky cubemap/directions by Basis(Y, +90deg)^-1 on view ray:
	# Basis(Y, +PI/2)^T * (0,0,-1) = (1, 0, 0) -> +X!
	var lin_px: Color = ctx.color_srgb_to_linear(c_px)
	var lin_nx: Color = ctx.color_srgb_to_linear(c_nx)
	var rot_px := img_rot.get_pixel(16, 16)
	# Verify exact match to expected +X (not unrotated -Z).
	ctx.expect_color_rgb("pano_sky_rotation_90y", rot_px, lin_px, ctx.TOL_HDR)
	# And rotating by -90 deg around Y gives the opposite side (-X).
	env_hdr.sky_rotation = Vector3(0.0, -PI * 0.5, 0.0)
	var img_rot_neg: Image = await ctx.read_viewport(vp_hdr)
	ctx.expect_pixel_rgb("pano_sky_rotation_neg90y", img_rot_neg, 16, 16, lin_nx, ctx.TOL_HDR)

	# 4. PhysicalSkyMaterial: bluer above than at horizon, darker with sun below horizon.
	var phys_mat := PhysicalSkyMaterial.new()
	phys_mat.use_debanding = false
	var phys_sky := Sky.new()
	phys_sky.sky_material = phys_mat
	var vp_phys: SubViewport = ctx.make_viewport(Vector2i(64, 64), {"use_hdr_2d": true})
	var cam_phys: Camera3D = ctx.make_persp_camera(45.0, Vector3.ZERO, Vector3(0.0, 0.0, -1.0))
	vp_phys.add_child(cam_phys)
	ctx.add_world_env(vp_phys, ctx.make_sky_env(phys_sky, false))

	var phys_sun := DirectionalLight3D.new()
	phys_sun.light_energy = 1.0
	# Sun at 45 deg elevation toward +Z so looking at -Z / +Y is away from the sun glare.
	var day_sun_dir := Vector3(0.0, 0.7071, 0.7071).normalized()
	phys_sun.basis = Basis.looking_at(-day_sun_dir, Vector3.UP)
	vp_phys.add_child(phys_sun)

	# Sample zenith (+Y) vs slightly above horizon along -Z.
	ctx.look_camera_dir(cam_phys, Vector3.UP)
	var img_zenith: Image = await ctx.read_viewport(vp_phys)
	ctx.expect_all_hdr_pixels_valid("phys_zenith_valid", img_zenith)
	var col_zenith := img_zenith.get_pixel(32, 32)

	ctx.look_camera_dir(cam_phys, Vector3(0.0, 0.08, -1.0))
	var img_ph_hor: Image = await ctx.read_viewport(vp_phys)
	ctx.expect_all_hdr_pixels_valid("phys_horizon_valid", img_ph_hor)
	var col_ph_hor := img_ph_hor.get_pixel(32, 32)

	var zenith_blue_ratio := col_zenith.b / maxf(col_zenith.r, 0.0001)
	var hor_blue_ratio := col_ph_hor.b / maxf(col_ph_hor.r, 0.0001)
	ctx.expect_true(
		"phys_bluer_above_than_horizon",
		zenith_blue_ratio > hor_blue_ratio + 0.15,
		"zenith=%s (B/R=%.3f) horizon=%s (B/R=%.3f)" % [
			ctx.fmt_color(col_zenith), zenith_blue_ratio,
			ctx.fmt_color(col_ph_hor), hor_blue_ratio
		],
		"zenith B/R > horizon B/R + 0.15"
	)

	# Move sun below horizon (-20 deg elevation) -> zenith becomes much darker.
	var night_sun_dir := Vector3(0.0, -0.35, 0.9367).normalized()
	phys_sun.basis = Basis.looking_at(-night_sun_dir, Vector3.UP)
	ctx.look_camera_dir(cam_phys, Vector3.UP)
	var img_night: Image = await ctx.read_viewport(vp_phys)
	ctx.expect_all_hdr_pixels_valid("phys_night_valid", img_night)
	var col_night := img_night.get_pixel(32, 32)
	var day_luma: float = ctx.luma(col_zenith)
	var night_luma: float = ctx.luma(col_night)
	ctx.expect_true(
		"phys_darker_below_horizon",
		day_luma > 0.05 and night_luma < day_luma * 0.2,
		"day_luma=%.4f night_luma=%.4f" % [day_luma, night_luma],
		"night_luma < 0.2 * day_luma"
	)
	return true


static func check_sky_shader(ctx) -> bool:
	# 1. Sky shader with EYEDIR, LIGHT0_*, use_half_res_pass, use_quarter_res_pass, AT_CUBEMAP_PASS.
	var shader := Shader.new()
	shader.code = """
shader_type sky;
render_mode use_half_res_pass, use_quarter_res_pass;

void sky() {
	if (AT_CUBEMAP_PASS) {
		// Distinct green cubemap colour so ambient lighting on a sphere proves AT_CUBEMAP_PASS ran.
		COLOR = vec3(0.0, 0.85, 0.10);
	} else if (AT_HALF_RES_PASS) {
		COLOR = vec3(0.50, 0.0, 0.0);
		ALPHA = 1.0;
	} else if (AT_QUARTER_RES_PASS) {
		COLOR = vec3(0.0, 0.60, 0.0);
		ALPHA = 1.0;
	} else {
		float sun_dot = LIGHT0_ENABLED ? max(dot(normalize(EYEDIR), normalize(LIGHT0_DIRECTION)), 0.0) : 0.0;
		float blue_eye = clamp(EYEDIR.y * 0.5 + 0.5, 0.0, 1.0) * 0.35;
		vec3 light_term = LIGHT0_COLOR * LIGHT0_ENERGY * sun_dot * 0.30;
		COLOR = vec3(HALF_RES_COLOR.r, QUARTER_RES_COLOR.g, blue_eye) + light_term;
	}
}
"""
	var smat := ShaderMaterial.new()
	smat.shader = shader
	var sky := Sky.new()
	sky.sky_material = smat
	sky.radiance_size = Sky.RADIANCE_SIZE_128
	sky.process_mode = Sky.PROCESS_MODE_QUALITY

	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 64), {"use_hdr_2d": true})
	var cam: Camera3D = ctx.make_persp_camera(45.0, Vector3(0.0, 0.0, 4.0), Vector3.ZERO)
	vp.add_child(cam)
	var env: Environment = ctx.make_sky_env(sky, true)
	ctx.add_world_env(vp, env)

	# DirectionalLight3D with pure blue light pointing toward -Z (sun at +Z) so looking at -Z has dot=0
	# and looking at +Z has dot=1. Disable diffuse lighting on meshes via light_cull_mask=0 so only sky lights sphere.
	var sun := DirectionalLight3D.new()
	sun.light_color = Color(0.0, 0.0, 1.0, 1.0)
	sun.light_energy = 1.0
	sun.light_cull_mask = 0
	# Light shines toward -Z (default basis), so LIGHT0_DIRECTION = +Z.
	vp.add_child(sun)

	# White diffuse sphere at origin (takes ambient from AT_CUBEMAP_PASS = green, not camera sky!).
	var sphere := MeshInstance3D.new()
	var smesh := SphereMesh.new()
	smesh.radius = 0.65
	smesh.height = 1.3
	sphere.mesh = smesh
	sphere.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp.add_child(sphere)

	# View 1: camera at (0,0,4) looking at -Z.
	# Corner pixel (2, 2) sees sky away from sun (dot(EYEDIR, +Z) < 0 -> sun_dot = 0).
	# Center pixel (32, 32) sees white diffuse sphere lit by AT_CUBEMAP_PASS (green!).
	var img1: Image = await ctx.read_viewport(vp)
	ctx.expect_all_hdr_pixels_valid("sky_shader_v1_valid", img1)

	# Compute exact EYEDIR at pixel (6, 32) (on horizontal midline so EYEDIR.y = 0, blue_eye = 0.175).
	# Wait: pixel y=32 in 64px has ndc_y = -(32.5/64 * 2 - 1) ~ -0.0156; average (6, 31) and (6, 32) -> y=0!
	var sky_mid := (img1.get_pixel(4, 31) + img1.get_pixel(4, 32)) * 0.5
	# HALF_RES_COLOR.r = 0.50, QUARTER_RES_COLOR.g = 0.60, blue_eye = 0.175, sun_dot = 0.
	ctx.expect_color_rgb("sky_shader_half_quarter_eyedir", sky_mid, Color(0.50, 0.60, 0.175, 1.0), 0.025)

	# Sphere center (32, 32) must reflect AT_CUBEMAP_PASS green (G dominant, R near 0)!
	var sph_px := img1.get_pixel(32, 32)
	ctx.expect_true(
		"sky_shader_cubemap_pass_ambient",
		sph_px.g > 0.35 and sph_px.r < 0.05 and sph_px.g > sph_px.b * 3.0,
		ctx.fmt_color(sph_px),
		"green ambient from AT_CUBEMAP_PASS (g > 0.35, r < 0.05)"
	)

	# View 2: hide sphere and look straight at +Z (LIGHT0_DIRECTION) -> sun_dot = 1.0 adds +0.30 to blue!
	sphere.visible = false
	cam.position = Vector3.ZERO
	ctx.look_camera_dir(cam, Vector3.BACK)
	var img2: Image = await ctx.read_viewport(vp)
	ctx.expect_all_hdr_pixels_valid("sky_shader_v2_valid", img2)
	var sun_px := (img2.get_pixel(32, 31) + img2.get_pixel(32, 32)) * 0.5
	# Expected: R=0.50, G=0.60, B=0.175 + 0.30 = 0.475.
	ctx.expect_color_rgb("sky_shader_light0_contribution", sun_px, Color(0.50, 0.60, 0.475, 1.0), 0.025)

	# 2. TIME-dependent sky with PROCESS_MODE_REALTIME (radiance_size 256) changes ambient light over frames.
	var vp_rt: SubViewport = ctx.make_viewport(Vector2i(48, 48), {"use_hdr_2d": true})
	var cam_rt: Camera3D = ctx.make_persp_camera(45.0, Vector3(0.0, 0.0, 3.5), Vector3.ZERO)
	vp_rt.add_child(cam_rt)

	var time_shader := Shader.new()
	time_shader.code = """
shader_type sky;
void sky() {
	float a = TIME * 5.0;
	COLOR = vec3(0.5 + 0.45 * sin(a), 0.5 + 0.45 * cos(a), 0.15);
}
"""
	var tmat := ShaderMaterial.new()
	tmat.shader = time_shader
	var tsky := Sky.new()
	tsky.sky_material = tmat
	tsky.radiance_size = Sky.RADIANCE_SIZE_256
	tsky.process_mode = Sky.PROCESS_MODE_REALTIME
	ctx.add_world_env(vp_rt, ctx.make_sky_env(tsky, true))

	var rt_sphere := MeshInstance3D.new()
	rt_sphere.mesh = smesh
	rt_sphere.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp_rt.add_child(rt_sphere)

	var img_t0: Image = await ctx.read_viewport(vp_rt, 6)
	ctx.expect_all_hdr_pixels_valid("sky_realtime_t0_valid", img_t0)
	var c_t0 := img_t0.get_pixel(24, 24)

	# The colour repeats every 1.26 s, so one later frame can match the first by chance on a
	# slow machine. Take the largest change over several frames.
	var c_t1 := c_t0
	var diff := 0.0
	var t_start := Time.get_ticks_msec()
	while diff <= 0.12 and Time.get_ticks_msec() - t_start < 10000:
		var img_t1: Image = await ctx.read_viewport(vp_rt, 2)
		ctx.expect_all_hdr_pixels_valid("sky_realtime_t1_valid", img_t1)
		c_t1 = img_t1.get_pixel(24, 24)
		diff = Vector2(c_t1.r - c_t0.r, c_t1.g - c_t0.g).length()
	ctx.expect_true(
		"sky_realtime_time_changes_ambient",
		diff > 0.12,
		"t0=%s t1=%s rg_diff=%.4f" % [ctx.fmt_color(c_t0), ctx.fmt_color(c_t1), diff],
		"rg_diff > 0.12 over frames"
	)
	return true


static func check_sky_lighting(ctx) -> bool:
	# Directional panorama: +X red, -X blue, +Y green, other faces dark so no bleed.
	var c_px := Color(1.0, 0.0, 0.0, 1.0)
	var c_nx := Color(0.0, 0.0, 1.0, 1.0)
	var c_py := Color(0.0, 1.0, 0.0, 1.0)
	var c_ny := Color(0.02, 0.02, 0.02, 1.0)
	var c_pz := Color(0.02, 0.02, 0.02, 1.0)
	var c_nz := Color(0.02, 0.02, 0.02, 1.0)
	var pano_dir := _make_directional_panorama(c_px, c_nx, c_py, c_ny, c_pz, c_nz)

	var pano_mat := PanoramaSkyMaterial.new()
	pano_mat.panorama = pano_dir
	var sky := Sky.new()
	sky.sky_material = pano_mat
	sky.radiance_size = Sky.RADIANCE_SIZE_128
	sky.process_mode = Sky.PROCESS_MODE_QUALITY

	# 1. White diffuse sphere coloured by panorama directions.
	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 64), {"use_hdr_2d": true})
	var cam: Camera3D = ctx.make_ortho_camera(2.4, 5.0)
	vp.add_child(cam)
	ctx.add_world_env(vp, ctx.make_sky_env(sky, true))

	var smesh := SphereMesh.new()
	smesh.radius = 1.0
	smesh.height = 2.0
	smesh.radial_segments = 48
	smesh.rings = 24

	var sphere := MeshInstance3D.new()
	sphere.mesh = smesh
	sphere.material_override = ctx.make_diffuse_mat(Color.WHITE)
	vp.add_child(sphere)

	# Ortho size=2.4 on 64x64 -> 1 unit = 26.67 px.
	# Right side (+X normal): px (52, 32); Left side (-X normal): px (12, 32); Top (+Y normal): px (32, 12).
	var img_diff: Image = await ctx.read_viewport(vp, 6)
	ctx.expect_all_hdr_pixels_valid("sky_diffuse_valid", img_diff)
	var px_right: Color = ctx.sample_avg(img_diff, 52, 32, 1)
	var px_left: Color = ctx.sample_avg(img_diff, 12, 32, 1)
	var px_top: Color = ctx.sample_avg(img_diff, 32, 12, 1)
	ctx.expect_true(
		"sky_diffuse_right_red_dominant",
		px_right.r > px_right.b + 0.10 and px_right.r > px_left.r + 0.10,
		"right=%s left=%s" % [ctx.fmt_color(px_right), ctx.fmt_color(px_left)],
		"right (+X) noticeably redder than left (-X)"
	)
	ctx.expect_true(
		"sky_diffuse_left_blue_dominant",
		px_left.b > px_left.r + 0.08 and px_left.b > px_right.b + 0.08,
		"left=%s right=%s" % [ctx.fmt_color(px_left), ctx.fmt_color(px_right)],
		"left (-X) noticeably bluer than right (+X)"
	)
	ctx.expect_true(
		"sky_diffuse_top_green_dominant",
		px_top.g > px_top.r + 0.05 and px_top.g > px_top.b + 0.05,
		"top=%s" % ctx.fmt_color(px_top),
		"top (+Y) noticeably greener"
	)

	# 2. Metal sphere reflection at roughness 0.0 vs 0.6 with a high-contrast spot panorama.
	# Paint a bright red disc centered on +Z (where camera at +Z looking at center of sphere reflects!),
	# surrounded by solid dark blue everywhere else.
	var spot_img := Image.create(128, 64, false, Image.FORMAT_RGBA8)
	for y in range(64):
		var theta := ((float(y) + 0.5) / 64.0) * PI
		var st := sin(theta)
		var ct := cos(theta)
		for x in range(128):
			var phi := ((float(x) + 0.5) / 128.0) * TAU
			var dir := Vector3(st * sin(phi), ct, -st * cos(phi))
			# +Z dot > 0.88 (~28 deg half-angle red spot), rest dark blue.
			if dir.z > 0.88:
				spot_img.set_pixel(x, y, Color(1.0, 0.0, 0.0, 1.0))
			else:
				spot_img.set_pixel(x, y, Color(0.0, 0.05, 0.85, 1.0))
	pano_mat.panorama = ImageTexture.create_from_image(spot_img)

	var metal_mat := StandardMaterial3D.new()
	metal_mat.albedo_color = Color.WHITE
	metal_mat.metallic = 1.0
	metal_mat.roughness = 0.0
	sphere.material_override = metal_mat

	var img_r0: Image = await ctx.read_viewport(vp, 6)
	ctx.expect_all_hdr_pixels_valid("sky_metal_r0_valid", img_r0)
	var r0_center: Color = ctx.sample_avg(img_r0, 32, 32, 1)
	var r0_outer: Color = ctx.sample_avg(img_r0, 48, 32, 1)
	ctx.expect_true(
		"sky_metal_r0_sharp_spot",
		r0_center.r > 0.60 and r0_center.b < 0.15 and r0_outer.b > 0.35 and r0_outer.r < 0.15,
		"center=%s outer=%s" % [ctx.fmt_color(r0_center), ctx.fmt_color(r0_outer)],
		"sharp red center and blue outer at roughness 0"
	)

	metal_mat.roughness = 0.6
	var img_r6: Image = await ctx.read_viewport(vp, 6)
	ctx.expect_all_hdr_pixels_valid("sky_metal_r6_valid", img_r6)
	var r6_center: Color = ctx.sample_avg(img_r6, 32, 32, 1)
	ctx.expect_true(
		"sky_metal_r6_blurred",
		r6_center.r < r0_center.r - 0.15 and r6_center.b > r0_center.b + 0.10,
		"r0_center=%s r6_center=%s" % [ctx.fmt_color(r0_center), ctx.fmt_color(r6_center)],
		"roughness 0.6 blurs red spot with surrounding blue"
	)

	# 3. Radiance sizes 32, 128, 256 with PROCESS_MODE_QUALITY and PROCESS_MODE_INCREMENTAL.
	metal_mat.roughness = 0.0
	var configs := [
		{"name": "rad32_quality", "size": Sky.RADIANCE_SIZE_32, "mode": Sky.PROCESS_MODE_QUALITY, "frames": 4},
		{"name": "rad128_quality", "size": Sky.RADIANCE_SIZE_128, "mode": Sky.PROCESS_MODE_QUALITY, "frames": 4},
		{"name": "rad256_quality", "size": Sky.RADIANCE_SIZE_256, "mode": Sky.PROCESS_MODE_QUALITY, "frames": 4},
		{"name": "rad32_incremental", "size": Sky.RADIANCE_SIZE_32, "mode": Sky.PROCESS_MODE_INCREMENTAL, "frames": 9},
		{"name": "rad128_incremental", "size": Sky.RADIANCE_SIZE_128, "mode": Sky.PROCESS_MODE_INCREMENTAL, "frames": 9},
		{"name": "rad256_incremental", "size": Sky.RADIANCE_SIZE_256, "mode": Sky.PROCESS_MODE_INCREMENTAL, "frames": 9},
	]
	for cfg in configs:
		sky.radiance_size = cfg["size"]
		sky.process_mode = cfg["mode"]
		var img_cfg: Image = await ctx.read_viewport(vp, cfg["frames"])
		ctx.expect_all_hdr_pixels_valid("sky_%s_valid" % cfg["name"], img_cfg)
		var cc: Color = ctx.sample_avg(img_cfg, 32, 32, 1)
		var co: Color = ctx.sample_avg(img_cfg, 48, 32, 1)
		ctx.expect_true(
			"sky_%s_reflection" % cfg["name"],
			cc.r > 0.50 and cc.b < 0.25 and co.b > 0.30 and co.r < 0.20,
			"center=%s outer=%s" % [ctx.fmt_color(cc), ctx.fmt_color(co)],
			"red spot at center and blue outer"
		)

	# 4. Changing sky at run time reaches the reflection.
	var green_pano: ImageTexture = ctx.make_solid_texture(32, 16, Color(0.10, 0.90, 0.15, 1.0))
	pano_mat.panorama = green_pano
	var img_changed: Image = await ctx.read_viewport(vp, 9)
	ctx.expect_all_hdr_pixels_valid("sky_runtime_change_valid", img_changed)
	var c_chg: Color = ctx.sample_avg(img_changed, 32, 32, 1)
	ctx.expect_true(
		"sky_runtime_change_reaches_reflection",
		c_chg.g > 0.50 and c_chg.r < 0.10 and c_chg.b < 0.10,
		ctx.fmt_color(c_chg),
		"green reflection after runtime sky panorama swap"
	)
	return true
