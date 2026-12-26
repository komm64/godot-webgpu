extends RefCounted
## Screen-space effect checks: SSAO, SSIL, SSR, glow, and volumetric fog.

# Margin constants (calibrated to ~half of Vulkan's observed change).
const SSAO_CORNER_DARKEN_MARGIN := 0.10
const SSAO_FAR_TOL := 0.03

const SSIL_BOUNCE_MARGIN := 0.12
const SSIL_CHROMA_MARGIN := 0.12
const SSIL_FAR_TOL := 0.03

const SSR_REFLECT_MARGIN := 0.35
const SSR_FAR_TOL := 0.03

const CONTACT_SHADOW_MARGIN := 0.20
const CONTACT_SHADOW_FAR_TOL := 0.03

const GLOW_ADDITIVE_NEAR_MARGIN := 0.40
const GLOW_SCREEN_NEAR_MARGIN := 0.40
const GLOW_SOFTLIGHT_NEAR_MARGIN := 0.06
const GLOW_MIX_NEAR_MARGIN := 0.24
const GLOW_REPLACE_NEAR_MIN := 0.45
const GLOW_REPLACE_FAR_MAX := 0.04
const GLOW_FALLOFF_MARGIN := 0.02
const GLOW_FAR_TOL := 0.04

const VFOG_CONST_MARGIN := 0.20
const VFOG_SHADER_MARGIN := 0.35
const VFOG_FAR_TOL := 0.03


static func check_ssao_and_ssil(ctx) -> bool:
	# 1. SSAO: 90-degree corner of a matte floor (y=0) and vertical wall (z=0) under ambient light.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 64))
	var env: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0))
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.8, 0.8, 0.8, 1.0)
	env.ambient_light_energy = 1.0
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 2.2, 3.2), Vector3(0.0, 0.2, 0.0))
	vp.add_child(cam)

	var matte: StandardMaterial3D = ctx.make_diffuse_mat(Color(0.85, 0.85, 0.85, 1.0))

	var floor_mi := MeshInstance3D.new()
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(10.0, 6.0)
	floor_mi.mesh = floor_mesh
	floor_mi.position = Vector3(0.0, 0.0, 3.0)
	floor_mi.material_override = matte
	vp.add_child(floor_mi)

	var wall_mi := MeshInstance3D.new()
	var wall_mesh := QuadMesh.new()
	wall_mesh.size = Vector2(10.0, 2.4)
	wall_mi.mesh = wall_mesh
	wall_mi.position = Vector3(0.0, 1.2, 0.0)
	wall_mi.material_override = matte
	vp.add_child(wall_mi)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("ssao_off_valid", img_off)

	env.ssao_enabled = true
	env.ssao_radius = 1.5
	env.ssao_intensity = 3.0
	env.ssao_power = 1.5
	env.ssao_detail = 0.5
	env.ssao_horizon = 0.06
	env.ssao_sharpness = 0.98
	env.ssao_light_affect = 0.0

	var img_on: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("ssao_on_valid", img_on)

	# Crease projects near center (48, 36); top-left corner (6, 4) is far from the crease.
	var crease_off: Color = ctx.sample_avg(img_off, 48, 36, 2)
	var crease_on: Color = ctx.sample_avg(img_on, 48, 36, 2)
	var drop: float = ctx.luma(crease_off) - ctx.luma(crease_on)
	ctx.expect_true(
		"ssao_corner_darker",
		drop >= SSAO_CORNER_DARKEN_MARGIN,
		"drop %.4f (off=%.4f, on=%.4f)" % [drop, ctx.luma(crease_off), ctx.luma(crease_on)],
		">= %.4f" % SSAO_CORNER_DARKEN_MARGIN
	)
	ctx.expect_color_rgb(
		"ssao_far_unchanged",
		ctx.sample_avg(img_on, 6, 4, 1),
		ctx.sample_avg(img_off, 6, 4, 1),
		SSAO_FAR_TOL
	)

	env.ssao_enabled = false
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("ssao_off_restored", img_restored, img_off, ctx.TOL_8BIT)

	# 2. SSIL: matte white floor next to a bright red emissive box takes its colour.
	var vp2: SubViewport = ctx.make_viewport(Vector2i(96, 64))
	var env2: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0))
	env2.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env2.ambient_light_color = Color(0.2, 0.2, 0.2, 1.0)
	env2.ambient_light_energy = 1.0
	ctx.add_world_env(vp2, env2)

	var cam2: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 2.0, 4.0), Vector3(0.0, 0.4, 0.0))
	vp2.add_child(cam2)

	var floor2 := MeshInstance3D.new()
	var fmesh2 := PlaneMesh.new()
	fmesh2.size = Vector2(12.0, 12.0)
	floor2.mesh = fmesh2
	floor2.material_override = ctx.make_diffuse_mat(Color(0.95, 0.95, 0.95, 1.0))
	vp2.add_child(floor2)

	var emissive_box := MeshInstance3D.new()
	var bmesh := BoxMesh.new()
	bmesh.size = Vector3(1.6, 1.4, 1.6)
	emissive_box.mesh = bmesh
	emissive_box.position = Vector3(-1.3, 0.7, 0.0)
	emissive_box.material_override = ctx.make_emissive_mat(Color(1.0, 0.05, 0.05, 1.0), 8.0)
	vp2.add_child(emissive_box)

	var img2_off: Image = await ctx.read_viewport(vp2)
	ctx.expect_all_pixels_valid("ssil_off_valid", img2_off)

	env2.ssil_enabled = true
	env2.ssil_radius = 5.0
	env2.ssil_intensity = 2.5
	env2.ssil_sharpness = 0.5
	env2.ssil_normal_rejection = 0.0

	var img2_on: Image = await ctx.read_viewport(vp2, 8)
	ctx.expect_all_pixels_valid("ssil_on_valid", img2_on)

	var near_off: Color = ctx.sample_avg(img2_off, 58, 42, 2)
	var near_on: Color = ctx.sample_avg(img2_on, 58, 42, 2)
	var dr := near_on.r - near_off.r
	var db := near_on.b - near_off.b
	ctx.expect_true(
		"ssil_red_bounce",
		dr >= SSIL_BOUNCE_MARGIN,
		"dr=%.4f (off=%s on=%s)" % [dr, ctx.fmt_color(near_off), ctx.fmt_color(near_on)],
		">= %.4f" % SSIL_BOUNCE_MARGIN
	)
	ctx.expect_true(
		"ssil_red_over_blue",
		(dr - db) >= SSIL_CHROMA_MARGIN,
		"dr-db=%.4f" % (dr - db),
		">= %.4f" % SSIL_CHROMA_MARGIN
	)
	ctx.expect_color_rgb(
		"ssil_far_unchanged",
		ctx.sample_avg(img2_on, 88, 6, 1),
		ctx.sample_avg(img2_off, 88, 6, 1),
		SSIL_FAR_TOL
	)

	env2.ssil_enabled = false
	var img2_restored: Image = await ctx.read_viewport(vp2)
	ctx.expect_images_close("ssil_off_restored", img2_restored, img2_off, ctx.TOL_8BIT)
	return true


