extends RefCounted
## Checks for materials, meshes (MultiMesh, Skeleton3D, blend shapes, GPUParticles3D,
## decals, ReflectionProbe), and multiple SubViewports.


static func _make_quad_verts(x0: float, y0: float, x1: float, y1: float, z: float = 0.0) -> PackedVector3Array:
	return PackedVector3Array([
		Vector3(x0, y0, z),
		Vector3(x1, y0, z),
		Vector3(x1, y1, z),
		Vector3(x0, y0, z),
		Vector3(x1, y1, z),
		Vector3(x0, y1, z),
	])


static func _world_to_pixel(pos: Vector2, vp_size: Vector2i, ortho_size: float) -> Vector2i:
	var aspect := float(vp_size.x) / float(vp_size.y)
	var half_h := ortho_size * 0.5
	var half_w := half_h * aspect
	var u := (pos.x + half_w) / (2.0 * half_w)
	var v := (half_h - pos.y) / (2.0 * half_h)
	return Vector2i(int(round(u * float(vp_size.x) - 0.5)), int(round(v * float(vp_size.y) - 0.5)))


static func check_materials(ctx) -> bool:
	# 1. StandardMaterial3D features: albedo, emission, vertex colours, UV2, billboard.
	var bg := Color(0.05, 0.05, 0.1, 1.0)
	var vp1: SubViewport = ctx.make_viewport(Vector2i(96, 16))
	ctx.add_world_env(vp1, ctx.make_flat_env(bg))
	vp1.add_child(ctx.make_ortho_camera(2.0, 5.0))
	# Aspect 6:1, ortho_size=2 -> X in [-6, 6]. 6 slots of width 2 centered at -5, -3, -1, 1, 3, 5
	# -> pixels x = 8, 24, 40, 56, 72, 88, y = 8.

	# Slot 0 (x=-5): Albedo colour * albedo texture.
	var alb_tex_col := Color(0.8, 0.5, 0.4, 1.0)
	var alb_mul_col := Color(0.5, 0.8, 1.0, 1.0)
	var mat_alb := StandardMaterial3D.new()
	mat_alb.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_alb.albedo_color = alb_mul_col
	mat_alb.albedo_texture = ImageTexture.create_from_image(
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, alb_tex_col)
	)
	mat_alb.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	mat_alb.cull_mode = BaseMaterial3D.CULL_DISABLED
	vp1.add_child(ctx.make_quad_node(1.4, 1.4, mat_alb, Vector3(-5.0, 0.0, 0.0)))

	# Slot 1 (x=-3): Emission on a lit material with zero lights.
	var em_col := Color(0.9, 0.35, 0.2, 1.0)
	var mat_em := StandardMaterial3D.new()
	mat_em.albedo_color = Color.BLACK
	mat_em.emission_enabled = true
	mat_em.emission = em_col
	mat_em.emission_energy_multiplier = 1.0
	mat_em.cull_mode = BaseMaterial3D.CULL_DISABLED
	vp1.add_child(ctx.make_quad_node(1.4, 1.4, mat_em, Vector3(-3.0, 0.0, 0.0)))

	# Slot 2 (x=-1): Vertex colours.
	var vcol := Color(0.2, 0.85, 0.45, 1.0)
	var st_vc := SurfaceTool.new()
	st_vc.begin(Mesh.PRIMITIVE_TRIANGLES)
	for v in _make_quad_verts(-1.7, -0.7, -0.3, 0.7):
		st_vc.set_color(vcol)
		st_vc.add_vertex(v)
	var mi_vc := MeshInstance3D.new()
	mi_vc.mesh = st_vc.commit()
	var mat_vc := StandardMaterial3D.new()
	mat_vc.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_vc.vertex_color_use_as_albedo = true
	mat_vc.vertex_color_is_srgb = true
	mat_vc.cull_mode = BaseMaterial3D.CULL_DISABLED
	mi_vc.material_override = mat_vc
	vp1.add_child(mi_vc)

	# Slot 3 (x=+1): UV2 via detail_albedo with DETAIL_UV_2.
	# UV1 sits in the left (red) half; UV2 sits in the right (blue) half.
	var uv2_red := Color(0.9, 0.15, 0.15, 1.0)
	var uv2_blue := Color(0.15, 0.3, 0.9, 1.0)
	var split_img := Image.create(8, 8, false, Image.FORMAT_RGBA8)
	split_img.fill_rect(Rect2i(0, 0, 4, 8), uv2_red)
	split_img.fill_rect(Rect2i(4, 0, 4, 8), uv2_blue)
	var split_tex := ImageTexture.create_from_image(split_img)

	var st_uv2 := SurfaceTool.new()
	st_uv2.begin(Mesh.PRIMITIVE_TRIANGLES)
	for v in _make_quad_verts(0.3, -0.7, 1.7, 0.7):
		st_uv2.set_normal(Vector3(0.0, 0.0, 1.0))
		st_uv2.set_uv(Vector2(0.25, 0.5))
		st_uv2.set_uv2(Vector2(0.75, 0.5))
		st_uv2.add_vertex(v)
	st_uv2.generate_tangents()
	var mi_uv2 := MeshInstance3D.new()
	mi_uv2.mesh = st_uv2.commit()
	var mat_uv2 := StandardMaterial3D.new()
	mat_uv2.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_uv2.albedo_color = Color.WHITE
	mat_uv2.detail_enabled = true
	mat_uv2.detail_uv_layer = BaseMaterial3D.DETAIL_UV_2
	mat_uv2.detail_blend_mode = BaseMaterial3D.BLEND_MODE_MIX
	mat_uv2.detail_albedo = split_tex
	mat_uv2.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
	mat_uv2.cull_mode = BaseMaterial3D.CULL_DISABLED
	mi_uv2.material_override = mat_uv2
	vp1.add_child(mi_uv2)

	# Slots 4 & 5 (x=+3, +5): Billboard enabled vs disabled on edge-on rotated quads.
	var bb_col := Color(0.95, 0.75, 0.15, 1.0)
	var mat_bb_on := StandardMaterial3D.new()
	mat_bb_on.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat_bb_on.albedo_color = bb_col
	mat_bb_on.billboard_mode = BaseMaterial3D.BILLBOARD_ENABLED
	mat_bb_on.cull_mode = BaseMaterial3D.CULL_DISABLED
	var mi_bb_on: MeshInstance3D = ctx.make_quad_node(1.4, 1.4, mat_bb_on, Vector3(3.0, 0.0, 0.0))
	mi_bb_on.rotation.y = PI * 0.5
	vp1.add_child(mi_bb_on)

	var mat_bb_off: StandardMaterial3D = ctx.make_unshaded_mat(bb_col)
	var mi_bb_off: MeshInstance3D = ctx.make_quad_node(1.4, 1.4, mat_bb_off, Vector3(5.0, 0.0, 0.0))
	mi_bb_off.rotation.y = PI * 0.5
	vp1.add_child(mi_bb_off)

	var img1: Image = await ctx.read_viewport(vp1)
	var alb_lin_a: Color = ctx.color_srgb_to_linear(alb_tex_col)
	var alb_lin_b: Color = ctx.color_srgb_to_linear(alb_mul_col)
	var exp_alb: Color = ctx.color_linear_to_srgb(
		Color(alb_lin_a.r * alb_lin_b.r, alb_lin_a.g * alb_lin_b.g, alb_lin_a.b * alb_lin_b.b)
	)
	ctx.expect_pixel_rgb("std_albedo_mul", img1, 8, 8, exp_alb)
	ctx.expect_pixel_rgb("std_emission", img1, 24, 8, em_col)
	ctx.expect_pixel_rgb("std_vertex_color", img1, 40, 8, vcol)
	ctx.expect_pixel_rgb("std_uv2_detail", img1, 56, 8, uv2_blue)
	ctx.expect_pixel_rgb("std_billboard_on", img1, 72, 8, bb_col)
	ctx.expect_pixel_rgb("std_billboard_off_edge_on", img1, 88, 8, bg)

	# 2. StandardMaterial3D normal map under grazing directional light from +X.
	var vp_nm: SubViewport = ctx.make_viewport(Vector2i(48, 16))
	ctx.add_world_env(vp_nm, ctx.make_flat_env(Color.BLACK))
	vp_nm.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var nm_light := DirectionalLight3D.new()
	nm_light.light_color = Color.WHITE
	nm_light.light_energy = 1.5
	vp_nm.add_child(nm_light)
	# Light coming from (+2, 0, +1) toward origin -> N·L is higher for +X-tilted normals.
	nm_light.look_at_from_position(Vector3(2.0, 0.0, 1.0), Vector3.ZERO, Vector3.UP)

	var nm_specs: Array[Dictionary] = [
		{"x": -2.0, "col": Color(0.5, 0.5, 1.0, 1.0)},    # Flat +Z normal
		{"x": 0.0, "col": Color(0.95, 0.5, 0.65, 1.0)},    # Tilted toward +X (toward light)
		{"x": 2.0, "col": Color(0.05, 0.5, 0.65, 1.0)},    # Tilted toward -X (away from light)
	]
	for spec in nm_specs:
		var mat_nm := StandardMaterial3D.new()
		mat_nm.albedo_color = Color(0.8, 0.8, 0.8, 1.0)
		mat_nm.roughness = 1.0
		mat_nm.metallic = 0.0
		mat_nm.metallic_specular = 0.0
		mat_nm.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
		mat_nm.normal_enabled = true
		mat_nm.normal_scale = 1.0
		mat_nm.normal_texture = ImageTexture.create_from_image(
			ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, spec["col"])
		)
		mat_nm.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
		vp_nm.add_child(ctx.make_quad_node(1.5, 1.5, mat_nm, Vector3(spec["x"], 0.0, 0.0)))

	var img_nm: Image = await ctx.read_viewport(vp_nm)
	var nm_flat := img_nm.get_pixel(8, 8).r
	var nm_toward := img_nm.get_pixel(24, 8).r
	var nm_away := img_nm.get_pixel(40, 8).r
	ctx.expect_true(
		"normal_map_tilted_toward_brighter",
		nm_toward > nm_flat + 0.15,
		"toward=%.4f flat=%.4f" % [nm_toward, nm_flat],
		"toward > flat + 0.15"
	)
	ctx.expect_true(
		"normal_map_tilted_away_darker",
		nm_away < nm_flat - 0.15,
		"away=%.4f flat=%.4f" % [nm_away, nm_flat],
		"away < flat - 0.15"
	)

	# 3. ShaderMaterial with instance uniforms shared across 3 MeshInstance3Ds.
	var vp_inst: SubViewport = ctx.make_viewport(Vector2i(48, 16), {"use_hdr_2d": true})
	ctx.add_world_env(vp_inst, ctx.make_flat_env(Color.BLACK))
	vp_inst.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var inst_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
