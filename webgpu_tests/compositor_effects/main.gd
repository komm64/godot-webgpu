extends Node
## CompositorEffect and RenderingDevice-in-scene checks under Forward+.
## Exercises runtime GLSL compute/raster work inside the scene renderer,
## RenderSceneBuffersRD contexts, Texture*RD resources, async readback,
## ping-pong storage textures, indirect dispatch/draw, barriers, and MSAA.

const Effects = preload("res://effects.gd")

const TITLE := "Compositor effect"
const TOL_8BIT := 2.0 / 255.0 + 0.0002
const TOL_HDR := 0.005
const SETTLE_FRAMES := 5

var _failed_checks: Array[String] = []
var _current_name := ""
var _current_errors: Array[String] = []
var _current_assertions := 0


func _ready() -> void:
	print("rendering method: ", RenderingServer.get_current_rendering_method())
	if RenderingServer.get_rendering_device() == null:
		print("%s check: FAILED (no RenderingDevice)" % TITLE)
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "compute_on_color", "fn": _check_compute_on_color},
		{"name": "callback_stages", "fn": _check_callback_stages},
		{"name": "raster_in_effect", "fn": _check_raster_in_effect},
		{"name": "read_depth", "fn": _check_read_depth},
		{"name": "buffers_and_context", "fn": _check_buffers_and_context},
		{"name": "texture_2d_rd", "fn": _check_texture_2d_rd},
		{"name": "async_readback", "fn": _check_async_readback},
		{"name": "ping_pong", "fn": _check_ping_pong},
		{"name": "indirect", "fn": _check_indirect},
		{"name": "push_constants_and_sets", "fn": _check_push_constants_and_sets},
		{"name": "msaa_effect", "fn": _check_msaa_effect},
	]

	for check in checks:
		_current_name = check["name"]
		_current_errors = []
		_current_assertions = 0

		# A run-time error ends a check early, and only a check that reached its end returns true.
		var finished: Variant = await check["fn"].call()
		if finished != true:
			_record_error("completion", "a check that stopped early", "a check that runs to its end")

		if _current_assertions == 0 and _current_errors.is_empty():
			_record_error("setup", "no assertion run", "at least one assertion")

		if not _current_errors.is_empty():
			for err_line in _current_errors:
				print("FAILED: %s: %s" % [_current_name, err_line])
			_failed_checks.append(_current_name)
		else:
			print("ok: ", _current_name)

		await RenderingServer.frame_post_draw

	if _failed_checks.is_empty():
		print("%s check: passed" % TITLE)
	else:
		print("%s check: FAILED (%s)" % [TITLE, ", ".join(_failed_checks)])

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

func _record_error(case_name: String, got_text: String, expected_text: String) -> void:
	_current_errors.append("%s: got %s expected %s" % [case_name, got_text, expected_text])


func _expect_true(case_name: String, cond: bool, got_text: String, expected_text: String) -> void:
	_current_assertions += 1
	if not cond:
		_record_error(case_name, got_text, expected_text)


func _expect_rgb(case_name: String, img: Image, x: int, y: int, exp: Color, tol: float = TOL_HDR) -> void:
	_current_assertions += 1
	if img == null:
		_record_error(case_name, "null image", "valid Image")
		return
	var got := img.get_pixel(x, y)
	if (
		not (absf(got.r - exp.r) <= tol)
		or not (absf(got.g - exp.g) <= tol)
		or not (absf(got.b - exp.b) <= tol)
	):
		_record_error(
			case_name,
			"(%.4f, %.4f, %.4f)" % [got.r, got.g, got.b],
			"(%.4f, %.4f, %.4f)" % [exp.r, exp.g, exp.b]
		)


func _expect_color_eq(case_name: String, got: Color, exp: Color, tol: float = TOL_HDR) -> void:
	_current_assertions += 1
	if (
		not (absf(got.r - exp.r) <= tol)
		or not (absf(got.g - exp.g) <= tol)
		or not (absf(got.b - exp.b) <= tol)
	):
		_record_error(
			case_name,
			"(%.4f, %.4f, %.4f)" % [got.r, got.g, got.b],
			"(%.4f, %.4f, %.4f)" % [exp.r, exp.g, exp.b]
		)


func _max_channel_diff(a: Color, b: Color) -> float:
	var dr := absf(a.r - b.r)
	var dg := absf(a.g - b.g)
	var db := absf(a.b - b.b)
	# maxf() can drop a NaN; the sum keeps it.
	return INF if is_nan(dr + dg + db) else maxf(maxf(dr, dg), db)


func _create_vp_2d(sz: Vector2i, use_hdr: bool = false) -> SubViewport:
	var vp := SubViewport.new()
	vp.size = sz
	vp.use_hdr_2d = use_hdr
	vp.transparent_bg = false
	vp.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	vp.world_2d = World2D.new()
	vp.msaa_2d = Viewport.MSAA_DISABLED
	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	vp.use_debanding = false
	vp.use_taa = false
	add_child(vp)
	return vp


func _create_vp_3d(
	sz: Vector2i,
	use_hdr: bool = true,
	bg_color: Color = Color(0, 0, 0, 1),
	msaa_3d: Viewport.MSAA = Viewport.MSAA_DISABLED
) -> Dictionary:
	var vp := SubViewport.new()
	vp.size = sz
	vp.own_world_3d = true
	vp.use_hdr_2d = use_hdr
	vp.transparent_bg = false
	vp.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	vp.msaa_3d = msaa_3d
	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	vp.use_debanding = false
	vp.use_taa = false
	add_child(vp)

	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = bg_color
	env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
	env.tonemap_exposure = 1.0
	env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
	env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
	env.glow_enabled = false
	env.fog_enabled = false
	env.volumetric_fog_enabled = false
	env.sdfgi_enabled = false
	env.ssao_enabled = false
	env.ssil_enabled = false
	env.ssr_enabled = false
	env.adjustment_enabled = false

	var world_env := WorldEnvironment.new()
	world_env.environment = env
	vp.add_child(world_env)

	var cam := Camera3D.new()
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 4.0
	cam.near = 1.0
	cam.far = 11.0
	cam.position = Vector3(0.0, 0.0, 5.0)
	cam.current = true
	vp.add_child(cam)

	return {"vp": vp, "env": env, "world_env": world_env, "cam": cam}


func _attach_effects(scene: Dictionary, effect_list: Array[CompositorEffect]) -> Compositor:
	var comp := Compositor.new()
	comp.compositor_effects = effect_list
	(scene["world_env"] as WorldEnvironment).compositor = comp
	return comp


func _render_and_read(vp: SubViewport, frames: int = SETTLE_FRAMES) -> Image:
	for _i in range(frames):
		await RenderingServer.frame_post_draw
	return vp.get_texture().get_image()


func _dispose_scene(scene: Dictionary, effect_list: Array = []) -> void:
	for eff in effect_list:
		if eff != null:
			eff.enabled = false
	if is_instance_valid(scene.get("world_env")):
		(scene["world_env"] as WorldEnvironment).compositor = null
	if is_instance_valid(scene.get("vp")):
		(scene["vp"] as SubViewport).queue_free()
	await RenderingServer.frame_post_draw
	await RenderingServer.frame_post_draw
	for eff in effect_list:
		if eff != null and eff.has_method("cleanup"):
			RenderingServer.call_on_render_thread(eff.cleanup)
	await RenderingServer.frame_post_draw


