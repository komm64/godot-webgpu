extends Node
## Resource lifetime checks under the Forward+ renderer.
## Exercises creating, modifying, replacing, and freeing textures, shaders,
## materials, meshes, viewports, scenes, lights, particles, and RenderingDevice
## resources while drawing, then verifies deterministic readback output.

const TITLE := "Resource lifetime"
const TOL_8BIT := 2.0 / 255.0 + 0.0002
const TOL_HDR := 0.01
const SETTLE_FRAMES := 5
const ASYNC_WAIT_SECONDS := 30

var _failed_checks: Array[String] = []
var _current_name := ""
var _current_errors: Array[String] = []
var _current_assertions := 0

# Async state used by rd_resources on the render thread.
var _rd_expected := 0
var _rd_completed := 0
var _rd_setup_done := false
var _rd_done := false
var _rd_deferred_free: Array[RID] = []


func _ready() -> void:
	print("rendering method: ", RenderingServer.get_current_rendering_method())
	if RenderingServer.get_rendering_device() == null:
		print("%s check: FAILED (no RenderingDevice)" % TITLE)
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "textures", "fn": _check_textures},
		{"name": "materials_and_shaders", "fn": _check_materials_and_shaders},
		{"name": "meshes", "fn": _check_meshes},
		{"name": "viewports", "fn": _check_viewports},
		{"name": "scenes", "fn": _check_scenes},
		{"name": "lights_and_shadows", "fn": _check_lights_and_shadows},
		{"name": "particles", "fn": _check_particles},
		{"name": "rd_resources", "fn": _check_rd_resources},
		{"name": "no_leaks", "fn": _check_no_leaks},
	]

	await _wait_frames(2)

	for check in checks:
		_current_name = check["name"]
		_current_errors = []
		_current_assertions = 0

		# A run-time error ends a check early, and only a check that reached its end returns true.
		var finished: Variant = await check["fn"].call()
		if finished != true:
			_record_error("completion", "a check that stopped early", "a check that runs to its end")

		if _current_assertions == 0 and _current_errors.is_empty():
			_record_error("setup", "no pixel checked", "at least one assertion")

		if not _current_errors.is_empty():
			for err_line in _current_errors:
				print("FAILED: %s: %s" % [_current_name, err_line])
			_failed_checks.append(_current_name)
		else:
			print("ok: ", _current_name)

		await _wait_frames(2)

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


func _expect_int(case_name: String, got: int, expected: int) -> void:
	_current_assertions += 1
	if got != expected:
		_record_error(case_name, str(got), str(expected))


func _expect_rgb(case_name: String, img: Image, x: int, y: int, exp: Color, tol: float = TOL_8BIT) -> void:
	_current_assertions += 1
	if img == null or img.is_empty():
		_record_error(case_name, "null/empty image", "valid Image")
		return
	if x < 0 or y < 0 or x >= img.get_width() or y >= img.get_height():
		_record_error(case_name, "oob (%d,%d) in %s" % [x, y, str(img.get_size())], "in bounds")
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


func _expect_rgba(case_name: String, img: Image, x: int, y: int, exp: Color, tol: float = TOL_8BIT) -> void:
	_current_assertions += 1
	if img == null or img.is_empty():
		_record_error(case_name, "null/empty image", "valid Image")
		return
	if x < 0 or y < 0 or x >= img.get_width() or y >= img.get_height():
		_record_error(case_name, "oob (%d,%d) in %s" % [x, y, str(img.get_size())], "in bounds")
		return
	var got := img.get_pixel(x, y)
	if (
		not (absf(got.r - exp.r) <= tol)
		or not (absf(got.g - exp.g) <= tol)
		or not (absf(got.b - exp.b) <= tol)
		or not (absf(got.a - exp.a) <= tol)
	):
		_record_error(
			case_name,
			"(%.4f, %.4f, %.4f, %.4f)" % [got.r, got.g, got.b, got.a],
			"(%.4f, %.4f, %.4f, %.4f)" % [exp.r, exp.g, exp.b, exp.a]
		)


func _max_channel_diff(a: Color, b: Color) -> float:
	var dr := absf(a.r - b.r)
	var dg := absf(a.g - b.g)
	var db := absf(a.b - b.b)
	# maxf() can drop a NaN; the sum keeps it.
	return INF if is_nan(dr + dg + db) else maxf(maxf(dr, dg), db)


func _wait_frames(count: int = 1) -> void:
	for _i in range(count):
		await RenderingServer.frame_post_draw


func _create_vp_2d(sz: Vector2i, use_hdr: bool = false, transparent: bool = false) -> SubViewport:
	var vp := SubViewport.new()
	vp.size = sz
	vp.use_hdr_2d = use_hdr
	vp.transparent_bg = transparent
	vp.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	vp.world_2d = World2D.new()
	vp.msaa_2d = Viewport.MSAA_DISABLED
	vp.screen_space_aa = Viewport.SCREEN_SPACE_AA_DISABLED
	vp.use_debanding = false
	vp.use_taa = false
	add_child(vp)
	return vp


func _create_vp_3d(sz: Vector2i, use_hdr: bool = true, bg_color: Color = Color(0, 0, 0, 1)) -> Dictionary:
	var vp := SubViewport.new()
	vp.size = sz
	vp.own_world_3d = true
	vp.use_hdr_2d = use_hdr
	vp.transparent_bg = false
	vp.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	vp.msaa_3d = Viewport.MSAA_DISABLED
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
	cam.near = 0.1
	cam.far = 50.0
	cam.position = Vector3(0.0, 0.0, 5.0)
	cam.current = true
	vp.add_child(cam)

	return {"vp": vp, "env": env, "cam": cam}


func _render_and_read(vp: SubViewport, frames: int = SETTLE_FRAMES) -> Image:
	await _wait_frames(frames)
	return vp.get_texture().get_image()


func _dispose_vp(vp: SubViewport) -> void:
	if is_instance_valid(vp):
		vp.queue_free()
	await _wait_frames(2)


func _make_mat(code: String) -> ShaderMaterial:
	var sh := Shader.new()
	sh.code = code
	var mat := ShaderMaterial.new()
	mat.shader = sh
	return mat


func _make_solid_tex(w: int, h: int, color: Color, fmt: Image.Format = Image.FORMAT_RGBA8) -> ImageTexture:
	var img := Image.create_empty(w, h, false, fmt)
	img.fill(color)
	return ImageTexture.create_from_image(img)


func _make_quad_node(w: float, h: float, mat: Material, pos: Vector3 = Vector3.ZERO) -> MeshInstance3D:
	var mesh := QuadMesh.new()
	mesh.size = Vector2(w, h)
	var mi := MeshInstance3D.new()
	mi.mesh = mesh
	mi.material_override = mat
	mi.position = pos
	return mi


func _make_lit_receiver_mat(emission_col: Color) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.albedo_color = Color(0.85, 0.85, 0.85, 1.0)
	mat.roughness = 1.0
	mat.metallic = 0.0
	mat.metallic_specular = 0.0
	mat.specular_mode = BaseMaterial3D.SPECULAR_DISABLED
	mat.emission_enabled = true
	mat.emission = emission_col
	mat.emission_energy_multiplier = 1.0
	return mat


# ---------------------------------------------------------------------------
# 1. textures
# ---------------------------------------------------------------------------

