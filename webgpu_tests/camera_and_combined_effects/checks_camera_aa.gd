extends RefCounted
## Camera attributes (DOF, auto exposure), temporal/screen-space AA (TAA, FSR2,
## FXAA, SMAA), and subsurface scattering + transmittance checks.

# Margin constants (calibrated to ~half of Vulkan's observed change).
const DOF_FAR_SOFTEN_MARGIN := 0.40
const DOF_NEAR_SHARP_MIN := 0.80
const DOF_NEAR_TOL := 0.03

const AUTO_EXP_BRIGHTEN_MARGIN := 0.25

const TAA_STABLE_TOL := 0.12
const FSR2_STABLE_TOL := 0.12
const TEMPORAL_MEAN_TOL := 0.01
const TAA_EDGE_MIN := 40
const FSR2_EDGE_MAX_RATIO := 0.8

const FXAA_INTERMEDIATE_MIN := 35
const SMAA_INTERMEDIATE_MIN := 45

const SSS_SOFTEN_MARGIN := 0.07
const SSS_FLAT_TOL := 0.04
const TRANSMIT_MARGIN := 0.40
const TRANSMIT_FAR_TOL := 0.02


static func _max_horiz_step(img: Image, x0: int, x1: int, y: int) -> float:
	var best := 0.0
	for x in range(x0, x1):
		var a := img.get_pixel(x, y)
		var b := img.get_pixel(x + 1, y)
		var d := absf((a.r + a.g + a.b) - (b.r + b.g + b.b)) / 3.0
		if d > best:
			best = d
	return best


# Pixels between the two flat colours, which only a softened edge has.
static func _count_edge_mix(img: Image, bg_col: Color, fg_col: Color) -> int:
	var n := 0
	for y in range(img.get_height()):
		for x in range(img.get_width()):
			var t := inverse_lerp(bg_col.r, fg_col.r, img.get_pixel(x, y).r)
			if t > 0.1 and t < 0.9:
				n += 1
	return n


