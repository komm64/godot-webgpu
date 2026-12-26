extends RefCounted
## Mesh surface, MultiMesh, skeleton, and blend shape checks.


static func _make_quad_verts(x0: float, y0: float, x1: float, y1: float, z: float = 0.0) -> PackedVector3Array:
	return PackedVector3Array([
		Vector3(x0, y0, z),
		Vector3(x1, y0, z),
		Vector3(x1, y1, z),
		Vector3(x0, y0, z),
		Vector3(x1, y1, z),
		Vector3(x0, y1, z),
	])


static func _make_quad_verts_4(x0: float, y0: float, x1: float, y1: float, z: float = 0.0) -> PackedVector3Array:
	return PackedVector3Array([
		Vector3(x0, y0, z),
		Vector3(x1, y0, z),
		Vector3(x1, y1, z),
		Vector3(x0, y1, z),
	])


static func _make_3d_scene(ctx, vp_size: Vector2i, ortho_size: float = 2.0, hdr: bool = false, bg: Color = Color(0.0, 0.0, 0.0, 1.0)) -> Dictionary:
	var vp: SubViewport = ctx.make_viewport(vp_size, {"use_hdr_2d": hdr})
	var env: Environment = ctx.make_flat_env(bg)
	ctx.add_world_env(vp, env)
	var cam: Camera3D = ctx.make_ortho_camera(ortho_size, 5.0)
	vp.add_child(cam)
	return {"vp": vp, "env": env, "cam": cam}


static func _make_shader_mat_3d(code: String) -> ShaderMaterial:
	var sh := Shader.new()
	sh.code = code
	var mat := ShaderMaterial.new()
	mat.shader = sh
	return mat


static func _encode_halfs(vals: Array[float]) -> PackedByteArray:
	var buf := PackedByteArray()
	buf.resize(vals.size() * 2)
	for i in range(vals.size()):
		buf.encode_half(i * 2, vals[i])
	return buf


static func _encode_vec3_bytes(verts: PackedVector3Array) -> PackedByteArray:
	var buf := PackedByteArray()
	buf.resize(verts.size() * 12)
	for i in range(verts.size()):
		var v := verts[i]
		buf.encode_float(i * 12 + 0, v.x)
		buf.encode_float(i * 12 + 4, v.y)
		buf.encode_float(i * 12 + 8, v.z)
	return buf


static func check_mesh_surfaces(ctx) -> bool:
	# 1. ArrayMesh with positions only, normals only, SurfaceTool (UV2 + color), compressed vs uncompressed.
	var bg := Color(0.05, 0.05, 0.05, 1.0)
	var sc := _make_3d_scene(ctx, Vector2i(64, 16), 2.0, true, bg)
	var vp: SubViewport = sc["vp"]
	# Viewport 64x16 with ortho_size = 2.0 -> Y in [-1, 1], X in [-4, 4].
	# 4 slots across X: [-4..-2], [-2..0], [0..2], [2..4], centers at -3, -1, 1, 3 -> pixels x=8, 24, 40, 56, y=8.

	# Slot 0: ArrayMesh with positions only (uncompressed).
	var m_pos := ArrayMesh.new()
	var arr_pos := []
	arr_pos.resize(Mesh.ARRAY_MAX)
	arr_pos[Mesh.ARRAY_VERTEX] = _make_quad_verts(-3.6, -0.6, -2.4, 0.6)
	m_pos.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr_pos, [], {}, 0)
	var mi_pos := MeshInstance3D.new()
	mi_pos.mesh = m_pos
	mi_pos.material_override = _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(0.8, 0.25, 0.15); }
""")
	vp.add_child(mi_pos)

	# Slot 1: ArrayMesh with positions + normals only (compressed attributes enabled).
	var test_n := Vector3(0.6, 0.8, 0.0).normalized()
	var m_norm := ArrayMesh.new()
	var arr_norm := []
	arr_norm.resize(Mesh.ARRAY_MAX)
	arr_norm[Mesh.ARRAY_VERTEX] = _make_quad_verts(-1.6, -0.6, -0.4, 0.6)
	arr_norm[Mesh.ARRAY_NORMAL] = PackedVector3Array([test_n, test_n, test_n, test_n, test_n, test_n])
	m_norm.add_surface_from_arrays(
		Mesh.PRIMITIVE_TRIANGLES, arr_norm, [], {}, Mesh.ARRAY_FLAG_COMPRESS_ATTRIBUTES
	)
	var mi_norm := MeshInstance3D.new()
	mi_norm.mesh = m_norm
	mi_norm.material_override = _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec3 v_norm;
void vertex() { v_norm = NORMAL; }
void fragment() { ALBEDO = v_norm * 0.5 + 0.5; }
""")
	vp.add_child(mi_norm)

	# Slot 2 & 3: SurfaceTool with UV2 and vertex colors (compressed).
	var test_uv2 := Vector2(0.25, 0.75)
	var test_vcol := Color(0.2, 0.7, 0.9, 1.0)
	var st := SurfaceTool.new()
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	for v in _make_quad_verts(0.4, -0.6, 1.6, 0.6):
		st.set_normal(Vector3(0.0, 0.0, 1.0))
		st.set_uv2(test_uv2)
		st.set_color(test_vcol)
		st.add_vertex(v)
	var m_st := st.commit()

	var mi_uv2 := MeshInstance3D.new()
	mi_uv2.mesh = m_st
	mi_uv2.material_override = _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(UV2.x, UV2.y, 0.5); }