func _check_textures() -> bool:
	var vp := _create_vp_2d(Vector2i(64, 64), false)

	# 10 tiles shown simultaneously per frame x 20 frames = 200 textures created,
	# displayed for 1 frame each, and freed across changing sizes and formats.
	var rects: Array[TextureRect] = []
	for slot in range(10):
		var tr := TextureRect.new()
		tr.position = Vector2((slot % 5) * 12, (slot / 5) * 32)
		tr.size = Vector2(12, 32)
		tr.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
		tr.stretch_mode = TextureRect.STRETCH_SCALE
		tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		vp.add_child(tr)
		rects.append(tr)

	var formats: Array[Image.Format] = [
		Image.FORMAT_RGBA8,
		Image.FORMAT_RGB8,
		Image.FORMAT_RG8,
		Image.FORMAT_R8,
		Image.FORMAT_RGBAH,
		Image.FORMAT_RGBAF,
		Image.FORMAT_L8,
		Image.FORMAT_LA8,
	]

	for batch in range(20):
		for slot in range(10):
			var idx := batch * 10 + slot
			var w := 4 + (idx * 7) % 61
			var h := 4 + (idx * 11) % 61
			var fmt := formats[idx % formats.size()]
			var col := Color(
				float((idx * 37) % 256) / 255.0,
				float((idx * 73) % 256) / 255.0,
				float((idx * 109) % 256) / 255.0,
				1.0
			)
			rects[slot].texture = _make_solid_tex(w, h, col, fmt)
		await _wait_frames(1)

	for tr in rects:
		tr.texture = null
		tr.queue_free()
	await _wait_frames(1)

	# Free a texture in the frame it is still drawn in and replace it.
	# Use a CanvasItem drawn via RenderingServer, then immediately after frame_post_draw
	# replace the texture in place and free the old RID while its draw is still in flight.
	var holder := Node2D.new()
	vp.add_child(holder)
	var ci := holder.get_canvas_item()

	var old_img := Image.create_empty(16, 16, false, Image.FORMAT_RGBA8)
	old_img.fill(Color(0.9, 0.1, 0.1, 1.0))
	var active_rid := RenderingServer.texture_2d_create(old_img)
	RenderingServer.canvas_item_add_texture_rect(ci, Rect2(0, 0, 64, 64), active_rid)

	# Draw and immediately free/replace in the exact frame it was drawn in, repeated 8 times.
	for step in range(8):
		await RenderingServer.frame_post_draw
		var next_img := Image.create_empty(16 + step * 3, 16 + step * 2, false, Image.FORMAT_RGBA8)
		next_img.fill(Color(0.1 + step * 0.1, 0.8 - step * 0.05, 0.25, 1.0))
		var next_rid := RenderingServer.texture_2d_create(next_img)
		RenderingServer.canvas_item_clear(ci)
		RenderingServer.canvas_item_add_texture_rect(ci, Rect2(0, 0, 64, 64), next_rid)
		RenderingServer.free_rid(active_rid)
		active_rid = next_rid

	# Also test RenderingServer.texture_replace while active_rid is still bound to ci.
	await RenderingServer.frame_post_draw
	var repl_img := Image.create_empty(24, 24, false, Image.FORMAT_RGBA8)
	repl_img.fill(Color(0.2, 0.6, 0.9, 1.0))
	var repl_rid := RenderingServer.texture_2d_create(repl_img)
	RenderingServer.texture_replace(active_rid, repl_rid)
	await _wait_frames(SETTLE_FRAMES)

	var img_repl := vp.get_texture().get_image()
	_expect_rgba("replaced_in_flight_tex", img_repl, 32, 32, Color(0.2, 0.6, 0.9, 1.0))

	RenderingServer.canvas_item_clear(ci)
	RenderingServer.free_rid(active_rid)
	holder.queue_free()
	await _wait_frames(1)

	# Known final scene: 2x2 grid of 4 distinct solid textures.
	var quad_colors := [
		Color(0.85, 0.2, 0.15, 1.0),
		Color(0.15, 0.8, 0.25, 1.0),
		Color(0.2, 0.3, 0.9, 1.0),
		Color(0.9, 0.8, 0.15, 1.0),
	]
	for q in range(4):
		var tr := TextureRect.new()
		tr.position = Vector2((q % 2) * 32, (q / 2) * 32)
		tr.size = Vector2(32, 32)
		tr.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
		tr.stretch_mode = TextureRect.STRETCH_SCALE
		tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
		tr.texture = _make_solid_tex(8, 8, quad_colors[q], Image.FORMAT_RGBA8)
		vp.add_child(tr)

	var final_img := await _render_and_read(vp)
	_expect_rgba("final_q0", final_img, 16, 16, quad_colors[0])
	_expect_rgba("final_q1", final_img, 48, 16, quad_colors[1])
	_expect_rgba("final_q2", final_img, 16, 48, quad_colors[2])
	_expect_rgba("final_q3", final_img, 48, 48, quad_colors[3])

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 2. materials_and_shaders
# ---------------------------------------------------------------------------

func _check_materials_and_shaders() -> bool:
	var s := _create_vp_3d(Vector2i(100, 50), true, Color(0, 0, 0, 1))
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.size = 5.0 # 100x50 -> X in [-5, 5], Y in [-2.5, 2.5], 10 px per world unit.

	# Part A: Rewrite Shader.code of a shader in use 20 times.
	var sh := Shader.new()
	sh.code = """
shader_type spatial;
render_mode unshaded;
void fragment() {
	ALBEDO = vec3(0.5, 0.5, 0.5);
}
"""
	var mat := ShaderMaterial.new()
	mat.shader = sh
	var quad := _make_quad_node(10.0, 5.0, mat)
	vp.add_child(quad)
	await _wait_frames(1)

	var last_code_color := Color.BLACK
	for i in range(20):
		last_code_color = Color(
			0.1 + float(i) * 0.04,
			0.9 - float(i) * 0.035,
			0.15 + float((i * 7) % 10) * 0.08,
			1.0
		)
		sh.code = """
shader_type spatial;
render_mode unshaded;
void fragment() {
	ALBEDO = vec3(%.5f, %.5f, %.5f);
}
""" % [last_code_color.r, last_code_color.g, last_code_color.b]
		if i == 9:
			var img_mid := await _render_and_read(vp)
			_expect_rgb("shader_code_10th", img_mid, 50, 25, last_code_color, TOL_HDR)
		else:
			await _wait_frames(1)

	var img_code := await _render_and_read(vp)
	_expect_rgb("shader_code_20th", img_code, 50, 25, last_code_color, TOL_HDR)

	# Part B: Replace materials every frame (15 frames).
	var last_mat_color := Color.BLACK
	for i in range(15):
		last_mat_color = Color(
			0.85 - float(i) * 0.04,
			0.15 + float(i) * 0.05,
			0.2 + float((i * 3) % 7) * 0.1,
			1.0
		)
		var m := _make_mat("""
shader_type spatial;
render_mode unshaded;
uniform vec3 u_col;
void fragment() {
	ALBEDO = u_col;
}
""")
		m.set_shader_parameter("u_col", Vector3(last_mat_color.r, last_mat_color.g, last_mat_color.b))
		quad.material_override = m
		await _wait_frames(1)

	var img_mat := await _render_and_read(vp)
	_expect_rgb("replace_material_last", img_mat, 50, 25, last_mat_color, TOL_HDR)

	quad.queue_free()
	await _wait_frames(1)

	# Part C: Share one shader among 50 materials in a 10x5 grid.
	var shared_sh := Shader.new()
	shared_sh.code = """
shader_type spatial;
render_mode unshaded;
uniform vec3 u_col;
void fragment() {
	ALBEDO = u_col;
}
"""
	var tile_colors: Array[Color] = []
	for row in range(5):
		for col_idx in range(10):
			var idx := row * 10 + col_idx
			var c := Color(
				0.08 + float(col_idx) * 0.09,
				0.1 + float(row) * 0.19,
				0.12 + float((idx * 13) % 10) * 0.085,
				1.0
			)
			tile_colors.append(c)
			var m := ShaderMaterial.new()
			m.shader = shared_sh
			m.set_shader_parameter("u_col", Vector3(c.r, c.g, c.b))
			# World X in [-5, 5], Y in [-2.5, 2.5]. Top row is +Y in 3D, y=0 in image.
			var wx := -4.5 + float(col_idx)
			var wy := 2.0 - float(row)
			var tile := _make_quad_node(0.95, 0.95, m, Vector3(wx, wy, 0.0))
			vp.add_child(tile)

	var img_shared := await _render_and_read(vp)
	for row in range(5):
		for col_idx in range(10):
			var idx := row * 10 + col_idx
			var px := col_idx * 10 + 5
			var py := row * 10 + 5
			_expect_rgb("shared_50_tile_%d" % idx, img_shared, px, py, tile_colors[idx], TOL_HDR)

	# Mutate the shared shader once and verify all 50 materials pick up the change.
	shared_sh.code = """
shader_type spatial;
render_mode unshaded;
uniform vec3 u_col;
void fragment() {
	ALBEDO = u_col.gbr;
}
"""
	var img_swizzled := await _render_and_read(vp)
	for idx: int in [0, 13, 27, 49]:
		var row: int = idx / 10
		var col_idx: int = idx % 10
		var orig := tile_colors[idx]
		var exp := Color(orig.g, orig.b, orig.r, 1.0)
		_expect_rgb("shared_50_updated_%d" % idx, img_swizzled, col_idx * 10 + 5, row * 10 + 5, exp, TOL_HDR)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 3. meshes
# ---------------------------------------------------------------------------

func _add_quad_surface(mesh: ArrayMesh, x0: float, x1: float, y0: float, y1: float, mat: Material) -> void:
	var verts := PackedVector3Array([
		Vector3(x0, y0, 0.0),
		Vector3(x1, y0, 0.0),
		Vector3(x1, y1, 0.0),
		Vector3(x0, y0, 0.0),
		Vector3(x1, y1, 0.0),
		Vector3(x0, y1, 0.0),
	])
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	mesh.surface_set_material(mesh.get_surface_count() - 1, mat)