func _dispose_vp(vp: SubViewport) -> void:
	if is_instance_valid(vp):
		vp.queue_free()
	await RenderingServer.frame_post_draw


func _make_mat(code: String) -> ShaderMaterial:
	var sh := Shader.new()
	sh.code = code
	var mat := ShaderMaterial.new()
	mat.shader = sh
	return mat


func _make_unshaded_mat(col: Color) -> ShaderMaterial:
	return _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
	ALBEDO = vec3(%.6f, %.6f, %.6f);
}
""" % [col.r, col.g, col.b])


func _make_quad(w: float, h: float, mat: Material, pos: Vector3) -> MeshInstance3D:
	var mesh := QuadMesh.new()
	mesh.size = Vector2(w, h)
	var mi := MeshInstance3D.new()
	mi.mesh = mesh
	mi.material_override = mat
	mi.position = pos
	return mi


func _srgb_to_linear_ch(c: float) -> float:
	if c <= 0.04045:
		return c / 12.92
	return pow((c + 0.055) / 1.055, 2.4)


func _srgb_to_linear(col: Color) -> Color:
	return Color(
		_srgb_to_linear_ch(col.r),
		_srgb_to_linear_ch(col.g),
		_srgb_to_linear_ch(col.b),
		col.a
	)


func _check_effect_errors(tag: String, errs: Array[String]) -> void:
	for e in errs:
		_record_error(tag, e, "no shader/effect error")


# ---------------------------------------------------------------------------
# 1. compute_on_color
# ---------------------------------------------------------------------------

func _check_compute_on_color() -> bool:
	var bg_srgb := Color(0.5, 0.25, 0.75, 1.0)
	var bg_lin := _srgb_to_linear(bg_srgb)
	var scene := _create_vp_3d(Vector2i(64, 64), true, bg_srgb)
	var vp: SubViewport = scene["vp"]

	var col_left := Color(0.2, 0.4, 0.6)
	var col_right := Color(0.8, 0.2, 0.5)
	# Top-left and top-right quads; bottom half exposes background colour.
	vp.add_child(_make_quad(2.0, 2.0, _make_unshaded_mat(col_left), Vector3(-1.0, 1.0, 0.0)))
	vp.add_child(_make_quad(2.0, 2.0, _make_unshaded_mat(col_right), Vector3(1.0, 1.0, 0.0)))

	var eff := Effects.AffineColorEffect.new()
	eff.scale = Vector3(0.5, 0.25, 0.75)
	eff.bias = Vector3(0.1, 0.3, 0.05)
	_attach_effects(scene, [eff])

	var img := await _render_and_read(vp)

	eff.mutex.lock()
	var runs := eff.run_count
	var errs := eff.errors.duplicate()
	eff.mutex.unlock()
	_check_effect_errors("effect", errs)
	_expect_true("run_count", runs >= SETTLE_FRAMES, "%d" % runs, ">= %d" % SETTLE_FRAMES)

	var apply := func(c: Color) -> Color:
		return Color(
			c.r * eff.scale.x + eff.bias.x,
			c.g * eff.scale.y + eff.bias.y,
			c.b * eff.scale.z + eff.bias.z
		)
	_expect_rgb("top_left_quad", img, 16, 16, apply.call(col_left))
	_expect_rgb("top_right_quad", img, 48, 16, apply.call(col_right))
	_expect_rgb("bottom_bg", img, 32, 48, apply.call(bg_lin))

	await _dispose_scene(scene, [eff])
	return true


# ---------------------------------------------------------------------------
# 2. callback_stages
# ---------------------------------------------------------------------------

func _check_callback_stages() -> bool:
	var scene := _create_vp_3d(Vector2i(128, 64), true)
	var vp: SubViewport = scene["vp"]
	var env: Environment = scene["env"]
	var cam: Camera3D = scene["cam"]
	cam.size = 4.0 # 128x64 -> world x in [-4, +4], y in [-2, +2].

	var sky_col := Color(0.1, 0.1, 0.2)
	var sky := Sky.new()
	sky.sky_material = _make_mat("""
shader_type sky;
void sky() {
	COLOR = vec3(%.6f, %.6f, %.6f);
}
""" % [sky_col.r, sky_col.g, sky_col.b])
	env.background_mode = Environment.BG_SKY
	env.sky = sky

	# Left half (x in [-4, 0]): opaque quad; right half (x in [0, 4]): sky.
	var opaque_col := Color(0.4, 0.1, 0.1)
	vp.add_child(_make_quad(4.0, 4.0, _make_unshaded_mat(opaque_col), Vector3(-2.0, 0.0, 0.0)))

	# Bottom-left (x in [-4, 0], y in [-2, 0]): 50% black transparent quad.
	# Halves any colour change made BEFORE transparent pass (including PRE_TRANSPARENT),
	# while POST_TRANSPARENT runs afterwards at full strength.
	var trans_blend := _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled, blend_mix, depth_draw_never;
void fragment() {
	ALBEDO = vec3(0.0, 0.0, 0.0);
	ALPHA = 0.5;
}
""")
	vp.add_child(_make_quad(4.0, 2.0, trans_blend, Vector3(-2.0, -1.0, 1.0)))

	# Bottom-right (x in [0, 4], y in [-2, 0]): transparent quad sampling
	# hint_screen_texture (copied AFTER POST_SKY and BEFORE PRE_TRANSPARENT).
	var trans_screen := _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled, depth_draw_never;
