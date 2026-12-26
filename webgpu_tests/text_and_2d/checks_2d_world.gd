extends RefCounted
## 2D world and batch checks: TileMapLayer, CanvasLayer/Camera2D/Parallax2D/
## CanvasModulate/visibility_layer, BackBufferCopy (rect, viewport, chained,
## textureLod mip blur), SubViewportContainer/size_2d_override/canvas_transform/
## snap_2d_transforms_to_pixel, and 3000-item multi-texture/material batching.

const BACK_BUFFER_MIP_MEAN_TOL := 0.14


static func check_tile_map(ctx) -> bool:
	# 1. TileSet made in code: flips, transpose, modulated alternative tile, runtime cell change.
	var c_tl := Color(0.95, 0.15, 0.15, 1.0)
	var c_tr := Color(0.15, 0.9, 0.2, 1.0)
	var c_bl := Color(0.15, 0.25, 0.95, 1.0)
	var c_br := Color(0.95, 0.85, 0.1, 1.0)
	var atlas_img := Image.create(32, 16, false, Image.FORMAT_RGBA8)
	atlas_img.fill_rect(Rect2i(0, 0, 8, 8), c_tl)
	atlas_img.fill_rect(Rect2i(8, 0, 8, 8), c_tr)
	atlas_img.fill_rect(Rect2i(0, 8, 8, 8), c_bl)
	atlas_img.fill_rect(Rect2i(8, 8, 8, 8), c_br)
	atlas_img.fill_rect(Rect2i(16, 0, 16, 16), Color.WHITE)

	var ts := TileSet.new()
	ts.tile_size = Vector2i(16, 16)
	var src := TileSetAtlasSource.new()
	src.texture = ImageTexture.create_from_image(atlas_img)
	src.texture_region_size = Vector2i(16, 16)
	src.use_texture_padding = false
	src.create_tile(Vector2i(0, 0))
	src.create_tile(Vector2i(1, 0))
	var alt_mod := src.create_alternative_tile(Vector2i(1, 0))
	var col_mod := Color(0.8, 0.25, 0.65, 1.0)
	src.get_tile_data(Vector2i(1, 0), alt_mod).modulate = col_mod
	var src_id := ts.add_source(src)

	var vp1: SubViewport = ctx.make_viewport(Vector2i(96, 16))
	ctx.add_rect(vp1, Vector2.ZERO, Vector2(96, 16), Color.BLACK)
	var tml := TileMapLayer.new()
	tml.tile_set = ts
	tml.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	tml.set_cell(Vector2i(0, 0), src_id, Vector2i(0, 0), 0)
	tml.set_cell(Vector2i(1, 0), src_id, Vector2i(0, 0), TileSetAtlasSource.TRANSFORM_FLIP_H)
	tml.set_cell(Vector2i(2, 0), src_id, Vector2i(0, 0), TileSetAtlasSource.TRANSFORM_FLIP_V)
	tml.set_cell(Vector2i(3, 0), src_id, Vector2i(0, 0), TileSetAtlasSource.TRANSFORM_TRANSPOSE)
	tml.set_cell(Vector2i(4, 0), src_id, Vector2i(1, 0), alt_mod)
	vp1.add_child(tml)

	var img1: Image = await ctx.read_viewport(vp1)
	# Cell (0, 0): normal.
	ctx.expect_pixel_rgb("tile_normal_tl", img1, 4, 4, c_tl)
	ctx.expect_pixel_rgb("tile_normal_tr", img1, 12, 4, c_tr)
	ctx.expect_pixel_rgb("tile_normal_bl", img1, 4, 12, c_bl)
	ctx.expect_pixel_rgb("tile_normal_br", img1, 12, 12, c_br)
	# Cell (1, 0): flip H.
	ctx.expect_pixel_rgb("tile_fliph_tl", img1, 20, 4, c_tr)
	ctx.expect_pixel_rgb("tile_fliph_tr", img1, 28, 4, c_tl)
	ctx.expect_pixel_rgb("tile_fliph_bl", img1, 20, 12, c_br)
	# Cell (2, 0): flip V.
	ctx.expect_pixel_rgb("tile_flipv_tl", img1, 36, 4, c_bl)
	ctx.expect_pixel_rgb("tile_flipv_bl", img1, 36, 12, c_tl)
	ctx.expect_pixel_rgb("tile_flipv_br", img1, 44, 12, c_tr)
	# Cell (3, 0): transpose (swaps TR and BL).
	ctx.expect_pixel_rgb("tile_trans_tl", img1, 52, 4, c_tl)
	ctx.expect_pixel_rgb("tile_trans_tr", img1, 60, 4, c_bl)
	ctx.expect_pixel_rgb("tile_trans_bl", img1, 52, 12, c_tr)
	# Cell (4, 0): modulated tile; cell (5, 0): empty.
	ctx.expect_pixel_rgb("tile_modulated", img1, 72, 8, col_mod)
	ctx.expect_pixel_rgb("tile_before_runtime_empty", img1, 88, 8, Color.BLACK)

	# Runtime cell update: add cell (5, 0) and erase cell (4, 0).
	tml.set_cell(Vector2i(5, 0), src_id, Vector2i(1, 0), 0)
	tml.erase_cell(Vector2i(4, 0))
	var img1_rt: Image = await ctx.read_viewport(vp1)
	ctx.expect_pixel_rgb("tile_runtime_added", img1_rt, 88, 8, Color.WHITE)
	ctx.expect_pixel_rgb("tile_runtime_erased", img1_rt, 72, 8, Color.BLACK)

	# 2. 64x64 tiles with a Camera2D offset.
	var palette: Array[Color] = [
		Color(0.9, 0.2, 0.2, 1.0),
		Color(0.2, 0.85, 0.25, 1.0),
		Color(0.2, 0.3, 0.95, 1.0),
		Color(0.95, 0.8, 0.15, 1.0),
	]
	var pal_img := Image.create(32, 8, false, Image.FORMAT_RGBA8)
	for i in range(4):
		pal_img.fill_rect(Rect2i(i * 8, 0, 8, 8), palette[i])
	var ts_big := TileSet.new()
	ts_big.tile_size = Vector2i(8, 8)
	var src_big := TileSetAtlasSource.new()
	src_big.texture = ImageTexture.create_from_image(pal_img)
	src_big.texture_region_size = Vector2i(8, 8)
	src_big.use_texture_padding = false
	for i in range(4):
		src_big.create_tile(Vector2i(i, 0))
	var big_sid := ts_big.add_source(src_big)

	var vp2: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var tml_big := TileMapLayer.new()
	tml_big.tile_set = ts_big
	tml_big.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	for ty in range(64):
		for tx in range(64):
			var idx := (tx * 3 + ty * 5) % 4
			tml_big.set_cell(Vector2i(tx, ty), big_sid, Vector2i(idx, 0), 0)
	vp2.add_child(tml_big)

	var cam := Camera2D.new()
	cam.anchor_mode = Camera2D.ANCHOR_MODE_FIXED_TOP_LEFT
	cam.position = Vector2(30 * 8, 40 * 8)
	cam.enabled = true
	vp2.add_child(cam)

	var img2: Image = await ctx.read_viewport(vp2)
	var probes: Array[Vector2i] = [
		Vector2i(0, 0), Vector2i(7, 0), Vector2i(3, 4), Vector2i(7, 7)
	]
	for p in probes:
		var tx := 30 + p.x
		var ty := 40 + p.y
		var exp: Color = palette[(tx * 3 + ty * 5) % 4]
		ctx.expect_pixel_rgb(
			"tile_64x64_offset_%d_%d" % [p.x, p.y], img2, p.x * 8 + 4, p.y * 8 + 4, exp
		)

	# 3. y-sort on TileMapLayer with child Node2Ds above and below the tile's Y.
	var vp3: SubViewport = ctx.make_viewport(Vector2i(80, 48))
	ctx.add_rect(vp3, Vector2.ZERO, Vector2(80, 48), Color.BLACK)
	var col_tile := Color(0.95, 0.25, 0.2, 1.0)
	var col_behind := Color(0.2, 0.3, 0.95, 1.0)
	var col_front := Color(0.15, 0.9, 0.85, 1.0)

	var ts_y := TileSet.new()
	ts_y.tile_size = Vector2i(16, 16)
	var src_y := TileSetAtlasSource.new()
	src_y.texture = ImageTexture.create_from_image(
		ctx.make_solid_image(16, 16, Image.FORMAT_RGBA8, col_tile)
	)
	src_y.texture_region_size = Vector2i(16, 16)
	src_y.use_texture_padding = false
	src_y.create_tile(Vector2i(0, 0))
	var y_sid := ts_y.add_source(src_y)

	var tml_y := TileMapLayer.new()
	tml_y.tile_set = ts_y
	tml_y.y_sort_enabled = true
	tml_y.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	# Cells (1, 1) and (3, 1) occupy y=16..32, with cell center / y-sort origin at y=24.
	tml_y.set_cell(Vector2i(1, 1), y_sid, Vector2i(0, 0), 0)
	tml_y.set_cell(Vector2i(3, 1), y_sid, Vector2i(0, 0), 0)
	vp3.add_child(tml_y)

	# Child 1 at y=18 (< 24) overlaps cell (1, 1): tile must draw in front of child.
	var child_behind := Node2D.new()
	child_behind.position = Vector2(24, 18)
	tml_y.add_child(child_behind)
	ctx.add_rect(child_behind, Vector2(-8, -4), Vector2(16, 16), col_behind)

	# Child 2 at y=30 (> 24) overlaps cell (3, 1): child must draw in front of tile.
	var child_front := Node2D.new()
	child_front.position = Vector2(56, 30)
	tml_y.add_child(child_front)
	ctx.add_rect(child_front, Vector2(-8, -12), Vector2(16, 16), col_front)

	var img3: Image = await ctx.read_viewport(vp3)
	ctx.expect_pixel_rgb("tile_ysort_tile_over_behind_child", img3, 24, 24, col_tile)
	ctx.expect_pixel_rgb("tile_ysort_front_child_over_tile", img3, 56, 24, col_front)
	return true


