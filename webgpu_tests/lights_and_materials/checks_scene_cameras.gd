extends RefCounted
## Checks for LightmapGI built in code, mesh LODs (ImporterMesh.generate_lods),
## layers / visibility parents / frustum culling of 1000 out-of-view instances,
## and orthogonal / oblique / frustum / aspect / near-far / runtime camera switching.


static func _make_uv2_quad(w: float, h: float) -> ArrayMesh:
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
	var uvs := PackedVector2Array([
		Vector2(0.0, 1.0), Vector2(1.0, 1.0), Vector2(1.0, 0.0), Vector2(0.0, 0.0)
	])
	var indices := PackedInt32Array([0, 2, 1, 0, 3, 2])
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = verts
	arr[Mesh.ARRAY_NORMAL] = norms
	arr[Mesh.ARRAY_TEX_UV] = uvs
	arr[Mesh.ARRAY_TEX_UV2] = uvs
	arr[Mesh.ARRAY_INDEX] = indices
	var m := ArrayMesh.new()
	m.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
	return m


static func check_lightmap_and_baked(ctx) -> bool:
	# Build LightmapGIData purely in code with a 2-slice Texture2DArray:
	# slice 0 has red left half and green right half; slice 1 is solid blue.
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 32))
	ctx.add_world_env(vp, ctx.make_flat_env(Color.BLACK))
	vp.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var lin_s0_l := Color(0.85, 0.05, 0.05, 1.0)
	var lin_s0_r := Color(0.05, 0.85, 0.05, 1.0)
	var lin_s1 := Color(0.05, 0.15, 0.90, 1.0)

	var slice0 := Image.create(16, 16, false, Image.FORMAT_RGBAF)
	for y in range(16):
		for x in range(16):
			slice0.set_pixel(x, y, lin_s0_l if x < 8 else lin_s0_r)

	var slice1 := Image.create(16, 16, false, Image.FORMAT_RGBAF)
	slice1.fill(lin_s1)

	var tex_arr := Texture2DArray.new()
	var err := tex_arr.create_from_images([slice0, slice1])
	ctx.expect_true("lightmap_tex_array_created", err == OK, str(err), "OK (0)")

	var quad_mesh := _make_uv2_quad(1.6, 1.6)
	var mat: StandardMaterial3D = ctx.make_diffuse_mat(Color.WHITE)

	var q0 := MeshInstance3D.new()
	q0.name = "BakedQuad0"
	q0.mesh = quad_mesh
	q0.position = Vector3(-2.0, 0.0, 0.0)
	q0.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	q0.material_override = mat
	vp.add_child(q0)

	var q1 := MeshInstance3D.new()
	q1.name = "BakedQuad1"
	q1.mesh = quad_mesh
	q1.position = Vector3(0.0, 0.0, 0.0)
	q1.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	q1.material_override = mat
	vp.add_child(q1)

	var q_unbaked := MeshInstance3D.new()
	q_unbaked.name = "UnbakedQuad"
	q_unbaked.mesh = quad_mesh
	q_unbaked.position = Vector3(2.0, 0.0, 0.0)
	q_unbaked.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	q_unbaked.material_override = mat
	vp.add_child(q_unbaked)

	var lm_data := LightmapGIData.new()
	lm_data.uses_spherical_harmonics = false
	var tex_list: Array[TextureLayered] = [tex_arr]
	lm_data.set_lightmap_textures(tex_list)
	lm_data.add_user(NodePath("../BakedQuad0"), Rect2(0.0, 0.0, 1.0, 1.0), 0, -1)
	lm_data.add_user(NodePath("../BakedQuad1"), Rect2(0.0, 0.0, 1.0, 1.0), 1, -1)

	var lm := LightmapGI.new()
	lm.name = "LightmapGI"
	vp.add_child(lm)
	lm.light_data = lm_data

	# 96x32 ortho size=2 -> X in [-3, 3].
	# q0 at X=-2 (px 4..28): left half px 10, right half px 22.
	# q1 at X=0 (px 48).
	# q_unbaked at X=+2 (px 80).
	# White diffuse albedo with linear tonemapping outputs exact linear-to-sRGB lightmap color.
	var img: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("lightmap_slice0_left_red", img, 10, 16, ctx.color_linear_to_srgb(lin_s0_l))
	ctx.expect_pixel_rgb("lightmap_slice0_right_green", img, 22, 16, ctx.color_linear_to_srgb(lin_s0_r))
	ctx.expect_pixel_rgb("lightmap_slice1_blue", img, 48, 16, ctx.color_linear_to_srgb(lin_s1))
	ctx.expect_pixel_rgb("lightmap_unbaked_stays_dark", img, 80, 16, Color.BLACK)

	# Disabling LightmapGI removes baked illumination cleanly.
	lm.light_data = null
	var img_off: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("lightmap_removed_q0_dark", img_off, 10, 16, Color.BLACK)
	ctx.expect_pixel_rgb("lightmap_removed_q1_dark", img_off, 48, 16, Color.BLACK)
	return true


