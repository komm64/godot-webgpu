extends RefCounted
## Viewport, readback, and texture update checks.


static func _add_rect(parent: Node, pos: Vector2, sz: Vector2, col: Color) -> ColorRect:
	var r := ColorRect.new()
	r.position = pos
	r.size = sz
	r.color = col
	parent.add_child(r)
	return r


static func check_sub_viewports(ctx) -> bool:
	# 1. Several SubViewports of odd sizes alive at the same time.
	var odd_specs: Array[Dictionary] = [
		{"size": Vector2i(17, 13), "c0": Color(0.8, 0.2, 0.1, 1.0), "c1": Color(0.1, 0.7, 0.9, 1.0)},
		{"size": Vector2i(31, 23), "c0": Color(0.2, 0.8, 0.3, 1.0), "c1": Color(0.9, 0.6, 0.1, 1.0)},
		{"size": Vector2i(19, 29), "c0": Color(0.3, 0.2, 0.9, 1.0), "c1": Color(0.8, 0.3, 0.7, 1.0)},
	]
	var odd_vps: Array[SubViewport] = []
	for spec in odd_specs:
		var sz: Vector2i = spec["size"]
		var vp: SubViewport = ctx.make_viewport(sz)
		_add_rect(vp, Vector2.ZERO, Vector2(sz), spec["c0"])
		_add_rect(vp, Vector2(sz.x / 2, sz.y / 2), Vector2(sz.x - sz.x / 2, sz.y - sz.y / 2), spec["c1"])
		odd_vps.append(vp)

	await ctx.wait_frames()
	for i in range(odd_specs.size()):
		var sz: Vector2i = odd_specs[i]["size"]
		var img: Image = odd_vps[i].get_texture().get_image()
		if ctx.expect_size("odd_%d_size" % i, img, sz):
			ctx.expect_pixel_rgba("odd_%d_tl" % i, img, 2, 2, odd_specs[i]["c0"])
			ctx.expect_pixel_rgba("odd_%d_br" % i, img, sz.x - 2, sz.y - 2, odd_specs[i]["c1"])

	# 2. UPDATE_ONCE and UPDATE_DISABLED keeps its picture.
	var col_a := Color(0.2, 0.75, 0.3, 1.0)
	var col_b := Color(0.9, 0.15, 0.25, 1.0)
	var vp_once: SubViewport = ctx.make_viewport(
		Vector2i(21, 15), {"update_mode": SubViewport.UPDATE_ONCE}
	)
	var once_rect := _add_rect(vp_once, Vector2.ZERO, Vector2(21, 15), col_a)
	var img_once: Image = await ctx.read_viewport(vp_once)
	if ctx.expect_size("update_once_initial_size", img_once, Vector2i(21, 15)):
		ctx.expect_pixel_rgba("update_once_initial", img_once, 10, 7, col_a)

	# Switch to UPDATE_DISABLED explicitly and change the scene; picture must not change.
	vp_once.render_target_update_mode = SubViewport.UPDATE_DISABLED
	once_rect.color = col_b
	var img_kept: Image = await ctx.read_viewport(vp_once)
	ctx.expect_pixel_rgba("update_disabled_keeps_picture", img_kept, 10, 7, col_a)

	# Trigger UPDATE_ONCE again; new color must appear.
	vp_once.render_target_update_mode = SubViewport.UPDATE_ONCE
	var img_updated: Image = await ctx.read_viewport(vp_once)
	ctx.expect_pixel_rgba("update_once_retrigger", img_updated, 10, 7, col_b)

	# 3. Transparent background.
	var vp_trans: SubViewport = ctx.make_viewport(Vector2i(25, 19), {"transparent_bg": true})
	var solid_col := Color(0.8, 0.3, 0.15, 1.0)
	_add_rect(vp_trans, Vector2(0, 0), Vector2(12, 19), solid_col)
	var img_trans: Image = await ctx.read_viewport(vp_trans)
	if ctx.expect_size("transparent_bg_size", img_trans, Vector2i(25, 19)):
		ctx.expect_pixel_rgba("transparent_bg_opaque_half", img_trans, 5, 9, solid_col)
		ctx.expect_pixel_rgba("transparent_bg_clear_half", img_trans, 20, 9, Color(0.0, 0.0, 0.0, 0.0))

	# 4. One viewport shown inside another.
	var inner_left := Color(0.1, 0.85, 0.25, 1.0)
	var inner_right := Color(0.25, 0.3, 0.9, 1.0)
	var outer_bg := Color(0.6, 0.6, 0.1, 1.0)
	var vp_inner: SubViewport = ctx.make_viewport(Vector2i(22, 16))
	_add_rect(vp_inner, Vector2(0, 0), Vector2(11, 16), inner_left)
	_add_rect(vp_inner, Vector2(11, 0), Vector2(11, 16), inner_right)

	var vp_outer: SubViewport = ctx.make_viewport(Vector2i(40, 30))
	_add_rect(vp_outer, Vector2.ZERO, Vector2(40, 30), outer_bg)
	var tr := TextureRect.new()
	tr.texture = vp_inner.get_texture()
	tr.position = Vector2(9, 7)
	tr.size = Vector2(22, 16)
	tr.stretch_mode = TextureRect.STRETCH_SCALE
	tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_outer.add_child(tr)

	# Extra settle frames so inner renders and outer displays inner for >= 4 frames.
	var img_outer: Image = await ctx.read_viewport(vp_outer, ctx.SETTLE_FRAMES * 2)
	if ctx.expect_size("nested_vp_size", img_outer, Vector2i(40, 30)):
		ctx.expect_pixel_rgba("nested_vp_bg", img_outer, 2, 2, outer_bg)
		ctx.expect_pixel_rgba("nested_vp_inner_left", img_outer, 14, 15, inner_left)
		ctx.expect_pixel_rgba("nested_vp_inner_right", img_outer, 26, 15, inner_right)

	# 5. Resized at run time.
	var col_r1 := Color(0.6, 0.2, 0.8, 1.0)
	var col_r2 := Color(0.15, 0.9, 0.7, 1.0)
	var vp_resize: SubViewport = ctx.make_viewport(Vector2i(17, 13))
	var r1 := _add_rect(vp_resize, Vector2.ZERO, Vector2(17, 13), col_r1)
	var img_before: Image = await ctx.read_viewport(vp_resize)
	if ctx.expect_size("resize_before_size", img_before, Vector2i(17, 13)):
		ctx.expect_pixel_rgba("resize_before_color", img_before, 8, 6, col_r1)

	vp_resize.size = Vector2i(37, 27)
	r1.size = Vector2(37, 27)
	_add_rect(vp_resize, Vector2(20, 14), Vector2(17, 13), col_r2)
	var img_after: Image = await ctx.read_viewport(vp_resize)
	if ctx.expect_size("resize_after_size", img_after, Vector2i(37, 27)):
		ctx.expect_pixel_rgba("resize_after_old_area", img_after, 8, 6, col_r1)
		ctx.expect_pixel_rgba("resize_after_new_area", img_after, 30, 20, col_r2)

	# 6. use_hdr_2d preserves values > 1.0 in a float format.
	var vp_hdr: SubViewport = ctx.make_viewport(Vector2i(23, 17), {"use_hdr_2d": true})
	var hdr_rect := _add_rect(vp_hdr, Vector2.ZERO, Vector2(23, 17), Color.WHITE)
	var hdr_shader := Shader.new()
	hdr_shader.code = """
shader_type canvas_item;
void fragment() {
	COLOR = vec4(2.5, 0.5, 0.25, 1.0);
}
"""
	var hdr_mat := ShaderMaterial.new()
	hdr_mat.shader = hdr_shader
	hdr_rect.material = hdr_mat

	var img_hdr: Image = await ctx.read_viewport(vp_hdr)
	if ctx.expect_size("hdr_2d_size", img_hdr, Vector2i(23, 17)):
		ctx.expect_int("hdr_2d_format", img_hdr.get_format(), Image.FORMAT_RGBH)
		ctx.expect_pixel_rgb(
			"hdr_2d_value", img_hdr, 11, 8, Color(2.5, 0.5, 0.25, 1.0), ctx.TOL_HDR
		)
	return true