uniform sampler2D screen_tex : hint_screen_texture, filter_nearest;
void fragment() {
	ALBEDO = texture(screen_tex, SCREEN_UV).rgb;
	ALPHA = 1.0;
}
""")
	vp.add_child(_make_quad(4.0, 2.0, trans_screen, Vector3(2.0, -1.0, 1.0)))

	var shared_log := {
		"mutex": Mutex.new(),
		"frames": [],
		"cur": [],
		"errors": [],
	}

	var e_pre_op := Effects.StageOrderEffect.new()
	e_pre_op.effect_callback_type = CompositorEffect.EFFECT_CALLBACK_TYPE_PRE_OPAQUE
	e_pre_op.stage_id = 0
	e_pre_op.modify_color = false # Opaque pass clears color buffer after PRE_OPAQUE.
	e_pre_op.shared_log = shared_log

	var e_post_op := Effects.StageOrderEffect.new()
	e_post_op.effect_callback_type = CompositorEffect.EFFECT_CALLBACK_TYPE_POST_OPAQUE
	e_post_op.stage_id = 1
	e_post_op.delta = Vector3(0.2, 0.0, 0.0)
	e_post_op.shared_log = shared_log

	var e_post_sky := Effects.StageOrderEffect.new()
	e_post_sky.effect_callback_type = CompositorEffect.EFFECT_CALLBACK_TYPE_POST_SKY
	e_post_sky.stage_id = 2
	e_post_sky.delta = Vector3(0.0, 0.2, 0.0)
	e_post_sky.shared_log = shared_log

	var e_pre_tr := Effects.StageOrderEffect.new()
	e_pre_tr.effect_callback_type = CompositorEffect.EFFECT_CALLBACK_TYPE_PRE_TRANSPARENT
	e_pre_tr.stage_id = 3
	e_pre_tr.delta = Vector3(0.0, 0.0, 0.2)
	e_pre_tr.shared_log = shared_log

	var e_post_tr := Effects.StageOrderEffect.new()
	e_post_tr.effect_callback_type = CompositorEffect.EFFECT_CALLBACK_TYPE_POST_TRANSPARENT
	e_post_tr.stage_id = 4
	e_post_tr.delta = Vector3(0.05, 0.05, 0.05)
	e_post_tr.shared_log = shared_log

	# Register out of stage order to confirm Godot dispatches by stage type.
	var effects_arr: Array[CompositorEffect] = [
		e_post_tr, e_pre_op, e_pre_tr, e_post_op, e_post_sky
	]
	_attach_effects(scene, effects_arr)

	var img := await _render_and_read(vp)

	var mtx: Mutex = shared_log["mutex"]
	mtx.lock()
	var frames_log: Array = shared_log["frames"].duplicate(true)
	var errs: Array[String] = []
	for e in shared_log["errors"]:
		errs.append(str(e))
	mtx.unlock()

	_check_effect_errors("stage_effect", errs)
	_expect_true("recorded_frames", frames_log.size() >= 2, "%d" % frames_log.size(), ">= 2")
	var expected_order := [0, 1, 2, 3, 4]
	for i in range(frames_log.size()):
		_expect_true(
			"stage_order_frame_%d" % i,
			frames_log[i] == expected_order,
			str(frames_log[i]),
			str(expected_order)
		)

	# Top-left: opaque + POST_OPAQUE (+0.2 R) + POST_SKY (+0.2 G) + PRE_TRANSPARENT (+0.2 B) + POST_TRANSPARENT (+0.05 all)
	_expect_rgb("top_left_opaque", img, 32, 16, Color(0.65, 0.35, 0.35))
	# Top-right: sky overwrites POST_OPAQUE -> sky + POST_SKY + PRE_TRANSPARENT + POST_TRANSPARENT
	_expect_rgb("top_right_sky", img, 96, 16, Color(0.15, 0.35, 0.45))
	# Bottom-left: 0.5 * (0.6, 0.3, 0.3) + (0.05, 0.05, 0.05) = (0.35, 0.20, 0.20)
	_expect_rgb("bottom_left_alpha_blend", img, 32, 48, Color(0.35, 0.20, 0.20))
	# Bottom-right: screen_texture captured after POST_SKY (0.1, 0.3, 0.2), then + POST_TRANSPARENT
	_expect_rgb("bottom_right_screen_copy", img, 96, 48, Color(0.15, 0.35, 0.25))

	await _dispose_scene(scene, effects_arr)
	return true


# ---------------------------------------------------------------------------
# 3. raster_in_effect
# ---------------------------------------------------------------------------

func _check_raster_in_effect() -> bool:
	var scene := _create_vp_3d(Vector2i(64, 64), true, Color(0, 0, 0, 1))
	var vp: SubViewport = scene["vp"]
	# Camera at z=5, near=1, far=11 -> reversed-Z ndc_z = 1 - ((5 - z) - 1) / 10.
	# Left quad at z=2 -> d=3 -> ndc_z = 0.8 (closer than effect's 0.6).
	# Middle quad at z=-2 -> d=7 -> ndc_z = 0.4 (farther than effect's 0.6).
	# Right strip: empty background -> ndc_z = 0.0 (farther than effect's 0.6).
	var col_near := Color(0.8, 0.1, 0.1)
	var col_far := Color(0.1, 0.1, 0.8)
	var col_effect := Color(0.1, 0.9, 0.2)

	vp.add_child(_make_quad(1.5, 4.0, _make_unshaded_mat(col_near), Vector3(-1.25, 0.0, 2.0)))
	vp.add_child(_make_quad(1.5, 4.0, _make_unshaded_mat(col_far), Vector3(0.25, 0.0, -2.0)))

	var eff := Effects.RasterDepthTestEffect.new()
	eff.draw_color = col_effect
	eff.draw_depth = 0.6
	_attach_effects(scene, [eff])

	var img := await _render_and_read(vp)

	eff.mutex.lock()
	var runs := eff.run_count
	var errs := eff.errors.duplicate()
	eff.mutex.unlock()
	_check_effect_errors("effect", errs)
	_expect_true("run_count", runs >= SETTLE_FRAMES, "%d" % runs, ">= %d" % SETTLE_FRAMES)

	_expect_rgb("near_quad_occludes_effect", img, 12, 32, col_near)
	_expect_rgb("effect_in_front_of_far_quad", img, 36, 32, col_effect)
	_expect_rgb("effect_over_empty_bg", img, 56, 32, col_effect)

	await _dispose_scene(scene, [eff])
	return true


# ---------------------------------------------------------------------------
# 4. read_depth
# ---------------------------------------------------------------------------

func _check_read_depth() -> bool:
	var scene := _create_vp_3d(Vector2i(64, 64), true, Color(0, 0, 0, 1))
	var vp: SubViewport = scene["vp"]
	# Camera at z=5, near=1, far=11 -> reversed-Z ndc_z = 1 - ((5 - z) - 1) / 10.
	# Left quad at z=3 -> d=2 -> depth = 0.9.
	# Middle quad at z=0 -> d=5 -> depth = 0.6.
	# Right strip: empty -> depth = 0.0.
	vp.add_child(_make_quad(1.4, 4.0, _make_unshaded_mat(Color(1, 0, 0)), Vector3(-1.3, 0.0, 3.0)))
	vp.add_child(_make_quad(1.4, 4.0, _make_unshaded_mat(Color(0, 1, 0)), Vector3(0.1, 0.0, 0.0)))

	var eff := Effects.ReadDepthEffect.new()
	_attach_effects(scene, [eff])

	var img := await _render_and_read(vp)

	eff.mutex.lock()
	var runs := eff.run_count
	var errs := eff.errors.duplicate()
	eff.mutex.unlock()
	_check_effect_errors("effect", errs)
	_expect_true("run_count", runs >= SETTLE_FRAMES, "%d" % runs, ">= %d" % SETTLE_FRAMES)

	var from_d := func(d: float) -> Color:
		return Color(d, 1.0 - d, d * 0.5)
	_expect_rgb("near_depth_0.9", img, 10, 32, from_d.call(0.9))
	_expect_rgb("mid_depth_0.6", img, 34, 32, from_d.call(0.6))
	_expect_rgb("bg_depth_0.0", img, 56, 32, from_d.call(0.0))

	await _dispose_scene(scene, [eff])
	return true


# ---------------------------------------------------------------------------
# 5. buffers_and_context
# ---------------------------------------------------------------------------

func _check_buffers_and_context() -> bool:
	var scene := _create_vp_3d(Vector2i(64, 32), true)
	var vp: SubViewport = scene["vp"]

	var col_phase1 := Color(0.25, 0.50, 0.75, 1.0)
	var col_phase2 := Color(0.80, 0.30, 0.10, 1.0)
	var col_phase3 := Color(0.10, 0.90, 0.40, 1.0)

	var eff := Effects.BuffersContextEffect.new()
	eff.init_color = col_phase1
	_attach_effects(scene, [eff])

	# Phase 1: initial creation and persistence across frames.
	var img1 := await _render_and_read(vp, SETTLE_FRAMES)
	eff.mutex.lock()
	var creations_1 := eff.creations
	var reused_1 := eff.reused_frames
	var rid_1 := eff.last_rid
	var size_1 := eff.last_tex_size
	eff.mutex.unlock()

	_expect_true("phase1_created_once", creations_1 == 1, "%d" % creations_1, "1")
	_expect_true("phase1_reused", reused_1 >= 2, "%d" % reused_1, ">= 2")
	_expect_true("phase1_size", size_1 == Vector2i(64, 32), str(size_1), "(64, 32)")
	_expect_rgb("phase1_pixel", img1, 32, 16, col_phase1)

	# Phase 2: resize viewport -> context buffer must be recreated at new size.
	eff.mutex.lock()
	eff.init_color = col_phase2
	eff.mutex.unlock()
	vp.size = Vector2i(48, 48)

	var img2 := await _render_and_read(vp, SETTLE_FRAMES)
	eff.mutex.lock()
	var creations_2 := eff.creations
	var rid_2 := eff.last_rid
	var size_2 := eff.last_tex_size
	eff.mutex.unlock()

	_expect_true("phase2_recreated_on_resize", creations_2 == 2, "%d" % creations_2, "2")
	_expect_true("phase2_new_size", size_2 == Vector2i(48, 48), str(size_2), "(48, 48)")
	_expect_true("phase2_image_size", img2.get_size() == Vector2i(48, 48), str(img2.get_size()), "(48, 48)")
	_expect_rgb("phase2_pixel", img2, 24, 24, col_phase2)

	# Phase 3: explicit clear_context removes the texture and forces fresh creation.
	eff.mutex.lock()
	eff.init_color = col_phase3
	eff.request_clear = true
	eff.mutex.unlock()

	var img3 := await _render_and_read(vp, SETTLE_FRAMES)
	eff.mutex.lock()
	var creations_3 := eff.creations
	var clear_ok := eff.clear_removed_texture
	var errs := eff.errors.duplicate()
	eff.mutex.unlock()

	_check_effect_errors("effect", errs)
	_expect_true("phase3_clear_removed", clear_ok, str(clear_ok), "true")
	_expect_true("phase3_recreated_after_clear", creations_3 == 3, "%d" % creations_3, "3")
	_expect_rgb("phase3_pixel", img3, 24, 24, col_phase3)
	_expect_true("rid1_valid", rid_1.is_valid(), str(rid_1), "valid RID")
	_expect_true("rid2_valid", rid_2.is_valid(), str(rid_2), "valid RID")

	await _dispose_scene(scene, [eff])
	return true


# ---------------------------------------------------------------------------
# 6. texture_2d_rd
# ---------------------------------------------------------------------------

const _TEX2D_COMPUTE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image2D out_img;
layout(push_constant, std430) uniform Params {
	vec4 col;
} params;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(out_img);
	if (p.x >= sz.x || p.y >= sz.y) {
		return;
	}
	imageStore(out_img, p, params.col);
}
"""