static func _silhouette_bounds(img: Image) -> Rect2i:
	var min_x := img.get_width()
	var min_y := img.get_height()
	var max_x := -1
	var max_y := -1
	for y in range(img.get_height()):
		for x in range(img.get_width()):
			if img.get_pixel(x, y).r > 0.5:
				if x < min_x:
					min_x = x
				if x > max_x:
					max_x = x
				if y < min_y:
					min_y = y
				if y > max_y:
					max_y = y
	if max_x < min_x:
		return Rect2i()
	return Rect2i(min_x, min_y, max_x - min_x + 1, max_y - min_y + 1)


static func check_lod_and_culling(ctx) -> bool:
	var bg := Color(0.05, 0.05, 0.08, 1.0)

	# 1. Mesh LODs generated with ImporterMesh.generate_lods.
	var sph := SphereMesh.new()
	sph.radius = 1.0
	sph.height = 2.0
	sph.radial_segments = 48
	sph.rings = 24
	var imp := ImporterMesh.from_mesh(sph)
	imp.generate_lods(60.0, 60.0, [])
	var lod_mesh: ArrayMesh = imp.get_mesh()
	var lod_count: int = imp.get_surface_lod_count(0)
	ctx.expect_true(
		"importer_mesh_generated_lods",
		lod_count > 0,
		"lod_count=%d" % lod_count,
		"> 0"
	)

	var vp_lod: SubViewport = ctx.make_viewport(
		Vector2i(96, 96), {"mesh_lod_threshold": 0.0}
	)
	ctx.add_world_env(vp_lod, ctx.make_flat_env(bg))
	vp_lod.add_child(ctx.make_persp_camera(45.0, Vector3(0.0, 0.0, 4.5), Vector3.ZERO))

	var lod_mi := MeshInstance3D.new()
	lod_mi.mesh = lod_mesh
	lod_mi.material_override = ctx.make_unshaded_mat(Color.WHITE)
	vp_lod.add_child(lod_mi)

	var img_lod0: Image = await ctx.read_viewport(vp_lod)
	var prims_lod0: int = RenderingServer.viewport_get_render_info(
		vp_lod.get_viewport_rid(),
		RenderingServer.VIEWPORT_RENDER_INFO_TYPE_VISIBLE,
		RenderingServer.VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME
	)
	vp_lod.mesh_lod_threshold = 2.0
	var img_lod_on: Image = await ctx.read_viewport(vp_lod)
	var prims_lod_on: int = RenderingServer.viewport_get_render_info(
		vp_lod.get_viewport_rid(),
		RenderingServer.VIEWPORT_RENDER_INFO_TYPE_VISIBLE,
		RenderingServer.VIEWPORT_RENDER_INFO_PRIMITIVES_IN_FRAME
	)
	ctx.expect_true(
		"lod_draws_fewer_primitives",
		prims_lod_on > 0 and prims_lod_on < prims_lod0,
		"lod0=%d lod_on=%d" % [prims_lod0, prims_lod_on],
		"0 < lod_on < lod0"
	)

	var b0 := _silhouette_bounds(img_lod0)
	var b1 := _silhouette_bounds(img_lod_on)
	var max_edge_diff := maxi(
		maxi(abs(b0.position.x - b1.position.x), abs(b0.position.y - b1.position.y)),
		maxi(abs(b0.end.x - b1.end.x), abs(b0.end.y - b1.end.y))
	)
	ctx.expect_true(
		"lod_silhouette_within_few_pixels",
		b0.size.x > 30 and b1.size.x > 30 and max_edge_diff <= 3,
		"lod0=%s lod_on=%s max_edge_diff=%d" % [str(b0), str(b1), max_edge_diff],
		"width > 30 and max_edge_diff <= 3"
	)
	ctx.expect_pixel_rgb("lod_center_solid", img_lod_on, 48, 48, Color.WHITE)
	ctx.expect_pixel_rgb("lod_corner_bg", img_lod_on, 4, 4, bg)

	# 2. Visibility parents (HLOD) and high-bit render layers.
	var vp_vis: SubViewport = ctx.make_viewport(Vector2i(48, 24))
	ctx.add_world_env(vp_vis, ctx.make_flat_env(bg))
	var cam_vis: Camera3D = ctx.make_ortho_camera(2.0, 3.0)
	cam_vis.cull_mask = (1 << 0) | (1 << 12)
	vp_vis.add_child(cam_vis)

	var col_parent := Color(0.9, 0.2, 0.15, 1.0)
	var col_child := Color(0.15, 0.9, 0.25, 1.0)
	var col_layer_hi := Color(0.2, 0.45, 0.95, 1.0)
	var col_layer_hid := Color(0.95, 0.85, 0.1, 1.0)

	# Visibility parent (red) active for distance in [5.0, 20.0]; child (green) has no own
	# visibility_range_end, so it is hidden automatically once its visibility_parent shows up.
	var parent_mi := MeshInstance3D.new()
	parent_mi.name = "HLODParent"
	parent_mi.mesh = ctx.make_quad_mesh(1.6, 1.6)
	parent_mi.position = Vector3(-1.0, 0.0, 0.0)
	parent_mi.visibility_range_begin = 5.0
	parent_mi.visibility_range_end = 20.0
	parent_mi.visibility_range_fade_mode = GeometryInstance3D.VISIBILITY_RANGE_FADE_DISABLED
	parent_mi.material_override = ctx.make_unshaded_mat(col_parent)
	vp_vis.add_child(parent_mi)

	var child_mi := MeshInstance3D.new()
	child_mi.name = "HLODChild"
	child_mi.mesh = ctx.make_quad_mesh(1.6, 1.6)
	child_mi.position = Vector3(-1.0, 0.0, 0.1) # slightly closer so if both drew, child would win
	child_mi.material_override = ctx.make_unshaded_mat(col_child)
	vp_vis.add_child(child_mi)
	child_mi.visibility_parent = NodePath("../HLODParent")

	# Right side tests high-bit layer 12 (visible) vs layer 15 (hidden by cam cull_mask).
	var hi_mi := MeshInstance3D.new()
	hi_mi.mesh = ctx.make_quad_mesh(1.6, 1.6)
	hi_mi.position = Vector3(1.0, 0.0, 0.0)
	hi_mi.layers = 1 << 12
	hi_mi.material_override = ctx.make_unshaded_mat(col_layer_hi)
	vp_vis.add_child(hi_mi)

	var hid_mi := MeshInstance3D.new()
	hid_mi.mesh = ctx.make_quad_mesh(1.6, 1.6)
	hid_mi.position = Vector3(1.0, 0.0, 0.2) # in front of hi_mi, but culled by layer mask
	hid_mi.layers = 1 << 15
	hid_mi.material_override = ctx.make_unshaded_mat(col_layer_hid)
	vp_vis.add_child(hid_mi)

	# Distance 3.0 (< 5.0): parent hidden, child visible.
	var img_vp_near: Image = await ctx.read_viewport(vp_vis)
	ctx.expect_pixel_rgb("visibility_parent_near_shows_child", img_vp_near, 12, 12, col_child)
	ctx.expect_pixel_rgb("high_layer_mask_shows_layer12", img_vp_near, 36, 12, col_layer_hi)

	# Distance 8.0 (in [5.0, 20.0]): parent visible, child automatically hidden by visibility_parent.
	cam_vis.position = Vector3(0.0, 0.0, 8.0)
	var img_vp_far: Image = await ctx.read_viewport(vp_vis)
	ctx.expect_pixel_rgb("visibility_parent_far_hides_child", img_vp_far, 12, 12, col_parent)

	# 3. 1000 instances outside the camera frustum do not appear.
	var vp_cull: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	ctx.add_world_env(vp_cull, ctx.make_flat_env(bg))
	vp_cull.add_child(ctx.make_persp_camera(50.0, Vector3(0.0, 0.0, 0.0), Vector3(0.0, 0.0, -1.0)))

	var center_col := Color(0.15, 0.9, 0.25, 1.0)
	var in_view := MeshInstance3D.new()
	in_view.mesh = ctx.make_quad_mesh(1.2, 1.2)
	in_view.position = Vector3(0.0, 0.0, -5.0)
	in_view.material_override = ctx.make_unshaded_mat(center_col)
	vp_cull.add_child(in_view)

	var oov_mesh := BoxMesh.new()
	oov_mesh.size = Vector3(1.0, 1.0, 1.0)
	var oov_mat: StandardMaterial3D = ctx.make_unshaded_mat(Color(1.0, 0.05, 0.05, 1.0))
	for i in range(1000):
		var m := MeshInstance3D.new()
		m.mesh = oov_mesh
		m.material_override = oov_mat
		var band := i % 4
		var idx := float(i / 4)
		if band == 0:
			# Behind the camera (+Z).
			m.position = Vector3(fmod(idx, 10.0) - 5.0, floorf(idx / 10.0) - 12.0, 4.0 + fmod(idx, 7.0))
		elif band == 1:
			# Far left outside frustum.
			m.position = Vector3(-18.0 - fmod(idx, 10.0), fmod(idx * 0.7, 10.0) - 5.0, -4.0 - fmod(idx, 6.0))
		elif band == 2:
			# Far right outside frustum.
			m.position = Vector3(18.0 + fmod(idx, 10.0), fmod(idx * 0.7, 10.0) - 5.0, -4.0 - fmod(idx, 6.0))
		else:
			# Far above outside frustum.
			m.position = Vector3(fmod(idx, 10.0) - 5.0, 18.0 + fmod(idx, 10.0), -4.0 - fmod(idx, 6.0))
		vp_cull.add_child(m)

	var img_cull: Image = await ctx.read_viewport(vp_cull)
	ctx.expect_pixel_rgb("cull_in_view_center_green", img_cull, 32, 32, center_col)
	var cull_objects: int = RenderingServer.viewport_get_render_info(
		vp_cull.get_viewport_rid(),
		RenderingServer.VIEWPORT_RENDER_INFO_TYPE_VISIBLE,
		RenderingServer.VIEWPORT_RENDER_INFO_OBJECTS_IN_FRAME
	)
	ctx.expect_true(
		"cull_1000_out_of_view_not_drawn",
		cull_objects >= 1 and cull_objects <= 10,
		"%d objects drawn" % cull_objects,
		"1 to 10 of 1001"
	)
	var red_leak := 0
	for y in range(img_cull.get_height()):
		for x in range(img_cull.get_width()):
			var c := img_cull.get_pixel(x, y)
			if c.r > 0.3:
				red_leak += 1
	ctx.expect_true(
		"cull_1000_out_of_view_none_appear",
		red_leak == 0,
		"red_pixels=%d" % red_leak,
		"0"
	)
	return true


