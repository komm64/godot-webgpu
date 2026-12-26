extends Node
## Godot shading language checks in 2D and 3D Forward+ scenes.
## Exercises user shaders (Shader.code / ShaderInclude) and compares readback
## pixels against expected values computed in GDScript.

const TITLE := "Godot shader"
const TOL_8BIT := 2.0 / 255.0 + 0.0002
const TOL_HDR := 0.005
const SETTLE_FRAMES := 5

var _failed_checks: Array[String] = []
var _current_name := ""
var _current_errors: Array[String] = []
var _current_skip := ""
var _current_assertions := 0


func _ready() -> void:
	print("rendering method: ", RenderingServer.get_current_rendering_method())
	if RenderingServer.get_rendering_device() == null:
		print("%s check: FAILED (no RenderingDevice)" % TITLE)
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "canvas_builtins", "fn": _check_canvas_builtins},
		{"name": "canvas_screen_texture", "fn": _check_canvas_screen_texture},
		{"name": "canvas_light", "fn": _check_canvas_light},
		{"name": "spatial_builtins", "fn": _check_spatial_builtins},
		{"name": "spatial_screen_and_depth", "fn": _check_spatial_screen_and_depth},
		{"name": "uniform_types", "fn": _check_uniform_types},
		{"name": "sampler_uniforms", "fn": _check_sampler_uniforms},
		{"name": "integer_samplers", "fn": _check_integer_samplers},
		{"name": "integer_texture_function", "fn": _check_integer_texture_function},
		{"name": "global_and_instance_uniforms", "fn": _check_global_and_instance_uniforms},
		{"name": "varyings", "fn": _check_varyings},
		{"name": "functions_and_structs", "fn": _check_functions_and_structs},
		{"name": "render_modes", "fn": _check_render_modes},
		{"name": "sky_shader", "fn": _check_sky_shader},
		{"name": "particle_shader", "fn": _check_particle_shader},
	]

	for check in checks:
		_current_name = check["name"]
		_current_errors = []
		_current_skip = ""
		_current_assertions = 0

		# A run-time error ends a check early, and only a check that reached its end returns true.
		var finished: Variant = await check["fn"].call()
		if finished != true:
			_record_error("completion", "a check that stopped early", "a check that runs to its end")

		if _current_skip.is_empty() and _current_assertions == 0 and _current_errors.is_empty():
			_record_error("setup", "no pixel checked", "at least one assertion")

		if not _current_errors.is_empty():
			for err_line in _current_errors:
				print("FAILED: %s: %s" % [_current_name, err_line])
			_failed_checks.append(_current_name)
		elif not _current_skip.is_empty():
			print("skipped: %s: %s" % [_current_name, _current_skip])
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


func _expect_rgb(case_name: String, img: Image, x: int, y: int, exp: Color, tol: float = TOL_8BIT) -> void:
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


func _expect_rgba(case_name: String, img: Image, x: int, y: int, exp: Color, tol: float = TOL_8BIT) -> void:
	_current_assertions += 1
	if img == null:
		_record_error(case_name, "null image", "valid Image")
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


func _expect_gt(case_name: String, a: float, b: float) -> void:
	_current_assertions += 1
	if not (a > b):
		_record_error(case_name, "%.5f" % a, "> %.5f" % b)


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
	for _i in range(frames):
		await RenderingServer.frame_post_draw
	return vp.get_texture().get_image()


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


func _make_solid_tex(w: int, h: int, color: Color) -> ImageTexture:
	var img := Image.create_empty(w, h, false, Image.FORMAT_RGBA8)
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


# ---------------------------------------------------------------------------
# 1. canvas_builtins
# ---------------------------------------------------------------------------

func _check_canvas_builtins() -> bool:
	var vp := _create_vp_2d(Vector2i(128, 64), false)

	var bg := ColorRect.new()
	bg.position = Vector2(0, 0)
	bg.size = Vector2(128, 64)
	bg.color = Color(0, 0, 0, 1)
	vp.add_child(bg)

	# 8x4 texture with known per-texel RGBA8 values.
	var tex_img := Image.create_empty(8, 4, false, Image.FORMAT_RGBA8)
	for ty in range(4):
		for tx in range(8):
			tex_img.set_pixel(tx, ty, Color(tx / 8.0 + 0.05, ty / 4.0 + 0.1, 0.5, 1.0))
	var tex := ImageTexture.create_from_image(tex_img)

	# Tile 1: TextureRect (0..32, 0..32) testing UV, TEXTURE, TEXTURE_PIXEL_SIZE, SCREEN_UV, FRAGCOORD.x.
	var tr := TextureRect.new()
	tr.position = Vector2(0, 0)
	tr.size = Vector2(32, 32)
	tr.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
	tr.stretch_mode = TextureRect.STRETCH_SCALE
	tr.texture = tex
	tr.texture_filter = CanvasItem.TEXTURE_FILTER_NEAREST
	tr.material = _make_mat("""
shader_type canvas_item;
render_mode unshaded;
void fragment() {
	if (UV.x < 0.5 && UV.y < 0.5) {
		COLOR = vec4(UV.x, UV.y, 0.25, 1.0);
	} else if (UV.x >= 0.5 && UV.y < 0.5) {
		COLOR = texture(TEXTURE, UV);
	} else if (UV.x < 0.5 && UV.y >= 0.5) {
		COLOR = vec4(TEXTURE_PIXEL_SIZE.x * 4.0, TEXTURE_PIXEL_SIZE.y * 2.0, 0.75, 1.0);
	} else {
		COLOR = vec4(SCREEN_UV.x, SCREEN_UV.y, FRAGCOORD.x / 128.0, 1.0);
	}
}
""")
	vp.add_child(tr)

	# Tile 2: ColorRect at (32, 0) size (16, 16), vertex shader shifts VERTEX by (+16, +8) -> (48..64, 8..24).
	# Checks vertex VERTEX shift, vertex COLOR, fragment COLOR, fragment VERTEX, FRAGCOORD.y.
	var cr := ColorRect.new()
	cr.position = Vector2(32, 0)
	cr.size = Vector2(16, 16)
	cr.color = Color(0.2, 0.6, 0.8, 1.0)
	cr.material = _make_mat("""
shader_type canvas_item;
render_mode unshaded;
varying vec4 v_col;
void vertex() {
	VERTEX += vec2(16.0, 8.0);
	v_col = COLOR;
}
void fragment() {
	if (UV.y < 0.5) {
		COLOR = vec4(v_col.r, COLOR.g, FRAGCOORD.y / 64.0, 1.0);
	} else {
		COLOR = vec4(VERTEX.x / 128.0, VERTEX.y / 64.0, COLOR.b, 1.0);
	}
}
""")
	vp.add_child(cr)

	# Tile 3: MultiMeshInstance2D at y=48 testing INSTANCE_CUSTOM and per-instance COLOR.
	var mm := MultiMesh.new()
	mm.transform_format = MultiMesh.TRANSFORM_2D
	mm.use_colors = true
	mm.use_custom_data = true
	mm.instance_count = 4
	var qm := QuadMesh.new()
	qm.size = Vector2(16, 16)
	mm.mesh = qm

	var inst_xs := [16.0, 48.0, 80.0, 112.0]
	var inst_customs := [
		Color(0.2, 0.4, 0.6, 0.8),
		Color(0.8, 0.2, 0.4, 0.6),
		Color(0.4, 0.8, 0.2, 0.5),
		Color(0.6, 0.5, 0.9, 0.3),
	]
	var inst_colors := [
		Color(0.9, 0.1, 0.2, 1.0),
		Color(0.1, 0.9, 0.3, 1.0),
		Color(0.3, 0.2, 0.9, 1.0),
		Color(0.7, 0.8, 0.1, 1.0),
	]
	for i in range(4):
		mm.set_instance_transform_2d(i, Transform2D(0.0, Vector2(inst_xs[i], 48.0)))
		mm.set_instance_color(i, inst_colors[i])
		mm.set_instance_custom_data(i, inst_customs[i])

	var mmi := MultiMeshInstance2D.new()
	mmi.multimesh = mm
	mmi.material = _make_mat("""
shader_type canvas_item;
render_mode unshaded;
varying vec4 v_custom;
varying vec2 v_uv;
void vertex() {
	v_custom = INSTANCE_CUSTOM;
	v_uv = UV;
}
void fragment() {
	if (v_uv.x < 0.5) {
		COLOR = vec4(v_custom.rgb, 1.0);
	} else {
		COLOR = vec4(v_custom.a, COLOR.r, COLOR.g, 1.0);
	}
}
""")
	vp.add_child(mmi)

	var img := await _render_and_read(vp)

	# Tile 1 assertions.
	_expect_rgb("UV", img, 8, 8, Color(8.5 / 32.0, 8.5 / 32.0, 0.25))
	# At (22, 10) inside 32x32 rect: UV = (22.5/32, 10.5/32) -> texel (5, 1) of 8x4 texture.
	_expect_rgb("TEXTURE", img, 22, 10, Color(5.0 / 8.0 + 0.05, 1.0 / 4.0 + 0.1, 0.5))
	_expect_rgb("TEXTURE_PIXEL_SIZE", img, 8, 24, Color(4.0 / 8.0, 2.0 / 4.0, 0.75))
	_expect_rgb("SCREEN_UV_FRAGCOORD_x", img, 24, 24, Color(24.5 / 128.0, 24.5 / 64.0, 24.5 / 128.0))

	# Tile 2 assertions: original position (36, 4) must be empty black; shifted area (48..64, 8..24) populated.
	_expect_rgb("VERTEX_shift_old_empty", img, 36, 4, Color(0, 0, 0))
	_expect_rgb("COLOR_and_FRAGCOORD_y", img, 56, 12, Color(0.2, 0.6, 12.5 / 64.0))
	_expect_rgb("fragment_VERTEX", img, 56, 20, Color(56.5 / 128.0, 20.5 / 64.0, 0.8))

	# Tile 3 assertions: MultiMesh2D INSTANCE_CUSTOM and per-instance COLOR.
	for i in range(4):
		var cx := int(inst_xs[i])
		var cu: Color = inst_customs[i]
		var co: Color = inst_colors[i]
		_expect_rgb("INSTANCE_CUSTOM_rgb_%d" % i, img, cx - 4, 48, Color(cu.r, cu.g, cu.b))
		_expect_rgb("INSTANCE_CUSTOM_a_and_COLOR_%d" % i, img, cx + 4, 48, Color(cu.a, co.r, co.g))

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 2. canvas_screen_texture
# ---------------------------------------------------------------------------

func _check_canvas_screen_texture() -> bool:
	# Part A: sharp hint_screen_texture with BackBufferCopy.
	var vp := _create_vp_2d(Vector2i(64, 64), false)

	var left_rect := ColorRect.new()
	left_rect.position = Vector2(0, 0)
	left_rect.size = Vector2(32, 64)
	left_rect.color = Color(0.2, 0.4, 0.8, 1.0)
	vp.add_child(left_rect)

	var right_rect := ColorRect.new()
	right_rect.position = Vector2(32, 0)
	right_rect.size = Vector2(32, 64)
	right_rect.color = Color(0.8, 0.3, 0.1, 1.0)
	vp.add_child(right_rect)

	var bbc := BackBufferCopy.new()
	bbc.copy_mode = BackBufferCopy.COPY_MODE_VIEWPORT
	vp.add_child(bbc)

	var overlay := ColorRect.new()
	overlay.position = Vector2(0, 0)
	overlay.size = Vector2(64, 64)
	overlay.material = _make_mat("""
shader_type canvas_item;
render_mode unshaded;
uniform sampler2D screen_tex : hint_screen_texture, filter_nearest;
void fragment() {
	vec4 c = texture(screen_tex, SCREEN_UV);
	COLOR = vec4(c.b, c.r, c.g, 1.0);
}
""")
	vp.add_child(overlay)

	var img := await _render_and_read(vp)
	_expect_rgb("screen_texture_left", img, 16, 32, Color(0.8, 0.2, 0.4))
	_expect_rgb("screen_texture_right", img, 48, 32, Color(0.1, 0.8, 0.3))
	await _dispose_vp(vp)

	# Part B: hint_screen_texture with filter_linear_mipmap at explicit mip levels over a constant color.
	var vp2 := _create_vp_2d(Vector2i(64, 64), false)

	var solid := ColorRect.new()
	solid.position = Vector2(0, 0)
	solid.size = Vector2(64, 64)
	solid.color = Color(0.25, 0.5, 0.75, 1.0)
	vp2.add_child(solid)

	var bbc2 := BackBufferCopy.new()
	bbc2.copy_mode = BackBufferCopy.COPY_MODE_VIEWPORT
	vp2.add_child(bbc2)

	var mip_overlay := ColorRect.new()
	mip_overlay.position = Vector2(0, 0)
	mip_overlay.size = Vector2(64, 64)
	mip_overlay.material = _make_mat("""
shader_type canvas_item;
render_mode unshaded;
uniform sampler2D screen_tex : hint_screen_texture, filter_linear_mipmap;
void fragment() {
	float lod = (UV.x < 0.5) ? 2.0 : 3.0;
	vec4 c = textureLod(screen_tex, SCREEN_UV, lod);
	COLOR = vec4(c.g, c.b, c.r, 1.0);
}
""")
	vp2.add_child(mip_overlay)

	var img2 := await _render_and_read(vp2)
	_expect_rgb("screen_texture_mip2", img2, 16, 32, Color(0.5, 0.75, 0.25))
	_expect_rgb("screen_texture_mip3", img2, 48, 32, Color(0.5, 0.75, 0.25))
	await _dispose_vp(vp2)
	return true