static func check_canvas_layers_and_cameras(ctx) -> bool:
	# 1. Camera2D zoom + rotation, and CanvasLayer offset/scale vs follow_viewport_enabled.
	var vp1: SubViewport = ctx.make_viewport(Vector2i(128, 64))
	# Background on layer -10 so it covers the whole viewport independent of Camera2D.
	var bg_layer := CanvasLayer.new()
	bg_layer.layer = -10
	vp1.add_child(bg_layer)
	ctx.add_rect(bg_layer, Vector2.ZERO, Vector2(128, 64), Color.BLACK)

	var col_center := Color(0.95, 0.2, 0.2, 1.0)
	var col_right := Color(0.2, 0.9, 0.25, 1.0)
	var col_hud := Color(0.2, 0.35, 0.95, 1.0)
	var col_follow := Color(0.95, 0.85, 0.1, 1.0)

	# World rect 1 centered at (8, 8) size 8x8 -> at zoom 2x fills 16x16 at screen center (64, 32).
	ctx.add_rect(vp1, Vector2(4, 4), Vector2(8, 8), col_center)
	# World rect 2 centered at (18, 8) (delta +10, 0 from camera) -> rotated -90 deg * zoom 2 => (64, 12).
	ctx.add_rect(vp1, Vector2(14, 4), Vector2(8, 8), col_right)

	var cam := Camera2D.new()
	cam.position = Vector2(8, 8)
	cam.zoom = Vector2(2.0, 2.0)
	cam.ignore_rotation = false
	cam.rotation = PI * 0.5
	cam.enabled = true
	vp1.add_child(cam)

	# HUD CanvasLayer (follow_viewport_enabled = false) with offset (8, 8) and scale (2, 2).
	var hud_layer := CanvasLayer.new()
	hud_layer.layer = 1
	hud_layer.follow_viewport_enabled = false
	hud_layer.offset = Vector2(8, 8)
	hud_layer.scale = Vector2(2.0, 2.0)
	vp1.add_child(hud_layer)
	ctx.add_rect(hud_layer, Vector2(0, 0), Vector2(8, 8), col_hud)

	# World-following CanvasLayer (follow_viewport_enabled = true):
	# rect centered at (8, 18) (delta 0, +10 from camera) -> rotated -90 deg * zoom 2 => (84, 32).
	var follow_layer := CanvasLayer.new()
	follow_layer.layer = 2
	follow_layer.follow_viewport_enabled = true
	follow_layer.follow_viewport_scale = 1.0
	vp1.add_child(follow_layer)
	ctx.add_rect(follow_layer, Vector2(4, 14), Vector2(8, 8), col_follow)

	var img1: Image = await ctx.read_viewport(vp1)
	# Camera2D zoom 2x: center rect spans (56..72, 24..40).
	ctx.expect_pixel_rgb("cam_zoom_center", img1, 64, 32, col_center)
	ctx.expect_pixel_rgb("cam_zoom_expanded", img1, 70, 32, col_center)
	# Camera2D rotation +90 deg maps world +X to screen -Y (upward).
	ctx.expect_pixel_rgb("cam_rot_world_plus_x_up", img1, 64, 12, col_right)
	ctx.expect_pixel_rgb("cam_rot_old_right_empty", img1, 108, 32, Color.BLACK)
	# CanvasLayer offset + scale stays in screen space (8..24, 8..24).
	ctx.expect_pixel_rgb("canvas_layer_hud_inside", img1, 16, 16, col_hud)
	ctx.expect_pixel_rgb("canvas_layer_hud_scaled_far", img1, 22, 22, col_hud)
	ctx.expect_pixel_rgb("canvas_layer_hud_outside", img1, 28, 16, Color.BLACK)
	# CanvasLayer follow_viewport_enabled follows camera zoom+rotation: world +Y maps to screen +X.
	ctx.expect_pixel_rgb("canvas_layer_follow_vp", img1, 84, 32, col_follow)

	# 2. Parallax2D repeat.
	var vp2: SubViewport = ctx.make_viewport(Vector2i(128, 32))
	ctx.add_rect(vp2, Vector2.ZERO, Vector2(128, 32), Color.BLACK)
	var col_par := Color(0.9, 0.2, 0.8, 1.0)
	var par := Parallax2D.new()
	par.ignore_camera_scroll = true
	par.scroll_offset = Vector2(8, 0)
	par.repeat_size = Vector2(32, 0)
	par.repeat_times = 5
	vp2.add_child(par)
	var sp_par := Sprite2D.new()
	sp_par.texture = ImageTexture.create_from_image(
		ctx.make_solid_image(8, 16, Image.FORMAT_RGBA8, col_par)
	)
	sp_par.centered = false
	sp_par.position = Vector2(64, 8)
	sp_par.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	par.add_child(sp_par)

	var img2: Image = await ctx.read_viewport(vp2)
	for rep in range(4):
		var bar_x := 8 + rep * 32 + 4
		ctx.expect_pixel_rgb("parallax_repeat_bar_%d" % rep, img2, bar_x, 16, col_par)
		ctx.expect_pixel_rgb("parallax_repeat_gap_%d" % rep, img2, bar_x + 16, 16, Color.BLACK)

	# 3. CanvasModulate + visibility_layer against Viewport.canvas_cull_mask.
	var vp3: SubViewport = ctx.make_viewport(Vector2i(64, 32), {"canvas_cull_mask": 1})
	ctx.add_rect(vp3, Vector2.ZERO, Vector2(64, 32), Color.BLACK)
	var cm := CanvasModulate.new()
	cm.color = Color(0.5, 0.25, 1.0, 1.0)
	vp3.add_child(cm)

	var vis_on: ColorRect = ctx.add_rect(vp3, Vector2(4, 4), Vector2(20, 24), Color.WHITE)
	vis_on.visibility_layer = 1
	var vis_off: ColorRect = ctx.add_rect(vp3, Vector2(36, 4), Vector2(20, 24), Color(1.0, 1.0, 0.0, 1.0))
	vis_off.visibility_layer = 2

	var img3: Image = await ctx.read_viewport(vp3)
	ctx.expect_pixel_rgb("canvas_modulate_and_vis_layer_on", img3, 14, 16, Color(0.5, 0.25, 1.0))
	ctx.expect_pixel_rgb("vis_layer_culled_by_mask", img3, 46, 16, Color.BLACK)
	return true