func _check_meshes() -> bool:
	var s := _create_vp_3d(Vector2i(128, 64), true, Color(0, 0, 0, 1))
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.size = 2.0 # X in [-2, 2], Y in [-1, 1], 32 px per world unit.

	# Part A: Add and clear surfaces of an ArrayMesh in use.
	var arr_mesh := ArrayMesh.new()
	var mi := MeshInstance3D.new()
	mi.mesh = arr_mesh
	vp.add_child(mi)

	for step in range(15):
		arr_mesh.clear_surfaces()
		var surf_count := (step % 4) + 1
		if step == 7:
			# Also exercise drawing with 0 surfaces.
			await _wait_frames(1)
			continue
		for k in range(surf_count):
			var w := 4.0 / float(surf_count)
			var x0 := -2.0 + float(k) * w
			var x1 := x0 + w * 0.9
			var mat := _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
uniform vec3 u_col;
void fragment() { ALBEDO = u_col; }
""")
			mat.set_shader_parameter("u_col", Vector3(
				0.2 + 0.18 * float(k),
				0.8 - 0.04 * float(step),
				0.3 + 0.15 * float((step + k) % 4)
			))
			_add_quad_surface(arr_mesh, x0, x1, -0.8, 0.8, mat)
		await _wait_frames(1)

	# Build final known 2-surface ArrayMesh.
	var col_left := Color(0.85, 0.25, 0.15, 1.0)
	var col_right := Color(0.15, 0.4, 0.9, 1.0)
	arr_mesh.clear_surfaces()
	var mat_l := _make_mat("shader_type spatial;\nrender_mode unshaded, cull_disabled;\nvoid fragment() { ALBEDO = vec3(0.85, 0.25, 0.15); }\n")
	var mat_r := _make_mat("shader_type spatial;\nrender_mode unshaded, cull_disabled;\nvoid fragment() { ALBEDO = vec3(0.15, 0.4, 0.9); }\n")
	_add_quad_surface(arr_mesh, -1.8, -0.2, -0.8, 0.8, mat_l)
	_add_quad_surface(arr_mesh, 0.2, 1.8, -0.8, 0.8, mat_r)

	var img_mesh := await _render_and_read(vp)
	_expect_rgb("array_mesh_left", img_mesh, 32, 32, col_left, TOL_HDR)
	_expect_rgb("array_mesh_gap", img_mesh, 64, 32, Color.BLACK, TOL_HDR)
	_expect_rgb("array_mesh_right", img_mesh, 96, 32, col_right, TOL_HDR)

	mi.queue_free()
	await _wait_frames(1)

	# Part B: MultiMesh instance_count raised and lowered every frame.
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_3D
	mm.use_colors = true
	var qm := QuadMesh.new()
	qm.size = Vector2(0.5, 1.2)
	qm.material = _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
	ALBEDO = COLOR.rgb;
}
""")
	mm.mesh = qm

	var mmi := MultiMeshInstance3D.new()
	mmi.multimesh = mm
	vp.add_child(mmi)

	var counts: Array[int] = [0, 1, 8, 64, 3, 128, 0, 16, 256, 2, 32, 0, 50, 5, 100, 4]
	for cnt: int in counts:
		mm.instance_count = cnt
		for i in range(cnt):
			var x := -1.8 + 3.6 * (float(i) / maxf(float(cnt), 1.0))
			mm.set_instance_transform(i, Transform3D(Basis.IDENTITY, Vector3(x, 0.0, 0.0)))
			mm.set_instance_color(i, Color(
				float((i * 53) % 256) / 255.0,
				float((i * 97) % 256) / 255.0,
				float((i * 151) % 256) / 255.0,
				1.0
			))
		await _wait_frames(1)

	# Final known MultiMesh: 4 non-overlapping quads at x = -1.5, -0.5, 0.5, 1.5.
	var mm_colors := [
		Color(0.9, 0.2, 0.1, 1.0),
		Color(0.2, 0.85, 0.25, 1.0),
		Color(0.15, 0.35, 0.95, 1.0),
		Color(0.85, 0.75, 0.15, 1.0),
	]
	mm.instance_count = 4
	for i in range(4):
		var wx := -1.5 + float(i)
		mm.set_instance_transform(i, Transform3D(Basis.IDENTITY, Vector3(wx, 0.0, 0.0)))
		mm.set_instance_color(i, mm_colors[i])

	var img_mm := await _render_and_read(vp)
	for i in range(4):
		_expect_rgb("multimesh_inst_%d" % i, img_mm, 16 + i * 32, 32, mm_colors[i], TOL_HDR)
	_expect_rgb("multimesh_gap_0", img_mm, 32, 32, Color.BLACK, TOL_HDR)
	_expect_rgb("multimesh_gap_1", img_mm, 64, 32, Color.BLACK, TOL_HDR)
	_expect_rgb("multimesh_gap_2", img_mm, 96, 32, Color.BLACK, TOL_HDR)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 4. viewports
# ---------------------------------------------------------------------------

func _check_viewports() -> bool:
	# Part A: Resize a SubViewport every frame for 30 frames through odd sizes
	# while toggling msaa_3d, use_hdr_2d, scaling_3d_scale, and transparent_bg.
	var s := _create_vp_3d(Vector2i(16, 16), false, Color(0, 0, 0, 1))
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.size = 2.0

	var quad_col := Color(0.8, 0.3, 0.2, 1.0)
	var quad_mat := StandardMaterial3D.new()
	quad_mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	quad_mat.albedo_color = quad_col
	quad_mat.cull_mode = BaseMaterial3D.CULL_DISABLED
	var quad := _make_quad_node(2.0, 2.0, quad_mat, Vector3(-1.0, 0.0, 0.0))
	vp.add_child(quad)

	var odd_sizes: Array[Vector2i] = [
		Vector2i(1, 1), Vector2i(3, 7), Vector2i(257, 129), Vector2i(7, 3), Vector2i(13, 19),
		Vector2i(129, 257), Vector2i(5, 1), Vector2i(1, 5), Vector2i(31, 17), Vector2i(63, 33),
		Vector2i(97, 53), Vector2i(11, 29), Vector2i(199, 71), Vector2i(3, 3), Vector2i(45, 89),
		Vector2i(2, 15), Vector2i(15, 2), Vector2i(131, 67), Vector2i(77, 43), Vector2i(19, 13),
		Vector2i(251, 127), Vector2i(9, 11), Vector2i(1, 1), Vector2i(55, 29), Vector2i(113, 59),
		Vector2i(23, 37), Vector2i(175, 91), Vector2i(7, 13), Vector2i(83, 41), Vector2i(64, 32),
	]
	var msaa_modes := [Viewport.MSAA_DISABLED, Viewport.MSAA_2X, Viewport.MSAA_4X]
	var scales := [1.0, 0.5, 0.75, 1.25]

	for i in range(odd_sizes.size()):
		vp.size = odd_sizes[i]
		vp.msaa_3d = msaa_modes[i % msaa_modes.size()]
		vp.use_hdr_2d = (i % 2) == 1
		vp.scaling_3d_scale = scales[i % scales.size()]
		vp.transparent_bg = (i % 3) == 0
		await _wait_frames(1)

	# Set deterministic final state and check pixels (never read in creation frame).
	vp.size = Vector2i(64, 32)
	vp.msaa_3d = Viewport.MSAA_DISABLED
	vp.use_hdr_2d = false
	vp.scaling_3d_scale = 1.0
	vp.transparent_bg = true

	var img_resized := await _render_and_read(vp)
	_expect_true("resized_vp_size", img_resized.get_size() == Vector2i(64, 32), str(img_resized.get_size()), "(64, 32)")
	_expect_rgba("resized_vp_left", img_resized, 16, 16, quad_col)
	_expect_rgba("resized_vp_right_transparent", img_resized, 48, 16, Color(0, 0, 0, 0))

	await _dispose_vp(vp)

	# Part B: Create and free 30 SubViewports.
	for i in range(30):
		var sz := Vector2i(17 + (i * 5) % 47, 13 + (i * 7) % 37)
		var temp_vp: SubViewport
		if (i % 2) == 0:
			temp_vp = _create_vp_2d(sz, (i % 4) == 0, (i % 3) == 0)
			var cr := ColorRect.new()
			cr.size = Vector2(sz)
			cr.color = Color(0.2 + float(i % 5) * 0.15, 0.5, 0.7, 1.0)
			temp_vp.add_child(cr)
		else:
			var ts := _create_vp_3d(sz, (i % 4) == 1, Color(0.1, 0.2, 0.3, 1.0))
			temp_vp = ts["vp"]
			var m := _make_mat("shader_type spatial;\nrender_mode unshaded;\nvoid fragment() { ALBEDO = vec3(0.4, 0.7, 0.2); }\n")
			temp_vp.add_child(_make_quad_node(2.0, 2.0, m))
		await _wait_frames(1)
		temp_vp.queue_free()

	await _wait_frames(2)

	# Final known SubViewport check after creating/freeing 30 SubViewports.
	var vp_final := _create_vp_2d(Vector2i(48, 32), false, false)
	var col_a := Color(0.25, 0.75, 0.4, 1.0)
	var col_b := Color(0.75, 0.2, 0.85, 1.0)
	var r_a := ColorRect.new()
	r_a.position = Vector2(0, 0)
	r_a.size = Vector2(24, 32)
	r_a.color = col_a
	vp_final.add_child(r_a)
	var r_b := ColorRect.new()
	r_b.position = Vector2(24, 0)
	r_b.size = Vector2(24, 32)
	r_b.color = col_b
	vp_final.add_child(r_b)

	var img_final := await _render_and_read(vp_final)
	_expect_rgba("after_30_vps_left", img_final, 12, 16, col_a)
	_expect_rgba("after_30_vps_right", img_final, 36, 16, col_b)

	await _dispose_vp(vp_final)
	return true


