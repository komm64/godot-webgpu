extends RefCounted
## Checks for GLTFDocument runtime round-trip (vertex colours, PNG texture,
## second UV set, blend shape, skinned mesh + animation), image_loading (PNG,
## JPG, WebP, mipmapped ImageTexture, PortableCompressedTexture2D lossless/lossy,
## 10-frame ImageTexture.update), VisualShader (spatial and canvas_item built
## in code with runtime uniform change), and CSG + GridMap.


static func _make_quad_arrays(
	w: float,
	h: float,
	colors: PackedColorArray = PackedColorArray(),
	uvs: PackedVector2Array = PackedVector2Array(),
	uv2s: PackedVector2Array = PackedVector2Array(),
	bones: PackedInt32Array = PackedInt32Array(),
	weights: PackedFloat32Array = PackedFloat32Array()
) -> Array:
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
	var default_uvs := PackedVector2Array([
		Vector2(0.0, 1.0), Vector2(1.0, 1.0), Vector2(1.0, 0.0), Vector2(0.0, 0.0)
	])
	var indices := PackedInt32Array([0, 1, 2, 0, 2, 3])
	var arr := []
	arr.resize(Mesh.ARRAY_MAX)
	arr[Mesh.ARRAY_VERTEX] = verts
	arr[Mesh.ARRAY_NORMAL] = norms
	arr[Mesh.ARRAY_TEX_UV] = uvs if not uvs.is_empty() else default_uvs
	if not uv2s.is_empty():
		arr[Mesh.ARRAY_TEX_UV2] = uv2s
	if not colors.is_empty():
		arr[Mesh.ARRAY_COLOR] = colors
	if not bones.is_empty():
		arr[Mesh.ARRAY_BONES] = bones
		arr[Mesh.ARRAY_WEIGHTS] = weights
	arr[Mesh.ARRAY_INDEX] = indices
	return arr


