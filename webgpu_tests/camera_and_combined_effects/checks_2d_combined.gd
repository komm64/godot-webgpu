extends RefCounted
## 2D lighting, occluder shadows, normal maps, deterministic GPUParticles2D,
## Label default/MSDF fonts, and combined all-effects resize stress check.

# Margin constants (calibrated to ~half of Vulkan's observed change).
const POINT2D_LIT_MARGIN := 0.45
const DIR2D_LIT_MARGIN := 0.45
const LIGHT2D_SHADOW_TOL := 0.03
const LIGHT2D_MASK_TOL := 0.02
const NORMAL2D_DIFF_MARGIN := 0.45

const LABEL_MIN_FG_PIXELS := 200
const LABEL_MIN_BG_PIXELS := 1000

const COMBINED_FLAT_TOL := 0.12


static func check_lights_2d(ctx) -> bool:
	# 1. PointLight2D and DirectionalLight2D with LightOccluder2D shadows (NONE, PCF5, PCF13)
	# and light masks.
	var vp: SubViewport = ctx.make_viewport(Vector2i(128, 64))
	var mod := CanvasModulate.new()
	mod.color = Color(0.1, 0.1, 0.1, 1.0)
	vp.add_child(mod)

	# Main white surface on light_mask 1 (x=0..96).
	var surf1 := ColorRect.new()
	surf1.position = Vector2(0, 0)
	surf1.size = Vector2(96, 64)
	surf1.color = Color.WHITE
	surf1.light_mask = 1
	vp.add_child(surf1)

	# Right strip on light_mask 2 (x=96..128) — must ignore lights with cull_mask 1.
	var surf2 := ColorRect.new()
	surf2.position = Vector2(96, 0)
	surf2.size = Vector2(32, 64)
	surf2.color = Color.WHITE
	surf2.light_mask = 2
	vp.add_child(surf2)

	# Vertical occluder wall on mask 1 at x = 44..48, y = 4..60 casting shadow to the left.
	var occ := LightOccluder2D.new()
	var poly := OccluderPolygon2D.new()
	poly.polygon = PackedVector2Array([
		Vector2(44, 4),
		Vector2(48, 4),
		Vector2(48, 60),
		Vector2(44, 60),
	])
	occ.occluder = poly
	occ.occluder_light_mask = 1
	vp.add_child(occ)

	# Second occluder wall on mask 2 at x = 116..120, y = 4..60 — ignored by lights with
	# shadow_item_cull_mask = 1 (so x = 104 stays lit under DirectionalLight2D).
	var occ2 := LightOccluder2D.new()
	var poly2 := OccluderPolygon2D.new()
	poly2.polygon = PackedVector2Array([
		Vector2(116, 4),
		Vector2(120, 4),
		Vector2(120, 60),
		Vector2(116, 60),
	])
	occ2.occluder = poly2
	occ2.occluder_light_mask = 2
	vp.add_child(occ2)

	# Solid white 64x64 light texture for PointLight2D.
	var ltex := ImageTexture.create_from_image(
		ctx.make_solid_image(64, 64, Image.FORMAT_RGBA8, Color.WHITE)
	)
	var plight := PointLight2D.new()
	plight.texture = ltex
	plight.texture_scale = 3.0
	plight.position = Vector2(76, 32)
	plight.color = Color(1.0, 0.75, 0.3, 1.0)
	plight.energy = 1.5
	plight.shadow_enabled = true
	plight.shadow_filter_smooth = 2.0
	plight.range_item_cull_mask = 1
	plight.shadow_item_cull_mask = 1
	plight.enabled = false
	vp.add_child(plight)

	var dlight := DirectionalLight2D.new()
	dlight.color = Color(0.25, 0.65, 1.0, 1.0)
	dlight.energy = 1.4
	# Point light rays toward -X (from right to left) so occluder casts shadow to the left.
	dlight.rotation = PI * 0.5
	dlight.shadow_enabled = true
	dlight.shadow_filter_smooth = 2.0
	dlight.range_item_cull_mask = 1
	dlight.shadow_item_cull_mask = 1
	dlight.enabled = false
	vp.add_child(dlight)

	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("lights2d_off_valid", img_off)
	var off_lit: Color = ctx.sample_avg(img_off, 72, 32, 2)
	var off_shad: Color = ctx.sample_avg(img_off, 18, 32, 2)
	var off_mask: Color = ctx.sample_avg(img_off, 112, 32, 2)

	var shadow_filters: Array[Dictionary] = [
		{"name": "none", "filter": Light2D.SHADOW_FILTER_NONE},
		{"name": "pcf5", "filter": Light2D.SHADOW_FILTER_PCF5},
		{"name": "pcf13", "filter": Light2D.SHADOW_FILTER_PCF13},
	]

	for sf in shadow_filters:
		plight.shadow_filter = sf["filter"]
		plight.enabled = true
		var img_p: Image = await ctx.read_viewport(vp)
		ctx.expect_all_pixels_valid("point2d_%s_valid" % sf["name"], img_p)

		var p_lit: Color = ctx.sample_avg(img_p, 72, 32, 2)
		var p_shad: Color = ctx.sample_avg(img_p, 18, 32, 2)
		var p_mask: Color = ctx.sample_avg(img_p, 112, 32, 2)
		ctx.expect_true(
			"point2d_%s_lit" % sf["name"],
			p_lit.r - off_lit.r >= POINT2D_LIT_MARGIN,
			"lit=%s off=%s" % [ctx.fmt_color(p_lit), ctx.fmt_color(off_lit)],
			"r gain >= %.2f" % POINT2D_LIT_MARGIN
		)
		ctx.expect_color_rgb("point2d_%s_shadowed" % sf["name"], p_shad, off_shad, LIGHT2D_SHADOW_TOL)
		ctx.expect_color_rgb("point2d_%s_masked_out" % sf["name"], p_mask, off_mask, LIGHT2D_MASK_TOL)

		plight.enabled = false
		var img_p_rest: Image = await ctx.read_viewport(vp)
		ctx.expect_images_close("point2d_%s_restored" % sf["name"], img_p_rest, img_off, ctx.TOL_8BIT)

	for sf in shadow_filters:
		dlight.shadow_filter = sf["filter"]
		dlight.enabled = true
		var img_d: Image = await ctx.read_viewport(vp)
		ctx.expect_all_pixels_valid("dir2d_%s_valid" % sf["name"], img_d)

		var d_lit: Color = ctx.sample_avg(img_d, 72, 32, 2)
		var d_shad: Color = ctx.sample_avg(img_d, 18, 32, 2)
		var d_unmasked_occ: Color = ctx.sample_avg(img_d, 104, 32, 2)
		ctx.expect_true(
			"dir2d_%s_lit" % sf["name"],
			d_lit.b - off_lit.b >= DIR2D_LIT_MARGIN,
			"lit=%s off=%s" % [ctx.fmt_color(d_lit), ctx.fmt_color(off_lit)],
			"b gain >= %.2f" % DIR2D_LIT_MARGIN
		)
		ctx.expect_color_rgb("dir2d_%s_shadowed" % sf["name"], d_shad, off_shad, LIGHT2D_SHADOW_TOL)
		# DirectionalLight2D ignores light cull masks (per Godot docs) but honors shadow_item_cull_mask:
		# occ2 is on occluder_light_mask 2, so x=104 (left of occ2) must remain lit.
		ctx.expect_true(
			"dir2d_%s_shadow_mask_ignored" % sf["name"],
			d_unmasked_occ.b - off_mask.b >= DIR2D_LIT_MARGIN,
			"got=%s off=%s" % [ctx.fmt_color(d_unmasked_occ), ctx.fmt_color(off_mask)],
			"b gain >= %.2f" % DIR2D_LIT_MARGIN
		)

		dlight.enabled = false
		var img_d_rest: Image = await ctx.read_viewport(vp)
		ctx.expect_images_close("dir2d_%s_restored" % sf["name"], img_d_rest, img_off, ctx.TOL_8BIT)

	# 2. Normal map in a CanvasTexture: right-facing normal receives more light from right-side light.
	var vp_n: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var mod_n := CanvasModulate.new()
	mod_n.color = Color(0.05, 0.05, 0.05, 1.0)
	vp_n.add_child(mod_n)

	var diff_tex := ImageTexture.create_from_image(
		ctx.make_solid_image(64, 32, Image.FORMAT_RGBA8, Color.WHITE)
	)
	var n_img := Image.create(64, 32, false, Image.FORMAT_RGBA8)
	# Left half normal tilted left (-0.9, 0, 0.436) -> (0.05, 0.5, 0.718).
	# Right half normal tilted right (+0.9, 0, 0.436) -> (0.95, 0.5, 0.718).
	n_img.fill_rect(Rect2i(0, 0, 32, 32), Color(0.05, 0.5, 0.72, 1.0))
	n_img.fill_rect(Rect2i(32, 0, 32, 32), Color(0.95, 0.5, 0.72, 1.0))
	var norm_tex := ImageTexture.create_from_image(n_img)

	var ctex := CanvasTexture.new()
	ctex.diffuse_texture = diff_tex
	ctex.normal_texture = null

	var sp_n := Sprite2D.new()
	sp_n.texture = ctex
	sp_n.centered = false
	sp_n.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_n.add_child(sp_n)

	# Directional light coming from the right (+X, low height) -> hits right-tilted normal strongly.
	var nlight := DirectionalLight2D.new()
	nlight.color = Color.WHITE
	nlight.energy = 1.0
	nlight.rotation = PI * 0.5
	nlight.height = 0.2
	vp_n.add_child(nlight)

	var img_n_off: Image = await ctx.read_viewport(vp_n)
	ctx.expect_all_pixels_valid("normal2d_off_valid", img_n_off)

	ctex.normal_texture = norm_tex
	var img_n_on: Image = await ctx.read_viewport(vp_n)
	ctx.expect_all_pixels_valid("normal2d_on_valid", img_n_on)
	var n_left: float = ctx.luma(ctx.sample_avg(img_n_on, 16, 16, 2))
	var n_right: float = ctx.luma(ctx.sample_avg(img_n_on, 48, 16, 2))
	var n_diff := n_right - n_left
	ctx.expect_true(
		"normal2d_facing_side_brighter",
		n_diff >= NORMAL2D_DIFF_MARGIN,
		"right=%.4f left=%.4f diff=%.4f" % [n_right, n_left, n_diff],
		"diff >= %.4f" % NORMAL2D_DIFF_MARGIN
	)

	ctex.normal_texture = null
	var img_n_rest: Image = await ctx.read_viewport(vp_n)
	ctx.expect_images_close("normal2d_off_restored", img_n_rest, img_n_off, ctx.TOL_8BIT)

	# 3. GPUParticles2D with a deterministic shader.
	var vp_pt: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var pt_bg := ColorRect.new()
	pt_bg.size = Vector2(64, 32)
	pt_bg.color = Color.BLACK
	vp_pt.add_child(pt_bg)

	var p_col := Color(0.9, 0.25, 0.75, 1.0)
	var p_sh := Shader.new()
	p_sh.code = """
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xy = vec2(10.0 + float(INDEX) * 14.0, 16.0);
	COLOR = vec4(0.9, 0.25, 0.75, 1.0);
}
void process() {
	TRANSFORM = mat4(1.0);
	TRANSFORM[3].xy = vec2(10.0 + float(INDEX) * 14.0, 16.0);
	COLOR = vec4(0.9, 0.25, 0.75, 1.0);
}
"""
	var p_mat := ShaderMaterial.new()
	p_mat.shader = p_sh

	var gp := GPUParticles2D.new()
	gp.amount = 4
	gp.lifetime = 1.0
	gp.explosiveness = 1.0
	gp.process_material = p_mat
	gp.texture = ImageTexture.create_from_image(
		ctx.make_solid_image(8, 8, Image.FORMAT_RGBA8, Color.WHITE)
	)
	gp.emitting = true
	gp.visible = false
	vp_pt.add_child(gp)

	var img_pt_off: Image = await ctx.read_viewport(vp_pt)
	ctx.expect_all_pixels_valid("particles2d_off_valid", img_pt_off)

	gp.visible = true
	var img_pt_on: Image = await ctx.read_viewport(vp_pt, 10)
	ctx.expect_all_pixels_valid("particles2d_on_valid", img_pt_on)
	for i in range(4):
		var px := 10 + i * 14
		ctx.expect_pixel_rgb("particles2d_p%d" % i, img_pt_on, px, 16, p_col, ctx.TOL_8BIT)
	ctx.expect_pixel_rgb("particles2d_bg", img_pt_on, 32, 4, Color.BLACK, ctx.TOL_8BIT)

	gp.visible = false
	var img_pt_rest: Image = await ctx.read_viewport(vp_pt)
	ctx.expect_images_close("particles2d_off_restored", img_pt_rest, img_pt_off, ctx.TOL_8BIT)

	# 4. Label text drawn with default font and with an MSDF font made in code.
	var vp_lbl: SubViewport = ctx.make_viewport(Vector2i(128, 48))
	var lbl_bg_col := Color(0.08, 0.1, 0.14, 1.0)
	var lbl_fg_col := Color(0.95, 0.85, 0.15, 1.0)
	var lbl_bg := ColorRect.new()
	lbl_bg.size = Vector2(128, 48)
	lbl_bg.color = lbl_bg_col
	vp_lbl.add_child(lbl_bg)

	var lbl := Label.new()
	lbl.text = "HM8W"
	lbl.position = Vector2(8, 4)
	lbl.size = Vector2(112, 40)
	lbl.add_theme_color_override("font_color", lbl_fg_col)
	lbl.add_theme_font_size_override("font_size", 28)
	lbl.visible = false
	vp_lbl.add_child(lbl)

	var img_lbl_off: Image = await ctx.read_viewport(vp_lbl)
	ctx.expect_all_pixels_valid("label_off_valid", img_lbl_off)

	var check_label_pixels := func(tag: String, img: Image) -> void:
		var fg_n := 0
		var bg_n := 0
		for y in range(4, 44):
			for x in range(8, 120):
				var c := img.get_pixel(x, y)
				if (
					absf(c.r - lbl_fg_col.r) <= ctx.TOL_8BIT
					and absf(c.g - lbl_fg_col.g) <= ctx.TOL_8BIT
					and absf(c.b - lbl_fg_col.b) <= ctx.TOL_8BIT
				):
					fg_n += 1
				elif (
					absf(c.r - lbl_bg_col.r) <= ctx.TOL_8BIT
					and absf(c.g - lbl_bg_col.g) <= ctx.TOL_8BIT
					and absf(c.b - lbl_bg_col.b) <= ctx.TOL_8BIT
				):
					bg_n += 1
		ctx.expect_true("%s_fg_pixels" % tag, fg_n >= LABEL_MIN_FG_PIXELS, str(fg_n), ">= %d" % LABEL_MIN_FG_PIXELS)
		ctx.expect_true("%s_bg_pixels" % tag, bg_n >= LABEL_MIN_BG_PIXELS, str(bg_n), ">= %d" % LABEL_MIN_BG_PIXELS)

	lbl.visible = true
	var img_lbl_def: Image = await ctx.read_viewport(vp_lbl)
	ctx.expect_all_pixels_valid("label_default_valid", img_lbl_def)
	check_label_pixels.call("label_default", img_lbl_def)

	# Try creating an MSDF FontFile from the built-in fallback font data.
	var fb_font := ThemeDB.fallback_font
	if fb_font is FontFile and not (fb_font as FontFile).data.is_empty():
		var msdf_font := FontFile.new()
		msdf_font.data = (fb_font as FontFile).data
		msdf_font.multichannel_signed_distance_field = true
		msdf_font.msdf_pixel_range = 8
		msdf_font.msdf_size = 48
		lbl.add_theme_font_override("font", msdf_font)
		var img_lbl_msdf: Image = await ctx.read_viewport(vp_lbl)
		ctx.expect_all_pixels_valid("label_msdf_valid", img_lbl_msdf)
		check_label_pixels.call("label_msdf", img_lbl_msdf)
	else:
		ctx.skip_part("MSDF label", "the fallback font has no font data")

	lbl.visible = false
	var img_lbl_rest: Image = await ctx.read_viewport(vp_lbl)
	ctx.expect_images_close("label_off_restored", img_lbl_rest, img_lbl_off, ctx.TOL_8BIT)
	return true


