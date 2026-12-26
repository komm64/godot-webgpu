extends RefCounted
## Global illumination and reflection checks: SDFGI, VoxelGI, ReflectionProbe, and Sky.

# Margin constants (calibrated to ~half of Vulkan's observed change).
const SDFGI_BOUNCE_MARGIN := 0.45
const SDFGI_CHROMA_MARGIN := 0.40
const SDFGI_FAR_TOL := 0.03

const VGI_BOUNCE_MARGIN := 0.40
const VGI_CHROMA_MARGIN := 0.40
const VGI_FAR_TOL := 0.03

const SKY_REFL_MARGIN := 0.40
const SKY_RAD_MARGIN := 0.40
const SKY_CHROMA_MARGIN := 0.20
const SKY_UNSHADED_TOL := 0.02

const PROBE_REFL_MARGIN := 0.45
const PROBE_CHROMA_MARGIN := 0.40
const PROBE_FAR_TOL := 0.02


static func check_sdfgi(ctx) -> bool:
	if not ctx.supports_sdfgi():
		ctx.skip_check("SDFGI needs 512 compute invocations per workgroup")
		return true

	# Emissive green box hovering over a matte white floor; SDFGI lights the floor green.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 64))
	var bg := Color(0.05, 0.05, 0.08, 1.0)
	var env: Environment = ctx.make_flat_env(bg)
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.08, 0.08, 0.08, 1.0)
	env.ambient_light_energy = 1.0
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 2.2, 6.0), Vector3(0.0, 0.6, 0.0))
	vp.add_child(cam)

	var floor_mi := MeshInstance3D.new()
	var fmesh := PlaneMesh.new()
	fmesh.size = Vector2(18.0, 18.0)
	floor_mi.mesh = fmesh
	floor_mi.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	floor_mi.material_override = ctx.make_diffuse_mat(Color(0.95, 0.95, 0.95, 1.0))
	vp.add_child(floor_mi)

	var box_mi := MeshInstance3D.new()
	var bmesh := BoxMesh.new()
	bmesh.size = Vector3(2.4, 1.0, 2.4)
	box_mi.mesh = bmesh
	box_mi.position = Vector3(0.0, 2.0, 0.0)
	box_mi.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	box_mi.material_override = ctx.make_emissive_mat(Color(0.05, 1.0, 0.1, 1.0), 8.0)
	vp.add_child(box_mi)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("sdfgi_off_valid", img_off)

	env.sdfgi_enabled = true
	env.sdfgi_use_occlusion = false
	env.sdfgi_read_sky_light = false
	env.sdfgi_bounce_feedback = 0.5
	env.sdfgi_cascades = 4
	env.sdfgi_min_cell_size = 0.2
	env.sdfgi_energy = 1.5
	env.sdfgi_y_scale = Environment.SDFGI_Y_SCALE_100_PERCENT

	# Wait up to 60 frames for SDFGI cascades and probes to converge.
	var img_on: Image = await ctx.read_viewport(vp, 50)
	ctx.expect_all_pixels_valid("sdfgi_on_valid", img_on)

	# Floor directly under the box projects around (48, 48); top-left (6, 4) is background.
	var floor_off: Color = ctx.sample_avg(img_off, 48, 48, 2)
	var floor_on: Color = ctx.sample_avg(img_on, 48, 48, 2)
	var dg := floor_on.g - floor_off.g
	var dr := floor_on.r - floor_off.r
	ctx.expect_true(
		"sdfgi_floor_lit_green",
		dg >= SDFGI_BOUNCE_MARGIN and (dg - dr) >= SDFGI_CHROMA_MARGIN,
		"floor_on=%s floor_off=%s dg=%.4f dr=%.4f" % [
			ctx.fmt_color(floor_on), ctx.fmt_color(floor_off), dg, dr
		],
		"dg >= %.4f and dg-dr >= %.4f" % [SDFGI_BOUNCE_MARGIN, SDFGI_CHROMA_MARGIN]
	)
	ctx.expect_color_rgb(
		"sdfgi_far_bg_unchanged",
		ctx.sample_avg(img_on, 6, 4, 1),
		ctx.sample_avg(img_off, 6, 4, 1),
		SDFGI_FAR_TOL
	)

	env.sdfgi_enabled = false
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("sdfgi_off_restored", img_restored, img_off, ctx.TOL_8BIT)
	return true