static func check_depth_of_field(ctx) -> bool:
	# 1. CameraAttributesPractical far blur: far edge softens, near edge stays sharp.
	var vp: SubViewport = ctx.make_viewport(Vector2i(128, 64))
	var env: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.05, 1.0))
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 0.0, 0.0), Vector3(0.0, 0.0, -10.0))
	vp.add_child(cam)

	# Near dark backdrop on the left at z = -2.3 (in focus, < dof_blur_far_distance) so the
	# near white quad edge is against an in-focus surface rather than the far background.
	var near_bg := MeshInstance3D.new()
	near_bg.mesh = ctx.make_quad_mesh(2.2, 3.0)
	near_bg.position = Vector3(-1.2, 0.0, -2.3)
	near_bg.material_override = ctx.make_unshaded_mat(Color(0.05, 0.05, 0.05, 1.0))
	vp.add_child(near_bg)

	# Near white quad on the left at z = -2.0 (sharp vertical edge inside left half).
	var near_q := MeshInstance3D.new()
	near_q.mesh = ctx.make_quad_mesh(0.9, 1.4)
	near_q.position = Vector3(-1.0, 0.0, -2.0)
	near_q.material_override = ctx.make_unshaded_mat(Color(0.95, 0.95, 0.95, 1.0))
	vp.add_child(near_q)

	# Far white quad on the right at z = -16.0 (vertical edge well past far blur distance).
	var far_q := MeshInstance3D.new()
	far_q.mesh = ctx.make_quad_mesh(7.0, 11.0)
	far_q.position = Vector3(8.0, 0.0, -16.0)
	far_q.material_override = ctx.make_unshaded_mat(Color(0.95, 0.95, 0.95, 1.0))
	vp.add_child(far_q)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("dof_off_valid", img_off)

	var near_step_off := _max_horiz_step(img_off, 16, 56, 32)
	var far_step_off := _max_horiz_step(img_off, 68, 116, 32)

	var attrs := CameraAttributesPractical.new()
	attrs.dof_blur_far_enabled = true
	attrs.dof_blur_far_distance = 5.0
	attrs.dof_blur_far_transition = 2.0
	attrs.dof_blur_amount = 0.25
	cam.attributes = attrs

	var img_on: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("dof_on_valid", img_on)

	var near_step_on := _max_horiz_step(img_on, 16, 56, 32)
	var far_step_on := _max_horiz_step(img_on, 68, 116, 32)
	var far_drop := far_step_off - far_step_on
	ctx.expect_true(
		"dof_far_edge_softens",
		far_drop >= DOF_FAR_SOFTEN_MARGIN,
		"far_drop=%.4f (off=%.4f on=%.4f)" % [far_drop, far_step_off, far_step_on],
		">= %.4f" % DOF_FAR_SOFTEN_MARGIN
	)
	ctx.expect_true(
		"dof_near_edge_stays_sharp",
		near_step_on >= DOF_NEAR_SHARP_MIN and absf(near_step_on - near_step_off) <= DOF_NEAR_TOL,
		"near_on=%.4f near_off=%.4f" % [near_step_on, near_step_off],
		">= %.2f and within %.2f of off" % [DOF_NEAR_SHARP_MIN, DOF_NEAR_TOL]
	)

	attrs.dof_blur_far_enabled = false
	cam.attributes = null
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("dof_off_restored", img_restored, img_off, ctx.TOL_8BIT)

	# 2. CameraAttributesPhysical with auto exposure: a dark scene gets brighter over frames.
	var vp_ae: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var env_ae: Environment = ctx.make_flat_env(Color(0.01, 0.01, 0.01, 1.0))
	ctx.add_world_env(vp_ae, env_ae)

	var cam_ae: Camera3D = ctx.make_ortho_camera(2.0, 5.0)
	var phys := CameraAttributesPhysical.new()
	phys.auto_exposure_enabled = false
	phys.auto_exposure_speed = 12.0
	phys.auto_exposure_scale = 0.4
	phys.auto_exposure_min_exposure_value = -6.0
	phys.auto_exposure_max_exposure_value = 6.0
	cam_ae.attributes = phys
	vp_ae.add_child(cam_ae)

	var dark_sh := Shader.new()
	dark_sh.code = """
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(0.015, 0.015, 0.015); }
"""
	var dark_mat := ShaderMaterial.new()
	dark_mat.shader = dark_sh
	var dark_q := MeshInstance3D.new()
	dark_q.mesh = ctx.make_quad_mesh(4.0, 4.0)
	dark_q.material_override = dark_mat
	vp_ae.add_child(dark_q)

	var img_ae_off: Image = await ctx.read_viewport(vp_ae)
	ctx.expect_all_pixels_valid("auto_exp_off_valid", img_ae_off)
	var luma_off: float = ctx.luma(ctx.sample_avg(img_ae_off, 32, 32, 4))

	phys.auto_exposure_enabled = true
	var t0 := Time.get_ticks_msec()
	var frames_waited := 0
	while Time.get_ticks_msec() - t0 < 400 or frames_waited < 15:
		await RenderingServer.frame_post_draw
		frames_waited += 1
	var img_ae_on: Image = await ctx.read_viewport(vp_ae, 4)
	ctx.expect_all_pixels_valid("auto_exp_on_valid", img_ae_on)
	var luma_on: float = ctx.luma(ctx.sample_avg(img_ae_on, 32, 32, 4))
	var gain := luma_on - luma_off
	ctx.expect_true(
		"auto_exp_dark_scene_brightens",
		gain >= AUTO_EXP_BRIGHTEN_MARGIN,
		"gain=%.4f (off=%.4f on=%.4f)" % [gain, luma_off, luma_on],
		">= %.4f" % AUTO_EXP_BRIGHTEN_MARGIN
	)

	phys.auto_exposure_enabled = false
	var img_ae_rest: Image = await ctx.read_viewport(vp_ae)
	ctx.expect_images_close("auto_exp_off_restored", img_ae_rest, img_ae_off, ctx.TOL_8BIT)
	return true


