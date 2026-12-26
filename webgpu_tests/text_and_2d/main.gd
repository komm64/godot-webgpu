extends Node
## Text, GUI drawing, and 2D node checks in the Forward+ renderer.
## Verifies rendered output from ViewportTexture.get_image() against expected
## values computed in GDScript (exact where documented, direction and margin
## constants otherwise), with unshaded materials, no debanding, and no
## antialiasing unless under test.

const ChecksFonts := preload("res://checks_fonts.gd")
const ChecksGUI := preload("res://checks_gui.gd")
const Checks2DWorld := preload("res://checks_2d_world.gd")

const TITLE := "Text and 2D"
# Draw each scene for at least 4 frames before readback so async web readback
# settles and a SubViewport is never read in the frame it was created.
const SETTLE_FRAMES := 5
const TOL_8BIT := 2.0 / 255.0
const TOL_HDR := 0.015

var _failed_checks: Array[String] = []
var _current_name := ""
var _current_errors: Array[String] = []
var _assertions_run := 0
var _check_root: Node = null


class DrawCanvas extends Node2D:
	var draw_fn: Callable
	var keep_refs: Array = []

	func _draw() -> void:
		if draw_fn.is_valid():
			draw_fn.call(self)


func _ready() -> void:
	print("rendering method: ", RenderingServer.get_current_rendering_method())
	if RenderingServer.get_rendering_device() == null:
		print("%s check: FAILED (no RenderingDevice)" % TITLE)
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "font_glyphs", "fn": ChecksFonts.check_font_glyphs},
		{"name": "font_rasterised", "fn": ChecksFonts.check_font_rasterised},
		{"name": "font_msdf", "fn": ChecksFonts.check_font_msdf},
		{"name": "font_modes", "fn": ChecksFonts.check_font_modes},
		{"name": "rich_text", "fn": ChecksGUI.check_rich_text},
		{"name": "style_boxes", "fn": ChecksGUI.check_style_boxes},
		{"name": "draw_calls", "fn": ChecksGUI.check_draw_calls},
		{
			"name": "gradients_and_generated_textures",
			"fn": ChecksGUI.check_gradients_and_generated_textures,
		},
		{"name": "tile_map", "fn": Checks2DWorld.check_tile_map},
		{
			"name": "canvas_layers_and_cameras",
			"fn": Checks2DWorld.check_canvas_layers_and_cameras,
		},
		{"name": "back_buffer", "fn": Checks2DWorld.check_back_buffer},
		{"name": "viewport_containers", "fn": Checks2DWorld.check_viewport_containers},
		{"name": "many_batches", "fn": Checks2DWorld.check_many_batches},
	]

	# Allow the main window to finish its initial frame before starting checks.
	await wait_frames(2)

	for check in checks:
		_current_name = check["name"]
		_current_errors = []
		_assertions_run = 0

		_check_root = Node.new()
		_check_root.name = "Check_" + _current_name
		add_child(_check_root)

		# A run-time error ends a check early, and only a check that reached its end returns true.
		var finished: Variant = await check["fn"].call(self)
		if finished != true:
			record_error("completion", "a check that stopped early", "a check that runs to its end")

		if _assertions_run == 0 and _current_errors.is_empty():
			record_error("setup", "no assertions executed", "at least one assertion")

		if not _current_errors.is_empty():
			for err_line in _current_errors:
				print("FAILED: %s: %s" % [_current_name, err_line])
			_failed_checks.append(_current_name)
		else:
			print("ok: ", _current_name)

		if is_instance_valid(_check_root):
			_check_root.queue_free()
			_check_root = null
		await wait_frames(2)

	if _failed_checks.is_empty():
		print("%s check: passed" % TITLE)
	else:
		print("%s check: FAILED (%s)" % [TITLE, ", ".join(_failed_checks)])

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func get_root() -> Node:
	return _check_root


func wait_frames(count: int = SETTLE_FRAMES) -> void:
	for _i in range(count):
		await RenderingServer.frame_post_draw


func record_error(case_name: String, got_text: String, expected_text: String) -> void:
	_current_errors.append("%s: got %s expected %s" % [case_name, got_text, expected_text])


