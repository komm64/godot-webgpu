extends Node
## Viewport usage and runtime render-setting checks in the Forward+ renderer.
## Verifies rendered pixels against exact values where defined and against
## baselines with expected direction otherwise.

const ChecksViewports := preload("res://checks_viewports.gd")
const ChecksSettings := preload("res://checks_settings.gd")
const ChecksTransformsRS := preload("res://checks_transforms_rs.gd")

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


func _ready() -> void:
	print("rendering method: ", RenderingServer.get_current_rendering_method())
	process_mode = Node.PROCESS_MODE_ALWAYS

	if RenderingServer.get_rendering_device() == null:
		print("Viewports and settings check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "viewport_chain", "fn": ChecksViewports.check_viewport_chain},
		{"name": "update_modes", "fn": ChecksViewports.check_update_modes},
		{"name": "resize_live", "fn": ChecksViewports.check_resize_live},
		{"name": "settings_live", "fn": ChecksSettings.check_settings_live},
		{"name": "shared_world", "fn": ChecksSettings.check_shared_world},
		{"name": "camera_attributes", "fn": ChecksSettings.check_camera_attributes},
		{"name": "debug_draw", "fn": ChecksSettings.check_debug_draw},
		{"name": "canvas_transforms", "fn": ChecksTransformsRS.check_canvas_transforms},
		{"name": "container_and_window_scale", "fn": ChecksTransformsRS.check_container_and_window_scale},
		{"name": "render_server_direct", "fn": ChecksTransformsRS.check_render_server_direct},
		{"name": "pause_and_many_viewports", "fn": ChecksViewports.check_pause_and_many_viewports},
	]

	# Allow the main window to finish its initial frame before starting checks.
	await wait_frames(2)

	for check in checks:
		_current_name = check["name"]
		_current_errors = []
		_assertions_run = 0

		_check_root = Node.new()
		_check_root.name = "Check_" + _current_name
		_check_root.process_mode = Node.PROCESS_MODE_INHERIT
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
		print("Viewports and settings check: passed")
	else:
		print("Viewports and settings check: FAILED (%s)" % ", ".join(_failed_checks))

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func get_root() -> Node:
	return _check_root


func wait_frames(count: int = SETTLE_FRAMES) -> void:
	for _i in range(count):
		await RenderingServer.frame_post_draw


func skip_part(what: String, reason: String) -> void:
	print("skipped part: %s: %s: %s" % [_current_name, what, reason])


func record_error(case_name: String, got_text: String, expected_text: String) -> void:
	_current_errors.append("%s: got %s expected %s" % [case_name, got_text, expected_text])


func make_viewport(vp_size: Vector2i, opts: Dictionary = {}) -> SubViewport:
	var vp := SubViewport.new()
	vp.size = vp_size
	vp.own_world_3d = opts.get("own_world_3d", true)
	vp.render_target_update_mode = opts.get("update_mode", SubViewport.UPDATE_ALWAYS)
	vp.render_target_clear_mode = opts.get("clear_mode", SubViewport.CLEAR_MODE_ALWAYS)
	vp.transparent_bg = opts.get("transparent_bg", false)
	vp.use_hdr_2d = opts.get("use_hdr_2d", false)
	vp.use_debanding = opts.get("use_debanding", false)
	vp.msaa_2d = opts.get("msaa_2d", Viewport.MSAA_DISABLED)
	vp.msaa_3d = opts.get("msaa_3d", Viewport.MSAA_DISABLED)
	vp.screen_space_aa = opts.get("screen_space_aa", Viewport.SCREEN_SPACE_AA_DISABLED)
	vp.use_taa = opts.get("use_taa", false)
	vp.scaling_3d_mode = opts.get("scaling_3d_mode", Viewport.SCALING_3D_MODE_BILINEAR)
	vp.scaling_3d_scale = opts.get("scaling_3d_scale", 1.0)
	vp.use_occlusion_culling = opts.get("use_occlusion_culling", false)
	vp.mesh_lod_threshold = opts.get("mesh_lod_threshold", 0.0)
	vp.canvas_item_default_texture_filter = opts.get(
		"texture_filter", Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_FILTER_NEAREST
	)
	vp.canvas_item_default_texture_repeat = opts.get(
		"texture_repeat", Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_REPEAT_DISABLED
	)
	var parent: Node = opts.get("parent", _check_root)
	parent.add_child(vp)
	return vp


func read_viewport(vp: Viewport, frames: int = SETTLE_FRAMES) -> Image:
	if frames > 0:
		await wait_frames(frames)
	var tex := vp.get_texture()
	if tex == null:
		return null
	return tex.get_image()