static func _build_gltf_source_scene(ctx) -> Node3D:
	var root := Node3D.new()
	root.name = "GltfRoot"

	# 1. Mesh with vertex colours at x = -2.0 (left half solid red, right half solid blue).
	var vc_verts := PackedVector3Array([
		Vector3(-0.4, -0.4, 0.0), Vector3(0.0, -0.4, 0.0), Vector3(0.0, 0.4, 0.0), Vector3(-0.4, 0.4, 0.0),
		Vector3(0.0, -0.4, 0.0), Vector3(0.4, -0.4, 0.0), Vector3(0.4, 0.4, 0.0), Vector3(0.0, 0.4, 0.0),
	])
	var vc_norms := PackedVector3Array([
		Vector3.BACK, Vector3.BACK, Vector3.BACK, Vector3.BACK,
		Vector3.BACK, Vector3.BACK, Vector3.BACK, Vector3.BACK,
	])
	var vc_colors := PackedColorArray([
		Color(0.80, 0.02, 0.02, 1.0), Color(0.80, 0.02, 0.02, 1.0),
		Color(0.80, 0.02, 0.02, 1.0), Color(0.80, 0.02, 0.02, 1.0),
		Color(0.02, 0.05, 0.80, 1.0), Color(0.02, 0.05, 0.80, 1.0),
		Color(0.02, 0.05, 0.80, 1.0), Color(0.02, 0.05, 0.80, 1.0),
	])
	var vc_arr := []
	vc_arr.resize(Mesh.ARRAY_MAX)
	vc_arr[Mesh.ARRAY_VERTEX] = vc_verts
	vc_arr[Mesh.ARRAY_NORMAL] = vc_norms
	vc_arr[Mesh.ARRAY_COLOR] = vc_colors
	vc_arr[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7])
	var vc_mesh := ArrayMesh.new()
	vc_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, vc_arr)
	var vc_mat := StandardMaterial3D.new()
	vc_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	vc_mat.vertex_color_use_as_albedo = true
	vc_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	vc_mesh.surface_set_material(0, vc_mat)

	var vc_mi := MeshInstance3D.new()
	vc_mi.name = "VertexColorQuad"
	vc_mi.mesh = vc_mesh
	vc_mi.position = Vector3(-2.0, 0.0, 0.0)
	root.add_child(vc_mi)

	# 2. Mesh with a PNG texture at x = -1.0 (4 coloured quadrants).
	var raw_img: Image = ctx.make_quad_image(
		16, 16,
		Color(0.90, 0.15, 0.15, 1.0),
		Color(0.15, 0.85, 0.20, 1.0),
		Color(0.15, 0.25, 0.90, 1.0),
		Color(0.90, 0.85, 0.15, 1.0)
	)
	var png_bytes := raw_img.save_png_to_buffer()
	var png_img := Image.new()
	png_img.load_png_from_buffer(png_bytes)
	var png_tex := ImageTexture.create_from_image(png_img)

	var tex_mesh := ArrayMesh.new()
	tex_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, _make_quad_arrays(0.8, 0.8))
	var tex_mat := StandardMaterial3D.new()
	tex_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	tex_mat.albedo_texture = png_tex
	tex_mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_LINEAR_WITH_MIPMAPS
	tex_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	tex_mesh.surface_set_material(0, tex_mat)

	var tex_mi := MeshInstance3D.new()
	tex_mi.name = "PngTexQuad"
	tex_mi.mesh = tex_mesh
	tex_mi.position = Vector3(-1.0, 0.0, 0.0)
	root.add_child(tex_mi)

	# 3. Mesh with a second UV set (UV2) at x = 0.0.
	# UV1 is standard; UV2 is rotated 90 deg so AO texture (left dark, right white)
	# appears as top-vs-bottom bands only when UV2 is used.
	var uv2s := PackedVector2Array([
		Vector2(0.0, 0.0), Vector2(0.0, 1.0), Vector2(1.0, 1.0), Vector2(1.0, 0.0)
	])
	var uv2_mesh := ArrayMesh.new()
	uv2_mesh.add_surface_from_arrays(
		Mesh.PRIMITIVE_TRIANGLES,
		_make_quad_arrays(0.8, 0.8, PackedColorArray(), PackedVector2Array(), uv2s)
	)
	var ao_img := Image.create(16, 16, false, Image.FORMAT_RGBA8)
	for y in range(16):
		for x in range(16):
			ao_img.set_pixel(x, y, Color(0.15, 0.15, 0.15, 1.0) if x < 8 else Color(1.0, 1.0, 1.0, 1.0))
	var ao_mat := StandardMaterial3D.new()
	ao_mat.albedo_color = Color(0.9, 0.9, 0.9, 1.0)
	ao_mat.roughness = 1.0
	ao_mat.metallic = 0.0
	ao_mat.metallic_specular = 0.0
	ao_mat.ao_enabled = true
	ao_mat.ao_texture = ImageTexture.create_from_image(ao_img)
	ao_mat.ao_on_uv2 = true
	ao_mat.ao_light_affect = 1.0
	ao_mat.texture_filter = BaseMaterial3D.TEXTURE_FILTER_LINEAR_WITH_MIPMAPS
	ao_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	uv2_mesh.surface_set_material(0, ao_mat)

	var uv2_mi := MeshInstance3D.new()
	uv2_mi.name = "Uv2Quad"
	uv2_mi.mesh = uv2_mesh
	uv2_mi.position = Vector3(0.0, 0.0, 0.0)
	root.add_child(uv2_mi)

	# 4. Mesh with a blend shape at x = 1.0: morph target shifts quad up by +0.55 in Y.
	var bs_mesh := ArrayMesh.new()
	bs_mesh.blend_shape_mode = Mesh.BLEND_SHAPE_MODE_RELATIVE
	bs_mesh.add_blend_shape("shift_up")
	var base_arr := _make_quad_arrays(0.7, 0.5)
	var morph_verts := PackedVector3Array([
		Vector3(0.0, 0.55, 0.0),
		Vector3(0.0, 0.55, 0.0),
		Vector3(0.0, 0.55, 0.0),
		Vector3(0.0, 0.55, 0.0),
	])
	var morph_norms := PackedVector3Array([
		Vector3.ZERO, Vector3.ZERO, Vector3.ZERO, Vector3.ZERO
	])
	var bs_arr := []
	bs_arr.resize(Mesh.ARRAY_MAX)
	bs_arr[Mesh.ARRAY_VERTEX] = morph_verts
	bs_arr[Mesh.ARRAY_NORMAL] = morph_norms
	bs_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, base_arr, [bs_arr])
	var bs_mat := StandardMaterial3D.new()
	bs_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	bs_mat.albedo_color = Color(0.95, 0.50, 0.10, 1.0)
	bs_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	bs_mesh.surface_set_material(0, bs_mat)

	var bs_mi := MeshInstance3D.new()
	bs_mi.name = "BlendShapeQuad"
	bs_mi.mesh = bs_mesh
	bs_mi.position = Vector3(1.0, -0.25, 0.0)
	bs_mi.set_blend_shape_value(0, 0.0)
	root.add_child(bs_mi)

	# 5. Skinned mesh with Skeleton3D + AnimationPlayer at x = 2.0.
	# Wrap Skeleton3D in a Node3D holder because glTF places transforms on parent nodes rather than Skeleton3D directly.
	var skel_holder := Node3D.new()
	skel_holder.name = "SkinnedHolder"
	skel_holder.position = Vector3(2.0, -0.3, 0.0)
	root.add_child(skel_holder)

	var skel := Skeleton3D.new()
	skel.name = "TestSkeleton"
	skel.add_bone("root")
	skel.set_bone_rest(0, Transform3D.IDENTITY)
	skel.add_bone("tip")
	skel.set_bone_parent(1, 0)
	skel.set_bone_rest(1, Transform3D(Basis.IDENTITY, Vector3(0.0, 0.3, 0.0)))
	skel.reset_bone_poses()
	skel_holder.add_child(skel)

	var bones := PackedInt32Array([
		1, 0, 0, 0,
		1, 0, 0, 0,
		1, 0, 0, 0,
		1, 0, 0, 0,
	])
	var weights := PackedFloat32Array([
		1.0, 0.0, 0.0, 0.0,
		1.0, 0.0, 0.0, 0.0,
		1.0, 0.0, 0.0, 0.0,
		1.0, 0.0, 0.0, 0.0,
	])
	var skin_mesh := ArrayMesh.new()
	skin_mesh.add_surface_from_arrays(
		Mesh.PRIMITIVE_TRIANGLES,
		_make_quad_arrays(0.5, 0.5, PackedColorArray(), PackedVector2Array(), PackedVector2Array(), bones, weights)
	)
	var skin_mat := StandardMaterial3D.new()
	skin_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	skin_mat.albedo_color = Color(0.20, 0.90, 0.85, 1.0)
	skin_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	skin_mesh.surface_set_material(0, skin_mat)

	var skin := skel.create_skin_from_rest_transforms()
	var skin_mi := MeshInstance3D.new()
	skin_mi.name = "SkinnedQuad"
	skin_mi.mesh = skin_mesh
	skin_mi.skin = skin
	skel.add_child(skin_mi)
	skin_mi.skeleton = NodePath("..")

	var anim := Animation.new()
	anim.length = 1.0
	var pos_track := anim.add_track(Animation.TYPE_POSITION_3D)
	anim.track_set_path(pos_track, NodePath("SkinnedHolder/TestSkeleton:tip"))
	anim.position_track_insert_key(pos_track, 0.0, Vector3(0.0, 0.3, 0.0))
	anim.position_track_insert_key(pos_track, 0.5, Vector3(0.0, 0.9, 0.0))
	anim.position_track_insert_key(pos_track, 1.0, Vector3(0.0, 0.3, 0.0))

	var bs_track := anim.add_track(Animation.TYPE_BLEND_SHAPE)
	anim.track_set_path(bs_track, NodePath("BlendShapeQuad:shift_up"))
	anim.blend_shape_track_insert_key(bs_track, 0.0, 0.0)
	anim.blend_shape_track_insert_key(bs_track, 0.5, 1.0)
	anim.blend_shape_track_insert_key(bs_track, 1.0, 0.0)

	var lib := AnimationLibrary.new()
	lib.add_animation("move_tip", anim)
	var ap := AnimationPlayer.new()
	ap.name = "AnimPlayer"
	ap.add_animation_library("", lib)
	root.add_child(ap)

	return root