""")
	vp.add_child(mi_uv2)

	var mi_vcol := MeshInstance3D.new()
	mi_vcol.mesh = m_st
	mi_vcol.position = Vector3(2.0, 0.0, 0.0)
	mi_vcol.material_override = _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = COLOR.rgb; }
""")
	vp.add_child(mi_vcol)

	var img_basic: Image = await ctx.read_viewport(vp)
	ctx.expect_pixel_rgb("positions_only_inside", img_basic, 8, 8, Color(0.8, 0.25, 0.15), ctx.TOL_HDR)
	ctx.expect_pixel_rgb("positions_only_outside", img_basic, 1, 1, ctx.color_srgb_to_linear(bg), ctx.TOL_HDR)
	ctx.expect_pixel_rgb(
		"normals_only_compressed",
		img_basic,
		24,
		8,
		Color(test_n.x * 0.5 + 0.5, test_n.y * 0.5 + 0.5, test_n.z * 0.5 + 0.5),
		0.02
	)
	ctx.expect_pixel_rgb("surfacetool_uv2", img_basic, 40, 8, Color(test_uv2.x, test_uv2.y, 0.5), ctx.TOL_HDR)
	ctx.expect_pixel_rgb("surfacetool_color", img_basic, 56, 8, test_vcol, ctx.TOL_HDR)

	# 2. Custom data in every format (ARRAY_CUSTOM_RGBA8_UNORM .. ARRAY_CUSTOM_RGBA_FLOAT).
	var custom_cases: Array[Dictionary] = [
		{
			"name": "RGBA8_UNORM",
			"fmt": Mesh.ARRAY_CUSTOM_RGBA8_UNORM,
			"bytes": PackedByteArray([64, 128, 192, 224]),
			"exp": Color(64.0 / 255.0, 128.0 / 255.0, 192.0 / 255.0, 224.0 / 255.0),
			"signed": false,
			"channels": 4,
		},
		{
			"name": "RGBA8_SNORM",
			"fmt": Mesh.ARRAY_CUSTOM_RGBA8_SNORM,
			"bytes": PackedByteArray([(-64) & 0xFF, 64, (-96) & 0xFF, 96]),
			"exp": Color(-64.0 / 127.0, 64.0 / 127.0, -96.0 / 127.0, 96.0 / 127.0),
			"signed": true,
			"channels": 4,
		},
		{
			"name": "RG_HALF",
			"fmt": Mesh.ARRAY_CUSTOM_RG_HALF,
			"bytes": _encode_halfs([0.25, 0.75]),
			"exp": Color(0.25, 0.75, 0.0, 0.0),
			"signed": false,
			"channels": 2,
		},
		{
			"name": "RGBA_HALF",
			"fmt": Mesh.ARRAY_CUSTOM_RGBA_HALF,
			"bytes": _encode_halfs([0.125, 0.375, 0.625, 0.875]),
			"exp": Color(0.125, 0.375, 0.625, 0.875),
			"signed": false,
			"channels": 4,
		},
		{
			"name": "R_FLOAT",
			"fmt": Mesh.ARRAY_CUSTOM_R_FLOAT,
			"floats": PackedFloat32Array([0.625]),
			"exp": Color(0.625, 0.0, 0.0, 0.0),
			"signed": false,
			"channels": 1,
		},
		{
			"name": "RG_FLOAT",
			"fmt": Mesh.ARRAY_CUSTOM_RG_FLOAT,
			"floats": PackedFloat32Array([0.3, 0.8]),
			"exp": Color(0.3, 0.8, 0.0, 0.0),
			"signed": false,
			"channels": 2,
		},
		{
			"name": "RGB_FLOAT",
			"fmt": Mesh.ARRAY_CUSTOM_RGB_FLOAT,
			"floats": PackedFloat32Array([0.2, 0.5, 0.9]),
			"exp": Color(0.2, 0.5, 0.9, 0.0),
			"signed": false,
			"channels": 3,
		},
		{
			"name": "RGBA_FLOAT",
			"fmt": Mesh.ARRAY_CUSTOM_RGBA_FLOAT,
			"floats": PackedFloat32Array([0.15, 0.45, 0.75, 0.95]),
			"exp": Color(0.15, 0.45, 0.75, 0.95),
			"signed": false,
			"channels": 4,
		},
	]

	# 8 custom formats x 2 columns (RGB left, A right) -> 16 tiles of 8x8 = 128x8 HDR viewport.
	var sc_cust := _make_3d_scene(ctx, Vector2i(128, 8), 1.0, true, Color.BLACK)
	var vp_cust: SubViewport = sc_cust["vp"]
	# ortho_size = 1.0, aspect = 16 -> Y in [-0.5, 0.5], X in [-8.0, 8.0] (1.0 unit per format).
	var sh_cust_rgb := _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec4 v_c;
void vertex() { v_c = CUSTOM0; }
void fragment() { ALBEDO = v_c.rgb; }
""")
	var sh_cust_snorm := _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec4 v_c;
void vertex() { v_c = CUSTOM0; }
void fragment() { ALBEDO = v_c.rgb * 0.5 + 0.5; }
""")
	var sh_cust_a := _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec4 v_c;