static func check_back_buffer(ctx) -> bool:
	# Shared parameterized screen-reading shader to keep shader count minimal.
	var screen_shader_code := """
shader_type canvas_item;
render_mode unshaded;
uniform sampler2D screen_tex : hint_screen_texture, filter_linear_mipmap;
uniform vec3 add_col = vec3(0.0);
uniform bool swap_rb = false;
uniform float lod_level = 0.0;
void fragment() {
	vec4 c = textureLod(screen_tex, SCREEN_UV, lod_level);
	vec3 rgb = c.rgb + add_col;
	if (swap_rb) {
		rgb = vec3(rgb.b, rgb.g, rgb.r);
	}
	COLOR = vec4(rgb, 1.0);
}
"""
	var sh := Shader.new()
	sh.code = screen_shader_code

	# 1. BackBufferCopy in COPY_MODE_RECT (left half only).
	var vp_rect: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	var left_rect: ColorRect = ctx.add_rect(vp_rect, Vector2(0, 0), Vector2(32, 32), Color(0.85, 0.2, 0.15, 1.0))
	var right_rect: ColorRect = ctx.add_rect(vp_rect, Vector2(32, 0), Vector2(32, 32), Color(0.15, 0.85, 0.25, 1.0))

	var bbc_rect := BackBufferCopy.new()
	bbc_rect.copy_mode = BackBufferCopy.COPY_MODE_RECT
	bbc_rect.rect = Rect2(0, 0, 32, 32)
	vp_rect.add_child(bbc_rect)

	var mat_swap := ShaderMaterial.new()
	mat_swap.shader = sh
	mat_swap.set_shader_parameter("swap_rb", true)
	var ov_rect: ColorRect = ctx.add_rect(vp_rect, Vector2(0, 0), Vector2(32, 32), Color.WHITE)
	ov_rect.material = mat_swap

	var img_rect: Image = await ctx.read_viewport(vp_rect)
	ctx.expect_pixel_rgb("bbc_rect_left_swapped", img_rect, 16, 16, Color(0.15, 0.2, 0.85))
	ctx.expect_pixel_rgb("bbc_rect_right_untouched", img_rect, 48, 16, Color(0.15, 0.85, 0.25))

	# The copy leaves the back buffer alone outside the rectangle: after a full copy, a new
	# colour on the right only reaches the screen, and the overlay still reads the old one.
	bbc_rect.copy_mode = BackBufferCopy.COPY_MODE_VIEWPORT
	ov_rect.size = Vector2(64, 32)
	var img_full: Image = await ctx.read_viewport(vp_rect)
	ctx.expect_pixel_rgb("bbc_full_right_swapped", img_full, 48, 16, Color(0.25, 0.85, 0.15))
	bbc_rect.copy_mode = BackBufferCopy.COPY_MODE_RECT
	left_rect.color = Color(0.2, 0.6, 0.9, 1.0)
	right_rect.color = Color(0.9, 0.1, 0.6, 1.0)
	var img_part: Image = await ctx.read_viewport(vp_rect)
	ctx.expect_pixel_rgb("bbc_rect_inside_updated", img_part, 16, 16, Color(0.9, 0.6, 0.2))
	ctx.expect_pixel_rgb("bbc_rect_outside_kept", img_part, 48, 16, Color(0.25, 0.85, 0.15))

	# 2. Two BackBufferCopy (COPY_MODE_VIEWPORT) passes one after the other.
	var vp_chain: SubViewport = ctx.make_viewport(Vector2i(64, 32))
	ctx.add_rect(vp_chain, Vector2.ZERO, Vector2(64, 32), Color(0.8, 0.2, 0.1, 1.0))

	var bbc1 := BackBufferCopy.new()
	bbc1.copy_mode = BackBufferCopy.COPY_MODE_VIEWPORT
	vp_chain.add_child(bbc1)

	var mat_add := ShaderMaterial.new()
	mat_add.shader = sh
	mat_add.set_shader_parameter("add_col", Vector3(0.0, 0.45, 0.0))
	mat_add.set_shader_parameter("swap_rb", false)
	var pass1: ColorRect = ctx.add_rect(vp_chain, Vector2.ZERO, Vector2(64, 32), Color.WHITE)
	pass1.material = mat_add

	var bbc2 := BackBufferCopy.new()
	bbc2.copy_mode = BackBufferCopy.COPY_MODE_VIEWPORT
	vp_chain.add_child(bbc2)

	var pass2: ColorRect = ctx.add_rect(vp_chain, Vector2.ZERO, Vector2(64, 32), Color.WHITE)
	pass2.material = mat_swap

	var img_chain: Image = await ctx.read_viewport(vp_chain)
	# (0.8, 0.2, 0.1) + (0, 0.45, 0) = (0.8, 0.65, 0.1) -> swap RB => (0.1, 0.65, 0.8).
	ctx.expect_pixel_rgb("bbc_two_copies_chained", img_chain, 32, 16, Color(0.1, 0.65, 0.8), 0.015)

	# 3. Full copy followed by textureLod mipmap read over a high-contrast checkerboard:
	# blurred towards the mean colour (0.5, 0.0, 0.5).
	var vp_mip: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	var chk_img := Image.create(64, 64, false, Image.FORMAT_RGBA8)
	for y in range(64):
		for x in range(64):
			var even := (((x / 4) + (y / 4)) % 2) == 0
			chk_img.set_pixel(x, y, Color(1.0, 0.0, 0.0, 1.0) if even else Color(0.0, 0.0, 1.0, 1.0))
	var sp_chk := Sprite2D.new()
	sp_chk.texture = ImageTexture.create_from_image(chk_img)
	sp_chk.centered = false
	sp_chk.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	vp_mip.add_child(sp_chk)

	var bbc_mip := BackBufferCopy.new()
	bbc_mip.copy_mode = BackBufferCopy.COPY_MODE_VIEWPORT
	vp_mip.add_child(bbc_mip)

	var mat_mip := ShaderMaterial.new()
	mat_mip.shader = sh
	mat_mip.set_shader_parameter("lod_level", 4.0)
	var ov_mip: ColorRect = ctx.add_rect(vp_mip, Vector2.ZERO, Vector2(64, 64), Color.WHITE)
	ov_mip.material = mat_mip

	var img_mip: Image = await ctx.read_viewport(vp_mip)
	ctx.expect_pixel_rgb(
		"bbc_mip_blurred_center", img_mip, 32, 32, Color(0.5, 0.0, 0.5), BACK_BUFFER_MIP_MEAN_TOL
	)
	ctx.expect_pixel_rgb(
		"bbc_mip_blurred_offcenter", img_mip, 20, 44, Color(0.5, 0.0, 0.5), BACK_BUFFER_MIP_MEAN_TOL
	)
	return true


