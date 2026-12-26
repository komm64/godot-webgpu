extends RefCounted
## Canvas transforms, SubViewportContainer / window content scaling,
## and direct RenderingServer scene checks.


static func check_canvas_transforms(ctx) -> bool:
	var clear_zero := Color(0.0, 0.0, 0.0, 0.0)
	var c_red := Color(0.9, 0.2, 0.2, 1.0)
	var c_green := Color(0.15, 0.85, 0.3, 1.0)
	var c_blue := Color(0.2, 0.35, 0.95, 1.0)
	var c_yellow := Color(0.95, 0.85, 0.15, 1.0)

	# 1. canvas_transform and global_canvas_transform.
	var vp1: SubViewport = ctx.make_viewport(Vector2i(64, 64), {"transparent_bg": true})
	ctx.add_rect(vp1, Vector2(0, 0), Vector2(8, 8), c_red)

	vp1.canvas_transform = Transform2D(0.0, Vector2(16, 12))
	var img_ct: Image = await ctx.read_viewport(vp1)
	ctx.expect_pixel_rgba("canvas_transform_hit", img_ct, 20, 16, c_red)
	ctx.expect_pixel_rgba("canvas_transform_origin_clear", img_ct, 4, 4, clear_zero)

	vp1.global_canvas_transform = Transform2D(0.0, Vector2(8, 20))
	var img_gct: Image = await ctx.read_viewport(vp1)
	ctx.expect_pixel_rgba("global_canvas_transform_hit", img_gct, 28, 36, c_red)
	ctx.expect_pixel_rgba("global_canvas_transform_old_clear", img_gct, 20, 16, clear_zero)

	vp1.canvas_transform = Transform2D.IDENTITY
	vp1.global_canvas_transform = Transform2D.IDENTITY
	var img_reset: Image = await ctx.read_viewport(vp1)
	ctx.expect_pixel_rgba("canvas_transform_reset_hit", img_reset, 4, 4, c_red)
	ctx.expect_pixel_rgba("canvas_transform_reset_old_clear", img_reset, 28, 36, clear_zero)

	# 2. CanvasLayer offset, scale, rotation, and follow_viewport.
	var vp2: SubViewport = ctx.make_viewport(Vector2i(64, 64), {"transparent_bg": true})
	var cl := CanvasLayer.new()
	cl.layer = 1
	vp2.add_child(cl)
	var cl_rect: ColorRect = ctx.add_rect(cl, Vector2(0, 0), Vector2(10, 10), c_green)

	# offset + scale: (0..10, 0..10) -> (20..40, 10..25).
	cl.offset = Vector2(20, 10)
	cl.scale = Vector2(2.0, 1.5)
	cl.rotation = 0.0
	var img_cl_os: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgba("canvas_layer_offset_scale_hit", img_cl_os, 30, 17, c_green)
	ctx.expect_pixel_rgba("canvas_layer_offset_scale_left_clear", img_cl_os, 10, 17, clear_zero)
	ctx.expect_pixel_rgba("canvas_layer_offset_scale_right_clear", img_cl_os, 46, 17, clear_zero)

	# rotation = PI/2 around offset (32, 32): rect (0..12, 0..6) maps to (26..32, 32..44).
	cl_rect.size = Vector2(12, 6)
	cl.offset = Vector2(32, 32)
	cl.scale = Vector2.ONE
	cl.rotation = PI * 0.5
	var img_cl_rot: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgba("canvas_layer_rot90_hit", img_cl_rot, 29, 38, c_green)
	ctx.expect_pixel_rgba("canvas_layer_rot90_unrotated_clear", img_cl_rot, 38, 35, clear_zero)

	# follow_viewport_enabled and follow_viewport_scale.
	cl.offset = Vector2.ZERO
	cl.rotation = 0.0
	cl.scale = Vector2.ONE
	cl_rect.position = Vector2(4, 4)
	cl_rect.size = Vector2(8, 8)
	cl_rect.color = c_blue
	vp2.canvas_transform = Transform2D(0.0, Vector2(24, 16))

	cl.follow_viewport_enabled = false
	var img_fv_off: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgba("follow_vp_off_stays", img_fv_off, 8, 8, c_blue)
	ctx.expect_pixel_rgba("follow_vp_off_moved_clear", img_fv_off, 32, 24, clear_zero)

	cl.follow_viewport_enabled = true
	cl.follow_viewport_scale = 1.0
	var img_fv_on: Image = await ctx.read_viewport(vp2)
	ctx.expect_pixel_rgba("follow_vp_on_moved", img_fv_on, 32, 24, c_blue)
	ctx.expect_pixel_rgba("follow_vp_on_orig_clear", img_fv_on, 8, 8, clear_zero)

	cl.follow_viewport_scale = 0.5
	var img_fv_half: Image = await ctx.read_viewport(vp2)
	# RendererViewport scales a follow_viewport canvas around the viewport center (32, 32):
	# rect (4..12, 4..12) + (24, 16) = (28..36, 20..28), scaled 0.5 around (32, 32) -> (30..34, 26..30).
	ctx.expect_pixel_rgba("follow_vp_half_hit", img_fv_half, 32, 28, c_blue)
	ctx.expect_pixel_rgba("follow_vp_half_old_clear", img_fv_half, 32, 23, clear_zero)

	# 3. size_2d_override with size_2d_override_stretch.
	var vp3: SubViewport = ctx.make_viewport(Vector2i(64, 32), {"transparent_bg": true})
	vp3.size_2d_override = Vector2i(32, 16)
	vp3.size_2d_override_stretch = true
	ctx.add_rect(vp3, Vector2(8, 4), Vector2(8, 8), c_yellow)

	# Stretched 2x: virtual (8..16, 4..12) -> physical (16..32, 8..24).
	var img_ov_on: Image = await ctx.read_viewport(vp3)
	ctx.expect_pixel_rgba("override_stretch_on_hit", img_ov_on, 24, 16, c_yellow)
	ctx.expect_pixel_rgba("override_stretch_on_unscaled_clear", img_ov_on, 10, 6, clear_zero)

	# Unstretched: stays at physical (8..16, 4..12).
	vp3.size_2d_override_stretch = false
	var img_ov_off: Image = await ctx.read_viewport(vp3)
	ctx.expect_pixel_rgba("override_stretch_off_hit", img_ov_off, 12, 8, c_yellow)
	ctx.expect_pixel_rgba("override_stretch_off_scaled_clear", img_ov_off, 24, 16, clear_zero)
	return true