# ---------------------------------------------------------------------------
# 3. canvas_light
# ---------------------------------------------------------------------------

func _check_canvas_light() -> bool:
	var vp := _create_vp_2d(Vector2i(64, 32), false)

	var bg := ColorRect.new()
	bg.size = Vector2(64, 32)
	bg.color = Color(0, 0, 0, 1)
	vp.add_child(bg)

	var light := DirectionalLight2D.new()
	light.color = Color(0.5, 0.75, 1.0, 1.0)
	light.energy = 0.8
	light.blend_mode = Light2D.BLEND_MODE_ADD
	vp.add_child(light)

	var lit_rect := ColorRect.new()
	lit_rect.position = Vector2(0, 0)
	lit_rect.size = Vector2(32, 32)
	lit_rect.material = _make_mat("""
shader_type canvas_item;
void fragment() {
	COLOR = vec4(0.2, 0.1, 0.05, 1.0);
}
void light() {
	float dir_ok = LIGHT_IS_DIRECTIONAL ? 1.0 : 0.0;
	LIGHT = vec4(LIGHT_COLOR.rgb * LIGHT_ENERGY * 0.5 * dir_ok, 1.0);
}
""")
	vp.add_child(lit_rect)

	var unshaded_rect := ColorRect.new()
	unshaded_rect.position = Vector2(32, 0)
	unshaded_rect.size = Vector2(32, 32)
	unshaded_rect.material = _make_mat("""
shader_type canvas_item;
render_mode unshaded;
void fragment() {
	COLOR = vec4(0.2, 0.1, 0.05, 1.0);
}
void light() {
	LIGHT = vec4(1.0, 1.0, 1.0, 1.0);
}
""")
	vp.add_child(unshaded_rect)

	var img := await _render_and_read(vp)
	# Lit: base (0.2, 0.1, 0.05) + (0.5, 0.75, 1.0) * 0.8 * 0.5 = (0.4, 0.4, 0.45).
	_expect_rgb("lit_directional", img, 16, 16, Color(0.4, 0.4, 0.45))
	# Unshaded: light() must not run.
	_expect_rgb("unshaded", img, 48, 16, Color(0.2, 0.1, 0.05))

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 4. spatial_builtins
# ---------------------------------------------------------------------------

func _check_spatial_builtins() -> bool:
	# Part A: matrices, world positions, and VIEWPORT_SIZE.
	var s := _create_vp_3d(Vector2i(128, 64), true)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam.fov = 60.0
	cam.near = 0.5
	cam.far = 20.0
	cam.position = Vector3(1.5, 2.0, 5.0)

	var mat_a := _make_mat("""
shader_type spatial;
render_mode unshaded;
void fragment() {
	int col = int(floor(UV.x * 4.0));
	int row = int(floor(UV.y * 2.0));
	int cell = row * 4 + col;
	if (cell == 0) {
		ALBEDO = MODEL_MATRIX[3].xyz * 0.25;
	} else if (cell == 1) {
		ALBEDO = vec3(MODEL_MATRIX[0].x, MODEL_MATRIX[1].y, MODEL_MATRIX[2].z) * 0.5;
	} else if (cell == 2) {
		ALBEDO = VIEW_MATRIX[3].xyz * 0.1 + vec3(0.5);
	} else if (cell == 3) {
		ALBEDO = INV_VIEW_MATRIX[3].xyz * 0.1;
	} else if (cell == 4) {
		// Verify PROJECTION_MATRIX maps view points (1,1,-2) and (0,0,-near)/(0,0,-far).
		vec4 p_near = PROJECTION_MATRIX * vec4(0.0, 0.0, -0.5, 1.0);
		vec4 p_far = PROJECTION_MATRIX * vec4(0.0, 0.0, -20.0, 1.0);
		vec4 p_mid = PROJECTION_MATRIX * vec4(1.0, 0.5, -2.0, 1.0);
		ALBEDO = vec3(p_near.z / p_near.w, p_far.z / p_far.w, abs(p_mid.x / p_mid.w));
	} else if (cell == 5) {
		ALBEDO = CAMERA_POSITION_WORLD * 0.1;
	} else if (cell == 6) {
		ALBEDO = NODE_POSITION_WORLD * 0.25;
	} else {
		mat4 id_m = VIEW_MATRIX * INV_VIEW_MATRIX;
		ALBEDO = vec3(VIEWPORT_SIZE.x / 256.0, VIEWPORT_SIZE.y / 256.0, id_m[0].x * 0.5 + id_m[3].w * 0.25);
	}
}
""")
	var quad := _make_quad_node(6.0, 3.0, mat_a, Vector3(1.5, 2.0, 2.5))
	quad.scale = Vector3(1.2, 0.8, 1.0)
	vp.add_child(quad)

	var img := await _render_and_read(vp)
	var cam_view := cam.global_transform.affine_inverse()
	var fov_rad := deg_to_rad(60.0)
	var aspect := 128.0 / 64.0
	var proj_x_mid := 1.0 / (2.0 * tan(fov_rad * 0.5) * aspect)

	# Sample centers of the 4x2 grid in the 128x64 viewport (quad covers whole screen).
	var xs := [16, 48, 80, 112]
	var ys := [16, 48]
	# Note: QuadMesh UV.y=0 is at the top of the quad (screen y=0..32 -> row=0), UV.y=1 at bottom (row=1).
	_expect_rgb("MODEL_MATRIX_pos", img, xs[0], ys[0], Color(1.5 * 0.25, 2.0 * 0.25, 2.5 * 0.25), TOL_HDR)
	_expect_rgb("MODEL_MATRIX_scale", img, xs[1], ys[0], Color(1.2 * 0.5, 0.8 * 0.5, 1.0 * 0.5), TOL_HDR)
	_expect_rgb("VIEW_MATRIX_pos", img, xs[2], ys[0], Color(cam_view.origin.x * 0.1 + 0.5, cam_view.origin.y * 0.1 + 0.5, cam_view.origin.z * 0.1 + 0.5), TOL_HDR)
	_expect_rgb("INV_VIEW_MATRIX_pos", img, xs[3], ys[0], Color(0.15, 0.20, 0.50), TOL_HDR)
	_expect_rgb("PROJECTION_MATRIX", img, xs[0], ys[1], Color(1.0, 0.0, proj_x_mid), TOL_HDR)
	_expect_rgb("CAMERA_POSITION_WORLD", img, xs[1], ys[1], Color(0.15, 0.20, 0.50), TOL_HDR)
	_expect_rgb("NODE_POSITION_WORLD", img, xs[2], ys[1], Color(1.5 * 0.25, 2.0 * 0.25, 2.5 * 0.25), TOL_HDR)
	_expect_rgb("VIEWPORT_SIZE_and_VIEW_INV", img, xs[3], ys[1], Color(128.0 / 256.0, 64.0 / 256.0, 0.75), TOL_HDR)
	await _dispose_vp(vp)

	# Part B: INSTANCE_ID, VERTEX_ID, FRONT_FACING.
	var s2 := _create_vp_3d(Vector2i(128, 64), true)
	var vp2: SubViewport = s2["vp"]
	var cam2: Camera3D = s2["cam"]
	cam2.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam2.size = 4.0 # Vertical [-2, 2], horizontal [-4, 4] for 2:1 aspect.

	# Top row (y = +1.0): MultiMeshInstance3D with 4 instances checking INSTANCE_ID.
	var mm3 := MultiMesh.new()
	mm3.transform_format = MultiMesh.TRANSFORM_3D
	mm3.instance_count = 4
	var q3 := QuadMesh.new()
	q3.size = Vector2(1.4, 1.4)
	mm3.mesh = q3
	var mm_xs := [-3.0, -1.0, 1.0, 3.0]
	for i in range(4):
		mm3.set_instance_transform(i, Transform3D(Basis.IDENTITY, Vector3(mm_xs[i], 1.0, 0.0)))
	var mmi3 := MultiMeshInstance3D.new()
	mmi3.multimesh = mm3
	mmi3.material_override = _make_mat("""
shader_type spatial;
render_mode unshaded;
varying flat int v_iid;
void vertex() {
	v_iid = INSTANCE_ID;
}
void fragment() {
	ALBEDO = vec3(float(v_iid + 1) * 0.2, 0.25, 0.75);
}
""")
	vp2.add_child(mmi3)

	# Bottom-left (centered around x = -2.0, y = -1.0): triangle checking VERTEX_ID 0, 1, 2.
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = PackedVector3Array([
		Vector3(-3.2, -1.8, 0.0), # VERTEX_ID 0
		Vector3(-0.8, -1.8, 0.0), # VERTEX_ID 1
		Vector3(-2.0, -0.2, 0.0), # VERTEX_ID 2
	])
	var tri_mesh := ArrayMesh.new()
	tri_mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	var tri_mi := MeshInstance3D.new()
	tri_mi.mesh = tri_mesh
	tri_mi.material_override = _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
varying vec3 v_vid_col;
void vertex() {
	if (VERTEX_ID == 0) {
		v_vid_col = vec3(0.9, 0.0, 0.0);
	} else if (VERTEX_ID == 1) {
		v_vid_col = vec3(0.0, 0.9, 0.0);
	} else {
		v_vid_col = vec3(0.0, 0.0, 0.9);
	}
}
void fragment() {
	ALBEDO = v_vid_col;
}
""")
	vp2.add_child(tri_mi)

	# Bottom-right: two quads checking FRONT_FACING (left front-facing, right rotated PI -> back-facing).
	var ff_mat := _make_mat("""
shader_type spatial;
render_mode unshaded, cull_disabled;
void fragment() {
	ALBEDO = FRONT_FACING ? vec3(0.2, 0.8, 0.3) : vec3(0.8, 0.2, 0.3);
}
""")
	var q_front := _make_quad_node(1.4, 1.4, ff_mat, Vector3(1.0, -1.0, 0.0))
	var q_back := _make_quad_node(1.4, 1.4, ff_mat, Vector3(3.0, -1.0, 0.0))
	q_back.rotation.y = PI
	vp2.add_child(q_front)
	vp2.add_child(q_back)

	var img2 := await _render_and_read(vp2)

	# Screen mapping for ortho size 4.0 on 128x64: x_px = (world_x + 4.0) * 16.0, y_px = (2.0 - world_y) * 16.0.
	for i in range(4):
		var px := int(round((mm_xs[i] + 4.0) * 16.0))
		_expect_rgb("INSTANCE_ID_%d" % i, img2, px, 16, Color((i + 1) * 0.2, 0.25, 0.75), TOL_HDR)

	# Centroid of triangle: ((-3.2 - 0.8 - 2.0)/3, (-1.8 - 1.8 - 0.2)/3) = (-2.0, -1.2667) -> px (32, 52).
	var p_cen := Vector2(-2.0, -3.8 / 3.0)
	var px_c := int(floor((p_cen.x + 4.0) * 16.0))
	var py_c := int(floor((2.0 - p_cen.y) * 16.0))
	# Compute exact expected barycentric weights at pixel center (px_c + 0.5, py_c + 0.5).
	var wx_c := (px_c + 0.5) / 16.0 - 4.0
	var wy_c := 2.0 - (py_c + 0.5) / 16.0
	var w2_c := (wy_c - (-1.8)) / ((-0.2) - (-1.8))
	var w1_c := ((wx_c - (-3.2)) - w2_c * ((-2.0) - (-3.2))) / ((-0.8) - (-3.2))
	var w0_c := 1.0 - w1_c - w2_c
	_expect_rgb("VERTEX_ID_centroid", img2, px_c, py_c, Color(w0_c * 0.9, w1_c * 0.9, w2_c * 0.9), 0.02)

	# Also check near vertex 0 and vertex 1 to distinguish all three vertices.
	var px_v0 := 18 # world x = -2.84375, y = -1.65625
	var py_v0 := 58
	var wx0 := (px_v0 + 0.5) / 16.0 - 4.0
	var wy0 := 2.0 - (py_v0 + 0.5) / 16.0
	var b2 := (wy0 + 1.8) / 1.6
	var b1 := ((wx0 + 3.2) - b2 * 1.2) / 2.4
	var b0 := 1.0 - b1 - b2
	_expect_rgb("VERTEX_ID_near_v0", img2, px_v0, py_v0, Color(b0 * 0.9, b1 * 0.9, b2 * 0.9), 0.02)

	_expect_rgb("FRONT_FACING_true", img2, 80, 48, Color(0.2, 0.8, 0.3), TOL_HDR)
	_expect_rgb("FRONT_FACING_false", img2, 112, 48, Color(0.8, 0.2, 0.3), TOL_HDR)
	await _dispose_vp(vp2)
	return true


# ---------------------------------------------------------------------------
# 5. spatial_screen_and_depth
# ---------------------------------------------------------------------------

func _check_spatial_screen_and_depth() -> bool:
	var s := _create_vp_3d(Vector2i(128, 64), true)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam.fov = 60.0
	cam.near = 0.5
	cam.far = 20.0
	cam.position = Vector3(0.0, 0.0, 0.0)

	# Left opaque plane at Z = -4.0, view-space normal (0, 0, 1), roughness 0.25.
	var left_mat := _make_mat("""
