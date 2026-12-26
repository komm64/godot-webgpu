extends RefCounted
## Checks for 2D shape/sprite/clip nodes, 3D sprites/labels/sorting,
## NoiseTexture2D/3D + DrawableTexture2D, and multi-round scene swapping with
## threaded PackedScene loading.


static func check_nodes_2d_shapes(ctx) -> bool:
	# 1. Line2D: width_curve, gradient, textured, joints (SHARP, BEVEL, ROUND), caps (NONE, BOX, ROUND).
	var vp_line: SubViewport = ctx.make_viewport(Vector2i(160, 96))
	var bg_rect := ColorRect.new()
	bg_rect.color = Color.BLACK
	bg_rect.size = Vector2(160.0, 96.0)
	vp_line.add_child(bg_rect)

	# (a) Width curve + gradient horizontal line at y=16, x=12..72: narrow (2 px) at left, wide (16 px) at right.
	var l_wg := Line2D.new()
	l_wg.points = PackedVector2Array([Vector2(12.0, 16.0), Vector2(42.0, 16.0), Vector2(72.0, 16.0)])
	l_wg.width = 16.0
	var wc := Curve.new()
	wc.add_point(Vector2(0.0, 0.125))
	wc.add_point(Vector2(1.0, 1.0))
	l_wg.width_curve = wc
	var grad := Gradient.new()
	grad.set_color(0, Color(1.0, 0.0, 0.0, 1.0))
	grad.set_color(1, Color(0.0, 0.0, 1.0, 1.0))
	l_wg.gradient = grad
	vp_line.add_child(l_wg)

	# (b) Textured Line2D at y=44, x=12..72, width=12, STRETCH mode with left=green, right=yellow texture.
	var line_img := Image.create(16, 4, false, Image.FORMAT_RGBA8)
	for y in range(4):
		for x in range(16):
			line_img.set_pixel(x, y, Color(0.10, 0.90, 0.20, 1.0) if x < 8 else Color(0.95, 0.85, 0.10, 1.0))
	var l_tex := Line2D.new()
	l_tex.points = PackedVector2Array([Vector2(12.0, 44.0), Vector2(72.0, 44.0)])
	l_tex.width = 12.0
	l_tex.texture = ImageTexture.create_from_image(line_img)
	l_tex.texture_mode = Line2D.LINE_TEXTURE_STRETCH
	l_tex.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_line.add_child(l_tex)

	# (c) Caps at y=66 (NONE), y=78 (BOX), y=90 (ROUND): x=20..60, width=8 -> cap extends 4 px beyond x=20 and x=60.
	var cap_modes := [Line2D.LINE_CAP_NONE, Line2D.LINE_CAP_BOX, Line2D.LINE_CAP_ROUND]
	var cap_ys := [64.0, 76.0, 88.0]
	for i in range(3):
		var lc := Line2D.new()
		lc.points = PackedVector2Array([Vector2(20.0, cap_ys[i]), Vector2(60.0, cap_ys[i])])
		lc.width = 8.0
		lc.default_color = Color(0.90, 0.90, 0.90, 1.0)
		lc.begin_cap_mode = cap_modes[i]
		lc.end_cap_mode = cap_modes[i]
		vp_line.add_child(lc)

	# (d) Joints (90-degree corner): SHARP at (104, 24), BEVEL at (136, 24), ROUND at (120, 68), width=16.
	# Corner at (cx, cy) going from (cx - 16, cy) -> (cx, cy) -> (cx, cy + 16).
	# Outer corner is at (cx + 8, cy - 8).
	# SHARP extends to (cx + 8, cy - 8); BEVEL cuts diagonally through (cx + 4, cy - 4) so (cx + 6, cy - 6) is empty;
	# ROUND has arc of radius 8 around (cx, cy) so (cx + 5, cy - 5) (dist 7.07 < 8) is filled while (cx + 7, cy - 7) (dist 9.9 > 8) is empty.
	var make_joint := func(cx: float, cy: float, jmode: Line2D.LineJointMode) -> Line2D:
		var lj := Line2D.new()
		lj.points = PackedVector2Array([
			Vector2(cx - 16.0, cy),
			Vector2(cx, cy),
			Vector2(cx, cy + 16.0),
		])
		lj.width = 16.0
		lj.default_color = Color(0.20, 0.80, 0.95, 1.0)
		lj.joint_mode = jmode
		lj.round_precision = 12
		return lj

	vp_line.add_child(make_joint.call(104.0, 24.0, Line2D.LINE_JOINT_SHARP))
	vp_line.add_child(make_joint.call(136.0, 24.0, Line2D.LINE_JOINT_BEVEL))
	vp_line.add_child(make_joint.call(120.0, 68.0, Line2D.LINE_JOINT_ROUND))

	var img_l: Image = await ctx.read_viewport(vp_line)
	# Width curve: at x=16 (left, width ~2-3px), y=16 is red, y=10 (6px away) is black;
	# at x=68 (right, width ~15px), y=16 is blue AND y=10 (6px away) is blue!
	ctx.expect_pixel_rgb("line2d_grad_start_red", img_l, 16, 16, Color(0.93, 0.0, 0.07, 1.0), 0.12)
	ctx.expect_pixel_rgb("line2d_width_narrow_outside", img_l, 16, 10, Color.BLACK)
	ctx.expect_pixel_rgb("line2d_grad_mid_purple", img_l, 42, 16, Color(0.50, 0.0, 0.50, 1.0), 0.06)
	ctx.expect_pixel_rgb("line2d_grad_end_blue", img_l, 68, 16, Color(0.07, 0.0, 0.93, 1.0), 0.12)
	ctx.expect_true(
		"line2d_width_wide_covered",
		img_l.get_pixel(68, 10).b > 0.70,
		ctx.fmt_color(img_l.get_pixel(68, 10)),
		"blue covered 6 px from centerline at wide end"
	)
	# Textured line: left half green, right half yellow.
	ctx.expect_pixel_rgb("line2d_tex_left_green", img_l, 26, 44, Color(0.10, 0.90, 0.20, 1.0))
	ctx.expect_pixel_rgb("line2d_tex_right_yellow", img_l, 58, 44, Color(0.95, 0.85, 0.10, 1.0))
	# Caps: pixel at x=62 (2px past endpoint x=60): NONE=black, BOX=white, ROUND=white;
	# corner of cap at (63, 73) (3px past x=60, 3px from centerline): BOX=white, ROUND (dist=4.24 > 4)=black!
	ctx.expect_pixel_rgb("line2d_cap_none_past_end", img_l, 62, 64, Color.BLACK)
	ctx.expect_pixel_rgb("line2d_cap_box_past_end", img_l, 62, 76, Color(0.90, 0.90, 0.90, 1.0))
	ctx.expect_pixel_rgb("line2d_cap_round_past_end", img_l, 62, 88, Color(0.90, 0.90, 0.90, 1.0))
	ctx.expect_pixel_rgb("line2d_cap_box_corner", img_l, 63, 73, Color(0.90, 0.90, 0.90, 1.0))
	ctx.expect_pixel_rgb("line2d_cap_round_corner_empty", img_l, 63, 85, Color.BLACK)
	# Joints:
	ctx.expect_pixel_rgb("line2d_joint_sharp_outer_corner", img_l, 111, 17, Color(0.20, 0.80, 0.95, 1.0))
	ctx.expect_pixel_rgb("line2d_joint_bevel_outer_empty", img_l, 142, 18, Color.BLACK)
	ctx.expect_pixel_rgb("line2d_joint_round_arc_filled", img_l, 125, 63, Color(0.20, 0.80, 0.95, 1.0))
	ctx.expect_pixel_rgb("line2d_joint_round_corner_empty", img_l, 127, 61, Color.BLACK)

	# 2. Polygon2D (UV + vertex colours + Skeleton2D with Bone2D), MeshInstance2D,
	#    MultiMeshInstance2D, NinePatchRect, AnimatedSprite2D, clip_children.
	var vp2: SubViewport = ctx.make_viewport(Vector2i(192, 96))
	var bg2 := ColorRect.new()
	bg2.color = Color.BLACK
	bg2.size = Vector2(192.0, 96.0)
	vp2.add_child(bg2)

	# (a) Polygon2D with UV texture + vertex colours at (4, 4)..(28, 28).
	# Texture is white left, gray (0.5) right; vertex colors are red on left, green on right.
	var p_tex_img := Image.create(8, 8, false, Image.FORMAT_RGBA8)
	for y in range(8):
		for x in range(8):
			p_tex_img.set_pixel(x, y, Color(1.0, 1.0, 1.0, 1.0) if x < 4 else Color(0.5, 0.5, 0.5, 1.0))
	var poly_uv := Polygon2D.new()
	poly_uv.polygon = PackedVector2Array([
		Vector2(4.0, 4.0), Vector2(28.0, 4.0), Vector2(28.0, 28.0), Vector2(4.0, 28.0)
	])
	poly_uv.uv = PackedVector2Array([
		Vector2(0.0, 0.0), Vector2(8.0, 0.0), Vector2(8.0, 8.0), Vector2(0.0, 8.0)
	])
	poly_uv.vertex_colors = PackedColorArray([
		Color(1.0, 0.0, 0.0, 1.0),
		Color(0.0, 1.0, 0.0, 1.0),
		Color(0.0, 1.0, 0.0, 1.0),
		Color(1.0, 0.0, 0.0, 1.0),
	])
	poly_uv.texture = ImageTexture.create_from_image(p_tex_img)
	poly_uv.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp2.add_child(poly_uv)

	# (b) Polygon2D with Skeleton2D + Bone2D: rest at (40, 4)..(56, 20), bone translates by (+16, +12).
	var skel_holder := Node2D.new()
	vp2.add_child(skel_holder)
	var skel2d := Skeleton2D.new()
	skel2d.name = "Skel2D"
	skel_holder.add_child(skel2d)
	var bone2d := Bone2D.new()
	bone2d.name = "Bone0"
	bone2d.set_autocalculate_length_and_angle(false)
	bone2d.set_length(16.0)
	bone2d.rest = Transform2D.IDENTITY
	bone2d.transform = Transform2D.IDENTITY
	skel2d.add_child(bone2d)

	var poly_sk := Polygon2D.new()
	poly_sk.polygon = PackedVector2Array([
		Vector2(40.0, 4.0), Vector2(56.0, 4.0), Vector2(56.0, 20.0), Vector2(40.0, 20.0)
	])
	poly_sk.color = Color(0.95, 0.45, 0.10, 1.0)
	skel_holder.add_child(poly_sk)
	poly_sk.skeleton = poly_sk.get_path_to(skel2d)
	poly_sk.add_bone(NodePath("Bone0"), PackedFloat32Array([1.0, 1.0, 1.0, 1.0]))
	bone2d.position = Vector2(16.0, 12.0)

	# (c) MeshInstance2D at (84, 4)..(108, 28) with solid cyan ArrayMesh.
	var m2d := ArrayMesh.new()
	var m_arr := []
	m_arr.resize(Mesh.ARRAY_MAX)
	m_arr[Mesh.ARRAY_VERTEX] = PackedVector2Array([
		Vector2(0.0, 0.0), Vector2(24.0, 0.0), Vector2(24.0, 24.0), Vector2(0.0, 24.0)
	])
	m_arr[Mesh.ARRAY_COLOR] = PackedColorArray([
		Color(0.10, 0.85, 0.90, 1.0), Color(0.10, 0.85, 0.90, 1.0),
		Color(0.10, 0.85, 0.90, 1.0), Color(0.10, 0.85, 0.90, 1.0),
	])
	m_arr[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 1, 2, 0, 2, 3])
	m2d.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, m_arr)
	var mi2d := MeshInstance2D.new()
	mi2d.mesh = m2d
	mi2d.position = Vector2(84.0, 4.0)
	vp2.add_child(mi2d)

	# (d) MultiMeshInstance2D at (116, 4) with 2 colored instances side by side.
	var mm2d := MultiMesh.new()
	mm2d.transform_format = MultiMesh.TRANSFORM_2D
	mm2d.use_colors = true
	mm2d.mesh = m2d
	mm2d.instance_count = 2
	# m2d has vertex color (0.1, 0.85, 0.9) — use white quad mesh for exact instance colors!
	var w_mesh := ArrayMesh.new()
	var w_arr := []
	w_arr.resize(Mesh.ARRAY_MAX)
	w_arr[Mesh.ARRAY_VERTEX] = PackedVector2Array([
		Vector2(0.0, 0.0), Vector2(12.0, 0.0), Vector2(12.0, 24.0), Vector2(0.0, 24.0)
	])
	w_arr[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 1, 2, 0, 2, 3])
	w_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, w_arr)
	mm2d.mesh = w_mesh
	mm2d.set_instance_transform_2d(0, Transform2D(0.0, Vector2(0.0, 0.0)))
	mm2d.set_instance_color(0, Color(0.90, 0.20, 0.70, 1.0))
	mm2d.set_instance_transform_2d(1, Transform2D(0.0, Vector2(14.0, 0.0)))
	mm2d.set_instance_color(1, Color(0.70, 0.90, 0.20, 1.0))
	var mmi2d := MultiMeshInstance2D.new()
	mmi2d.multimesh = mm2d
	mmi2d.position = Vector2(116.0, 4.0)
	vp2.add_child(mmi2d)

	# (e) NinePatchRect at (148, 4), size 40x40, patch margins 6px each.
	# Source texture 18x18: corners red, edges green, center blue.
	var np_col_corner := Color(0.90, 0.15, 0.15, 1.0)
	var np_col_edge := Color(0.15, 0.85, 0.20, 1.0)
	var np_col_center := Color(0.15, 0.25, 0.90, 1.0)
	var np_img := Image.create(18, 18, false, Image.FORMAT_RGBA8)
	for y in range(18):
		for x in range(18):
			var in_x := x >= 6 and x < 12
			var in_y := y >= 6 and y < 12
			var c := np_col_center if (in_x and in_y) else (np_col_edge if (in_x or in_y) else np_col_corner)
			np_img.set_pixel(x, y, c)
	var npr := NinePatchRect.new()
	npr.texture = ImageTexture.create_from_image(np_img)
	npr.position = Vector2(148.0, 4.0)
	npr.size = Vector2(40.0, 40.0)
	npr.patch_margin_left = 6
	npr.patch_margin_right = 6
	npr.patch_margin_top = 6
	npr.patch_margin_bottom = 6
	npr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp2.add_child(npr)

	# (f) AnimatedSprite2D at center (20, 68) with 2 manual frames (24x24).
	var sf2d := SpriteFrames.new()
	sf2d.add_frame("default", ctx.make_solid_texture(24, 24, Color(0.95, 0.10, 0.50, 1.0)))
	sf2d.add_frame("default", ctx.make_solid_texture(24, 24, Color(0.10, 0.95, 0.50, 1.0)))
	var as2d := AnimatedSprite2D.new()
	as2d.sprite_frames = sf2d
	as2d.animation = "default"
	as2d.frame = 0
	as2d.position = Vector2(20.0, 68.0)
	as2d.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp2.add_child(as2d)

	# (g) clip_children: CLIP_CHILDREN_ONLY at (52, 52, 24x24) and CLIP_CHILDREN_AND_DRAW at (96, 52, 24x24).
	# Parent is red 24x24 ColorRect; child is yellow 32x12 ColorRect sticking out to the right (+8px) and covering top half.
	var clip_only := ColorRect.new()
	clip_only.color = Color(0.85, 0.10, 0.10, 1.0)
	clip_only.position = Vector2(52.0, 52.0)
	clip_only.size = Vector2(24.0, 24.0)
	clip_only.clip_children = CanvasItem.CLIP_CHILDREN_ONLY
	var clip_only_child := ColorRect.new()
	clip_only_child.color = Color(0.95, 0.90, 0.10, 1.0)
	clip_only_child.position = Vector2(0.0, 0.0)
	clip_only_child.size = Vector2(36.0, 12.0)
	clip_only.add_child(clip_only_child)
	vp2.add_child(clip_only)

	var clip_draw := ColorRect.new()
	clip_draw.color = Color(0.85, 0.10, 0.10, 1.0)
	clip_draw.position = Vector2(96.0, 52.0)
	clip_draw.size = Vector2(24.0, 24.0)
	clip_draw.clip_children = CanvasItem.CLIP_CHILDREN_AND_DRAW
	var clip_draw_child := ColorRect.new()
	clip_draw_child.color = Color(0.95, 0.90, 0.10, 1.0)
	clip_draw_child.position = Vector2(0.0, 0.0)
	clip_draw_child.size = Vector2(36.0, 12.0)
	clip_draw.add_child(clip_draw_child)
	vp2.add_child(clip_draw)

	var img2: Image = await ctx.read_viewport(vp2)
	# Polygon2D UV + vertex color: at x=6 (u=2/24 -> t=1/12, tex=1.0), color ~ (11/12, 1/12, 0);
	# at x=26 (t=11/12, tex=0.5), color ~ (0.5*1/12, 0.5*11/12, 0) = (0.042, 0.458, 0).
	ctx.expect_pixel_rgb("poly2d_uv_vcol_left", img2, 6, 16, Color(0.90, 0.10, 0.0, 1.0), 0.06)
	ctx.expect_pixel_rgb("poly2d_uv_vcol_right", img2, 26, 16, Color(0.05, 0.45, 0.0, 1.0), 0.06)
	# Polygon2D skeleton moved from (40..56, 4..20) to (56..72, 16..32):
	ctx.expect_pixel_rgb("poly2d_skel_moved", img2, 64, 24, Color(0.95, 0.45, 0.10, 1.0))
	ctx.expect_pixel_rgb("poly2d_skel_rest_empty", img2, 44, 8, Color.BLACK)
	# MeshInstance2D:
	ctx.expect_pixel_rgb("mesh_instance_2d", img2, 96, 16, Color(0.10, 0.85, 0.90, 1.0))
	# MultiMeshInstance2D:
	ctx.expect_pixel_rgb("multimesh_2d_inst0", img2, 122, 16, Color(0.90, 0.20, 0.70, 1.0))
	ctx.expect_pixel_rgb("multimesh_2d_inst1", img2, 136, 16, Color(0.70, 0.90, 0.20, 1.0))
	# NinePatchRect (148..188, 4..44): corner at (150, 6), edge at (168, 6), center at (168, 24).
	ctx.expect_pixel_rgb("ninepatch_corner", img2, 150, 6, np_col_corner)
	ctx.expect_pixel_rgb("ninepatch_edge", img2, 168, 6, np_col_edge)
	ctx.expect_pixel_rgb("ninepatch_center", img2, 168, 24, np_col_center)
	# AnimatedSprite2D frame 0:
	ctx.expect_pixel_rgb("anim_sprite_2d_frame0", img2, 20, 68, Color(0.95, 0.10, 0.50, 1.0))
	# clip_children:
	ctx.expect_pixel_rgb("clip_only_inside_child", img2, 64, 58, Color(0.95, 0.90, 0.10, 1.0))
	ctx.expect_pixel_rgb("clip_only_outside_clipped", img2, 82, 58, Color.BLACK)
	ctx.expect_pixel_rgb("clip_only_parent_hidden", img2, 64, 70, Color.BLACK)
	ctx.expect_pixel_rgb("clip_draw_inside_child", img2, 108, 58, Color(0.95, 0.90, 0.10, 1.0))
	ctx.expect_pixel_rgb("clip_draw_outside_clipped", img2, 126, 58, Color.BLACK)
	ctx.expect_pixel_rgb("clip_draw_parent_visible", img2, 108, 70, Color(0.85, 0.10, 0.10, 1.0))

	# Switch AnimatedSprite2D to frame 1 by hand.
	as2d.frame = 1
	var img2_f1: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgb("anim_sprite_2d_frame1", img2_f1, 20, 68, Color(0.10, 0.95, 0.50, 1.0))
	return true