void vertex() { v_c = CUSTOM0; }
void fragment() { ALBEDO = vec3(v_c.a, 0.0, 0.0); }
""")
	var sh_cust_a_snorm := _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec4 v_c;
void vertex() { v_c = CUSTOM0; }
void fragment() { ALBEDO = vec3(v_c.a * 0.5 + 0.5, 0.0, 0.0); }
""")

	for i in range(custom_cases.size()):
		var cc: Dictionary = custom_cases[i]
		var x_base := -8.0 + float(i) * 2.0
		var m_c := ArrayMesh.new()
		var arr_c := []
		arr_c.resize(Mesh.ARRAY_MAX)
		arr_c[Mesh.ARRAY_VERTEX] = _make_quad_verts(x_base + 0.05, -0.45, x_base + 0.95, 0.45)
		if cc.has("bytes"):
			var per_v: PackedByteArray = cc["bytes"]
			var all_b := PackedByteArray()
			for _v in range(6):
				all_b.append_array(per_v)
			arr_c[Mesh.ARRAY_CUSTOM0] = all_b
		else:
			var per_f: PackedFloat32Array = cc["floats"]
			var all_f := PackedFloat32Array()
			for _v in range(6):
				all_f.append_array(per_f)
			arr_c[Mesh.ARRAY_CUSTOM0] = all_f

		var flags: int = int(cc["fmt"]) << Mesh.ARRAY_FORMAT_CUSTOM0_SHIFT
		m_c.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr_c, [], {}, flags)

		var mi_rgb := MeshInstance3D.new()
		mi_rgb.mesh = m_c
		mi_rgb.material_override = sh_cust_snorm if cc["signed"] else sh_cust_rgb
		vp_cust.add_child(mi_rgb)

		var mi_a := MeshInstance3D.new()
		mi_a.mesh = m_c
		mi_a.position = Vector3(1.0, 0.0, 0.0)
		mi_a.material_override = sh_cust_a_snorm if cc["signed"] else sh_cust_a
		vp_cust.add_child(mi_a)

	var img_cust: Image = await ctx.read_viewport(vp_cust)
	for i in range(custom_cases.size()):
		var cc: Dictionary = custom_cases[i]
		var px_rgb: Color = img_cust.get_pixel(i * 16 + 4, 4)
		var px_a: Color = img_cust.get_pixel(i * 16 + 12, 4)
		var exp: Color = cc["exp"]
		var ch: int = cc["channels"]
		if cc["signed"]:
			exp = Color(exp.r * 0.5 + 0.5, exp.g * 0.5 + 0.5, exp.b * 0.5 + 0.5, exp.a * 0.5 + 0.5)
		if ch == 1:
			ctx.expect_true(
				"custom_%s_r" % cc["name"],
				absf(px_rgb.r - exp.r) <= 0.02,
				"%.4f" % px_rgb.r,
				"%.4f" % exp.r
			)
		elif ch == 2:
			ctx.expect_true(
				"custom_%s_rg" % cc["name"],
				absf(px_rgb.r - exp.r) <= 0.02 and absf(px_rgb.g - exp.g) <= 0.02,
				"(%.4f, %.4f)" % [px_rgb.r, px_rgb.g],
				"(%.4f, %.4f)" % [exp.r, exp.g]
			)
		elif ch == 3:
			ctx.expect_color_rgb("custom_%s_rgb" % cc["name"], px_rgb, exp, 0.02)
		else:
			ctx.expect_color_rgb("custom_%s_rgb" % cc["name"], px_rgb, exp, 0.02)
			ctx.expect_true(
				"custom_%s_a" % cc["name"],
				absf(px_a.r - exp.a) <= 0.02,
				"%.4f" % px_a.r,
				"%.4f" % exp.a
			)

	# 3. 16-bit and 32-bit indices.
	var sc_idx := _make_3d_scene(ctx, Vector2i(32, 16), 2.0, false, Color.BLACK)
	var vp_idx: SubViewport = sc_idx["vp"]

	# Left half: 16-bit indexed quad (4 vertices).
	var m16 := ArrayMesh.new()
	var arr16 := []
	arr16.resize(Mesh.ARRAY_MAX)
	arr16[Mesh.ARRAY_VERTEX] = _make_quad_verts_4(-1.8, -0.8, -0.2, 0.8)
	arr16[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 1, 2, 0, 2, 3])
	m16.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr16)
	var mi16 := MeshInstance3D.new()
	mi16.mesh = m16
	mi16.material_override = ctx.make_unshaded_mat(Color(0.2, 0.85, 0.35, 1.0))
	vp_idx.add_child(mi16)

	# Right half: 32-bit indexed quad (> 65535 vertices, indices > 65535).
	var vcount32 := 65540
	var verts32 := PackedVector3Array()
	verts32.resize(vcount32)
	verts32[65536] = Vector3(0.2, -0.8, 0.0)
	verts32[65537] = Vector3(1.8, -0.8, 0.0)
	verts32[65538] = Vector3(1.8, 0.8, 0.0)
	verts32[65539] = Vector3(0.2, 0.8, 0.0)
	var m32 := ArrayMesh.new()
	var arr32 := []
	arr32.resize(Mesh.ARRAY_MAX)
	arr32[Mesh.ARRAY_VERTEX] = verts32
	arr32[Mesh.ARRAY_INDEX] = PackedInt32Array([65536, 65537, 65538, 65536, 65538, 65539])
	m32.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr32)
	var mi32 := MeshInstance3D.new()
	mi32.mesh = m32
	mi32.material_override = ctx.make_unshaded_mat(Color(0.85, 0.25, 0.75, 1.0))
	vp_idx.add_child(mi32)

	var img_idx: Image = await ctx.read_viewport(vp_idx)
	ctx.expect_pixel_rgb("index_16bit", img_idx, 8, 8, Color(0.2, 0.85, 0.35))
	ctx.expect_pixel_rgb("index_32bit", img_idx, 24, 8, Color(0.85, 0.25, 0.75))

	# 4. surface_update_vertex_region (uncompressed vertices so stride is 12 bytes).
	var sc_upd := _make_3d_scene(ctx, Vector2i(32, 16), 2.0, false, Color.BLACK)
	var vp_upd: SubViewport = sc_upd["vp"]
	var m_upd := ArrayMesh.new()
	var arr_upd := []
	arr_upd.resize(Mesh.ARRAY_MAX)
	arr_upd[Mesh.ARRAY_VERTEX] = _make_quad_verts(-1.8, -0.8, -0.2, 0.8)
	m_upd.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr_upd, [], {}, 0)
	var mi_upd := MeshInstance3D.new()
	mi_upd.mesh = m_upd
	mi_upd.material_override = ctx.make_unshaded_mat(Color(0.9, 0.55, 0.15, 1.0))
	vp_upd.add_child(mi_upd)

	var img_u0: Image = await ctx.read_viewport(vp_upd)
	ctx.expect_pixel_rgb("update_vregion_before_left", img_u0, 8, 8, Color(0.9, 0.55, 0.15))
	ctx.expect_pixel_rgb("update_vregion_before_right", img_u0, 24, 8, Color.BLACK)

	var moved_verts := _make_quad_verts(0.2, -0.8, 1.8, 0.8)
	m_upd.surface_update_vertex_region(0, 0, _encode_vec3_bytes(moved_verts))
	var img_u1: Image = await ctx.read_viewport(vp_upd)
	ctx.expect_pixel_rgb("update_vregion_after_left", img_u1, 8, 8, Color.BLACK)
	ctx.expect_pixel_rgb("update_vregion_after_right", img_u1, 24, 8, Color(0.9, 0.55, 0.15))

	# 5. ImmediateMesh rebuilt every frame.
	var sc_imm := _make_3d_scene(ctx, Vector2i(24, 24), 2.0, false, Color.BLACK)
	var vp_imm: SubViewport = sc_imm["vp"]
	var imm := ImmediateMesh.new()
	var mi_imm := MeshInstance3D.new()
	mi_imm.mesh = imm
	var imm_mat := StandardMaterial3D.new()
	imm_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	imm_mat.vertex_color_use_as_albedo = true
	imm_mat.vertex_color_is_srgb = true
	imm_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	mi_imm.material_override = imm_mat
	vp_imm.add_child(mi_imm)

	var rebuild_imm := func(col: Color) -> void:
		imm.clear_surfaces()
		imm.surface_begin(Mesh.PRIMITIVE_TRIANGLES)
		for v in _make_quad_verts(-0.7, -0.7, 0.7, 0.7):
			imm.surface_set_color(col)
			imm.surface_add_vertex(v)
		imm.surface_end()

	var imm_col_a := Color(0.15, 0.75, 0.85, 1.0)
	var imm_col_b := Color(0.9, 0.2, 0.4, 1.0)
	for _f in range(ctx.SETTLE_FRAMES):
		rebuild_imm.call(imm_col_a)
		await RenderingServer.frame_post_draw
	var img_imm_a: Image = vp_imm.get_texture().get_image()
	ctx.expect_pixel_rgb("immediate_mesh_phase_a", img_imm_a, 12, 12, imm_col_a)

	for _f in range(ctx.SETTLE_FRAMES):
		rebuild_imm.call(imm_col_b)
		await RenderingServer.frame_post_draw
	var img_imm_b: Image = vp_imm.get_texture().get_image()
	ctx.expect_pixel_rgb("immediate_mesh_phase_b", img_imm_b, 12, 12, imm_col_b)

	# 6. Points and lines (exact pixel centers on an odd 15x15 viewport with ortho_size=15).
	var sc_pl := _make_3d_scene(ctx, Vector2i(15, 15), 15.0, false, Color.BLACK)
	var vp_pl: SubViewport = sc_pl["vp"]

	# Single point at world (0, 3, 0) -> pixel (7, 4).
	var m_pt := ArrayMesh.new()
	var arr_pt := []
	arr_pt.resize(Mesh.ARRAY_MAX)
	arr_pt[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3(0.0, 3.0, 0.0)])
	m_pt.add_surface_from_arrays(Mesh.PRIMITIVE_POINTS, arr_pt, [], {}, 0)
	var mi_pt := MeshInstance3D.new()
	mi_pt.mesh = m_pt
	mi_pt.material_override = ctx.make_unshaded_mat(Color(0.9, 0.9, 0.1, 1.0))
	vp_pl.add_child(mi_pt)

	# Horizontal line at y = -3.0 from x = -4.0 to x = 4.0 -> pixels (3..11, 10).
	var m_ln := ArrayMesh.new()
	var arr_ln := []
	arr_ln.resize(Mesh.ARRAY_MAX)
	arr_ln[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3(-4.0, -3.0, 0.0), Vector3(4.0, -3.0, 0.0)])
	m_ln.add_surface_from_arrays(Mesh.PRIMITIVE_LINES, arr_ln, [], {}, 0)
	var mi_ln := MeshInstance3D.new()
	mi_ln.mesh = m_ln
	mi_ln.material_override = ctx.make_unshaded_mat(Color(0.1, 0.85, 0.95, 1.0))
	vp_pl.add_child(mi_ln)

	var img_pl: Image = await ctx.read_viewport(vp_pl)
	ctx.expect_pixel_rgb("primitive_point_hit", img_pl, 7, 4, Color(0.9, 0.9, 0.1))
	ctx.expect_pixel_rgb("primitive_point_miss", img_pl, 7, 6, Color.BLACK)
	ctx.expect_pixel_rgb("primitive_line_hit_mid", img_pl, 7, 10, Color(0.1, 0.85, 0.95))
	ctx.expect_pixel_rgb("primitive_line_hit_left", img_pl, 4, 10, Color(0.1, 0.85, 0.95))
	ctx.expect_pixel_rgb("primitive_line_miss", img_pl, 7, 12, Color.BLACK)
	return true