shader_type spatial;
void fragment() {
	ALBEDO = vec3(0.0);
	EMISSION = vec3(0.2, 0.6, 0.8);
	ROUGHNESS = 0.25;
}
""")
	var left_plane := _make_quad_node(6.0, 8.0, left_mat, Vector3(-3.0, 0.0, -4.0))
	vp.add_child(left_plane)

	# Right opaque plane at Z = -8.0, custom view-space normal and roughness 0.75.
	var right_mat := _make_mat("""
shader_type spatial;
void fragment() {
	ALBEDO = vec3(0.0);
	EMISSION = vec3(0.7, 0.3, 0.1);
	NORMAL = normalize(vec3(0.3, 0.4, 0.8660254));
	ROUGHNESS = 0.75;
}
""")
	var right_plane := _make_quad_node(12.0, 16.0, right_mat, Vector3(6.0, 0.0, -8.0))
	vp.add_child(right_plane)

	# Fullscreen transparent overlay reading screen, depth, and normal_roughness textures.
	var post_mat := _make_mat("""
shader_type spatial;
render_mode unshaded, depth_test_disabled, depth_draw_never;
uniform sampler2D screen_tex : hint_screen_texture, filter_nearest;
uniform sampler2D depth_tex : hint_depth_texture, filter_nearest;
uniform sampler2D nr_tex : hint_normal_roughness_texture, filter_nearest;
void fragment() {
	ALPHA = 1.0;
	if (SCREEN_UV.y < 0.25) {
		ALBEDO = texture(screen_tex, SCREEN_UV).brg;
	} else if (SCREEN_UV.y < 0.50) {
		float d = texture(depth_tex, SCREEN_UV).x;
		ALBEDO = vec3(d, d, d);
	} else if (SCREEN_UV.y < 0.75) {
		float d = texture(depth_tex, SCREEN_UV).x;
		vec4 view = INV_PROJECTION_MATRIX * vec4(SCREEN_UV * 2.0 - 1.0, d, 1.0);
		view.xyz /= view.w;
		float dist = -view.z;
		ALBEDO = vec3(dist / 10.0, 0.0, 0.0);
	} else if (SCREEN_UV.y < 0.875) {
		vec4 nr = texture(nr_tex, SCREEN_UV);
		ALBEDO = nr.rgb;
	} else {
		vec4 nr = texture(nr_tex, SCREEN_UV);
		ALBEDO = vec3(nr.w, nr.w, nr.w);
	}
}
""")
	var post_quad := _make_quad_node(4.0, 4.0, post_mat, Vector3(0.0, 0.0, -1.0))
	vp.add_child(post_quad)

	var img := await _render_and_read(vp)

	# Band 0 (y=8): hint_screen_texture swizzled .brg.
	_expect_rgb("screen_texture_left", img, 32, 8, Color(0.8, 0.2, 0.6), TOL_HDR)
	_expect_rgb("screen_texture_right", img, 96, 8, Color(0.1, 0.7, 0.3), TOL_HDR)

	# Band 1 (y=24): reversed depth (closer Z=-4 has larger depth than farther Z=-8).
	var near := 0.5
	var far := 20.0
	var exp_d_left := near * (far - 4.0) / (4.0 * (far - near))
	var exp_d_right := near * (far - 8.0) / (8.0 * (far - near))
	var got_d_left := img.get_pixel(32, 24).r
	var got_d_right := img.get_pixel(96, 24).r
	_expect_gt("reversed_depth_order", got_d_left, got_d_right)
	_expect_rgb("depth_raw_left", img, 32, 24, Color(exp_d_left, exp_d_left, exp_d_left), TOL_HDR)
	_expect_rgb("depth_raw_right", img, 96, 24, Color(exp_d_right, exp_d_right, exp_d_right), TOL_HDR)

	# Band 2 (y=40): reconstructed linear view-space distance / 10.0.
	_expect_rgb("depth_reconstructed_left", img, 32, 40, Color(0.4, 0.0, 0.0), TOL_HDR)
	_expect_rgb("depth_reconstructed_right", img, 96, 40, Color(0.8, 0.0, 0.0), TOL_HDR)

	# Band 3a (y=52): normal from hint_normal_roughness_texture (normal * 0.5 + 0.5).
	var rn := Vector3(0.3, 0.4, 0.8660254).normalized()
	_expect_rgb("normal_left", img, 32, 52, Color(0.5, 0.5, 1.0), 0.015)
	_expect_rgb("normal_right", img, 96, 52, Color(rn.x * 0.5 + 0.5, rn.y * 0.5 + 0.5, rn.z * 0.5 + 0.5), 0.015)

	# Band 3b (y=60): roughness from hint_normal_roughness_texture (7-bit quantized in buffer).
	_expect_rgb("roughness_left", img, 32, 60, Color(0.25, 0.25, 0.25), 0.02)
	_expect_rgb("roughness_right", img, 96, 60, Color(0.75, 0.75, 0.75), 0.02)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 6. uniform_types
# ---------------------------------------------------------------------------

func _check_uniform_types() -> bool:
	# 16x4 grid of 8x8 pixel cells = 64 cells in a 128x32 HDR 2D viewport.
	var vp := _create_vp_2d(Vector2i(128, 32), true, true)
	var rect := ColorRect.new()
	rect.size = Vector2(128, 32)
	var mat := _make_mat("""
shader_type canvas_item;
render_mode unshaded, blend_disabled;

// Deliberately interleave odd-aligned scalars, vectors, matrices, and arrays to stress std140 padding.
uniform bool u_bool;
uniform vec2 u_vec2;
uniform int u_int;
uniform vec3 u_vec3;
uniform uint u_uint;
uniform float u_float;
uniform bvec2 u_bvec2;
uniform bvec3 u_bvec3;
uniform bvec4 u_bvec4;
uniform ivec2 u_ivec2;
uniform ivec3 u_ivec3;
uniform ivec4 u_ivec4;
uniform uvec2 u_uvec2;
uniform uvec3 u_uvec3;
uniform uvec4 u_uvec4;
uniform vec4 u_vec4;
uniform mat2 u_mat2;
uniform mat3 u_mat3;
uniform mat4 u_mat4;

uniform bool u_bool_arr[3];
uniform int u_int_arr[3];
uniform uint u_uint_arr[3];
uniform float u_float_arr[3];
uniform bvec2 u_bvec2_arr[2];
uniform bvec3 u_bvec3_arr[2];
uniform bvec4 u_bvec4_arr[2];
uniform ivec2 u_ivec2_arr[2];
uniform ivec3 u_ivec3_arr[2];
uniform ivec4 u_ivec4_arr[2];
uniform uvec2 u_uvec2_arr[2];
uniform uvec3 u_uvec3_arr[2];
uniform uvec4 u_uvec4_arr[2];
uniform vec2 u_vec2_arr[3];
uniform vec3 u_vec3_arr[3];
uniform vec4 u_vec4_arr[2];
uniform mat2 u_mat2_arr[2];
uniform mat3 u_mat3_arr[2];
uniform mat4 u_mat4_arr[2];