static func check_orthogonal_and_oblique_cameras(ctx) -> bool:
	var bg := Color(0.05, 0.05, 0.08, 1.0)
	var col_r := Color(0.95, 0.15, 0.15, 1.0)
	var col_g := Color(0.15, 0.90, 0.25, 1.0)
	var col_b := Color(0.15, 0.30, 0.95, 1.0)
	var col_y := Color(0.95, 0.85, 0.15, 1.0)

	# 1. Orthogonal projection (no perspective foreshortening) + keep_aspect KEEP_HEIGHT vs KEEP_WIDTH.
	# 96x48 viewport (aspect = 2.0).
	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 48))
	ctx.add_world_env(vp, ctx.make_flat_env(bg))

	var cam := Camera3D.new()
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 4.0
	cam.keep_aspect = Camera3D.KEEP_HEIGHT
	cam.near = 0.1
	cam.far = 50.0
	cam.position = Vector3.ZERO
	cam.current = true
	vp.add_child(cam)

	# Two identical 1.0x1.0 quads at very different depths (z=-3 vs z=-18).
	var q_near := MeshInstance3D.new()
	q_near.mesh = ctx.make_quad_mesh(1.0, 1.0)
	q_near.position = Vector3(-2.0, 0.0, -3.0)
	q_near.material_override = ctx.make_unshaded_mat(col_r)
	vp.add_child(q_near)

	var q_far := MeshInstance3D.new()
	q_far.mesh = ctx.make_quad_mesh(1.0, 1.0)
	q_far.position = Vector3(2.0, 0.0, -18.0)
	q_far.material_override = ctx.make_unshaded_mat(col_g)
	vp.add_child(q_far)

	# A marker at (3.0, 0.0, -5.0): visible in KEEP_HEIGHT (X in [-4, 4]), outside in KEEP_WIDTH (X in [-2, 2]).
	var q_edge := MeshInstance3D.new()
	q_edge.mesh = ctx.make_quad_mesh(0.8, 0.8)
	q_edge.position = Vector3(3.0, 0.0, -5.0)
	q_edge.material_override = ctx.make_unshaded_mat(col_b)
	vp.add_child(q_edge)

	# Under KEEP_HEIGHT (X in [-4, 4], Y in [-2, 2]):
	# 1.0 unit = 12 px.
	# q_near at X=-2 -> px [18..29], center 24.
	# q_far  at X=+2 -> px [66..77], center 72.
	# q_edge at X=+3 -> px [79..88], center 84.
	var img_kh: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("ortho_near_center", img_kh, 24, 24, col_r)
	ctx.expect_pixel_rgb("ortho_near_inner_edge", img_kh, 28, 24, col_r)
	ctx.expect_pixel_rgb("ortho_near_outside", img_kh, 32, 24, bg)
	ctx.expect_pixel_rgb("ortho_far_same_size_center", img_kh, 72, 24, col_g)
	ctx.expect_pixel_rgb("ortho_far_same_size_edge", img_kh, 76, 24, col_g)
	ctx.expect_pixel_rgb("ortho_keep_height_shows_x3", img_kh, 84, 24, col_b)

	# Switch to KEEP_WIDTH (X in [-2, 2], Y in [-1, 1]):
	# 1.0 unit = 24 px. Now q_near at X=-2 sits on the left border (x=0..11),
	# q_far at X=+2 sits on the right border (x=84..95), and q_edge at X=+3 is completely clipped!
	cam.keep_aspect = Camera3D.KEEP_WIDTH
	var img_kw: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("ortho_keep_width_near_shifted_to_left_border", img_kw, 6, 24, col_r)
	ctx.expect_pixel_rgb("ortho_keep_width_old_near_now_bg", img_kw, 24, 24, bg)
	ctx.expect_pixel_rgb("ortho_keep_width_far_at_right_border", img_kw, 90, 24, col_g)

	# 2. Oblique / frustum offset camera (PROJECTION_FRUSTUM).
	q_near.visible = false
	q_far.visible = false
	q_edge.visible = false

	var q_fr := MeshInstance3D.new()
	q_fr.mesh = ctx.make_quad_mesh(0.8, 0.8)
	q_fr.position = Vector3(0.0, 0.0, -4.0)
	q_fr.material_override = ctx.make_unshaded_mat(col_y)
	vp.add_child(q_fr)

	cam.keep_aspect = Camera3D.KEEP_HEIGHT
	cam.set_frustum(2.0, Vector2.ZERO, 1.0, 50.0)
	var img_fr0: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("frustum_zero_offset_center", img_fr0, 48, 24, col_y)

	# Shift frustum right by +1.0 at the near plane (width at near plane is size*aspect = 4.0,
	# half-width = 2.0; shifting frustum +1.0 shifts world X=0 left by 0.25 of screen width = 24 px,
	# landing at x = 48 - 24 = 24!).
	cam.set_frustum(2.0, Vector2(1.0, 0.0), 1.0, 50.0)
	var img_fr1: Image = await ctx.read_viewport(vp)
	var proj_p := cam.unproject_position(Vector3(0.0, 0.0, -4.0))
	ctx.expect_pixel_rgb("frustum_offset_old_center_bg", img_fr1, 48, 24, bg)
	ctx.expect_pixel_rgb("frustum_offset_shifted_pos", img_fr1, int(roundf(proj_p.x)), int(roundf(proj_p.y)), col_y)
	ctx.expect_true(
		"frustum_offset_analytical_x",
		absf(proj_p.x - 24.0) <= 1.0,
		"proj_x=%.2f" % proj_p.x,
		"24.0 +/- 1.0"
	)

	# 3. Near and far clipping at expected places.
	var vp_clip: SubViewport = ctx.make_viewport(Vector2i(64, 16))
	ctx.add_world_env(vp_clip, ctx.make_flat_env(bg))
	var cam_clip := Camera3D.new()
	cam_clip.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_clip.size = 2.0
	cam_clip.near = 3.0
	cam_clip.far = 9.0
	cam_clip.position = Vector3.ZERO
	cam_clip.current = true
	vp_clip.add_child(cam_clip)

	# Left slot (x=-3.0 -> px 8): z=-2.0 (< near=3.0 -> CLIPPED) in front of z=-4.0 (VISIBLE green).
	var c_too_near := MeshInstance3D.new()
	c_too_near.mesh = ctx.make_quad_mesh(1.6, 1.6)
	c_too_near.position = Vector3(-3.0, 0.0, -2.0)
	c_too_near.material_override = ctx.make_unshaded_mat(col_r)
	vp_clip.add_child(c_too_near)

	var c_in_near := MeshInstance3D.new()
	c_in_near.mesh = ctx.make_quad_mesh(1.6, 1.6)
	c_in_near.position = Vector3(-3.0, 0.0, -4.0)
	c_in_near.material_override = ctx.make_unshaded_mat(col_g)
	vp_clip.add_child(c_in_near)

	# Mid-left slot (x=-1.0 -> px 24): z=-3.5 (just past near -> VISIBLE blue).
	var c_mid1 := MeshInstance3D.new()
	c_mid1.mesh = ctx.make_quad_mesh(1.6, 1.6)
	c_mid1.position = Vector3(-1.0, 0.0, -3.5)
	c_mid1.material_override = ctx.make_unshaded_mat(col_b)
	vp_clip.add_child(c_mid1)

	# Mid-right slot (x=+1.0 -> px 40): z=-8.5 (just before far -> VISIBLE yellow).
	var c_mid2 := MeshInstance3D.new()
	c_mid2.mesh = ctx.make_quad_mesh(1.6, 1.6)
	c_mid2.position = Vector3(1.0, 0.0, -8.5)
	c_mid2.material_override = ctx.make_unshaded_mat(col_y)
	vp_clip.add_child(c_mid2)

	# Right slot (x=+3.0 -> px 56): z=-10.0 (> far=9.0 -> CLIPPED -> bg).
	var c_too_far := MeshInstance3D.new()
	c_too_far.mesh = ctx.make_quad_mesh(1.6, 1.6)
	c_too_far.position = Vector3(3.0, 0.0, -10.0)
	c_too_far.material_override = ctx.make_unshaded_mat(col_r)
	vp_clip.add_child(c_too_far)

	var img_clip: Image = await ctx.read_viewport(vp_clip)
	ctx.expect_pixel_rgb("near_clip_hides_front_shows_behind", img_clip, 8, 8, col_g)
	ctx.expect_pixel_rgb("inside_near_visible", img_clip, 24, 8, col_b)
	ctx.expect_pixel_rgb("inside_far_visible", img_clip, 40, 8, col_y)
	ctx.expect_pixel_rgb("far_clip_hides_beyond_far", img_clip, 56, 8, bg)

	# 4. Two cameras switched at run time.
	var vp_sw: SubViewport = ctx.make_viewport(Vector2i(24, 24))
	ctx.add_world_env(vp_sw, ctx.make_flat_env(bg))

	var qa_sw := MeshInstance3D.new()
	qa_sw.mesh = ctx.make_quad_mesh(4.0, 4.0)
	qa_sw.position = Vector3(0.0, 0.0, 0.0)
	qa_sw.material_override = ctx.make_unshaded_mat(col_r)
	vp_sw.add_child(qa_sw)

	var qb_sw := MeshInstance3D.new()
	qb_sw.mesh = ctx.make_quad_mesh(4.0, 4.0)
	qb_sw.position = Vector3(20.0, 0.0, 0.0)
	qb_sw.material_override = ctx.make_unshaded_mat(col_b)
	vp_sw.add_child(qb_sw)

	var cam_a: Camera3D = ctx.make_ortho_camera(2.0, 5.0)
	cam_a.position = Vector3(0.0, 0.0, 5.0)
	cam_a.current = true
	vp_sw.add_child(cam_a)

	var cam_b: Camera3D = ctx.make_ortho_camera(2.0, 5.0)
	cam_b.position = Vector3(20.0, 0.0, 5.0)
	cam_b.current = false
	vp_sw.add_child(cam_b)

	var img_sw1: Image = await ctx.read_viewport(vp_sw)
	ctx.expect_pixel_rgb("camera_switch_initial_a", img_sw1, 12, 12, col_r)

	cam_b.make_current()
	var img_sw2: Image = await ctx.read_viewport(vp_sw)
	ctx.expect_pixel_rgb("camera_switch_to_b", img_sw2, 12, 12, col_b)

	cam_a.make_current()
	var img_sw3: Image = await ctx.read_viewport(vp_sw)
	ctx.expect_pixel_rgb("camera_switch_back_to_a", img_sw3, 12, 12, col_r)
	return true