static func check_multimesh(ctx) -> bool:
	# 1. 2D MultiMesh: transforms, colors, custom data, visible_instance_count, color update, zero instances.
	var vp2: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var bg2 := ColorRect.new()
	bg2.size = Vector2(64, 32)
	bg2.color = Color.BLACK
	vp2.add_child(bg2)

	var quad2 := QuadMesh.new()
	quad2.size = Vector2(10.0, 10.0)

	var mm2 := MultiMesh.new()
	mm2.transform_format = MultiMesh.TRANSFORM_2D
	mm2.use_colors = true
	mm2.use_custom_data = true
	mm2.mesh = quad2
	mm2.instance_count = 4

	var cols2: Array[Color] = [
		Color(0.9, 0.15, 0.15, 1.0),
		Color(0.15, 0.85, 0.2, 1.0),
		Color(0.2, 0.3, 0.9, 1.0),
		Color(0.9, 0.8, 0.15, 1.0),
	]
	var customs2: Array[Color] = [
		Color(0.2, 0.9, 0.8, 1.0),
		Color(0.8, 0.2, 0.9, 1.0),
		Color(0.9, 0.5, 0.2, 1.0),
		Color(0.4, 0.8, 0.3, 1.0),
	]
	for i in range(4):
		var x_c := 8.0 + float(i) * 16.0
		mm2.set_instance_transform_2d(i, Transform2D(0.0, Vector2(x_c, 8.0)))
		mm2.set_instance_color(i, cols2[i])
		mm2.set_instance_custom_data(i, customs2[i])

	var mmi2_col := MultiMeshInstance2D.new()
	mmi2_col.multimesh = mm2
	vp2.add_child(mmi2_col)

	# Second row (y = 24) displays INSTANCE_CUSTOM of the same MultiMesh via a 2D shader.
	var mmi2_cust := MultiMeshInstance2D.new()
	mmi2_cust.multimesh = mm2
	mmi2_cust.position = Vector2(0.0, 16.0)
	var sh2_cust := Shader.new()
	sh2_cust.code = """
shader_type canvas_item;
varying vec4 v_custom;
void vertex() { v_custom = INSTANCE_CUSTOM; }
void fragment() { COLOR = v_custom; }
"""
	var mat2_cust := ShaderMaterial.new()
	mat2_cust.shader = sh2_cust
	mmi2_cust.material = mat2_cust
	vp2.add_child(mmi2_cust)

	var img2_0: Image = await ctx.read_viewport(vp2)
	for i in range(4):
		var px_x := 8 + i * 16
		ctx.expect_pixel_rgb("mm2d_color_%d" % i, img2_0, px_x, 8, cols2[i])
		ctx.expect_pixel_rgb("mm2d_custom_%d" % i, img2_0, px_x, 24, customs2[i])

	# Runtime instance color change + visible_instance_count = 2.
	var new_col0 := Color(0.85, 0.25, 0.75, 1.0)
	mm2.set_instance_color(0, new_col0)
	mm2.visible_instance_count = 2
	var img2_1: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgb("mm2d_color_changed_0", img2_1, 8, 8, new_col0)
	ctx.expect_pixel_rgb("mm2d_visible_1", img2_1, 24, 8, cols2[1])
	ctx.expect_pixel_rgb("mm2d_hidden_2", img2_1, 40, 8, Color.BLACK)
	ctx.expect_pixel_rgb("mm2d_hidden_3", img2_1, 56, 8, Color.BLACK)

	# Zero instances (both visible_instance_count = 0 and a fresh instance_count = 0 MultiMesh).
	mm2.visible_instance_count = 0
	var mm2_empty := MultiMesh.new()
	mm2_empty.transform_format = MultiMesh.TRANSFORM_2D
	mm2_empty.mesh = quad2
	mm2_empty.instance_count = 0
	var mmi2_empty := MultiMeshInstance2D.new()
	mmi2_empty.multimesh = mm2_empty
	vp2.add_child(mmi2_empty)
	var img2_zero: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgb("mm2d_zero_instances", img2_zero, 8, 8, Color.BLACK)

	# 2. 3D MultiMesh: transforms, colors, custom data, visible_instance_count, buffer update, zero instances.
	var sc3 := _make_3d_scene(ctx, Vector2i(64, 32), 2.0, true, Color.BLACK)
	var vp3: SubViewport = sc3["vp"]
	# ortho_size = 2.0, aspect = 2.0 -> Y in [-1, 1], X in [-2, 2].
	var quad3 := QuadMesh.new()
	quad3.size = Vector2(0.7, 0.7)

	var mm3 := MultiMesh.new()
	mm3.transform_format = MultiMesh.TRANSFORM_3D
	mm3.use_colors = true
	mm3.use_custom_data = true
	mm3.mesh = quad3
	mm3.instance_count = 4

	var cols3: Array[Color] = [
		Color(0.8, 0.2, 0.2, 1.0),
		Color(0.2, 0.8, 0.2, 1.0),
		Color(0.2, 0.3, 0.9, 1.0),
		Color(0.85, 0.75, 0.15, 1.0),
	]
	var customs3: Array[Color] = [
		Color(0.15, 0.85, 0.75, 1.0),
		Color(0.75, 0.15, 0.85, 1.0),
		Color(0.9, 0.45, 0.1, 1.0),
		Color(0.35, 0.8, 0.25, 1.0),
	]
	for i in range(4):
		var x_pos := -1.5 + float(i) * 1.0
		mm3.set_instance_transform(i, Transform3D(Basis.IDENTITY, Vector3(x_pos, 0.5, 0.0)))
		mm3.set_instance_color(i, cols3[i])
		mm3.set_instance_custom_data(i, customs3[i])

	var mmi3_col := MultiMeshInstance3D.new()
	mmi3_col.multimesh = mm3
	mmi3_col.material_override = _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = COLOR.rgb; }