void fragment() {
	int cx = int(floor(FRAGCOORD.x / 8.0));
	int cy = int(floor(FRAGCOORD.y / 8.0));
	int idx = cy * 16 + cx;
	vec4 out_c = vec4(0.0, 0.0, 0.0, 1.0);
	if (idx == 0) {
		out_c = vec4(u_bool ? 1.0 : 0.0, float(u_int) * 0.1, float(u_uint) * 0.1, u_float);
	} else if (idx == 1) {
		out_c = vec4(u_vec2, u_bvec2.x ? 1.0 : 0.0, u_bvec2.y ? 1.0 : 0.0);
	} else if (idx == 2) {
		out_c = vec4(u_bvec3.x ? 1.0 : 0.0, u_bvec3.y ? 1.0 : 0.0, u_bvec3.z ? 1.0 : 0.0, 1.0);
	} else if (idx == 3) {
		out_c = vec4(u_bvec4.x ? 1.0 : 0.0, u_bvec4.y ? 1.0 : 0.0, u_bvec4.z ? 1.0 : 0.0, u_bvec4.w ? 1.0 : 0.0);
	} else if (idx == 4) {
		out_c = vec4(vec2(u_ivec2) * 0.1, vec2(u_uvec2) * 0.1);
	} else if (idx == 5) {
		out_c = vec4(vec3(u_ivec3) * 0.1, 1.0);
	} else if (idx == 6) {
		out_c = vec4(vec4(u_ivec4) * 0.1);
	} else if (idx == 7) {
		out_c = vec4(vec3(u_uvec3) * 0.1, 1.0);
	} else if (idx == 8) {
		out_c = vec4(vec4(u_uvec4) * 0.1);
	} else if (idx == 9) {
		out_c = vec4(u_vec3, 1.0);
	} else if (idx == 10) {
		out_c = u_vec4;
	} else if (idx == 11) {
		out_c = vec4(u_mat2[0], u_mat2[1]);
	} else if (idx == 12) {
		out_c = vec4(u_mat3[0], u_mat3[2].z);
	} else if (idx == 13) {
		out_c = vec4(u_mat3[1], u_mat3[2].x);
	} else if (idx == 14) {
		out_c = u_mat4[0];
	} else if (idx == 15) {
		out_c = u_mat4[3];
	} else if (idx == 16) {
		out_c = vec4(u_bool_arr[0] ? 1.0 : 0.0, u_bool_arr[1] ? 1.0 : 0.0, u_bool_arr[2] ? 1.0 : 0.0, 1.0);
	} else if (idx == 17) {
		out_c = vec4(float(u_int_arr[0]) * 0.1, float(u_int_arr[1]) * 0.1, float(u_int_arr[2]) * 0.1, 1.0);
	} else if (idx == 18) {
		out_c = vec4(float(u_uint_arr[0]) * 0.1, float(u_uint_arr[1]) * 0.1, float(u_uint_arr[2]) * 0.1, 1.0);
	} else if (idx == 19) {
		out_c = vec4(u_float_arr[0], u_float_arr[1], u_float_arr[2], 1.0);
	} else if (idx == 20) {
		out_c = vec4(u_bvec2_arr[0].x ? 1.0 : 0.0, u_bvec2_arr[0].y ? 1.0 : 0.0, u_bvec2_arr[1].x ? 1.0 : 0.0, u_bvec2_arr[1].y ? 1.0 : 0.0);
	} else if (idx == 21) {
		out_c = vec4(u_bvec3_arr[1].x ? 1.0 : 0.0, u_bvec3_arr[1].y ? 1.0 : 0.0, u_bvec3_arr[1].z ? 1.0 : 0.0, 1.0);
	} else if (idx == 22) {
		out_c = vec4(u_bvec4_arr[1].x ? 1.0 : 0.0, u_bvec4_arr[1].y ? 1.0 : 0.0, u_bvec4_arr[1].z ? 1.0 : 0.0, u_bvec4_arr[1].w ? 1.0 : 0.0);
	} else if (idx == 23) {
		out_c = vec4(vec2(u_ivec2_arr[0]) * 0.1, vec2(u_ivec2_arr[1]) * 0.1);
	} else if (idx == 24) {
		out_c = vec4(vec3(u_ivec3_arr[1]) * 0.1, 1.0);
	} else if (idx == 25) {
		out_c = vec4(vec4(u_ivec4_arr[1]) * 0.1);
	} else if (idx == 26) {
		out_c = vec4(vec2(u_uvec2_arr[0]) * 0.1, vec2(u_uvec2_arr[1]) * 0.1);
	} else if (idx == 27) {
		out_c = vec4(vec3(u_uvec3_arr[1]) * 0.1, 1.0);
	} else if (idx == 28) {
		out_c = vec4(vec4(u_uvec4_arr[1]) * 0.1);
	} else if (idx == 29) {
		out_c = vec4(u_vec2_arr[0], u_vec2_arr[2]);
	} else if (idx == 30) {
		out_c = vec4(u_vec3_arr[2], 1.0);
	} else if (idx == 31) {
		out_c = u_vec4_arr[1];
	} else if (idx == 32) {
		out_c = vec4(u_mat2_arr[1][0], u_mat2_arr[1][1]);
	} else if (idx == 33) {
		out_c = vec4(u_mat3_arr[1][0], u_mat3_arr[1][2].z);
	} else if (idx == 34) {
		out_c = u_mat4_arr[1][2];
	} else if (idx == 35) {
		out_c = u_mat4_arr[1][3];
	}
	COLOR = out_c;
}
""")
	rect.material = mat
	vp.add_child(rect)

	var sets := [
		{
			"tag": "setA",
			"u_bool": true,
			"u_int": -3,
			"u_uint": 7,
			"u_float": 0.375,
			"u_vec2": Vector2(0.15, 0.85),
			"u_vec3": Vector3(0.25, 0.5, 0.75),
			"u_vec4": Vector4(0.1, 0.2, 0.3, 0.9),
			"u_bvec2": 1, # (true, false)
			"u_bvec3": 5, # (true, false, true)
			"u_bvec4": 10, # (false, true, false, true)
			"u_ivec2": Vector2i(-2, 4),
			"u_ivec3": Vector3i(3, -5, 6),
			"u_ivec4": Vector4i(-1, 2, -3, 4),
			"u_uvec2": Vector2i(5, 8),
			"u_uvec3": Vector3i(2, 6, 9),
			"u_uvec4": Vector4i(1, 3, 5, 7),
			"u_mat2": Transform2D(Vector2(0.2, 0.4), Vector2(0.6, 0.8), Vector2.ZERO),
			"u_mat3": Basis(Vector3(0.1, 0.2, 0.3), Vector3(0.4, 0.5, 0.6), Vector3(0.7, 0.8, 0.9)),
			"u_mat4": Projection(Vector4(0.11, 0.22, 0.33, 0.44), Vector4(0, 1, 0, 0), Vector4(0, 0, 1, 0), Vector4(0.55, 0.66, 0.77, 0.88)),
			"u_bool_arr": PackedInt32Array([1, 0, 1]),
			"u_int_arr": PackedInt32Array([-4, 2, -6]),
			"u_uint_arr": PackedInt32Array([3, 8, 1]),
			"u_float_arr": PackedFloat32Array([0.125, 0.625, 0.875]),
			"u_bvec2_arr": [Vector2i(1, 0), Vector2i(0, 1)],
			"u_bvec3_arr": [Vector3i(0, 0, 0), Vector3i(1, 1, 0)],
			"u_bvec4_arr": [Vector4i(0, 0, 0, 0), Vector4i(1, 0, 1, 1)],
			"u_ivec2_arr": [Vector2i(1, -2), Vector2i(-3, 4)],
			"u_ivec3_arr": [Vector3i(0, 0, 0), Vector3i(-2, 5, -7)],
			"u_ivec4_arr": [Vector4i(0, 0, 0, 0), Vector4i(4, -3, 2, -1)],
			"u_uvec2_arr": [Vector2i(2, 4), Vector2i(6, 8)],
			"u_uvec3_arr": [Vector3i(0, 0, 0), Vector3i(7, 3, 5)],
			"u_uvec4_arr": [Vector4i(0, 0, 0, 0), Vector4i(8, 6, 4, 2)],
			"u_vec2_arr": [Vector2(0.1, 0.2), Vector2(0.3, 0.4), Vector2(0.5, 0.6)],
			"u_vec3_arr": [Vector3(0.1, 0.1, 0.1), Vector3(0.2, 0.2, 0.2), Vector3(0.35, 0.65, 0.95)],
			"u_vec4_arr": [Vector4(0, 0, 0, 0), Vector4(0.9, 0.7, 0.5, 0.3)],
			"u_mat2_arr": PackedFloat32Array([0.1, 0.1, 0.1, 0.1, 0.25, 0.5, 0.75, 0.9]),
			"u_mat3_arr": [Basis.IDENTITY, Basis(Vector3(0.15, 0.35, 0.55), Vector3(0, 1, 0), Vector3(0, 0, 0.85))],
			"u_mat4_arr": [Projection.IDENTITY, Projection(Vector4(1, 0, 0, 0), Vector4(0, 1, 0, 0), Vector4(0.2, 0.4, 0.6, 0.8), Vector4(0.3, 0.5, 0.7, 0.9))],
		},
		{
			"tag": "setB",
			"u_bool": false,
			"u_int": 6,
			"u_uint": 2,
			"u_float": 0.8125,
			"u_vec2": Vector2(0.75, 0.25),
			"u_vec3": Vector3(0.8, 0.4, 0.2),
			"u_vec4": Vector4(0.9, 0.7, 0.5, 0.2),
			"u_bvec2": 2, # (false, true)
			"u_bvec3": 2, # (false, true, false)
			"u_bvec4": 5, # (true, false, true, false)
			"u_ivec2": Vector2i(7, -1),
			"u_ivec3": Vector3i(-4, 8, -2),
			"u_ivec4": Vector4i(5, -6, 7, -8),
			"u_uvec2": Vector2i(3, 1),
			"u_uvec3": Vector3i(8, 4, 2),
			"u_uvec4": Vector4i(9, 7, 5, 3),
			"u_mat2": Transform2D(Vector2(0.9, 0.7), Vector2(0.5, 0.3), Vector2.ZERO),
			"u_mat3": Basis(Vector3(0.9, 0.8, 0.7), Vector3(0.6, 0.5, 0.4), Vector3(0.3, 0.2, 0.1)),
			"u_mat4": Projection(Vector4(0.88, 0.77, 0.66, 0.55), Vector4(0, 1, 0, 0), Vector4(0, 0, 1, 0), Vector4(0.44, 0.33, 0.22, 0.11)),
			"u_bool_arr": PackedInt32Array([0, 1, 0]),
			"u_int_arr": PackedInt32Array([5, -3, 7]),
			"u_uint_arr": PackedInt32Array([9, 2, 6]),
			"u_float_arr": PackedFloat32Array([0.75, 0.5, 0.25]),
			"u_bvec2_arr": [Vector2i(0, 1), Vector2i(1, 0)],
			"u_bvec3_arr": [Vector3i(1, 1, 1), Vector3i(0, 1, 1)],
			"u_bvec4_arr": [Vector4i(1, 1, 1, 1), Vector4i(0, 1, 0, 1)],
			"u_ivec2_arr": [Vector2i(-5, 6), Vector2i(7, -8)],
			"u_ivec3_arr": [Vector3i(1, 1, 1), Vector3i(6, -4, 2)],
			"u_ivec4_arr": [Vector4i(1, 1, 1, 1), Vector4i(-8, 6, -4, 2)],
			"u_uvec2_arr": [Vector2i(9, 7), Vector2i(5, 3)],
			"u_uvec3_arr": [Vector3i(1, 1, 1), Vector3i(2, 9, 4)],
			"u_uvec4_arr": [Vector4i(1, 1, 1, 1), Vector4i(1, 3, 7, 9)],
			"u_vec2_arr": [Vector2(0.8, 0.7), Vector2(0.6, 0.5), Vector2(0.4, 0.3)],
			"u_vec3_arr": [Vector3(0, 0, 0), Vector3(0, 0, 0), Vector3(0.85, 0.45, 0.15)],
			"u_vec4_arr": [Vector4(0, 0, 0, 0), Vector4(0.2, 0.4, 0.6, 0.8)],
			"u_mat2_arr": PackedFloat32Array([0.0, 0.0, 0.0, 0.0, 0.85, 0.65, 0.45, 0.25]),
			"u_mat3_arr": [Basis.IDENTITY, Basis(Vector3(0.8, 0.6, 0.4), Vector3(0, 1, 0), Vector3(0, 0, 0.2))],
			"u_mat4_arr": [Projection.IDENTITY, Projection(Vector4(1, 0, 0, 0), Vector4(0, 1, 0, 0), Vector4(0.9, 0.7, 0.5, 0.3), Vector4(0.8, 0.6, 0.4, 0.2))],
		},
	]

	for pset in sets:
		var tag: String = pset["tag"]
		for k in pset.keys():
			if k != "tag":
				mat.set_shader_parameter(k, pset[k])

		var img := await _render_and_read(vp)
		var check_cell := func(idx: int, label: String, exp: Color) -> void:
			var cx := (idx % 16) * 8 + 4
			var cy := (idx / 16) * 8 + 4
			_expect_rgba("%s_%s" % [tag, label], img, cx, cy, exp, TOL_HDR)

		check_cell.call(0, "scalars", Color(1.0 if pset["u_bool"] else 0.0, pset["u_int"] * 0.1, pset["u_uint"] * 0.1, pset["u_float"]))
		var v2: Vector2 = pset["u_vec2"]
		var bv2: int = pset["u_bvec2"]
		check_cell.call(1, "vec2_bvec2", Color(v2.x, v2.y, 1.0 if (bv2 & 1) else 0.0, 1.0 if (bv2 & 2) else 0.0))
		var bv3: int = pset["u_bvec3"]
		check_cell.call(2, "bvec3", Color(1.0 if (bv3 & 1) else 0.0, 1.0 if (bv3 & 2) else 0.0, 1.0 if (bv3 & 4) else 0.0, 1.0))
		var bv4: int = pset["u_bvec4"]
		check_cell.call(3, "bvec4", Color(1.0 if (bv4 & 1) else 0.0, 1.0 if (bv4 & 2) else 0.0, 1.0 if (bv4 & 4) else 0.0, 1.0 if (bv4 & 8) else 0.0))
		var iv2: Vector2i = pset["u_ivec2"]
		var uv2: Vector2i = pset["u_uvec2"]
		check_cell.call(4, "ivec2_uvec2", Color(iv2.x * 0.1, iv2.y * 0.1, uv2.x * 0.1, uv2.y * 0.1))
		var iv3: Vector3i = pset["u_ivec3"]
		check_cell.call(5, "ivec3", Color(iv3.x * 0.1, iv3.y * 0.1, iv3.z * 0.1, 1.0))
		var iv4: Vector4i = pset["u_ivec4"]
		check_cell.call(6, "ivec4", Color(iv4.x * 0.1, iv4.y * 0.1, iv4.z * 0.1, iv4.w * 0.1))
		var uv3: Vector3i = pset["u_uvec3"]
		check_cell.call(7, "uvec3", Color(uv3.x * 0.1, uv3.y * 0.1, uv3.z * 0.1, 1.0))
		var uv4: Vector4i = pset["u_uvec4"]
		check_cell.call(8, "uvec4", Color(uv4.x * 0.1, uv4.y * 0.1, uv4.z * 0.1, uv4.w * 0.1))
		var v3: Vector3 = pset["u_vec3"]
		check_cell.call(9, "vec3", Color(v3.x, v3.y, v3.z, 1.0))
		var v4: Vector4 = pset["u_vec4"]
		check_cell.call(10, "vec4", Color(v4.x, v4.y, v4.z, v4.w))
		var m2: Transform2D = pset["u_mat2"]
		check_cell.call(11, "mat2", Color(m2.x.x, m2.x.y, m2.y.x, m2.y.y))
		var m3: Basis = pset["u_mat3"]
		check_cell.call(12, "mat3_c0", Color(m3.x.x, m3.x.y, m3.x.z, m3.z.z))
		check_cell.call(13, "mat3_c1", Color(m3.y.x, m3.y.y, m3.y.z, m3.z.x))
		var m4: Projection = pset["u_mat4"]
		check_cell.call(14, "mat4_c0", Color(m4.x.x, m4.x.y, m4.x.z, m4.x.w))
		check_cell.call(15, "mat4_c3", Color(m4.w.x, m4.w.y, m4.w.z, m4.w.w))

		var ba: PackedInt32Array = pset["u_bool_arr"]
		check_cell.call(16, "bool_arr", Color(ba[0], ba[1], ba[2], 1.0))
		var ia: PackedInt32Array = pset["u_int_arr"]
		check_cell.call(17, "int_arr", Color(ia[0] * 0.1, ia[1] * 0.1, ia[2] * 0.1, 1.0))
		var ua: PackedInt32Array = pset["u_uint_arr"]
		check_cell.call(18, "uint_arr", Color(ua[0] * 0.1, ua[1] * 0.1, ua[2] * 0.1, 1.0))
		var fa: PackedFloat32Array = pset["u_float_arr"]
		check_cell.call(19, "float_arr", Color(fa[0], fa[1], fa[2], 1.0))
		var bv2a: Array = pset["u_bvec2_arr"]
		check_cell.call(20, "bvec2_arr", Color(bv2a[0].x, bv2a[0].y, bv2a[1].x, bv2a[1].y))
		var bv3a: Vector3i = pset["u_bvec3_arr"][1]
		check_cell.call(21, "bvec3_arr", Color(bv3a.x, bv3a.y, bv3a.z, 1.0))
		var bv4a: Vector4i = pset["u_bvec4_arr"][1]
		check_cell.call(22, "bvec4_arr", Color(bv4a.x, bv4a.y, bv4a.z, bv4a.w))
		var iv2a: Array = pset["u_ivec2_arr"]
		check_cell.call(23, "ivec2_arr", Color(iv2a[0].x * 0.1, iv2a[0].y * 0.1, iv2a[1].x * 0.1, iv2a[1].y * 0.1))
		var iv3a: Vector3i = pset["u_ivec3_arr"][1]
		check_cell.call(24, "ivec3_arr", Color(iv3a.x * 0.1, iv3a.y * 0.1, iv3a.z * 0.1, 1.0))
		var iv4a: Vector4i = pset["u_ivec4_arr"][1]
		check_cell.call(25, "ivec4_arr", Color(iv4a.x * 0.1, iv4a.y * 0.1, iv4a.z * 0.1, iv4a.w * 0.1))
		var uv2a: Array = pset["u_uvec2_arr"]
		check_cell.call(26, "uvec2_arr", Color(uv2a[0].x * 0.1, uv2a[0].y * 0.1, uv2a[1].x * 0.1, uv2a[1].y * 0.1))
		var uv3a: Vector3i = pset["u_uvec3_arr"][1]
		check_cell.call(27, "uvec3_arr", Color(uv3a.x * 0.1, uv3a.y * 0.1, uv3a.z * 0.1, 1.0))
		var uv4a: Vector4i = pset["u_uvec4_arr"][1]
		check_cell.call(28, "uvec4_arr", Color(uv4a.x * 0.1, uv4a.y * 0.1, uv4a.z * 0.1, uv4a.w * 0.1))
		var v2a: Array = pset["u_vec2_arr"]
		check_cell.call(29, "vec2_arr", Color(v2a[0].x, v2a[0].y, v2a[2].x, v2a[2].y))
		var v3a: Vector3 = pset["u_vec3_arr"][2]
		check_cell.call(30, "vec3_arr", Color(v3a.x, v3a.y, v3a.z, 1.0))
		var v4a: Vector4 = pset["u_vec4_arr"][1]
		check_cell.call(31, "vec4_arr", Color(v4a.x, v4a.y, v4a.z, v4a.w))
		var m2a: PackedFloat32Array = pset["u_mat2_arr"]
		check_cell.call(32, "mat2_arr", Color(m2a[4], m2a[5], m2a[6], m2a[7]))
		var m3a: Basis = pset["u_mat3_arr"][1]
		check_cell.call(33, "mat3_arr", Color(m3a.x.x, m3a.x.y, m3a.x.z, m3a.z.z))
		var m4a: Projection = pset["u_mat4_arr"][1]
		check_cell.call(34, "mat4_arr_c2", Color(m4a.z.x, m4a.z.y, m4a.z.z, m4a.z.w))
		check_cell.call(35, "mat4_arr_c3", Color(m4a.w.x, m4a.w.y, m4a.w.z, m4a.w.w))

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 7. sampler_uniforms
# ---------------------------------------------------------------------------

func _check_sampler_uniforms() -> bool:
	# 3D HDR viewport so source_color converts sRGB -> linear unambiguously.
	# 8x4 grid of 16x16 cells in a 128x64 viewport.
	var s := _create_vp_3d(Vector2i(128, 64), true)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 4.0

	# 2x1 texture: [red, blue] for repeat/clamp.
	var rep_img := Image.create_empty(2, 1, false, Image.FORMAT_RGBA8)
	rep_img.set_pixel(0, 0, Color(0.8, 0.1, 0.2, 1.0))
	rep_img.set_pixel(1, 0, Color(0.1, 0.2, 0.9, 1.0))
	var rep_tex := ImageTexture.create_from_image(rep_img)

	# 2x1 texture: [0.0, 1.0] for nearest vs linear at u=0.375.
	var filt_img := Image.create_empty(2, 1, false, Image.FORMAT_RGBA8)
	filt_img.set_pixel(0, 0, Color(0.0, 0.2, 0.4, 1.0))
	filt_img.set_pixel(1, 0, Color(1.0, 0.6, 0.8, 1.0))
	var filt_tex := ImageTexture.create_from_image(filt_img)

	# 1x1 mid-tone texture for raw vs source_color.
	var srgb_col := Color(128.0 / 255.0, 64.0 / 255.0, 192.0 / 255.0, 1.0)
	var srgb_tex := _make_solid_tex(1, 1, srgb_col)

	# Texture2DArray (3 layers).
	var arr_colors := [
		Color(0.9, 0.2, 0.1, 1.0),
		Color(0.1, 0.8, 0.3, 1.0),
		Color(0.2, 0.3, 0.9, 1.0),
	]
	var arr_imgs: Array[Image] = []
	for c in arr_colors:
		var im := Image.create_empty(2, 2, false, Image.FORMAT_RGBA8)
		im.fill(c)
		arr_imgs.append(im)
	var tex_2d_arr := Texture2DArray.new()
	tex_2d_arr.create_from_images(arr_imgs)

	# ImageTexture3D (2x2x2).
	var vol_z0 := Image.create_empty(2, 2, false, Image.FORMAT_RGBA8)
	vol_z0.set_pixel(0, 0, Color(0.2, 0.4, 0.6, 1.0))
	vol_z0.set_pixel(1, 0, Color(0.3, 0.5, 0.7, 1.0))
	vol_z0.set_pixel(0, 1, Color(0.4, 0.6, 0.8, 1.0))
	vol_z0.set_pixel(1, 1, Color(0.5, 0.7, 0.9, 1.0))
	var vol_z1 := Image.create_empty(2, 2, false, Image.FORMAT_RGBA8)
	vol_z1.set_pixel(0, 0, Color(0.8, 0.2, 0.1, 1.0))
	vol_z1.set_pixel(1, 0, Color(0.7, 0.3, 0.2, 1.0))
	vol_z1.set_pixel(0, 1, Color(0.6, 0.4, 0.3, 1.0))
	vol_z1.set_pixel(1, 1, Color(0.9, 0.5, 0.2, 1.0))
	var tex_3d := ImageTexture3D.new()
	tex_3d.create(Image.FORMAT_RGBA8, 2, 2, 2, false, [vol_z0, vol_z1])

	# Cubemap (6 distinct face colors: +X, -X, +Y, -Y, +Z, -Z).
	var cube_colors := [
		Color(0.9, 0.1, 0.1, 1.0), # +X
		Color(0.1, 0.9, 0.1, 1.0), # -X
		Color(0.1, 0.1, 0.9, 1.0), # +Y
		Color(0.9, 0.9, 0.1, 1.0), # -Y
		Color(0.9, 0.1, 0.9, 1.0), # +Z
		Color(0.1, 0.9, 0.9, 1.0), # -Z
	]
	var cube_imgs: Array[Image] = []
	for c in cube_colors:
		var im := Image.create_empty(2, 2, false, Image.FORMAT_RGBA8)
		im.fill(c)
		cube_imgs.append(im)
	var tex_cube := Cubemap.new()
	tex_cube.create_from_images(cube_imgs)

	# Array of two sampler2Ds.
	var sa0 := _make_solid_tex(2, 2, Color(0.3, 0.7, 0.2, 1.0))
	var sa1 := _make_solid_tex(2, 2, Color(0.7, 0.2, 0.8, 1.0))

	var mat := _make_mat("""