static func check_voxel_gi(ctx) -> bool:
	# Bake a small VoxelGI at runtime over a matte white floor and an emissive red box.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 64))
	var bg := Color(0.05, 0.05, 0.08, 1.0)
	var env: Environment = ctx.make_flat_env(bg)
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.08, 0.08, 0.08, 1.0)
	env.ambient_light_energy = 1.0
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 2.2, 6.0), Vector3(0.0, 0.6, 0.0))
	vp.add_child(cam)

	var gi_root := Node3D.new()
	vp.add_child(gi_root)

	var floor_mi := MeshInstance3D.new()
	var fmesh := PlaneMesh.new()
	fmesh.size = Vector2(12.0, 12.0)
	floor_mi.mesh = fmesh
	floor_mi.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	floor_mi.material_override = ctx.make_diffuse_mat(Color(0.95, 0.95, 0.95, 1.0))
	gi_root.add_child(floor_mi)

	var box_mi := MeshInstance3D.new()
	var bmesh := BoxMesh.new()
	bmesh.size = Vector3(2.4, 1.0, 2.4)
	box_mi.mesh = bmesh
	box_mi.position = Vector3(0.0, 2.0, 0.0)
	box_mi.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	box_mi.material_override = ctx.make_emissive_mat(Color(1.0, 0.1, 0.05, 1.0), 8.0)
	gi_root.add_child(box_mi)

	var vgi := VoxelGI.new()
	vgi.size = Vector3(14.0, 8.0, 14.0)
	vgi.position = Vector3(0.0, 1.5, 0.0)
	vgi.subdiv = VoxelGI.SUBDIV_64
	vgi.visible = false
	vp.add_child(vgi)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("voxel_gi_off_valid", img_off)

	if not vgi.has_method("bake"):
		ctx.skip_check("VoxelGI.bake is not available")
		return true

	vgi.bake(gi_root, false)
	if vgi.data == null:
		ctx.record_error("voxel_gi_bake", "no data", "VoxelGIData")
		return true

	vgi.data.energy = 1.5
	vgi.data.propagation = 0.7
	vgi.data.use_two_bounces = true
	vgi.visible = true

	var img_on: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("voxel_gi_on_valid", img_on)

	var floor_off: Color = ctx.sample_avg(img_off, 48, 48, 2)
	var floor_on: Color = ctx.sample_avg(img_on, 48, 48, 2)
	var dr := floor_on.r - floor_off.r
	var db := floor_on.b - floor_off.b
	ctx.expect_true(
		"voxel_gi_floor_lit_red",
		dr >= VGI_BOUNCE_MARGIN and (dr - db) >= VGI_CHROMA_MARGIN,
		"floor_on=%s floor_off=%s dr=%.4f db=%.4f" % [
			ctx.fmt_color(floor_on), ctx.fmt_color(floor_off), dr, db
		],
		"dr >= %.4f and dr-db >= %.4f" % [VGI_BOUNCE_MARGIN, VGI_CHROMA_MARGIN]
	)
	ctx.expect_color_rgb(
		"voxel_gi_far_bg_unchanged",
		ctx.sample_avg(img_on, 6, 4, 1),
		ctx.sample_avg(img_off, 6, 4, 1),
		VGI_FAR_TOL
	)

	vgi.visible = false
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("voxel_gi_off_restored", img_restored, img_off, ctx.TOL_8BIT)
	return true