static func check_ssr(ctx) -> bool:
	# Smooth metallic floor in front of a bright emissive green box.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 64))
	var env: Environment = ctx.make_flat_env(Color(0.02, 0.02, 0.04, 1.0))
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 1.2, 4.5), Vector3(0.0, 0.2, 0.0))
	vp.add_child(cam)

	var floor_mi := MeshInstance3D.new()
	var fmesh := PlaneMesh.new()
	fmesh.size = Vector2(16.0, 16.0)
	floor_mi.mesh = fmesh
	var fmat := StandardMaterial3D.new()
	fmat.albedo_color = Color(0.9, 0.9, 0.9, 1.0)
	fmat.metallic = 1.0
	fmat.roughness = 0.02
	floor_mi.material_override = fmat
	vp.add_child(floor_mi)

	var box_mi := MeshInstance3D.new()
	var bmesh := BoxMesh.new()
	bmesh.size = Vector3(1.4, 1.8, 0.6)
	box_mi.mesh = bmesh
	box_mi.position = Vector3(0.0, 0.9, -0.5)
	box_mi.material_override = ctx.make_emissive_mat(Color(0.1, 1.0, 0.2, 1.0), 3.0)
	vp.add_child(box_mi)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("ssr_off_valid", img_off)

	env.ssr_enabled = true
	env.ssr_max_steps = 64
	env.ssr_fade_in = 0.05
	env.ssr_fade_out = 2.0
	env.ssr_depth_tolerance = 0.2

	var img_on: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("ssr_on_valid", img_on)

	var refl_off: Color = ctx.sample_avg(img_off, 48, 50, 2)
	var refl_on: Color = ctx.sample_avg(img_on, 48, 50, 2)
	var far_off: Color = ctx.sample_avg(img_off, 10, 50, 2)
	var far_on: Color = ctx.sample_avg(img_on, 10, 50, 2)
	var dg := refl_on.g - refl_off.g
	ctx.expect_true(
		"ssr_floor_reflects_green",
		dg >= SSR_REFLECT_MARGIN and refl_on.g > refl_on.r + 0.1,
		"refl_on=%s refl_off=%s" % [ctx.fmt_color(refl_on), ctx.fmt_color(refl_off)],
		"dg >= %.4f and g > r + 0.1" % SSR_REFLECT_MARGIN
	)
	ctx.expect_color_rgb("ssr_far_floor_unchanged", far_on, far_off, SSR_FAR_TOL)

	env.ssr_enabled = false
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("ssr_off_restored", img_restored, img_off, ctx.TOL_8BIT)
	return true


