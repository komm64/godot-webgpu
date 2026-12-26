extends RefCounted
## Material feature checks (StandardMaterial3D features + ORMMaterial3D),
## transparency / blending / sorting modes, and next_pass / material_overlay /
## material_override / stencil outline & x-ray modes.


static func _make_const_uv_quad(w: float, h: float, const_uv: Vector2) -> ArrayMesh:
	var hw := w * 0.5
	var hh := h * 0.5
	var verts := PackedVector3Array([
		Vector3(-hw, -hh, 0.0),
		Vector3(hw, -hh, 0.0),
		Vector3(hw, hh, 0.0),
		Vector3(-hw, hh, 0.0),
	])
	var norms := PackedVector3Array([
		Vector3.BACK, Vector3.BACK, Vector3.BACK, Vector3.BACK
	])
	var uvs := PackedVector2Array([const_uv, const_uv, const_uv, const_uv])
	var indices := PackedInt32Array([0, 2, 1, 0, 3, 2])
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = verts
	arr[Mesh.ARRAY_NORMAL] = norms
	arr[Mesh.ARRAY_TEX_UV] = uvs
	arr[Mesh.ARRAY_INDEX] = indices
	var m := ArrayMesh.new()
	m.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
	return m


static func _count_green_row_width(img: Image, row_y: int) -> int:
	var count := 0
	for x in range(img.get_width()):
		var c := img.get_pixel(x, row_y)
		if c.g > 0.5 and c.r < 0.3:
			count += 1
	return count