shader_type spatial;
render_mode unshaded;

uniform sampler2D u_rep_on : filter_nearest, repeat_enable;
uniform sampler2D u_rep_off : filter_nearest, repeat_disable;
uniform sampler2D u_filt_near : filter_nearest, repeat_disable;
uniform sampler2D u_filt_lin : filter_linear, repeat_disable;
uniform sampler2D u_raw : filter_nearest;
uniform sampler2D u_srgb : source_color, filter_nearest;
uniform sampler2DArray u_arr2d : filter_nearest;
uniform sampler3D u_vol : filter_nearest;
uniform samplerCube u_cube : filter_nearest;
uniform sampler2D u_samplers[2] : filter_nearest;

uniform sampler2D u_def_black : hint_default_black, filter_nearest;
uniform sampler2D u_def_white : hint_default_white, filter_nearest;
uniform sampler2D u_def_trans : hint_default_transparent, filter_nearest;
uniform sampler2D u_def_normal : hint_normal, filter_nearest;

void fragment() {
	int cx = int(floor(UV.x * 8.0));
	int cy = int(floor(UV.y * 4.0));
	int idx = cy * 8 + cx;
	vec3 res = vec3(0.0);
	if (idx == 0) {
		res = texture(u_rep_on, vec2(1.25, 0.5)).rgb;
	} else if (idx == 1) {
		res = texture(u_rep_off, vec2(1.25, 0.5)).rgb;
	} else if (idx == 2) {
		res = texture(u_filt_near, vec2(0.375, 0.5)).rgb;
	} else if (idx == 3) {
		res = texture(u_filt_lin, vec2(0.375, 0.5)).rgb;
	} else if (idx == 4) {
		res = texture(u_raw, vec2(0.5)).rgb;
	} else if (idx == 5) {
		res = texture(u_srgb, vec2(0.5)).rgb;
	} else if (idx == 6) {
		res = texture(u_arr2d, vec3(0.5, 0.5, 0.0)).rgb;
	} else if (idx == 7) {
		res = texture(u_arr2d, vec3(0.5, 0.5, 1.0)).rgb;
	} else if (idx == 8) {
		res = texture(u_arr2d, vec3(0.5, 0.5, 2.0)).rgb;
	} else if (idx == 9) {
		res = texture(u_vol, vec3(0.25, 0.25, 0.25)).rgb;
	} else if (idx == 10) {
		res = texture(u_vol, vec3(0.75, 0.75, 0.75)).rgb;
	} else if (idx == 11) {
		res = texture(u_cube, vec3(1.0, 0.0, 0.0)).rgb;
	} else if (idx == 12) {
		res = texture(u_cube, vec3(-1.0, 0.0, 0.0)).rgb;
	} else if (idx == 13) {
		res = texture(u_cube, vec3(0.0, 1.0, 0.0)).rgb;
	} else if (idx == 14) {
		res = texture(u_cube, vec3(0.0, -1.0, 0.0)).rgb;
	} else if (idx == 15) {
		res = texture(u_cube, vec3(0.0, 0.0, 1.0)).rgb;
	} else if (idx == 16) {
		res = texture(u_cube, vec3(0.0, 0.0, -1.0)).rgb;
	} else if (idx == 17) {
		res = texture(u_samplers[0], vec2(0.5)).rgb;
	} else if (idx == 18) {
		res = texture(u_samplers[1], vec2(0.5)).rgb;
	} else if (idx == 19) {
		vec4 t = texture(u_def_black, vec2(0.5));
		res = vec3(t.r, t.g, t.a);
	} else if (idx == 20) {
		vec4 t = texture(u_def_white, vec2(0.5));
		res = vec3(t.r, t.g, t.a);
	} else if (idx == 21) {
		vec4 t = texture(u_def_trans, vec2(0.5));
		res = vec3(t.r, t.g, t.a);
	} else if (idx == 22) {
		res = texture(u_def_normal, vec2(0.5)).rgb;
	}
	ALBEDO = res;
}
""")
	mat.set_shader_parameter("u_rep_on", rep_tex)
	mat.set_shader_parameter("u_rep_off", rep_tex)
	mat.set_shader_parameter("u_filt_near", filt_tex)
	mat.set_shader_parameter("u_filt_lin", filt_tex)
	mat.set_shader_parameter("u_raw", srgb_tex)
	mat.set_shader_parameter("u_srgb", srgb_tex)
	mat.set_shader_parameter("u_arr2d", tex_2d_arr)
	mat.set_shader_parameter("u_vol", tex_3d)
	mat.set_shader_parameter("u_cube", tex_cube)
	mat.set_shader_parameter("u_samplers", [sa0, sa1])

	vp.add_child(_make_quad_node(8.0, 4.0, mat))

	var img := await _render_and_read(vp)
	var check_cell := func(idx: int, label: String, exp: Color, tol: float = 0.01) -> void:
		var px := (idx % 8) * 16 + 8
		var py := (idx / 8) * 16 + 8
		_expect_rgb(label, img, px, py, exp, tol)

	check_cell.call(0, "repeat_enable", Color(0.8, 0.1, 0.2))
	check_cell.call(1, "repeat_disable", Color(0.1, 0.2, 0.9))
	check_cell.call(2, "filter_nearest", Color(0.0, 0.2, 0.4))
	# At u=0.375 between texel centers 0.25 and 0.75: weight is 0.25 toward texel 1.
	check_cell.call(3, "filter_linear", Color(0.25, 0.3, 0.5))
	check_cell.call(4, "raw_srgb_off", srgb_col)
	check_cell.call(5, "source_color", _srgb_to_linear(srgb_col))
	check_cell.call(6, "sampler2DArray_0", arr_colors[0])
	check_cell.call(7, "sampler2DArray_1", arr_colors[1])
	check_cell.call(8, "sampler2DArray_2", arr_colors[2])
	check_cell.call(9, "sampler3D_000", Color(0.2, 0.4, 0.6))
	check_cell.call(10, "sampler3D_111", Color(0.9, 0.5, 0.2))
	check_cell.call(11, "samplerCube_posX", cube_colors[0])
	check_cell.call(12, "samplerCube_negX", cube_colors[1])
	check_cell.call(13, "samplerCube_posY", cube_colors[2])
	check_cell.call(14, "samplerCube_negY", cube_colors[3])
	check_cell.call(15, "samplerCube_posZ", cube_colors[4])
	check_cell.call(16, "samplerCube_negZ", cube_colors[5])
	check_cell.call(17, "sampler_array_0", Color(0.3, 0.7, 0.2))
	check_cell.call(18, "sampler_array_1", Color(0.7, 0.2, 0.8))
	check_cell.call(19, "hint_default_black", Color(0.0, 0.0, 1.0))
	check_cell.call(20, "hint_default_white", Color(1.0, 1.0, 1.0))
	check_cell.call(21, "hint_default_transparent", Color(0.0, 0.0, 0.0))
	check_cell.call(22, "hint_normal", Color(0.5, 0.5, 1.0), 0.015)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 8 & 9. integer_samplers & integer_texture_function
# ---------------------------------------------------------------------------

func _create_uint_texture() -> Dictionary:
	# 2x2 Image.FORMAT_RGBA16I (maps to RD::DATA_FORMAT_R16G16B16A16_UINT).
	# Godot 4.7.2 TextureStorage has no signed integer (*_SINT) texture format, so
	# only usampler2D can be bound to a valid integer texture in user materials.
	var u_vals := PackedInt32Array([
		100, 2000, 35000, 1,
		50000, 400, 12000, 2,
		7500, 60000, 900, 3,
		25000, 15000, 45000, 4,
	])
	var bytes := PackedByteArray()
	bytes.resize(u_vals.size() * 2)
	for i in range(u_vals.size()):
		bytes.encode_u16(i * 2, u_vals[i])
	var img := Image.create_from_data(2, 2, false, Image.FORMAT_RGBA16I, bytes)
	var tex := ImageTexture.create_from_image(img)
	return {"u_tex": tex, "u_vals": u_vals}


func _run_integer_sampler_check(use_texture_fn: bool) -> bool:
	var bundle := _create_uint_texture()
	var vp := _create_vp_2d(Vector2i(64, 32), true, true)
	var rect := ColorRect.new()
	rect.size = Vector2(64, 32)

	var sample_code := """
	uvec4 uv_val = texelFetch(u_utex, ivec2(tx, ty), 0);
	ivec2 sz = textureSize(u_utex, 0);