func make_viewport(vp_size: Vector2i, opts: Dictionary = {}) -> SubViewport:
	var vp := SubViewport.new()
	vp.size = vp_size
	vp.disable_3d = opts.get("disable_3d", true)
	vp.own_world_3d = false
	vp.world_2d = opts.get("world_2d", World2D.new())
	vp.render_target_update_mode = opts.get("update_mode", SubViewport.UPDATE_ALWAYS)
	vp.transparent_bg = opts.get("transparent_bg", false)
	vp.use_hdr_2d = opts.get("use_hdr_2d", false)
	vp.use_debanding = false
	vp.msaa_2d = opts.get("msaa_2d", Viewport.MSAA_DISABLED)
	vp.msaa_3d = Viewport.MSAA_DISABLED
	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	vp.use_taa = false
	vp.use_occlusion_culling = false
	vp.snap_2d_transforms_to_pixel = opts.get("snap_2d_transforms_to_pixel", false)
	vp.snap_2d_vertices_to_pixel = opts.get("snap_2d_vertices_to_pixel", false)
	vp.canvas_item_default_texture_filter = opts.get(
		"texture_filter", Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_FILTER_NEAREST
	)
	vp.canvas_item_default_texture_repeat = opts.get(
		"texture_repeat", Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_REPEAT_DISABLED
	)
	if opts.has("canvas_cull_mask"):
		vp.canvas_cull_mask = opts["canvas_cull_mask"]
	if opts.has("size_2d_override"):
		vp.size_2d_override = opts["size_2d_override"]
	if opts.has("size_2d_override_stretch"):
		vp.size_2d_override_stretch = opts["size_2d_override_stretch"]
	var parent: Node = opts.get("parent", _check_root)
	if parent != null:
		parent.add_child(vp)
	if opts.has("canvas_transform"):
		vp.canvas_transform = opts["canvas_transform"]
	return vp


func read_viewport(vp: SubViewport, frames: int = SETTLE_FRAMES) -> Image:
	if frames > 0:
		await wait_frames(frames)
	var tex := vp.get_texture()
	if tex == null:
		return null
	return tex.get_image()


func add_rect(parent: Node, pos: Vector2, sz: Vector2, col: Color) -> ColorRect:
	var r := ColorRect.new()
	r.position = pos
	r.size = sz
	r.color = col
	parent.add_child(r)
	return r


func make_draw_node(parent: Node, draw_fn: Callable, refs: Array = []) -> DrawCanvas:
	var n := DrawCanvas.new()
	n.draw_fn = draw_fn
	n.keep_refs = refs
	parent.add_child(n)
	return n


func make_solid_image(w: int, h: int, fmt: Image.Format, col: Color) -> Image:
	var img := Image.create(w, h, false, fmt)
	img.fill(col)
	return img


func make_shader_mat(code: String) -> ShaderMaterial:
	var sh := Shader.new()
	sh.code = code
	var mat := ShaderMaterial.new()
	mat.shader = sh
	return mat


func fmt_color(c: Color) -> String:
	return "(%.4f, %.4f, %.4f, %.4f)" % [c.r, c.g, c.b, c.a]


func expect_image_valid(case_name: String, img: Image) -> bool:
	_assertions_run += 1
	if img == null or img.is_empty():
		record_error(case_name, "null/empty image", "valid Image")
		return false
	return true


func expect_size(case_name: String, img: Image, expected: Vector2i) -> bool:
	if not expect_image_valid(case_name, img):
		return false
	var got := img.get_size()
	if got != expected:
		record_error(case_name, str(got), str(expected))
		return false
	return true


func expect_int(case_name: String, got: int, expected: int) -> void:
	_assertions_run += 1
	if got != expected:
		record_error(case_name, str(got), str(expected))


func expect_true(case_name: String, cond: bool, got_text: String, expected_text: String) -> void:
	_assertions_run += 1
	if not cond:
		record_error(case_name, got_text, expected_text)


func expect_color_rgb(
	case_name: String, got: Color, expected: Color, tol: float = TOL_8BIT
) -> void:
	_assertions_run += 1
	if (
		not (absf(got.r - expected.r) <= tol)
		or not (absf(got.g - expected.g) <= tol)
		or not (absf(got.b - expected.b) <= tol)
	):
		record_error(
			case_name,
			fmt_color(got),
			"%s (tol %.4f)" % [fmt_color(expected), tol]
		)


