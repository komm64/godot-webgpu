extends Node
## Scene-level checks for camera attributes, antialiasing, subsurface scattering,
## 2D lighting, and all effects together in Forward+.
## Verifies effect direction and margin against effect-off baselines, unaffected
## distant regions, pixel finiteness/non-negativity, and clean restoration when
## switched off again.

const ChecksCameraAA := preload("res://checks_camera_aa.gd")
const Checks2DCombined := preload("res://checks_2d_combined.gd")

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
	if RenderingServer.get_rendering_device() == null:
		print("Camera and combined effects check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "depth_of_field", "fn": ChecksCameraAA.check_depth_of_field},
		{"name": "taa_and_fsr2", "fn": ChecksCameraAA.check_taa_and_fsr2},
		{"name": "fxaa_and_smaa", "fn": ChecksCameraAA.check_fxaa_and_smaa},
		{"name": "subsurface_and_transmittance", "fn": ChecksCameraAA.check_subsurface_and_transmittance},
		{"name": "lights_2d", "fn": Checks2DCombined.check_lights_2d},
		{"name": "all_together", "fn": Checks2DCombined.check_all_together},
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
		print("Camera and combined effects check: passed")
	else:
		print("Camera and combined effects check: FAILED (%s)" % ", ".join(_failed_checks))

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func wait_frames(count: int = SETTLE_FRAMES) -> void:
	for _i in range(count):
		await RenderingServer.frame_post_draw


# SDFGI has a compute shader with 8x8x8 invocations per workgroup. Vulkan and WebGPU
# only guarantee 128 and 256, and SwiftShader offers no more than 256.
func supports_sdfgi() -> bool:
	return RenderingServer.get_rendering_device().limit_get(RenderingDevice.LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS) >= 512


func skip_part(what: String, reason: String) -> void:
	print("skipped part: %s: %s: %s" % [_current_name, what, reason])


func record_error(case_name: String, got_text: String, expected_text: String) -> void:
	_current_errors.append("%s: got %s expected %s" % [case_name, got_text, expected_text])


func make_viewport(vp_size: Vector2i, opts: Dictionary = {}) -> SubViewport:
	var vp := SubViewport.new()
	vp.size = vp_size
	vp.own_world_3d = opts.get("own_world_3d", true)
	vp.render_target_update_mode = opts.get("update_mode", SubViewport.UPDATE_ALWAYS)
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
	vp.canvas_item_default_texture_filter = opts.get(
		"texture_filter", Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_FILTER_NEAREST
	)
	vp.canvas_item_default_texture_repeat = opts.get(
		"texture_repeat", Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_REPEAT_DISABLED
	)
	var parent: Node = opts.get("parent", _check_root)
	parent.add_child(vp)
	return vp


func read_viewport(vp: SubViewport, frames: int = SETTLE_FRAMES) -> Image:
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


func add_world_env(vp: SubViewport, env: Environment) -> WorldEnvironment:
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
	col: Color, roughness: float = 1.0, metallic: float = 0.0
) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.albedo_color = col
	mat.roughness = roughness
	mat.metallic = metallic
	if metallic == 0.0 and roughness >= 0.99:
		mat.metallic_specular = 0.0
		mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	return mat


func make_emissive_mat(col: Color, energy: float = 1.0) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color.BLACK
	mat.roughness = 1.0
	mat.metallic = 0.0
	mat.metallic_specular = 0.0
	mat.emission_enabled = true
	mat.emission = col
	mat.emission_energy_multiplier = energy
	return mat


func make_quad_mesh(w: float, h: float) -> QuadMesh:
	var q := QuadMesh.new()
	q.size = Vector2(w, h)
	return q


func make_solid_image(w: int, h: int, fmt: Image.Format, col: Color) -> Image:
	var img := Image.create(w, h, false, fmt)
	img.fill(col)
	return img


func fmt_color(c: Color) -> String:
	return "(%.4f, %.4f, %.4f, %.4f)" % [c.r, c.g, c.b, c.a]


func luma(c: Color) -> float:
	return (c.r + c.g + c.b) / 3.0