"""
	if use_texture_fn:
		sample_code = """
	vec2 tc = vec2((float(tx) + 0.5) * 0.5, (float(ty) + 0.5) * 0.5);
	uvec4 uv_val = texture(u_utex, tc);
	ivec2 sz = textureSize(u_utex, 0);
"""

	var mat := _make_mat("""
shader_type canvas_item;
render_mode unshaded, blend_disabled;
uniform usampler2D u_utex : filter_nearest;
void fragment() {
	int half_side = (FRAGCOORD.x < 32.0) ? 0 : 1;
	float lx = (half_side == 0) ? FRAGCOORD.x : (FRAGCOORD.x - 32.0);
	int tx = (lx < 16.0) ? 0 : 1;
	int ty = (FRAGCOORD.y < 16.0) ? 0 : 1;
%s
	if (half_side == 0) {
		COLOR = vec4(vec3(uv_val.rgb) / 65535.0, float(uv_val.a) * 0.1);
	} else {
		COLOR = vec4(float(sz.x) * 0.25, float(sz.y) * 0.25, float(uv_val.a) * 0.2, 1.0);
	}
}
""" % sample_code)
	mat.set_shader_parameter("u_utex", bundle["u_tex"])
	rect.material = mat
	vp.add_child(rect)

	var img := await _render_and_read(vp)
	var u_vals: PackedInt32Array = bundle["u_vals"]
	for ty in range(2):
		for tx in range(2):
			var base := (ty * 2 + tx) * 4
			var ux := tx * 16 + 8
			var uy := ty * 16 + 8
			_expect_rgba(
				"usampler2D_%d_%d" % [tx, ty],
				img,
				ux,
				uy,
				Color(u_vals[base] / 65535.0, u_vals[base + 1] / 65535.0, u_vals[base + 2] / 65535.0, u_vals[base + 3] * 0.1),
				TOL_HDR
			)
			_expect_rgb(
				"usampler2D_size_and_a_%d_%d" % [tx, ty],
				img,
				32 + ux,
				uy,
				Color(0.5, 0.5, u_vals[base + 3] * 0.2),
				TOL_HDR
			)

	await _dispose_vp(vp)
	return true


func _check_integer_samplers() -> bool:
	if not await _run_integer_sampler_check(false):
		return false
	return true


func _check_integer_texture_function() -> bool:
	if OS.has_feature("web"):
		_current_skip = "WGSL cannot sample integer textures with texture()"
		return true
	if not await _run_integer_sampler_check(true):
		return false
	return true


# ---------------------------------------------------------------------------
# 10. global_and_instance_uniforms
# ---------------------------------------------------------------------------

func _check_global_and_instance_uniforms() -> bool:
	var g_tex_a := _make_solid_tex(2, 2, Color(0.2, 0.7, 0.4, 1.0))
	var g_tex_b := _make_solid_tex(2, 2, Color(0.8, 0.2, 0.6, 1.0))

	RenderingServer.global_shader_parameter_add("test_g_vec4", RenderingServer.GLOBAL_VAR_TYPE_VEC4, Vector4(0.1, 0.3, 0.5, 0.7))
	RenderingServer.global_shader_parameter_add("test_g_int", RenderingServer.GLOBAL_VAR_TYPE_INT, 3)
	RenderingServer.global_shader_parameter_add("test_g_tex", RenderingServer.GLOBAL_VAR_TYPE_SAMPLER2D, g_tex_a)
	await RenderingServer.frame_post_draw

	var s := _create_vp_3d(Vector2i(96, 64), true)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 4.0 # Horizontal [-3, 3] for 96x64 (1.5 aspect).

	var shared_mat := _make_mat("""
shader_type spatial;
render_mode unshaded;
global uniform vec4 test_g_vec4;
global uniform int test_g_int;
global uniform sampler2D test_g_tex : filter_nearest;
instance uniform vec3 inst_color = vec3(0.0);
instance uniform int inst_tag = 0;

void fragment() {
	if (UV.y < 0.25) {
		ALBEDO = test_g_vec4.rgb;
	} else if (UV.y < 0.50) {
		ALBEDO = texture(test_g_tex, vec2(0.5)).rgb;
	} else if (UV.y < 0.75) {
		ALBEDO = inst_color;
	} else {
		ALBEDO = vec3(float(test_g_int) * 0.1, float(inst_tag) * 0.1, test_g_vec4.a);
	}
}
""")

	var quads: Array[MeshInstance3D] = []
	var q_xs := [-2.0, 0.0, 2.0]
	for i in range(3):
		var q := _make_quad_node(1.8, 3.8, shared_mat, Vector3(q_xs[i], 0.0, 0.0))
		vp.add_child(q)
		quads.append(q)

	var passes := [
		{
			"tag": "init",
			"g_vec4": Vector4(0.1, 0.3, 0.5, 0.7),
			"g_int": 3,
			"g_tex": g_tex_a,
			"g_tex_col": Color(0.2, 0.7, 0.4),
			"inst_cols": [Vector3(0.9, 0.1, 0.2), Vector3(0.1, 0.8, 0.3), Vector3(0.2, 0.3, 0.9)],
			"inst_tags": [1, 4, 7],
		},
		{
			"tag": "updated",
			"g_vec4": Vector4(0.6, 0.4, 0.2, 0.9),
			"g_int": 8,
			"g_tex": g_tex_b,
			"g_tex_col": Color(0.8, 0.2, 0.6),
			"inst_cols": [Vector3(0.3, 0.6, 0.9), Vector3(0.8, 0.7, 0.1), Vector3(0.5, 0.2, 0.7)],
			"inst_tags": [9, 2, 5],
		},
	]

	var px_xs := [16, 48, 80]
	for p in passes:
		var tag: String = p["tag"]
		RenderingServer.global_shader_parameter_set("test_g_vec4", p["g_vec4"])
		RenderingServer.global_shader_parameter_set("test_g_int", p["g_int"])
		RenderingServer.global_shader_parameter_set("test_g_tex", p["g_tex"])
		for i in range(3):
			quads[i].set_instance_shader_parameter("inst_color", p["inst_cols"][i])
			quads[i].set_instance_shader_parameter("inst_tag", p["inst_tags"][i])

		var img := await _render_and_read(vp)
		var gv4: Vector4 = p["g_vec4"]
		var gi: int = p["g_int"]
		var gtc: Color = p["g_tex_col"]
		for i in range(3):
			var ic: Vector3 = p["inst_cols"][i]
			var itag: int = p["inst_tags"][i]
			_expect_rgb("%s_i%d_g_vec4" % [tag, i], img, px_xs[i], 8, Color(gv4.x, gv4.y, gv4.z), TOL_HDR)
			_expect_rgb("%s_i%d_g_tex" % [tag, i], img, px_xs[i], 24, gtc, 0.01)
			_expect_rgb("%s_i%d_inst_col" % [tag, i], img, px_xs[i], 40, Color(ic.x, ic.y, ic.z), TOL_HDR)
			_expect_rgb("%s_i%d_int_tags" % [tag, i], img, px_xs[i], 56, Color(gi * 0.1, itag * 0.1, gv4.w), TOL_HDR)

	await _dispose_vp(vp)
	RenderingServer.global_shader_parameter_remove("test_g_vec4")
	RenderingServer.global_shader_parameter_remove("test_g_int")
	RenderingServer.global_shader_parameter_remove("test_g_tex")
	return true


# ---------------------------------------------------------------------------
# 11. varyings
# ---------------------------------------------------------------------------

func _check_varyings() -> bool:
	var s := _create_vp_3d(Vector2i(128, 64), true)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 4.0

	var light := DirectionalLight3D.new()
	light.light_color = Color(1, 1, 1, 1)
	light.light_energy = 1.0
	vp.add_child(light)

	# Build a mesh with two non-overlapping quads: left (x in [-4, 0]) has COLOR.r = 0.3,
	# right (x in [0, 4]) has COLOR.r = 0.7, so flat varying is constant per triangle (portable).
	var verts := PackedVector3Array([
		# Left quad (2 triangles, CW facing +Z)
		Vector3(-4, 2, 0), Vector3(0, 2, 0), Vector3(0, -2, 0),
		Vector3(-4, 2, 0), Vector3(0, -2, 0), Vector3(-4, -2, 0),
		# Right quad
		Vector3(0, 2, 0), Vector3(4, 2, 0), Vector3(4, -2, 0),
		Vector3(0, 2, 0), Vector3(4, -2, 0), Vector3(0, -2, 0),
	])
	var uvs := PackedVector2Array([
		Vector2(0, 0), Vector2(1, 0), Vector2(1, 1),
		Vector2(0, 0), Vector2(1, 1), Vector2(0, 1),
		Vector2(0, 0), Vector2(1, 0), Vector2(1, 1),
		Vector2(0, 0), Vector2(1, 1), Vector2(0, 1),
	])
	var cols := PackedColorArray([
		Color(0.3, 0, 0, 1), Color(0.3, 0, 0, 1), Color(0.3, 0, 0, 1),
		Color(0.3, 0, 0, 1), Color(0.3, 0, 0, 1), Color(0.3, 0, 0, 1),
		Color(0.7, 0, 0, 1), Color(0.7, 0, 0, 1), Color(0.7, 0, 0, 1),
		Color(0.7, 0, 0, 1), Color(0.7, 0, 0, 1), Color(0.7, 0, 0, 1),
	])
	var normals := PackedVector3Array()
	for _i in range(12):
		normals.append(Vector3(0, 0, 1))

	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = verts
	arrays[Mesh.ARRAY_TEX_UV] = uvs
	arrays[Mesh.ARRAY_COLOR] = cols
	arrays[Mesh.ARRAY_NORMAL] = normals
	var mesh := ArrayMesh.new()
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)

	var mi := MeshInstance3D.new()
	mi.mesh = mesh
	mi.material_override = _make_mat("""