instance uniform vec3 tint_color = vec3(1.0, 1.0, 1.0);
instance uniform float gain = 1.0;
void fragment() {
	ALBEDO = tint_color * gain;
}
""")
	var inst_specs: Array[Dictionary] = [
		{"x": -2.0, "tint": Vector3(0.8, 0.2, 0.1), "gain": 1.0},
		{"x": 0.0, "tint": Vector3(0.2, 0.9, 0.4), "gain": 0.5},
		{"x": 2.0, "tint": Vector3(0.3, 0.4, 0.8), "gain": 1.5},
	]
	for spec in inst_specs:
		var mi: MeshInstance3D = ctx.make_quad_node(1.5, 1.5, inst_mat, Vector3(spec["x"], 0.0, 0.0))
		mi.set_instance_shader_parameter("tint_color", spec["tint"])
		mi.set_instance_shader_parameter("gain", spec["gain"])
		vp_inst.add_child(mi)

	var img_inst: Image = await ctx.read_viewport(vp_inst)
	for i in range(inst_specs.size()):
		var t: Vector3 = inst_specs[i]["tint"]
		var g: float = inst_specs[i]["gain"]
		ctx.expect_pixel_rgb(
			"instance_uniform_%d" % i,
			img_inst,
			8 + i * 16,
			8,
			Color(t.x * g, t.y * g, t.z * g),
			ctx.TOL_HDR
		)

	# 4. 200 meshes with 200 different StandardMaterial3Ds in one picture (20x10 grid).
	var cols := 20
	var rows := 10
	var cell_px := 4
	var vp_200: SubViewport = ctx.make_viewport(Vector2i(cols * cell_px, rows * cell_px))
	ctx.add_world_env(vp_200, ctx.make_flat_env(Color.BLACK))
	vp_200.add_child(ctx.make_ortho_camera(float(rows), 5.0))
	var shared_quad: QuadMesh = ctx.make_quad_mesh(0.9, 0.9)

	var expected_200: Array[Color] = []
	for cy in range(rows):
		for cx in range(cols):
			var c := Color(
				float(cx) / float(cols - 1),
				float(cy) / float(rows - 1),
				float((cx * 3 + cy * 7) % 11) / 10.0,
				1.0
			)
			expected_200.append(c)
			var mi := MeshInstance3D.new()
			mi.mesh = shared_quad
			mi.position = Vector3(float(cx) - float(cols) * 0.5 + 0.5, float(rows) * 0.5 - 0.5 - float(cy), 0.0)
			mi.material_override = ctx.make_unshaded_mat(c)
			vp_200.add_child(mi)

	var img_200: Image = await ctx.read_viewport(vp_200)
	var wrong_200 := 0
	var first_bad := ""
	for cy in range(rows):
		for cx in range(cols):
			var idx := cy * cols + cx
			var got := img_200.get_pixel(cx * cell_px + 2, cy * cell_px + 2)
			var exp: Color = expected_200[idx]
			if (
				not (absf(got.r - exp.r) <= ctx.TOL_8BIT)
				or not (absf(got.g - exp.g) <= ctx.TOL_8BIT)
				or not (absf(got.b - exp.b) <= ctx.TOL_8BIT)
			):
				wrong_200 += 1
				if first_bad.is_empty():
					first_bad = "mesh %d (%d,%d) got %s exp %s" % [
						idx, cx, cy, ctx.fmt_color(got), ctx.fmt_color(exp)
					]
	ctx.expect_true(
		"meshes_200_distinct_materials",
		wrong_200 == 0,
		"%d wrong (%s)" % [wrong_200, first_bad],
		"0 wrong out of 200"
	)
	return true


static func _make_skinned_quad(
	bone_indices: Array[int],
	bone_weights: Array[float],
	half_size: float,
	blend_mode: Mesh.BlendShapeMode = Mesh.BLEND_SHAPE_MODE_RELATIVE,
	blend_delta: Vector3 = Vector3.ZERO,
	add_blend: bool = false
) -> ArrayMesh:
	var verts := _make_quad_verts(-half_size, -half_size, half_size, half_size)
	var mesh := ArrayMesh.new()
	mesh.blend_shape_mode = blend_mode
	if add_blend:
		mesh.add_blend_shape("shift")

	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	if not bone_indices.is_empty():
		var bones := PackedInt32Array()
		var weights := PackedFloat32Array()
		for _v in range(verts.size()):
			for b in bone_indices:
				bones.append(b)
			for w in bone_weights:
				weights.append(w)
		arrays[Mesh.ARRAY_BONES] = bones
		arrays[Mesh.ARRAY_WEIGHTS] = weights

	var blend_shapes: Array = []
	if add_blend:
		var bs_arr := []
		bs_arr.resize(Mesh.ARRAY_MAX)
		var bs_verts := PackedVector3Array()
		for v in verts:
			if blend_mode == Mesh.BLEND_SHAPE_MODE_RELATIVE:
				bs_verts.append(blend_delta)
			else:
				bs_verts.append(v + blend_delta)
		bs_arr[Mesh.ARRAY_VERTEX] = bs_verts
		blend_shapes.append(bs_arr)

	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays, blend_shapes)
	return mesh


static func check_meshes(ctx) -> bool:
	# 1. MultiMesh with per-instance colours.
	var vp_mm: SubViewport = ctx.make_viewport(Vector2i(64, 16), {"use_hdr_2d": true})
	ctx.add_world_env(vp_mm, ctx.make_flat_env(Color.BLACK))
	vp_mm.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.use_colors = true
	mm.mesh = ctx.make_quad_mesh(1.2, 1.2)
	mm.instance_count = 4
	var mm_cols: Array[Color] = [
		Color(0.85, 0.2, 0.15, 1.0),
		Color(0.2, 0.85, 0.3, 1.0),
		Color(0.2, 0.35, 0.9, 1.0),
		Color(0.9, 0.8, 0.15, 1.0),
	]
	for i in range(4):
		mm.set_instance_transform(i, Transform3D(Basis.IDENTITY, Vector3(-3.0 + float(i) * 2.0, 0.0, 0.0)))
		mm.set_instance_color(i, mm_cols[i])
	var mmi := MultiMeshInstance3D.new()
	mmi.multimesh = mm
	mmi.material_override = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = COLOR.rgb; }
""")
	vp_mm.add_child(mmi)

	var img_mm: Image = await ctx.read_viewport(vp_mm)
	for i in range(4):
		ctx.expect_pixel_rgb("multimesh_color_%d" % i, img_mm, 8 + i * 16, 8, mm_cols[i], ctx.TOL_HDR)

	# 2. Skeleton3D and blend shapes.
	var vp_sz := Vector2i(64, 64)
	var ortho := 4.0
	var vp_sk: SubViewport = ctx.make_viewport(vp_sz)
	ctx.add_world_env(vp_sk, ctx.make_flat_env(Color.BLACK))
	vp_sk.add_child(ctx.make_ortho_camera(ortho, 5.0))

	var skel := Skeleton3D.new()
	var skin := Skin.new()
	var poses: Array[Vector3] = [
		Vector3(2.0, 0.0, 0.0),
		Vector3(0.0, 2.0, 0.0),
		Vector3(-1.0, 0.0, 0.0),
		Vector3(0.0, -1.0, 0.0),
	]
	for i in range(poses.size()):
		skel.add_bone("b%d" % i)
		skel.set_bone_rest(i, Transform3D.IDENTITY)
		skel.set_bone_pose_position(i, poses[i])
		skin.add_bind(i, Transform3D.IDENTITY)
	vp_sk.add_child(skel)

	# Weighted displacement: (2*0.4 - 1*0.2, 2*0.3 - 1*0.1) = (0.6, 0.5).
	var col_sk := Color(0.2, 0.85, 0.35, 1.0)
	var mi_sk := MeshInstance3D.new()
	mi_sk.mesh = _make_skinned_quad([0, 1, 2, 3], [0.4, 0.3, 0.2, 0.1], 0.25)
	mi_sk.skin = skin
	mi_sk.material_override = ctx.make_unshaded_mat(col_sk)
	skel.add_child(mi_sk)
	mi_sk.skeleton = mi_sk.get_path_to(skel)

	# Relative blend shape: base at (-1.2, -1.0), delta (+0.8, 0.0), weight 0.75 -> (-0.6, -1.0).
	var col_bs := Color(0.9, 0.45, 0.15, 1.0)
	var mi_bs := MeshInstance3D.new()
	mi_bs.mesh = _make_skinned_quad(
		[], [], 0.22, Mesh.BLEND_SHAPE_MODE_RELATIVE, Vector3(0.8, 0.0, 0.0), true
	)
	mi_bs.position = Vector3(-1.2, -1.0, 0.0)
	mi_bs.set_blend_shape_value(0, 0.75)
	mi_bs.material_override = ctx.make_unshaded_mat(col_bs)
	vp_sk.add_child(mi_bs)

	var img_sk: Image = await ctx.read_viewport(vp_sk)
	var p_sk_src := _world_to_pixel(Vector2(0.0, 0.0), vp_sz, ortho)
	var p_sk_dst := _world_to_pixel(Vector2(0.6, 0.5), vp_sz, ortho)
	ctx.expect_pixel_rgb("skeleton3d_origin_empty", img_sk, p_sk_src.x, p_sk_src.y, Color.BLACK)
	ctx.expect_pixel_rgb("skeleton3d_moved", img_sk, p_sk_dst.x, p_sk_dst.y, col_sk)

	var p_bs_src := _world_to_pixel(Vector2(-1.2, -1.0), vp_sz, ortho)
	var p_bs_dst := _world_to_pixel(Vector2(-0.6, -1.0), vp_sz, ortho)
	ctx.expect_pixel_rgb("blend_shape_src_empty", img_sk, p_bs_src.x, p_bs_src.y, Color.BLACK)
	ctx.expect_pixel_rgb("blend_shape_moved", img_sk, p_bs_dst.x, p_bs_dst.y, col_bs)

	# 3. GPUParticles3D with a deterministic particle shader.
	var vp_pt: SubViewport = ctx.make_viewport(Vector2i(64, 32), {"use_hdr_2d": true})
	ctx.add_world_env(vp_pt, ctx.make_flat_env(Color.BLACK))
	vp_pt.add_child(ctx.make_ortho_camera(2.0, 5.0))

	var proc_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