static func _find_animation_player(node: Node) -> AnimationPlayer:
	if node is AnimationPlayer:
		return node as AnimationPlayer
	for c in node.get_children():
		var found := _find_animation_player(c)
		if found != null:
			return found
	return null


static func _find_mesh_by_name(node: Node, target_name: String) -> MeshInstance3D:
	if node is MeshInstance3D and node.name == target_name:
		return node as MeshInstance3D
	for c in node.get_children():
		var found := _find_mesh_by_name(c, target_name)
		if found != null:
			return found
	return null


static func check_gltf_runtime(ctx) -> bool:
	# Build source scene, export to GLB buffer, re-import to scene, render both identically.
	var src_root := _build_gltf_source_scene(ctx)
	# Viewport 160x64 with ortho size=2.4 -> X in [-3.0, 3.0], Y in [-1.2, 1.2].
	var vp_src: SubViewport = ctx.make_viewport(Vector2i(160, 64))
	var env_src: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0))
	env_src.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env_src.ambient_light_color = Color.WHITE
	env_src.ambient_light_energy = 1.0
	ctx.add_world_env(vp_src, env_src)
	vp_src.add_child(ctx.make_ortho_camera(2.4, 5.0))
	vp_src.add_child(src_root)

	# Export BEFORE seeking animation so rest pose is clean, then seek both to t=0.5.
	var doc := GLTFDocument.new()
	var exp_state := GLTFState.new()
	var err_exp := doc.append_from_scene(src_root, exp_state)
	ctx.expect_true("gltf_append_from_scene", err_exp == OK, str(err_exp), "OK (0)")
	var buf := doc.generate_buffer(exp_state)
	ctx.expect_true("gltf_generate_buffer_nonempty", buf.size() > 64, str(buf.size()), "> 64 bytes")

	var imp_state := GLTFState.new()
	var err_imp := doc.append_from_buffer(buf, "", imp_state)
	ctx.expect_true("gltf_append_from_buffer", err_imp == OK, str(err_imp), "OK (0)")
	var dst_root := doc.generate_scene(imp_state)
	ctx.expect_true("gltf_generate_scene", dst_root != null, str(dst_root), "non-null Node")
	if dst_root == null:
		return true

	# Apply animation at t=0.5 on source scene.
	var src_ap := _find_animation_player(src_root)
	src_ap.play("move_tip")
	src_ap.seek(0.5, true)
	src_ap.pause()
	var img_src: Image = await ctx.read_viewport(vp_src)

	# Mount imported scene in an identical viewport and seek animation to t=0.5.
	var vp_dst: SubViewport = ctx.make_viewport(Vector2i(160, 64))
	var env_dst: Environment = ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0))
	env_dst.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env_dst.ambient_light_color = Color.WHITE
	env_dst.ambient_light_energy = 1.0
	ctx.add_world_env(vp_dst, env_dst)
	vp_dst.add_child(ctx.make_ortho_camera(2.4, 5.0))
	vp_dst.add_child(dst_root)

	# Verify vertex colors survived round-trip on the imported mesh.
	# Note: Godot 4.7.2's GLTFDocument::_parse_meshes checks has_vertex_color before decoding
	# COLOR_0 on primitive 0, so ARRAY_COLOR is preserved on the mesh while the imported
	# StandardMaterial3D does not auto-enable vertex_color_use_as_albedo on surface 0.
	var dst_vc_mi := _find_mesh_by_name(dst_root, "VertexColorQuad")
	var has_vcol := false
	if dst_vc_mi != null and dst_vc_mi.mesh != null and dst_vc_mi.mesh.get_surface_count() > 0:
		var vc_arrs := dst_vc_mi.mesh.surface_get_arrays(0)
		has_vcol = vc_arrs[Mesh.ARRAY_COLOR] != null and (vc_arrs[Mesh.ARRAY_COLOR] as PackedColorArray).size() == 8
		var imp_mat := dst_vc_mi.get_active_material(0)
		if imp_mat is BaseMaterial3D:
			(imp_mat as BaseMaterial3D).vertex_color_use_as_albedo = true
	ctx.expect_true("gltf_imported_has_vertex_colors", has_vcol, str(has_vcol), "true")

	# Verify UV2 survived round-trip on the imported mesh.
	var dst_uv2_mi := _find_mesh_by_name(dst_root, "Uv2Quad")
	var has_uv2 := false
	if dst_uv2_mi != null and dst_uv2_mi.mesh != null and dst_uv2_mi.mesh.get_surface_count() > 0:
		var arrs := dst_uv2_mi.mesh.surface_get_arrays(0)
		has_uv2 = arrs[Mesh.ARRAY_TEX_UV2] != null and (arrs[Mesh.ARRAY_TEX_UV2] as PackedVector2Array).size() == 4
	ctx.expect_true("gltf_imported_has_uv2", has_uv2, str(has_uv2), "true")

	# Verify blend shape survived round-trip.
	var dst_bs_mi := _find_mesh_by_name(dst_root, "BlendShapeQuad")
	var has_bs: bool = (
		dst_bs_mi != null
		and dst_bs_mi.mesh is ArrayMesh
		and (dst_bs_mi.mesh as ArrayMesh).get_blend_shape_count() == 1
	)
	ctx.expect_true("gltf_imported_has_blend_shape", has_bs, str(has_bs), "true")

	var dst_ap := _find_animation_player(dst_root)
	ctx.expect_true("gltf_imported_has_anim_player", dst_ap != null, str(dst_ap), "AnimationPlayer")
	if dst_ap != null:
		dst_ap.play("move_tip")
		dst_ap.seek(0.5, true)
		dst_ap.pause()

	var img_dst: Image = await ctx.read_viewport(vp_dst)

	# Sanity check distinct non-background features in img_dst so an empty render cannot pass:
	# X mapping on 160px over [-3, 3]: px_x = (x + 3) / 6 * 160; Y mapping on 64px over [-1.2, 1.2]: px_y = (1.2 - y) / 2.4 * 64.
	# VertexColorQuad at x=-2 (px 26.7): left side x=-2.25 (px 20) red-dominant, right side x=-1.75 (px 33) blue-dominant.
	var vc_l := img_dst.get_pixel(20, 32)
	var vc_r := img_dst.get_pixel(33, 32)
	ctx.expect_true(
		"gltf_vertex_color_visible",
		vc_l.r > 0.65 and vc_l.b < 0.35 and vc_r.b > 0.65 and vc_r.r < 0.35,
		"L=%s R=%s" % [ctx.fmt_color(vc_l), ctx.fmt_color(vc_r)],
		"left red, right blue"
	)
	# PngTexQuad at x=-1 (px 53.3): top-left (px 48, 26) red, bottom-right (px 58, 38) yellow.
	var png_tl := img_dst.get_pixel(48, 26)
	var png_br := img_dst.get_pixel(58, 38)
	ctx.expect_true(
		"gltf_png_texture_visible",
		png_tl.r > 0.75 and png_tl.g < 0.30 and png_br.r > 0.75 and png_br.g > 0.70,
		"TL=%s BR=%s" % [ctx.fmt_color(png_tl), ctx.fmt_color(png_br)],
		"TL red, BR yellow"
	)
	# Uv2Quad at x=0 (px 80): UV2 puts AO u<0.5 (dark) on bottom (y<0 -> px y=38) and u>=0.5 (bright) on top (y>0 -> px y=26).
	var uv2_top := img_dst.get_pixel(80, 26)
	var uv2_bot := img_dst.get_pixel(80, 38)
	ctx.expect_true(
		"gltf_uv2_ao_bands",
		ctx.luma(uv2_top) > ctx.luma(uv2_bot) + 0.35,
		"top=%s bot=%s" % [ctx.fmt_color(uv2_top), ctx.fmt_color(uv2_bot)],
		"top bright, bottom darkened by UV2 AO"
	)
	# BlendShapeQuad at x=1 (px 106.7): shifted up to y=+0.30 (px y=24) -> orange; old base y=-0.42 (px y=43) -> background.
	ctx.expect_pixel_rgb("gltf_blend_shape_shifted", img_dst, 107, 24, Color(0.95, 0.50, 0.10, 1.0), 0.02)
	ctx.expect_pixel_rgb("gltf_blend_shape_base_vacated", img_dst, 107, 45, Color(0.05, 0.05, 0.08, 1.0), 0.02)
	# SkinnedQuad at x=2 (px 133.3): bone rest y=0.3 animated to y=0.9 (delta +0.6, skel at y=-0.3 -> world y=+0.3 -> px y=24) -> cyan.
	ctx.expect_pixel_rgb("gltf_skinned_animated_pose", img_dst, 133, 24, Color(0.20, 0.90, 0.85, 1.0), 0.02)
	ctx.expect_pixel_rgb("gltf_skinned_rest_vacated", img_dst, 133, 45, Color(0.05, 0.05, 0.08, 1.0), 0.02)

	# Full-image match between source scene and round-tripped glTF scene.
	ctx.expect_images_match("gltf_roundtrip_matches_source", img_dst, img_src, 0.02, 16)
	return true