const _TEX2DA_COMPUTE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image2DArray out_img;
layout(push_constant, std430) uniform Params {
	float step_v;
	float _p0;
	float _p1;
	float _p2;
} params;
void main() {
	ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
	ivec3 sz = imageSize(out_img);
	if (p.x >= sz.x || p.y >= sz.y || p.z >= sz.z) {
		return;
	}
	float l = float(p.z);
	vec4 col = vec4(0.15 + 0.25 * l, params.step_v, 0.8 - 0.2 * l, 1.0);
	imageStore(out_img, p, col);
}
"""

const _TEX3D_COMPUTE := """#version 450
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image3D out_img;
layout(push_constant, std430) uniform Params {
	float step_v;
	float _p0;
	float _p1;
	float _p2;
} params;
void main() {
	ivec3 p = ivec3(gl_GlobalInvocationID.xyz);
	ivec3 sz = imageSize(out_img);
	if (p.x >= sz.x || p.y >= sz.y || p.z >= sz.z) {
		return;
	}
	float z = float(p.z);
	vec4 col = vec4(params.step_v, 0.15 + 0.2 * z, 0.9 - 0.2 * z, 1.0);
	imageStore(out_img, p, col);
}
"""


func _check_texture_2d_rd() -> bool:
	var state := {
		"mutex": Mutex.new(),
		"ready": false,
		"tex2d": RID(),
		"tex2da": RID(),
		"tex3d": RID(),
		"sh2d": RID(),
		"p2d": RID(),
		"sh2da": RID(),
		"p2da": RID(),
		"sh3d": RID(),
		"p3d": RID(),
		"owned": [] as Array[RID],
		"errors": [] as Array[String],
	}

	var init_rd := func() -> void:
		var rd := RenderingServer.get_rendering_device()
		var errs: Array[String] = []
		var sh2d := Effects.compile_compute(rd, _TEX2D_COMPUTE, errs)
		var sh2da := Effects.compile_compute(rd, _TEX2DA_COMPUTE, errs)
		var sh3d := Effects.compile_compute(rd, _TEX3D_COMPUTE, errs)
		if not errs.is_empty():
			state["mutex"].lock()
			state["errors"].append_array(errs)
			state["ready"] = true
			state["mutex"].unlock()
			return

		var p2d := rd.compute_pipeline_create(sh2d)
		var p2da := rd.compute_pipeline_create(sh2da)
		var p3d := rd.compute_pipeline_create(sh3d)

		var f2d := RDTextureFormat.new()
		f2d.texture_type = RenderingDevice.TEXTURE_TYPE_2D
		f2d.width = 16
		f2d.height = 16
		f2d.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
		f2d.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
		var tex2d := rd.texture_create(f2d, RDTextureView.new())

		var f2da := RDTextureFormat.new()
		f2da.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
		f2da.width = 16
		f2da.height = 16
		f2da.array_layers = 3
		f2da.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
		f2da.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
		var tex2da := rd.texture_create(f2da, RDTextureView.new())

		var f3d := RDTextureFormat.new()
		f3d.texture_type = RenderingDevice.TEXTURE_TYPE_3D
		f3d.width = 8
		f3d.height = 8
		f3d.depth = 4
		f3d.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
		f3d.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
		var tex3d := rd.texture_create(f3d, RDTextureView.new())

		state["mutex"].lock()
		state["sh2d"] = sh2d
		state["p2d"] = p2d
		state["sh2da"] = sh2da
		state["p2da"] = p2da
		state["sh3d"] = sh3d
		state["p3d"] = p3d
		state["tex2d"] = tex2d
		state["tex2da"] = tex2da
		state["tex3d"] = tex3d
		state["owned"].append_array([sh2d, p2d, sh2da, p2da, sh3d, p3d, tex2d, tex2da, tex3d])
		state["ready"] = true
		state["mutex"].unlock()

	var update_rd := func(step_idx: int) -> void:
		var rd := RenderingServer.get_rendering_device()
		if not (state["tex2d"] as RID).is_valid():
			return
		var sv := 0.1 * float(step_idx)
		var col2d := Color(0.9 - sv * 0.5, sv, 0.2 + sv * 0.5, 1.0)

		var u2d := UniformSetCacheRD.get_cache(state["sh2d"], 0, [Effects.uniform_image(0, state["tex2d"])])
		var u2da := UniformSetCacheRD.get_cache(state["sh2da"], 0, [Effects.uniform_image(0, state["tex2da"])])
		var u3d := UniformSetCacheRD.get_cache(state["sh3d"], 0, [Effects.uniform_image(0, state["tex3d"])])

		var pc2d := PackedFloat32Array([col2d.r, col2d.g, col2d.b, 1.0]).to_byte_array()
		var pc_sv := PackedFloat32Array([sv, 0.0, 0.0, 0.0]).to_byte_array()

		var cl := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl, state["p2d"])
		rd.compute_list_bind_uniform_set(cl, u2d, 0)
		rd.compute_list_set_push_constant(cl, pc2d, pc2d.size())
		rd.compute_list_dispatch(cl, 2, 2, 1)

		rd.compute_list_bind_compute_pipeline(cl, state["p2da"])
		rd.compute_list_bind_uniform_set(cl, u2da, 0)
		rd.compute_list_set_push_constant(cl, pc_sv, pc_sv.size())
		rd.compute_list_dispatch(cl, 2, 2, 3)

		rd.compute_list_bind_compute_pipeline(cl, state["p3d"])
		rd.compute_list_bind_uniform_set(cl, u3d, 0)
		rd.compute_list_set_push_constant(cl, pc_sv, pc_sv.size())
		rd.compute_list_dispatch(cl, 2, 2, 1)
		rd.compute_list_end()

	RenderingServer.call_on_render_thread(init_rd)
	while true:
		state["mutex"].lock()
		var is_ready: bool = state["ready"]
		state["mutex"].unlock()
		if is_ready:
			break
		await RenderingServer.frame_post_draw

	if not (state["errors"] as Array).is_empty():
		_check_effect_errors("rd_init", state["errors"])
		return true

	var tex2d_rd := Texture2DRD.new()
	tex2d_rd.texture_rd_rid = state["tex2d"]

	var tex2da_rd := Texture2DArrayRD.new()
	tex2da_rd.texture_rd_rid = state["tex2da"]

	var tex3d_rd := Texture3DRD.new()
	tex3d_rd.texture_rd_rid = state["tex3d"]

	var vp := _create_vp_2d(Vector2i(128, 60), false)

	# Left strip [0..32): ordinary TextureRect using default canvas material.
	var tr := TextureRect.new()
	tr.position = Vector2(0, 0)
	tr.size = Vector2(32, 60)
	tr.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	tr.stretch_mode = TextureRect.STRETCH_SCALE
	tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	tr.texture = tex2d_rd
	vp.add_child(tr)

	# Middle strip [32..64): ShaderMaterial sampling Texture2DArrayRD (3 horizontal bands).
	var mat_2da := _make_mat("""