static func _run_temporal_case(
	ctx, label: String, vp_size: Vector2i, use_taa: bool, scaling_mode: int, scale: float, stable_tol: float
) -> bool:
	var vp: SubViewport = ctx.make_viewport(vp_size)
	var bg_col := Color(0.12, 0.22, 0.38, 1.0)
	var fg_col := Color(0.85, 0.32, 0.18, 1.0)
	ctx.add_world_env(vp, ctx.make_flat_env(bg_col))

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 0.0, 5.0), Vector3.ZERO)
	vp.add_child(cam)

	var box := MeshInstance3D.new()
	var bmesh := BoxMesh.new()
	bmesh.size = Vector3(1.5, 1.5, 0.4)
	box.mesh = bmesh
	box.position = Vector3(-1.3, 0.0, 0.0)
	box.material_override = ctx.make_unshaded_mat(fg_col)
	vp.add_child(box)

	var lx := int(round(vp_size.x * 0.28))
	var rx := int(round(vp_size.x * 0.72))
	var cy := vp_size.y / 2

	# Baseline off.
	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("%s_off_valid" % label, img_off)

	# What the same settings give without the temporal effect: no antialiasing, or bilinear scaling.
	vp.scaling_3d_scale = scale
	var img_plain: Image = await ctx.read_viewport(vp)

	# Enable temporal AA / FSR2.
	vp.use_taa = use_taa
	vp.scaling_3d_mode = scaling_mode

	# Settle still scene.
	var img_s1: Image = await ctx.read_viewport(vp, 20)
	ctx.expect_all_pixels_valid("%s_still1_valid" % label, img_s1)

	ctx.expect_pixel_rgb("%s_flat_fg_exact" % label, img_s1, lx, cy, fg_col, ctx.TOL_8BIT)
	ctx.expect_pixel_rgb("%s_flat_bg_exact" % label, img_s1, rx, cy, bg_col, ctx.TOL_8BIT)

	# TAA smooths the box edges; FSR 2 keeps them sharper than bilinear scaling does.
	var mix_plain := _count_edge_mix(img_plain, bg_col, fg_col)
	var mix_on := _count_edge_mix(img_s1, bg_col, fg_col)
	if use_taa:
		ctx.expect_true(
			"%s_softens_edges" % label,
			mix_on >= mix_plain + TAA_EDGE_MIN,
			"%d mixed pixels (%d without)" % [mix_on, mix_plain],
			">= %d more" % TAA_EDGE_MIN
		)
	else:
		ctx.expect_true(
			"%s_sharper_than_bilinear" % label,
			mix_on > 0 and mix_on <= mix_plain * FSR2_EDGE_MAX_RATIO,
			"%d mixed pixels (bilinear %d)" % [mix_on, mix_plain],
			"> 0 and <= %.2f of bilinear" % FSR2_EDGE_MAX_RATIO
		)

	# Two pictures 5 frames apart are equal within a small tolerance.
	var img_s2: Image = await ctx.read_viewport(vp, 5)
	ctx.expect_all_pixels_valid("%s_still2_valid" % label, img_s2)
	ctx.expect_images_close("%s_stable_5_frames" % label, img_s2, img_s1, stable_tol)
	ctx.expect_images_mean_close("%s_stable_5_frames_mean" % label, img_s2, img_s1, TEMPORAL_MEAN_TOL)

	# Move box to the right; after 30 frames the old left position equals the background (no smear).
	box.position = Vector3(1.3, 0.0, 0.0)
	var img_moved: Image = await ctx.read_viewport(vp, 30)
	ctx.expect_all_pixels_valid("%s_moved_valid" % label, img_moved)
	ctx.expect_pixel_rgb("%s_old_place_clear" % label, img_moved, lx, cy, bg_col, ctx.TOL_8BIT)
	ctx.expect_pixel_rgb("%s_new_place_fg" % label, img_moved, rx, cy, fg_col, ctx.TOL_8BIT)

	# Move box back and switch effect off; picture must equal original baseline within 2/255.
	box.position = Vector3(-1.3, 0.0, 0.0)
	vp.use_taa = false
	vp.scaling_3d_mode = Viewport.SCALING_3D_MODE_BILINEAR
	vp.scaling_3d_scale = 1.0
	var img_restored: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_images_close("%s_off_restored" % label, img_restored, img_off, ctx.TOL_8BIT)
	return true


static func check_taa_and_fsr2(ctx) -> bool:
	if not await _run_temporal_case(ctx, "taa", Vector2i(96, 64), true, Viewport.SCALING_3D_MODE_BILINEAR, 1.0, TAA_STABLE_TOL):
		return false
	# FSR 2 builds an SPD luminance mip pyramid that needs internal size >= 128px on the long axis
	# (256x128 at scale 0.5 -> 128x64 internal).
	if not await _run_temporal_case(ctx, "fsr2", Vector2i(256, 128), false, Viewport.SCALING_3D_MODE_FSR2, 0.5, FSR2_STABLE_TOL):
		return false
	return true