func make_flat_env(bg_color: Color = Color(0.0, 0.0, 0.0, 1.0)) -> Environment:
	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = bg_color
	env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	env.tonemap_exposure = 1.0
	env.tonemap_white = 1.0
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.0, 0.0, 0.0, 1.0)
	env.ambient_light_energy = 0.0
	env.ambient_light_sky_contribution = 0.0
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	env.glow_enabled = false
	env.fog_enabled = false
	env.volumetric_fog_enabled = false
	env.ssao_enabled = false
	env.ssil_enabled = false
	env.sdfgi_enabled = false
	env.ssr_enabled = false
	env.adjustment_enabled = false
	return env


func add_world_env(vp: Node, env: Environment) -> WorldEnvironment:
	var we := WorldEnvironment.new()
	we.environment = env
	vp.add_child(we)
	return we


func make_ortho_camera(ortho_size: float = 2.0, z_pos: float = 5.0) -> Camera3D:
	var cam := Camera3D.new()
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = ortho_size
	cam.near = 0.05
	cam.far = 100.0
	cam.position = Vector3(0.0, 0.0, z_pos)
	cam.current = true
	return cam


func make_persp_camera(
	fov: float = 60.0, pos: Vector3 = Vector3(0.0, 0.0, 5.0), target: Vector3 = Vector3.ZERO
) -> Camera3D:
	var cam := Camera3D.new()
	cam.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam.fov = fov
	cam.near = 0.05
	cam.far = 100.0
	cam.current = true
	cam.transform = Transform3D().looking_at(target - pos, Vector3.UP)
	cam.position = pos
	return cam


func make_unshaded_mat(col: Color) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat.albedo_color = col
	mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	return mat


func make_diffuse_mat(
	col: Color = Color.WHITE, emission_col: Color = Color.BLACK
) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.albedo_color = col
	mat.roughness = 1.0
	mat.metallic = 0.0
	mat.metallic_specular = 0.0
	mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	if emission_col != Color.BLACK:
		mat.emission_enabled = true
		mat.emission = emission_col
		mat.emission_energy_multiplier = 1.0
	return mat


func make_quad_mesh(w: float, h: float) -> QuadMesh:
	var q := QuadMesh.new()
	q.size = Vector2(w, h)
	return q


func add_rect(parent: Node, pos: Vector2, sz: Vector2, col: Color) -> ColorRect:
	var r := ColorRect.new()
	r.position = pos
	r.size = sz
	r.color = col
	parent.add_child(r)
	return r


func fmt_color(c: Color) -> String:
	return "(%.4f, %.4f, %.4f, %.4f)" % [c.r, c.g, c.b, c.a]


func luma(c: Color) -> float:
	return (c.r + c.g + c.b) / 3.0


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


func expect_all_hdr_pixels_valid(case_name: String, img: Image) -> bool:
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
			"%d invalid pixels (first %s)" % [bad_count, first_bad],
			"all pixels finite and >= 0"
		)
		return false
	return true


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
	case_name: String, got: Image, expected: Image, tol: float = TOL_8BIT
) -> void:
	if not expect_image_valid(case_name, got) or not expect_image_valid(case_name, expected):
		return
	if got.get_size() != expected.get_size():
		record_error(case_name, str(got.get_size()), str(expected.get_size()))
		return
	var max_diff := 0.0
	var worst_pos := Vector2i.ZERO
	var worst_got := Color.BLACK
	var worst_exp := Color.BLACK
	var w := got.get_width()
	var h := got.get_height()
	for y in range(h):
		for x in range(w):
			var a := got.get_pixel(x, y)
			var b := expected.get_pixel(x, y)
			var d := max_channel_diff(a, b)
			if d > max_diff:
				max_diff = d
				worst_pos = Vector2i(x, y)
				worst_got = a
				worst_exp = b
	_assertions_run += 1
	if max_diff > tol:
		record_error(
			case_name,
			"max_diff=%.4f at %s (%s vs %s)" % [
				max_diff, str(worst_pos), fmt_color(worst_got), fmt_color(worst_exp)
			],
			"<= %.4f" % tol
		)


static func srgb_channel_to_linear(c: float) -> float:
	if c <= 0.04045:
		return c / 12.92
	return pow((c + 0.055) / 1.055, 2.4)


static func linear_channel_to_srgb(c: float) -> float:
	var v := clampf(c, 0.0, 1.0)
	if v <= 0.0031308:
		return v * 12.92
	return 1.055 * pow(v, 1.0 / 2.4) - 0.055


static func color_srgb_to_linear(col: Color) -> Color:
	return Color(
		srgb_channel_to_linear(col.r),
		srgb_channel_to_linear(col.g),
		srgb_channel_to_linear(col.b),
		col.a
	)


static func color_linear_to_srgb(col: Color) -> Color:
	return Color(
		linear_channel_to_srgb(col.r),
		linear_channel_to_srgb(col.g),
		linear_channel_to_srgb(col.b),
		col.a
	)