static func check_viewport_readback(ctx) -> bool:
	var sz := Vector2i(24, 16)
	var c0 := Color(0.85, 0.2, 0.15, 1.0)
	var c1 := Color(0.15, 0.8, 0.25, 1.0)
	var c2 := Color(0.2, 0.3, 0.9, 1.0)
	var c3 := Color(0.9, 0.85, 0.1, 1.0)

	var vp8: SubViewport = ctx.make_viewport(sz, {"use_hdr_2d": false})
	_add_rect(vp8, Vector2(0, 0), Vector2(12, 8), c0)
	_add_rect(vp8, Vector2(12, 0), Vector2(12, 8), c1)
	_add_rect(vp8, Vector2(0, 8), Vector2(12, 8), c2)
	_add_rect(vp8, Vector2(12, 8), Vector2(12, 8), c3)

	var hdr_c0 := Color(2.25, 0.5, 0.125, 1.0)
	var hdr_c1 := Color(0.25, 3.5, 1.75, 1.0)
	var vp_hdr: SubViewport = ctx.make_viewport(sz, {"use_hdr_2d": true})
	var sh := Shader.new()
	sh.code = """
shader_type canvas_item;
uniform vec4 fill_color;
void fragment() {
	COLOR = fill_color;
}
"""
	var hr0 := _add_rect(vp_hdr, Vector2(0, 0), Vector2(12, 16), Color.WHITE)
	var hm0 := ShaderMaterial.new()
	hm0.shader = sh
	hm0.set_shader_parameter("fill_color", Vector4(hdr_c0.r, hdr_c0.g, hdr_c0.b, hdr_c0.a))
	hr0.material = hm0

	var hr1 := _add_rect(vp_hdr, Vector2(12, 0), Vector2(12, 16), Color.WHITE)
	var hm1 := ShaderMaterial.new()
	hm1.shader = sh
	hm1.set_shader_parameter("fill_color", Vector4(hdr_c1.r, hdr_c1.g, hdr_c1.b, hdr_c1.a))
	hr1.material = hm1

	await ctx.wait_frames()

	for i in range(20):
		await RenderingServer.frame_post_draw
		var img8: Image = vp8.get_texture().get_image()
		if ctx.expect_size("read8_%d_size" % i, img8, sz):
			ctx.expect_int("read8_%d_fmt" % i, img8.get_format(), Image.FORMAT_RGB8)
			ctx.expect_pixel_rgb("read8_%d_q0" % i, img8, 4, 4, c0)
			ctx.expect_pixel_rgb("read8_%d_q1" % i, img8, 18, 4, c1)
			ctx.expect_pixel_rgb("read8_%d_q2" % i, img8, 4, 12, c2)
			ctx.expect_pixel_rgb("read8_%d_q3" % i, img8, 18, 12, c3)

		var imgh: Image = vp_hdr.get_texture().get_image()
		if ctx.expect_size("readhdr_%d_size" % i, imgh, sz):
			ctx.expect_int("readhdr_%d_fmt" % i, imgh.get_format(), Image.FORMAT_RGBH)
			ctx.expect_pixel_rgb("readhdr_%d_left" % i, imgh, 6, 8, hdr_c0, ctx.TOL_HDR)
			ctx.expect_pixel_rgb("readhdr_%d_right" % i, imgh, 18, 8, hdr_c1, ctx.TOL_HDR)
	return true