static func check_material_features(ctx) -> bool:
	# 1. Rim on a sphere under directional lighting.
	var vp_rim: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	ctx.add_world_env(vp_rim, ctx.make_flat_env(Color.BLACK))
	vp_rim.add_child(ctx.make_ortho_camera(2.4, 5.0))

	var sph := MeshInstance3D.new()
	var smesh := SphereMesh.new()
	smesh.radius = 1.0
	smesh.height = 2.0
	smesh.radial_segments = 48
	smesh.rings = 24
	sph.mesh = smesh
	var rim_mat := StandardMaterial3D.new()
	rim_mat.albedo_color = Color(0.5, 0.5, 0.5, 1.0)
	rim_mat.roughness = 0.8
	rim_mat.metallic = 0.0
	rim_mat.rim_enabled = false
	rim_mat.rim = 1.0
	rim_mat.rim_tint = 0.0
	sph.material_override = rim_mat
	vp_rim.add_child(sph)

	var dl_rim := DirectionalLight3D.new()
	dl_rim.light_energy = 1.5
	vp_rim.add_child(dl_rim)
	dl_rim.look_at_from_position(Vector3(1.0, 0.5, 1.5), Vector3.ZERO, Vector3.UP)

	var img_rim_off: Image = await ctx.read_viewport(vp_rim)
	rim_mat.rim_enabled = true
	var img_rim_on: Image = await ctx.read_viewport(vp_rim)
	# Sphere radius 1.0 in ortho_size=2.4 -> radius = 26.67 px around (32, 32).
	# Sample near right grazing edge at (56, 32) -> ~24 px from center (normal almost grazing).
	var rim_off_v: float = ctx.luma(img_rim_off.get_pixel(56, 32))
	var rim_on_v: float = ctx.luma(img_rim_on.get_pixel(56, 32))
	ctx.expect_true(
		"rim_brightens_grazing_edge",
		rim_on_v > rim_off_v + 0.06,
		"off=%.4f on=%.4f" % [rim_off_v, rim_on_v],
		"on > off + 0.06"
	)

	# 2. Clearcoat, anisotropy, metallic, and ORMMaterial3D share one specular-angle viewport.
	# Use an HDR 2D viewport so strong specular highlights do not clip at 1.0.
	var vp_spec: SubViewport = ctx.make_viewport(Vector2i(96, 64), {"use_hdr_2d": true})
	var env_spec: Environment = ctx.make_flat_env(Color.BLACK)
	ctx.add_world_env(vp_spec, env_spec)
	var cam_spec: Camera3D = ctx.make_persp_camera(
		45.0, Vector3(0.0, 2.0, 4.0), Vector3.ZERO
	)
	vp_spec.add_child(cam_spec)

	var plane_mi := MeshInstance3D.new()
	var pl := PlaneMesh.new()
	pl.size = Vector2(12.0, 12.0)
	plane_mi.mesh = pl
	vp_spec.add_child(plane_mi)

	var dl_spec := DirectionalLight3D.new()
	dl_spec.light_color = Color.WHITE
	dl_spec.light_energy = 2.0
	vp_spec.add_child(dl_spec)
	dl_spec.look_at_from_position(Vector3(0.0, 2.0, -4.0), Vector3.ZERO, Vector3.UP)

	# 2a. Clearcoat on a rough dark dielectric surface.
	var cc_mat := StandardMaterial3D.new()
	cc_mat.albedo_color = Color(0.05, 0.05, 0.05, 1.0)
	cc_mat.roughness = 0.92
	cc_mat.metallic = 0.0
	cc_mat.clearcoat_enabled = false
	cc_mat.clearcoat = 1.0
	cc_mat.clearcoat_roughness = 0.04
	plane_mi.material_override = cc_mat

	var img_cc_off: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("cc_off_hdr_valid", img_cc_off)
	cc_mat.clearcoat_enabled = true
	var img_cc_on: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("cc_on_hdr_valid", img_cc_on)
	var cc_off_v := img_cc_off.get_pixel(48, 32).r
	var cc_on_v := img_cc_on.get_pixel(48, 32).r
	ctx.expect_true(
		"clearcoat_adds_sharp_highlight",
		cc_on_v > cc_off_v + 0.30,
		"off=%.4f on=%.4f" % [cc_off_v, cc_on_v],
		"on > off + 0.30"
	)

	# 2b. Anisotropy stretches the specular lobe along tangent vs bitangent compared to off.
	var aniso_mat := StandardMaterial3D.new()
	aniso_mat.albedo_color = Color(0.03, 0.03, 0.03, 1.0)
	aniso_mat.roughness = 0.28
	aniso_mat.metallic = 0.0
	aniso_mat.anisotropy_enabled = false
	aniso_mat.anisotropy = 0.92
	plane_mi.material_override = aniso_mat

	var img_aniso_off: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("aniso_off_hdr_valid", img_aniso_off)
	aniso_mat.anisotropy_enabled = true
	aniso_mat.anisotropy = 0.92
	var img_aniso_pos: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("aniso_pos_hdr_valid", img_aniso_pos)
	aniso_mat.anisotropy = -0.92
	var img_aniso_neg: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("aniso_neg_hdr_valid", img_aniso_neg)

	# Sample horizontal wing (48 + 18, 32) vs vertical wing (48, 32 - 14).
	var off_diff := img_aniso_off.get_pixel(66, 32).r - img_aniso_off.get_pixel(48, 18).r
	var pos_horiz := img_aniso_pos.get_pixel(66, 32).r
	var pos_vert := img_aniso_pos.get_pixel(48, 18).r
	var neg_horiz := img_aniso_neg.get_pixel(66, 32).r
	var neg_vert := img_aniso_neg.get_pixel(48, 18).r
	var pos_diff := pos_horiz - pos_vert
	var neg_diff := neg_horiz - neg_vert
	ctx.expect_true(
		"anisotropy_reverses_lobe_axis",
		absf(pos_diff - neg_diff) > 0.12
		and (pos_diff * neg_diff) < 0.0
		and (absf(pos_diff - off_diff) > 0.05 or absf(neg_diff - off_diff) > 0.05),
		"off_diff=%.4f pos(h=%.4f,v=%.4f,diff=%.4f) neg(h=%.4f,v=%.4f,diff=%.4f)" % [
			off_diff, pos_horiz, pos_vert, pos_diff, neg_horiz, neg_vert, neg_diff
		],
		"opposite sign diffs differing from off with |pos_diff - neg_diff| > 0.12"
	)

	# 2c. Metallic tints specular highlight with albedo color vs white dielectric highlight.
	var met_mat := StandardMaterial3D.new()
	met_mat.albedo_color = Color(1.0, 0.0, 0.0, 1.0)
	met_mat.roughness = 0.08
	met_mat.metallic = 0.0
	plane_mi.material_override = met_mat

	var img_diel: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("metallic_diel_hdr_valid", img_diel)
	met_mat.metallic = 1.0
	var img_metal: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("metallic_metal_hdr_valid", img_metal)

	var diel_c := img_diel.get_pixel(48, 32)
	var metal_c := img_metal.get_pixel(48, 32)
	ctx.expect_true(
		"metallic_tints_specular",
		diel_c.g > 0.50 and metal_c.r > metal_c.g * 5.0 and diel_c.r < diel_c.g * 2.0,
		"dielectric=%s metallic=%s" % [ctx.fmt_color(diel_c), ctx.fmt_color(metal_c)],
		"dielectric nearly white (r < 2*g), metallic strongly red-tinted (r > 5*g)"
	)

	# 2d. ORMMaterial3D: R=AO, G=Roughness, B=Metallic.
	var orm_mat := ORMMaterial3D.new()
	orm_mat.albedo_color = Color(1.0, 0.0, 0.0, 1.0)
	orm_mat.ao_enabled = true
	orm_mat.orm_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color(1.0, 0.95, 0.0, 1.0))
	)
	plane_mi.material_override = orm_mat
	var img_orm_rough: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("orm_rough_hdr_valid", img_orm_rough)

	orm_mat.orm_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color(1.0, 0.08, 0.0, 1.0))
	)
	var img_orm_smooth: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("orm_smooth_hdr_valid", img_orm_smooth)

	orm_mat.orm_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color(1.0, 0.08, 1.0, 1.0))
	)
	var img_orm_metal: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("orm_metal_hdr_valid", img_orm_metal)

	var orm_r_c := img_orm_rough.get_pixel(48, 32)
	var orm_s_c := img_orm_smooth.get_pixel(48, 32)
	var orm_m_c := img_orm_metal.get_pixel(48, 32)
	ctx.expect_true(
		"orm_roughness_channel",
		orm_s_c.g > orm_r_c.g + 0.50,
		"rough=%s smooth=%s" % [ctx.fmt_color(orm_r_c), ctx.fmt_color(orm_s_c)],
		"smooth.g > rough.g + 0.50"
	)
	ctx.expect_true(
		"orm_metallic_channel",
		orm_m_c.r > orm_m_c.g * 5.0 and orm_s_c.r < orm_s_c.g * 2.0,
		"smooth_diel=%s smooth_metal=%s" % [ctx.fmt_color(orm_s_c), ctx.fmt_color(orm_m_c)],
		"smooth_diel nearly white, smooth_metal strongly red-tinted (r > 5*g)"
	)

	# Test ORM R=AO channel under pure ambient light.
	dl_spec.visible = false
	env_spec.ambient_light_color = Color.WHITE
	env_spec.ambient_light_energy = 1.0
	orm_mat.albedo_color = Color.WHITE
	orm_mat.orm_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color(1.0, 1.0, 0.0, 1.0))
	)
	var img_orm_ao1: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("orm_ao1_hdr_valid", img_orm_ao1)
	orm_mat.orm_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color(0.0, 1.0, 0.0, 1.0))
	)
	var img_orm_ao0: Image = await ctx.read_viewport(vp_spec)
	ctx.expect_all_hdr_pixels_valid("orm_ao0_hdr_valid", img_orm_ao0)
	var orm_ao1 := img_orm_ao1.get_pixel(48, 32).r
	var orm_ao0 := img_orm_ao0.get_pixel(48, 32).r
	ctx.expect_true(
		"orm_ao_channel",
		orm_ao1 > 0.75 and orm_ao0 < 0.10,
		"ao1=%.4f ao0=%.4f" % [orm_ao1, orm_ao0],
		"ao1 > 0.75 and ao0 < 0.10"
	)

	# 3. Heightmap, detail, backlight, ambient_occlusion + ao_light_affect, triplanar UV.
	var vp_mat: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var env_mat: Environment = ctx.make_flat_env(Color.BLACK)
	ctx.add_world_env(vp_mat, env_mat)
	vp_mat.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var quad_mi := MeshInstance3D.new()
	quad_mi.mesh = ctx.make_quad_mesh(4.0, 2.0)
	vp_mat.add_child(quad_mi)

	var dl_mat := DirectionalLight3D.new()
	dl_mat.light_color = Color.WHITE
	dl_mat.light_energy = 1.5
	vp_mat.add_child(dl_mat)

	var split_tex := ImageTexture.create_from_image(
		ctx.make_split_image(32, 32, Color(1.0, 0.0, 0.0, 1.0), Color(0.0, 0.0, 1.0, 1.0))
	)

	# 3a. Heightmap shifts UV along grazing view angle (depth = 1.0 - height, so black gives max offset).
	quad_mi.rotation_degrees = Vector3(0.0, 55.0, 0.0)
	var hm_mat := StandardMaterial3D.new()
	hm_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	hm_mat.albedo_texture = split_tex
	hm_mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	hm_mat.heightmap_enabled = false
	hm_mat.heightmap_scale = 20.0
	hm_mat.heightmap_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color.BLACK)
	)
	quad_mi.material_override = hm_mat

	var img_hm_off: Image = await ctx.read_viewport(vp_mat)
	hm_mat.heightmap_enabled = true
	var img_hm_on: Image = await ctx.read_viewport(vp_mat)
	# Locate the red/blue transition X column on row 16 for off and on.
	var find_split_x := func(img: Image) -> int:
		for x in range(img.get_width()):
			var c := img.get_pixel(x, 16)
			if c.b > 0.5 and c.r < 0.3:
				return x
		return -1
	var split_off: int = find_split_x.call(img_hm_off)
	var split_on: int = find_split_x.call(img_hm_on)
	ctx.expect_true(
		"heightmap_shifts_uv_boundary",
		split_off > 4 and split_on > 4 and abs(split_on - split_off) >= 3,
		"split_off=%d split_on=%d" % [split_off, split_on],
		"both > 4 and |split_on - split_off| >= 3"
	)
	quad_mi.rotation_degrees = Vector3.ZERO

	# 3b. Detail texture (multiply mode) tints albedo.
	var det_mat := StandardMaterial3D.new()
	det_mat.albedo_color = Color(0.9, 0.9, 0.9, 1.0)
	det_mat.roughness = 1.0
	det_mat.metallic = 0.0
	det_mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	det_mat.detail_enabled = false
	det_mat.detail_blend_mode = BaseMaterial3D.BLEND_MODE_MUL
	det_mat.detail_albedo = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color(1.0, 0.0, 0.0, 1.0))
	)
	quad_mi.material_override = det_mat

	var img_det_off: Image = await ctx.read_viewport(vp_mat)
	det_mat.detail_enabled = true
	var img_det_on: Image = await ctx.read_viewport(vp_mat)
	var det_off_c := img_det_off.get_pixel(32, 16)
	var det_on_c := img_det_on.get_pixel(32, 16)
	ctx.expect_true(
		"detail_mul_tints_red",
		det_off_c.g > 0.50 and det_on_c.r > 0.50 and det_on_c.g < 0.05,
		"off=%s on=%s" % [ctx.fmt_color(det_off_c), ctx.fmt_color(det_on_c)],
		"off.g > 0.50, on.r > 0.50 and on.g < 0.05"
	)

	# 3c. Backlight transmits light hitting the back face.
	dl_mat.rotation_degrees = Vector3(0.0, 180.0, 0.0)
	var bl_mat := StandardMaterial3D.new()
	bl_mat.albedo_color = Color.WHITE
	bl_mat.roughness = 1.0
	bl_mat.metallic = 0.0
	bl_mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	bl_mat.backlight_enabled = false
	bl_mat.backlight = Color(0.9, 0.35, 0.1, 1.0)
	quad_mi.material_override = bl_mat

	var img_bl_off: Image = await ctx.read_viewport(vp_mat)
	bl_mat.backlight_enabled = true
	var img_bl_on: Image = await ctx.read_viewport(vp_mat)
	var bl_off_c := img_bl_off.get_pixel(32, 16)
	var bl_on_c := img_bl_on.get_pixel(32, 16)
	ctx.expect_color_rgb("backlight_off_dark", bl_off_c, Color.BLACK)
	ctx.expect_true(
		"backlight_on_transmits_color",
		bl_on_c.r > 0.45 and bl_on_c.g > 0.15 and bl_on_c.r > bl_on_c.b + 0.30,
		ctx.fmt_color(bl_on_c),
		"r > 0.45, g > 0.15, r > b + 0.30"
	)
	dl_mat.rotation_degrees = Vector3.ZERO

	# 3d. Ambient occlusion with ao_light_affect.
	var ao_mat := StandardMaterial3D.new()
	ao_mat.albedo_color = Color.WHITE
	ao_mat.roughness = 1.0
	ao_mat.metallic = 0.0
	ao_mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	ao_mat.ao_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color.BLACK)
	)
	ao_mat.ao_enabled = false
	ao_mat.ao_light_affect = 0.0
	quad_mi.material_override = ao_mat

	# First: pure ambient light (directional light off).
	dl_mat.visible = false
	env_mat.ambient_light_color = Color.WHITE
	env_mat.ambient_light_energy = 1.0
	var img_ao_amb_off: Image = await ctx.read_viewport(vp_mat)
	ao_mat.ao_enabled = true
	var img_ao_amb_on: Image = await ctx.read_viewport(vp_mat)
	ctx.expect_true(
		"ao_darkens_ambient",
		img_ao_amb_off.get_pixel(32, 16).r > 0.85 and img_ao_amb_on.get_pixel(32, 16).r < 0.05,
		"off=%.4f on=%.4f" % [
			img_ao_amb_off.get_pixel(32, 16).r, img_ao_amb_on.get_pixel(32, 16).r
		],
		"off > 0.85 and on < 0.05"
	)

	# Second: pure direct light (ambient off), compare ao_light_affect 0.0 vs 1.0.
	env_mat.ambient_light_energy = 0.0
	dl_mat.visible = true
	ao_mat.ao_light_affect = 0.0
	var img_ao_dir0: Image = await ctx.read_viewport(vp_mat)
	ao_mat.ao_light_affect = 1.0
	var img_ao_dir1: Image = await ctx.read_viewport(vp_mat)
	ctx.expect_true(
		"ao_light_affect_darkens_direct_light",
		img_ao_dir0.get_pixel(32, 16).r > 0.55 and img_ao_dir1.get_pixel(32, 16).r < 0.05,
		"affect0=%.4f affect1=%.4f" % [
			img_ao_dir0.get_pixel(32, 16).r, img_ao_dir1.get_pixel(32, 16).r
		],
		"affect0 > 0.55 and affect1 < 0.05"
	)

	# 3e. Triplanar UV: quad with constant UV (-1.0, 0.5) gives u = -1*0.25+0.5 = 0.25 (red)
	# without triplanar, and maps spatial X across both red (left) and blue (right) with uv1_triplanar = true.
	var tri_mesh := _make_const_uv_quad(4.0, 2.0, Vector2(-1.0, 0.5))
	quad_mi.mesh = tri_mesh
	var tri_mat := StandardMaterial3D.new()
	tri_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	tri_mat.albedo_texture = split_tex
	tri_mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	tri_mat.uv1_triplanar = false
	tri_mat.uv1_scale = Vector3(0.25, 0.25, 0.25)
	tri_mat.uv1_offset = Vector3(0.5, 0.5, 0.0)
	quad_mi.material_override = tri_mat

	var img_tri_off: Image = await ctx.read_viewport(vp_mat)
	tri_mat.uv1_triplanar = true
	var img_tri_on: Image = await ctx.read_viewport(vp_mat)
	var tri_off_r := img_tri_off.get_pixel(50, 16)
	var tri_on_l := img_tri_on.get_pixel(14, 16)
	var tri_on_r := img_tri_on.get_pixel(50, 16)
	ctx.expect_true(
		"triplanar_off_uses_mesh_uv",
		tri_off_r.r > 0.90 and tri_off_r.b < 0.05,
		ctx.fmt_color(tri_off_r),
		"red (const mesh UV)"
	)
	ctx.expect_true(
		"triplanar_on_maps_spatial_coords",
		tri_on_l.r > 0.90 and tri_on_r.b > 0.90 and tri_on_r.r < 0.05,
		"left=%s right=%s" % [ctx.fmt_color(tri_on_l), ctx.fmt_color(tri_on_r)],
		"left red and right blue"
	)

	# 4. Refraction shifts screen texture across a red/green split background.
	var vp_ref: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_world_env(vp_ref, ctx.make_flat_env(Color.BLACK))
	vp_ref.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var bg_ref := MeshInstance3D.new()
	bg_ref.mesh = ctx.make_quad_mesh(4.0, 2.0)
	bg_ref.position = Vector3(0.0, 0.0, -2.0)
	var bg_ref_mat := StandardMaterial3D.new()
	bg_ref_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	bg_ref_mat.albedo_texture = ImageTexture.create_from_image(
		ctx.make_split_image(32, 32, Color(0.0, 1.0, 0.0, 1.0), Color(1.0, 0.0, 0.0, 1.0))
	)
	bg_ref_mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	bg_ref.material_override = bg_ref_mat
	vp_ref.add_child(bg_ref)

	var fg_ref := MeshInstance3D.new()
	fg_ref.mesh = ctx.make_quad_mesh(4.0, 2.0)
	fg_ref.position = Vector3(0.0, 0.0, 0.0)
	var ref_mat := StandardMaterial3D.new()
	ref_mat.shading_mode = BaseMaterial3D.SHADING_MODE_PER_PIXEL
	ref_mat.roughness = 0.0
	ref_mat.metallic = 0.0
	ref_mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	ref_mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	ref_mat.albedo_color = Color(1.0, 1.0, 1.0, 0.0)
	ref_mat.normal_enabled = true
	ref_mat.normal_scale = 1.0
	ref_mat.normal_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, Color(1.0, 0.5, 0.5, 1.0))
	)
	ref_mat.refraction_enabled = false
	ref_mat.refraction_scale = 0.12
	fg_ref.material_override = ref_mat
	vp_ref.add_child(fg_ref)

	var img_ref_off: Image = await ctx.read_viewport(vp_ref)
	ref_mat.refraction_enabled = true
	var img_ref_on: Image = await ctx.read_viewport(vp_ref)

	var find_red_x := func(img: Image) -> int:
		for x in range(img.get_width()):
			var c := img.get_pixel(x, 16)
			if c.r > 0.5 and c.g < 0.3:
				return x
		return -1
	var ref_split_off: int = find_red_x.call(img_ref_off)
	var ref_split_on: int = find_red_x.call(img_ref_on)
	ctx.expect_true(
		"refraction_shifts_screen_texture",
		ref_split_off > 4 and ref_split_on > 4 and abs(ref_split_on - ref_split_off) >= 3,
		"split_off=%d split_on=%d" % [ref_split_off, ref_split_on],
		"both > 4 and |split_on - split_off| >= 3"
	)

	# 5. Proximity fade and distance fade (pixel alpha).
	var vp_fade: SubViewport = ctx.make_viewport(Vector2i(48, 24))
	ctx.add_world_env(vp_fade, ctx.make_flat_env(Color(0.85, 0.1, 0.1, 1.0)))
	var cam_fade: Camera3D = ctx.make_persp_camera(
		60.0, Vector3(0.0, 0.0, 5.0), Vector3.ZERO
	)
	vp_fade.add_child(cam_fade)

	# Opaque red backdrop wall at z = 0.
	var back_wall := MeshInstance3D.new()
	back_wall.mesh = ctx.make_quad_mesh(16.0, 10.0)
	back_wall.position = Vector3(0.0, 0.0, 0.0)
	back_wall.material_override = ctx.make_unshaded_mat(Color(0.85, 0.1, 0.1, 1.0))
	vp_fade.add_child(back_wall)

	# Two green transparent quads: left very close to wall (z=0.15), right far from wall (z=2.5).
	var pf_mat := StandardMaterial3D.new()
	pf_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	pf_mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	pf_mat.albedo_color = Color(0.1, 0.9, 0.15, 1.0)
	pf_mat.proximity_fade_enabled = false
	pf_mat.proximity_fade_distance = 1.5

	var q_close := MeshInstance3D.new()
	q_close.mesh = ctx.make_quad_mesh(3.0, 4.0)
	q_close.position = Vector3(-2.0, 0.0, 0.15)
	q_close.material_override = pf_mat
	vp_fade.add_child(q_close)

	var q_far := MeshInstance3D.new()
	q_far.mesh = ctx.make_quad_mesh(1.8, 3.0)
	q_far.position = Vector3(1.2, 0.0, 2.5)
	q_far.material_override = pf_mat
	vp_fade.add_child(q_far)

	var img_pf_off: Image = await ctx.read_viewport(vp_fade)
	pf_mat.proximity_fade_enabled = true
	var img_pf_on: Image = await ctx.read_viewport(vp_fade)
	var pf_off_close := img_pf_off.get_pixel(12, 12)
	var pf_on_close := img_pf_on.get_pixel(12, 12)
	var pf_on_far := img_pf_on.get_pixel(36, 12)
	ctx.expect_true(
		"proximity_fade_fades_near_wall",
		pf_off_close.g > 0.80 and pf_on_close.r > pf_off_close.r + 0.45 and pf_on_far.g > 0.75,
		"off_close=%s on_close=%s on_far=%s" % [
			ctx.fmt_color(pf_off_close), ctx.fmt_color(pf_on_close), ctx.fmt_color(pf_on_far)
		],
		"off_close green, on_close faded toward red, on_far stays green"
	)

	# Distance fade (DISTANCE_FADE_PIXEL_ALPHA): fade out when closer than min=2.5, opaque past max=5.5.
	q_close.visible = false
	q_far.visible = true
	q_far.position = Vector3(0.0, 0.0, 0.5)
	q_far.mesh = ctx.make_quad_mesh(12.0, 12.0)

	var df_mat := StandardMaterial3D.new()
	df_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	df_mat.albedo_color = Color(0.1, 0.9, 0.15, 1.0)
	df_mat.distance_fade_mode = BaseMaterial3D.DISTANCE_FADE_DISABLED
	df_mat.distance_fade_min_distance = 2.5
	df_mat.distance_fade_max_distance = 5.5
	q_far.material_override = df_mat

	cam_fade.position = Vector3(0.0, 0.0, 2.0) # distance to quad (z=0.5) is 1.5 (< 2.5)
	var img_df_off: Image = await ctx.read_viewport(vp_fade)

	df_mat.distance_fade_mode = BaseMaterial3D.DISTANCE_FADE_PIXEL_ALPHA
	var img_df_near: Image = await ctx.read_viewport(vp_fade)

	cam_fade.position = Vector3(0.0, 0.0, 8.0) # distance to quad is 7.5 (> 5.5)
	var img_df_far: Image = await ctx.read_viewport(vp_fade)

	ctx.expect_true(
		"distance_fade_pixel_alpha",
		img_df_off.get_pixel(24, 12).g > 0.80
		and img_df_near.get_pixel(24, 12).r > 0.75
		and img_df_far.get_pixel(24, 12).g > 0.80,
		"off=%s near=%s far=%s" % [
			ctx.fmt_color(img_df_off.get_pixel(24, 12)),
			ctx.fmt_color(img_df_near.get_pixel(24, 12)),
			ctx.fmt_color(img_df_far.get_pixel(24, 12)),
		],
		"off green, near faded to red, far green"
	)

	# 6. Grow and fixed_size.
	var vp_geo: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	ctx.add_world_env(vp_geo, ctx.make_flat_env(Color.BLACK))
	var cam_geo: Camera3D = ctx.make_ortho_camera(3.0, 5.0)
	vp_geo.add_child(cam_geo)

	var box_mi := MeshInstance3D.new()
	var sph_grow := SphereMesh.new()
	sph_grow.radius = 0.5
	sph_grow.height = 1.0
	sph_grow.radial_segments = 32
	sph_grow.rings = 16
	box_mi.mesh = sph_grow
	var grow_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color(0.15, 0.9, 0.2, 1.0))
	grow_mat.grow = false
	grow_mat.grow_amount = 0.35
	box_mi.material_override = grow_mat
	vp_geo.add_child(box_mi)

	# Ortho size=3.0 on 64x64 -> radius 0.5 sphere covers x in [21..42].
	# Sample x = 46 (world x ~ +0.67, outside 0.5 sphere, inside 0.85 grown sphere).
	var img_gr_off: Image = await ctx.read_viewport(vp_geo)
	grow_mat.grow = true
	var img_gr_on: Image = await ctx.read_viewport(vp_geo)
	ctx.expect_pixel_rgb("grow_off_outside_bg", img_gr_off, 46, 32, Color.BLACK)
	ctx.expect_pixel_rgb("grow_on_expands_silhouette", img_gr_on, 46, 32, Color(0.15, 0.9, 0.2, 1.0))

	# fixed_size under a perspective camera: screen pixel width stays constant across distances.
	cam_geo.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam_geo.fov = 60.0
	cam_geo.position = Vector3(0.0, 0.0, 0.0)
	box_mi.mesh = ctx.make_quad_mesh(0.25, 0.25)

	var fs_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color(0.15, 0.9, 0.2, 1.0))
	fs_mat.fixed_size = false
	box_mi.material_override = fs_mat

	box_mi.position = Vector3(0.0, 0.0, -1.5)
	var img_fs_off_near: Image = await ctx.read_viewport(vp_geo)
	box_mi.position = Vector3(0.0, 0.0, -6.0)
	var img_fs_off_far: Image = await ctx.read_viewport(vp_geo)

	fs_mat.fixed_size = true
	box_mi.position = Vector3(0.0, 0.0, -1.5)
	var img_fs_on_near: Image = await ctx.read_viewport(vp_geo)
	box_mi.position = Vector3(0.0, 0.0, -6.0)
	var img_fs_on_far: Image = await ctx.read_viewport(vp_geo)

	var w_off_near := _count_green_row_width(img_fs_off_near, 32)
	var w_off_far := _count_green_row_width(img_fs_off_far, 32)
	var w_on_near := _count_green_row_width(img_fs_on_near, 32)
	var w_on_far := _count_green_row_width(img_fs_on_far, 32)
	ctx.expect_true(
		"fixed_size_off_shrinks_with_distance",
		w_off_near >= 8 and w_off_far <= w_off_near / 2,
		"near=%dpx far=%dpx" % [w_off_near, w_off_far],
		"near >= 8 and far <= near/2"
	)
	ctx.expect_true(
		"fixed_size_on_constant_width",
		w_on_near >= 8 and abs(w_on_far - w_on_near) <= 1,
		"near=%dpx far=%dpx" % [w_on_near, w_on_far],
		"near >= 8 and |far - near| <= 1"
	)
	return true