# ---------------------------------------------------------------------------
# 5. scenes
# ---------------------------------------------------------------------------

func _build_complex_scene() -> SubViewport:
	var s := _create_vp_3d(Vector2i(128, 64), true, Color(0.05, 0.08, 0.12, 1.0))
	var vp: SubViewport = s["vp"]
	var env: Environment = s["env"]
	var cam: Camera3D = s["cam"]

	env.glow_enabled = true
	env.glow_intensity = 0.6
	env.glow_hdr_threshold = 1.0
	env.glow_bloom = 0.0
	env.glow_blend_mode = Environment.GLOW_BLEND_MODE_ADDITIVE

	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 2.0 # X in [-2, 2], Z in [-1, 1] when looking straight down.
	cam.position = Vector3(0.0, 4.0, 0.0)
	cam.rotation_degrees = Vector3(-90.0, 0.0, 0.0)

	# Lit floor plane.
	var receiver := MeshInstance3D.new()
	var plane := PlaneMesh.new()
	plane.size = Vector2(12.0, 12.0)
	receiver.mesh = plane
	receiver.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	receiver.material_override = _make_lit_receiver_mat(Color(0.15, 0.18, 0.22, 1.0))
	vp.add_child(receiver)

	# Shadow-casting box off-camera casting onto left side of floor.
	var blocker := MeshInstance3D.new()
	var box := BoxMesh.new()
	box.size = Vector3(3.0, 0.3, 1.4)
	blocker.mesh = box
	blocker.position = Vector3(-1.8, 1.5, 1.8)
	var bmat := StandardMaterial3D.new()
	bmat.albedo_color = Color(0.5, 0.5, 0.5, 1.0)
	blocker.material_override = bmat
	vp.add_child(blocker)

	# Directional + Omni lights with hard shadows.
	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color(1.0, 0.95, 0.9)
	dlight.light_energy = 1.2
	dlight.shadow_enabled = true
	dlight.shadow_blur = 0.0
	dlight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	vp.add_child(dlight)
	dlight.look_at_from_position(Vector3(0.0, 3.0, 3.0), Vector3.ZERO, Vector3.UP)

	var olight := OmniLight3D.new()
	olight.position = Vector3(1.5, 2.5, 1.5)
	olight.omni_range = 15.0
	olight.omni_attenuation = 0.4
	olight.light_color = Color(0.6, 0.8, 1.0)
	olight.light_energy = 2.0
	olight.shadow_enabled = true
	olight.shadow_blur = 0.0
	vp.add_child(olight)

	# Bright emissive square in upper-right to trigger glow.
	var glow_quad := MeshInstance3D.new()
	var gmesh := PlaneMesh.new()
	gmesh.size = Vector2(0.5, 0.5)
	glow_quad.mesh = gmesh
	glow_quad.position = Vector3(1.2, 0.05, -0.4)
	glow_quad.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	glow_quad.material_override = _make_mat("""
shader_type spatial;
render_mode unshaded;
void fragment() {
	ALBEDO = vec3(2.5, 0.5, 0.25);
}
""")
	vp.add_child(glow_quad)

	# Deterministic GPUParticles3D placing 2 fixed quads above the floor.
	var proc_mat := _make_mat("""
shader_type particles;
render_mode disable_velocity, disable_force;

void write_state(uint idx, out mat4 xform, out vec4 col) {
	float x = (idx == 0u) ? -0.4 : 0.4;
	xform = mat4(
		vec4(1.0, 0.0, 0.0, 0.0),
		vec4(0.0, 1.0, 0.0, 0.0),
		vec4(0.0, 0.0, 1.0, 0.0),
		vec4(x, 0.1, 0.4, 1.0)
	);
	col = (idx == 0u) ? vec4(0.2, 0.9, 0.3, 1.0) : vec4(0.3, 0.4, 0.95, 1.0);
}

void start() {
	write_state(INDEX, TRANSFORM, COLOR);
}

void process() {
	write_state(INDEX, TRANSFORM, COLOR);
}
""")
	var pmesh := PlaneMesh.new()
	pmesh.size = Vector2(0.4, 0.4)
	pmesh.material = _make_mat("""
shader_type spatial;
render_mode unshaded;
void fragment() {
	ALBEDO = COLOR.rgb;
}
""")
	var particles := GPUParticles3D.new()
	particles.amount = 2
	particles.lifetime = 10.0
	particles.explosiveness = 1.0
	particles.fixed_fps = 60
	particles.interpolate = false
	particles.use_fixed_seed = true
	particles.seed = 123
	particles.local_coords = true
	particles.visibility_aabb = AABB(Vector3(-5, -5, -5), Vector3(10, 10, 10))
	particles.process_material = proc_mat
	particles.draw_pass_1 = pmesh
	particles.emitting = true
	vp.add_child(particles)

	return vp


func _check_scenes() -> bool:
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	RenderingServer.positional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)

	var img_first: Image = null
	var img_last: Image = null
	var img_no_glow: Image = null

	for i in range(10):
		var vp := _build_complex_scene()
		if i == 0:
			img_first = await _render_and_read(vp, SETTLE_FRAMES + 4)
		elif i == 9:
			img_last = await _render_and_read(vp, SETTLE_FRAMES + 4)
			vp.find_world_3d().environment.glow_enabled = false
			img_no_glow = await _render_and_read(vp)
		else:
			await _wait_frames(2)
		await _dispose_vp(vp)

	if img_first == null or img_last == null or img_no_glow == null:
		_record_error("capture", "null image", "valid first and last images")
		return true

	# Sanity-check non-trivial features of the first image so an all-black image fails.
	var shadow_px := img_first.get_pixel(14, 32)
	var lit_px := img_first.get_pixel(104, 48)
	_expect_true(
		"first_lit_brighter_than_shadow",
		lit_px.r > shadow_px.r + 0.25 and lit_px.g > shadow_px.g + 0.25,
		"lit=(%.3f,%.3f) shadow=(%.3f,%.3f)" % [lit_px.r, lit_px.g, shadow_px.r, shadow_px.g],
		"lit > shadow + 0.25"
	)
	var glow_px := img_first.get_pixel(102, 19)
	_expect_true(
		"first_emissive_bright",
		glow_px.r > 2.0,
		"%.4f" % glow_px.r,
		"> 2.0"
	)
	# Glow lights the floor next to the bright quad.
	var near_glow := img_last.get_pixel(110, 19).r
	var near_plain := img_no_glow.get_pixel(110, 19).r
	_expect_true(
		"glow_brightens_neighbour",
		near_glow > near_plain + 0.08,
		"%.4f (glow off: %.4f)" % [near_glow, near_plain],
		"> glow off + 0.08"
	)
	# Particle 0 is at world (-0.4, 0.1, 0.4) -> px x = int(((-0.4 + 2.0) / 4.0) * 128) = 51,
	# px y = int(((0.4 + 1.0) / 2.0) * 64) = 45.
	var p0_px := img_first.get_pixel(51, 45)
	_expect_true(
		"first_particle_visible",
		p0_px.g > 0.75 and p0_px.g > p0_px.r + 0.4,
		"(%.3f, %.3f, %.3f)" % [p0_px.r, p0_px.g, p0_px.b],
		"green particle visible"
	)

	# Verify the 10th image equals the 1st image across all pixels.
	_expect_true(
		"size_equal",
		img_first.get_size() == img_last.get_size(),
		str(img_last.get_size()),
		str(img_first.get_size())
	)
	var max_diff := 0.0
	var worst_pos := Vector2i(-1, -1)
	var worst_first := Color.BLACK
	var worst_last := Color.BLACK
	for y in range(img_first.get_height()):
		for x in range(img_first.get_width()):
			var a := img_first.get_pixel(x, y)
			var b := img_last.get_pixel(x, y)
			var d := _max_channel_diff(a, b)
			if d > max_diff:
				max_diff = d
				worst_pos = Vector2i(x, y)
				worst_first = a
				worst_last = b
	_expect_true(
		"last_equals_first",
		max_diff <= TOL_HDR,
		"max_diff=%.5f at %s last=(%.4f,%.4f,%.4f)" % [max_diff, str(worst_pos), worst_last.r, worst_last.g, worst_last.b],
		"<= %.4f first=(%.4f,%.4f,%.4f)" % [TOL_HDR, worst_first.r, worst_first.g, worst_first.b]
	)
	return true


