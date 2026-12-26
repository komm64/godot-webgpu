extends RefCounted
## Dynamic mesh checks: per-frame MultiMesh/ArrayMesh/Skeleton3D/blend shape
## updates over 30 frames, 40 skinned meshes in one picture, and shared particles
## plus skinned mesh rendered by two cameras in two SubViewports in one frame.


static func _make_quad_verts(x0: float, y0: float, x1: float, y1: float, z: float = 0.0) -> PackedVector3Array:
	return PackedVector3Array([
		Vector3(x0, y0, z),
		Vector3(x1, y0, z),
		Vector3(x1, y1, z),
		Vector3(x0, y0, z),
		Vector3(x1, y1, z),
		Vector3(x0, y1, z),
	])


static func _make_box_verts(half: float) -> PackedVector3Array:
	var h := half
	var p := [
		Vector3(-h, -h, h), Vector3(h, -h, h), Vector3(h, h, h), Vector3(-h, h, h),
		Vector3(-h, -h, -h), Vector3(h, -h, -h), Vector3(h, h, -h), Vector3(-h, h, -h),
	]
	var tris := [
		0, 1, 2, 0, 2, 3,  # +Z
		5, 4, 7, 5, 7, 6,  # -Z
		1, 5, 6, 1, 6, 2,  # +X
		4, 0, 3, 4, 3, 7,  # -X
		3, 2, 6, 3, 6, 7,  # +Y
		4, 5, 1, 4, 1, 0,  # -Y
	]
	var out := PackedVector3Array()
	for idx in tris:
		out.append(p[idx])
	return out


static func _make_skinned_mesh(
	verts: PackedVector3Array,
	bone_indices: Array[int],
	bone_weights: Array[float],
	blend_delta: Vector3 = Vector3.ZERO,
	add_blend: bool = false
) -> ArrayMesh:
	var mesh := ArrayMesh.new()
	mesh.blend_shape_mode = Mesh.BLEND_SHAPE_MODE_RELATIVE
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
		for _v in range(verts.size()):
			bs_verts.append(blend_delta)
		bs_arr[Mesh.ARRAY_VERTEX] = bs_verts
		blend_shapes.append(bs_arr)

	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays, blend_shapes, {}, 0)
	return mesh


static func check_meshes_every_frame(ctx) -> bool:
	# MultiMesh buffer rewritten, ArrayMesh rebuilt, Skeleton3D posed, and blend shape animated
	# every frame for 30 frames (f = 0..29). At chosen checkpoints (frames 5, 15, 29), hold the
	# checkpoint state while still applying the per-frame updates for SETTLE_FRAMES so async web
	# readback sees the exact current state and not an old frame.
	var vp_sz := Vector2i(128, 64)
	var ortho := 4.0  # X in [-4, 4], Y in [-2, 2].
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, true, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	# Row 0 (y = +1.5): MultiMesh buffer rewritten every frame.
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.use_colors = true
	mm.mesh = ctx.make_quad_mesh(0.55, 0.55)
	mm.instance_count = 1
	var mmi := MultiMeshInstance3D.new()
	mmi.multimesh = mm
	mmi.material_override = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = COLOR.rgb; }
""")
	vp.add_child(mmi)

	# Shared unshaded uniform-color shader for ArrayMesh, Skeleton3D, and blend shape rows.
	var solid_sh := Shader.new()
	solid_sh.code = """