func expect_color_rgba(
	case_name: String, got: Color, expected: Color, tol: float = TOL_8BIT
) -> void:
	_assertions_run += 1
	if (
		not (absf(got.r - expected.r) <= tol)
		or not (absf(got.g - expected.g) <= tol)
		or not (absf(got.b - expected.b) <= tol)
		or not (absf(got.a - expected.a) <= tol)
	):
		record_error(
			case_name,
			fmt_color(got),
			"%s (tol %.4f)" % [fmt_color(expected), tol]
		)


func expect_pixel_rgb(
	case_name: String, img: Image, x: int, y: int, expected: Color, tol: float = TOL_8BIT
) -> void:
	if not expect_image_valid(case_name, img):
		return
	if x < 0 or y < 0 or x >= img.get_width() or y >= img.get_height():
		record_error(case_name, "oob (%d,%d) in %s" % [x, y, str(img.get_size())], "in bounds")
		return
	expect_color_rgb(case_name, img.get_pixel(x, y), expected, tol)


func expect_pixel_rgba(
	case_name: String, img: Image, x: int, y: int, expected: Color, tol: float = TOL_8BIT
) -> void:
	if not expect_image_valid(case_name, img):
		return
	if x < 0 or y < 0 or x >= img.get_width() or y >= img.get_height():
		record_error(case_name, "oob (%d,%d) in %s" % [x, y, str(img.get_size())], "in bounds")
		return
	expect_color_rgba(case_name, img.get_pixel(x, y), expected, tol)


func max_channel_diff(a: Color, b: Color) -> float:
	var dr := absf(a.r - b.r)
	var dg := absf(a.g - b.g)
	var db := absf(a.b - b.b)
	# maxf() can drop a NaN; the sum keeps it.
	return INF if is_nan(dr + dg + db) else maxf(maxf(dr, dg), db)


func expect_images_close(
	case_name: String, a: Image, b: Image, rect: Rect2i = Rect2i(), tol: float = TOL_8BIT
) -> void:
	if not expect_image_valid(case_name, a) or not expect_image_valid(case_name, b):
		return
	if a.get_size() != b.get_size():
		record_error(case_name, str(a.get_size()), str(b.get_size()))
		return
	var r := rect if rect.size != Vector2i.ZERO else Rect2i(Vector2i.ZERO, a.get_size())
	var x0 := maxi(r.position.x, 0)
	var y0 := maxi(r.position.y, 0)
	var x1 := mini(r.position.x + r.size.x, a.get_width())
	var y1 := mini(r.position.y + r.size.y, a.get_height())
	var diff_count := 0
	var worst_diff := 0.0
	var worst_pos := Vector2i.ZERO
	var worst_a := Color.BLACK
	var worst_b := Color.BLACK
	for y in range(y0, y1):
		for x in range(x0, x1):
			var ca := a.get_pixel(x, y)
			var cb := b.get_pixel(x, y)
			var d := max_channel_diff(ca, cb)
			if d > tol:
				diff_count += 1
				if d > worst_diff:
					worst_diff = d
					worst_pos = Vector2i(x, y)
					worst_a = ca
					worst_b = cb
	if diff_count > 0:
		record_error(
			case_name,
			"%d differing pixels (worst at %s: %s vs %s, diff=%.4f)" % [
				diff_count, str(worst_pos), fmt_color(worst_a), fmt_color(worst_b), worst_diff
			],
			"0 differing pixels (tol %.4f)" % tol
		)


func expect_all_pixels_valid_hdr(case_name: String, img: Image) -> bool:
	if not expect_image_valid(case_name, img):
		return false
	var w := img.get_width()
	var h := img.get_height()
	var bad_count := 0
	var first_bad := ""
	for y in range(h):
		for x in range(w):
			var c := img.get_pixel(x, y)
			var invalid := (
				is_nan(c.r) or is_inf(c.r) or c.r < 0.0
				or is_nan(c.g) or is_inf(c.g) or c.g < 0.0
				or is_nan(c.b) or is_inf(c.b) or c.b < 0.0
				or is_nan(c.a) or is_inf(c.a) or c.a < 0.0
			)
			if invalid:
				bad_count += 1
				if first_bad.is_empty():
					first_bad = "(%d,%d)=%s" % [x, y, fmt_color(c)]
	if bad_count > 0:
		record_error(
			case_name,
			"%d invalid HDR pixels (first %s)" % [bad_count, first_bad],
			"all pixels finite and >= 0"
		)
		return false
	return true