# ---------------------------------------------------------------------------
# 6. lights_and_shadows
# ---------------------------------------------------------------------------

func _check_lights_and_shadows() -> bool:
	RenderingServer.directional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)
	RenderingServer.positional_soft_shadow_filter_set_quality(RenderingServer.SHADOW_QUALITY_HARD)

	var unlit := Color(0.2, 0.15, 0.25, 1.0)
	var s := _create_vp_3d(Vector2i(64, 32), false, Color.BLACK)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	vp.positional_shadow_atlas_size = 1024
	vp.positional_shadow_atlas_quad_0 = Viewport.SHADOW_ATLAS_QUADRANT_SUBDIV_16
	vp.positional_shadow_atlas_quad_1 = Viewport.SHADOW_ATLAS_QUADRANT_SUBDIV_16
	vp.positional_shadow_atlas_quad_2 = Viewport.SHADOW_ATLAS_QUADRANT_SUBDIV_16
	vp.positional_shadow_atlas_quad_3 = Viewport.SHADOW_ATLAS_QUADRANT_SUBDIV_16

	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 2.0
	cam.position = Vector3(0.0, 4.0, 0.0)
	cam.rotation_degrees = Vector3(-90.0, 0.0, 0.0)

	var receiver := MeshInstance3D.new()
	var plane := PlaneMesh.new()
	plane.size = Vector2(12.0, 12.0)
	receiver.mesh = plane
	receiver.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	receiver.material_override = _make_lit_receiver_mat(unlit)
	vp.add_child(receiver)

	var blocker := MeshInstance3D.new()
	var box := BoxMesh.new()
	box.size = Vector3(3.0, 0.3, 1.4)
	blocker.mesh = box
	blocker.position = Vector3(-1.8, 1.5, 1.8)
	var bmat := StandardMaterial3D.new()
	bmat.albedo_color = Color(0.5, 0.5, 0.5, 1.0)
	blocker.material_override = bmat
	vp.add_child(blocker)

	var dlight := DirectionalLight3D.new()
	dlight.light_color = Color.WHITE
	dlight.light_energy = 1.5
	dlight.shadow_enabled = true
	dlight.shadow_blur = 0.0
	dlight.directional_shadow_mode = DirectionalLight3D.SHADOW_ORTHOGONAL
	vp.add_child(dlight)
	dlight.look_at_from_position(Vector3(0.0, 3.0, 3.0), Vector3.ZERO, Vector3.UP)

	# Ramp omni and spot lights with shadows from 0 to 16.
	var pos_lights: Array[Light3D] = []
	for step in range(4):
		for k in range(4):
			var idx := step * 4 + k
			var angle := TAU * float(idx) / 16.0
			var pos := Vector3(cos(angle) * 2.5, 2.5, sin(angle) * 2.5)
			if (idx % 2) == 0:
				var ol := OmniLight3D.new()
				ol.position = pos
				ol.omni_range = 12.0
				ol.light_energy = 0.3
				ol.shadow_enabled = true
				ol.shadow_blur = 0.0
				vp.add_child(ol)
				pos_lights.append(ol)
			else:
				var sl := SpotLight3D.new()
				sl.spot_range = 12.0
				sl.spot_angle = 50.0
				sl.light_energy = 0.3
				sl.shadow_enabled = true
				sl.shadow_blur = 0.0
				vp.add_child(sl)
				sl.look_at_from_position(pos, Vector3.ZERO, Vector3.UP)
				pos_lights.append(sl)
		await _wait_frames(1)

	# Resize positional shadow atlas and directional shadow atlas while 16 shadowed lights draw.
	var atlas_sizes := [512, 2048, 1024, 4096, 1024]
	var dir_sizes := [512, 2048, 1024, 4096, 2048]
	for i in range(atlas_sizes.size()):
		vp.positional_shadow_atlas_size = atlas_sizes[i]
		RenderingServer.directional_shadow_atlas_set_size(dir_sizes[i], true)
		await _wait_frames(1)

	# Ramp shadowed positional lights back down from 16 to 0.
	while not pos_lights.is_empty():
		for _k in range(4):
			if not pos_lights.is_empty():
				var l: Light3D = pos_lights.pop_back()
				l.queue_free()
		await _wait_frames(1)

	# Final known scene 1: DirectionalLight3D hard shadow.
	var img_d := await _render_and_read(vp)
	_expect_rgb("dir_shadow_inside", img_d, 10, 16, unlit)
	var dir_lit := img_d.get_pixel(54, 16)
	_expect_true(
		"dir_shadow_outside_lit",
		dir_lit.r > unlit.r + 0.35 and dir_lit.g > unlit.g + 0.35 and dir_lit.b > unlit.b + 0.35,
		"(%.4f, %.4f, %.4f)" % [dir_lit.r, dir_lit.g, dir_lit.b],
		"each channel > unlit + 0.35"
	)

	# Final known scene 2: OmniLight3D hard shadow.
	dlight.visible = false
	var olight := OmniLight3D.new()
	olight.position = Vector3(0.0, 3.0, 3.0)
	olight.omni_range = 20.0
	olight.omni_attenuation = 0.2
	olight.light_color = Color.WHITE
	olight.light_energy = 5.0
	olight.shadow_enabled = true
	olight.shadow_blur = 0.0
	vp.add_child(olight)

	var img_o := await _render_and_read(vp)
	_expect_rgb("omni_shadow_inside", img_o, 10, 16, unlit)
	var omni_lit := img_o.get_pixel(54, 16)
	_expect_true(
		"omni_shadow_outside_lit",
		omni_lit.r > unlit.r + 0.25 and omni_lit.g > unlit.g + 0.25 and omni_lit.b > unlit.b + 0.25,
		"(%.4f, %.4f, %.4f)" % [omni_lit.r, omni_lit.g, omni_lit.b],
		"each channel > unlit + 0.25"
	)
	olight.queue_free()
	await _wait_frames(1)

	var img_dark := await _render_and_read(vp)
	_expect_rgb("no_light_left", img_dark, 54, 16, unlit)

	# Final known scene 3: SpotLight3D hard shadow.
	var slight := SpotLight3D.new()
	slight.spot_range = 20.0
	slight.spot_angle = 60.0
	slight.spot_angle_attenuation = 0.2
	slight.spot_attenuation = 0.2
	slight.light_color = Color.WHITE
	slight.light_energy = 5.0
	slight.shadow_enabled = true
	slight.shadow_blur = 0.0
	vp.add_child(slight)
	slight.look_at_from_position(Vector3(0.0, 3.0, 3.0), Vector3.ZERO, Vector3.UP)

	var img_s := await _render_and_read(vp)
	_expect_rgb("spot_shadow_inside", img_s, 10, 16, unlit)
	var spot_lit := img_s.get_pixel(54, 16)
	_expect_true(
		"spot_shadow_outside_lit",
		spot_lit.r > unlit.r + 0.25 and spot_lit.g > unlit.g + 0.25 and spot_lit.b > unlit.b + 0.25,
		"(%.4f, %.4f, %.4f)" % [spot_lit.r, spot_lit.g, spot_lit.b],
		"each channel > unlit + 0.25"
	)

	RenderingServer.directional_shadow_atlas_set_size(4096, true)
	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 7. particles
# ---------------------------------------------------------------------------

func _make_deterministic_particle_mat() -> ShaderMaterial:
	return _make_mat("""
shader_type particles;
render_mode disable_velocity, disable_force;

void write_state(uint idx, out mat4 xform, out vec4 col) {
	float x = -1.5 + float(idx);
	xform = mat4(
		vec4(1.0, 0.0, 0.0, 0.0),
		vec4(0.0, 1.0, 0.0, 0.0),
		vec4(0.0, 0.0, 1.0, 0.0),
		vec4(x, 0.0, 0.0, 1.0)
	);
	if (idx == 0u) {
		col = vec4(0.9, 0.2, 0.1, 1.0);
	} else if (idx == 1u) {
		col = vec4(0.2, 0.9, 0.3, 1.0);
	} else if (idx == 2u) {
		col = vec4(0.1, 0.3, 0.9, 1.0);
	} else {
		col = vec4(0.8, 0.7, 0.2, 1.0);
	}
}

void start() {
	write_state(INDEX, TRANSFORM, COLOR);
}

void process() {
	write_state(INDEX, TRANSFORM, COLOR);
}
""")