static func check_container_and_window_scale(ctx) -> bool:
	var c_win_bg := Color(0.1, 0.1, 0.15, 1.0)
	var c_left := Color(0.9, 0.2, 0.15, 1.0)
	var c_right := Color(0.15, 0.8, 0.3, 1.0)
	var c_scale := Color(0.2, 0.35, 0.9, 1.0)

	# 1. SubViewportContainer with stretch and stretch_shrink read back from main window.
	var bg_rect: ColorRect = ctx.add_rect(ctx.get_root(), Vector2.ZERO, Vector2(960, 360), c_win_bg)

	var svc := SubViewportContainer.new()
	svc.position = Vector2(20, 20)
	svc.size = Vector2(120, 80)
	svc.stretch = true
	svc.stretch_shrink = 1
	svc.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	ctx.get_root().add_child(svc)

	var sub_vp := SubViewport.new()
	sub_vp.own_world_3d = true
	sub_vp.use_debanding = false
	sub_vp.msaa_2d = Viewport.MSAA_DISABLED
	sub_vp.msaa_3d = Viewport.MSAA_DISABLED
	sub_vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	sub_vp.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	svc.add_child(sub_vp)

	# Anchor-filled left/right rects automatically track any SubViewport size.
	var r_left := ColorRect.new()
	r_left.color = c_left
	r_left.anchor_left = 0.0
	r_left.anchor_top = 0.0
	r_left.anchor_right = 0.5
	r_left.anchor_bottom = 1.0
	sub_vp.add_child(r_left)

	var r_right := ColorRect.new()
	r_right.color = c_right
	r_right.anchor_left = 0.5
	r_right.anchor_top = 0.0
	r_right.anchor_right = 1.0
	r_right.anchor_bottom = 1.0
	sub_vp.add_child(r_right)

	var win: Window = ctx.get_window()
	for shrink in [1, 2, 4]:
		svc.stretch_shrink = shrink
		await ctx.wait_frames(ctx.SETTLE_FRAMES + 2)
		var expected_sub := Vector2i(120 / shrink, 80 / shrink)
		ctx.expect_true(
			"container_shrink%d_sub_size" % shrink,
			sub_vp.size == expected_sub,
			str(sub_vp.size),
			str(expected_sub)
		)
		var win_img: Image = await ctx.read_viewport(win, 0)
		ctx.expect_pixel_rgb("container_shrink%d_outside" % shrink, win_img, 6, 6, c_win_bg)
		ctx.expect_pixel_rgb("container_shrink%d_left" % shrink, win_img, 50, 60, c_left)
		ctx.expect_pixel_rgb("container_shrink%d_right" % shrink, win_img, 110, 60, c_right)

	# Hide container before testing root window content scaling.
	svc.visible = false
	var scale_rect: ColorRect = ctx.add_rect(
		ctx.get_root(), Vector2(0, 0), Vector2(120, 90), c_scale
	)

	# 2. Root window content_scale_mode, content_scale_size, and content_scale_factor.
	var orig_mode := win.content_scale_mode
	var orig_size := win.content_scale_size
	var orig_factor := win.content_scale_factor
	var win_phys_img: Image = await ctx.read_viewport(win)
	var orig_img_size := win_phys_img.get_size()

	ctx.expect_pixel_rgb("win_scale_base_in", win_phys_img, 60, 45, c_scale)
	ctx.expect_pixel_rgb("win_scale_base_out", win_phys_img, 180, 45, c_win_bg)

	# content_scale_factor = 2.0 doubles virtual coordinates -> (0..120) reaches x = 240.
	win.content_scale_factor = 2.0
	var img_f2: Image = await ctx.read_viewport(win, ctx.SETTLE_FRAMES + 2)
	ctx.expect_pixel_rgb("win_factor2_in", img_f2, 180, 45, c_scale)
	ctx.expect_pixel_rgb("win_factor2_out", img_f2, 300, 45, c_win_bg)
	win.content_scale_factor = orig_factor

	# CONTENT_SCALE_MODE_CANVAS_ITEMS with half content_scale_size (240x90 -> 2x).
	win.content_scale_mode = Window.CONTENT_SCALE_MODE_CANVAS_ITEMS
	win.content_scale_size = Vector2i(orig_img_size.x / 2, orig_img_size.y / 2)
	var img_ci: Image = await ctx.read_viewport(win, ctx.SETTLE_FRAMES + 2)
	# The aspect is kept, so an odd window size loses its last row or column.
	ctx.expect_size("win_canvas_items_size", img_ci, win.content_scale_size * 2)
	ctx.expect_pixel_rgb("win_canvas_items_in", img_ci, 180, 45, c_scale)
	ctx.expect_pixel_rgb("win_canvas_items_out", img_ci, 300, 45, c_win_bg)

	# CONTENT_SCALE_MODE_VIEWPORT renders the root viewport at content_scale_size.
	var vp_target_sz := Vector2i(orig_img_size.x / 2, orig_img_size.y / 2)
	win.content_scale_mode = Window.CONTENT_SCALE_MODE_VIEWPORT
	win.content_scale_size = vp_target_sz
	var img_vm: Image = await ctx.read_viewport(win, ctx.SETTLE_FRAMES + 2)
	ctx.expect_size("win_viewport_mode_size", img_vm, vp_target_sz)
	ctx.expect_pixel_rgb("win_viewport_mode_in", img_vm, 60, 45, c_scale)
	ctx.expect_pixel_rgb("win_viewport_mode_out", img_vm, 180, 45, c_win_bg)

	# Restore original root window content scale settings and verify restoration.
	win.content_scale_mode = orig_mode
	win.content_scale_size = orig_size
	win.content_scale_factor = orig_factor
	var img_rest: Image = await ctx.read_viewport(win, ctx.SETTLE_FRAMES + 2)
	ctx.expect_size("win_scale_restored_size", img_rest, orig_img_size)
	ctx.expect_pixel_rgb("win_scale_restored_in", img_rest, 60, 45, c_scale)
	ctx.expect_pixel_rgb("win_scale_restored_out", img_rest, 180, 45, c_win_bg)

	# Keep references live until the end of the check.
	bg_rect.visible = true
	scale_rect.visible = true
	return true