static func check_fxaa_and_smaa(ctx) -> bool:
	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var bg_col := Color(0.1, 0.15, 0.2, 1.0)
	var fg_col := Color(0.9, 0.85, 0.8, 1.0)
	ctx.add_world_env(vp, ctx.make_flat_env(bg_col))
	vp.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var tri := ArrayMesh.new()
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = PackedVector3Array([
		Vector3(-1.0, -1.0, 0.0),
		Vector3(0.6, -1.0, 0.0),
		Vector3(-1.0, 1.0, 0.0),
	])
	tri.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
	var mi := MeshInstance3D.new()
	mi.mesh = tri
	mi.material_override = ctx.make_unshaded_mat(fg_col)
	vp.add_child(mi)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("aa_off_valid", img_off)
	ctx.expect_pixel_rgb("aa_off_flat_fg", img_off, 8, 54, fg_col, ctx.TOL_8BIT)
	ctx.expect_pixel_rgb("aa_off_flat_bg", img_off, 54, 8, bg_col, ctx.TOL_8BIT)

	var bg_luma: float = ctx.luma(bg_col)
	var fg_luma: float = ctx.luma(fg_col)
	var count_intermediate := func(img: Image) -> int:
		var n := 0
		for y in range(2, 62):
			for x in range(2, 62):
				var l: float = ctx.luma(img.get_pixel(x, y))
				if l > bg_luma + 0.04 and l < fg_luma - 0.04:
					n += 1
		return n

	var off_mid: int = count_intermediate.call(img_off)
	ctx.expect_int("aa_off_no_intermediate", off_mid, 0)

	var modes: Array[Dictionary] = [
		{"name": "fxaa", "mode": Viewport.SCREEN_SPACE_AA_FXAA, "min_px": FXAA_INTERMEDIATE_MIN},
		{"name": "smaa", "mode": Viewport.SCREEN_SPACE_AA_SMAA, "min_px": SMAA_INTERMEDIATE_MIN},
	]
	for m in modes:
		vp.screen_space_aa = m["mode"]
		var img_on: Image = await ctx.read_viewport(vp)
		ctx.expect_all_pixels_valid("%s_on_valid" % m["name"], img_on)

		var mid_count: int = count_intermediate.call(img_on)
		ctx.expect_true(
			"%s_edge_has_intermediate" % m["name"],
			mid_count >= m["min_px"],
			"%d pixels" % mid_count,
			">= %d pixels" % m["min_px"]
		)
		ctx.expect_pixel_rgb("%s_flat_fg_exact" % m["name"], img_on, 8, 54, fg_col, ctx.TOL_8BIT)
		ctx.expect_pixel_rgb("%s_flat_bg_exact" % m["name"], img_on, 54, 8, bg_col, ctx.TOL_8BIT)

		vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
		var img_rest: Image = await ctx.read_viewport(vp)
		ctx.expect_images_close("%s_off_restored" % m["name"], img_rest, img_off, ctx.TOL_8BIT)
	return true


