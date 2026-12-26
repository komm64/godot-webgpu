extends Node
## GPU/CPU particles and per-frame dynamic mesh checks in the Forward+ renderer.
## Verifies rendered output by deterministic pixel values against expected values
## computed in GDScript, with unshaded materials, linear tonemapping, and no
## debanding or antialiasing.

const ChecksParticlesCore := preload("res://checks_particles_core.gd")
const ChecksParticlesSim := preload("res://checks_particles_sim.gd")
const ChecksDynamicMeshes := preload("res://checks_dynamic_meshes.gd")

# Draw each scene for at least 4 frames before readback so async web readback
# settles and a SubViewport is never read in the frame it was created.
const SETTLE_FRAMES := 5
const TOL_8BIT := 2.0 / 255.0
const TOL_HDR := 0.02

var _failed_checks: Array[String] = []
var _current_name := ""
var _current_errors: Array[String] = []
var _assertions_run := 0
var _check_root: Node = null


func _ready() -> void:
	print("rendering method: ", RenderingServer.get_current_rendering_method())
	if RenderingServer.get_rendering_device() == null:
		print("Particles and meshes check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "particles_3d_process", "fn": ChecksParticlesCore.check_particles_3d_process},
		{"name": "particle_amounts", "fn": ChecksParticlesCore.check_particle_amounts},
		{"name": "draw_order_and_passes", "fn": ChecksParticlesCore.check_draw_order_and_passes},
		{"name": "trails", "fn": ChecksParticlesCore.check_trails},
		{"name": "sub_emitters", "fn": ChecksParticlesSim.check_sub_emitters},
		{"name": "collision_and_attractors", "fn": ChecksParticlesSim.check_collision_and_attractors},
		{"name": "process_material", "fn": ChecksParticlesSim.check_process_material},
		{"name": "particles_2d", "fn": ChecksParticlesSim.check_particles_2d},
		{"name": "cpu_particles", "fn": ChecksParticlesSim.check_cpu_particles},
		{"name": "meshes_every_frame", "fn": ChecksDynamicMeshes.check_meshes_every_frame},
		{"name": "many_skinned", "fn": ChecksDynamicMeshes.check_many_skinned},
		{"name": "two_viewports", "fn": ChecksDynamicMeshes.check_two_viewports},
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
		print("Particles and meshes check: passed")
	else:
		print("Particles and meshes check: FAILED (%s)" % ", ".join(_failed_checks))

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
	if opts.has("world_3d"):
		vp.own_world_3d = false
		vp.world_3d = opts["world_3d"]
	else:
		vp.own_world_3d = opts.get("own_world_3d", true)
	vp.render_target_update_mode = opts.get("update_mode", SubViewport.UPDATE_ALWAYS)
	vp.transparent_bg = opts.get("transparent_bg", false)
	vp.use_hdr_2d = opts.get("use_hdr_2d", false)
	vp.use_debanding = false
	vp.msaa_2d = Viewport.MSAA_DISABLED
	vp.msaa_3d = Viewport.MSAA_DISABLED
	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	vp.use_taa = false
	vp.scaling_3d_mode = Viewport.SCALING_3D_MODE_BILINEAR
	vp.scaling_3d_scale = 1.0
	vp.use_occlusion_culling = false
	vp.canvas_item_default_texture_filter = Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_FILTER_NEAREST
	vp.canvas_item_default_texture_repeat = Viewport.DEFAULT_CANVAS_ITEM_TEXTURE_REPEAT_DISABLED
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


func make_3d_scene(
	vp_size: Vector2i,
	ortho_size: float = 2.0,
	hdr: bool = false,
	bg: Color = Color(0.0, 0.0, 0.0, 1.0)
) -> Dictionary:
	var vp := make_viewport(vp_size, {"use_hdr_2d": hdr})
	var env := make_flat_env(bg)
	add_world_env(vp, env)
	var cam := make_ortho_camera(ortho_size, 5.0)
	vp.add_child(cam)
	return {"vp": vp, "env": env, "cam": cam}


func make_unshaded_mat(col: Color) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat.albedo_color = col
	mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	return mat


func make_shader_mat(code: String) -> ShaderMaterial:
	var sh := Shader.new()
	sh.code = code
	var mat := ShaderMaterial.new()
	mat.shader = sh
	return mat


func make_quad_mesh(w: float, h: float) -> QuadMesh:
	var q := QuadMesh.new()
	q.size = Vector2(w, h)
	return q


func make_solid_image(w: int, h: int, fmt: Image.Format, col: Color) -> Image:
	var img := Image.create(w, h, false, fmt)
	img.fill(col)
	return img


static func world_to_pixel(pos: Vector2, vp_size: Vector2i, ortho_size: float) -> Vector2i:
	var aspect := float(vp_size.x) / float(vp_size.y)
	var half_h := ortho_size * 0.5
	var half_w := half_h * aspect
	var u := (pos.x + half_w) / (2.0 * half_w)
	var v := (half_h - pos.y) / (2.0 * half_h)
	return Vector2i(
		int(round(u * float(vp_size.x) - 0.5)),
		int(round(v * float(vp_size.y) - 0.5))
	)


static func find_non_black_bounds(
	img: Image, rect: Rect2i, threshold: float = 0.05
) -> Dictionary:
	var x0 := maxi(rect.position.x, 0)
	var y0 := maxi(rect.position.y, 0)
	var x1 := mini(rect.position.x + rect.size.x, img.get_width())
	var y1 := mini(rect.position.y + rect.size.y, img.get_height())
	var count := 0
	var min_x := x1
	var max_x := -1
	var min_y := y1
	var max_y := -1
	var sum_x := 0.0
	var sum_y := 0.0
	for y in range(y0, y1):
		for x in range(x0, x1):
			var c := img.get_pixel(x, y)
			if maxf(maxf(c.r, c.g), c.b) > threshold:
				count += 1
				min_x = mini(min_x, x)
				max_x = maxi(max_x, x)
				min_y = mini(min_y, y)
				max_y = maxi(max_y, y)
				sum_x += float(x)
				sum_y += float(y)
	return {
		"count": count,
		"min_x": min_x,
		"max_x": max_x,
		"min_y": min_y,
		"max_y": max_y,
		"cx": (sum_x / float(count)) if count > 0 else -1.0,
		"cy": (sum_y / float(count)) if count > 0 else -1.0,
	}


func fmt_color(c: Color) -> String:
	return "(%.4f, %.4f, %.4f, %.4f)" % [c.r, c.g, c.b, c.a]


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


func max_channel_diff(a: Color, b: Color) -> float:
	var dr := absf(a.r - b.r)
	var dg := absf(a.g - b.g)
	var db := absf(a.b - b.b)
	# maxf() can drop a NaN; the sum keeps it.
	return INF if is_nan(dr + dg + db) else maxf(maxf(dr, dg), db)


func expect_rect_black(
	case_name: String, img: Image, rect: Rect2i, tol: float = TOL_8BIT
) -> void:
	if not expect_image_valid(case_name, img):
		return
	var x0 := maxi(rect.position.x, 0)
	var y0 := maxi(rect.position.y, 0)
	var x1 := mini(rect.position.x + rect.size.x, img.get_width())
	var y1 := mini(rect.position.y + rect.size.y, img.get_height())
	var max_v := 0.0
	var worst := Vector2i.ZERO
	var worst_c := Color.BLACK
	for y in range(y0, y1):
		for x in range(x0, x1):
			var c := img.get_pixel(x, y)
			var v := max_channel_diff(c, Color.BLACK)
			if v > max_v:
				max_v = v
				worst = Vector2i(x, y)
				worst_c = c
	if max_v > tol:
		record_error(
			case_name,
			"non-black pixel at (%d,%d)=%s" % [worst.x, worst.y, fmt_color(worst_c)],
			"all <= %.4f" % tol
		)