static func check_texture_updates(ctx) -> bool:
	# 1. ImageTexture.update and set_image with another size.
	var col_init := Color(0.8, 0.2, 0.3, 1.0)
	var col_upd := Color(0.2, 0.75, 0.4, 1.0)
	var col_left := Color(0.15, 0.35, 0.9, 1.0)
	var col_right := Color(0.95, 0.8, 0.1, 1.0)

	var vp_tex: SubViewport = ctx.make_viewport(Vector2i(32, 16))
	var img_tex := ImageTexture.create_from_image(
		ctx.make_solid_image(16, 16, Image.FORMAT_RGBA8, col_init)
	)
	var tr := TextureRect.new()
	tr.texture = img_tex
	tr.size = Vector2(32, 16)
	tr.stretch_mode = TextureRect.STRETCH_SCALE
	tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_tex.add_child(tr)

	var r_init: Image = await ctx.read_viewport(vp_tex)
	ctx.expect_pixel_rgba("image_texture_init", r_init, 16, 8, col_init)

	img_tex.update(ctx.make_solid_image(16, 16, Image.FORMAT_RGBA8, col_upd))
	var r_upd: Image = await ctx.read_viewport(vp_tex)
	ctx.expect_pixel_rgba("image_texture_update", r_upd, 16, 8, col_upd)

	# set_image with a different size (32x8 with two halves).
	var resized_img := Image.create(32, 8, false, Image.FORMAT_RGBA8)
	resized_img.fill_rect(Rect2i(0, 0, 16, 8), col_left)
	resized_img.fill_rect(Rect2i(16, 0, 16, 8), col_right)
	img_tex.set_image(resized_img)
	var r_set: Image = await ctx.read_viewport(vp_tex)
	ctx.expect_pixel_rgba("image_texture_set_image_left", r_set, 8, 8, col_left)
	ctx.expect_pixel_rgba("image_texture_set_image_right", r_set, 24, 8, col_right)

	# 2. RenderingServer.texture_2d_update directly on an ImageTexture RID.
	var col_rs := Color(0.7, 0.1, 0.85, 1.0)
	RenderingServer.texture_2d_update(
		img_tex.get_rid(), ctx.make_solid_image(32, 8, Image.FORMAT_RGBA8, col_rs), 0
	)
	var r_rs: Image = await ctx.read_viewport(vp_tex)
	ctx.expect_pixel_rgba("rs_texture_2d_update", r_rs, 16, 8, col_rs)

	# 3. Texture2DArray.update_layer.
	var arr_c0 := Color(0.9, 0.15, 0.15, 1.0)
	var arr_c1 := Color(0.15, 0.85, 0.2, 1.0)
	var arr_c2 := Color(0.2, 0.3, 0.9, 1.0)
	var arr_c1_new := Color(0.95, 0.75, 0.15, 1.0)

	var tex_arr := Texture2DArray.new()
	tex_arr.create_from_images([
		ctx.make_solid_image(8, 8, Image.FORMAT_RGBA8, arr_c0),
		ctx.make_solid_image(8, 8, Image.FORMAT_RGBA8, arr_c1),
		ctx.make_solid_image(8, 8, Image.FORMAT_RGBA8, arr_c2),
	])

	var vp_arr: SubViewport = ctx.make_viewport(Vector2i(36, 12))
	var arr_rect := _add_rect(vp_arr, Vector2.ZERO, Vector2(36, 12), Color.WHITE)
	var arr_shader := Shader.new()
	arr_shader.code = """
shader_type canvas_item;
uniform sampler2DArray tex_arr : filter_nearest;
void fragment() {
	float layer = floor(clamp(UV.x * 3.0, 0.0, 2.99));
	COLOR = texture(tex_arr, vec3(0.5, 0.5, layer));
}
"""
	var arr_mat := ShaderMaterial.new()
	arr_mat.shader = arr_shader
	arr_mat.set_shader_parameter("tex_arr", tex_arr)
	arr_rect.material = arr_mat

	var r_arr0: Image = await ctx.read_viewport(vp_arr)
	ctx.expect_pixel_rgba("tex2darray_init_l0", r_arr0, 6, 6, arr_c0)
	ctx.expect_pixel_rgba("tex2darray_init_l1", r_arr0, 18, 6, arr_c1)
	ctx.expect_pixel_rgba("tex2darray_init_l2", r_arr0, 30, 6, arr_c2)

	tex_arr.update_layer(ctx.make_solid_image(8, 8, Image.FORMAT_RGBA8, arr_c1_new), 1)
	var r_arr1: Image = await ctx.read_viewport(vp_arr)
	ctx.expect_pixel_rgba("tex2darray_upd_l0", r_arr1, 6, 6, arr_c0)
	ctx.expect_pixel_rgba("tex2darray_upd_l1", r_arr1, 18, 6, arr_c1_new)
	ctx.expect_pixel_rgba("tex2darray_upd_l2", r_arr1, 30, 6, arr_c2)

	# 4. ImageTexture3D.update.
	var d3_c0 := Color(0.8, 0.2, 0.2, 1.0)
	var d3_c1 := Color(0.2, 0.8, 0.2, 1.0)
	var d3_c2 := Color(0.2, 0.2, 0.8, 1.0)
	var d3_c3 := Color(0.8, 0.8, 0.2, 1.0)
	var d3_c2_new := Color(0.9, 0.2, 0.85, 1.0)

	var tex_3d := ImageTexture3D.new()
	tex_3d.create(
		Image.FORMAT_RGBA8,
		4,
		4,
		4,
		false,
		[
			ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c0),
			ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c1),
			ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c2),
			ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c3),
		]
	)

	var vp_3d: SubViewport = ctx.make_viewport(Vector2i(32, 8))
	var d3_rect := _add_rect(vp_3d, Vector2.ZERO, Vector2(32, 8), Color.WHITE)
	var d3_shader := Shader.new()
	d3_shader.code = """
shader_type canvas_item;
uniform sampler3D tex_3d : filter_nearest;
void fragment() {
	float slice = floor(clamp(UV.x * 4.0, 0.0, 3.99));
	COLOR = texture(tex_3d, vec3(0.5, 0.5, (slice + 0.5) / 4.0));
}
"""
	var d3_mat := ShaderMaterial.new()
	d3_mat.shader = d3_shader
	d3_mat.set_shader_parameter("tex_3d", tex_3d)
	d3_rect.material = d3_mat

	var r_3d0: Image = await ctx.read_viewport(vp_3d)
	ctx.expect_pixel_rgba("tex3d_init_s0", r_3d0, 4, 4, d3_c0)
	ctx.expect_pixel_rgba("tex3d_init_s1", r_3d0, 12, 4, d3_c1)
	ctx.expect_pixel_rgba("tex3d_init_s2", r_3d0, 20, 4, d3_c2)
	ctx.expect_pixel_rgba("tex3d_init_s3", r_3d0, 28, 4, d3_c3)

	tex_3d.update([
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c0),
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c1),
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c2_new),
		ctx.make_solid_image(4, 4, Image.FORMAT_RGBA8, d3_c3),
	])
	var r_3d1: Image = await ctx.read_viewport(vp_3d)
	ctx.expect_pixel_rgba("tex3d_upd_s0", r_3d1, 4, 4, d3_c0)
	ctx.expect_pixel_rgba("tex3d_upd_s1", r_3d1, 12, 4, d3_c1)
	ctx.expect_pixel_rgba("tex3d_upd_s2", r_3d1, 20, 4, d3_c2_new)
	ctx.expect_pixel_rgba("tex3d_upd_s3", r_3d1, 28, 4, d3_c3)

	# 5. All 17 Image formats rendered and updated in an HDR 2D viewport.
	# Use exact values representable cleanly in each format's bit depth.
	var format_cases: Array[Dictionary] = [
		{
			"name": "L8",
			"fmt": Image.FORMAT_L8,
			"c0": Color(102.0 / 255.0, 102.0 / 255.0, 102.0 / 255.0, 1.0),
			"c1": Color(204.0 / 255.0, 204.0 / 255.0, 204.0 / 255.0, 1.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "LA8",
			"fmt": Image.FORMAT_LA8,
			"c0": Color(85.0 / 255.0, 85.0 / 255.0, 85.0 / 255.0, 170.0 / 255.0),
			"c1": Color(187.0 / 255.0, 187.0 / 255.0, 187.0 / 255.0, 102.0 / 255.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "R8",
			"fmt": Image.FORMAT_R8,
			"c0": Color(120.0 / 255.0, 0.0, 0.0, 1.0),
			"c1": Color(210.0 / 255.0, 0.0, 0.0, 1.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "RG8",
			"fmt": Image.FORMAT_RG8,
			"c0": Color(80.0 / 255.0, 190.0 / 255.0, 0.0, 1.0),
			"c1": Color(220.0 / 255.0, 60.0 / 255.0, 0.0, 1.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "RGB8",
			"fmt": Image.FORMAT_RGB8,
			"c0": Color(60.0 / 255.0, 140.0 / 255.0, 220.0 / 255.0, 1.0),
			"c1": Color(210.0 / 255.0, 90.0 / 255.0, 40.0 / 255.0, 1.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "RGBA8",
			"fmt": Image.FORMAT_RGBA8,
			"c0": Color(50.0 / 255.0, 130.0 / 255.0, 210.0 / 255.0, 180.0 / 255.0),
			"c1": Color(200.0 / 255.0, 70.0 / 255.0, 110.0 / 255.0, 240.0 / 255.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "RGBA4444",
			"fmt": Image.FORMAT_RGBA4444,
			"c0": Color(3.5 / 15.0, 9.5 / 15.0, 12.5 / 15.0, 6.5 / 15.0),
			"c1": Color(14.5 / 15.0, 4.5 / 15.0, 7.5 / 15.0, 11.5 / 15.0),
			"exp0": Color(3.0 / 15.0, 9.0 / 15.0, 12.0 / 15.0, 6.0 / 15.0),
			"exp1": Color(14.0 / 15.0, 4.0 / 15.0, 7.0 / 15.0, 11.0 / 15.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "RGB565",
			"fmt": Image.FORMAT_RGB565,
			"c0": Color(8.5 / 31.0, 40.5 / 63.0, 24.5 / 31.0, 1.0),
			"c1": Color(26.5 / 31.0, 16.5 / 63.0, 6.5 / 31.0, 1.0),
			"exp0": Color(8.0 / 31.0, 40.0 / 63.0, 24.0 / 31.0, 1.0),
			"exp1": Color(26.0 / 31.0, 16.0 / 63.0, 6.0 / 31.0, 1.0),
			"tol": ctx.TOL_8BIT,
		},
		{
			"name": "RF",
			"fmt": Image.FORMAT_RF,
			"c0": Color(1.75, 0.0, 0.0, 1.0),
			"c1": Color(0.375, 0.0, 0.0, 1.0),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RGF",
			"fmt": Image.FORMAT_RGF,
			"c0": Color(1.5, 0.625, 0.0, 1.0),
			"c1": Color(0.25, 2.25, 0.0, 1.0),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RGBF",
			"fmt": Image.FORMAT_RGBF,
			"c0": Color(0.25, 1.5, 2.75, 1.0),
			"c1": Color(2.5, 0.75, 0.125, 1.0),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RGBAF",
			"fmt": Image.FORMAT_RGBAF,
			"c0": Color(0.5, 1.25, 2.5, 0.75),
			"c1": Color(3.0, 0.25, 0.875, 0.5),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RH",
			"fmt": Image.FORMAT_RH,
			"c0": Color(2.25, 0.0, 0.0, 1.0),
			"c1": Color(0.625, 0.0, 0.0, 1.0),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RGH",
			"fmt": Image.FORMAT_RGH,
			"c0": Color(0.75, 1.875, 0.0, 1.0),
			"c1": Color(2.5, 0.375, 0.0, 1.0),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RGBH",
			"fmt": Image.FORMAT_RGBH,
			"c0": Color(1.25, 0.5, 2.0, 1.0),
			"c1": Color(0.375, 2.75, 0.875, 1.0),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RGBAH",
			"fmt": Image.FORMAT_RGBAH,
			"c0": Color(1.5, 0.75, 0.25, 0.625),
			"c1": Color(0.5, 2.25, 1.75, 0.875),
			"tol": ctx.TOL_HDR,
		},
		{
			"name": "RGBE9995",
			"fmt": Image.FORMAT_RGBE9995,
			"c0": Color(2.0, 0.5, 0.25, 1.0),
			"c1": Color(0.5, 3.0, 1.0, 1.0),
			"tol": 0.02,
		},
	]

	var tile := 8
	var vp_fmt: SubViewport = ctx.make_viewport(
		Vector2i(format_cases.size() * tile, tile),
		{"use_hdr_2d": true, "transparent_bg": true}
	)
	var raw_shader := Shader.new()
	raw_shader.code = """
shader_type canvas_item;
render_mode blend_disabled;
uniform sampler2D src_tex : filter_nearest;
void fragment() {
	COLOR = texture(src_tex, UV);
}
"""
	var fmt_textures: Array[ImageTexture] = []
	for i in range(format_cases.size()):
		var fc: Dictionary = format_cases[i]
		var img: Image = ctx.make_solid_image(4, 4, fc["fmt"], fc["c0"])
		var itex := ImageTexture.create_from_image(img)
		fmt_textures.append(itex)
		var rect := _add_rect(vp_fmt, Vector2(i * tile, 0), Vector2(tile, tile), Color.WHITE)
		var mat := ShaderMaterial.new()
		mat.shader = raw_shader
		mat.set_shader_parameter("src_tex", itex)
		rect.material = mat

	var r_fmt0: Image = await ctx.read_viewport(vp_fmt)
	for i in range(format_cases.size()):
		var fc: Dictionary = format_cases[i]
		ctx.expect_pixel_rgba(
			"fmt_%s_init" % fc["name"], r_fmt0, i * tile + 4, 4, fc.get("exp0", fc["c0"]), fc["tol"]
		)

	# Update every format texture and verify the new value shows up.
	for i in range(format_cases.size()):
		var fc: Dictionary = format_cases[i]
		fmt_textures[i].update(ctx.make_solid_image(4, 4, fc["fmt"], fc["c1"]))

	var r_fmt1: Image = await ctx.read_viewport(vp_fmt)
	for i in range(format_cases.size()):
		var fc: Dictionary = format_cases[i]
		ctx.expect_pixel_rgba(
			"fmt_%s_upd" % fc["name"], r_fmt1, i * tile + 4, 4, fc.get("exp1", fc["c1"]), fc["tol"]
		)
	return true