shader_type spatial;
varying flat int v_flat_i;
varying smooth vec3 v_smooth;
varying float v_arr[3];
varying mat2 v_mat2;
varying vec3 v_frag_to_light;

void vertex() {
	v_flat_i = (COLOR.r < 0.5) ? 3 : 7;
	v_smooth = vec3(UV.x, UV.y, 0.5);
	v_arr[0] = 0.15;
	v_arr[1] = 0.45;
	v_arr[2] = 0.85;
	v_mat2 = mat2(vec2(0.2, 0.4), vec2(0.6, 0.8));
}

void fragment() {
	ALBEDO = vec3(1.0);
	ROUGHNESS = 1.0;
	METALLIC = 0.0;
	if (UV.y < 0.25) {
		v_frag_to_light = vec3(float(v_flat_i) * 0.1, v_smooth.x, v_smooth.y);
	} else if (UV.y < 0.50) {
		v_frag_to_light = vec3(v_arr[0], v_arr[1], v_arr[2]);
	} else if (UV.y < 0.75) {
		vec2 mv = v_mat2 * vec2(0.5, 0.25);
		v_frag_to_light = vec3(mv.x, mv.y, v_mat2[1].y);
	} else {
		// Combine fragment-computed value with vertex-assigned smooth varying inside light().
		v_frag_to_light = vec3(0.2, 0.3, 0.4);
	}
}

void light() {
	if (v_smooth.y >= 0.75) {
		DIFFUSE_LIGHT = v_frag_to_light + vec3(0.0, v_smooth.z * 0.4, float(v_flat_i) * 0.05);
	} else {
		DIFFUSE_LIGHT = v_frag_to_light;
	}
	SPECULAR_LIGHT = vec3(0.0);
}
""")
	vp.add_child(mi)

	var img := await _render_and_read(vp)
	# Band 0 (y=8, UV.y = 8.5/64): flat int + smooth UV.
	# Left quad spans x=[0..64], pixel x=16 -> UV.x = 16.5/64; right quad x=[64..128], pixel x=96 -> UV.x = 32.5/64.
	_expect_rgb("flat_and_smooth_left", img, 16, 8, Color(0.3, 16.5 / 64.0, 8.5 / 64.0), TOL_HDR)
	_expect_rgb("flat_and_smooth_right", img, 96, 8, Color(0.7, 32.5 / 64.0, 8.5 / 64.0), TOL_HDR)
	# Band 1 (y=24): array varying.
	_expect_rgb("array_varying", img, 32, 24, Color(0.15, 0.45, 0.85), TOL_HDR)
	# Band 2 (y=40): mat2 varying -> mat2((0.2,0.4),(0.6,0.8)) * (0.5, 0.25) = (0.1 + 0.15, 0.2 + 0.2) = (0.25, 0.40), [1].y = 0.8.
	_expect_rgb("mat2_varying", img, 32, 40, Color(0.25, 0.40, 0.80), TOL_HDR)
	# Band 3 (y=56): vertex -> fragment -> light chain.
	_expect_rgb("vertex_fragment_light_left", img, 32, 56, Color(0.2, 0.3 + 0.2, 0.4 + 0.15), TOL_HDR)
	_expect_rgb("vertex_fragment_light_right", img, 96, 56, Color(0.2, 0.3 + 0.2, 0.4 + 0.35), TOL_HDR)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 12. functions_and_structs
# ---------------------------------------------------------------------------

func _check_functions_and_structs() -> bool:
	# 16x1 grid of 8x16 cells in a 128x16 HDR 2D viewport.
	var vp := _create_vp_2d(Vector2i(128, 16), true, true)
	var rect := ColorRect.new()
	rect.size = Vector2(128, 16)
	rect.material = _make_mat("""
shader_type canvas_item;
render_mode unshaded, blend_disabled;

#include "res://include_helper.gdshaderinc"

#define MODE_FLAG 2

struct Inner {
	float x;
	float y;
};

struct Outer {
	Inner inner;
	float scale;
};

const float LUT[4] = { 0.125, 0.375, 0.625, 0.875 };

float eval_outer(Outer o) {
	return (o.inner.x + o.inner.y) * o.scale;
}

void add_twice(inout float v, float step_val) {
	v = v + step_val * 2.0;
}

float eval_switch(int k) {
	switch (k) {
		case 1:
			return 0.2;
		case 2:
			return 0.5;
		default:
			return 0.9;
	}
}

void fragment() {
	int cell = int(floor(FRAGCOORD.x / 8.0));
	vec4 out_c = vec4(0.0, 0.0, 0.0, 1.0);
	if (cell == 0) {
		// #include struct, #define, function
		IncPair p = IncPair(0.5, 0.4);
		out_c = vec4(inc_combine(p), INC_BIAS, p.a, 1.0);
	} else if (cell == 1) {
		// #if / #elif / #else / #ifdef
		float a = 0.0;
#if MODE_FLAG == 1
		a = 0.1;
#elif MODE_FLAG == 2
		a = 0.7;
#else
		a = 0.3;
#endif
		float b = 0.0;
#ifdef INC_BIAS
		b = 0.6;
#else
		b = 0.2;
#endif
		out_c = vec4(a, b, 0.5, 1.0);
	} else if (cell == 2) {
		// Nested structs
		Outer o = Outer(Inner(0.25, 0.5), 0.8);
		out_c = vec4(eval_outer(o), o.inner.x, o.inner.y, 1.0);
	} else if (cell == 3) {
		// Constant array with runtime index
		int i0 = int(floor(UV.x * 0.0)) + 1;
		int i1 = i0 + 2;
		out_c = vec4(LUT[0], LUT[i0], LUT[i1], 1.0);
	} else if (cell == 4) {
		// inout parameter
		float acc = 0.15;
		add_twice(acc, 0.2);
		float acc2 = acc;
		add_twice(acc2, 0.1);
		out_c = vec4(acc, acc2, 0.5, 1.0);
	} else if (cell == 5) {
		// for loop with continue and break, plus while loop
		float sum_for = 0.0;
		for (int i = 0; i < 10; i++) {
			if (i == 2) {
				continue;
			}
			if (i == 5) {
				break;
			}
			sum_for += float(i); // 0 + 1 + 3 + 4 = 8
		}
		float sum_while = 0.0;
		int w = 1;
		while (w <= 4) {
			sum_while += float(w); // 1 + 2 + 3 + 4 = 10
			w++;
		}
		out_c = vec4(sum_for * 0.1, sum_while * 0.05, 0.25, 1.0);
	} else if (cell == 6) {
		// switch / case / default
		int base = int(floor(UV.y * 0.0));
		out_c = vec4(eval_switch(base + 1), eval_switch(base + 2), eval_switch(base + 9), 1.0);
	} else if (cell == 7) {
		// modf (positive and negative)
		float ip1 = 0.0;
		float fp1 = modf(3.375, ip1);
		float ip2 = 0.0;
		float fp2 = modf(-2.25, ip2);
		out_c = vec4(ip1 * 0.25, fp1, ip2 * -0.25, -fp2);
	} else if (cell == 8) {
		// frexp and ldexp
		int e1 = 0;
		float sig1 = frexp(6.0, e1); // 0.75 * 2^3
		int e2 = 2;
		float val2 = ldexp(0.625, e2); // 2.5
		out_c = vec4(sig1, float(e1) * 0.25, val2 * 0.25, 1.0);
	} else if (cell == 9) {
		// packHalf2x16 and unpackHalf2x16
		uint packed = packHalf2x16(vec2(0.5, -1.25));
		// IEEE 754 binary16: 0.5 = 0x3800, -1.25 = 0xbd00 -> packed = 0xbd003800u
		float match_bits = (packed == 0xbd003800u) ? 1.0 : 0.0;
		vec2 unp = unpackHalf2x16(packed);
		out_c = vec4(match_bits, unp.x, -unp.y * 0.5, 1.0);
	}
	COLOR = out_c;
}
""")
	vp.add_child(rect)

	var img := await _render_and_read(vp)
	_expect_rgb("include_helper", img, 0 * 8 + 4, 8, Color(0.5 * 0.5 + 0.4 * 0.25 + 0.125, 0.125, 0.5), TOL_HDR)
	_expect_rgb("preprocessor_if", img, 1 * 8 + 4, 8, Color(0.7, 0.6, 0.5), TOL_HDR)
	_expect_rgb("structs", img, 2 * 8 + 4, 8, Color(0.6, 0.25, 0.5), TOL_HDR)
	_expect_rgb("const_array", img, 3 * 8 + 4, 8, Color(0.125, 0.375, 0.875), TOL_HDR)
	_expect_rgb("inout_param", img, 4 * 8 + 4, 8, Color(0.55, 0.75, 0.5), TOL_HDR)
	_expect_rgb("loops_for_while", img, 5 * 8 + 4, 8, Color(0.8, 0.5, 0.25), TOL_HDR)
	_expect_rgb("switch_case", img, 6 * 8 + 4, 8, Color(0.2, 0.5, 0.9), TOL_HDR)
	_expect_rgba("modf", img, 7 * 8 + 4, 8, Color(0.75, 0.375, 0.5, 0.25), TOL_HDR)
	_expect_rgb("frexp_ldexp", img, 8 * 8 + 4, 8, Color(0.75, 0.75, 0.625), TOL_HDR)
	_expect_rgb("packHalf2x16", img, 9 * 8 + 4, 8, Color(1.0, 0.5, 0.625), TOL_HDR)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 13. render_modes
# ---------------------------------------------------------------------------

func _check_render_modes() -> bool:
	# Part A: blend_mix, blend_add, blend_sub, blend_mul, blend_premul_alpha.
	var s := _create_vp_3d(Vector2i(160, 32), true)
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 2.0 # Horizontal [-5, 5] for 160x32 (aspect 5:1).

	var dst := Color(0.4, 0.6, 0.5)
	var src := Color(0.2, 0.3, 0.4)
	var alpha := 0.5

	var bg_mat := _make_mat("""
shader_type spatial;
render_mode unshaded;
void fragment() {
	ALBEDO = vec3(0.4, 0.6, 0.5);
}
""")
	vp.add_child(_make_quad_node(10.0, 2.0, bg_mat, Vector3(0, 0, -2.0)))

	var modes := [
		{"name": "blend_mix", "mode": "blend_mix", "exp": Color(src.r * alpha + dst.r * (1.0 - alpha), src.g * alpha + dst.g * (1.0 - alpha), src.b * alpha + dst.b * (1.0 - alpha))},
		{"name": "blend_add", "mode": "blend_add", "exp": Color(src.r * alpha + dst.r, src.g * alpha + dst.g, src.b * alpha + dst.b)},
		{"name": "blend_sub", "mode": "blend_sub", "exp": Color(dst.r - src.r * alpha, dst.g - src.g * alpha, dst.b - src.b * alpha)},
		{"name": "blend_mul", "mode": "blend_mul", "exp": Color(src.r * dst.r, src.g * dst.g, src.b * dst.b)},
		{"name": "blend_premul_alpha", "mode": "blend_premul_alpha", "exp": Color(src.r + dst.r * (1.0 - alpha), src.g + dst.g * (1.0 - alpha), src.b + dst.b * (1.0 - alpha))},
	]
	for i in range(modes.size()):
		var m_code := """