static func _count_non_bg_width(img: Image, y: int, x0: int, x1: int, bg: Color) -> int:
	var count := 0
	for x in range(x0, x1):
		var c := img.get_pixel(x, y)
		if absf(c.r - bg.r) > 0.05 or absf(c.g - bg.g) > 0.05 or absf(c.b - bg.b) > 0.05:
			count += 1
	return count


static func check_sprites_and_text_3d(ctx) -> bool:
	var bg := Color(0.04, 0.04, 0.06, 1.0)

	# 1. Sprite3D billboard modes (DISABLED, ENABLED, FIXED_Y) from a pitched camera.
	var vp_bb: SubViewport = ctx.make_viewport(Vector2i(144, 48))
	ctx.add_world_env(vp_bb, ctx.make_flat_env(bg))
	# Camera pitched down ~35 deg from (0, 2.5, 3.6) looking at (0, 0, 0).
	var cam_bb: Camera3D = ctx.make_persp_camera(45.0, Vector3(0.0, 2.5, 3.6), Vector3.ZERO)
	vp_bb.add_child(cam_bb)

	var col_bb := Color(0.90, 0.25, 0.20, 1.0)
	var bb_tex: ImageTexture = ctx.make_solid_texture(16, 16, col_bb)

	# Three sprites rotated 90 deg around Y:
	# s_full (ENABLED) at x=-1.6, s_off (DISABLED, edge-on in camera YZ plane) at x=0, s_fixy (FIXED_Y) at x=+1.6.
	var s_full := Sprite3D.new()
	s_full.texture = bb_tex
	s_full.pixel_size = 0.06
	s_full.position = Vector3(-1.6, 0.0, 0.0)
	s_full.rotation = Vector3(0.0, PI * 0.5, 0.0)
	s_full.billboard = BaseMaterial3D.BILLBOARD_ENABLED
	vp_bb.add_child(s_full)

	var s_off := Sprite3D.new()
	s_off.texture = bb_tex
	s_off.pixel_size = 0.06
	s_off.position = Vector3(0.0, 0.0, 0.0)
	s_off.rotation = Vector3(0.0, PI * 0.5, 0.0)
	s_off.billboard = BaseMaterial3D.BILLBOARD_DISABLED
	vp_bb.add_child(s_off)

	var s_fixy := Sprite3D.new()
	s_fixy.texture = bb_tex
	s_fixy.pixel_size = 0.06
	s_fixy.position = Vector3(1.6, 0.0, 0.0)
	s_fixy.rotation = Vector3(0.0, PI * 0.5, 0.0)
	s_fixy.billboard = BaseMaterial3D.BILLBOARD_FIXED_Y
	vp_bb.add_child(s_fixy)

	var img_bb: Image = await ctx.read_viewport(vp_bb)
	# Scan max vertical height in each third (left=ENABLED, center=DISABLED, right=FIXED_Y):
	# s_off lies in the camera's YZ plane (edge-on); s_full faces camera squarely;
	# s_fixy stays vertical at equal distance so it is foreshortened by camera pitch.
	var max_col_h := func(x0: int, x1: int) -> int:
		var best := 0
		for x in range(x0, x1):
			var h := 0
			for y in range(48):
				if img_bb.get_pixel(x, y).r > 0.5:
					h += 1
			if h > best:
				best = h
		return best
	var h_full: int = max_col_h.call(0, 60)
	var h_off: int = max_col_h.call(60, 84)
	var h_fixy: int = max_col_h.call(84, 144)
	ctx.expect_true(
		"sprite3d_billboard_disabled_edge_on",
		h_off <= 2,
		"h_off=%d" % h_off,
		"<= 2 px (edge-on)"
	)
	ctx.expect_true(
		"sprite3d_billboard_enabled_vs_fixed_y",
		h_full >= 12 and h_fixy >= 6 and h_full > h_fixy,
		"h_full=%d h_fixy=%d" % [h_full, h_fixy],
		"h_full > h_fixy >= 6 (FIXED_Y foreshortened by camera pitch)"
	)

	# 2. Alpha cut modes (DISABLED, DISCARD, OPAQUE_PREPASS, HASH) + no_depth_test + AnimatedSprite3D.
	var vp_ac: SubViewport = ctx.make_viewport(Vector2i(160, 48))
	var bg_ac := Color(0.10, 0.10, 0.50, 1.0)
	ctx.add_world_env(vp_ac, ctx.make_flat_env(bg_ac))
	# Ortho size=1.5 on 160x48 -> X in [-2.5, 2.5], Y in [-0.75, 0.75] (32 px per unit).
	vp_ac.add_child(ctx.make_ortho_camera(1.5, 5.0))

	# 3-band alpha texture (width 24, height 8): left alpha=0, mid alpha=0.35, right alpha=1.0, red color.
	var ac_img := Image.create(24, 8, false, Image.FORMAT_RGBA8)
	for y in range(8):
		for x in range(24):
			var a := 0.0 if x < 8 else (0.35 if x < 16 else 1.0)
			ac_img.set_pixel(x, y, Color(0.90, 0.10, 0.10, a))
	var ac_tex := ImageTexture.create_from_image(ac_img)

	var ac_modes := [
		SpriteBase3D.ALPHA_CUT_DISABLED,
		SpriteBase3D.ALPHA_CUT_DISCARD,
		SpriteBase3D.ALPHA_CUT_OPAQUE_PREPASS,
		SpriteBase3D.ALPHA_CUT_HASH,
	]
	var ac_xs := [-1.85, -0.95, -0.05, 0.85]
	for i in range(4):
		var sp := Sprite3D.new()
		sp.texture = ac_tex
		sp.pixel_size = 0.03
		sp.position = Vector3(ac_xs[i], 0.0, 0.0)
		sp.alpha_cut = ac_modes[i]
		sp.alpha_scissor_threshold = 0.5
		sp.texture_filter = BaseMaterial3D.TEXTURE_FILTER_NEAREST
		vp_ac.add_child(sp)

	# no_depth_test sprite at x=+1.85 behind an opaque green wall at z=+0.5.
	var wall := MeshInstance3D.new()
	var wq := QuadMesh.new()
	wq.size = Vector2(0.8, 0.8)
	wall.mesh = wq
	wall.position = Vector3(1.85, 0.0, 0.5)
	wall.material_override = ctx.make_unshaded_mat(Color(0.10, 0.85, 0.20, 1.0))
	vp_ac.add_child(wall)

	var s_ndt := Sprite3D.new()
	s_ndt.texture = ctx.make_solid_texture(16, 16, Color(0.95, 0.85, 0.10, 1.0))
	s_ndt.pixel_size = 0.03
	s_ndt.position = Vector3(1.85, 0.0, 0.0)
	s_ndt.no_depth_test = false
	vp_ac.add_child(s_ndt)

	var ax := func(x: float) -> int: return int(round((x + 2.5) * 32.0))
	var img_ac1: Image = await ctx.read_viewport(vp_ac)
	# Band offsets in world X for width 24*0.03 = 0.72: left=-0.24, mid=0.0, right=+0.24.
	var expected_blend: Color = ctx.alpha_blend_srgb(bg_ac, Color(0.90, 0.10, 0.10, 1.0), 0.35)
	# ALPHA_CUT_DISABLED: mid blends, right opaque red, left bg.
	ctx.expect_pixel_rgb("sprite3d_ac_disabled_left", img_ac1, ax.call(ac_xs[0] - 0.24), 24, bg_ac)
	ctx.expect_pixel_rgb("sprite3d_ac_disabled_mid", img_ac1, ax.call(ac_xs[0]), 24, expected_blend, 0.03)
	ctx.expect_pixel_rgb("sprite3d_ac_disabled_right", img_ac1, ax.call(ac_xs[0] + 0.24), 24, Color(0.90, 0.10, 0.10, 1.0))
	# ALPHA_CUT_DISCARD (threshold 0.5): mid (0.35) discarded -> pure bg! right opaque red.
	ctx.expect_pixel_rgb("sprite3d_ac_discard_mid_bg", img_ac1, ax.call(ac_xs[1]), 24, bg_ac)
	ctx.expect_pixel_rgb("sprite3d_ac_discard_right", img_ac1, ax.call(ac_xs[1] + 0.24), 24, Color(0.90, 0.10, 0.10, 1.0))
	# ALPHA_CUT_OPAQUE_PREPASS: mid blends, right opaque red.
	ctx.expect_pixel_rgb("sprite3d_ac_prepass_mid", img_ac1, ax.call(ac_xs[2]), 24, expected_blend, 0.03)
	ctx.expect_pixel_rgb("sprite3d_ac_prepass_right", img_ac1, ax.call(ac_xs[2] + 0.24), 24, Color(0.90, 0.10, 0.10, 1.0))
	# ALPHA_CUT_HASH: left pure bg, right pure red.
	ctx.expect_pixel_rgb("sprite3d_ac_hash_left", img_ac1, ax.call(ac_xs[3] - 0.24), 24, bg_ac)
	ctx.expect_pixel_rgb("sprite3d_ac_hash_right", img_ac1, ax.call(ac_xs[3] + 0.24), 24, Color(0.90, 0.10, 0.10, 1.0))

	# The mid band is a mix of kept and dropped pixels, with nothing blended.
	var hash_red := 0
	var hash_bg := 0
	var hash_other := 0
	for y in range(21, 28):
		for x in range(ax.call(ac_xs[3]) - 2, ax.call(ac_xs[3]) + 3):
			var c := img_ac1.get_pixel(x, y)
			if ctx.max_channel_diff(c, Color(0.90, 0.10, 0.10)) <= ctx.TOL_8BIT:
				hash_red += 1
			elif ctx.max_channel_diff(c, bg_ac) <= ctx.TOL_8BIT:
				hash_bg += 1
			else:
				hash_other += 1
	ctx.expect_true(
		"sprite3d_ac_hash_mid_dithers",
		hash_red >= 3 and hash_bg >= 3 and hash_other == 0,
		"%d red, %d background, %d other" % [hash_red, hash_bg, hash_other],
		"both red and background, no blend"
	)

	# no_depth_test = false -> hidden behind green wall!
	ctx.expect_pixel_rgb("sprite3d_depth_test_hidden", img_ac1, ax.call(1.85), 24, Color(0.10, 0.85, 0.20, 1.0))
	s_ndt.no_depth_test = true
	var img_ac2: Image = await ctx.read_viewport(vp_ac)
	ctx.expect_pixel_rgb("sprite3d_no_depth_test_visible", img_ac2, ax.call(1.85), 24, Color(0.95, 0.85, 0.10, 1.0))

	# 3. fixed_size under perspective camera (near z=-2 vs far z=-6).
	var vp_fs: SubViewport = ctx.make_viewport(Vector2i(128, 64))
	ctx.add_world_env(vp_fs, ctx.make_flat_env(bg))
	vp_fs.add_child(ctx.make_persp_camera(45.0, Vector3.ZERO, Vector3(0.0, 0.0, -1.0)))

	var fs_tex: ImageTexture = ctx.make_solid_texture(16, 16, Color(0.20, 0.90, 0.80, 1.0))
	var s_near := Sprite3D.new()
	s_near.texture = fs_tex
	s_near.pixel_size = 0.015
	s_near.position = Vector3(-0.7, 0.0, -2.0)
	s_near.fixed_size = true
	vp_fs.add_child(s_near)

	var s_far := Sprite3D.new()
	s_far.texture = fs_tex
	s_far.pixel_size = 0.015
	s_far.position = Vector3(2.1, 0.0, -6.0)
	s_far.fixed_size = true
	vp_fs.add_child(s_far)

	var img_fs_on: Image = await ctx.read_viewport(vp_fs)
	var w_near_on := _count_non_bg_width(img_fs_on, 32, 0, 64, bg)
	var w_far_on := _count_non_bg_width(img_fs_on, 32, 64, 128, bg)
	ctx.expect_true(
		"sprite3d_fixed_size_equal_width",
		w_near_on >= 12 and absi(w_near_on - w_far_on) <= 2,
		"near=%d far=%d" % [w_near_on, w_far_on],
		"both >= 12 px and within 2 px"
	)

	s_near.fixed_size = false
	s_far.fixed_size = false
	s_near.pixel_size = 0.04
	s_far.pixel_size = 0.04
	var img_fs_off: Image = await ctx.read_viewport(vp_fs)
	var w_near_off := _count_non_bg_width(img_fs_off, 32, 0, 64, bg)
	var w_far_off := _count_non_bg_width(img_fs_off, 32, 64, 128, bg)
	ctx.expect_true(
		"sprite3d_non_fixed_size_scales_with_depth",
		w_near_off >= w_far_off * 2 and w_far_off >= 4,
		"near=%d far=%d" % [w_near_off, w_far_off],
		"near >= 2 * far"
	)

	# 4. Label3D with outline, AnimatedSprite3D manual frame, render_priority & sorting_offset.
	var vp_lo: SubViewport = ctx.make_viewport(Vector2i(160, 64))
	ctx.add_world_env(vp_lo, ctx.make_flat_env(bg))
	# Ortho size=2.0 on 160x64 -> X in [-2.5, 2.5], Y in [-1.0, 1.0] (32 px per unit).
	vp_lo.add_child(ctx.make_ortho_camera(2.0, 5.0))

	# Label3D at x = -1.5 with bright white fill and bright red outline.
	var lbl := Label3D.new()
	lbl.text = "H"
	lbl.font_size = 64
	lbl.pixel_size = 0.014
	lbl.modulate = Color(1.0, 1.0, 1.0, 1.0)
	lbl.outline_modulate = Color(1.0, 0.10, 0.10, 1.0)
	lbl.outline_size = 16
	lbl.position = Vector3(-1.5, 0.0, 0.0)
	vp_lo.add_child(lbl)

	# AnimatedSprite3D at x = -0.2.
	var sf3d := SpriteFrames.new()
	sf3d.add_frame("default", ctx.make_solid_texture(16, 16, Color(0.90, 0.20, 0.80, 1.0)))
	sf3d.add_frame("default", ctx.make_solid_texture(16, 16, Color(0.20, 0.90, 0.30, 1.0)))
	var as3d := AnimatedSprite3D.new()
	as3d.sprite_frames = sf3d
	as3d.animation = "default"
	as3d.frame = 0
	as3d.pixel_size = 0.04
	as3d.position = Vector3(-0.2, 0.0, 0.0)
	vp_lo.add_child(as3d)

	# Draw order by render_priority at x = +0.8 (50% alpha sprites so draw order yields distinct exact blends).
	var col_rp_a := Color(0.90, 0.15, 0.15, 0.50)
	var col_rp_b := Color(0.15, 0.30, 0.95, 0.50)
	var rp_a := Sprite3D.new()
	rp_a.texture = ctx.make_solid_texture(16, 16, col_rp_a)
	rp_a.pixel_size = 0.04
	rp_a.position = Vector3(0.8, 0.0, 0.1)
	rp_a.render_priority = 0
	rp_a.no_depth_test = true
	vp_lo.add_child(rp_a)

	var rp_b := Sprite3D.new()
	rp_b.texture = ctx.make_solid_texture(16, 16, col_rp_b)
	rp_b.pixel_size = 0.04
	rp_b.position = Vector3(0.8, 0.0, -0.1)
	rp_b.render_priority = 1
	rp_b.no_depth_test = true
	vp_lo.add_child(rp_b)

	# Draw order by sorting_offset at x = +1.8 (B is physically behind A by 0.2, sorting_offset +2.0 brings B in front).
	var col_so_a := Color(0.95, 0.85, 0.10, 0.50)
	var col_so_b := Color(0.10, 0.90, 0.85, 0.50)
	var so_a := Sprite3D.new()
	so_a.texture = ctx.make_solid_texture(16, 16, col_so_a)
	so_a.pixel_size = 0.04
	so_a.position = Vector3(1.8, 0.0, 0.1)
	so_a.sorting_offset = 0.0
	so_a.no_depth_test = true
	vp_lo.add_child(so_a)

	var so_b := Sprite3D.new()
	so_b.texture = ctx.make_solid_texture(16, 16, col_so_b)
	so_b.pixel_size = 0.04
	so_b.position = Vector3(1.8, 0.0, -0.1)
	so_b.sorting_offset = 2.0
	so_b.no_depth_test = true
	vp_lo.add_child(so_b)

	var lx := func(x: float) -> int: return int(round((x + 2.5) * 32.0))
	var img_lo1: Image = await ctx.read_viewport(vp_lo)

	# Count white fill pixels and red outline pixels in Label3D region (x=0..64).
	var fill_px := 0
	var outline_px := 0
	for y in range(64):
		for x in range(64):
			var c := img_lo1.get_pixel(x, y)
			if c.r > 0.80 and c.g > 0.80 and c.b > 0.80:
				fill_px += 1
			elif c.r > 0.65 and c.g < 0.30 and c.b < 0.30:
				outline_px += 1
	ctx.expect_true(
		"label3d_fill_and_outline_present",
		fill_px >= 20 and outline_px >= 20,
		"fill=%d outline=%d" % [fill_px, outline_px],
		"fill >= 20 and outline >= 20"
	)

	var exp_rp_b_top: Color = ctx.alpha_blend_srgb(ctx.alpha_blend_srgb(bg, col_rp_a, 0.5), col_rp_b, 0.5)
	var exp_rp_a_top: Color = ctx.alpha_blend_srgb(ctx.alpha_blend_srgb(bg, col_rp_b, 0.5), col_rp_a, 0.5)
	var exp_so_b_top: Color = ctx.alpha_blend_srgb(ctx.alpha_blend_srgb(bg, col_so_a, 0.5), col_so_b, 0.5)
	var exp_so_a_top: Color = ctx.alpha_blend_srgb(ctx.alpha_blend_srgb(bg, col_so_b, 0.5), col_so_a, 0.5)

	ctx.expect_pixel_rgb("anim_sprite_3d_frame0", img_lo1, lx.call(-0.2), 32, Color(0.90, 0.20, 0.80, 1.0))
	ctx.expect_pixel_rgb("render_priority_b_on_top", img_lo1, lx.call(0.8), 32, exp_rp_b_top, 0.015)
	ctx.expect_pixel_rgb("sorting_offset_b_on_top", img_lo1, lx.call(1.8), 32, exp_so_b_top, 0.015)

	# Flip frame, render_priority, sorting_offset, and turn off Label3D outline.
	lbl.outline_size = 0
	as3d.frame = 1
	rp_a.render_priority = 2
	so_b.sorting_offset = 0.0
	var img_lo2: Image = await ctx.read_viewport(vp_lo)

	var outline_px_off := 0
	for y in range(64):
		for x in range(64):
			var c := img_lo2.get_pixel(x, y)
			if c.r > 0.65 and c.g < 0.30 and c.b < 0.30:
				outline_px_off += 1
	ctx.expect_true("label3d_outline_removed", outline_px_off == 0, str(outline_px_off), "0 red outline pixels")
	ctx.expect_pixel_rgb("anim_sprite_3d_frame1", img_lo2, lx.call(-0.2), 32, Color(0.20, 0.90, 0.30, 1.0))
	ctx.expect_pixel_rgb("render_priority_a_on_top", img_lo2, lx.call(0.8), 32, exp_rp_a_top, 0.015)
	ctx.expect_pixel_rgb("sorting_offset_a_on_top", img_lo2, lx.call(1.8), 32, exp_so_a_top, 0.015)
	return true