static func check_subsurface_and_transmittance(ctx) -> bool:
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	RenderingServer.sub_surface_scattering_set_quality(RenderingServer.SUB_SURFACE_SCATTERING_QUALITY_HIGH)
	RenderingServer.sub_surface_scattering_set_scale(0.5, 0.05)

	# 1. Subsurface scattering: flat areas stay close to off, shadow border becomes softer.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 64))
	var env: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0))
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.15, 0.15, 0.15, 1.0)
	env.ambient_light_energy = 1.0
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(45.0, Vector3(0.0, 0.0, 2.2), Vector3(0.0, 0.0, 0.0))
	vp.add_child(cam)

	var recv := MeshInstance3D.new()
	recv.mesh = ctx.make_quad_mesh(4.0, 3.0)
	recv.position = Vector3(0.0, 0.0, 0.0)
	recv.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	var rmat := StandardMaterial3D.new()
	rmat.albedo_color = Color(0.9, 0.85, 0.8, 1.0)
	rmat.roughness = 1.0
	rmat.metallic = 0.0
	rmat.metallic_specular = 0.0
	rmat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	rmat.subsurf_scatter_enabled = false
	rmat.subsurf_scatter_strength = 1.0
	rmat.subsurf_scatter_skin_mode = false
	recv.material_override = rmat
	vp.add_child(recv)

	var blocker := MeshInstance3D.new()
	var bmesh := BoxMesh.new()
	bmesh.size = Vector3(4.0, 4.0, 0.2)
	blocker.mesh = bmesh
	blocker.position = Vector3(-2.0, 2.4, 2.4)
	blocker.material_override = ctx.make_diffuse_mat(Color(0.5, 0.5, 0.5, 1.0))
	vp.add_child(blocker)

	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 1.0
	dlight.shadow_enabled = true
	dlight.shadow_blur = 0.0
	dlight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	vp.add_child(dlight)
	dlight.look_at_from_position(Vector3(0.0, 3.0, 3.0), Vector3.ZERO, Vector3.UP)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("sss_off_valid", img_off)
	var step_off := _max_horiz_step(img_off, 20, 76, 32)
	var flat_dark_off: Color = ctx.sample_avg(img_off, 14, 32, 2)
	var flat_lit_off: Color = ctx.sample_avg(img_off, 82, 32, 2)

	rmat.subsurf_scatter_enabled = true
	var img_on: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("sss_on_valid", img_on)
	var step_on := _max_horiz_step(img_on, 20, 76, 32)
	var flat_dark_on: Color = ctx.sample_avg(img_on, 14, 32, 2)
	var flat_lit_on: Color = ctx.sample_avg(img_on, 82, 32, 2)
	var soften := step_off - step_on
	ctx.expect_true(
		"sss_shadow_border_softens",
		soften >= SSS_SOFTEN_MARGIN,
		"soften=%.4f (off=%.4f on=%.4f)" % [soften, step_off, step_on],
		">= %.4f" % SSS_SOFTEN_MARGIN
	)
	ctx.expect_color_rgb("sss_flat_dark_close", flat_dark_on, flat_dark_off, SSS_FLAT_TOL)
	ctx.expect_color_rgb("sss_flat_lit_close", flat_lit_on, flat_lit_off, SSS_FLAT_TOL)

	rmat.subsurf_scatter_enabled = false
	var img_rest: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("sss_off_restored", img_rest, img_off, ctx.TOL_8BIT)

	# 2. Subsurface transmittance: backlit thin slab glows through in transmittance colour.
	# Forward+ requires both subsurf_scatter_enabled and subsurf_scatter_transmittance_enabled.
	var vp_tr: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var bg_tr := Color(0.05, 0.05, 0.08, 1.0)
	var env_tr: Environment = ctx.make_flat_env(bg_tr)
	ctx.add_world_env(vp_tr, env_tr)

	var cam_tr: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 0.0, 3.0), Vector3.ZERO)
	vp_tr.add_child(cam_tr)

	var slab := MeshInstance3D.new()
	var smesh := BoxMesh.new()
	smesh.size = Vector3(1.6, 1.6, 0.15)
	slab.mesh = smesh
	var smat := StandardMaterial3D.new()
	smat.albedo_color = Color(0.9, 0.9, 0.9, 1.0)
	smat.roughness = 1.0
	smat.metallic = 0.0
	smat.metallic_specular = 0.0
	smat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	smat.subsurf_scatter_enabled = false
	smat.subsurf_scatter_strength = 0.5
	smat.subsurf_scatter_transmittance_enabled = false
	smat.subsurf_scatter_transmittance_color = Color(1.0, 0.25, 0.1, 1.0)
	smat.subsurf_scatter_transmittance_depth = 3.0
	smat.subsurf_scatter_transmittance_boost = 0.5
	slab.material_override = smat
	vp_tr.add_child(slab)

	var blight := DirectionalLight3D.new()
	blight.light_color = Color.WHITE
	blight.light_energy = 2.0
	blight.shadow_enabled = true
	blight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	blight.directional_shadow_max_distance = 12.0
	vp_tr.add_child(blight)
	blight.look_at_from_position(Vector3(0.0, 0.0, -4.0), Vector3.ZERO, Vector3.UP)

	var img_tr_off: Image = await ctx.read_viewport(vp_tr)
	ctx.expect_all_pixels_valid("transmit_off_valid", img_tr_off)
	var tr_off: Color = ctx.sample_avg(img_tr_off, 32, 32, 2)

	smat.subsurf_scatter_enabled = true
	smat.subsurf_scatter_transmittance_enabled = true
	var img_tr_on: Image = await ctx.read_viewport(vp_tr, 8)
	ctx.expect_all_pixels_valid("transmit_on_valid", img_tr_on)
	var tr_on: Color = ctx.sample_avg(img_tr_on, 32, 32, 2)
	var dr := tr_on.r - tr_off.r
	ctx.expect_true(
		"transmit_backlit_red",
		dr >= TRANSMIT_MARGIN and tr_on.r > tr_on.b + 0.05,
		"on=%s off=%s dr=%.4f" % [ctx.fmt_color(tr_on), ctx.fmt_color(tr_off), dr],
		"dr >= %.4f and r > b + 0.05" % TRANSMIT_MARGIN
	)
	ctx.expect_color_rgb("transmit_bg_unchanged", img_tr_on.get_pixel(4, 4), img_tr_off.get_pixel(4, 4), TRANSMIT_FAR_TOL)

	smat.subsurf_scatter_enabled = false
	smat.subsurf_scatter_transmittance_enabled = false
	var img_tr_rest: Image = await ctx.read_viewport(vp_tr)
	ctx.expect_images_close("transmit_off_restored", img_tr_rest, img_tr_off, ctx.TOL_8BIT)
	return true