static func check_contact_shadows(ctx) -> bool:
	const SETTING := "rendering/lights_and_shadows/contact_shadow/"
	var vp: SubViewport = ctx.make_viewport(Vector2i(128, 96))
	ctx.add_world_env(vp, ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0)))
	vp.add_child(ctx.make_persp_camera(50.0, Vector3(0.0, 2.5, 3.5), Vector3.ZERO))

	var matte: StandardMaterial3D = ctx.make_diffuse_mat(Color(0.85, 0.85, 0.85, 1.0))
	var floor_mi := MeshInstance3D.new()
	var floor_mesh := PlaneMesh.new()
	floor_mesh.size = Vector2(12.0, 12.0)
	floor_mi.mesh = floor_mesh
	floor_mi.material_override = matte
	vp.add_child(floor_mi)

	# Without a shadow map shadow, all darkening comes from the screen-space effect.
	var box := MeshInstance3D.new()
	var box_mesh := BoxMesh.new()
	box_mesh.size = Vector3(0.4, 0.4, 0.4)
	box.mesh = box_mesh
	box.position = Vector3(0.0, 0.2, 0.0)
	box.material_override = matte
	box.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	vp.add_child(box)

	# The light comes from the left, so the shadow falls to the right of the box.
	var light := DirectionalLight3D.new()
	light.transform = Transform3D().looking_at(Vector3(1.0, -0.8, 0.0), Vector3.UP)
	light.shadow_enabled = true
	light.shadow_contact_shadows_blur = 0.0
	vp.add_child(light)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("contact_off_valid", img_off)

	ProjectSettings.set_setting(SETTING + "surface_thickness", 0.1)
	ProjectSettings.set_setting(SETTING + "enabled", true)
	for length in 3:
		ProjectSettings.set_setting(SETTING + "shadow_length", length)
		var img_on: Image = await ctx.read_viewport(vp, 8)
		ctx.expect_all_pixels_valid("contact_on_valid_%d" % length, img_on)
		var drop: float = ctx.luma(ctx.sample_avg(img_off, 71, 44, 1)) - ctx.luma(ctx.sample_avg(img_on, 71, 44, 1))
		ctx.expect_true(
			"contact_shadow_length_%d" % length,
			drop >= CONTACT_SHADOW_MARGIN,
			"drop %.4f" % drop,
			">= %.4f" % CONTACT_SHADOW_MARGIN
		)
		ctx.expect_color_rgb(
			"contact_far_unchanged_%d" % length,
			ctx.sample_avg(img_on, 20, 50, 1),
			ctx.sample_avg(img_off, 20, 50, 1),
			CONTACT_SHADOW_FAR_TOL
		)

	ProjectSettings.set_setting(SETTING + "enabled", false)
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("contact_off_restored", img_restored, img_off, ctx.TOL_8BIT)
	return true