static func check_noise_and_drawable(ctx) -> bool:
	# 1. NoiseTexture2D (seamless) vs FastNoiseLite.get_seamless_image.
	var fnl := FastNoiseLite.new()
	fnl.seed = 42
	fnl.frequency = 0.08
	fnl.noise_type = FastNoiseLite.TYPE_SIMPLEX_SMOOTH

	var nt2 := NoiseTexture2D.new()
	nt2.width = 32
	nt2.height = 32
	nt2.seamless = true
	nt2.seamless_blend_skirt = 0.2
	nt2.normalize = true
	nt2.generate_mipmaps = false
	var ready2 := [false]
	nt2.changed.connect(func() -> void: ready2[0] = true)
	nt2.noise = fnl

	# Wait for threaded generation to complete without querying get_image() prematurely.
	for _i in range(60):
		if ready2[0]:
			var cur := nt2.get_image()
			if cur != null and cur.get_size() == Vector2i(32, 32):
				break
		await RenderingServer.frame_post_draw

	var ref_2d := fnl.get_seamless_image(32, 32, false, false, 0.2, true)
	var vp_n2: SubViewport = ctx.make_viewport(Vector2i(32, 32))
	var tr2 := TextureRect.new()
	tr2.texture = nt2
	tr2.size = Vector2(32.0, 32.0)
	tr2.stretch_mode = TextureRect.STRETCH_SCALE
	tr2.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_n2.add_child(tr2)

	var img_n2: Image = await ctx.read_viewport(vp_n2)
	var min_v := 1.0
	var max_v := 0.0
	for y in range(32):
		for x in range(32):
			var v := ref_2d.get_pixel(x, y).r
			min_v = minf(min_v, v)
			max_v = maxf(max_v, v)
	ctx.expect_true("noise2d_has_contrast", max_v - min_v > 0.5, "span=%.3f" % (max_v - min_v), "> 0.5")
	ctx.expect_images_match("noise2d_matches_fnl", img_n2, ref_2d, ctx.TOL_8BIT, 0)

	# 2. NoiseTexture3D (seamless) vs FastNoiseLite.get_seamless_image_3d across two Z slices.
	var nt3 := NoiseTexture3D.new()
	nt3.width = 16
	nt3.height = 16
	nt3.depth = 16
	nt3.seamless = true
	nt3.seamless_blend_skirt = 0.2
	nt3.normalize = true
	var ready3 := [false]
	nt3.changed.connect(func() -> void: ready3[0] = true)
	nt3.noise = fnl

	for _i in range(60):
		if ready3[0]:
			break
		await RenderingServer.frame_post_draw

	var ref_3d := fnl.get_seamless_image_3d(16, 16, 16, false, 0.2, true)
	var vp_n3: SubViewport = ctx.make_viewport(Vector2i(16, 16))
	var sh3 := Shader.new()
	sh3.code = """
shader_type canvas_item;
render_mode unshaded;
uniform sampler3D tex3d : filter_nearest;
uniform float z_coord = 0.0;
void fragment() {
	float v = texture(tex3d, vec3(UV, z_coord)).r;
	COLOR = vec4(v, v, v, 1.0);
}
"""
	var mat3 := ShaderMaterial.new()
	mat3.shader = sh3
	mat3.set_shader_parameter("tex3d", nt3)
	var r3 := ColorRect.new()
	r3.size = Vector2(16.0, 16.0)
	r3.material = mat3
	vp_n3.add_child(r3)

	for slice_idx in [2, 10]:
		mat3.set_shader_parameter("z_coord", (float(slice_idx) + 0.5) / 16.0)
		var img_s: Image = await ctx.read_viewport(vp_n3)
		ctx.expect_images_match("noise3d_slice_%d_matches_fnl" % slice_idx, img_s, ref_3d[slice_idx], ctx.TOL_8BIT, 0)

	# 3. DrawableTexture2D with blits (if class exists in this build).
	if ClassDB.class_exists("DrawableTexture2D"):
		var col_base := Color(0.10, 0.20, 0.30, 1.0)
		var col_tl := Color(0.85, 0.15, 0.20, 1.0)
		var col_tr_mod := Color(0.20, 0.80, 0.35, 1.0)
		var col_bl := Color(0.25, 0.35, 0.90, 1.0)

		var dt = ClassDB.instantiate("DrawableTexture2D")
		# DRAWABLE_FORMAT_RGBA8 = 0
		dt.setup(32, 32, 0, col_base, false)
		dt.blit_rect(Rect2i(0, 0, 16, 16), ctx.make_solid_texture(8, 8, col_tl), Color.WHITE, 0, null)
		dt.blit_rect(Rect2i(16, 0, 16, 16), ctx.make_solid_texture(8, 8, Color.WHITE), col_tr_mod, 0, null)
		dt.blit_rect(Rect2i(0, 16, 16, 16), ctx.make_solid_texture(8, 8, col_bl), Color.WHITE, 0, null)

		var vp_dt: SubViewport = ctx.make_viewport(Vector2i(32, 32))
		var tr_dt := TextureRect.new()
		tr_dt.texture = dt
		tr_dt.size = Vector2(32.0, 32.0)
		tr_dt.stretch_mode = TextureRect.STRETCH_SCALE
		tr_dt.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		vp_dt.add_child(tr_dt)

		var img_dt: Image = await ctx.read_viewport(vp_dt)
		ctx.expect_pixel_rgb("drawable_blit_tl", img_dt, 8, 8, col_tl)
		ctx.expect_pixel_rgb("drawable_blit_tr_mod", img_dt, 24, 8, col_tr_mod)
		ctx.expect_pixel_rgb("drawable_blit_bl", img_dt, 8, 24, col_bl)
		ctx.expect_pixel_rgb("drawable_base_br", img_dt, 24, 24, col_base)
	else:
		ctx.skip_part("DrawableTexture2D blits", "this build has no DrawableTexture2D")
	return true