shader_type spatial;
render_mode unshaded, %s;
void fragment() {
	ALBEDO = vec3(0.2, 0.3, 0.4);
	ALPHA = 0.5;
}
""" % modes[i]["mode"]
		var x_pos := -4.0 + float(i) * 2.0
		vp.add_child(_make_quad_node(1.6, 1.6, _make_mat(m_code), Vector3(x_pos, 0, -1.0)))

	var img := await _render_and_read(vp)
	for i in range(modes.size()):
		var px := i * 32 + 16
		_expect_rgb(modes[i]["name"], img, px, 16, modes[i]["exp"], TOL_HDR)
	await _dispose_vp(vp)

	# Part B: depth_test_disabled, cull_front, cull_disabled, ALPHA_SCISSOR_THRESHOLD, DEPTH.
	var s2 := _create_vp_3d(Vector2i(160, 32), true, Color(0.1, 0.1, 0.2, 1.0))
	var vp2: SubViewport = s2["vp"]
	var cam2: Camera3D = s2["cam"]
	cam2.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam2.size = 2.0 # 5 slots at x = -4, -2, 0, +2, +4 (each 32 px wide).

	# Slot 0 (x=-4): depth_test_disabled (farther transparent green beats closer opaque red).
	vp2.add_child(_make_quad_node(1.6, 1.6, _make_mat("shader_type spatial; render_mode unshaded; void fragment() { ALBEDO = vec3(0.9, 0.1, 0.1); }"), Vector3(-4.0, 0, -1.0)))
	vp2.add_child(_make_quad_node(1.6, 1.6, _make_mat("shader_type spatial; render_mode unshaded, depth_test_disabled; void fragment() { ALBEDO = vec3(0.1, 0.8, 0.2); ALPHA = 1.0; }"), Vector3(-4.0, 0, -3.0)))

	# Slot 1 (x=-2): cull_front (left sub-quad front-facing -> culled; right sub-quad back-facing -> visible).
	var cf_mat := _make_mat("shader_type spatial; render_mode unshaded, cull_front; void fragment() { ALBEDO = vec3(0.8, 0.4, 0.1); }")
	var cf_front := _make_quad_node(0.8, 1.6, cf_mat, Vector3(-2.45, 0, -1.0))
	var cf_back := _make_quad_node(0.8, 1.6, cf_mat, Vector3(-1.55, 0, -1.0))
	cf_back.rotation.y = PI
	vp2.add_child(cf_front)
	vp2.add_child(cf_back)

	# Slot 2 (x=0): cull_disabled (both front-facing and back-facing visible).
	var cd_mat := _make_mat("shader_type spatial; render_mode unshaded, cull_disabled; void fragment() { ALBEDO = vec3(0.3, 0.7, 0.8); }")
	var cd_front := _make_quad_node(0.8, 1.6, cd_mat, Vector3(-0.45, 0, -1.0))
	var cd_back := _make_quad_node(0.8, 1.6, cd_mat, Vector3(0.45, 0, -1.0))
	cd_back.rotation.y = PI
	vp2.add_child(cd_front)
	vp2.add_child(cd_back)

	# Slot 3 (x=+2): ALPHA_SCISSOR_THRESHOLD (left half discarded -> shows bg; right half drawn).
	var scissor_mat := _make_mat("""
shader_type spatial;
render_mode unshaded;
void fragment() {
	ALBEDO = vec3(0.9, 0.8, 0.1);
	ALPHA = UV.x;
	ALPHA_SCISSOR_THRESHOLD = 0.5;
}
""")
	vp2.add_child(_make_quad_node(1.6, 1.6, scissor_mat, Vector3(2.0, 0, -1.0)))

	# Slot 4 (x=+4): DEPTH write (reversed depth: farther geometry with DEPTH=0.8 beats closer geometry with DEPTH=0.2).
	# cull_disabled ensures Forward+ runs the user fragment shader during the depth prepass.
	var d_low := _make_mat("shader_type spatial; render_mode unshaded, cull_disabled; void fragment() { ALBEDO = vec3(0.9, 0.1, 0.1); DEPTH = 0.2; }")
	var d_high := _make_mat("shader_type spatial; render_mode unshaded, cull_disabled; void fragment() { ALBEDO = vec3(0.2, 0.3, 0.9); DEPTH = 0.8; }")
	vp2.add_child(_make_quad_node(1.6, 1.6, d_low, Vector3(4.0, 0, -1.0)))
	vp2.add_child(_make_quad_node(1.6, 1.6, d_high, Vector3(4.0, 0, -3.0)))

	var img2 := await _render_and_read(vp2)
	var bg_col := _srgb_to_linear(Color(0.1, 0.1, 0.2))
	_expect_rgb("depth_test_disabled", img2, 16, 16, Color(0.1, 0.8, 0.2), TOL_HDR)
	_expect_rgb("cull_front_culled", img2, 32 + 8, 16, bg_col, TOL_HDR)
	_expect_rgb("cull_front_visible", img2, 32 + 24, 16, Color(0.8, 0.4, 0.1), TOL_HDR)
	_expect_rgb("cull_disabled_front", img2, 64 + 8, 16, Color(0.3, 0.7, 0.8), TOL_HDR)
	_expect_rgb("cull_disabled_back", img2, 64 + 24, 16, Color(0.3, 0.7, 0.8), TOL_HDR)
	_expect_rgb("alpha_scissor_discard", img2, 96 + 8, 16, bg_col, TOL_HDR)
	_expect_rgb("alpha_scissor_keep", img2, 96 + 24, 16, Color(0.9, 0.8, 0.1), TOL_HDR)
	_expect_rgb("DEPTH_override", img2, 128 + 16, 16, Color(0.2, 0.3, 0.9), TOL_HDR)
	await _dispose_vp(vp2)

	# Part C: stencil_mode (write ref=5 on inner quad; read compare_equal / compare_not_equal on outer quads).
	var s3 := _create_vp_3d(Vector2i(64, 64), true, Color(0.0, 0.0, 0.0, 1.0))
	var vp3: SubViewport = s3["vp"]
	var cam3: Camera3D = s3["cam"]
	cam3.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam3.size = 4.0

	var st_write := _make_mat("""
shader_type spatial;
render_mode unshaded;
stencil_mode write, compare_always, 5;
void fragment() {
	ALBEDO = vec3(0.1, 0.1, 0.1);
}
""")
	var st_eq := _make_mat("""
shader_type spatial;
render_mode unshaded, depth_test_disabled;
stencil_mode read, compare_equal, 5;
void fragment() {
	ALBEDO = vec3(0.2, 0.8, 0.3);
	ALPHA = 1.0;
}
""")
	st_eq.render_priority = 1
	var st_neq := _make_mat("""
shader_type spatial;
render_mode unshaded, depth_test_disabled;
stencil_mode read, compare_not_equal, 5;
void fragment() {
	ALBEDO = vec3(0.8, 0.2, 0.3);
	ALPHA = 1.0;
}
""")
	st_neq.render_priority = 2

	vp3.add_child(_make_quad_node(1.5, 1.5, st_write, Vector3(0, 0, -2.0)))
	vp3.add_child(_make_quad_node(3.5, 3.5, st_eq, Vector3(0, 0, -1.5)))
	vp3.add_child(_make_quad_node(3.5, 3.5, st_neq, Vector3(0, 0, -1.0)))

	var img3 := await _render_and_read(vp3)
	_expect_rgb("stencil_inside_equal", img3, 32, 32, Color(0.2, 0.8, 0.3), TOL_HDR)
	_expect_rgb("stencil_outside_not_equal", img3, 10, 10, Color(0.8, 0.2, 0.3), TOL_HDR)
	await _dispose_vp(vp3)
	return true


# ---------------------------------------------------------------------------
# 14. sky_shader
# ---------------------------------------------------------------------------

func _check_sky_shader() -> bool:
	var s := _create_vp_3d(Vector2i(64, 64), true)
	var vp: SubViewport = s["vp"]
	var env: Environment = s["env"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_PERSPECTIVE
	cam.fov = 60.0
	cam.position = Vector3.ZERO

	var sky_mat := _make_mat("""
shader_type sky;
void sky() {
	COLOR = clamp(EYEDIR * 0.5 + vec3(0.5), vec3(0.0), vec3(1.0));
}
""")
	var sky := Sky.new()
	sky.sky_material = sky_mat
	sky.process_mode = Sky.PROCESS_MODE_REALTIME
	env.background_mode = Environment.BG_SKY
	env.sky = sky

	var dirs := [
		{"name": "neg_z", "dir": Vector3(0, 0, -1), "up": Vector3(0, 1, 0)},
		{"name": "pos_z", "dir": Vector3(0, 0, 1), "up": Vector3(0, 1, 0)},
		{"name": "pos_x", "dir": Vector3(1, 0, 0), "up": Vector3(0, 1, 0)},
		{"name": "neg_x", "dir": Vector3(-1, 0, 0), "up": Vector3(0, 1, 0)},
		{"name": "pos_y", "dir": Vector3(0, 1, 0), "up": Vector3(0, 0, 1)},
		{"name": "neg_y", "dir": Vector3(0, -1, 0), "up": Vector3(0, 0, -1)},
		{"name": "diag", "dir": Vector3(1, 2, -2).normalized(), "up": Vector3(0, 1, 0)},
	]

	for entry in dirs:
		var d: Vector3 = entry["dir"]
		var u: Vector3 = entry["up"]
		cam.look_at(d, u)
		var img := await _render_and_read(vp)
		var exp := Color(d.x * 0.5 + 0.5, d.y * 0.5 + 0.5, d.z * 0.5 + 0.5)
		_expect_rgb("sky_%s" % entry["name"], img, 32, 32, exp, 0.015)

	await _dispose_vp(vp)
	return true


# ---------------------------------------------------------------------------
# 15. particle_shader
# ---------------------------------------------------------------------------

func _check_particle_shader() -> bool:
	var s := _create_vp_3d(Vector2i(128, 64), true, Color(0, 0, 0, 1))
	var vp: SubViewport = s["vp"]
	var cam: Camera3D = s["cam"]
	cam.projection = Camera3D.PROJECTION_ORTHOGONAL
	cam.size = 2.0 # Vertical [-1, 1], horizontal [-2, 2] for 2:1 aspect -> 32 px per world unit.

	var proc_mat := _make_mat("""
shader_type particles;
render_mode disable_velocity, disable_force;

void write_state(uint idx, out mat4 xform, out vec4 col, out vec4 cust) {
	float x = -1.5 + float(idx);
	xform = mat4(
		vec4(1.0, 0.0, 0.0, 0.0),
		vec4(0.0, 1.0, 0.0, 0.0),
		vec4(0.0, 0.0, 1.0, 0.0),
		vec4(x, 0.0, 0.0, 1.0)
	);
	if (idx == 0u) {
		col = vec4(0.9, 0.2, 0.1, 1.0);
		cust = vec4(0.1, 0.8, 0.9, 1.0);
	} else if (idx == 1u) {
		col = vec4(0.2, 0.9, 0.3, 1.0);
		cust = vec4(0.8, 0.2, 0.7, 1.0);
	} else if (idx == 2u) {
		col = vec4(0.1, 0.3, 0.9, 1.0);
		cust = vec4(0.7, 0.9, 0.2, 1.0);
	} else {
		col = vec4(0.8, 0.7, 0.2, 1.0);
		cust = vec4(0.3, 0.4, 0.8, 1.0);
	}
}

void start() {
	write_state(INDEX, TRANSFORM, COLOR, CUSTOM);
}

void process() {
	write_state(INDEX, TRANSFORM, COLOR, CUSTOM);
}
""")

	var draw_mat := _make_mat("""
shader_type spatial;
render_mode unshaded;
varying vec4 v_custom;
void vertex() {
	v_custom = INSTANCE_CUSTOM;
}
void fragment() {
	if (UV.y < 0.5) {
		ALBEDO = COLOR.rgb;
	} else {
		ALBEDO = v_custom.rgb;
	}
}
""")

	var quad := QuadMesh.new()
	quad.size = Vector2(0.5, 1.0)
	quad.material = draw_mat

	var particles := GPUParticles3D.new()
	particles.amount = 4
	particles.lifetime = 10.0
	particles.explosiveness = 1.0
	particles.fixed_fps = 60
	particles.interpolate = false
	particles.use_fixed_seed = true
	particles.seed = 42
	particles.local_coords = true
	particles.visibility_aabb = AABB(Vector3(-5, -5, -5), Vector3(10, 10, 10))
	particles.process_material = proc_mat
	particles.draw_pass_1 = quad
	particles.emitting = true
	vp.add_child(particles)

	var img := await _render_and_read(vp, SETTLE_FRAMES + 4)

	var exp_colors := [
		Color(0.9, 0.2, 0.1),
		Color(0.2, 0.9, 0.3),
		Color(0.1, 0.3, 0.9),
		Color(0.8, 0.7, 0.2),
	]
	var exp_customs := [
		Color(0.1, 0.8, 0.9),
		Color(0.8, 0.2, 0.7),
		Color(0.7, 0.9, 0.2),
		Color(0.3, 0.4, 0.8),
	]

	# World x = -1.5, -0.5, 0.5, 1.5 -> pixel x = 16, 48, 80, 112.
	# Quad height 1.0 spans y in [-0.5, 0.5] -> pixel y in [16, 48]; top half y=24, bottom half y=40.
	for i in range(4):
		var px := 16 + i * 32
		_expect_rgb("particle_%d_COLOR" % i, img, px, 24, exp_colors[i], TOL_HDR)
		_expect_rgb("particle_%d_CUSTOM" % i, img, px, 40, exp_customs[i], TOL_HDR)

	# Gaps between particles (x = -1.0 -> px 32, x = 0.0 -> px 64, x = 1.0 -> px 96) must be black.
	_expect_rgb("particle_gap_0", img, 32, 32, Color(0, 0, 0), TOL_HDR)
	_expect_rgb("particle_gap_1", img, 64, 32, Color(0, 0, 0), TOL_HDR)
	_expect_rgb("particle_gap_2", img, 96, 32, Color(0, 0, 0), TOL_HDR)

	await _dispose_vp(vp)
	return true