static func check_all_together(ctx) -> bool:
	# SSAO, SSR, glow, fog, SDFGI, TAA, and shadows all enabled in one viewport resized
	# through five sizes, read as linear half floats, which can hold NaN, infinity and
	# negative values (an 8-bit picture cannot); at the end every pixel is valid and known flat areas are within
	# a wide tolerance of their expected values.
	var sizes: Array[Vector2i] = [
		Vector2i(96, 64),
		Vector2i(137, 89),
		Vector2i(80, 60),
		Vector2i(160, 100),
		Vector2i(128, 96),
	]
	var vp: SubViewport = ctx.make_viewport(sizes[0], {"use_taa": true, "use_hdr_2d": true})

	var env: Environment = ctx.make_flat_env(Color(0.08, 0.1, 0.14, 1.0))
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.25, 0.25, 0.25, 1.0)
	env.ambient_light_energy = 1.0

	env.ssao_enabled = true
	env.ssao_radius = 1.0
	env.ssao_intensity = 2.0

	env.ssr_enabled = true
	env.ssr_max_steps = 32

	env.glow_enabled = true
	env.glow_hdr_threshold = 1.5
	env.glow_intensity = 0.8
	env.glow_strength = 1.0
	env.set_glow_level(0, 1.0)
	env.set_glow_level(1, 0.75)
	env.set_glow_level(2, 0.5)
	env.set_glow_level(3, 0.0)
	env.set_glow_level(4, 0.0)
	env.set_glow_level(5, 0.0)
	env.set_glow_level(6, 0.0)

	env.fog_enabled = true
	env.fog_mode = Environment.FOG_MODE_DEPTH
	env.fog_light_color = Color(0.5, 0.55, 0.65, 1.0)
	env.fog_density = 0.5
	env.fog_depth_begin = 8.0
	env.fog_depth_end = 25.0

	env.volumetric_fog_enabled = true
	env.volumetric_fog_density = 0.0
	env.volumetric_fog_length = 20.0
	env.volumetric_fog_temporal_reprojection_enabled = false

	env.sdfgi_enabled = ctx.supports_sdfgi()
	if not env.sdfgi_enabled:
		ctx.skip_part("SDFGI", "it needs 512 compute invocations per workgroup")
	env.sdfgi_read_sky_light = false
	env.sdfgi_cascades = 4
	env.sdfgi_min_cell_size = 0.25
	ctx.add_world_env(vp, env)

	var cam: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 2.0, 5.5), Vector3(0.0, 0.5, 0.0))
	vp.add_child(cam)

	# Matte floor receiving shadows, SSAO, and SDFGI.
	var floor_mi := MeshInstance3D.new()
	var fmesh := PlaneMesh.new()
	fmesh.size = Vector2(18.0, 18.0)
	floor_mi.mesh = fmesh
	floor_mi.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	floor_mi.material_override = ctx.make_diffuse_mat(Color(0.85, 0.85, 0.85, 1.0))
	vp.add_child(floor_mi)

	# Smooth metallic strip for SSR.
	var metal_mi := MeshInstance3D.new()
	metal_mi.mesh = PlaneMesh.new()
	(metal_mi.mesh as PlaneMesh).size = Vector2(3.0, 3.0)
	metal_mi.position = Vector3(0.0, 0.02, 1.2)
	var mmat := StandardMaterial3D.new()
	mmat.albedo_color = Color(0.9, 0.9, 0.9, 1.0)
	mmat.metallic = 1.0
	mmat.roughness = 0.05
	metal_mi.material_override = mmat
	vp.add_child(metal_mi)

	# Emissive box driving SDFGI, SSR, glow, and casting shadows.
	var box_mi := MeshInstance3D.new()
	var bmesh := BoxMesh.new()
	bmesh.size = Vector3(1.2, 1.2, 1.2)
	box_mi.mesh = bmesh
	box_mi.position = Vector3(0.0, 1.1, -0.6)
	box_mi.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	box_mi.material_override = ctx.make_emissive_mat(Color(0.2, 0.95, 0.3, 1.0), 3.0)
	vp.add_child(box_mi)

	# Localized FogVolume on the far left behind the box.
	var fvol := FogVolume.new()
	fvol.size = Vector3(3.0, 3.0, 3.0)
	fvol.position = Vector3(-3.0, 1.5, -2.5)
	var fm := FogMaterial.new()
	fm.density = 1.0
	fm.albedo = Color(0.8, 0.8, 0.9, 1.0)
	fvol.material = fm
	vp.add_child(fvol)

	# Shadow-casting directional light.
	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 1.2
	dlight.shadow_enabled = true
	vp.add_child(dlight)
	dlight.look_at_from_position(Vector3(3.0, 5.0, 3.0), Vector3.ZERO, Vector3.UP)

	# Two known flat unshaded reference patches close to the camera (in top-left and top-right),
	# below glow threshold and closer than depth fog begin.
	var flat_a_col := Color(0.2, 0.55, 0.85, 1.0)
	var flat_b_col := Color(0.75, 0.25, 0.3, 1.0)
	var flat_a := MeshInstance3D.new()
	flat_a.mesh = ctx.make_quad_mesh(0.55, 0.45)
	flat_a.position = Vector3(-0.75, 0.48, -1.5)
	flat_a.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	flat_a.material_override = ctx.make_unshaded_mat(flat_a_col)
	cam.add_child(flat_a)

	var flat_b := MeshInstance3D.new()
	flat_b.mesh = ctx.make_quad_mesh(0.55, 0.45)
	flat_b.position = Vector3(0.75, 0.48, -1.5)
	flat_b.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	flat_b.material_override = ctx.make_unshaded_mat(flat_b_col)
	cam.add_child(flat_b)

	# Resize through all five sizes.
	var img_final: Image = null
	for i in range(sizes.size()):
		vp.size = sizes[i]
		var wait_n := 16 if i == sizes.size() - 1 else 6
		var img_step: Image = await ctx.read_viewport(vp, wait_n)
		ctx.expect_size("all_together_size_%d" % i, img_step, sizes[i])
		ctx.expect_all_pixels_valid("all_together_valid_%d" % i, img_step)
		img_final = img_step

	# Verify known flat areas at the final 128x96 resolution.
	var got_a: Color = ctx.sample_avg(img_final, 14, 14, 2)
	var got_b: Color = ctx.sample_avg(img_final, 114, 14, 2)
	ctx.expect_color_rgb("all_together_flat_a", got_a, flat_a_col.srgb_to_linear(), COMBINED_FLAT_TOL)
	ctx.expect_color_rgb("all_together_flat_b", got_b, flat_b_col.srgb_to_linear(), COMBINED_FLAT_TOL)

	# Switch all effects off again and verify clean output.
	env.ssao_enabled = false
	env.ssr_enabled = false
	env.glow_enabled = false
	env.fog_enabled = false
	env.volumetric_fog_enabled = false
	env.sdfgi_enabled = false
	vp.use_taa = false
	dlight.shadow_enabled = false
	var img_off: Image = await ctx.read_viewport(vp, 8)
	ctx.expect_all_pixels_valid("all_together_off_valid", img_off)
	ctx.expect_color_rgb("all_together_off_flat_a", ctx.sample_avg(img_off, 14, 14, 2), flat_a_col.srgb_to_linear(), ctx.TOL_8BIT)
	ctx.expect_color_rgb("all_together_off_flat_b", ctx.sample_avg(img_off, 114, 14, 2), flat_b_col.srgb_to_linear(), ctx.TOL_8BIT)
	return true