static func _build_swap_scene_a(ctx) -> Node3D:
	var root := Node3D.new()
	root.name = "SwapSceneA"
	var mi := MeshInstance3D.new()
	var bm := BoxMesh.new()
	bm.size = Vector3(1.2, 1.2, 1.2)
	mi.mesh = bm
	mi.position = Vector3(-0.6, 0.0, 0.0)
	mi.material_override = ctx.make_unshaded_mat(Color(0.90, 0.15, 0.15, 1.0))
	root.add_child(mi)

	var mi2 := MeshInstance3D.new()
	var qm := QuadMesh.new()
	qm.size = Vector2(1.0, 1.0)
	mi2.mesh = qm
	mi2.position = Vector3(0.8, 0.2, 0.0)
	mi2.material_override = ctx.make_unshaded_mat(Color(0.15, 0.85, 0.25, 1.0))
	root.add_child(mi2)
	return root


static func _build_swap_scene_b(ctx) -> Node3D:
	var root := Node3D.new()
	root.name = "SwapSceneB"
	var mi := MeshInstance3D.new()
	var sm := SphereMesh.new()
	sm.radius = 0.7
	sm.height = 1.4
	mi.mesh = sm
	mi.position = Vector3(0.5, 0.0, 0.0)
	mi.material_override = ctx.make_unshaded_mat(Color(0.15, 0.30, 0.90, 1.0))
	root.add_child(mi)

	var mi2 := MeshInstance3D.new()
	var cm := CylinderMesh.new()
	cm.top_radius = 0.4
	cm.bottom_radius = 0.4
	cm.height = 1.2
	mi2.mesh = cm
	mi2.position = Vector3(-0.8, 0.0, 0.0)
	mi2.material_override = ctx.make_unshaded_mat(Color(0.90, 0.85, 0.15, 1.0))
	root.add_child(mi2)
	return root