shader_type spatial;
render_mode unshaded, cull_disabled;
uniform vec3 u_color;
void fragment() { ALBEDO = u_color; }
"""
	var make_solid_mat := func(col: Color) -> ShaderMaterial:
		var m := ShaderMaterial.new()
		m.shader = solid_sh
		m.set_shader_parameter("u_color", Vector3(col.r, col.g, col.b))
		return m

	# Row 1 (y = +0.5): ArrayMesh rebuilt every frame.
	var am_col := Color(0.15, 0.85, 0.35, 1.0)
	var dyn_mesh := ArrayMesh.new()
	var mi_arr := MeshInstance3D.new()
	mi_arr.mesh = dyn_mesh
	mi_arr.material_override = make_solid_mat.call(am_col)
	vp.add_child(mi_arr)

	# Row 2 (y = -0.5): Skeleton3D posed every frame.
	var skel_col := Color(0.2, 0.45, 0.95, 1.0)
	var skel := Skeleton3D.new()
	skel.add_bone("b0")
	skel.set_bone_rest(0, Transform3D.IDENTITY)
	vp.add_child(skel)
	var skin := Skin.new()
	skin.add_bind(0, Transform3D.IDENTITY)
	var mi_skel := MeshInstance3D.new()
	mi_skel.mesh = _make_skinned_mesh(
		_make_quad_verts(-0.275, -0.275, 0.275, 0.275),
		[0, 0, 0, 0],
		[1.0, 0.0, 0.0, 0.0]
	)
	mi_skel.skin = skin
	mi_skel.material_override = make_solid_mat.call(skel_col)
	skel.add_child(mi_skel)
	mi_skel.skeleton = mi_skel.get_path_to(skel)

	# Row 3 (y = -1.5): Blend shape value animated every frame.
	var bs_col := Color(0.95, 0.65, 0.1, 1.0)
	var mi_bs := MeshInstance3D.new()
	mi_bs.mesh = _make_skinned_mesh(
		_make_quad_verts(-0.275, -0.275, 0.275, 0.275),
		[],
		[],
		Vector3(6.0, 0.0, 0.0),
		true
	)
	mi_bs.position = Vector3(-3.0, -1.5, 0.0)
	mi_bs.material_override = make_solid_mat.call(bs_col)
	vp.add_child(mi_bs)

	var frame_x := func(f: int) -> float:
		return -3.0 + 6.0 * (float(f) / 29.0)

	var frame_mm_color := func(f: int) -> Color:
		var t := float(f) / 29.0
		return Color(0.9 - 0.7 * t, 0.2 + 0.6 * t, 0.15 + 0.75 * t, 1.0)

	var apply_frame := func(f: int) -> void:
		var x: float = frame_x.call(f)
		var mc: Color = frame_mm_color.call(f)

		# 1. Rewrite MultiMesh buffer.
		mm.buffer = PackedFloat32Array([
			1.0, 0.0, 0.0, x,
			0.0, 1.0, 0.0, 1.5,
			0.0, 0.0, 1.0, 0.0,
			mc.r, mc.g, mc.b, mc.a,
		])

		# 2. Rebuild ArrayMesh surface.
		dyn_mesh.clear_surfaces()
		var arr := []
		arr.resize(Mesh.ARRAY_MAX)
		arr[Mesh.ARRAY_VERTEX] = _make_quad_verts(x - 0.275, 0.5 - 0.275, x + 0.275, 0.5 + 0.275)
		dyn_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr, [], {}, 0)

		# 3. Pose Skeleton3D.
		skel.set_bone_pose_position(0, Vector3(x, -0.5, 0.0))

		# 4. Animate blend shape weight.
		mi_bs.set_blend_shape_value(0, float(f) / 29.0)

	var checkpoints: Array[int] = [5, 15, 29]
	var row_ys: Array[float] = [1.5, 0.5, -0.5, -1.5]
	var row_names: Array[String] = ["multimesh", "arraymesh", "skeleton", "blendshape"]

	for f in range(30):
		apply_frame.call(f)
		await RenderingServer.frame_post_draw

		if f in checkpoints:
			# Continue rewriting/rebuilding with frame f's state for SETTLE_FRAMES before readback.
			for _s in range(ctx.SETTLE_FRAMES):
				apply_frame.call(f)
				await RenderingServer.frame_post_draw

			var img: Image = vp.get_texture().get_image()
			ctx.expect_all_pixels_valid("frame_%d_valid" % f, img)

			var cur_x: float = frame_x.call(f)
			var row_cols: Array[Color] = [frame_mm_color.call(f), am_col, skel_col, bs_col]
			var old_frames: Array[int] = [0]
			for cp in checkpoints:
				if cp != f:
					old_frames.append(cp)

			for r in range(4):
				var p_cur: Vector2i = ctx.world_to_pixel(Vector2(cur_x, row_ys[r]), vp_sz, ortho)
				ctx.expect_pixel_rgb(
					"f%d_%s_current" % [f, row_names[r]],
					img,
					p_cur.x,
					p_cur.y,
					row_cols[r],
					ctx.TOL_HDR
				)
				for of in old_frames:
					var ox: float = frame_x.call(of)
					var p_old: Vector2i = ctx.world_to_pixel(Vector2(ox, row_ys[r]), vp_sz, ortho)
					ctx.expect_pixel_rgb(
						"f%d_%s_old_f%d_empty" % [f, row_names[r], of],
						img,
						p_old.x,
						p_old.y,
						Color.BLACK,
						ctx.TOL_HDR
					)
	return true


static func check_many_skinned(ctx) -> bool:
	# 40 skinned meshes in an 8x5 grid, each with its own Skeleton3D, distinct 2-bone pose,
	# and unique instance uniform color, sharing one skinned ArrayMesh and one shader.
	var vp_sz := Vector2i(160, 100)
	var ortho := 10.0  # Y in [-5, 5], X in [-8, 8]; each cell is 2x2 units (20x20 px).
	var sc: Dictionary = ctx.make_3d_scene(vp_sz, ortho, true, Color.BLACK)
	var vp: SubViewport = sc["vp"]

	var shared_mesh := _make_skinned_mesh(
		_make_quad_verts(-0.28, -0.28, 0.28, 0.28),
		[0, 1, 0, 0],
		[0.6, 0.4, 0.0, 0.0]
	)
	var shared_mat: ShaderMaterial = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
instance uniform vec3 u_color;
void fragment() {
	ALBEDO = u_color;
}
""")

	var offsets: Array[Vector2] = [
		Vector2(0.45, 0.45),
		Vector2(-0.45, 0.45),
		Vector2(-0.45, -0.45),
		Vector2(0.45, -0.45),
	]
	var expected_entries: Array[Dictionary] = []

	for idx in range(40):
		var col := idx % 8
		var row := idx / 8
		var cx := -7.0 + float(col) * 2.0
		var cy := 4.0 - float(row) * 2.0
		var off := offsets[idx % 4]
		# Give every one of the 40 skeletons a distinct pair of bone poses whose weighted sum
		# (0.6 * p0 + 0.4 * p1) equals off.
		var perp := Vector2(-off.y, off.x) * (0.1 + float(idx) * 0.015)
		var p0 := off + perp
		var p1 := off - perp * 1.5

		var skel := Skeleton3D.new()
		skel.position = Vector3(cx, cy, 0.0)
		skel.add_bone("b0")
		skel.add_bone("b1")
		skel.set_bone_rest(0, Transform3D.IDENTITY)
		skel.set_bone_rest(1, Transform3D.IDENTITY)
		skel.set_bone_pose_position(0, Vector3(p0.x, p0.y, 0.0))
		skel.set_bone_pose_position(1, Vector3(p1.x, p1.y, 0.0))
		vp.add_child(skel)

		var skin := Skin.new()
		skin.add_bind(0, Transform3D.IDENTITY)
		skin.add_bind(1, Transform3D.IDENTITY)

		var u_col := Color(
			0.15 + 0.8 * (float(col) / 7.0),
			0.15 + 0.8 * (float(row) / 4.0),
			0.25 + 0.65 * (float(idx % 4) / 3.0)
		)

		var mi := MeshInstance3D.new()
		mi.mesh = shared_mesh
		mi.skin = skin
		mi.material_override = shared_mat
		mi.set_instance_shader_parameter("u_color", Vector3(u_col.r, u_col.g, u_col.b))
		skel.add_child(mi)
		mi.skeleton = mi.get_path_to(skel)

		expected_entries.append({
			"idx": idx,
			"hit": Vector2(cx + off.x, cy + off.y),
			"miss": Vector2(cx - off.x, cy - off.y),
			"col": u_col,
		})

	var img: Image = await ctx.read_viewport(vp)
	ctx.expect_all_pixels_valid("many_skinned_valid", img)

	for entry in expected_entries:
		var idx: int = entry["idx"]
		var p_hit: Vector2i = ctx.world_to_pixel(entry["hit"], vp_sz, ortho)
		var p_miss: Vector2i = ctx.world_to_pixel(entry["miss"], vp_sz, ortho)
		ctx.expect_pixel_rgb("skinned_%02d_hit" % idx, img, p_hit.x, p_hit.y, entry["col"], ctx.TOL_HDR)
		ctx.expect_pixel_rgb("skinned_%02d_miss" % idx, img, p_miss.x, p_miss.y, Color.BLACK, ctx.TOL_HDR)
	return true