render_mode disable_velocity, disable_force;

void write_state(uint idx, out mat4 xform, out vec4 col) {
	float x = -1.5 + float(idx);
	xform = mat4(
		vec4(1.0, 0.0, 0.0, 0.0),
		vec4(0.0, 1.0, 0.0, 0.0),
		vec4(0.0, 0.0, 1.0, 0.0),
		vec4(x, 0.0, 0.0, 1.0)
	);
	if (idx == 0u) {
		col = vec4(0.9, 0.2, 0.1, 1.0);
	} else if (idx == 1u) {
		col = vec4(0.2, 0.9, 0.3, 1.0);
	} else if (idx == 2u) {
		col = vec4(0.1, 0.3, 0.9, 1.0);
	} else {
		col = vec4(0.85, 0.75, 0.2, 1.0);
	}
}

void start() { write_state(INDEX, TRANSFORM, COLOR); }
void process() { write_state(INDEX, TRANSFORM, COLOR); }
""")
	var draw_quad: QuadMesh = ctx.make_quad_mesh(0.5, 1.0)
	draw_quad.material = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = COLOR.rgb; }
""")
	var particles := GPUParticles3D.new()
	particles.amount = 4
	particles.lifetime = 10.0
	particles.explosiveness = 1.0
	particles.fixed_fps = 60
	particles.interpolate = false
	particles.use_fixed_seed = true
	particles.seed = 42
	particles.local_coords = true
	particles.visibility_aabb = AABB(Vector3(-5, -5, -5), Vector3(10, 10, 10))
	particles.process_material = proc_mat
	particles.draw_pass_1 = draw_quad
	particles.emitting = true
	vp_pt.add_child(particles)

	var img_pt: Image = await ctx.read_viewport(vp_pt, ctx.SETTLE_FRAMES + 4)
	var pt_cols: Array[Color] = [
		Color(0.9, 0.2, 0.1),
		Color(0.2, 0.9, 0.3),
		Color(0.1, 0.3, 0.9),
		Color(0.85, 0.75, 0.2),
	]
	for i in range(4):
		ctx.expect_pixel_rgb("particles_%d" % i, img_pt, 8 + i * 16, 16, pt_cols[i], ctx.TOL_HDR)
	ctx.expect_pixel_rgb("particles_gap", img_pt, 16, 16, Color.BLACK, ctx.TOL_HDR)

	# 4. Decal: verify pixel inside decal shifts strongly toward decal colour.
	var plane_col := Color(0.15, 0.2, 0.8, 1.0)
	var decal_col := Color(0.9, 0.2, 0.15, 1.0)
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
	var dec_in := img_dec.get_pixel(12, 12)
	var dec_out := img_dec.get_pixel(36, 12)
	ctx.expect_true(
		"decal_shifts_toward_red",
		dec_in.r > dec_out.r + 0.4 and dec_in.b < dec_out.b - 0.3,
		"in=%s out=%s" % [ctx.fmt_color(dec_in), ctx.fmt_color(dec_out)],
		"in.r > out.r + 0.4 and in.b < out.b - 0.3"
	)

	# 5. ReflectionProbe: verify a smooth metallic surface reflects the probe's environment
	# in the right colour direction compared to when no probe is present.
	# Mobile specular occlusion scales indirect_specular_light by ambient luminance, so give
	# the environment a neutral ambient light while keeping probe ambient disabled.
	var vp_rp: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	var env_rp: Environment = ctx.make_flat_env(Color.BLACK)
	env_rp.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env_rp.ambient_light_color = Color(0.25, 0.25, 0.25, 1.0)
	env_rp.ambient_light_energy = 1.0
	ctx.add_world_env(vp_rp, env_rp)
	var cam_rp: Camera3D = ctx.make_perspective_camera(60.0, 0.1, 30.0)
	cam_rp.position = Vector3(0.0, 0.0, 2.5)
	vp_rp.add_child(cam_rp)

	var mirror_mat := StandardMaterial3D.new()
	mirror_mat.albedo_color = Color.WHITE
	mirror_mat.metallic = 1.0
	mirror_mat.roughness = 0.0
	var mirror_box := BoxMesh.new()
	mirror_box.size = Vector3(1.6, 1.6, 0.2)
	var mirror_mi := MeshInstance3D.new()
	mirror_mi.mesh = mirror_box
	mirror_mi.material_override = mirror_mat
	vp_rp.add_child(mirror_mi)

	# Inside-out bright green room surrounding the scene on layer 2 (hidden from the
	# main camera on layer 1, visible to the ReflectionProbe's cubemap capture).
	cam_rp.cull_mask = 1
	var room_box := BoxMesh.new()
	room_box.size = Vector3(10.0, 10.0, 10.0)
	room_box.flip_faces = true
	var room_mi := MeshInstance3D.new()
	room_mi.mesh = room_box
	room_mi.layers = 2
	room_mi.material_override = ctx.make_unshaded_mat(Color(0.0, 1.0, 0.0, 1.0))
	vp_rp.add_child(room_mi)

	var img_rp_off: Image = await ctx.read_viewport(vp_rp)
	var rp_off := img_rp_off.get_pixel(16, 16)
	ctx.expect_true(
		"reflection_probe_off_neutral",
		absf(rp_off.g - rp_off.r) <= ctx.TOL_8BIT and absf(rp_off.g - rp_off.b) <= ctx.TOL_8BIT,
		ctx.fmt_color(rp_off),
		"neutral grey/black without probe"
	)

	var probe := ReflectionProbe.new()
	probe.position = Vector3(0.0, 0.0, 0.5)
	probe.size = Vector3(12.0, 12.0, 12.0)
	probe.intensity = 1.0
	probe.interior = true
	probe.cull_mask = 2
	probe.reflection_mask = 1
	probe.ambient_mode = ReflectionProbe.AMBIENT_DISABLED
	probe.update_mode = ReflectionProbe.UPDATE_ALWAYS
	vp_rp.add_child(probe)

	var img_rp_on: Image = await ctx.read_viewport(vp_rp, ctx.SETTLE_FRAMES + 4)
	var rp_on := img_rp_on.get_pixel(16, 16)
	ctx.expect_true(
		"reflection_probe_on_green",
		rp_on.g > rp_off.g + 0.25 and rp_on.g > rp_on.r + 0.2 and rp_on.g > rp_on.b + 0.2,
		"on=%s off=%s" % [ctx.fmt_color(rp_on), ctx.fmt_color(rp_off)],
		"g increases > 0.25 and dominates r, b"
	)
	return true