shader_type canvas_item;
render_mode unshaded;
uniform sampler2DArray arr_tex : filter_nearest, repeat_disable;
void fragment() {
	float layer = clamp(floor(UV.y * 3.0), 0.0, 2.0);
	COLOR = texture(arr_tex, vec3(UV.x, fract(UV.y * 3.0), layer));
}
""")
	mat_2da.set_shader_parameter("arr_tex", tex2da_rd)
	var cr_2da := ColorRect.new()
	cr_2da.position = Vector2(32, 0)
	cr_2da.size = Vector2(32, 60)
	cr_2da.material = mat_2da
	vp.add_child(cr_2da)

	# Right strip [64..128): ShaderMaterial sampling Texture3DRD (4 vertical slices).
	var mat_3d := _make_mat("""
shader_type canvas_item;
render_mode unshaded;
uniform sampler3D vol_tex : filter_nearest, repeat_disable;
void fragment() {
	float sl = clamp(floor(UV.x * 4.0), 0.0, 3.0);
	float z = (sl + 0.5) / 4.0;
	COLOR = texture(vol_tex, vec3(fract(UV.x * 4.0), UV.y, z));
}
""")
	mat_3d.set_shader_parameter("vol_tex", tex3d_rd)
	var cr_3d := ColorRect.new()
	cr_3d.position = Vector2(64, 0)
	cr_3d.size = Vector2(64, 60)
	cr_3d.material = mat_3d
	vp.add_child(cr_3d)

	# Update every frame for steps 1..3, then settle at step 3 and readback.
	for s in [1, 2, 3]:
		RenderingServer.call_on_render_thread(update_rd.bind(s))
		await RenderingServer.frame_post_draw
	var img_a := await _render_and_read(vp, SETTLE_FRAMES)

	var verify_step := func(tag: String, img: Image, step_idx: int) -> void:
		var sv := 0.1 * float(step_idx)
		_expect_rgb(tag + "_2d", img, 16, 30, Color(0.9 - sv * 0.5, sv, 0.2 + sv * 0.5), TOL_8BIT)
		for layer in range(3):
			var cy := layer * 20 + 10
			var exp_a := Color(0.15 + 0.25 * float(layer), sv, 0.8 - 0.2 * float(layer))
			_expect_rgb("%s_2darray_l%d" % [tag, layer], img, 48, cy, exp_a, TOL_8BIT)
		for z in range(4):
			var cx := 64 + z * 16 + 8
			var exp_3 := Color(sv, 0.15 + 0.2 * float(z), 0.9 - 0.2 * float(z))
			_expect_rgb("%s_3d_z%d" % [tag, z], img, cx, 30, exp_3, TOL_8BIT)

	verify_step.call("step3", img_a, 3)

	# Continue updating every frame for steps 4..7, then settle at step 7 and readback.
	for s in [4, 5, 6, 7]:
		RenderingServer.call_on_render_thread(update_rd.bind(s))
		await RenderingServer.frame_post_draw
	var img_b := await _render_and_read(vp, SETTLE_FRAMES)
	verify_step.call("step7", img_b, 7)

	# Detach RD RIDs from Texture*RD before freeing them on the render thread.
	tex2d_rd.texture_rd_rid = RID()
	tex2da_rd.texture_rd_rid = RID()
	tex3d_rd.texture_rd_rid = RID()
	await _dispose_vp(vp)
	await RenderingServer.frame_post_draw
	RenderingServer.call_on_render_thread(func() -> void:
		Effects.free_rids(RenderingServer.get_rendering_device(), state["owned"])
	)
	await RenderingServer.frame_post_draw
	return true


# ---------------------------------------------------------------------------
# 7. async_readback
# ---------------------------------------------------------------------------

const _FILL_BUF_CODE := """#version 450
layout(local_size_x = 16, local_size_y = 1, local_size_z = 1) in;
layout(std430, set = 0, binding = 0) writeonly buffer OutBuf {
	uint vals[16];
} out_buf;
layout(push_constant, std430) uniform Params {
	uint tag;
	uint _p0;
	uint _p1;
	uint _p2;
} params;
void main() {
	uint i = gl_GlobalInvocationID.x;
	if (i >= 16u) {
		return;
	}
	out_buf.vals[i] = params.tag * 0x01010101u + i * 17u + 3u;
}
"""

const _FILL_TEX_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba8, set = 0, binding = 0) uniform writeonly image2D out_img;
layout(push_constant, std430) uniform Params {
	uint tag;
	uint _p0;
	uint _p1;
	uint _p2;
} params;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(out_img);
	if (p.x >= sz.x || p.y >= sz.y) {
		return;
	}
	vec4 c = vec4(
		float((params.tag * 40u + uint(p.x) * 7u) & 255u) / 255.0,
		float((params.tag * 25u + uint(p.y) * 11u) & 255u) / 255.0,
		float((params.tag * 13u + uint(p.x + p.y) * 5u) & 255u) / 255.0,
		1.0
	);
	imageStore(out_img, p, c);
}
"""