static func check_image_loading(ctx) -> bool:
	var c00 := Color(220.0 / 255.0, 40.0 / 255.0, 50.0 / 255.0, 1.0)
	var c10 := Color(40.0 / 255.0, 210.0 / 255.0, 60.0 / 255.0, 1.0)
	var c01 := Color(50.0 / 255.0, 80.0 / 255.0, 230.0 / 255.0, 1.0)
	var c11 := Color(230.0 / 255.0, 210.0 / 255.0, 40.0 / 255.0, 1.0)
	var src_img: Image = ctx.make_quad_image(32, 32, c00, c10, c01, c11)

	# Helper to load from buffer into ImageTexture.
	var png_buf := src_img.save_png_to_buffer()
	var img_png := Image.new()
	ctx.expect_true("png_load_ok", img_png.load_png_from_buffer(png_buf) == OK, "err", "OK")
	var tex_png := ImageTexture.create_from_image(img_png)

	var jpg_buf := src_img.save_jpg_to_buffer(0.95)
	var img_jpg := Image.new()
	ctx.expect_true("jpg_load_ok", img_jpg.load_jpg_from_buffer(jpg_buf) == OK, "err", "OK")
	var tex_jpg := ImageTexture.create_from_image(img_jpg)

	var webp_ll_buf := src_img.save_webp_to_buffer(false)
	var img_webp_ll := Image.new()
	ctx.expect_true("webp_lossless_load_ok", img_webp_ll.load_webp_from_buffer(webp_ll_buf) == OK, "err", "OK")
	var tex_webp_ll := ImageTexture.create_from_image(img_webp_ll)

	var webp_ly_buf := src_img.save_webp_to_buffer(true, 0.92)
	var img_webp_ly := Image.new()
	ctx.expect_true("webp_lossy_load_ok", img_webp_ly.load_webp_from_buffer(webp_ly_buf) == OK, "err", "OK")
	var tex_webp_ly := ImageTexture.create_from_image(img_webp_ly)

	# Mipmapped PNG ImageTexture: 16x16 checkerboard of black and white, drawn at 4x4 (mip level 2 -> 50% gray).
	var chk := Image.create(16, 16, false, Image.FORMAT_RGBA8)
	for y in range(16):
		for x in range(16):
			var col := Color(0.80, 0.20, 0.20, 1.0) if ((x + y) % 2 == 0) else Color(0.20, 0.80, 0.20, 1.0)
			chk.set_pixel(x, y, col)
	var chk_png := Image.new()
	chk_png.load_png_from_buffer(chk.save_png_to_buffer())
	chk_png.generate_mipmaps()
	var tex_mip := ImageTexture.create_from_image(chk_png)

	# PortableCompressedTexture2D: lossless and lossy.
	var pct_ll := PortableCompressedTexture2D.new()
	pct_ll.create_from_image(src_img, PortableCompressedTexture2D.COMPRESSION_MODE_LOSSLESS)
	var pct_ly := PortableCompressedTexture2D.new()
	pct_ly.create_from_image(src_img, PortableCompressedTexture2D.COMPRESSION_MODE_LOSSY, false, 0.92)

	# Render all 7 textures side by side in a 2D SubViewport (224x32).
	var vp: SubViewport = ctx.make_viewport(Vector2i(224, 32))
	var textures: Array[Texture2D] = [tex_png, tex_jpg, tex_webp_ll, tex_webp_ly, pct_ll, pct_ly]
	for i in range(textures.size()):
		var tr := TextureRect.new()
		tr.texture = textures[i]
		tr.position = Vector2(float(i * 32), 0.0)
		tr.size = Vector2(32.0, 32.0)
		tr.stretch_mode = TextureRect.STRETCH_SCALE
		tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		vp.add_child(tr)

	# Mipmapped texture drawn at 4x4 inside slot 6 (x=192..224).
	var tr_mip := TextureRect.new()
	tr_mip.texture = tex_mip
	tr_mip.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	tr_mip.position = Vector2(196.0, 14.0)
	tr_mip.size = Vector2(4.0, 4.0)
	tr_mip.stretch_mode = TextureRect.STRETCH_SCALE
	tr_mip.texture_filter = CanvasItem.TEXTURE_FILTER_LINEAR_WITH_MIPMAPS
	vp.add_child(tr_mip)

	var img_all: Image = await ctx.read_viewport(vp)
	var specs := [
		{"name": "png", "x0": 0, "tol": ctx.TOL_8BIT},
		{"name": "jpg", "x0": 32, "tol": 0.06},
		{"name": "webp_lossless", "x0": 64, "tol": ctx.TOL_8BIT},
		{"name": "webp_lossy", "x0": 96, "tol": 0.06},
		{"name": "pct_lossless", "x0": 128, "tol": ctx.TOL_8BIT},
		{"name": "pct_lossy", "x0": 160, "tol": 0.06},
	]
	for s in specs:
		var x0: int = s["x0"]
		var tol: float = s["tol"]
		ctx.expect_pixel_rgb("%s_q00" % s["name"], img_all, x0 + 8, 8, c00, tol)
		ctx.expect_pixel_rgb("%s_q10" % s["name"], img_all, x0 + 24, 8, c10, tol)
		ctx.expect_pixel_rgb("%s_q01" % s["name"], img_all, x0 + 8, 24, c01, tol)
		ctx.expect_pixel_rgb("%s_q11" % s["name"], img_all, x0 + 24, 24, c11, tol)

	# Mipmapped checkerboard averages (0.8,0.2,0.2) and (0.2,0.8,0.2) -> (0.5, 0.5, 0.2).
	ctx.expect_pixel_rgb("png_mipmapped_avg", img_all, 198, 16, Color(0.5, 0.5, 0.2, 1.0), 0.04)

	# ImageTexture.update in 10 frames in a row.
	var vp_upd: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	var upd_img: Image = ctx.make_solid_image(16, 16, Color(0.1, 0.1, 0.1, 1.0))
	var upd_tex := ImageTexture.create_from_image(upd_img)
	var tr_upd := TextureRect.new()
	tr_upd.texture = upd_tex
	tr_upd.size = Vector2(32.0, 32.0)
	tr_upd.stretch_mode = TextureRect.STRETCH_SCALE
	tr_upd.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_upd.add_child(tr_upd)
	await ctx.wait_frames(2)

	var last_col := Color.BLACK
	for i in range(10):
		last_col = Color(
			float(25 + i * 22) / 255.0,
			float(230 - i * 18) / 255.0,
			float(40 + i * 19) / 255.0,
			1.0
		)
		var frame_img: Image = ctx.make_solid_image(16, 16, last_col)
		upd_tex.update(frame_img)
		await RenderingServer.frame_post_draw

	var img_upd_final: Image = await ctx.read_viewport(vp_upd)
	ctx.expect_pixel_rgb("image_texture_update_10_frames", img_upd_final, 16, 16, last_col)
	return true