""")
	vp3.add_child(mmi3_col)

	var mmi3_cust := MultiMeshInstance3D.new()
	mmi3_cust.multimesh = mm3
	mmi3_cust.position = Vector3(0.0, -1.0, 0.0)
	mmi3_cust.material_override = _make_shader_mat_3d("""
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec4 v_c;
void vertex() { v_c = INSTANCE_CUSTOM; }
void fragment() { ALBEDO = v_c.rgb; }
""")
	vp3.add_child(mmi3_cust)

	var img3_0: Image = await ctx.read_viewport(vp3)
	for i in range(4):
		var px_x := 8 + i * 16
		ctx.expect_pixel_rgb("mm3d_color_%d" % i, img3_0, px_x, 8, cols3[i], ctx.TOL_HDR)
		ctx.expect_pixel_rgb("mm3d_custom_%d" % i, img3_0, px_x, 24, customs3[i], ctx.TOL_HDR)

	# visible_instance_count = 2 and runtime color update.
	var new_col3 := Color(0.6, 0.9, 0.1, 1.0)
	mm3.set_instance_color(1, new_col3)
	mm3.visible_instance_count = 2
	var img3_1: Image = await ctx.read_viewport(vp3)
	ctx.expect_pixel_rgb("mm3d_color_changed_1", img3_1, 24, 8, new_col3, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("mm3d_hidden_2", img3_1, 40, 8, Color.BLACK, ctx.TOL_HDR)

	# Bulk buffer update: restore all 4 instances, swap positions (reverse order) and set new colors.
	mm3.visible_instance_count = -1
	var buf := PackedFloat32Array()
	var buf_cols: Array[Color] = [
		Color(0.1, 0.6, 0.9, 1.0),
		Color(0.9, 0.6, 0.1, 1.0),
		Color(0.5, 0.1, 0.9, 1.0),
		Color(0.1, 0.9, 0.5, 1.0),
	]
	for i in range(4):
		var x_pos := 1.5 - float(i) * 1.0
		# Row-major 3x4 transform matrix (basis rows + origin in col 3).
		buf.append_array(PackedFloat32Array([
			1.0, 0.0, 0.0, x_pos,
			0.0, 1.0, 0.0, 0.5,
			0.0, 0.0, 1.0, 0.0,
		]))
		var c := buf_cols[i]
		buf.append_array(PackedFloat32Array([c.r, c.g, c.b, c.a]))
		var cu := customs3[3 - i]
		buf.append_array(PackedFloat32Array([cu.r, cu.g, cu.b, cu.a]))
	mm3.buffer = buf

	var img3_buf: Image = await ctx.read_viewport(vp3)
	# Instance 0 is now at x=+1.5 (px=56), instance 3 is now at x=-1.5 (px=8).
	ctx.expect_pixel_rgb("mm3d_buffer_inst0", img3_buf, 56, 8, buf_cols[0], ctx.TOL_HDR)
	ctx.expect_pixel_rgb("mm3d_buffer_inst3", img3_buf, 8, 8, buf_cols[3], ctx.TOL_HDR)
	ctx.expect_pixel_rgb("mm3d_buffer_custom0", img3_buf, 56, 24, customs3[3], ctx.TOL_HDR)

	# Zero instances in 3D.
	var mm3_zero := MultiMesh.new()
	mm3_zero.transform_format = MultiMesh.TRANSFORM_3D
	mm3_zero.mesh = quad3
	mm3_zero.instance_count = 0
	var mmi3_zero := MultiMeshInstance3D.new()
	mmi3_zero.multimesh = mm3_zero
	vp3.add_child(mmi3_zero)
	mm3.visible_instance_count = 0
	var img3_zero: Image = await ctx.read_viewport(vp3)
	ctx.expect_pixel_rgb("mm3d_zero_instances", img3_zero, 8, 8, Color.BLACK, ctx.TOL_HDR)
	return true


static func _make_skinned_quad(
	bone_indices: Array[int],
	bone_weights: Array[float],
	use_8_weights: bool,
	half_size: float = 0.25,
	blend_mode: Mesh.BlendShapeMode = Mesh.BLEND_SHAPE_MODE_RELATIVE,
	blend_delta: Vector3 = Vector3.ZERO,
	add_blend: bool = false
) -> ArrayMesh:
	var verts := _make_quad_verts(-half_size, -half_size, half_size, half_size)
	var mesh := ArrayMesh.new()
	mesh.blend_shape_mode = blend_mode
	if add_blend:
		mesh.add_blend_shape("shift")

	var bones := PackedInt32Array()
	var weights := PackedFloat32Array()
	for _v in range(verts.size()):
		for b in bone_indices:
			bones.append(b)
		for w in bone_weights:
			weights.append(w)

	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	if not bone_indices.is_empty():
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

	var flags: int = Mesh.ARRAY_FLAG_USE_8_BONE_WEIGHTS if use_8_weights else 0
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays, blend_shapes, {}, flags)
	return mesh


static func _make_skeleton_with_poses(poses: Array[Vector3]) -> Dictionary:
	var skel := Skeleton3D.new()
	var skin := Skin.new()
	for i in range(poses.size()):
		skel.add_bone("b%d" % i)
		skel.set_bone_rest(i, Transform3D.IDENTITY)
		skel.set_bone_pose_position(i, poses[i])
		skin.add_bind(i, Transform3D.IDENTITY)
	return {"skel": skel, "skin": skin}


static func _world_to_pixel(pos: Vector2, vp_size: Vector2i, ortho_size: float) -> Vector2i:
	var aspect := float(vp_size.x) / float(vp_size.y)
	var half_h := ortho_size * 0.5
	var half_w := half_h * aspect
	var u := (pos.x + half_w) / (2.0 * half_w)
	var v := (half_h - pos.y) / (2.0 * half_h)
	return Vector2i(int(round(u * float(vp_size.x) - 0.5)), int(round(v * float(vp_size.y) - 0.5)))


static func check_skeleton_and_blend_shapes(ctx) -> bool:
	var vp_sz := Vector2i(64, 64)
	var ortho := 4.0  # World X, Y in [-2, 2].

	# 1. Skeleton3D with 4 bone weights.
	var sc4 := _make_3d_scene(ctx, vp_sz, ortho, false, Color.BLACK)
	var vp4: SubViewport = sc4["vp"]
	var poses4: Array[Vector3] = [
		Vector3(2.0, 0.0, 0.0),
		Vector3(0.0, 2.0, 0.0),
		Vector3(-1.0, 0.0, 0.0),
		Vector3(0.0, -1.0, 0.0),
	]
	var weights4: Array[float] = [0.4, 0.3, 0.2, 0.1]
	# Expected net displacement: (2*0.4 - 1*0.2, 2*0.3 - 1*0.1) = (0.6, 0.5).
	var sk4 := _make_skeleton_with_poses(poses4)
	var skel4: Skeleton3D = sk4["skel"]
	vp4.add_child(skel4)
	var mi4 := MeshInstance3D.new()
	mi4.mesh = _make_skinned_quad([0, 1, 2, 3], weights4, false, 0.25)
	mi4.skin = sk4["skin"]
	mi4.material_override = ctx.make_unshaded_mat(Color(0.2, 0.85, 0.3, 1.0))
	skel4.add_child(mi4)
	mi4.skeleton = mi4.get_path_to(skel4)

	var img4: Image = await ctx.read_viewport(vp4)
	var p4_origin := _world_to_pixel(Vector2(0.0, 0.0), vp_sz, ortho)
	var p4_dst := _world_to_pixel(Vector2(0.6, 0.5), vp_sz, ortho)
	ctx.expect_pixel_rgb("skel3d_4w_origin_empty", img4, p4_origin.x, p4_origin.y, Color.BLACK)
	ctx.expect_pixel_rgb("skel3d_4w_moved", img4, p4_dst.x, p4_dst.y, Color(0.2, 0.85, 0.3))

	# 2. Skeleton3D with 8 bone weights (weights 4..7 produce a large extra shift).
	var sc8 := _make_3d_scene(ctx, vp_sz, ortho, false, Color.BLACK)
	var vp8: SubViewport = sc8["vp"]
	var poses8: Array[Vector3] = [
		Vector3(1.0, 0.0, 0.0),
		Vector3(0.0, 1.0, 0.0),
		Vector3(1.0, 0.0, 0.0),
		Vector3(0.0, 1.0, 0.0),
		Vector3(-4.0, 0.0, 0.0),
		Vector3(0.0, -4.0, 0.0),
		Vector3(-2.0, 0.0, 0.0),
		Vector3(0.0, -2.0, 0.0),
	]
	var weights8: Array[float] = [0.1, 0.1, 0.1, 0.1, 0.15, 0.15, 0.15, 0.15]
	# Net X = 0.1 + 0.1 - 0.6 - 0.3 = -0.7, Net Y = 0.1 + 0.1 - 0.6 - 0.3 = -0.7.
	# If only first 4 bones were applied, it would be at (+0.2, +0.2) instead of (-0.7, -0.7).
	var sk8 := _make_skeleton_with_poses(poses8)
	var skel8: Skeleton3D = sk8["skel"]
	vp8.add_child(skel8)
	var mi8 := MeshInstance3D.new()
	mi8.mesh = _make_skinned_quad([0, 1, 2, 3, 4, 5, 6, 7], weights8, true, 0.25)
	mi8.skin = sk8["skin"]
	mi8.material_override = ctx.make_unshaded_mat(Color(0.9, 0.4, 0.15, 1.0))
	skel8.add_child(mi8)
	mi8.skeleton = mi8.get_path_to(skel8)

	var img8: Image = await ctx.read_viewport(vp8)
	var p8_4only := _world_to_pixel(Vector2(0.2, 0.2), vp_sz, ortho)
	var p8_dst := _world_to_pixel(Vector2(-0.7, -0.7), vp_sz, ortho)
	ctx.expect_pixel_rgb("skel3d_8w_not_at_4w_pos", img8, p8_4only.x, p8_4only.y, Color.BLACK)
	ctx.expect_pixel_rgb("skel3d_8w_moved", img8, p8_dst.x, p8_dst.y, Color(0.9, 0.4, 0.15))

	# 3. Blend shapes: RELATIVE, NORMALIZED, and combined with Skeleton3D.
	var sc_bs := _make_3d_scene(ctx, vp_sz, ortho, false, Color.BLACK)
	var vp_bs: SubViewport = sc_bs["vp"]

	# Relative blend shape: base at (-1.0, 1.0), delta (+0.8, 0), weight 0.75 -> (-0.4, 1.0).
	var m_rel := _make_skinned_quad(
		[], [], false, 0.2, Mesh.BLEND_SHAPE_MODE_RELATIVE, Vector3(0.8, 0.0, 0.0), true
	)
	var mi_rel := MeshInstance3D.new()
	mi_rel.mesh = m_rel
	mi_rel.position = Vector3(-1.0, 1.0, 0.0)
	mi_rel.set_blend_shape_value(0, 0.75)
	mi_rel.material_override = ctx.make_unshaded_mat(Color(0.2, 0.7, 0.95, 1.0))
	vp_bs.add_child(mi_rel)

	# Normalized blend shape: base at (-1.0, 0.0), target delta (+1.2, 0), weight 0.5 -> (-0.4, 0.0).
	var m_norm := _make_skinned_quad(
		[], [], false, 0.2, Mesh.BLEND_SHAPE_MODE_NORMALIZED, Vector3(1.2, 0.0, 0.0), true
	)
	var mi_norm := MeshInstance3D.new()
	mi_norm.mesh = m_norm
	mi_norm.position = Vector3(-1.0, 0.0, 0.0)
	mi_norm.set_blend_shape_value(0, 0.5)
	mi_norm.material_override = ctx.make_unshaded_mat(Color(0.95, 0.8, 0.15, 1.0))
	vp_bs.add_child(mi_norm)

	# Blend shape + Skeleton3D together: base at (0, -1.0), blend (+0.9, 0), skeleton (0, +0.8) -> (+0.9, -0.2).
	var sk_both := _make_skeleton_with_poses([Vector3(0.0, 0.8, 0.0), Vector3.ZERO, Vector3.ZERO, Vector3.ZERO])
	var skel_both: Skeleton3D = sk_both["skel"]
	skel_both.position = Vector3(0.0, -1.0, 0.0)
	vp_bs.add_child(skel_both)
	var mi_both := MeshInstance3D.new()
	mi_both.mesh = _make_skinned_quad(
		[0, 1, 2, 3],
		[1.0, 0.0, 0.0, 0.0],
		false,
		0.2,
		Mesh.BLEND_SHAPE_MODE_RELATIVE,
		Vector3(0.9, 0.0, 0.0),
		true
	)
	mi_both.skin = sk_both["skin"]
	mi_both.set_blend_shape_value(0, 1.0)
	mi_both.material_override = ctx.make_unshaded_mat(Color(0.85, 0.2, 0.85, 1.0))
	skel_both.add_child(mi_both)
	mi_both.skeleton = mi_both.get_path_to(skel_both)

	var img_bs: Image = await ctx.read_viewport(vp_bs)
	var p_rel_src := _world_to_pixel(Vector2(-1.0, 1.0), vp_sz, ortho)
	var p_rel_dst := _world_to_pixel(Vector2(-0.4, 1.0), vp_sz, ortho)
	ctx.expect_pixel_rgb("blend_relative_src_empty", img_bs, p_rel_src.x, p_rel_src.y, Color.BLACK)
	ctx.expect_pixel_rgb("blend_relative_dst", img_bs, p_rel_dst.x, p_rel_dst.y, Color(0.2, 0.7, 0.95))

	var p_norm_src := _world_to_pixel(Vector2(-1.0, 0.0), vp_sz, ortho)
	var p_norm_dst := _world_to_pixel(Vector2(-0.4, 0.0), vp_sz, ortho)
	ctx.expect_pixel_rgb("blend_normalized_src_empty", img_bs, p_norm_src.x, p_norm_src.y, Color.BLACK)
	ctx.expect_pixel_rgb("blend_normalized_dst", img_bs, p_norm_dst.x, p_norm_dst.y, Color(0.95, 0.8, 0.15))

	var p_both_only_bs := _world_to_pixel(Vector2(0.9, -1.0), vp_sz, ortho)
	var p_both_only_sk := _world_to_pixel(Vector2(0.0, -0.2), vp_sz, ortho)
	var p_both_dst := _world_to_pixel(Vector2(0.9, -0.2), vp_sz, ortho)
	ctx.expect_pixel_rgb("blend_and_skel_not_bs_only", img_bs, p_both_only_bs.x, p_both_only_bs.y, Color.BLACK)
	ctx.expect_pixel_rgb("blend_and_skel_not_sk_only", img_bs, p_both_only_sk.x, p_both_only_sk.y, Color.BLACK)
	ctx.expect_pixel_rgb("blend_and_skel_dst", img_bs, p_both_dst.x, p_both_dst.y, Color(0.85, 0.2, 0.85))

	# 4. Polygon2D with a Skeleton2D.
	var vp2: SubViewport = ctx.make_viewport(Vector2i(64, 48))
	var bg2 := ColorRect.new()
	bg2.size = Vector2(64, 48)
	bg2.color = Color.BLACK
	vp2.add_child(bg2)

	var skel2 := Skeleton2D.new()
	vp2.add_child(skel2)
	var bone0 := Bone2D.new()
	bone0.name = "Bone0"
	bone0.rest = Transform2D.IDENTITY
	bone0.set_autocalculate_length_and_angle(false)
	bone0.set_length(10.0)
	skel2.add_child(bone0)

	var bone1 := Bone2D.new()
	bone1.name = "Bone1"
	bone1.rest = Transform2D.IDENTITY
	bone1.set_autocalculate_length_and_angle(false)
	bone1.set_length(10.0)
	skel2.add_child(bone1)

	var poly2 := Polygon2D.new()
	poly2.polygon = PackedVector2Array([
		Vector2(4.0, 4.0),
		Vector2(16.0, 4.0),
		Vector2(16.0, 16.0),
		Vector2(4.0, 16.0),
	])
	poly2.color = Color(0.2, 0.9, 0.65, 1.0)
	vp2.add_child(poly2)
	poly2.skeleton = poly2.get_path_to(skel2)
	poly2.add_bone(NodePath("Bone0"), PackedFloat32Array([0.5, 0.5, 0.5, 0.5]))
	poly2.add_bone(NodePath("Bone1"), PackedFloat32Array([0.5, 0.5, 0.5, 0.5]))

	# Move Bone0 by (+40, 0) and Bone1 by (0, +24) -> weighted displacement (+20, +12).
	# Original center (10, 10) moves to (30, 22).
	bone0.position = Vector2(40.0, 0.0)
	bone1.position = Vector2(0.0, 24.0)

	var img_sk2: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgb("poly2d_skel2d_src_empty", img_sk2, 10, 10, Color.BLACK)
	ctx.expect_pixel_rgb("poly2d_skel2d_moved", img_sk2, 30, 22, Color(0.2, 0.9, 0.65))
	return true