static func check_reflection_probe_and_sky(ctx) -> bool:
	# 1. Constant sky reflections and radiance across REALTIME, QUALITY, and INCREMENTAL.
	var vp_sky: SubViewport = ctx.make_viewport(Vector2i(96, 32))
	var env_sky: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0))
	ctx.add_world_env(vp_sky, env_sky)
	vp_sky.add_child(ctx.make_ortho_camera(2.0, 5.0))
	# Ortho height=2, aspect=3 -> X in [-3, 3], Y in [-1, 1].
	# Left quad at x=-2 (px x=16): smooth metallic (sky reflection).
	# Mid quad at x=0 (px x=48): rough diffuse (sky radiance/ambient).
	# Right quad at x=+2 (px x=80): unshaded reference (unaffected by sky lighting).
	var q_metal := MeshInstance3D.new()
	q_metal.mesh = ctx.make_quad_mesh(1.5, 1.5)
	q_metal.position = Vector3(-2.0, 0.0, 0.0)
	var mat_metal := StandardMaterial3D.new()
	mat_metal.albedo_color = Color(0.95, 0.95, 0.95, 1.0)
	mat_metal.metallic = 1.0
	mat_metal.roughness = 0.02
	q_metal.material_override = mat_metal
	vp_sky.add_child(q_metal)

	var q_diff := MeshInstance3D.new()
	q_diff.mesh = ctx.make_quad_mesh(1.5, 1.5)
	q_diff.position = Vector3(0.0, 0.0, 0.0)
	q_diff.material_override = ctx.make_diffuse_mat(Color(0.95, 0.95, 0.95, 1.0))
	vp_sky.add_child(q_diff)

	var ref_col := Color(0.35, 0.2, 0.65, 1.0)
	var q_ref := MeshInstance3D.new()
	q_ref.mesh = ctx.make_quad_mesh(1.5, 1.5)
	q_ref.position = Vector3(2.0, 0.0, 0.0)
	q_ref.material_override = ctx.make_unshaded_mat(ref_col)
	vp_sky.add_child(q_ref)

	var img_sky_off: Image = await ctx.read_viewport(vp_sky)
	ctx.expect_all_pixels_valid("sky_off_valid", img_sky_off)

	var sky_sh := Shader.new()
	sky_sh.code = """
shader_type sky;
uniform vec3 sky_col = vec3(0.8, 0.25, 0.1);
void sky() { COLOR = sky_col; }
"""
	var sky_mat := ShaderMaterial.new()
	sky_mat.shader = sky_sh

	var proc_modes: Array[Dictionary] = [
		{"name": "realtime", "mode": Sky.PROCESS_MODE_REALTIME, "col": Vector3(0.85, 0.15, 0.1), "ch": 0},
		{"name": "quality", "mode": Sky.PROCESS_MODE_QUALITY, "col": Vector3(0.1, 0.85, 0.15), "ch": 1},
		{"name": "incremental", "mode": Sky.PROCESS_MODE_INCREMENTAL, "col": Vector3(0.1, 0.2, 0.85), "ch": 2},
	]
	for pm in proc_modes:
		var sky := Sky.new()
		sky.sky_material = sky_mat
		sky.process_mode = pm["mode"]
		# Real-time mode always uses 256. The other modes are slow at that size on SwiftShader.
		sky.radiance_size = Sky.RADIANCE_SIZE_256 if pm["mode"] == Sky.PROCESS_MODE_REALTIME else Sky.RADIANCE_SIZE_64
		sky_mat.set_shader_parameter("sky_col", pm["col"])

		env_sky.sky = sky
		env_sky.background_mode = Environment.BG_SKY
		env_sky.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
		env_sky.ambient_light_sky_contribution = 1.0
		env_sky.ambient_light_energy = 1.0
		env_sky.reflected_light_source = Environment.REFLECTION_SOURCE_SKY

		# Incremental mode refines radiance over multiple frames.
		var wait_n := 16 if pm["mode"] == Sky.PROCESS_MODE_INCREMENTAL else 8
		var img_s: Image = await ctx.read_viewport(vp_sky, wait_n)
		ctx.expect_all_pixels_valid("sky_%s_valid" % pm["name"], img_s)

		var m_off: Color = ctx.sample_avg(img_sky_off, 16, 16, 2)
		var m_on: Color = ctx.sample_avg(img_s, 16, 16, 2)
		var d_off: Color = ctx.sample_avg(img_sky_off, 48, 16, 2)
		var d_on: Color = ctx.sample_avg(img_s, 48, 16, 2)
		var r_on: Color = ctx.sample_avg(img_s, 80, 16, 2)
		var ch: int = pm["ch"]
		var other: int = (ch + 1) % 3
		ctx.expect_true(
			"sky_%s_reflection" % pm["name"],
			m_on[ch] - m_off[ch] >= SKY_REFL_MARGIN and m_on[ch] - m_on[other] >= SKY_CHROMA_MARGIN,
			"metal=%s off=%s" % [ctx.fmt_color(m_on), ctx.fmt_color(m_off)],
			"ch%d gain >= %.2f and > ch%d + %.2f" % [ch, SKY_REFL_MARGIN, other, SKY_CHROMA_MARGIN]
		)
		ctx.expect_true(
			"sky_%s_radiance" % pm["name"],
			d_on[ch] - d_off[ch] >= SKY_RAD_MARGIN and d_on[ch] - d_on[other] >= SKY_CHROMA_MARGIN,
			"diff=%s off=%s" % [ctx.fmt_color(d_on), ctx.fmt_color(d_off)],
			"ch%d gain >= %.2f and > ch%d + %.2f" % [ch, SKY_RAD_MARGIN, other, SKY_CHROMA_MARGIN]
		)
		ctx.expect_color_rgb("sky_%s_unshaded_unchanged" % pm["name"], r_on, ref_col, SKY_UNSHADED_TOL)

		# Switch sky off and verify exact restoration.
		env_sky.background_mode = Environment.BG_COLOR
		env_sky.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
		env_sky.ambient_light_energy = 0.0
		env_sky.ambient_light_sky_contribution = 0.0
		env_sky.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
		env_sky.sky = null
		var img_s_rest: Image = await ctx.read_viewport(vp_sky)
		ctx.expect_images_close("sky_%s_restored" % pm["name"], img_s_rest, img_sky_off, ctx.TOL_8BIT)

	# 2. ReflectionProbe: UPDATE_ONCE and UPDATE_ALWAYS.
	var vp_p: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var env_p: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0))
	# Provide dim ambient light so Forward+ specular occlusion does not zero out
	# reflections on pure metallic surfaces (diffuse on metallic=1.0 remains 0).
	env_p.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env_p.ambient_light_color = Color(0.3, 0.3, 0.3, 1.0)
	env_p.ambient_light_energy = 1.0
	ctx.add_world_env(vp_p, env_p)
	vp_p.add_child(ctx.make_ortho_camera(2.0, 4.0))

	# Metallic quad at x=-0.9 facing +Z (reflects backdrop behind camera at z=+7).
	var p_metal := MeshInstance3D.new()
	p_metal.mesh = ctx.make_quad_mesh(1.4, 1.4)
	p_metal.position = Vector3(-0.9, 0.0, 0.0)
	var pm_mat := StandardMaterial3D.new()
	pm_mat.albedo_color = Color(0.95, 0.95, 0.95, 1.0)
	pm_mat.metallic = 1.0
	pm_mat.roughness = 0.02
	p_metal.material_override = pm_mat
	vp_p.add_child(p_metal)

	# Unshaded reference quad at x=+0.9 (must remain unaffected by probe).
	var p_ref := MeshInstance3D.new()
	p_ref.mesh = ctx.make_quad_mesh(1.4, 1.4)
	p_ref.position = Vector3(0.9, 0.0, 0.0)
	p_ref.material_override = ctx.make_unshaded_mat(ref_col)
	vp_p.add_child(p_ref)

	# Large emissive wall behind the camera (z = +7, facing -Z) visible only to the probe.
	var backdrop := MeshInstance3D.new()
	backdrop.mesh = ctx.make_quad_mesh(30.0, 30.0)
	backdrop.position = Vector3(0.0, 0.0, 7.0)
	var bd_mat: StandardMaterial3D = ctx.make_emissive_mat(Color(1.0, 0.1, 0.1, 1.0), 2.0)
	bd_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	backdrop.material_override = bd_mat
	vp_p.add_child(backdrop)

	var probe := ReflectionProbe.new()
	probe.size = Vector3(18.0, 18.0, 18.0)
	probe.position = Vector3(0.0, 0.0, 0.0)
	probe.interior = true
	probe.ambient_mode = ReflectionProbe.AMBIENT_DISABLED
	probe.intensity = 1.0
	probe.max_distance = 20.0
	probe.visible = false
	vp_p.add_child(probe)

	var img_p_off: Image = await ctx.read_viewport(vp_p)
	ctx.expect_all_pixels_valid("probe_off_valid", img_p_off)
	var pm_off: Color = ctx.sample_avg(img_p_off, 18, 16, 2)

	# (a) UPDATE_ONCE: captures red, then ignores change to blue.
	bd_mat.emission = Color(1.0, 0.1, 0.1, 1.0)
	probe.update_mode = ReflectionProbe.UPDATE_ONCE
	probe.visible = true
	var img_once_red: Image = await ctx.read_viewport(vp_p, 8)
	ctx.expect_all_pixels_valid("probe_once_red_valid", img_once_red)
	var po_red: Color = ctx.sample_avg(img_once_red, 18, 16, 2)
	ctx.expect_true(
		"probe_once_captures_red",
		po_red.r - pm_off.r >= PROBE_REFL_MARGIN and po_red.r - po_red.b >= PROBE_CHROMA_MARGIN,
		"got=%s off=%s" % [ctx.fmt_color(po_red), ctx.fmt_color(pm_off)],
		"r gain >= %.2f and r-b >= %.2f" % [PROBE_REFL_MARGIN, PROBE_CHROMA_MARGIN]
	)
	ctx.expect_color_rgb("probe_once_ref_unchanged", ctx.sample_avg(img_once_red, 46, 16, 2), ref_col, PROBE_FAR_TOL)

	# Change backdrop to blue; UPDATE_ONCE must retain the red capture.
	bd_mat.emission = Color(0.1, 0.1, 1.0, 1.0)
	var img_once_still: Image = await ctx.read_viewport(vp_p, 8)
	var po_still: Color = ctx.sample_avg(img_once_still, 18, 16, 2)
	ctx.expect_color_rgb("probe_once_retains_capture", po_still, po_red, ctx.TOL_8BIT)

	probe.visible = false
	var img_once_rest: Image = await ctx.read_viewport(vp_p)
	ctx.expect_images_close("probe_once_restored", img_once_rest, img_p_off, ctx.TOL_8BIT)

	# (b) UPDATE_ALWAYS: captures red, then dynamically updates to blue.
	bd_mat.emission = Color(1.0, 0.1, 0.1, 1.0)
	probe.update_mode = ReflectionProbe.UPDATE_ALWAYS
	probe.visible = true
	var img_alw_red: Image = await ctx.read_viewport(vp_p, 8)
	ctx.expect_all_pixels_valid("probe_always_red_valid", img_alw_red)
	var pa_red: Color = ctx.sample_avg(img_alw_red, 18, 16, 2)
	ctx.expect_true(
		"probe_always_captures_red",
		pa_red.r - pm_off.r >= PROBE_REFL_MARGIN and pa_red.r - pa_red.b >= PROBE_CHROMA_MARGIN,
		"got=%s" % ctx.fmt_color(pa_red),
		"r gain >= %.2f and r-b >= %.2f" % [PROBE_REFL_MARGIN, PROBE_CHROMA_MARGIN]
	)

	bd_mat.emission = Color(0.1, 0.1, 1.0, 1.0)
	var img_alw_blue: Image = await ctx.read_viewport(vp_p, 8)
	ctx.expect_all_pixels_valid("probe_always_blue_valid", img_alw_blue)
	var pa_blue: Color = ctx.sample_avg(img_alw_blue, 18, 16, 2)
	ctx.expect_true(
		"probe_always_updates_to_blue",
		pa_blue.b - pm_off.b >= PROBE_REFL_MARGIN and pa_blue.b - pa_blue.r >= PROBE_CHROMA_MARGIN,
		"got=%s" % ctx.fmt_color(pa_blue),
		"b gain >= %.2f and b-r >= %.2f" % [PROBE_REFL_MARGIN, PROBE_CHROMA_MARGIN]
	)
	ctx.expect_color_rgb("probe_always_ref_unchanged", ctx.sample_avg(img_alw_blue, 46, 16, 2), ref_col, PROBE_FAR_TOL)

	probe.visible = false
	var img_alw_rest: Image = await ctx.read_viewport(vp_p)
	ctx.expect_images_close("probe_always_restored", img_alw_rest, img_p_off, ctx.TOL_8BIT)
	return true