func _check_particles() -> bool:
	var s := _create_vp_3d(Vector2i(128, 64), true, Color.BLACK)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.size = 2.0 # X in [-2, 2], Y in [-1, 1], 32 px per world unit.

	var draw_mat := _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
	ALBEDO = COLOR.rgb;
}
""")
	var quad := QuadMesh.new()
	quad.size = Vector2(0.5, 1.0)
	quad.material = draw_mat

	var p := GPUParticles3D.new()
	p.amount = 4
	p.lifetime = 2.0
	p.fixed_fps = 60
	p.interpolate = false
	p.use_fixed_seed = true
	p.seed = 7
	p.local_coords = true
	p.visibility_aabb = AABB(Vector3(-5, -5, -5), Vector3(10, 10, 10))
	var ppm_a := ParticleProcessMaterial.new()
	ppm_a.gravity = Vector3(0, -1, 0)
	ppm_a.color = Color(0.8, 0.4, 0.2, 1.0)
	p.process_material = ppm_a
	p.draw_pass_1 = quad
	p.emitting = true
	vp.add_child(p)
	await _wait_frames(2)

	# 1. Change amount while running.
	for amt: int in [32, 1, 64, 8]:
		p.amount = amt
		await _wait_frames(1)

	# 2. Swap process_material between ParticleProcessMaterial and custom ShaderMaterial.
	var custom_proc := _make_deterministic_particle_mat()
	var ppm_b := ParticleProcessMaterial.new()
	ppm_b.gravity = Vector3(0, 1, 0)
	ppm_b.color = Color(0.2, 0.8, 0.7, 1.0)
	p.process_material = custom_proc
	await _wait_frames(2)
	p.process_material = ppm_b
	await _wait_frames(2)

	# 3. Enable trails, mutate trail settings, then disable trails.
	var ribbon := RibbonTrailMesh.new()
	ribbon.size = 0.2
	ribbon.sections = 4
	ribbon.section_segments = 2
	ribbon.material = draw_mat
	p.draw_pass_1 = ribbon
	p.trail_enabled = true
	p.trail_lifetime = 0.3
	await _wait_frames(2)
	ribbon.sections = 8
	p.trail_lifetime = 0.5
	await _wait_frames(2)
	p.trail_enabled = false
	p.draw_pass_1 = quad
	await _wait_frames(2)

	# 4. Attach a sub-emitter while running, let it emit, then detach and free sub-emitter.
	var sub_p := GPUParticles3D.new()
	sub_p.amount = 16
	sub_p.lifetime = 1.0
	sub_p.fixed_fps = 60
	sub_p.interpolate = false
	sub_p.use_fixed_seed = true
	sub_p.seed = 19
	sub_p.local_coords = true
	sub_p.visibility_aabb = AABB(Vector3(-5, -5, -5), Vector3(10, 10, 10))
	var sub_ppm := ParticleProcessMaterial.new()
	sub_ppm.gravity = Vector3.ZERO
	sub_p.process_material = sub_ppm
	sub_p.draw_pass_1 = quad
	sub_p.emitting = false
	vp.add_child(sub_p)

	var ppm_sub := ParticleProcessMaterial.new()
	ppm_sub.sub_emitter_mode = ParticleProcessMaterial.SUB_EMITTER_CONSTANT
	ppm_sub.sub_emitter_frequency = 20.0
	ppm_sub.sub_emitter_amount_at_end = 1
	p.process_material = ppm_sub
	p.sub_emitter = p.get_path_to(sub_p)
	await _wait_frames(3)
	p.sub_emitter = NodePath("")
	await _wait_frames(1)
	sub_p.queue_free()
	await _wait_frames(1)

	# 5. Call restart() repeatedly while emitting, then free while still emitting.
	p.process_material = custom_proc
	for _r in range(3):
		p.restart()
		await _wait_frames(1)
	p.queue_free()
	await _wait_frames(2)

	# Final known deterministic particle scene.
	var p_final := GPUParticles3D.new()
	p_final.amount = 4
	p_final.lifetime = 10.0
	p_final.explosiveness = 1.0
	p_final.fixed_fps = 60
	p_final.interpolate = false
	p_final.use_fixed_seed = true
	p_final.seed = 42
	p_final.local_coords = true
	p_final.visibility_aabb = AABB(Vector3(-5, -5, -5), Vector3(10, 10, 10))
	p_final.process_material = _make_deterministic_particle_mat()
	p_final.draw_pass_1 = quad
	p_final.emitting = true
	vp.add_child(p_final)

	var img := await _render_and_read(vp, SETTLE_FRAMES + 4)
	var exp_colors := [
		Color(0.9, 0.2, 0.1),
		Color(0.2, 0.9, 0.3),
		Color(0.1, 0.3, 0.9),
		Color(0.8, 0.7, 0.2),
	]
	for i in range(4):
		_expect_rgb("final_particle_%d" % i, img, 16 + i * 32, 32, exp_colors[i], TOL_HDR)
	_expect_rgb("final_gap_0", img, 32, 32, Color.BLACK, TOL_HDR)
	_expect_rgb("final_gap_1", img, 64, 32, Color.BLACK, TOL_HDR)
	_expect_rgb("final_gap_2", img, 96, 32, Color.BLACK, TOL_HDR)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 8. rd_resources
# ---------------------------------------------------------------------------

func _rd_u_storage(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _rd_u_ubo(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_UNIFORM_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _rd_u_sampler_tex(binding: int, samp: RID, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
	u.binding = binding
	u.add_id(samp)
	u.add_id(tex)
	return u


func _rd_make_u32_bytes(vals: Array[int]) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(vals.size() * 4)
	for i in range(vals.size()):
		out.encode_u32(i * 4, vals[i])
	return out


func _rd_make_rgba_bytes(r: int, g: int, b: int, a: int, count: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(count * 4)
	for i in range(count):
		out[i * 4 + 0] = r
		out[i * 4 + 1] = g
		out[i * 4 + 2] = b
		out[i * 4 + 3] = a
	return out


func _rd_make_fullscreen_tri_vbuf(rd: RenderingDevice) -> RID:
	var vbytes := PackedByteArray()
	vbytes.resize(3 * 16)
	var pts := [
		Vector4(-1.0, -1.0, 0.0, 1.0),
		Vector4(3.0, -1.0, 0.0, 1.0),
		Vector4(-1.0, 3.0, 0.0, 1.0),
	]
	for i in range(3):
		var base := i * 16
		vbytes.encode_float(base + 0, pts[i].x)
		vbytes.encode_float(base + 4, pts[i].y)
		vbytes.encode_float(base + 8, pts[i].z)
		vbytes.encode_float(base + 12, pts[i].w)
	return rd.vertex_buffer_create(vbytes.size(), vbytes)


func _rd_make_tint_ubo(rd: RenderingDevice, r: float, g: float, b: float, a: float) -> RID:
	var ubytes := PackedByteArray()
	ubytes.resize(64)
	ubytes.fill(0)
	ubytes.encode_float(0, r)
	ubytes.encode_float(4, g)
	ubytes.encode_float(8, b)
	ubytes.encode_float(12, a)
	return rd.uniform_buffer_create(64, ubytes)


func _rd_make_color_target(rd: RenderingDevice, w: int, h: int) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = w
	fmt.height = h
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.usage_bits = (
		RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
		| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	)
	return rd.texture_create(fmt, RDTextureView.new())


func _rd_make_draw_pipeline(rd: RenderingDevice, shader: RID, fb_fmt: int, vfmt: int) -> RID:
	var raster := RDPipelineRasterizationState.new()
	raster.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var ms := RDPipelineMultisampleState.new()
	var ds := RDPipelineDepthStencilState.new()
	var blend := RDPipelineColorBlendState.new()
	blend.attachments = [RDPipelineColorBlendStateAttachment.new()]
	return rd.render_pipeline_create(
		shader,
		fb_fmt,
		vfmt,
		RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		raster,
		ms,
		ds,
		blend
	)


func _rd_handle_u32_result(actual: PackedByteArray, expected: Array[int], tag: String) -> void:
	_current_assertions += 1
	if actual.size() != expected.size() * 4:
		_record_error(tag, "%d bytes" % actual.size(), "%d bytes" % (expected.size() * 4))
	else:
		for i in range(expected.size()):
			var got := actual.decode_u32(i * 4)
			if got != expected[i]:
				_record_error(tag, "[%d]=%d" % [i, got], "[%d]=%d" % [i, expected[i]])
				break
	_rd_completed += 1
	if _rd_setup_done and _rd_completed >= _rd_expected:
		_rd_done = true


func _rd_on_u32_readback(actual: PackedByteArray, expected: Array[int], tag: String) -> void:
	call_deferred("_rd_handle_u32_result", actual, expected, tag)


func _rd_handle_rgba_result(actual: PackedByteArray, exp: Array[int], tag: String) -> void:
	_current_assertions += 1
	if actual.size() < 4:
		_record_error(tag, "%d bytes" % actual.size(), ">= 4 bytes")
	else:
		# Check first and last pixels within +-2/255 tolerance.
		var offsets: Array[int] = [0, actual.size() - 4]
		for off: int in offsets:
			var dr := absi(actual[off + 0] - exp[0])
			var dg := absi(actual[off + 1] - exp[1])
			var db := absi(actual[off + 2] - exp[2])
			var da := absi(actual[off + 3] - exp[3])
			if dr > 2 or dg > 2 or db > 2 or da > 2:
				_record_error(
					tag,
					"(%d, %d, %d, %d)" % [actual[off], actual[off + 1], actual[off + 2], actual[off + 3]],
					"(%d, %d, %d, %d)" % [exp[0], exp[1], exp[2], exp[3]]
				)
				break
	_rd_completed += 1
	if _rd_setup_done and _rd_completed >= _rd_expected:
		_rd_done = true


func _rd_on_rgba_readback(actual: PackedByteArray, exp: Array[int], tag: String) -> void:
	call_deferred("_rd_handle_rgba_result", actual, exp, tag)


func _rd_finish_setup(queued_count: int, errors: Array[String], checks: Array[Array]) -> void:
	for entry in checks:
		_expect_true(entry[0], entry[1], entry[2], entry[3])
	for err in errors:
		_current_errors.append(err)
	_rd_expected = queued_count
	_rd_setup_done = true
	if _rd_completed >= _rd_expected:
		_rd_done = true


func _rd_run_lifetime_ops(add_file: RDShaderFile, accum_file: RDShaderFile, draw_file: RDShaderFile) -> void:
	var rd := RenderingServer.get_rendering_device()
	var queued := 0
	var local_errors: Array[String] = []
	var local_checks: Array[Array] = []

	# 1. Compute dispatch: free input buffer and uniform set right after dispatch is recorded.
	var add_sh := rd.shader_create_from_spirv(add_file.get_spirv())
	var add_pipe := rd.compute_pipeline_create(add_sh)
	var in_buf := rd.storage_buffer_create(16, _rd_make_u32_bytes([10, 20, 30, 40]))
	var out_buf := rd.storage_buffer_create(16, _rd_make_u32_bytes([0, 0, 0, 0]))
	var add_uset := rd.uniform_set_create([
		_rd_u_storage(0, in_buf),
		_rd_u_storage(1, out_buf),
	], add_sh, 0)

	var cl := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(cl, add_pipe)
	rd.compute_list_bind_uniform_set(cl, add_uset, 0)
	rd.compute_list_dispatch(cl, 4, 1, 1)
	rd.compute_list_end()

	# Free uniform set, input buffer, pipeline, and shader right after recording!
	rd.free_rid(add_uset)
	rd.free_rid(in_buf)
	rd.free_rid(add_pipe)
	rd.free_rid(add_sh)

	_rd_deferred_free.append(out_buf)
	var err_c := rd.buffer_get_data_async(out_buf, _rd_on_u32_readback.bind([15, 25, 35, 45] as Array[int], "compute_free_after_record"))
	if err_c == OK:
		queued += 1
	else:
		local_errors.append("compute_readback: got err %d expected OK" % err_c)

	# 2. Graphics draw: free texture, sampler, UBO, vertex buffer, vertex array,
	# framebuffer, and uniform set immediately after draw_list_end().
	var draw_sh := rd.shader_create_from_spirv(draw_file.get_spirv())
	var pos_attr := RDVertexAttribute.new()
	pos_attr.location = 0
	pos_attr.format = RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT
	pos_attr.offset = 0
	pos_attr.stride = 16
	pos_attr.frequency = RenderingDevice.VERTEX_FREQUENCY_VERTEX
	var vfmt := rd.vertex_format_create([pos_attr])

	var dst_tex := _rd_make_color_target(rd, 4, 4)
	var fb := rd.framebuffer_create([dst_tex])
	var draw_pipe := _rd_make_draw_pipeline(rd, draw_sh, rd.framebuffer_get_format(fb), vfmt)

	var src_fmt := RDTextureFormat.new()
	src_fmt.width = 4
	src_fmt.height = 4
	src_fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	src_fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
	var src_tex := rd.texture_create(src_fmt, RDTextureView.new(), [_rd_make_rgba_bytes(200, 160, 120, 255, 16)])
	var samp := rd.sampler_create(RDSamplerState.new())
	var ubo := _rd_make_tint_ubo(rd, 0.5, 0.75, 0.25, 1.0)
	var draw_uset := rd.uniform_set_create([
		_rd_u_sampler_tex(0, samp, src_tex),
		_rd_u_ubo(1, ubo),
	], draw_sh, 0)
	var vbuf := _rd_make_fullscreen_tri_vbuf(rd)
	var varray := rd.vertex_array_create(3, vfmt, [vbuf])

	var dl := rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 1)]), 1.0, 0)
	rd.draw_list_bind_render_pipeline(dl, draw_pipe)
	rd.draw_list_bind_uniform_set(dl, draw_uset, 0)
	rd.draw_list_bind_vertex_array(dl, varray)
	rd.draw_list_draw(dl, false, 1)
	rd.draw_list_end()

	# Free resources immediately after draw_list_end() while commands are still pending.
	rd.free_rid(draw_uset)
	rd.free_rid(varray)
	rd.free_rid(vbuf)
	rd.free_rid(ubo)
	rd.free_rid(src_tex)
	rd.free_rid(samp)
	rd.free_rid(fb)

	_rd_deferred_free.append(dst_tex)
	var err_d := rd.texture_get_data_async(dst_tex, 0, _rd_on_rgba_readback.bind([100, 120, 30, 255] as Array[int], "draw_free_after_record"))
	if err_d == OK:
		queued += 1
	else:
		local_errors.append("draw_readback: got err %d expected OK" % err_d)

	# 3. Free a parent texture whose shared views and uniform sets depend on it.
	var parent_fmt := RDTextureFormat.new()
	parent_fmt.width = 4
	parent_fmt.height = 4
	parent_fmt.array_layers = 2
	parent_fmt.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	parent_fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	parent_fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
	var parent_tex := rd.texture_create(parent_fmt, RDTextureView.new(), [
		_rd_make_rgba_bytes(40, 200, 80, 255, 16),
		_rd_make_rgba_bytes(220, 60, 180, 255, 16),
	])
	var view_layer0 := rd.texture_create_shared_from_slice(RDTextureView.new(), parent_tex, 0, 0)
	var view_layer1 := rd.texture_create_shared_from_slice(RDTextureView.new(), parent_tex, 1, 0)
	var view_full := rd.texture_create_shared(RDTextureView.new(), parent_tex)

	var samp2 := rd.sampler_create(RDSamplerState.new())
	var ubo2 := _rd_make_tint_ubo(rd, 1.0, 1.0, 1.0, 1.0)
	var uset_l0 := rd.uniform_set_create([
		_rd_u_sampler_tex(0, samp2, view_layer0),
		_rd_u_ubo(1, ubo2),
	], draw_sh, 0)
	var uset_l1 := rd.uniform_set_create([
		_rd_u_sampler_tex(0, samp2, view_layer1),
		_rd_u_ubo(1, ubo2),
	], draw_sh, 0)

	var shared_dst := _rd_make_color_target(rd, 4, 4)
	var shared_fb := rd.framebuffer_create([shared_dst])
	var vbuf2 := _rd_make_fullscreen_tri_vbuf(rd)
	var varray2 := rd.vertex_array_create(3, vfmt, [vbuf2])

	var dl2 := rd.draw_list_begin(shared_fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 1)]), 1.0, 0)
	rd.draw_list_bind_render_pipeline(dl2, draw_pipe)
	rd.draw_list_bind_uniform_set(dl2, uset_l1, 0)
	rd.draw_list_bind_vertex_array(dl2, varray2)
	rd.draw_list_draw(dl2, false, 1)
	rd.draw_list_end()

	# Free ONLY the parent texture — its dependent shared views and uniform sets must cascade cleanly.
	rd.free_rid(parent_tex)
	local_checks.append(["shared_view0_invalidated", not rd.texture_is_valid(view_layer0), "still valid", "invalid after parent free"])
	local_checks.append(["shared_view1_invalidated", not rd.texture_is_valid(view_layer1), "still valid", "invalid after parent free"])
	local_checks.append(["shared_full_invalidated", not rd.texture_is_valid(view_full), "still valid", "invalid after parent free"])
	local_checks.append(["shared_uset0_invalidated", not rd.uniform_set_is_valid(uset_l0), "still valid", "invalid after parent free"])
	local_checks.append(["shared_uset1_invalidated", not rd.uniform_set_is_valid(uset_l1), "still valid", "invalid after parent free"])

	rd.free_rid(varray2)
	rd.free_rid(vbuf2)
	rd.free_rid(ubo2)
	rd.free_rid(samp2)
	rd.free_rid(shared_fb)
	rd.free_rid(draw_pipe)
	rd.free_rid(draw_sh)

	_rd_deferred_free.append(shared_dst)
	var err_s := rd.texture_get_data_async(shared_dst, 0, _rd_on_rgba_readback.bind([220, 60, 180, 255] as Array[int], "shared_parent_free_draw"))
	if err_s == OK:
		queued += 1
	else:
		local_errors.append("shared_readback: got err %d expected OK" % err_s)

	# 4. 1000 small buffers created, dispatched, and freed in a single frame.
	var accum_sh := rd.shader_create_from_spirv(accum_file.get_spirv())
	var accum_pipe := rd.compute_pipeline_create(accum_sh)
	var accum_buf := rd.storage_buffer_create(16, _rd_make_u32_bytes([0, 0, 0, 0]))

	var small_bufs: Array[RID] = []
	var small_usets: Array[RID] = []
	small_bufs.resize(1000)
	small_usets.resize(1000)

	var cl_many := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(cl_many, accum_pipe)
	for i in range(1000):
		var sb := rd.storage_buffer_create(16, _rd_make_u32_bytes([i, 0, 0, 0]))
		var su := rd.uniform_set_create([
			_rd_u_storage(0, sb),
			_rd_u_storage(1, accum_buf),
		], accum_sh, 0)
		small_bufs[i] = sb
		small_usets[i] = su
		rd.compute_list_bind_uniform_set(cl_many, su, 0)
		rd.compute_list_dispatch(cl_many, 1, 1, 1)
	rd.compute_list_end()

	# Free all 1000 uniform sets and 1000 buffers in the same frame!
	for i in range(1000):
		rd.free_rid(small_usets[i])
		rd.free_rid(small_bufs[i])
	rd.free_rid(accum_pipe)
	rd.free_rid(accum_sh)

	_rd_deferred_free.append(accum_buf)
	# Sum of 0..999 = 999 * 1000 / 2 = 499500.
	var err_m := rd.buffer_get_data_async(accum_buf, _rd_on_u32_readback.bind([499500, 0, 0, 0] as Array[int], "1000_small_buffers"))
	if err_m == OK:
		queued += 1
	else:
		local_errors.append("1000_bufs_readback: got err %d expected OK" % err_m)

	call_deferred("_rd_finish_setup", queued, local_errors, local_checks)


func _rd_free_deferred() -> void:
	var rd := RenderingServer.get_rendering_device()
	for rid in _rd_deferred_free:
		if rid.is_valid():
			rd.free_rid(rid)
	_rd_deferred_free.clear()


func _check_rd_resources() -> bool:
	var add_file := load("res://rd_add_const.glsl") as RDShaderFile
	var accum_file := load("res://rd_accum_one.glsl") as RDShaderFile
	var draw_file := load("res://rd_draw_tex_ubo.glsl") as RDShaderFile
	if add_file == null or accum_file == null or draw_file == null:
		_record_error("load_shaders", "null RDShaderFile", "imported GLSL shaders")
		return true

	_rd_expected = 0
	_rd_completed = 0
	_rd_setup_done = false
	_rd_done = false
	_rd_deferred_free.clear()

	RenderingServer.call_on_render_thread(_rd_run_lifetime_ops.bind(add_file, accum_file, draw_file))

	var deadline := Time.get_ticks_msec() + int(ASYNC_WAIT_SECONDS * 1000.0)
	while not _rd_done and Time.get_ticks_msec() < deadline:
		await _wait_frames(1)
	if not _rd_done:
		_record_error("async_wait", "timed out after %d s" % ASYNC_WAIT_SECONDS, "all readbacks completed")

	RenderingServer.call_on_render_thread(_rd_free_deferred)
	await _wait_frames(2)

	# Confirm scene rendering is still healthy after RD lifetime stress.
	var vp := _create_vp_2d(Vector2i(32, 32), false)
	var cr := ColorRect.new()
	cr.size = Vector2(32, 32)
	cr.color = Color(0.3, 0.7, 0.5, 1.0)
	vp.add_child(cr)
	var img := await _render_and_read(vp)
	_expect_rgba("scene_after_rd", img, 16, 16, Color(0.3, 0.7, 0.5, 1.0))
	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 9. no_leaks
# ---------------------------------------------------------------------------

func _make_large_array_mesh(tri_count: int) -> ArrayMesh:
	var verts := PackedVector3Array()
	verts.resize(tri_count * 3)
	for i in range(tri_count):
		var x := -1.5 + 3.0 * (float(i) / float(tri_count))
		verts[i * 3 + 0] = Vector3(x, -0.5, 0.0)
		verts[i * 3 + 1] = Vector3(x + 0.01, -0.5, 0.0)
		verts[i * 3 + 2] = Vector3(x, 0.5, 0.0)
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	return mesh


func _run_leak_cycle(tr: TextureRect, mi: MeshInstance3D, mat: Material, step: int) -> void:
	# Allocate a 256x256 RGBA8 texture (256 KiB) and a 2000-triangle mesh (~72 KiB).
	var tex := _make_solid_tex(
		256, 256,
		Color(0.2 + float(step % 5) * 0.15, 0.6, 0.4, 1.0),
		Image.FORMAT_RGBA8
	)
	var mesh := _make_large_array_mesh(2000)
	tr.texture = tex
	mi.mesh = mesh
	mi.material_override = mat
	await _wait_frames(1)
	tr.texture = null
	mi.mesh = null
	mi.material_override = null


func _check_no_leaks() -> bool:
	var vp2d := _create_vp_2d(Vector2i(64, 64), false)
	var tr := TextureRect.new()
	tr.size = Vector2(64, 64)
	tr.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	tr.stretch_mode = TextureRect.STRETCH_SCALE
	vp2d.add_child(tr)

	var s3d := _create_vp_3d(Vector2i(64, 64), true, Color.BLACK)
	var vp3d: SubViewport = s3d["vp"]
	var mi := MeshInstance3D.new()
	vp3d.add_child(mi)
	var mat := _make_mat("shader_type spatial;\nrender_mode unshaded, cull_disabled;\nvoid fragment() { ALBEDO = vec3(0.4, 0.8, 0.2); }\n")

	# Warm up renderer caches and flush deferred frees before capturing baseline.
	for w in range(3):
		await _run_leak_cycle(tr, mi, mat, w)
	await _wait_frames(8)

	var start_tex := RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TEXTURE_MEM_USED)
	var start_buf := RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_BUFFER_MEM_USED)

	# Verify the allocated resources actually register in memory counters during a cycle.
	var probe_tex := _make_solid_tex(256, 256, Color(0.5, 0.5, 0.5, 1.0), Image.FORMAT_RGBA8)
	var probe_mesh := _make_large_array_mesh(2000)
	tr.texture = probe_tex
	mi.mesh = probe_mesh
	mi.material_override = mat
	await _wait_frames(2)
	var peak_tex := RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TEXTURE_MEM_USED)
	var peak_buf := RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_BUFFER_MEM_USED)
	tr.texture = null
	mi.mesh = null
	mi.material_override = null
	probe_tex = null
	probe_mesh = null
	await _wait_frames(8)

	_expect_true("tex_mem_grows_while_alive", peak_tex > start_tex, str(peak_tex), "> %d" % start_tex)
	_expect_true("buf_mem_grows_while_alive", peak_buf > start_buf, str(peak_buf), "> %d" % start_buf)

	# Repeat create/draw/free cycle 50 times.
	for i in range(50):
		await _run_leak_cycle(tr, mi, mat, i)

	# Wait for deferred GPU frees and memory info cache update.
	await _wait_frames(10)

	var end_tex := RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TEXTURE_MEM_USED)
	var end_buf := RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_BUFFER_MEM_USED)
	_expect_int("texture_mem_returned", end_tex, start_tex)
	_expect_int("buffer_mem_returned", end_buf, start_buf)

	# End with a known scene check.
	var final_col := Color(0.7, 0.25, 0.6, 1.0)
	tr.texture = _make_solid_tex(16, 16, final_col, Image.FORMAT_RGBA8)
	var img := await _render_and_read(vp2d)
	_expect_rgba("final_after_no_leaks", img, 32, 32, final_col)

	await _dispose_vp(vp2d)
	await _dispose_vp(vp3d)
	return true