func _check_async_readback() -> bool:
	const NUM_BUFS := 4
	const NUM_TEXS := 4
	const TOTAL_REQS := NUM_BUFS + 2 + NUM_TEXS # 4 buffers + 2 snapshots of a mutated buffer + 4 textures

	var st := {
		"mutex": Mutex.new(),
		"counts": {},
		"results": {},
		"expected": {},
		"arrived": 0,
		"owned": [] as Array[RID],
		"errors": [] as Array[String],
	}

	var make_buf_expected := func(tag: int) -> PackedByteArray:
		var out := PackedByteArray()
		out.resize(64)
		for i in range(16):
			out.encode_u32(i * 4, (tag * 0x01010101 + i * 17 + 3) & 0xFFFFFFFF)
		return out

	var make_tex_expected := func(tag: int) -> PackedByteArray:
		var out := PackedByteArray()
		out.resize(8 * 8 * 4)
		for y in range(8):
			for x in range(8):
				var idx := (y * 8 + x) * 4
				out[idx + 0] = (tag * 40 + x * 7) & 255
				out[idx + 1] = (tag * 25 + y * 11) & 255
				out[idx + 2] = (tag * 13 + (x + y) * 5) & 255
				out[idx + 3] = 255
		return out

	var on_data := func(data: PackedByteArray, req_id: String) -> void:
		st["mutex"].lock()
		var prev: int = st["counts"].get(req_id, 0)
		st["counts"][req_id] = prev + 1
		if prev == 0:
			st["arrived"] += 1
		st["results"][req_id] = data
		st["mutex"].unlock()

	var launch := func() -> void:
		var rd := RenderingServer.get_rendering_device()
		var errs: Array[String] = []
		var sh_buf := Effects.compile_compute(rd, _FILL_BUF_CODE, errs)
		var sh_tex := Effects.compile_compute(rd, _FILL_TEX_CODE, errs)
		if not errs.is_empty():
			st["mutex"].lock()
			st["errors"].append_array(errs)
			st["mutex"].unlock()
			return
		var p_buf := rd.compute_pipeline_create(sh_buf)
		var p_tex := rd.compute_pipeline_create(sh_tex)
		st["owned"].append_array([sh_buf, p_buf, sh_tex, p_tex])

		var zeros_b := PackedByteArray()
		zeros_b.resize(64)
		zeros_b.fill(0)

		# 4 separate buffers in flight at once.
		for i in range(NUM_BUFS):
			var tag := 10 + i
			var req_id := "buf_%d" % i
			var buf := rd.storage_buffer_create(64, zeros_b)
			st["owned"].append(buf)
			var uset := UniformSetCacheRD.get_cache(sh_buf, 0, [Effects.uniform_storage_buffer(0, buf)])
			var pc := PackedInt32Array([tag, 0, 0, 0]).to_byte_array()
			var cl := rd.compute_list_begin()
			rd.compute_list_bind_compute_pipeline(cl, p_buf)
			rd.compute_list_bind_uniform_set(cl, uset, 0)
			rd.compute_list_set_push_constant(cl, pc, pc.size())
			rd.compute_list_dispatch(cl, 1, 1, 1)
			rd.compute_list_end()

			st["mutex"].lock()
			st["expected"][req_id] = make_buf_expected.call(tag)
			st["mutex"].unlock()
			var err := rd.buffer_get_data_async(buf, on_data.bind(req_id))
			if err != OK:
				st["mutex"].lock()
				st["errors"].append("%s: buffer_get_data_async returned %d" % [req_id, err])
				st["mutex"].unlock()

		# 1 buffer mutated between two async readback requests in the same frame.
		var mut_buf := rd.storage_buffer_create(64, zeros_b)
		st["owned"].append(mut_buf)
		var u_mut := UniformSetCacheRD.get_cache(sh_buf, 0, [Effects.uniform_storage_buffer(0, mut_buf)])
		for step in range(2):
			var tag := 30 + step
			var req_id := "buf_mut_%d" % step
			var pc := PackedInt32Array([tag, 0, 0, 0]).to_byte_array()
			var cl := rd.compute_list_begin()
			rd.compute_list_bind_compute_pipeline(cl, p_buf)
			rd.compute_list_bind_uniform_set(cl, u_mut, 0)
			rd.compute_list_set_push_constant(cl, pc, pc.size())
			rd.compute_list_dispatch(cl, 1, 1, 1)
			rd.compute_list_end()

			st["mutex"].lock()
			st["expected"][req_id] = make_buf_expected.call(tag)
			st["mutex"].unlock()
			var err := rd.buffer_get_data_async(mut_buf, on_data.bind(req_id))
			if err != OK:
				st["mutex"].lock()
				st["errors"].append("%s: buffer_get_data_async returned %d" % [req_id, err])
				st["mutex"].unlock()

		# 4 separate textures in flight at once.
		var tfmt := RDTextureFormat.new()
		tfmt.width = 8
		tfmt.height = 8
		tfmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
		tfmt.usage_bits = RenderingDevice.TEXTURE_USAGE_STORAGE_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
		for i in range(NUM_TEXS):
			var tag := 1 + i
			var req_id := "tex_%d" % i
			var tex := rd.texture_create(tfmt, RDTextureView.new())
			st["owned"].append(tex)
			var uset := UniformSetCacheRD.get_cache(sh_tex, 0, [Effects.uniform_image(0, tex)])
			var pc := PackedInt32Array([tag, 0, 0, 0]).to_byte_array()
			var cl := rd.compute_list_begin()
			rd.compute_list_bind_compute_pipeline(cl, p_tex)
			rd.compute_list_bind_uniform_set(cl, uset, 0)
			rd.compute_list_set_push_constant(cl, pc, pc.size())
			rd.compute_list_dispatch(cl, 1, 1, 1)
			rd.compute_list_end()

			st["mutex"].lock()
			st["expected"][req_id] = make_tex_expected.call(tag)
			st["mutex"].unlock()
			var err := rd.texture_get_data_async(tex, 0, on_data.bind(req_id))
			if err != OK:
				st["mutex"].lock()
				st["errors"].append("%s: texture_get_data_async returned %d" % [req_id, err])
				st["mutex"].unlock()

	RenderingServer.call_on_render_thread(launch)

	var waited := 0
	while waited < 120:
		await RenderingServer.frame_post_draw
		waited += 1
		st["mutex"].lock()
		var done: bool = st["arrived"] >= TOTAL_REQS or not st["errors"].is_empty()
		st["mutex"].unlock()
		if done:
			break

	# Pump extra frames to confirm no callback fires more than once.
	for _i in range(6):
		await RenderingServer.frame_post_draw

	st["mutex"].lock()
	var errs: Array[String] = st["errors"].duplicate()
	var expected_map: Dictionary = st["expected"].duplicate()
	var counts_map: Dictionary = st["counts"].duplicate()
	var results_map: Dictionary = st["results"].duplicate()
	st["mutex"].unlock()

	_check_effect_errors("async_launch", errs)
	_expect_true("total_requests", expected_map.size() == TOTAL_REQS, "%d" % expected_map.size(), "%d" % TOTAL_REQS)

	for req_id in expected_map.keys():
		var cnt: int = counts_map.get(req_id, 0)
		_expect_true(req_id + "_call_count", cnt == 1, "%d" % cnt, "1")
		if cnt >= 1:
			var got: PackedByteArray = results_map[req_id]
			var exp: PackedByteArray = expected_map[req_id]
			var mismatch := ""
			if got.size() != exp.size():
				mismatch = "%d bytes" % got.size()
			else:
				for b in range(exp.size()):
					if got[b] != exp[b]:
						mismatch = "0x%02x at byte %d (exp 0x%02x)" % [got[b], b, exp[b]]
						break
			_expect_true(req_id + "_data", mismatch.is_empty(), mismatch, "exact match (%d bytes)" % exp.size())

	RenderingServer.call_on_render_thread(func() -> void:
		Effects.free_rids(RenderingServer.get_rendering_device(), st["owned"])
	)
	await RenderingServer.frame_post_draw
	return true