static func check_viewport_containers(ctx) -> bool:
	# 1. SubViewportContainer with stretch = true and stretch_shrink = 2.
	var outer_vp: SubViewport = ctx.make_viewport(Vector2i(64, 64))
	ctx.add_rect(outer_vp, Vector2.ZERO, Vector2(64, 64), Color.BLACK)

	var svc := SubViewportContainer.new()
	svc.position = Vector2.ZERO
	svc.size = Vector2(64, 64)
	svc.stretch = true
	svc.stretch_shrink = 2
	svc.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	outer_vp.add_child(svc)

	var inner_vp: SubViewport = ctx.make_viewport(Vector2i(4, 4), {"parent": svc})
	var col_tl := Color(0.95, 0.2, 0.2, 1.0)
	var col_br := Color(0.2, 0.9, 0.3, 1.0)
	ctx.add_rect(inner_vp, Vector2.ZERO, Vector2(32, 32), Color.BLACK)
	ctx.add_rect(inner_vp, Vector2(0, 0), Vector2(16, 16), col_tl)
	ctx.add_rect(inner_vp, Vector2(16, 16), Vector2(16, 16), col_br)

	var img_svc: Image = await ctx.read_viewport(outer_vp, 7)
	ctx.expect_true(
		"svc_shrink2_inner_size",
		inner_vp.size == Vector2i(32, 32),
		str(inner_vp.size),
		str(Vector2i(32, 32))
	)
	ctx.expect_pixel_rgb("svc_shrink2_tl", img_svc, 16, 16, col_tl)
	ctx.expect_pixel_rgb("svc_shrink2_tl_edge", img_svc, 28, 28, col_tl)
	ctx.expect_pixel_rgb("svc_shrink2_tr_bg", img_svc, 48, 16, Color.BLACK)
	ctx.expect_pixel_rgb("svc_shrink2_br", img_svc, 48, 48, col_br)

	# 2. Viewport size_2d_override with size_2d_override_stretch = true.
	var vp_ovr: SubViewport = ctx.make_viewport(
		Vector2i(64, 64),
		{"size_2d_override": Vector2i(32, 32), "size_2d_override_stretch": true}
	)
	var col_ovr := Color(0.15, 0.85, 0.95, 1.0)
	ctx.add_rect(vp_ovr, Vector2.ZERO, Vector2(32, 32), Color.BLACK)
	ctx.add_rect(vp_ovr, Vector2(0, 0), Vector2(16, 16), col_ovr)

	var img_ovr: Image = await ctx.read_viewport(vp_ovr)
	ctx.expect_pixel_rgb("size_2d_override_stretched_in", img_ovr, 26, 26, col_ovr)
	ctx.expect_pixel_rgb("size_2d_override_stretched_out", img_ovr, 40, 40, Color.BLACK)

	# 3. Viewport.canvas_transform.
	var vp_xf: SubViewport = ctx.make_viewport(
		Vector2i(64, 32),
		{"canvas_transform": Transform2D(0.0, Vector2(20, 8))}
	)
	var col_xf := Color(0.95, 0.85, 0.1, 1.0)
	ctx.add_rect(vp_xf, Vector2(-32, -32), Vector2(128, 96), Color.BLACK)
	ctx.add_rect(vp_xf, Vector2(0, 0), Vector2(16, 16), col_xf)

	var img_xf: Image = await ctx.read_viewport(vp_xf)
	ctx.expect_pixel_rgb("canvas_transform_origin_empty", img_xf, 8, 8, Color.BLACK)
	ctx.expect_pixel_rgb("canvas_transform_shifted", img_xf, 28, 16, col_xf)

	# 4. snap_2d_transforms_to_pixel: linear-filtered 4x4 (2px black, 2px white) sprite
	# at fractional x=8.5 blends to ~0.5 grey when unsnapped, stays crisp 0/1 when snapped.
	var bw_img := Image.create(4, 4, false, Image.FORMAT_RGBA8)
	bw_img.fill_rect(Rect2i(0, 0, 2, 4), Color.BLACK)
	bw_img.fill_rect(Rect2i(2, 0, 2, 4), Color.WHITE)
	var bw_tex := ImageTexture.create_from_image(bw_img)

	var vp_nosnap: SubViewport = ctx.make_viewport(
		Vector2i(32, 16), {"snap_2d_transforms_to_pixel": false}
	)
	ctx.add_rect(vp_nosnap, Vector2.ZERO, Vector2(32, 16), Color.BLACK)
	var sp_ns := Sprite2D.new()
	sp_ns.texture = bw_tex
	sp_ns.centered = false
	sp_ns.position = Vector2(8.5, 4.0)
	sp_ns.texture_filter = CanvasItem.TEXTURE_FILTER_LINEAR
	vp_nosnap.add_child(sp_ns)

	var vp_snap: SubViewport = ctx.make_viewport(
		Vector2i(32, 16), {"snap_2d_transforms_to_pixel": true}
	)
	ctx.add_rect(vp_snap, Vector2.ZERO, Vector2(32, 16), Color.BLACK)
	var sp_sn := Sprite2D.new()
	sp_sn.texture = bw_tex
	sp_sn.centered = false
	sp_sn.position = Vector2(8.5, 4.0)
	sp_sn.texture_filter = CanvasItem.TEXTURE_FILTER_LINEAR
	vp_snap.add_child(sp_sn)

	var img_ns: Image = await ctx.read_viewport(vp_nosnap)
	var img_sn: Image = await ctx.read_viewport(vp_snap, 1)

	var ns_mid := 0
	var sn_mid := 0
	var sn_white := 0
	for x in range(6, 16):
		var cn := img_ns.get_pixel(x, 6).r
		if cn > 0.2 and cn < 0.8:
			ns_mid += 1
		var cs := img_sn.get_pixel(x, 6).r
		if cs > 0.2 and cs < 0.8:
			sn_mid += 1
		if cs > 0.9:
			sn_white += 1
	ctx.expect_true("snap_off_has_subpixel_blend", ns_mid >= 1, str(ns_mid), ">= 1")
	ctx.expect_int("snap_on_no_subpixel_blend", sn_mid, 0)
	ctx.expect_true("snap_on_sprite_visible", sn_white >= 2, str(sn_white), ">= 2")
	return true