func sample_avg(img: Image, cx: int, cy: int, radius: int = 2) -> Color:
	var w := img.get_width()
	var h := img.get_height()
	var x0 := maxi(cx - radius, 0)
	var x1 := mini(cx + radius, w - 1)
	var y0 := maxi(cy - radius, 0)
	var y1 := mini(cy + radius, h - 1)
	var sr := 0.0
	var sg := 0.0
	var sb := 0.0
	var sa := 0.0
	var n := 0
	for y in range(y0, y1 + 1):
		for x in range(x0, x1 + 1):
			var c := img.get_pixel(x, y)
			sr += c.r
			sg += c.g
			sb += c.b
			sa += c.a
			n += 1
	if n == 0:
		return Color.BLACK
	return Color(sr / n, sg / n, sb / n, sa / n)


func expect_image_valid(case_name: String, img: Image) -> bool:
	_assertions_run += 1
	if img == null or img.is_empty():
		record_error(case_name, "null/empty image", "valid Image")
		return false
	return true


func expect_all_pixels_valid(case_name: String, img: Image) -> bool:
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


func max_channel_diff(a: Color, b: Color) -> float:
	var dr := absf(a.r - b.r)
	var dg := absf(a.g - b.g)
	var db := absf(a.b - b.b)
	# maxf() can drop a NaN; the sum keeps it.
	return INF if is_nan(dr + dg + db) else maxf(maxf(dr, dg), db)


func expect_images_close(
	case_name: String, img_a: Image, img_b: Image, tol: float = TOL_8BIT
) -> bool:
	if not expect_image_valid(case_name, img_a) or not expect_image_valid(case_name, img_b):
		return false
	if img_a.get_size() != img_b.get_size():
		record_error(case_name, str(img_a.get_size()), str(img_b.get_size()))
		return false
	var w := img_a.get_width()
	var h := img_a.get_height()
	var max_diff := 0.0
	var worst_pos := Vector2i.ZERO
	var worst_a := Color.BLACK
	var worst_b := Color.BLACK
	for y in range(h):
		for x in range(w):
			var a := img_a.get_pixel(x, y)
			var b := img_b.get_pixel(x, y)
			var d := max_channel_diff(a, b)
			if d > max_diff:
				max_diff = d
				worst_pos = Vector2i(x, y)
				worst_a = a
				worst_b = b
	if max_diff > tol:
		record_error(
			case_name,
			"max diff %.4f at (%d,%d) %s vs %s" % [
				max_diff, worst_pos.x, worst_pos.y, fmt_color(worst_a), fmt_color(worst_b)
			],
			"<= %.4f" % tol
		)
		return false
	return true


func expect_images_mean_close(
	case_name: String, img_a: Image, img_b: Image, max_mean: float
) -> bool:
	if not expect_image_valid(case_name, img_a) or not expect_image_valid(case_name, img_b):
		return false
	if img_a.get_size() != img_b.get_size():
		record_error(case_name, str(img_a.get_size()), str(img_b.get_size()))
		return false
	var w := img_a.get_width()
	var h := img_a.get_height()
	var sum_diff := 0.0
	for y in range(h):
		for x in range(w):
			var a := img_a.get_pixel(x, y)
			var b := img_b.get_pixel(x, y)
			sum_diff += (absf(a.r - b.r) + absf(a.g - b.g) + absf(a.b - b.b)) / 3.0
	var mean_diff := sum_diff / float(w * h)
	if not (mean_diff <= max_mean):
		record_error(case_name, "mean diff %.5f" % mean_diff, "<= %.5f" % max_mean)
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


func expect_pixel_rgb(
	case_name: String, img: Image, x: int, y: int, expected: Color, tol: float = TOL_8BIT
) -> void:
	if not expect_image_valid(case_name, img):
		return
	if x < 0 or y < 0 or x >= img.get_width() or y >= img.get_height():
		record_error(case_name, "oob (%d,%d) in %s" % [x, y, str(img.get_size())], "in bounds")
		return
	expect_color_rgb(case_name, img.get_pixel(x, y), expected, tol)