static func check_two_viewports(ctx) -> bool:
	# The same GPUParticles3D and skinned MeshInstance3D in one shared World3D,
	# rendered by two cameras (from +Z and from +X) in two SubViewports in the same frame.
	var vp_sz := Vector2i(64, 64)
	var ortho := 4.0  # X, Y in [-2, 2].
	var shared_world := World3D.new()
	shared_world.environment = ctx.make_flat_env(Color.BLACK)

	var vp_front: SubViewport = ctx.make_viewport(vp_sz, {"world_3d": shared_world, "use_hdr_2d": true})
	var vp_side: SubViewport = ctx.make_viewport(vp_sz, {"world_3d": shared_world, "use_hdr_2d": true})

	# Camera A (front): at (0, 0, 5) looking down -Z -> sees (x, y).
	var cam_front: Camera3D = ctx.make_ortho_camera(ortho, 5.0)
	vp_front.add_child(cam_front)

	# Camera B (side): at (5, 0, 0) looking down -X with up=+Y -> camera right is -Z, so sees (-z, y).
	var cam_side := Camera3D.new()
	cam_side.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam_side.size = ortho
	cam_side.near = 0.05
	cam_side.far = 100.0
	cam_side.transform = Transform3D().looking_at(Vector3(-1.0, 0.0, 0.0), Vector3.UP)
	cam_side.position = Vector3(5.0, 0.0, 0.0)
	cam_side.current = true
	vp_side.add_child(cam_side)

	# 1. Shared skinned cube posed to (+1.1, +0.8, -0.4):
	#    front sees (+1.1, +0.8), side sees (+0.4, +0.8) — distinct screen positions.
	var skel_col := Color(0.2, 0.85, 0.4, 1.0)
	var skel := Skeleton3D.new()
	skel.add_bone("b0")
	skel.set_bone_rest(0, Transform3D.IDENTITY)
	skel.set_bone_pose_position(0, Vector3(1.1, 0.8, -0.4))
	vp_front.add_child(skel)

	var skin := Skin.new()
	skin.add_bind(0, Transform3D.IDENTITY)
	var mi_skel := MeshInstance3D.new()
	mi_skel.mesh = _make_skinned_mesh(_make_box_verts(0.28), [0, 0, 0, 0], [1.0, 0.0, 0.0, 0.0])
	mi_skel.skin = skin
	mi_skel.material_override = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = vec3(0.2, 0.85, 0.4); }