static func check_transparency_modes(ctx) -> bool:
	var bg := Color(0.05, 0.05, 0.1, 1.0)

	# 1. Standard alpha blending.
	var vp: SubViewport = ctx.make_viewport(Vector2i(48, 24))
	ctx.add_world_env(vp, ctx.make_flat_env(bg))
	vp.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var dst_col := Color(0.1, 0.2, 0.9, 1.0)
	var src_col := Color(0.9, 0.2, 0.1, 1.0)

	var back_q := MeshInstance3D.new()
	back_q.mesh = ctx.make_quad_mesh(4.0, 2.0)
	back_q.position = Vector3(0.0, 0.0, -1.0)
	back_q.material_override = ctx.make_unshaded_mat(dst_col)
	vp.add_child(back_q)

	var front_q := MeshInstance3D.new()
	front_q.mesh = ctx.make_quad_mesh(4.0, 2.0)
	front_q.position = Vector3(0.0, 0.0, 0.0)
	var alpha_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color(src_col.r, src_col.g, src_col.b, 0.5))
	alpha_mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	front_q.material_override = alpha_mat
	vp.add_child(front_q)

	var img_alpha: Image = await ctx.read_viewport(vp)
	var exp_alpha: Color = ctx.alpha_blend_srgb(dst_col, src_col, 0.5)
	ctx.expect_pixel_rgb("transparency_alpha", img_alpha, 24, 12, exp_alpha)

	# 2. Premultiplied alpha (BLEND_MODE_PREMULT_ALPHA): src.rgb + dst.rgb * (1 - src.a).
	var premul_src := Color(0.5, 0.1, 0.05, 0.5)
	var premul_mat: StandardMaterial3D = ctx.make_unshaded_mat(premul_src)
	premul_mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	premul_mat.blend_mode = BaseMaterial3D.BLEND_MODE_PREMULT_ALPHA
	front_q.material_override = premul_mat

	var img_premul: Image = await ctx.read_viewport(vp)
	var exp_premul: Color = ctx.premul_blend_srgb(dst_col, premul_src, 0.5)
	ctx.expect_pixel_rgb("premultiplied_alpha", img_premul, 24, 12, exp_premul)

	# 3. Alpha scissor: left half alpha=0.8 (opaque foreground), right half alpha=0.2 (discarded -> back_q).
	var sc_tex := ImageTexture.create_from_image(
		ctx.make_split_image(
			32, 16,
			Color(src_col.r, src_col.g, src_col.b, 0.8),
			Color(src_col.r, src_col.g, src_col.b, 0.2)
		)
	)
	var sc_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color.WHITE)
	sc_mat.albedo_texture = sc_tex
	sc_mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	sc_mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA_SCISSOR
	sc_mat.alpha_scissor_threshold = 0.5
	front_q.material_override = sc_mat

	var img_sc: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("alpha_scissor_pass", img_sc, 12, 12, src_col)
	ctx.expect_pixel_rgb("alpha_scissor_discard", img_sc, 36, 12, dst_col)

	# 4. Depth pre-pass (TRANSPARENCY_ALPHA_DEPTH_PRE_PASS):
	# Left half has alpha=1.0 (writes depth in pre-pass), right half has alpha=0.35 (does not write depth).
	# A higher render_priority yellow transparent quad sits BEHIND front_q (at z = -0.5):
	# it fails depth test behind the opaque left half, and passes depth test behind the translucent right half.
	var dp_col := Color(0.15, 0.85, 0.2, 1.0)
	var dp_tex := ImageTexture.create_from_image(
		ctx.make_split_image(
			32, 16,
			Color(dp_col.r, dp_col.g, dp_col.b, 1.0),
			Color(dp_col.r, dp_col.g, dp_col.b, 0.35)
		)
	)
	var dp_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color.WHITE)
	dp_mat.albedo_texture = dp_tex
	dp_mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	dp_mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA_DEPTH_PRE_PASS
	dp_mat.render_priority = 0
	front_q.material_override = dp_mat

	var behind_q := MeshInstance3D.new()
	behind_q.mesh = ctx.make_quad_mesh(4.0, 2.0)
	behind_q.position = Vector3(0.0, 0.0, -0.5)
	var behind_col := Color(0.95, 0.9, 0.1, 1.0)
	var behind_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color(behind_col.r, behind_col.g, behind_col.b, 0.6))
	behind_mat.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	behind_mat.render_priority = 2
	behind_q.material_override = behind_mat
	vp.add_child(behind_q)

	var img_dp: Image = await ctx.read_viewport(vp)
	# Left half: occluded by depth pre-pass -> pure dp_col.
	ctx.expect_pixel_rgb("depth_pre_pass_opaque_occludes", img_dp, 12, 12, dp_col)
	# Right half: translucent front_q (priority 0) draws first over dst_col, then behind_q (priority 2) passes depth and blends on top!
	var step1: Color = ctx.alpha_blend_srgb(dst_col, dp_col, 0.35)
	var exp_dp_right: Color = ctx.alpha_blend_srgb(step1, behind_col, 0.6)
	ctx.expect_pixel_rgb("depth_pre_pass_translucent_passes", img_dp, 36, 12, exp_dp_right)
	behind_q.queue_free()

	# 5. No depth test: a quad behind an opaque wall draws on top when no_depth_test = true.
	var ndt_col := Color(0.1, 0.9, 0.3, 1.0)
	var ndt_q := MeshInstance3D.new()
	ndt_q.mesh = ctx.make_quad_mesh(4.0, 2.0)
	ndt_q.position = Vector3(0.0, 0.0, -2.0) # behind back_q (z = -1.0)
	var ndt_mat: StandardMaterial3D = ctx.make_unshaded_mat(ndt_col)
	ndt_mat.no_depth_test = false
	ndt_mat.render_priority = 1
	ndt_q.material_override = ndt_mat
	vp.add_child(ndt_q)
	front_q.visible = false

	var img_dt_on: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("depth_test_enabled_occludes", img_dt_on, 24, 12, dst_col)

	ndt_mat.no_depth_test = true
	var img_dt_off: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("no_depth_test_draws_on_top", img_dt_off, 24, 12, ndt_col)
	ndt_q.queue_free()

	# 6. render_priority and sorting_offset between two semi-transparent quads.
	back_q.visible = false
	front_q.visible = false

	var col_a := Color(0.95, 0.15, 0.15, 1.0)
	var col_b := Color(0.15, 0.95, 0.25, 1.0)
	var qa := MeshInstance3D.new()
	qa.mesh = ctx.make_quad_mesh(4.0, 2.0)
	qa.position = Vector3(0.0, 0.0, 0.0) # closer
	var ma: StandardMaterial3D = ctx.make_unshaded_mat(Color(col_a.r, col_a.g, col_a.b, 0.5))
	ma.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	qa.material_override = ma
	vp.add_child(qa)

	var qb := MeshInstance3D.new()
	qb.mesh = ctx.make_quad_mesh(4.0, 2.0)
	qb.position = Vector3(0.0, 0.0, -1.0) # further
	var mb: StandardMaterial3D = ctx.make_unshaded_mat(Color(col_b.r, col_b.g, col_b.b, 0.5))
	mb.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	qb.material_override = mb
	vp.add_child(qb)

	var exp_a_over_b: Color = ctx.alpha_blend_srgb(ctx.alpha_blend_srgb(bg, col_b, 0.5), col_a, 0.5)
	var exp_b_over_a: Color = ctx.alpha_blend_srgb(ctx.alpha_blend_srgb(bg, col_a, 0.5), col_b, 0.5)

	# Default: closer qa draws after qb -> A over B.
	var img_ord0: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("transparent_default_order", img_ord0, 24, 12, exp_a_over_b)

	# render_priority: higher priority on further qb makes B draw after A -> B over A.
	mb.render_priority = 2
	var img_prio: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("render_priority_reorders", img_prio, 24, 12, exp_b_over_a)

	# Reset render_priority, test sorting_offset: positive offset moves qb closer to camera.
	mb.render_priority = 0
	qb.sorting_offset = 3.0
	var img_sort: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("sorting_offset_reorders", img_sort, 24, 12, exp_b_over_a)

	# 7. Back-to-front order of 5 overlapping quads after the camera moves to the other side.
	var vp5: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	ctx.add_world_env(vp5, ctx.make_flat_env(bg))
	var cam5: Camera3D = ctx.make_persp_camera(50.0, Vector3(0.0, 0.0, 6.0), Vector3.ZERO)
	vp5.add_child(cam5)

	var quad_cols: Array[Color] = [
		Color(0.95, 0.15, 0.15, 1.0), # z = -2
		Color(0.15, 0.90, 0.20, 1.0), # z = -1
		Color(0.15, 0.25, 0.95, 1.0), # z =  0
		Color(0.95, 0.85, 0.15, 1.0), # z = +1
		Color(0.15, 0.85, 0.95, 1.0), # z = +2
	]
	for i in range(5):
		var q := MeshInstance3D.new()
		q.mesh = ctx.make_quad_mesh(4.0, 4.0)
		q.position = Vector3(0.0, 0.0, float(i - 2))
		var m: StandardMaterial3D = ctx.make_unshaded_mat(Color(quad_cols[i].r, quad_cols[i].g, quad_cols[i].b, 0.5))
		m.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
		q.material_override = m
		vp5.add_child(q)

	# Camera at z = +6 -> draws z = -2, -1, 0, +1, +2 (index 0 .. 4).
	var exp_front := bg
	for i in range(5):
		exp_front = ctx.alpha_blend_srgb(exp_front, quad_cols[i], 0.5)
	var img5_a: Image = await ctx.read_viewport(vp5)
	ctx.expect_pixel_rgb("five_quads_from_pos_z", img5_a, 16, 16, exp_front)

	# Move camera to the opposite side (z = -6 looking at origin) -> draws index 4 .. 0.
	cam5.look_at_from_position(Vector3(0.0, 0.0, -6.0), Vector3.ZERO, Vector3.UP)
	var exp_back := bg
	for i in range(4, -1, -1):
		exp_back = ctx.alpha_blend_srgb(exp_back, quad_cols[i], 0.5)
	var img5_b: Image = await ctx.read_viewport(vp5)
	ctx.expect_pixel_rgb("five_quads_from_neg_z", img5_b, 16, 16, exp_back)
	return true