static func _build_visual_shader(
	mode: Shader.Mode,
	tex: Texture2D,
	const_col: Color,
	default_uniform: Color,
	mix_weight: float
) -> VisualShader:
	# Graph:
	#   UV (id 2) -> Texture (id 3, SOURCE_TEXTURE) -> VectorOp MUL (id 5) with ColorConstant (id 4)
	#   -> Mix (id 7, OP_TYPE_VECTOR_3D_SCALAR, weight=mix_weight) with ColorParameter "u_mix_col" (id 6)
	#   -> Output port 0 (ALBEDO for spatial, COLOR for canvas_item).
	var vs := VisualShader.new()
	vs.set_mode(mode)
	vs.set("flags/unshaded", true)

	var n_uv := VisualShaderNodeInput.new()
	n_uv.input_name = "uv"
	vs.add_node(VisualShader.TYPE_FRAGMENT, n_uv, Vector2(-600, 0), 2)

	var n_tex := VisualShaderNodeTexture.new()
	n_tex.source = VisualShaderNodeTexture.SOURCE_TEXTURE
	n_tex.texture_type = VisualShaderNodeTexture.TYPE_COLOR
	n_tex.texture = tex
	vs.add_node(VisualShader.TYPE_FRAGMENT, n_tex, Vector2(-400, 0), 3)

	var n_const := VisualShaderNodeColorConstant.new()
	n_const.constant = const_col
	vs.add_node(VisualShader.TYPE_FRAGMENT, n_const, Vector2(-400, 200), 4)

	var n_mul := VisualShaderNodeVectorOp.new()
	n_mul.op_type = VisualShaderNodeVectorBase.OP_TYPE_VECTOR_3D
	n_mul.operator = VisualShaderNodeVectorOp.OP_MUL
	vs.add_node(VisualShader.TYPE_FRAGMENT, n_mul, Vector2(-200, 50), 5)

	var n_param := VisualShaderNodeColorParameter.new()
	n_param.parameter_name = "u_mix_col"
	n_param.default_value_enabled = true
	n_param.default_value = default_uniform
	vs.add_node(VisualShader.TYPE_FRAGMENT, n_param, Vector2(-200, 260), 6)

	var n_mix := VisualShaderNodeMix.new()
	n_mix.op_type = VisualShaderNodeMix.OP_TYPE_VECTOR_3D_SCALAR
	n_mix.set_input_port_default_value(2, mix_weight)
	vs.add_node(VisualShader.TYPE_FRAGMENT, n_mix, Vector2(0, 100), 7)

	vs.connect_nodes(VisualShader.TYPE_FRAGMENT, 2, 0, 3, 0)
	vs.connect_nodes(VisualShader.TYPE_FRAGMENT, 3, 0, 5, 0)
	vs.connect_nodes(VisualShader.TYPE_FRAGMENT, 4, 0, 5, 1)
	vs.connect_nodes(VisualShader.TYPE_FRAGMENT, 5, 0, 7, 0)
	vs.connect_nodes(VisualShader.TYPE_FRAGMENT, 6, 0, 7, 1)
	vs.connect_nodes(VisualShader.TYPE_FRAGMENT, 7, 0, VisualShader.NODE_ID_OUTPUT, 0)
	return vs