static func _make_diag_triangle_mesh() -> ArrayMesh:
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


static func check_multiple_viewports(ctx) -> bool:
	# 1. Three SubViewports of different sizes, HDR, MSAA, and transparent_bg in the same frame.
	var col_a_bg := Color(0.15, 0.3, 0.6, 1.0)
	var col_a_fg := Color(0.85, 0.25, 0.2, 1.0)
	var vp_a: SubViewport = ctx.make_viewport(
		Vector2i(23, 17),
		{"use_hdr_2d": false, "msaa_3d": Viewport.MSAA_DISABLED, "transparent_bg": false}
	)
	ctx.add_world_env(vp_a, ctx.make_flat_env(col_a_bg))
	vp_a.add_child(ctx.make_ortho_camera(2.0, 5.0))
	vp_a.add_child(ctx.make_quad_node(1.0, 1.0, ctx.make_unshaded_mat(col_a_fg)))

	var col_b_hdr := Color(2.25, 0.5, 0.25, 1.0)
	var vp_b: SubViewport = ctx.make_viewport(
		Vector2i(32, 32),
		{"use_hdr_2d": true, "msaa_3d": Viewport.MSAA_2X, "transparent_bg": false}
	)
	ctx.add_world_env(vp_b, ctx.make_flat_env(Color.BLACK))
	vp_b.add_child(ctx.make_ortho_camera(2.0, 5.0))
	var mi_b := MeshInstance3D.new()
	mi_b.mesh = _make_diag_triangle_mesh()
	mi_b.material_override = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(2.25, 0.5, 0.25); }