static func _save_swap_scene_c(ctx, path: String) -> Error:
	var root := Node3D.new()
	root.name = "SwapSceneC"

	var mi := MeshInstance3D.new()
	mi.name = "Prism"
	var pm := PrismMesh.new()
	pm.size = Vector3(1.4, 1.2, 1.0)
	mi.mesh = pm
	mi.position = Vector3(-0.5, 0.0, 0.0)
	mi.material_override = ctx.make_unshaded_mat(Color(0.85, 0.20, 0.85, 1.0))
	root.add_child(mi)
	mi.owner = root

	var mi2 := MeshInstance3D.new()
	mi2.name = "BoxC"
	var bm := BoxMesh.new()
	bm.size = Vector3(0.9, 0.9, 0.9)
	mi2.mesh = bm
	mi2.position = Vector3(0.9, -0.1, 0.0)
	mi2.material_override = ctx.make_unshaded_mat(Color(0.15, 0.85, 0.85, 1.0))
	root.add_child(mi2)
	mi2.owner = root

	var packed := PackedScene.new()
	var pack_err := packed.pack(root)
	root.free()
	if pack_err != OK:
		return pack_err
	return ResourceSaver.save(packed, path)


static func _load_threaded_scene(path: String) -> PackedScene:
	var req_err := ResourceLoader.load_threaded_request(
		path, "PackedScene", false, ResourceLoader.CACHE_MODE_IGNORE
	)
	if req_err != OK:
		return null
	for _i in range(240):
		var st := ResourceLoader.load_threaded_get_status(path)
		if st == ResourceLoader.THREAD_LOAD_LOADED:
			return ResourceLoader.load_threaded_get(path) as PackedScene
		if st == ResourceLoader.THREAD_LOAD_FAILED or st == ResourceLoader.THREAD_LOAD_INVALID_RESOURCE:
			return null
		await RenderingServer.frame_post_draw
	return null