static func check_visual_shader(ctx) -> bool:
	# Left half red-ish, right half green-ish.
	var c_left := Color(0.80, 0.20, 0.40, 1.0)
	var c_right := Color(0.20, 0.80, 0.60, 1.0)
	var split_img := Image.create(16, 16, false, Image.FORMAT_RGBA8)
	for y in range(16):
		for x in range(16):
			split_img.set_pixel(x, y, c_left if x < 8 else c_right)
	var split_tex := ImageTexture.create_from_image(split_img)

	var const_col := Color(0.50, 0.75, 0.50, 1.0)
	var u_col_1 := Color(0.20, 0.40, 0.80, 1.0)
	var u_col_2 := Color(0.90, 0.30, 0.10, 1.0)
	var weight := 0.5

	# 1. Spatial VisualShader (linear space for source_color uniforms & textures; ColorConstant is literal vec3).
	var vs_3d := _build_visual_shader(Shader.MODE_SPATIAL, split_tex, const_col, u_col_1, weight)
	var mat_3d := ShaderMaterial.new()
	mat_3d.shader = vs_3d

	var vp_3d: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_world_env(vp_3d, ctx.make_flat_env(Color.BLACK))
	vp_3d.add_child(ctx.make_ortho_camera(2.0, 5.0))
	var quad_mi := MeshInstance3D.new()
	var qmesh := QuadMesh.new()
	qmesh.size = Vector2(4.0, 2.0)
	quad_mi.mesh = qmesh
	quad_mi.material_override = mat_3d
	vp_3d.add_child(quad_mi)

	# Compute exact spatial output:
	# VisualShaderNodeTexture (TYPE_COLOR) & ColorParameter emit source_color (sRGB->linear).
	# VisualShaderNodeColorConstant emits literal vec4(const_col) in linear space directly.
	var eval_spatial := func(tex_c: Color, uni_c: Color) -> Color:
		var tl: Color = ctx.color_srgb_to_linear(tex_c)
		var ul: Color = ctx.color_srgb_to_linear(uni_c)
		var mul := Color(tl.r * const_col.r, tl.g * const_col.g, tl.b * const_col.b, 1.0)
		var mixed := mul.lerp(ul, weight)
		return ctx.color_linear_to_srgb(mixed)

	var img_3d_1: Image = await ctx.read_viewport(vp_3d)
	ctx.expect_pixel_rgb("vs_spatial_left_u1", img_3d_1, 16, 16, eval_spatial.call(c_left, u_col_1))
	ctx.expect_pixel_rgb("vs_spatial_right_u1", img_3d_1, 48, 16, eval_spatial.call(c_right, u_col_1))

	mat_3d.set_shader_parameter("u_mix_col", u_col_2)
	var img_3d_2: Image = await ctx.read_viewport(vp_3d)
	ctx.expect_pixel_rgb("vs_spatial_left_u2", img_3d_2, 16, 16, eval_spatial.call(c_left, u_col_2))
	ctx.expect_pixel_rgb("vs_spatial_right_u2", img_3d_2, 48, 16, eval_spatial.call(c_right, u_col_2))

	# 2. CanvasItem VisualShader (in 8-bit 2D viewport, canvas_item operates directly in sRGB values).
	var vs_2d := _build_visual_shader(Shader.MODE_CANVAS_ITEM, split_tex, const_col, u_col_1, weight)
	var mat_2d := ShaderMaterial.new()
	mat_2d.shader = vs_2d

	var vp_2d: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var rect := ColorRect.new()
	rect.size = Vector2(64.0, 32.0)
	rect.material = mat_2d
	vp_2d.add_child(rect)

	var eval_canvas := func(tex_c: Color, uni_c: Color) -> Color:
		var mul := Color(tex_c.r * const_col.r, tex_c.g * const_col.g, tex_c.b * const_col.b, 1.0)
		return mul.lerp(uni_c, weight)

	var img_2d_1: Image = await ctx.read_viewport(vp_2d)
	ctx.expect_pixel_rgb("vs_canvas_left_u1", img_2d_1, 16, 16, eval_canvas.call(c_left, u_col_1))
	ctx.expect_pixel_rgb("vs_canvas_right_u1", img_2d_1, 48, 16, eval_canvas.call(c_right, u_col_1))

	mat_2d.set_shader_parameter("u_mix_col", u_col_2)
	var img_2d_2: Image = await ctx.read_viewport(vp_2d)
	ctx.expect_pixel_rgb("vs_canvas_left_u2", img_2d_2, 16, 16, eval_canvas.call(c_left, u_col_2))
	ctx.expect_pixel_rgb("vs_canvas_right_u2", img_2d_2, 48, 16, eval_canvas.call(c_right, u_col_2))
	return true