# ---------------------------------------------------------------------------
# 8. ping_pong
# ---------------------------------------------------------------------------

func _check_ping_pong() -> bool:
	const G := Effects.PingPongEffect.GRID
	const STEPS := Effects.PingPongEffect.TOTAL_STEPS

	# Initial 8x8 RGBA16F grid with distinct impulses and ramps.
	var grid_a: Array[Color] = []
	grid_a.resize(G * G)
	var init_img := Image.create_empty(G, G, false, Image.FORMAT_RGBAH)
	for y in range(G):
		for x in range(G):
			var r := 0.0
			var g := 0.0
			var b := 0.0
			if x == 2 and y == 3:
				r = 1.0
			if x == 5 and y == 4:
				g = 1.0
			if x == 1 or y == 6:
				r += 0.25
			if x == 6 or y == 1:
				g += 0.25
			b = float((x + y) % 4) * 0.0625
			var c := Color(r, g, b, 1.0)
			grid_a[y * G + x] = c
			init_img.set_pixel(x, y, c)

	# Compute the exact same 20 ping-pong steps in GDScript.
	var cur := grid_a.duplicate()
	var nxt: Array[Color] = []
	nxt.resize(G * G)
	for s in range(STEPS):
		var add_b := float((s % 4) + 1) * 0.015625
		for y in range(G):
			for x in range(G):
				var c: Color = cur[y * G + x]
				var l: Color = cur[y * G + maxi(x - 1, 0)]
				var r: Color = cur[y * G + mini(x + 1, G - 1)]
				var u: Color = cur[maxi(y - 1, 0) * G + x]
				var d: Color = cur[mini(y + 1, G - 1) * G + x]
				var nr := 0.5 * c.r + 0.125 * (l.r + r.r + u.r + d.r)
				var ng := 0.5 * c.g + 0.125 * (l.g + r.g + u.g + d.g)
				var nb := minf(0.5 * c.b + 0.125 * (l.b + r.b + u.b + d.b) + add_b, 1.0)
				nxt[y * G + x] = Color(nr, ng, nb, 1.0)
		var tmp := cur
		cur = nxt
		nxt = tmp

	var scene := _create_vp_3d(Vector2i(G * 4, G * 4), true)
	var vp: SubViewport = scene["vp"]

	var eff := Effects.PingPongEffect.new()
	eff.initial_bytes = init_img.get_data()
	_attach_effects(scene, [eff])

	# Run until all 20 ping-pong steps complete.
	var waited := 0
	while waited < 120:
		await RenderingServer.frame_post_draw
		waited += 1
		eff.mutex.lock()
		var done_steps := eff.steps_done
		eff.mutex.unlock()
		if done_steps >= STEPS:
			break

	var img := await _render_and_read(vp, SETTLE_FRAMES)

	eff.mutex.lock()
	var final_steps := eff.steps_done
	var errs := eff.errors.duplicate()
	eff.mutex.unlock()
	_check_effect_errors("effect", errs)
	_expect_true("steps_completed", final_steps == STEPS, "%d" % final_steps, "%d" % STEPS)

	var max_diff := 0.0
	var worst_desc := ""
	for y in range(G):
		for x in range(G):
			var got := img.get_pixel(x * 4 + 2, y * 4 + 2)
			var exp: Color = cur[y * G + x]
			var diff := _max_channel_diff(got, exp)
			if diff > max_diff:
				max_diff = diff
				worst_desc = "cell (%d,%d) got (%.4f,%.4f,%.4f) exp (%.4f,%.4f,%.4f)" % [
					x, y, got.r, got.g, got.b, exp.r, exp.g, exp.b
				]
	_expect_true("grid_64_cells", max_diff <= TOL_HDR, "max_diff=%.5f (%s)" % [max_diff, worst_desc], "<= %.4f" % TOL_HDR)

	await _dispose_scene(scene, [eff])
	return true


# ---------------------------------------------------------------------------
# 9. indirect
# ---------------------------------------------------------------------------

func _check_indirect() -> bool:
	var scene := _create_vp_3d(Vector2i(64, 64), true, Color(0, 0, 0, 1))
	var vp: SubViewport = scene["vp"]

	var base_col := Color(0.4, 0.2, 0.1)
	vp.add_child(_make_quad(4.0, 4.0, _make_unshaded_mat(base_col), Vector3(0.0, 0.0, 0.0)))

	var eff := Effects.IndirectEffect.new()
	_attach_effects(scene, [eff])

	var img := await _render_and_read(vp)

	eff.mutex.lock()
	var runs := eff.run_count
	var errs := eff.errors.duplicate()
	eff.mutex.unlock()
	_check_effect_errors("effect", errs)
	_expect_true("run_count", runs >= SETTLE_FRAMES, "%d" % runs, ">= %d" % SETTLE_FRAMES)

	# Top-left (0..32, 0..32): written by compute_list_dispatch_indirect (4x4 groups of 8x8).
	_expect_rgb("dispatch_indirect_top_left", img, 16, 16, Color(0.2, 0.7, 0.9))
	# Bottom-left (0..32, 32..64): untouched by indirect dispatch, retains base quad.
	_expect_rgb("untouched_bottom_left", img, 16, 48, base_col)
	# Right half (32..64, 0..64): drawn by draw_list_draw_indirect in the same frame.
	_expect_rgb("draw_indirect_top_right", img, 48, 16, Color(0.9, 0.5, 0.1))
	_expect_rgb("draw_indirect_bottom_right", img, 48, 48, Color(0.9, 0.5, 0.1))

	await _dispose_scene(scene, [eff])
	return true


# ---------------------------------------------------------------------------
# 10. push_constants_and_sets
# ---------------------------------------------------------------------------