static func check_scene_swap(ctx) -> bool:
	var scene_c_path := "user://skies_and_content_swap_c.tscn"
	var save_err := _save_swap_scene_c(ctx, scene_c_path)
	ctx.expect_true("scene_swap_save_c", save_err == OK, str(save_err), "OK (0)")
	if save_err != OK:
		return true

	var vp: SubViewport = ctx.make_viewport(Vector2i(96, 48))
	ctx.add_world_env(vp, ctx.make_flat_env(Color(0.05, 0.05, 0.08, 1.0)))
	vp.add_child(ctx.make_ortho_camera(2.0, 6.0))

	var ref_imgs: Array[Image] = [null, null, null]

	for round_idx in range(6):
		for kind in range(3):
			var scene_node: Node3D = null
			if kind == 0:
				scene_node = _build_swap_scene_a(ctx)
			elif kind == 1:
				scene_node = _build_swap_scene_b(ctx)
			else:
				var packed := await _load_threaded_scene(scene_c_path)
				ctx.expect_true(
					"scene_swap_r%d_load_c" % round_idx,
					packed != null,
					str(packed),
					"loaded PackedScene"
				)
				if packed != null:
					scene_node = packed.instantiate() as Node3D

			if scene_node == null:
				ctx.record_error("scene_swap_r%d_scene%d" % [round_idx, kind], "no scene", "a Node3D")
				return true

			vp.add_child(scene_node)
			var img: Image = await ctx.read_viewport(vp, 4)

			if round_idx == 0:
				ref_imgs[kind] = img
				# Verify each scene has distinct expected pixels on round 0.
				if kind == 0:
					ctx.expect_pixel_rgb("scene_swap_r0_a_red", img, 34, 24, Color(0.90, 0.15, 0.15, 1.0))
					ctx.expect_pixel_rgb("scene_swap_r0_a_green", img, 67, 19, Color(0.15, 0.85, 0.25, 1.0))
				elif kind == 1:
					ctx.expect_pixel_rgb("scene_swap_r0_b_yellow", img, 29, 24, Color(0.90, 0.85, 0.15, 1.0))
					ctx.expect_pixel_rgb("scene_swap_r0_b_blue", img, 60, 24, Color(0.15, 0.30, 0.90, 1.0))
				else:
					ctx.expect_pixel_rgb("scene_swap_r0_c_magenta", img, 36, 28, Color(0.85, 0.20, 0.85, 1.0))
					ctx.expect_pixel_rgb("scene_swap_r0_c_cyan", img, 70, 26, Color(0.15, 0.85, 0.85, 1.0))
			else:
				ctx.expect_images_match(
					"scene_swap_r%d_scene%d_matches_r0" % [round_idx, kind],
					img,
					ref_imgs[kind],
					ctx.TOL_8BIT,
					0
				)

			scene_node.queue_free()
			await ctx.wait_frames(2)

	# Clean up temporary PackedScene file in user://.
	var da := DirAccess.open("user://")
	if da != null and da.file_exists("skies_and_content_swap_c.tscn"):
		da.remove("skies_and_content_swap_c.tscn")
	return true