static func check_glow(ctx) -> bool:
	# Bright HDR quad near the left side of a 160x64 viewport over a dim background.
	# Ortho height=2.0 -> Y in [-1, 1], X in [-2.5, 2.5].
	# Quad at world X=-1.75 (pixel x=24), size 0.35x0.35 (~11x11 px); far right x=150 is 126 px away.
	var vp: SubViewport = ctx.make_viewport(Vector2i(160, 64))
	var bg := Color(0.12, 0.12, 0.12, 1.0)
	var env: Environment = ctx.make_flat_env(bg)
	env.glow_map = null
	env.glow_hdr_threshold = 1.0
	env.glow_hdr_scale = 2.0
	env.glow_intensity = 1.2
	env.glow_strength = 1.2
	env.glow_bloom = 0.0
	env.glow_mix = 0.4
	env.set_glow_level(0, 1.0)
	env.set_glow_level(1, 1.0)
	env.set_glow_level(2, 1.0)
	env.set_glow_level(3, 0.0)
	env.set_glow_level(4, 0.0)
	env.set_glow_level(5, 0.0)
	env.set_glow_level(6, 0.0)
	ctx.add_world_env(vp, env)

	vp.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var sh := Shader.new()
	sh.code = """
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(6.0, 5.0, 4.0); }
"""
	var mat := ShaderMaterial.new()
	mat.shader = sh
	var q := MeshInstance3D.new()
	q.mesh = ctx.make_quad_mesh(0.35, 0.35)
	q.position = Vector3(-1.75, 0.0, 0.0)
	q.material_override = mat
	vp.add_child(q)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("glow_off_valid", img_off)

	var modes: Array[Dictionary] = [
		{"name": "additive", "mode": Environment.GLOW_BLEND_MODE_ADDITIVE, "margin": GLOW_ADDITIVE_NEAR_MARGIN},
		{"name": "screen", "mode": Environment.GLOW_BLEND_MODE_SCREEN, "margin": GLOW_SCREEN_NEAR_MARGIN},
		{"name": "softlight", "mode": Environment.GLOW_BLEND_MODE_SOFTLIGHT, "margin": GLOW_SOFTLIGHT_NEAR_MARGIN},
		{"name": "replace", "mode": Environment.GLOW_BLEND_MODE_REPLACE, "margin": 0.0},
		{"name": "mix", "mode": Environment.GLOW_BLEND_MODE_MIX, "margin": GLOW_MIX_NEAR_MARGIN},
	]

	for m in modes:
		env.glow_blend_mode = m["mode"]
		env.glow_enabled = true
		var img_on: Image = await ctx.read_viewport(vp)
		ctx.expect_all_pixels_valid("glow_%s_valid" % m["name"], img_on)

		# Quad center is x=24 (half-width ~5.6px -> edge ~30).
		# Sample near=34, mid=46, far=150 along y=32.
		var p_off_near: float = ctx.luma(ctx.sample_avg(img_off, 34, 32, 1))
		var p_near: float = ctx.luma(ctx.sample_avg(img_on, 34, 32, 1))
		var p_mid: float = ctx.luma(ctx.sample_avg(img_on, 46, 32, 1))
		var p_far: float = ctx.luma(ctx.sample_avg(img_on, 150, 32, 1))
		var p_off_far: float = ctx.luma(ctx.sample_avg(img_off, 150, 32, 1))

		if m["mode"] == Environment.GLOW_BLEND_MODE_REPLACE:
			ctx.expect_true(
				"glow_replace_near_bright",
				p_near >= GLOW_REPLACE_NEAR_MIN,
				"%.4f" % p_near,
				">= %.4f" % GLOW_REPLACE_NEAR_MIN
			)
			ctx.expect_true(
				"glow_replace_far_dark",
				p_far <= GLOW_REPLACE_FAR_MAX,
				"far=%.4f" % p_far,
				"<= %.4f" % GLOW_REPLACE_FAR_MAX
			)
		else:
			var delta := p_near - p_off_near
			ctx.expect_true(
				"glow_%s_near_brighter" % m["name"],
				delta >= m["margin"],
				"delta=%.4f (near=%.4f off=%.4f)" % [delta, p_near, p_off_near],
				">= %.4f" % m["margin"]
			)
			# Far away from the bright quad stays close to off (except mix which lerps toward 0).
			if m["mode"] != Environment.GLOW_BLEND_MODE_MIX:
				ctx.expect_true(
					"glow_%s_far_unchanged" % m["name"],
					absf(p_far - p_off_far) <= GLOW_FAR_TOL,
					"far=%.4f off_far=%.4f" % [p_far, p_off_far],
					"within %.4f" % GLOW_FAR_TOL
				)

		# Brightness falls with distance in every blend mode.
		ctx.expect_true(
			"glow_%s_falloff" % m["name"],
			p_near > p_mid + GLOW_FALLOFF_MARGIN and p_mid > p_far + GLOW_FALLOFF_MARGIN,
			"near=%.4f mid=%.4f far=%.4f" % [p_near, p_mid, p_far],
			"near > mid + %.2f > far + %.2f" % [GLOW_FALLOFF_MARGIN, GLOW_FALLOFF_MARGIN]
		)

		env.glow_enabled = false
		var img_restored: Image = await ctx.read_viewport(vp)
		ctx.expect_images_close("glow_%s_restored" % m["name"], img_restored, img_off, ctx.TOL_8BIT)
	return true