func _check_push_constants_and_sets() -> bool:
	var scene := _create_vp_3d(Vector2i(64, 16), true)
	var vp: SubViewport = scene["vp"]

	var palettes: Array[Color] = [
		Color(0.8, 0.1, 0.1),
		Color(0.2, 0.7, 0.2),
		Color(0.5, 0.3, 0.4),
		Color(0.9, 0.6, 0.1),
	]
	var tile_scales: Array[float] = [0.25, 0.5, 0.75, 1.0, 0.4, 0.6, 0.8, 0.9]
	var tile_adds: Array[float] = [0.05, 0.10, 0.15, 0.20, 0.25, 0.30, 0.35, 0.40]

	var init_base := Color(0.10, 0.15, 0.05)
	var chain_weights: Array[Vector3] = [
		Vector3(0.5, 0.8, 0.6),
		Vector3(0.9, 0.5, 0.7),
		Vector3(0.7, 0.6, 0.8),
	]
	var chain_adds: Array[Vector3] = [
		Vector3(0.20, 0.05, 0.10),
		Vector3(0.05, 0.25, 0.05),
		Vector3(0.15, 0.10, 0.20),
		Vector3(0.10, 0.15, 0.08),
		Vector3(0.08, 0.12, 0.14),
	]

	var eff := Effects.PushConstantsSetsEffect.new()
	eff.palettes = palettes
	eff.tile_scales = tile_scales
	eff.tile_adds = tile_adds
	eff.chain_init_base = init_base
	eff.chain_weights = chain_weights
	eff.chain_adds = chain_adds
	_attach_effects(scene, [eff])

	var img := await _render_and_read(vp)

	eff.mutex.lock()
	var runs := eff.run_count
	var errs := eff.errors.duplicate()
	eff.mutex.unlock()
	_check_effect_errors("effect", errs)
	_expect_true("run_count", runs >= SETTLE_FRAMES, "%d" % runs, ">= %d" % SETTLE_FRAMES)

	# Part A: 8 disjoint tiles without barriers.
	for i in range(8):
		var pal := palettes[i % palettes.size()]
		var exp := Color(pal.r * tile_scales[i], pal.g, pal.b + tile_adds[i])
		_expect_rgb("nobarrier_tile_%d" % i, img, i * 8 + 4, 4, exp)

	# Part B: 8 lanes after 5 dependent barrier-separated steps.
	for lane in range(8):
		var lv := float(lane) * 0.05
		var v := Vector3(init_base.r + lv, init_base.g + lv * 0.5, init_base.b)
		for k in range(chain_adds.size()):
			var w := chain_weights[k % chain_weights.size()]
			var a := chain_adds[k]
			v = Vector3(v.x * w.x + a.x, v.y * w.y + a.y, v.z * w.z + a.z)
		_expect_rgb("barrier_lane_%d" % lane, img, lane * 8 + 4, 12, Color(v.x, v.y, v.z))

	await _dispose_scene(scene, [eff])
	return true


# ---------------------------------------------------------------------------
# 11. msaa_effect
# ---------------------------------------------------------------------------

func _check_msaa_effect() -> bool:
	var scene := _create_vp_3d(Vector2i(32, 32), true, Color(0, 0, 0, 1), Viewport.MSAA_4X)
	var vp: SubViewport = scene["vp"]
	var cam: Camera3D = scene["cam"]
	cam.size = 2.0 # world x, y in [-1, +1] maps to 32x32 pixels.

	# Diagonal white triangle covering lower-left half (y <= -x in world -> pixel y >= x).
	# Diagonal edge passes right through pixel (16, 16) for partial 4x MSAA coverage.
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = PackedVector3Array([
		Vector3(-1.0,  1.0, 0.0),
		Vector3( 1.0, -1.0, 0.0),
		Vector3(-1.0, -1.0, 0.0),
	])
	var tri_mesh := ArrayMesh.new()
	tri_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	var mi := MeshInstance3D.new()
	mi.mesh = tri_mesh
	mi.material_override = _make_unshaded_mat(Color(1.0, 1.0, 1.0))
	vp.add_child(mi)

	# Effect 1 (POST_OPAQUE, access_resolved_color=true): probes the mid-frame MSAA resolve.
	var probe := Effects.MsaaPostOpaqueProbeEffect.new()

	# Effect 2 (POST_TRANSPARENT, access_resolved_color=true): transforms the resolved color.
	var eff := Effects.AffineColorEffect.new()
	eff.access_resolved_color = true
	eff.use_resolved_name = true
	eff.scale = Vector3(-0.6, 0.5, 0.4)
	eff.bias = Vector3(0.8, 0.25, 0.1)

	_attach_effects(scene, [probe, eff])

	var img := await _render_and_read(vp)

	# Read back the POST_OPAQUE probe buffer via async readback to verify
	# access_resolved_color resolved the 4x MSAA buffer before POST_OPAQUE too.
	var probe_state := {"mutex": Mutex.new(), "done": false, "data": PackedByteArray()}
	RenderingServer.call_on_render_thread(func() -> void:
		var rd := RenderingServer.get_rendering_device()
		if probe.probe_buf.is_valid():
			rd.buffer_get_data_async(probe.probe_buf, func(bytes: PackedByteArray) -> void:
				probe_state["mutex"].lock()
				probe_state["data"] = bytes
				probe_state["done"] = true
				probe_state["mutex"].unlock()
			)
		else:
			probe_state["mutex"].lock()
			probe_state["done"] = true
			probe_state["mutex"].unlock()
	)
	var waited := 0
	while waited < 120:
		await RenderingServer.frame_post_draw
		waited += 1
		probe_state["mutex"].lock()
		var is_done: bool = probe_state["done"]
		probe_state["mutex"].unlock()
		if is_done:
			break

	eff.mutex.lock()
	var eff_msaa := eff.last_msaa
	var eff_samples := eff.last_samples
	var eff_errs := eff.errors.duplicate()
	eff.mutex.unlock()

	probe.mutex.lock()
	var probe_errs := probe.errors.duplicate()
	probe.mutex.unlock()

	_check_effect_errors("post_opaque_probe", probe_errs)
	_check_effect_errors("post_transparent", eff_errs)
	_expect_true("msaa_mode", eff_msaa == RenderingServer.VIEWPORT_MSAA_4X, "%d" % eff_msaa, "%d" % RenderingServer.VIEWPORT_MSAA_4X)
	_expect_true("texture_samples", eff_samples == RenderingDevice.TEXTURE_SAMPLES_4, "%d" % eff_samples, "%d" % RenderingDevice.TEXTURE_SAMPLES_4)

	# Verify POST_OPAQUE resolved samples.
	probe_state["mutex"].lock()
	var pdata: PackedByteArray = probe_state["data"]
	probe_state["mutex"].unlock()
	_expect_true("post_opaque_probe_size", pdata.size() == 48, "%d" % pdata.size(), "48")
	if pdata.size() == 48:
		var s_in := Color(pdata.decode_float(0), pdata.decode_float(4), pdata.decode_float(8))
		var s_out := Color(pdata.decode_float(16), pdata.decode_float(20), pdata.decode_float(24))
		var s_edge := Color(pdata.decode_float(32), pdata.decode_float(36), pdata.decode_float(40))
		_expect_color_eq("post_opaque_resolved_inside", s_in, Color(1.0, 1.0, 1.0))
		_expect_color_eq("post_opaque_resolved_outside", s_out, Color(0.0, 0.0, 0.0))
		_expect_true(
			"post_opaque_resolved_edge",
			s_edge.r > 0.05 and s_edge.r < 0.95,
			"%.4f" % s_edge.r,
			"strictly in (0.05, 0.95)"
		)

	# Verify POST_TRANSPARENT transformed the resolved 4x MSAA colour.
	# Inside white (1,1,1) -> (0.2, 0.75, 0.5); outside black (0,0,0) -> (0.8, 0.25, 0.1).
	_expect_rgb("resolved_interior", img, 6, 24, Color(0.2, 0.75, 0.5))
	_expect_rgb("resolved_exterior", img, 24, 6, Color(0.8, 0.25, 0.1))

	# Edge pixel at (16, 16): resolved coverage m in (0.05, 0.95), then transformed.
	var edge := img.get_pixel(16, 16)
	var m := (0.8 - edge.r) / 0.6
	_expect_true("resolved_edge_coverage", m > 0.05 and m < 0.95, "%.4f" % m, "strictly in (0.05, 0.95)")
	_expect_color_eq(
		"resolved_edge_formula",
		edge,
		Color(0.8 - 0.6 * m, 0.25 + 0.5 * m, 0.1 + 0.4 * m)
	)

	await _dispose_scene(scene, [probe, eff])
	return true