static func check_next_pass_and_overlay(ctx) -> bool:
	var bg := Color(0.05, 0.05, 0.08, 1.0)

	# 1. next_pass, material_overlay, and material_override against surface materials.
	var vp: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_world_env(vp, ctx.make_flat_env(bg))
	vp.add_child(ctx.make_ortho_camera(2.0, 5.0))

	# Build a 2-surface ArrayMesh: surface 0 is left quad, surface 1 is right quad.
	var mesh := ArrayMesh.new()
	var add_quad_surface := func(x_center: float) -> void:
		var hw := 0.9
		var hh := 0.9
		var verts := PackedVector3Array([
			Vector3(x_center - hw, -hh, 0.0),
			Vector3(x_center + hw, -hh, 0.0),
			Vector3(x_center + hw, hh, 0.0),
			Vector3(x_center - hw, hh, 0.0),
		])
		var idx := PackedInt32Array([0, 1, 2, 0, 2, 3])
		var arr := []
		arr.resize(Mesh.ARRAY_MAX)
		arr[Mesh.ARRAY_VERTEX] = verts
		arr[Mesh.ARRAY_INDEX] = idx
		mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)

	add_quad_surface.call(-1.0)
	add_quad_surface.call(1.0)

	var col_s0 := Color(0.15, 0.25, 0.9, 1.0)
	var col_s1 := Color(0.15, 0.85, 0.25, 1.0)
	var col_np := Color(0.95, 0.15, 0.15, 1.0)
	var col_ov := Color(0.95, 0.85, 0.1, 1.0)
	var col_ovr := Color(0.85, 0.2, 0.9, 1.0)

	var mat_s0: StandardMaterial3D = ctx.make_unshaded_mat(col_s0)
	var mat_np: StandardMaterial3D = ctx.make_unshaded_mat(Color(col_np.r, col_np.g, col_np.b, 0.5))
	mat_np.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	mat_s0.next_pass = mat_np

	var mat_s1: StandardMaterial3D = ctx.make_unshaded_mat(col_s1)

	mesh.surface_set_material(0, mat_s0)
	mesh.surface_set_material(1, mat_s1)

	var mi := MeshInstance3D.new()
	mi.mesh = mesh
	vp.add_child(mi)

	# 1a. Surface 0 has next_pass (red 50% over blue), surface 1 is plain green.
	var img_np: Image = await ctx.read_viewport(vp)
	var exp_np: Color = ctx.alpha_blend_srgb(col_s0, col_np, 0.5)
	ctx.expect_pixel_rgb("next_pass_blends_over_base", img_np, 16, 16, exp_np)
	ctx.expect_pixel_rgb("surface1_base_green", img_np, 48, 16, col_s1)

	# 1b. material_overlay draws over both surfaces.
	mat_s0.next_pass = null
	var mat_overlay: StandardMaterial3D = ctx.make_unshaded_mat(Color(col_ov.r, col_ov.g, col_ov.b, 0.5))
	mat_overlay.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	mi.material_overlay = mat_overlay

	var img_ov: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("material_overlay_s0", img_ov, 16, 16, ctx.alpha_blend_srgb(col_s0, col_ov, 0.5))
	ctx.expect_pixel_rgb("material_overlay_s1", img_ov, 48, 16, ctx.alpha_blend_srgb(col_s1, col_ov, 0.5))

	# 1c. material_override replaces both surface materials.
	mi.material_overlay = null
	mi.material_override = ctx.make_unshaded_mat(col_ovr)
	var img_ovr: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("material_override_s0", img_ovr, 16, 16, col_ovr)
	ctx.expect_pixel_rgb("material_override_s1", img_ovr, 48, 16, col_ovr)

	# Clearing material_override restores both surface materials.
	mi.material_override = null
	var img_restored: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("material_override_cleared_s0", img_restored, 16, 16, col_s0)
	ctx.expect_pixel_rgb("material_override_cleared_s1", img_restored, 48, 16, col_s1)

	# 2. Stencil outline mode of StandardMaterial3D.
	var vp_st: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	ctx.add_world_env(vp_st, ctx.make_flat_env(bg))
	vp_st.add_child(ctx.make_ortho_camera(3.0, 5.0))

	var box_col := Color(0.15, 0.85, 0.25, 1.0)
	var outline_col := Color(0.95, 0.2, 0.15, 1.0)
	var st_box := MeshInstance3D.new()
	var st_sph := SphereMesh.new()
	st_sph.radius = 0.5
	st_sph.height = 1.0
	st_sph.radial_segments = 32
	st_sph.rings = 16
	st_box.mesh = st_sph

	var outline_mat: StandardMaterial3D = ctx.make_unshaded_mat(box_col)
	outline_mat.cull_mode = BaseMaterial3D.CULL_BACK
	outline_mat.stencil_mode = BaseMaterial3D.STENCIL_MODE_OUTLINE
	outline_mat.stencil_color = outline_col
	outline_mat.stencil_outline_thickness = 0.28
	outline_mat.stencil_reference = 1
	st_box.material_override = outline_mat
	vp_st.add_child(st_box)

	# Ortho size=3 on 64x64 -> radius 0.5 sphere covers px [21..42].
	# Outline expands by 0.28 along smooth normals -> px [15..48].
	var img_out: Image = await ctx.read_viewport(vp_st)
	ctx.expect_pixel_rgb("stencil_outline_interior", img_out, 32, 32, box_col)
	ctx.expect_pixel_rgb("stencil_outline_border", img_out, 46, 32, outline_col)
	ctx.expect_pixel_rgb("stencil_outline_bg", img_out, 4, 32, bg)

	# 3. Stencil x-ray mode of StandardMaterial3D.
	# Target box sits at z = -1.0; an opaque grey wall covers only its right half at z = 0.0.
	# Visible left half renders base box_col; occluded right half renders xray_col through the wall;
	# wall outside the target stays wall_col.
	var xray_col := Color(0.15, 0.9, 0.95, 1.0)
	var wall_col := Color(0.4, 0.4, 0.45, 1.0)

	st_box.position = Vector3(0.0, 0.0, -1.0)
	var xray_mat: StandardMaterial3D = ctx.make_unshaded_mat(box_col)
	xray_mat.cull_mode = BaseMaterial3D.CULL_BACK
	xray_mat.stencil_mode = BaseMaterial3D.STENCIL_MODE_XRAY
	xray_mat.stencil_color = xray_col
	xray_mat.stencil_reference = 2
	st_box.material_override = xray_mat

	var wall := MeshInstance3D.new()
	wall.mesh = ctx.make_quad_mesh(1.5, 2.4)
	wall.position = Vector3(0.75, 0.0, 0.0) # covers x in [0.0, 1.5]
	wall.material_override = ctx.make_unshaded_mat(wall_col)
	vp_st.add_child(wall)

	# x=26 -> world x ~ -0.28 (inside box, left of wall -> visible base color)
	# x=38 -> world x ~ +0.28 (inside box, behind wall -> xray color)
	# x=56 -> world x ~ +1.12 (outside box, on wall -> wall color)
	var img_xr: Image = await ctx.read_viewport(vp_st)
	ctx.expect_pixel_rgb("stencil_xray_visible_half", img_xr, 26, 32, box_col)
	ctx.expect_pixel_rgb("stencil_xray_occluded_half", img_xr, 38, 32, xray_col)
	ctx.expect_pixel_rgb("stencil_xray_wall_outside", img_xr, 56, 32, wall_col)
	return true