static func check_volumetric_fog(ctx) -> bool:
	# Back wall at z = -10, FogVolume occupying only the left half between camera and wall.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 48))
	var env: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.1, 1.0))
	env.volumetric_fog_density = 0.0
	env.volumetric_fog_length = 20.0
	env.volumetric_fog_detail_spread = 1.0
	env.volumetric_fog_temporal_reprojection_enabled = false
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 0.0, 0.0), Vector3(0.0, 0.0, -10.0))
	vp.add_child(cam)

	var wall_col := Color(0.1, 0.12, 0.35, 1.0)
	var wall := MeshInstance3D.new()
	wall.mesh = ctx.make_quad_mesh(30.0, 20.0)
	wall.position = Vector3(0.0, 0.0, -10.0)
	wall.material_override = ctx.make_unshaded_mat(wall_col)
	vp.add_child(wall)

	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 1.5
	vp.add_child(dlight)

	# 1. Constant-density FogMaterial in the left half (x in [-7, -0.8], z in [-8, -2]).
	var fog_vol := FogVolume.new()
	fog_vol.shape = RenderingServer.FOG_VOLUME_SHAPE_BOX
	fog_vol.size = Vector3(6.2, 10.0, 6.0)
	fog_vol.position = Vector3(-3.9, 0.0, -5.0)
	var fmat := FogMaterial.new()
	fmat.density = 1.5
	fmat.albedo = Color(0.95, 0.85, 0.7, 1.0)
	fmat.emission = Color(0.7, 0.6, 0.45, 1.0)
	fmat.edge_fade = 0.05
	fog_vol.material = fmat
	vp.add_child(fog_vol)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("vfog_const_off_valid", img_off)

	env.volumetric_fog_enabled = true
	var img_on: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("vfog_const_on_valid", img_on)

	var left_off: Color = ctx.sample_avg(img_off, 20, 24, 2)
	var left_on: Color = ctx.sample_avg(img_on, 20, 24, 2)
	var right_off: Color = ctx.sample_avg(img_off, 76, 24, 2)
	var right_on: Color = ctx.sample_avg(img_on, 76, 24, 2)
	var dl: float = ctx.luma(left_on) - ctx.luma(left_off)
	ctx.expect_true(
		"vfog_const_left_fogged",
		dl >= VFOG_CONST_MARGIN,
		"dl=%.4f (left_on=%s left_off=%s)" % [dl, ctx.fmt_color(left_on), ctx.fmt_color(left_off)],
		">= %.4f" % VFOG_CONST_MARGIN
	)
	ctx.expect_color_rgb("vfog_const_right_clear", right_on, right_off, VFOG_FAR_TOL)

	env.volumetric_fog_enabled = false
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("vfog_const_restored", img_restored, img_off, ctx.TOL_8BIT)

	# 2. Custom `fog` shader in the same left-half FogVolume producing green fog.
	var fog_sh := Shader.new()
	fog_sh.code = """
shader_type fog;
void fog() {
	DENSITY = 1.5;
	ALBEDO = vec3(0.1, 0.9, 0.2);
	EMISSION = vec3(0.05, 0.75, 0.15);
}
"""
	var fog_smat := ShaderMaterial.new()
	fog_smat.shader = fog_sh
	fog_vol.material = fog_smat

	env.volumetric_fog_enabled = true
	var img_sh_on: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("vfog_shader_on_valid", img_sh_on)

	var sleft_on: Color = ctx.sample_avg(img_sh_on, 20, 24, 2)
	var sright_on: Color = ctx.sample_avg(img_sh_on, 76, 24, 2)
	var dg := sleft_on.g - left_off.g
	ctx.expect_true(
		"vfog_shader_left_green",
		dg >= VFOG_SHADER_MARGIN and sleft_on.g > sleft_on.r + 0.15,
		"left_on=%s dg=%.4f" % [ctx.fmt_color(sleft_on), dg],
		"dg >= %.4f and g > r + 0.15" % VFOG_SHADER_MARGIN
	)
	ctx.expect_color_rgb("vfog_shader_right_clear", sright_on, right_off, VFOG_FAR_TOL)

	env.volumetric_fog_enabled = false
	var img_sh_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_images_close("vfog_shader_restored", img_sh_restored, img_off, ctx.TOL_8BIT)
	return true