""")
	skel.add_child(mi_skel)
	mi_skel.skeleton = mi_skel.get_path_to(skel)

	# 2. Shared GPUParticles3D with 2 cube particles at asymmetric 3D coordinates:
	#    P0 at (-1.2, -0.8, +0.4) red  -> front (-1.2, -0.8), side (-0.4, -0.8).
	#    P1 at (+0.3, -0.8, -1.2) blue -> front (+0.3, -0.8), side (+1.2, -0.8).
	var p0_col := Color(0.95, 0.25, 0.2, 1.0)
	var p1_col := Color(0.2, 0.4, 0.95, 1.0)
	var p_proc: ShaderMaterial = ctx.make_shader_mat("""
shader_type particles;
void start() {
	TRANSFORM = mat4(1.0);
	if (INDEX == 0u) {
		TRANSFORM[3].xyz = vec3(-1.2, -0.8, 0.4);
		COLOR = vec4(0.95, 0.25, 0.2, 1.0);
	} else {
		TRANSFORM[3].xyz = vec3(0.3, -0.8, -1.2);
		COLOR = vec4(0.2, 0.4, 0.95, 1.0);
	}
}
void process() {
}
""")
	var p_box := BoxMesh.new()
	p_box.size = Vector3(0.5, 0.5, 0.5)
	p_box.material = ctx.make_shader_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() { ALBEDO = COLOR.rgb; }
""")

	var gp := GPUParticles3D.new()
	gp.amount = 2
	gp.lifetime = 2.0
	gp.explosiveness = 1.0
	gp.fixed_fps = 32
	gp.fract_delta = false
	gp.interpolate = false
	gp.speed_scale = 0.0
	gp.local_coords = true
	gp.visibility_aabb = AABB(Vector3(-5, -5, -5), Vector3(10, 10, 10))
	gp.process_material = p_proc
	gp.draw_pass_1 = p_box
	gp.emitting = true
	vp_front.add_child(gp)

	gp.request_particles_process(0.125)
	await ctx.wait_frames()

	# Read both viewports from the exact same frame_post_draw.
	var img_front: Image = vp_front.get_texture().get_image()
	var img_side: Image = vp_side.get_texture().get_image()
	ctx.expect_all_pixels_valid("front_vp_valid", img_front)
	ctx.expect_all_pixels_valid("side_vp_valid", img_side)

	# Front camera (+Z looking -Z) maps (x, y, z) -> (x, y).
	var f_skel: Vector2i = ctx.world_to_pixel(Vector2(1.1, 0.8), vp_sz, ortho)
	var f_p0: Vector2i = ctx.world_to_pixel(Vector2(-1.2, -0.8), vp_sz, ortho)
	var f_p1: Vector2i = ctx.world_to_pixel(Vector2(0.3, -0.8), vp_sz, ortho)
	var f_orig: Vector2i = ctx.world_to_pixel(Vector2(0.0, 0.0), vp_sz, ortho)
	# Side camera (+X looking -X, right=-Z, up=+Y) maps (x, y, z) -> (-z, y).
	var s_skel: Vector2i = ctx.world_to_pixel(Vector2(0.4, 0.8), vp_sz, ortho)
	var s_p0: Vector2i = ctx.world_to_pixel(Vector2(-0.4, -0.8), vp_sz, ortho)
	var s_p1: Vector2i = ctx.world_to_pixel(Vector2(1.2, -0.8), vp_sz, ortho)
	var s_orig: Vector2i = ctx.world_to_pixel(Vector2(0.0, 0.0), vp_sz, ortho)

	ctx.expect_pixel_rgb("front_skinned", img_front, f_skel.x, f_skel.y, skel_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("front_not_at_side_skel", img_front, s_skel.x, s_skel.y, Color.BLACK, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("front_particle0", img_front, f_p0.x, f_p0.y, p0_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("front_particle1", img_front, f_p1.x, f_p1.y, p1_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("front_origin_empty", img_front, f_orig.x, f_orig.y, Color.BLACK, ctx.TOL_HDR)

	ctx.expect_pixel_rgb("side_skinned", img_side, s_skel.x, s_skel.y, skel_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("side_not_at_front_skel", img_side, f_skel.x, f_skel.y, Color.BLACK, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("side_particle0", img_side, s_p0.x, s_p0.y, p0_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("side_particle1", img_side, s_p1.x, s_p1.y, p1_col, ctx.TOL_HDR)
	ctx.expect_pixel_rgb("side_origin_empty", img_side, s_orig.x, s_orig.y, Color.BLACK, ctx.TOL_HDR)
	return true