static func check_many_batches(ctx) -> bool:
	# 3000 items with 8 textures, 3 materials, and 2 blend modes (MIX and ADD) in a known order
	# over a 16x16 grid of 8x8 cells (256 cells). Every cell is checked against the exact colour
	# simulated from all items drawn there in order.
	var cols := 16
	var rows := 16
	var cell_sz := 8
	var num_cells := cols * rows
	var vp: SubViewport = ctx.make_viewport(Vector2i(cols * cell_sz, rows * cell_sz))
	ctx.add_rect(vp, Vector2.ZERO, Vector2(cols * cell_sz, rows * cell_sz), Color.BLACK)

	var tex_cols: Array[Color] = [
		Color(0.80, 0.16, 0.12, 1.0),
		Color(0.16, 0.76, 0.20, 1.0),
		Color(0.12, 0.24, 0.84, 1.0),
		Color(0.84, 0.72, 0.12, 1.0),
		Color(0.80, 0.20, 0.76, 1.0),
		Color(0.16, 0.76, 0.80, 1.0),
		Color(0.88, 0.44, 0.12, 1.0),
		Color(0.48, 0.24, 0.84, 1.0),
	]
	var textures: Array[ImageTexture] = []
	for c in tex_cols:
		textures.append(
			ImageTexture.create_from_image(ctx.make_solid_image(cell_sz, cell_sz, Image.FORMAT_RGBA8, c))
		)

	var mat_mix := CanvasItemMaterial.new()
	mat_mix.blend_mode = CanvasItemMaterial.BLEND_MODE_MIX
	mat_mix.light_mode = CanvasItemMaterial.LIGHT_MODE_UNSHADED

	var mat_add := CanvasItemMaterial.new()
	mat_add.blend_mode = CanvasItemMaterial.BLEND_MODE_ADD
	mat_add.light_mode = CanvasItemMaterial.LIGHT_MODE_UNSHADED

	var mat_swap: ShaderMaterial = ctx.make_shader_mat("""
shader_type canvas_item;
render_mode blend_mix, unshaded;
void fragment() {
	COLOR = vec4(COLOR.b, COLOR.g, COLOR.r, COLOR.a);
}
""")
	var materials: Array[Material] = [mat_mix, mat_add, mat_swap]

	var expected: Array[Color] = []
	expected.resize(num_cells)
	for i in range(num_cells):
		expected[i] = Color(0.0, 0.0, 0.0, 1.0)

	var add_mod := Color(0.25, 0.25, 0.25, 1.0)
	for i in range(3000):
		var cell := i % num_cells
		var cx := cell % cols
		var cy := cell / cols
		var t_idx := (i + (i / num_cells) * 3) % 8
		var m_idx := (i / 3) % 3
		var tc := tex_cols[t_idx]

		var sp := Sprite2D.new()
		sp.texture = textures[t_idx]
		sp.material = materials[m_idx]
		sp.centered = false
		sp.position = Vector2(cx * cell_sz, cy * cell_sz)
		sp.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		if m_idx == 1:
			sp.modulate = add_mod
		vp.add_child(sp)

		if m_idx == 0:
			expected[cell] = tc
		elif m_idx == 1:
			var prev := expected[cell]
			expected[cell] = Color(
				minf(prev.r + tc.r * 0.25, 1.0),
				minf(prev.g + tc.g * 0.25, 1.0),
				minf(prev.b + tc.b * 0.25, 1.0),
				1.0
			)
		else:
			expected[cell] = Color(tc.b, tc.g, tc.r, 1.0)

	var img: Image = await ctx.read_viewport(vp)
	if not ctx.expect_image_valid("many_batches_image", img):
		return true

	var wrong := 0
	var first_bad := ""
	var tol := 4.0 / 255.0 # allow 1-2 LSB accumulation from additive blending
	for cell in range(num_cells):
		var cx := cell % cols
		var cy := cell / cols
		var exp := expected[cell]
		var got := img.get_pixel(cx * cell_sz + 4, cy * cell_sz + 4)
		if (
			not (absf(got.r - exp.r) <= tol)
			or not (absf(got.g - exp.g) <= tol)
			or not (absf(got.b - exp.b) <= tol)
		):
			wrong += 1
			if first_bad.is_empty():
				first_bad = "cell %d (%d,%d) got %s exp %s" % [
					cell, cx, cy, ctx.fmt_color(got), ctx.fmt_color(exp)
				]
	ctx.expect_true(
		"many_batches_3000_cells",
		wrong == 0,
		"%d wrong (%s)" % [wrong, first_bad],
		"0 wrong out of %d cells (3000 items)" % num_cells
	)
	return true