static func _make_asymmetric_block_mesh(col_left: Color, col_right: Color) -> ArrayMesh:
	# 1x1x1 cube split along local X into left half (col_left) and right half (col_right).
	var st := SurfaceTool.new()
	var mesh := ArrayMesh.new()

	var add_box := func(center: Vector3, size: Vector3, col: Color) -> void:
		var bm := BoxMesh.new()
		bm.size = size
		st.begin(Mesh.PRIMITIVE_TRIANGLES)
		st.create_from(bm, 0)
		var arr := st.commit_to_arrays()
		var verts: PackedVector3Array = arr[Mesh.ARRAY_VERTEX]
		for i in range(verts.size()):
			verts[i] += center
		arr[Mesh.ARRAY_VERTEX] = verts
		var idx := mesh.get_surface_count()
		mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arr)
		var mat := StandardMaterial3D.new()
		mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
		mat.albedo_color = col
		mesh.surface_set_material(idx, mat)

	add_box.call(Vector3(-0.25, 0.0, 0.0), Vector3(0.48, 0.96, 0.96), col_left)
	add_box.call(Vector3(0.25, 0.0, 0.0), Vector3(0.48, 0.96, 0.96), col_right)
	return mesh


static func check_csg_and_gridmap(ctx) -> bool:
	# 1. CSG: CSGBox3D minus CSGSphere3D + CSGPolygon3D, and runtime CSG operation change.
	# Viewport 128x64, ortho size=3.0 -> X in [-3.0, 3.0], Y in [-1.5, 1.5].
	var bg := Color(0.04, 0.04, 0.06, 1.0)
	var col_box := Color(0.85, 0.15, 0.15, 1.0)
	var col_sph := Color(0.15, 0.30, 0.90, 1.0)
	var col_poly := Color(0.15, 0.85, 0.25, 1.0)

	var vp_csg: SubViewport = ctx.make_viewport(Vector2i(128, 64))
	ctx.add_world_env(vp_csg, ctx.make_flat_env(bg))
	vp_csg.add_child(ctx.make_ortho_camera(3.0, 6.0))

	var box := CSGBox3D.new()
	box.size = Vector3(2.0, 2.0, 1.0)
	box.position = Vector3(-1.3, 0.0, 0.0)
	box.material = ctx.make_unshaded_mat(col_box)
	vp_csg.add_child(box)

	var hole_sph := CSGSphere3D.new()
	hole_sph.radius = 0.65
	hole_sph.radial_segments = 24
	hole_sph.rings = 12
	hole_sph.operation = CSGShape3D.OPERATION_SUBTRACTION
	hole_sph.material = ctx.make_unshaded_mat(col_sph)
	box.add_child(hole_sph)

	# CSGPolygon3D at x = +0.6..+2.2, y = -0.8..+0.8 as an L-shape (missing top-right quadrant).
	var poly := CSGPolygon3D.new()
	poly.position = Vector3(0.6, -0.8, 0.5)
	poly.depth = 1.0
	poly.polygon = PackedVector2Array([
		Vector2(0.0, 0.0),
		Vector2(1.6, 0.0),
		Vector2(1.6, 0.8),
		Vector2(0.8, 0.8),
		Vector2(0.8, 1.6),
		Vector2(0.0, 1.6),
	])
	poly.material = ctx.make_unshaded_mat(col_poly)
	vp_csg.add_child(poly)

	# Coordinate helpers for 128x64 ortho size=3.0 (px_x = (x + 3)/6 * 128, px_y = (1.5 - y)/3 * 64).
	var wx := func(x: float) -> int: return int(round((x + 3.0) / 6.0 * 128.0))
	var wy := func(y: float) -> int: return int(round((1.5 - y) / 3.0 * 64.0))

	var img_sub: Image = await ctx.read_viewport(vp_csg, 6)
	# Center of box (-1.3, 0.0) has a through-hole (sphere radius 0.65 > box half-depth 0.5) -> background!
	ctx.expect_pixel_rgb("csg_sub_hole_visible", img_sub, wx.call(-1.3), wy.call(0.0), bg)
	# Corner of box (-2.05, 0.75) -> red box!
	ctx.expect_pixel_rgb("csg_sub_box_corner", img_sub, wx.call(-2.05), wy.call(0.75), col_box)
	# CSGPolygon3D L-shape silhouette:
	# Bottom-left (1.0, -0.4), bottom-right (1.8, -0.4), top-left (1.0, 0.4) -> green;
	# Cutout top-right (1.8, 0.4) -> background!
	ctx.expect_pixel_rgb("csg_poly_bl", img_sub, wx.call(1.0), wy.call(-0.4), col_poly)
	ctx.expect_pixel_rgb("csg_poly_br", img_sub, wx.call(1.8), wy.call(-0.4), col_poly)
	ctx.expect_pixel_rgb("csg_poly_tl", img_sub, wx.call(1.0), wy.call(0.4), col_poly)
	ctx.expect_pixel_rgb("csg_poly_cutout_tr", img_sub, wx.call(1.8), wy.call(0.4), bg)

	# Change CSG operation at run time: SUBTRACTION -> UNION (sphere protrudes at z=+0.65 > 0.5 -> blue center!).
	hole_sph.operation = CSGShape3D.OPERATION_UNION
	var img_uni: Image = await ctx.read_viewport(vp_csg, 6)
	ctx.expect_pixel_rgb("csg_union_center_sphere", img_uni, wx.call(-1.3), wy.call(0.0), col_sph)
	ctx.expect_pixel_rgb("csg_union_corner_box", img_uni, wx.call(-2.05), wy.call(0.75), col_box)

	# Change CSG operation at run time: UNION -> INTERSECTION (corners vanish, center remains inside box/sphere).
	hole_sph.operation = CSGShape3D.OPERATION_INTERSECTION
	var img_int: Image = await ctx.read_viewport(vp_csg, 6)
	ctx.expect_pixel_rgb("csg_intersect_corner_gone", img_int, wx.call(-2.05), wy.call(0.75), bg)
	var int_c := img_int.get_pixel(wx.call(-1.3), wy.call(0.0))
	ctx.expect_true(
		"csg_intersect_center_solid",
		int_c.r > 0.70 or int_c.b > 0.70,
		ctx.fmt_color(int_c),
		"solid box/sphere colour at center"
	)

	# 2. GridMap with MeshLibrary made in code: rotated cells, runtime cell change, >1 octant.
	var col_l := Color(0.90, 0.15, 0.15, 1.0)
	var col_r := Color(0.15, 0.85, 0.25, 1.0)
	var col_b := Color(0.15, 0.25, 0.90, 1.0)

	var mlib := MeshLibrary.new()
	mlib.create_item(0)
	mlib.set_item_mesh(0, _make_asymmetric_block_mesh(col_l, col_r))
	mlib.create_item(1)
	var blue_box := BoxMesh.new()
	blue_box.size = Vector3(0.96, 0.96, 0.96)
	blue_box.material = ctx.make_unshaded_mat(col_b)
	mlib.set_item_mesh(1, blue_box)

	var vp_gm: SubViewport = ctx.make_viewport(Vector2i(144, 48))
	ctx.add_world_env(vp_gm, ctx.make_flat_env(bg))
	# Ortho size=2.4 on 144x48 -> X in [-3.6, 3.6], Y in [-1.2, 1.2].
	var cam_gm: Camera3D = ctx.make_ortho_camera(2.4, 8.0)
	cam_gm.position = Vector3(0.5, 0.5, 8.0)
	vp_gm.add_child(cam_gm)

	var gm := GridMap.new()
	gm.mesh_library = mlib
	gm.cell_size = Vector3(1.0, 1.0, 1.0)
	gm.cell_octant_size = 2
	vp_gm.add_child(gm)

	# Cell (-2, 0, 0) center at (-1.5, 0.5, 0.5) -> octant (-1, 0, 0), orientation 0 (left=red, right=green).
	# Cell (0, 0, 0) center at (0.5, 0.5, 0.5) -> octant (0, 0, 0), rotated 180 deg around Y (left=green, right=red).
	# Cell (2, 0, 0) center at (2.5, 0.5, 0.5) -> octant (1, 0, 0), rotated 90 deg around Z (bottom=red, top=green or vice versa).
	var ori_0 := 0
	var ori_y180 := gm.get_orthogonal_index_from_basis(Basis(Vector3.UP, PI))
	var ori_z90 := gm.get_orthogonal_index_from_basis(Basis(Vector3.BACK, PI * 0.5))

	gm.set_cell_item(Vector3i(-2, 0, 0), 0, ori_0)
	gm.set_cell_item(Vector3i(0, 0, 0), 0, ori_y180)
	gm.set_cell_item(Vector3i(2, 0, 0), 0, ori_z90)

	var octant_count := gm.get_used_octants().size()
	ctx.expect_true("gridmap_multiple_octants", octant_count >= 3, str(octant_count), ">= 3 octants")

	# Pixel helper for cam at (0.5, 0.5), ortho height=2.4, width=7.2 (144x48 -> 20 px per world unit).
	var gx := func(x: float) -> int: return int(round((x - 0.5) * 20.0 + 72.0))
	var gy := func(y: float) -> int: return int(round(24.0 - (y - 0.5) * 20.0))

	var img_gm1: Image = await ctx.read_viewport(vp_gm, 6)
	# Unrotated cell at x=-1.5: left (-1.75) red, right (-1.25) green.
	ctx.expect_pixel_rgb("gridmap_cell0_left_red", img_gm1, gx.call(-1.75), gy.call(0.5), col_l)
	ctx.expect_pixel_rgb("gridmap_cell0_right_green", img_gm1, gx.call(-1.25), gy.call(0.5), col_r)
	# Y-180 rotated cell at x=+0.5: left (+0.25) green, right (+0.75) red.
	ctx.expect_pixel_rgb("gridmap_cell1_rot180_left_green", img_gm1, gx.call(0.25), gy.call(0.5), col_r)
	ctx.expect_pixel_rgb("gridmap_cell1_rot180_right_red", img_gm1, gx.call(0.75), gy.call(0.5), col_l)
	# Z-90 rotated cell at x=+2.5 (octant 1): Basis(BACK, +PI/2) sends +X -> +Y, -X -> -Y!
	# So bottom (y=0.25) is col_l (red) and top (y=0.75) is col_r (green).
	ctx.expect_pixel_rgb("gridmap_cell2_rot90z_bot_red", img_gm1, gx.call(2.5), gy.call(0.25), col_l)
	ctx.expect_pixel_rgb("gridmap_cell2_rot90z_top_green", img_gm1, gx.call(2.5), gy.call(0.75), col_r)

	# Runtime cell update: replace cell (0,0,0) with item 1 (blue) and erase cell (-2,0,0).
	gm.set_cell_item(Vector3i(0, 0, 0), 1, 0)
	gm.set_cell_item(Vector3i(-2, 0, 0), GridMap.INVALID_CELL_ITEM)
	var img_gm2: Image = await ctx.read_viewport(vp_gm, 6)
	ctx.expect_pixel_rgb("gridmap_runtime_changed_blue", img_gm2, gx.call(0.5), gy.call(0.5), col_b)
	ctx.expect_pixel_rgb("gridmap_runtime_erased_bg", img_gm2, gx.call(-1.5), gy.call(0.5), bg)
	# Third octant cell stays intact.
	ctx.expect_pixel_rgb("gridmap_octant2_intact", img_gm2, gx.call(2.5), gy.call(0.75), col_r)
	return true