""")
	vp_b.add_child(mi_b)

	var col_c_fg := Color(0.2, 0.85, 0.45, 1.0)
	var vp_c: SubViewport = ctx.make_viewport(
		Vector2i(40, 28),
		{"use_hdr_2d": false, "msaa_3d": Viewport.MSAA_4X, "transparent_bg": true}
	)
	ctx.add_world_env(vp_c, ctx.make_flat_env(Color.BLACK))
	vp_c.add_child(ctx.make_ortho_camera(2.0, 5.0))
	vp_c.add_child(ctx.make_quad_node(1.2, 1.2, ctx.make_unshaded_mat(col_c_fg)))

	# Wait once and read all three in the same frame.
	await ctx.wait_frames()
	var img_a: Image = vp_a.get_texture().get_image()
	var img_b: Image = vp_b.get_texture().get_image()
	var img_c: Image = vp_c.get_texture().get_image()

	if ctx.expect_size("vp_a_size", img_a, Vector2i(23, 17)):
		ctx.expect_int("vp_a_format", img_a.get_format(), Image.FORMAT_RGB8)
		ctx.expect_pixel_rgb("vp_a_fg", img_a, 11, 8, col_a_fg)
		ctx.expect_pixel_rgb("vp_a_bg", img_a, 2, 2, col_a_bg)

	if ctx.expect_size("vp_b_size", img_b, Vector2i(32, 32)):
		ctx.expect_int("vp_b_format", img_b.get_format(), Image.FORMAT_RGBH)
		ctx.expect_pixel_rgb("vp_b_hdr_interior", img_b, 24, 24, col_b_hdr, ctx.TOL_HDR)
		ctx.expect_pixel_rgb("vp_b_hdr_exterior", img_b, 6, 6, Color.BLACK, ctx.TOL_HDR)
		var edge_b := img_b.get_pixel(16, 15)
		ctx.expect_true(
			"vp_b_msaa2x_edge",
			edge_b.r > 0.2 and edge_b.r < col_b_hdr.r - 0.2,
			"%.4f" % edge_b.r,
			"strictly between 0.2 and %.2f" % (col_b_hdr.r - 0.2)
		)

	if ctx.expect_size("vp_c_size", img_c, Vector2i(40, 28)):
		ctx.expect_int("vp_c_format", img_c.get_format(), Image.FORMAT_RGBA8)
		ctx.expect_pixel_rgba("vp_c_opaque_center", img_c, 20, 14, col_c_fg)
		ctx.expect_pixel_rgba("vp_c_transparent_corner", img_c, 2, 2, Color(0.0, 0.0, 0.0, 0.0))

	# 2. Resize all three SubViewports while drawing and verify updated output.
	vp_a.size = Vector2i(39, 27)
	vp_b.size = Vector2i(48, 48)
	vp_c.size = Vector2i(56, 36)

	await ctx.wait_frames()
	var img_a2: Image = vp_a.get_texture().get_image()
	var img_b2: Image = vp_b.get_texture().get_image()
	var img_c2: Image = vp_c.get_texture().get_image()

	if ctx.expect_size("vp_a_resized_size", img_a2, Vector2i(39, 27)):
		ctx.expect_pixel_rgb("vp_a_resized_fg", img_a2, 19, 13, col_a_fg)
		ctx.expect_pixel_rgb("vp_a_resized_bg", img_a2, 2, 2, col_a_bg)

	if ctx.expect_size("vp_b_resized_size", img_b2, Vector2i(48, 48)):
		ctx.expect_pixel_rgb("vp_b_resized_hdr_interior", img_b2, 36, 36, col_b_hdr, ctx.TOL_HDR)
		ctx.expect_pixel_rgb("vp_b_resized_hdr_exterior", img_b2, 8, 8, Color.BLACK, ctx.TOL_HDR)

	if ctx.expect_size("vp_c_resized_size", img_c2, Vector2i(56, 36)):
		ctx.expect_pixel_rgba("vp_c_resized_opaque", img_c2, 28, 18, col_c_fg)
		ctx.expect_pixel_rgba("vp_c_resized_transparent", img_c2, 2, 2, Color(0.0, 0.0, 0.0, 0.0))
	return true