static func check_render_server_direct(ctx) -> bool:
	# Scene created, mutated, read back, and freed purely through RenderingServer calls.
	var rs := RenderingServer
	var bg_col := Color(0.1, 0.15, 0.25, 1.0)
	var light_col_1 := Color(0.9, 0.2, 0.15, 1.0)
	var light_col_2 := Color(0.15, 0.85, 0.3, 1.0)
	var canvas_col_1 := Color(0.95, 0.8, 0.1, 1.0)
	var canvas_col_2 := Color(0.85, 0.2, 0.8, 1.0)

	var vp_rid := rs.viewport_create()
	rs.viewport_set_size(vp_rid, 64, 32)
	rs.viewport_set_update_mode(vp_rid, RenderingServer.VIEWPORT_UPDATE_ALWAYS)
	rs.viewport_set_clear_mode(vp_rid, RenderingServer.VIEWPORT_CLEAR_ALWAYS)
	rs.viewport_set_active(vp_rid, true)
	rs.viewport_set_use_debanding(vp_rid, false)
	rs.viewport_set_msaa_3d(vp_rid, RenderingServer.VIEWPORT_MSAA_DISABLED)
	rs.viewport_set_msaa_2d(vp_rid, RenderingServer.VIEWPORT_MSAA_DISABLED)

	var scenario_rid := rs.scenario_create()
	var env_rid := rs.environment_create()
	rs.environment_set_background(env_rid, RenderingServer.ENV_BG_COLOR)
	rs.environment_set_bg_color(env_rid, bg_col)
	rs.environment_set_tonemap(env_rid, RenderingServer.ENV_TONE_MAPPER_LINEAR, 1.0, 1.0)
	rs.environment_set_ambient_light(
		env_rid,
		Color.BLACK,
		RenderingServer.ENV_AMBIENT_SOURCE_DISABLED,
		0.0,
		0.0,
		RenderingServer.ENV_REFLECTION_SOURCE_DISABLED
	)
	rs.scenario_set_environment(scenario_rid, env_rid)
	rs.viewport_set_scenario(vp_rid, scenario_rid)

	var cam_rid := rs.camera_create()
	rs.camera_set_orthogonal(cam_rid, 2.0, 0.1, 50.0)
	rs.camera_set_transform(cam_rid, Transform3D(Basis.IDENTITY, Vector3(0.0, 0.0, 5.0)))
	rs.viewport_attach_camera(vp_rid, cam_rid)

	# Diffuse spatial shader so light changes directly control the 3D quad colour.
	var shader_rid := rs.shader_create()
	rs.shader_set_code(
		shader_rid,
		"""
shader_type spatial;
render_mode cull_disabled;
void fragment() {
	ALBEDO = vec3(1.0);
	ROUGHNESS = 1.0;
	METALLIC = 0.0;
	SPECULAR = 0.0;
}
"""
	)
	var mat_rid := rs.material_create()
	rs.material_set_shader(mat_rid, shader_rid)

	# 1.2x1.2 quad mesh built directly with RenderingServer (clockwise front-facing winding).
	var mesh_rid := rs.mesh_create()
	var arrays := []
	arrays.resize(RenderingServer.ARRAY_MAX)
	arrays[RenderingServer.ARRAY_VERTEX] = PackedVector3Array([
		Vector3(-0.6, -0.6, 0.0),
		Vector3(0.6, 0.6, 0.0),
		Vector3(0.6, -0.6, 0.0),
		Vector3(-0.6, -0.6, 0.0),
		Vector3(-0.6, 0.6, 0.0),
		Vector3(0.6, 0.6, 0.0),
	])
	arrays[RenderingServer.ARRAY_NORMAL] = PackedVector3Array([
		Vector3(0.0, 0.0, 1.0),
		Vector3(0.0, 0.0, 1.0),
		Vector3(0.0, 0.0, 1.0),
		Vector3(0.0, 0.0, 1.0),
		Vector3(0.0, 0.0, 1.0),
		Vector3(0.0, 0.0, 1.0),
	])
	rs.mesh_add_surface_from_arrays(mesh_rid, RenderingServer.PRIMITIVE_TRIANGLES, arrays)

	var mesh_inst := rs.instance_create2(mesh_rid, scenario_rid)
	rs.instance_set_transform(mesh_inst, Transform3D(Basis.IDENTITY, Vector3(-1.0, 0.0, 0.0)))
	rs.instance_geometry_set_material_override(mesh_inst, mat_rid)

	# Directional light facing -Z (head-on to the +Z quad normal).
	var light_rid := rs.directional_light_create()
	rs.light_set_color(light_rid, light_col_1)
	rs.light_set_shadow(light_rid, false)
	rs.light_set_cull_mask(light_rid, 0xFFFFFFFF)
	rs.light_set_param(light_rid, RenderingServer.LIGHT_PARAM_ENERGY, 1.0)
	var light_inst := rs.instance_create2(light_rid, scenario_rid)
	rs.instance_set_transform(light_inst, Transform3D.IDENTITY)

	# 2D canvas item overlaid on the right side of the viewport.
	var canvas_rid := rs.canvas_create()
	rs.viewport_attach_canvas(vp_rid, canvas_rid)
	var item_rid := rs.canvas_item_create()
	rs.canvas_item_set_parent(item_rid, canvas_rid)
	rs.canvas_item_add_rect(item_rid, Rect2(44, 8, 16, 16), canvas_col_1)

	await ctx.wait_frames()
	var tex_rid := rs.viewport_get_texture(vp_rid)
	var img1: Image = rs.texture_2d_get(tex_rid)
	if ctx.expect_size("rs_init_size", img1, Vector2i(64, 32)):
		ctx.expect_pixel_rgb("rs_init_bg", img1, 32, 4, bg_col)
		var q1 := img1.get_pixel(16, 16)
		ctx.expect_true(
			"rs_init_3d_lit_red",
			q1.r > 0.5 and q1.r > q1.g + 0.3 and q1.r > q1.b + 0.3,
			ctx.fmt_color(q1),
			"red-lit pixel (r > 0.5 and r > g+0.3, b+0.3)"
		)
		ctx.expect_pixel_rgb("rs_init_canvas_item", img1, 52, 16, canvas_col_1)

	# Mutate instance position, light colour/energy, and canvas item rect.
	rs.instance_set_transform(mesh_inst, Transform3D(Basis.IDENTITY, Vector3(0.0, 0.0, 0.0)))
	rs.light_set_color(light_rid, light_col_2)
	rs.light_set_param(light_rid, RenderingServer.LIGHT_PARAM_ENERGY, 1.2)
	rs.canvas_item_clear(item_rid)
	rs.canvas_item_add_rect(item_rid, Rect2(4, 8, 12, 16), canvas_col_2)

	await ctx.wait_frames()
	var img2: Image = rs.texture_2d_get(tex_rid)
	if ctx.expect_size("rs_mut_size", img2, Vector2i(64, 32)):
		ctx.expect_pixel_rgb("rs_mut_old_canvas_is_bg", img2, 52, 16, bg_col)
		ctx.expect_pixel_rgb("rs_mut_new_canvas_item", img2, 10, 16, canvas_col_2)
		var q2 := img2.get_pixel(32, 16)
		ctx.expect_true(
			"rs_mut_3d_lit_green",
			q2.g > 0.5 and q2.g > q2.r + 0.3 and q2.g > q2.b + 0.3,
			ctx.fmt_color(q2),
			"green-lit pixel (g > 0.5 and g > r+0.3, b+0.3)"
		)

	# Free every RenderingServer resource cleanly.
	rs.free_rid(item_rid)
	rs.viewport_remove_canvas(vp_rid, canvas_rid)
	rs.free_rid(canvas_rid)
	rs.free_rid(light_inst)
	rs.free_rid(light_rid)
	rs.free_rid(mesh_inst)
	rs.free_rid(mesh_rid)
	rs.free_rid(mat_rid)
	rs.free_rid(shader_rid)
	rs.viewport_attach_camera(vp_rid, RID())
	rs.free_rid(cam_rid)
	rs.viewport_set_scenario(vp_rid, RID())
	rs.scenario_set_environment(scenario_rid, RID())
	rs.free_rid(env_rid)
	rs.free_rid(scenario_rid)
	rs.free_rid(vp_rid)

	await ctx.wait_frames(3)
	return true
