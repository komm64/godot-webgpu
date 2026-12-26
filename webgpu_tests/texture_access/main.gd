extends Node
## RenderingDevice texture view, swizzle, storage image, depth copy, clear,
## small transfer, buffer range, and set 3 push constant checks.

const STORAGE_RW := (
	RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const STORAGE_OUT := (
	RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const SAMPLE_UPLOAD := (
	RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const CLEAR_USAGE := (
	RenderingDevice.TEXTURE_USAGE_CAN_COPY_TO_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const DEPTH_SRC := (
	RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const DEPTH_DST := (
	RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_TO_BIT
	| RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
)

var _rd: RenderingDevice
var _resources: Array[RID] = []
var _failed_checks: Array[String] = []
var _current_name := ""
var _current_error := ""
var _current_skip := ""
var _pending := 0
var _expected_count := 0
var _check_done := false
var _cpu_read_tex := RID()
var _cpu_read_expected := PackedByteArray()
var _cpu_read_wait := 0


func _ready() -> void:
	if RenderingServer.get_rendering_device() == null:
		print("Texture access check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "cpu_read", "fn": _check_cpu_read},
		{"name": "view_swizzle", "fn": _check_view_swizzle},
		{"name": "depth_aspect_swizzle", "fn": _check_depth_aspect_swizzle},
		{"name": "srgb_shared_view", "fn": _check_srgb_shared_view},
		{"name": "storage_read_write_r32_uint", "fn": _check_storage_rw_r32_uint},
		{"name": "storage_read_write_r32_sint", "fn": _check_storage_rw_r32_sint},
		{"name": "storage_read_write_r32_sfloat", "fn": _check_storage_rw_r32_sfloat},
		{"name": "storage_read_write_r32g32_sfloat", "fn": _check_storage_rw_r32g32_sfloat},
		{"name": "storage_read_write_r16g16b16a16_sfloat", "fn": _check_storage_rw_r16g16b16a16_sfloat},
		{"name": "storage_read_write_r8g8b8a8_unorm", "fn": _check_storage_rw_r8g8b8a8_unorm},
		{"name": "storage_read_write_r32g32b32a32_sfloat", "fn": _check_storage_rw_r32g32b32a32_sfloat},
		{"name": "storage_read_write_r16g16_sfloat", "fn": _check_storage_rw_r16g16_sfloat},
		{"name": "storage_read_write_layers", "fn": _check_storage_rw_layers},
		{"name": "depth_copy_d32_sfloat", "fn": _check_depth_copy.bind(RenderingDevice.DATA_FORMAT_D32_SFLOAT, "D32_SFLOAT")},
		{"name": "depth_copy_d24_unorm_s8_uint", "fn": _check_depth_copy.bind(RenderingDevice.DATA_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT")},
		{"name": "depth_copy_d32_sfloat_s8_uint", "fn": _check_depth_copy.bind(RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT, "D32_SFLOAT_S8_UINT")},
		{"name": "depth_copy_d16_unorm", "fn": _check_depth_copy.bind(RenderingDevice.DATA_FORMAT_D16_UNORM, "D16_UNORM")},
		{"name": "clear_r32_uint", "fn": _check_clear_r32_uint},
		{"name": "clear_r16g16_sint", "fn": _check_clear_r16g16_sint},
		{"name": "clear_r8_unorm", "fn": _check_clear_r8_unorm},
		{"name": "clear_r16_sfloat", "fn": _check_clear_r16_sfloat},
		{"name": "clear_r8g8b8a8_srgb", "fn": _check_clear_r8g8b8a8_srgb},
		{"name": "small_updates", "fn": _check_small_updates},
		{"name": "buffer_ranges", "fn": _check_buffer_ranges},
		{"name": "set3_push_constants", "fn": _check_set3_push_constants},
	]

	for check in checks:
		_current_name = check["name"]
		_current_error = ""
		_current_skip = ""
		_pending = 0
		_expected_count = 0
		_check_done = false
		_cpu_read_tex = RID()
		_cpu_read_expected = PackedByteArray()
		_cpu_read_wait = 0
		RenderingServer.call_on_render_thread(_run_check.bind(check["fn"]))
		while not _check_done:
			await RenderingServer.frame_post_draw
			if _cpu_read_wait > 0:
				_cpu_read_wait -= 1
				if _cpu_read_wait == 0:
					RenderingServer.call_on_render_thread(_finish_cpu_read)
		RenderingServer.call_on_render_thread(_release_resources)
		await RenderingServer.frame_post_draw

	if _failed_checks.is_empty():
		print("Texture access check: passed")
	else:
		print("Texture access check: FAILED (%s)" % ", ".join(_failed_checks))

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func _run_check(fn: Callable) -> void:
	_rd = RenderingServer.get_rendering_device()
	fn.call()
	if _current_skip.is_empty() and _expected_count == 0 and _current_error.is_empty():
		_record_error("no readback queued", "at least one readback")
	if _pending == 0:
		call_deferred("_finish_check")


func _release_resources() -> void:
	_resources.reverse()
	for rid in _resources:
		if rid.is_valid():
			_rd.free_rid(rid)
	_resources.clear()


func _keep(rid: RID) -> RID:
	if rid.is_valid():
		_resources.append(rid)
	else:
		_record_error("invalid RID", "valid RID")
	return rid


func _record_error(got: String, expected: String) -> void:
	if _current_error.is_empty():
		_current_error = "%s expected %s" % [got, expected]


func _skip(format_label: String) -> void:
	_current_skip = format_label


func _require_format(format: RenderingDevice.DataFormat, usage: int, format_label: String) -> bool:
	if not _rd.texture_is_format_supported_for_usage(format, usage):
		_skip(format_label)
		return false
	return true


func _expect_bytes(tex: RID, expected: PackedByteArray, layer: int = 0, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, layer, _on_bytes_readback.bind(expected, tag))
	if err != OK:
		_pending -= 1
		_record_error("readback error %d" % err, "OK")


func _expect_buffer_bytes(buf: RID, expected: PackedByteArray, tag: String = "") -> void:
	if not buf.is_valid():
		_record_error("invalid buffer", "valid buffer")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.buffer_get_data_async(buf, _on_bytes_readback.bind(expected, tag))
	if err != OK:
		_pending -= 1
		_record_error("buffer readback error %d" % err, "OK")


func _expect_floats(tex: RID, expected: PackedFloat32Array, tolerance: float, layer: int = 0, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, layer, _on_floats_readback.bind(expected, tolerance, tag))
	if err != OK:
		_pending -= 1
		_record_error("readback error %d" % err, "OK")


func _compare_bytes(actual: PackedByteArray, expected: PackedByteArray, tag: String) -> void:
	if actual == expected:
		return
	var prefix := (tag + " ") if not tag.is_empty() else ""
	if actual.size() != expected.size():
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected.size())
		return
	for i in actual.size():
		if actual[i] != expected[i]:
			_record_error("%s0x%02x at byte %d" % [prefix, actual[i], i], "0x%02x" % expected[i])
			break


func _on_bytes_readback(actual: PackedByteArray, expected: PackedByteArray, tag: String) -> void:
	_compare_bytes(actual, expected, tag)
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _on_floats_readback(actual: PackedByteArray, expected: PackedFloat32Array, tolerance: float, tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	var expected_bytes := expected.size() * 4
	if actual.size() != expected_bytes:
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_bytes)
	else:
		for i in expected.size():
			var got := actual.decode_float(i * 4)
			var exp := expected[i]
			if is_nan(got) or absf(got - exp) > tolerance:
				_record_error("%s%.6f at float %d" % [prefix, got, i], "%.6f (±%.6f)" % [exp, tolerance])
				break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _finish_check() -> void:
	if not _current_skip.is_empty():
		print("skipped: %s: %s" % [_current_name, _current_skip])
	elif _current_error.is_empty():
		print("ok: ", _current_name)
	else:
		print("FAILED: %s: %s" % [_current_name, _current_error])
		_failed_checks.append(_current_name)
	_check_done = true


func _load_shader(path: String) -> RID:
	var file := load(path) as RDShaderFile
	if file == null:
		_record_error("missing shader " + path, "imported RDShaderFile")
		return RID()
	return _keep(_rd.shader_create_from_spirv(file.get_spirv()))


func _tex_2d(w: int, h: int, format: RenderingDevice.DataFormat, usage: int, initial: Array[PackedByteArray] = [], view: RDTextureView = null) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = w
	fmt.height = h
	fmt.format = format
	fmt.usage_bits = usage
	return _keep(_rd.texture_create(fmt, view if view != null else RDTextureView.new(), initial))


func _nearest_sampler() -> RID:
	var state := RDSamplerState.new()
	state.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	return _keep(_rd.sampler_create(state))


func _uniform_image(binding: int, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
	u.binding = binding
	u.add_id(tex)
	return u


func _uniform_sampler_tex(binding: int, sampler: RID, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
	u.binding = binding
	u.add_id(sampler)
	u.add_id(tex)
	return u


func _uniform_storage_buffer(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _repeat_bytes(pattern: PackedByteArray, count: int) -> PackedByteArray:
	var stride := pattern.size()
	var out := PackedByteArray()
	out.resize(stride * count)
	for i in count:
		for j in stride:
			out[i * stride + j] = pattern[j]
	return out


func _srgb_to_linear(c: float) -> float:
	if c <= 0.04045:
		return c / 12.92
	return pow((c + 0.055) / 1.055, 2.4)


func _f16_vec4(a: float, b: float, c: float, d: float) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(8)
	out.encode_half(0, a)
	out.encode_half(2, b)
	out.encode_half(4, c)
	out.encode_half(6, d)
	return out


# 1. Synchronous texture_get_data on CPU_READ texture if supported.
func _check_cpu_read() -> void:
	var usage := (
		RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
		| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
		| RenderingDevice.TEXTURE_USAGE_CPU_READ_BIT
	)
	if not _require_format(RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, usage, "R8G8B8A8_UNORM"):
		return
	var expected := _repeat_bytes(PackedByteArray([0x11, 0x22, 0x33, 0xff]), 16)
	var tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, usage, [expected])
	# CPU_READ texture_get_data reads mapped memory without flushing, so wait for the upload frame.
	_cpu_read_tex = tex
	_cpu_read_expected = expected
	_cpu_read_wait = 2
	_pending += 1
	_expected_count += 1


func _finish_cpu_read() -> void:
	var actual := _rd.texture_get_data(_cpu_read_tex, 0)
	_compare_bytes(actual, _cpu_read_expected, "cpu_read")
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


# 2. Sampled R8_UNORM (R,R,R,ONE) and R8G8_UNORM (R,R,R,G) swizzles:
#    direct view, texture_create_shared, and texture_create_shared_from_slice.
func _check_view_swizzle() -> void:
	if not _require_format(RenderingDevice.DATA_FORMAT_R8_UNORM, SAMPLE_UPLOAD, "R8_UNORM"):
		return
	if not _require_format(RenderingDevice.DATA_FORMAT_R8G8_UNORM, SAMPLE_UPLOAD, "R8G8_UNORM"):
		return
	if not _require_format(RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_OUT, "R8G8B8A8_UNORM"):
		return

	var shader := _load_shader("res://sample_rgba8.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var sampler := _nearest_sampler()

	var swizzle_r := RDTextureView.new()
	swizzle_r.swizzle_r = RenderingDevice.TEXTURE_SWIZZLE_R
	swizzle_r.swizzle_g = RenderingDevice.TEXTURE_SWIZZLE_R
	swizzle_r.swizzle_b = RenderingDevice.TEXTURE_SWIZZLE_R
	swizzle_r.swizzle_a = RenderingDevice.TEXTURE_SWIZZLE_ONE

	var swizzle_rg := RDTextureView.new()
	swizzle_rg.swizzle_r = RenderingDevice.TEXTURE_SWIZZLE_R
	swizzle_rg.swizzle_g = RenderingDevice.TEXTURE_SWIZZLE_R
	swizzle_rg.swizzle_b = RenderingDevice.TEXTURE_SWIZZLE_R
	swizzle_rg.swizzle_a = RenderingDevice.TEXTURE_SWIZZLE_G

	var r8_data := PackedByteArray()
	var r8_exp := PackedByteArray()
	var r8_other := PackedByteArray()
	r8_data.resize(16)
	r8_exp.resize(64)
	r8_other.resize(16)
	r8_other.fill(0x05)
	for i in 16:
		var r := 20 + i * 13
		r8_data[i] = r
		r8_exp[i * 4 + 0] = r
		r8_exp[i * 4 + 1] = r
		r8_exp[i * 4 + 2] = r
		r8_exp[i * 4 + 3] = 255

	var rg8_data := PackedByteArray()
	var rg8_exp := PackedByteArray()
	var rg8_other := PackedByteArray()
	rg8_data.resize(32)
	rg8_exp.resize(64)
	rg8_other.resize(32)
	rg8_other.fill(0x07)
	for i in 16:
		var r := 30 + i * 11
		var g := 240 - i * 9
		rg8_data[i * 2 + 0] = r
		rg8_data[i * 2 + 1] = g
		rg8_exp[i * 4 + 0] = r
		rg8_exp[i * 4 + 1] = r
		rg8_exp[i * 4 + 2] = r
		rg8_exp[i * 4 + 3] = g

	# An upload-only RGBA texture cannot assume that every alpha-only swizzle means opaque.
	var rgba_data := _repeat_bytes(PackedByteArray([32, 96, 160, 224]), 16)
	var alpha_view := RDTextureView.new()
	alpha_view.swizzle_a = RenderingDevice.TEXTURE_SWIZZLE_G
	var alpha_green := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, SAMPLE_UPLOAD, [rgba_data], alpha_view)
	alpha_view.swizzle_a = RenderingDevice.TEXTURE_SWIZZLE_ZERO
	var alpha_zero := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, SAMPLE_UPLOAD, [rgba_data], alpha_view)

	# Variant A: direct RDTextureView on texture_create.
	var r8_direct := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8_UNORM, SAMPLE_UPLOAD, [r8_data], swizzle_r)
	var rg8_direct := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8_UNORM, SAMPLE_UPLOAD, [rg8_data], swizzle_rg)

	# Variant B: texture_create_shared with swizzle view.
	var r8_base := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8_UNORM, SAMPLE_UPLOAD, [r8_data])
	var r8_shared := _keep(_rd.texture_create_shared(swizzle_r, r8_base))
	var rg8_base := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8_UNORM, SAMPLE_UPLOAD, [rg8_data])
	var rg8_shared := _keep(_rd.texture_create_shared(swizzle_rg, rg8_base))

	# Variant C: texture_create_shared_from_slice on layer 1 of a 2-layer 2D array.
	var fmt_r8_arr := RDTextureFormat.new()
	fmt_r8_arr.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt_r8_arr.width = 4
	fmt_r8_arr.height = 4
	fmt_r8_arr.array_layers = 2
	fmt_r8_arr.format = RenderingDevice.DATA_FORMAT_R8_UNORM
	fmt_r8_arr.usage_bits = SAMPLE_UPLOAD
	var r8_arr := _keep(_rd.texture_create(fmt_r8_arr, RDTextureView.new(), [r8_other, r8_data]))
	var r8_slice := _keep(_rd.texture_create_shared_from_slice(
		swizzle_r, r8_arr, 1, 0, 1, RenderingDevice.TEXTURE_SLICE_2D
	))

	var fmt_rg8_arr := RDTextureFormat.new()
	fmt_rg8_arr.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt_rg8_arr.width = 4
	fmt_rg8_arr.height = 4
	fmt_rg8_arr.array_layers = 2
	fmt_rg8_arr.format = RenderingDevice.DATA_FORMAT_R8G8_UNORM
	fmt_rg8_arr.usage_bits = SAMPLE_UPLOAD
	var rg8_arr := _keep(_rd.texture_create(fmt_rg8_arr, RDTextureView.new(), [rg8_other, rg8_data]))
	var rg8_slice := _keep(_rd.texture_create_shared_from_slice(
		swizzle_rg, rg8_arr, 1, 0, 1, RenderingDevice.TEXTURE_SLICE_2D
	))

	var cases: Array[Dictionary] = [
		{"tex": alpha_green, "exp": _repeat_bytes(PackedByteArray([32, 96, 160, 96]), 16), "tag": "alpha_from_green"},
		{"tex": alpha_zero, "exp": _repeat_bytes(PackedByteArray([32, 96, 160, 0]), 16), "tag": "alpha_zero"},
		{"tex": r8_direct, "exp": r8_exp, "tag": "r8_direct"},
		{"tex": rg8_direct, "exp": rg8_exp, "tag": "rg8_direct"},
		{"tex": r8_shared, "exp": r8_exp, "tag": "r8_shared"},
		{"tex": rg8_shared, "exp": rg8_exp, "tag": "rg8_shared"},
		{"tex": r8_slice, "exp": r8_exp, "tag": "r8_slice"},
		{"tex": rg8_slice, "exp": rg8_exp, "tag": "rg8_slice"},
	]

	for c in cases:
		var dst := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_OUT)
		var uset := _keep(_rd.uniform_set_create([
			_uniform_sampler_tex(0, sampler, c["tex"]),
			_uniform_image(1, dst),
		], shader, 0))
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_dispatch(cl, 4, 4, 1)
		_rd.compute_list_end()
		_expect_bytes(dst, c["exp"], 0, c["tag"])


# D32F is the control: with native swizzles both views should sample the
# forced red value; on adapters which ignore depth swizzles both read raw depth.
func _check_depth_aspect_swizzle() -> void:
	var usage := RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	for format in [RenderingDevice.DATA_FORMAT_D32_SFLOAT, RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT]:
		if not _require_format(format, usage, str(format)):
			return
	if not _require_format(RenderingDevice.DATA_FORMAT_R32_SFLOAT, STORAGE_OUT, "R32_SFLOAT"):
		return

	var swizzle := RDTextureView.new()
	swizzle.swizzle_r = RenderingDevice.TEXTURE_SWIZZLE_ONE
	var state := RDSamplerState.new()
	state.enable_compare = true
	state.compare_op = RenderingDevice.COMPARE_OP_LESS
	var sampler := _keep(_rd.sampler_create(state))
	var bindings: Array[RDUniform] = []
	for format in [RenderingDevice.DATA_FORMAT_D32_SFLOAT, RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT]:
		var base := _tex_2d(4, 4, format, usage)
		var fb := _keep(_rd.framebuffer_create([base]))
		_rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray(), 0.25, 0)
		_rd.draw_list_end()
		var view := _keep(_rd.texture_create_shared(swizzle, base))
		bindings.append(_uniform_sampler_tex(bindings.size(), sampler, view))
	var dst := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R32_SFLOAT, STORAGE_OUT)
	bindings.append(_uniform_image(2, dst))
	var shader := _load_shader("res://compare_depth_views.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create(bindings, shader, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 4, 4, 1)
	_rd.compute_list_end()
	var zero := PackedFloat32Array()
	zero.resize(16)
	_expect_floats(dst, zero, 0.0)


# 3. R8G8B8A8_UNORM with STORAGE + SAMPLING and R8G8B8A8_SRGB shareable view.
func _check_srgb_shared_view() -> void:
	var base_usage := (
		RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
		| RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	)
	if not _require_format(RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, base_usage, "R8G8B8A8_UNORM"):
		return
	if not _require_format(RenderingDevice.DATA_FORMAT_R8G8B8A8_SRGB, RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT, "R8G8B8A8_SRGB"):
		return
	if not _require_format(RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, STORAGE_OUT, "R32G32B32A32_SFLOAT"):
		return

	var fmt := RDTextureFormat.new()
	fmt.width = 4
	fmt.height = 4
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.usage_bits = base_usage
	fmt.add_shareable_format(RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM)
	fmt.add_shareable_format(RenderingDevice.DATA_FORMAT_R8G8B8A8_SRGB)

	var orig := _keep(_rd.texture_create(fmt, RDTextureView.new()))
	var srgb_view := RDTextureView.new()
	srgb_view.format_override = RenderingDevice.DATA_FORMAT_R8G8B8A8_SRGB
	var shared := _keep(_rd.texture_create_shared(srgb_view, orig))

	var dst := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, STORAGE_OUT)
	var sampler := _nearest_sampler()

	var write_shader := _load_shader("res://write_rgba8.glsl")
	var write_pipe := _keep(_rd.compute_pipeline_create(write_shader))
	var write_uset := _keep(_rd.uniform_set_create([_uniform_image(0, orig)], write_shader, 0))

	var r_byte := 128
	var g_byte := 64
	var b_byte := 192
	var a_byte := 128
	var pc := PackedFloat32Array([r_byte / 255.0, g_byte / 255.0, b_byte / 255.0, a_byte / 255.0]).to_byte_array()

	var cl1 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl1, write_pipe)
	_rd.compute_list_bind_uniform_set(cl1, write_uset, 0)
	_rd.compute_list_set_push_constant(cl1, pc, pc.size())
	_rd.compute_list_dispatch(cl1, 4, 4, 1)
	_rd.compute_list_end()

	var sample_shader := _load_shader("res://sample_rgba32f.glsl")
	var sample_pipe := _keep(_rd.compute_pipeline_create(sample_shader))
	var sample_uset := _keep(_rd.uniform_set_create([
		_uniform_sampler_tex(0, sampler, shared),
		_uniform_image(1, dst),
	], sample_shader, 0))

	var cl2 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl2, sample_pipe)
	_rd.compute_list_bind_uniform_set(cl2, sample_uset, 0)
	_rd.compute_list_dispatch(cl2, 4, 4, 1)
	_rd.compute_list_end()

	var exp_r := _srgb_to_linear(r_byte / 255.0)
	var exp_g := _srgb_to_linear(g_byte / 255.0)
	var exp_b := _srgb_to_linear(b_byte / 255.0)
	var exp_a := a_byte / 255.0
	var expected := PackedFloat32Array()
	expected.resize(16 * 4)
	for i in 16:
		expected[i * 4 + 0] = exp_r
		expected[i * 4 + 1] = exp_g
		expected[i * 4 + 2] = exp_b
		expected[i * 4 + 3] = exp_a
	_expect_floats(dst, expected, 1.0 / 255.0)


# 4. Read-write storage image helper: dispatch twice in separate compute lists.
func _run_storage_rw(format: RenderingDevice.DataFormat, format_label: String, shader_path: String, initial: PackedByteArray, expected: PackedByteArray) -> void:
	if not _require_format(format, STORAGE_RW, format_label):
		return
	var tex := _tex_2d(4, 4, format, STORAGE_RW, [initial])
	var shader := _load_shader(shader_path)
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_image(0, tex)], shader, 0))

	for _pass in 2:
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_dispatch(cl, 4, 4, 1)
		_rd.compute_list_end()

	_expect_bytes(tex, expected)


func _check_storage_rw_r32_uint() -> void:
	var init := PackedByteArray()
	var exp := PackedByteArray()
	init.resize(16 * 4)
	exp.resize(16 * 4)
	for i in 16:
		init.encode_u32(i * 4, 10 + i)
		exp.encode_u32(i * 4, 10 + i + 14)
	_run_storage_rw(RenderingDevice.DATA_FORMAT_R32_UINT, "R32_UINT", "res://rw_r32_uint.glsl", init, exp)


func _check_storage_rw_r32_sint() -> void:
	var init := PackedByteArray()
	var exp := PackedByteArray()
	init.resize(16 * 4)
	exp.resize(16 * 4)
	for i in 16:
		init.encode_s32(i * 4, -20 + i)
		exp.encode_s32(i * 4, -20 + i + 18)
	_run_storage_rw(RenderingDevice.DATA_FORMAT_R32_SINT, "R32_SINT", "res://rw_r32_sint.glsl", init, exp)


func _check_storage_rw_r32_sfloat() -> void:
	var init := PackedByteArray()
	var exp := PackedByteArray()
	init.resize(16 * 4)
	exp.resize(16 * 4)
	for i in 16:
		var v := 1.0 + i * 0.25
		init.encode_float(i * 4, v)
		exp.encode_float(i * 4, v + 1.0)
	_run_storage_rw(RenderingDevice.DATA_FORMAT_R32_SFLOAT, "R32_SFLOAT", "res://rw_r32_sfloat.glsl", init, exp)


func _check_storage_rw_r32g32_sfloat() -> void:
	var init := PackedByteArray()
	var exp := PackedByteArray()
	init.resize(16 * 8)
	exp.resize(16 * 8)
	for i in 16:
		var x := 1.0 + i * 0.25
		var y := 2.0 + i * 0.5
		init.encode_float(i * 8 + 0, x)
		init.encode_float(i * 8 + 4, y)
		exp.encode_float(i * 8 + 0, x + 1.0)
		exp.encode_float(i * 8 + 4, y - 0.5)
	_run_storage_rw(RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, "R32G32_SFLOAT", "res://rw_r32g32_sfloat.glsl", init, exp)


func _check_storage_rw_r16g16b16a16_sfloat() -> void:
	var init := _repeat_bytes(_f16_vec4(0.5, 1.0, 1.5, 2.0), 16)
	var exp := _repeat_bytes(_f16_vec4(1.0, 2.0, 0.5, 2.5), 16)
	_run_storage_rw(RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16_SFLOAT", "res://rw_r16g16b16a16_sfloat.glsl", init, exp)


func _check_storage_rw_r8g8b8a8_unorm() -> void:
	var init := _repeat_bytes(PackedByteArray([20, 40, 60, 80]), 16)
	var exp := _repeat_bytes(PackedByteArray([52, 104, 156, 208]), 16)
	_run_storage_rw(RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", "res://rw_r8g8b8a8_unorm.glsl", init, exp)


func _check_storage_rw_r32g32b32a32_sfloat() -> void:
	var init := PackedByteArray()
	var exp := PackedByteArray()
	init.resize(16 * 16)
	exp.resize(16 * 16)
	for i in 16:
		var o := i * 16
		init.encode_float(o + 0, 1.0)
		init.encode_float(o + 4, 2.0)
		init.encode_float(o + 8, 3.0)
		init.encode_float(o + 12, 4.0)
		exp.encode_float(o + 0, 2.0)
		exp.encode_float(o + 4, 1.0)
		exp.encode_float(o + 8, 5.0)
		exp.encode_float(o + 12, 4.5)
	_run_storage_rw(RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, "R32G32B32A32_SFLOAT", "res://rw_r32g32b32a32_sfloat.glsl", init, exp)


func _check_storage_rw_r16g16_sfloat() -> void:
	var init_px := PackedByteArray()
	init_px.resize(4)
	init_px.encode_half(0, 0.5)
	init_px.encode_half(2, 1.5)
	var exp_px := PackedByteArray()
	exp_px.resize(4)
	exp_px.encode_half(0, 1.0)
	exp_px.encode_half(2, 0.5)
	_run_storage_rw(
		RenderingDevice.DATA_FORMAT_R16G16_SFLOAT,
		"R16G16_SFLOAT",
		"res://rw_r16g16_sfloat.glsl",
		_repeat_bytes(init_px, 16),
		_repeat_bytes(exp_px, 16)
	)


# 5. Read-write storage image2DArray (3 layers) and mip 1 slice of a 2-mip texture.
func _check_storage_rw_layers() -> void:
	if not _require_format(RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, STORAGE_RW, "R16G16B16A16_SFLOAT"):
		return

	# Part A: 3-layer image2DArray, modify only layer 1 twice.
	var l0 := _repeat_bytes(_f16_vec4(1.0, 0.0, 0.0, 1.0), 16)
	var l1_init := _repeat_bytes(_f16_vec4(0.5, 1.0, 1.5, 2.0), 16)
	var l1_exp := _repeat_bytes(_f16_vec4(1.0, 2.0, 0.5, 2.5), 16)
	var l2 := _repeat_bytes(_f16_vec4(0.0, 0.0, 1.0, 1.0), 16)

	var fmt_arr := RDTextureFormat.new()
	fmt_arr.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt_arr.width = 4
	fmt_arr.height = 4
	fmt_arr.array_layers = 3
	fmt_arr.format = RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
	fmt_arr.usage_bits = STORAGE_RW
	var arr_tex := _keep(_rd.texture_create(fmt_arr, RDTextureView.new(), [l0, l1_init, l2]))

	var arr_shader := _load_shader("res://rw_r16g16b16a16_sfloat_array.glsl")
	var arr_pipe := _keep(_rd.compute_pipeline_create(arr_shader))
	var arr_uset := _keep(_rd.uniform_set_create([_uniform_image(0, arr_tex)], arr_shader, 0))

	for _pass in 2:
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, arr_pipe)
		_rd.compute_list_bind_uniform_set(cl, arr_uset, 0)
		_rd.compute_list_dispatch(cl, 4, 4, 1)
		_rd.compute_list_end()

	_expect_bytes(arr_tex, l0, 0, "layer0")
	_expect_bytes(arr_tex, l1_exp, 1, "layer1")
	_expect_bytes(arr_tex, l2, 2, "layer2")

	# Part B: 2-mip texture, modify only mip 1 via texture_create_shared_from_slice.
	var mip0 := _repeat_bytes(_f16_vec4(2.0, 0.5, 1.0, 1.0), 16)
	var mip1_init := _repeat_bytes(_f16_vec4(0.5, 1.0, 1.5, 2.0), 4)
	var mip1_exp := _repeat_bytes(_f16_vec4(1.0, 2.0, 0.5, 2.5), 4)
	var mips_init := PackedByteArray()
	mips_init.append_array(mip0)
	mips_init.append_array(mip1_init)
	var mips_exp := PackedByteArray()
	mips_exp.append_array(mip0)
	mips_exp.append_array(mip1_exp)

	var fmt_mip := RDTextureFormat.new()
	fmt_mip.width = 4
	fmt_mip.height = 4
	fmt_mip.mipmaps = 2
	fmt_mip.format = RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
	fmt_mip.usage_bits = STORAGE_RW
	var mip_tex := _keep(_rd.texture_create(fmt_mip, RDTextureView.new(), [mips_init]))
	var mip1_view := _keep(_rd.texture_create_shared_from_slice(
		RDTextureView.new(), mip_tex, 0, 1, 1, RenderingDevice.TEXTURE_SLICE_2D
	))

	var mip_shader := _load_shader("res://rw_r16g16b16a16_sfloat.glsl")
	var mip_pipe := _keep(_rd.compute_pipeline_create(mip_shader))
	var mip_uset := _keep(_rd.uniform_set_create([_uniform_image(0, mip1_view)], mip_shader, 0))

	for _pass in 2:
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, mip_pipe)
		_rd.compute_list_bind_uniform_set(cl, mip_uset, 0)
		_rd.compute_list_dispatch(cl, 2, 2, 1)
		_rd.compute_list_end()

	_expect_bytes(mip_tex, mips_exp, 0, "mips")


# 6. Clear a 4x4 depth texture to 0.25 in a draw list, texture_copy to a second one,
#    sample the second one in compute into R32_SFLOAT.
func _check_depth_copy(format: RenderingDevice.DataFormat, format_label: String) -> void:
	if not _require_format(format, DEPTH_SRC, format_label):
		return
	if not _require_format(format, DEPTH_DST, format_label):
		return
	if not _require_format(RenderingDevice.DATA_FORMAT_R32_SFLOAT, STORAGE_OUT, "R32_SFLOAT"):
		return

	var src := _tex_2d(4, 4, format, DEPTH_SRC)
	var dst := _tex_2d(4, 4, format, DEPTH_DST)
	var out_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R32_SFLOAT, STORAGE_OUT)

	var fb := _keep(_rd.framebuffer_create([src]))
	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray(), 0.25, 0)
	_rd.draw_list_end()

	_rd.texture_copy(src, dst, Vector3.ZERO, Vector3.ZERO, Vector3(4, 4, 1), 0, 0, 0, 0)

	var sampler := _nearest_sampler()
	var shader := _load_shader("res://sample_depth.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([
		_uniform_sampler_tex(0, sampler, dst),
		_uniform_image(1, out_tex),
	], shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 4, 4, 1)
	_rd.compute_list_end()

	var expected := PackedFloat32Array()
	expected.resize(16)
	expected.fill(0.25)
	_expect_floats(out_tex, expected, 1.0 / 1000.0)


# 7. texture_clear helper: whole texture, only mip 1 of 2 mips, only layer 1 of 2 layers.
func _run_clear(format: RenderingDevice.DataFormat, format_label: String, init_px: PackedByteArray, clear_color: Color, exp_px: PackedByteArray) -> void:
	if not _require_format(format, CLEAR_USAGE, format_label):
		return

	# Whole 4x4 texture.
	var whole_init := _repeat_bytes(init_px, 16)
	var whole_exp := _repeat_bytes(exp_px, 16)
	var tex_whole := _tex_2d(4, 4, format, CLEAR_USAGE, [whole_init])
	_rd.texture_clear(tex_whole, clear_color, 0, 1, 0, 1)
	_expect_bytes(tex_whole, whole_exp, 0, "whole")

	# Only mip 1 of a 4x4 texture with 2 mips.
	var mips_init := PackedByteArray()
	mips_init.append_array(_repeat_bytes(init_px, 16))
	mips_init.append_array(_repeat_bytes(init_px, 4))
	var mips_exp := PackedByteArray()
	mips_exp.append_array(_repeat_bytes(init_px, 16))
	mips_exp.append_array(_repeat_bytes(exp_px, 4))

	var fmt_mip := RDTextureFormat.new()
	fmt_mip.width = 4
	fmt_mip.height = 4
	fmt_mip.mipmaps = 2
	fmt_mip.format = format
	fmt_mip.usage_bits = CLEAR_USAGE
	var tex_mip := _keep(_rd.texture_create(fmt_mip, RDTextureView.new(), [mips_init]))
	_rd.texture_clear(tex_mip, clear_color, 1, 1, 0, 1)
	_expect_bytes(tex_mip, mips_exp, 0, "mip1")

	# Only layer 1 of a 4x4 2-layer array.
	var fmt_arr := RDTextureFormat.new()
	fmt_arr.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt_arr.width = 4
	fmt_arr.height = 4
	fmt_arr.array_layers = 2
	fmt_arr.format = format
	fmt_arr.usage_bits = CLEAR_USAGE
	var tex_arr := _keep(_rd.texture_create(fmt_arr, RDTextureView.new(), [whole_init, whole_init]))
	_rd.texture_clear(tex_arr, clear_color, 0, 1, 1, 1)
	_expect_bytes(tex_arr, whole_init, 0, "layer0")
	_expect_bytes(tex_arr, whole_exp, 1, "layer1")


# Godot's drivers turn a Color into integers differently (Vulkan takes its bits, D3D12 its
# value), so the integer formats are cleared to zero.
func _check_clear_r32_uint() -> void:
	var init_px := PackedByteArray([0x78, 0x56, 0x34, 0x12])
	_run_clear(RenderingDevice.DATA_FORMAT_R32_UINT, "R32_UINT", init_px, Color(0.0, 0.0, 0.0, 0.0), PackedByteArray([0, 0, 0, 0]))


func _check_clear_r16g16_sint() -> void:
	var init_px := PackedByteArray([0x9c, 0xff, 0xc8, 0x00]) # -100, 200
	_run_clear(RenderingDevice.DATA_FORMAT_R16G16_SINT, "R16G16_SINT", init_px, Color(0.0, 0.0, 0.0, 0.0), PackedByteArray([0, 0, 0, 0]))


func _check_clear_r8_unorm() -> void:
	_run_clear(
		RenderingDevice.DATA_FORMAT_R8_UNORM,
		"R8_UNORM",
		PackedByteArray([0x22]),
		Color(64.0 / 255.0, 0.0, 0.0, 0.0),
		PackedByteArray([64])
	)


func _check_clear_r16_sfloat() -> void:
	var init_px := PackedByteArray()
	init_px.resize(2)
	init_px.encode_half(0, 2.0)
	var exp_px := PackedByteArray()
	exp_px.resize(2)
	exp_px.encode_half(0, 0.5)
	_run_clear(RenderingDevice.DATA_FORMAT_R16_SFLOAT, "R16_SFLOAT", init_px, Color(0.5, 0.0, 0.0, 0.0), exp_px)


func _check_clear_r8g8b8a8_srgb() -> void:
	# Linear 0.2158605 encodes to sRGB byte 128; alpha stays linear (128).
	_run_clear(
		RenderingDevice.DATA_FORMAT_R8G8B8A8_SRGB,
		"R8G8B8A8_SRGB",
		PackedByteArray([10, 20, 30, 40]),
		Color(0.0, 1.0, 0.2158605, 128.0 / 255.0),
		PackedByteArray([0, 255, 128, 128])
	)


# 8. texture_update of 5x3 R8_UNORM and 5x3 R8G8_UNORM with 3 mips and 2 layers.
func _check_small_updates() -> void:
	if not _require_format(RenderingDevice.DATA_FORMAT_R8_UNORM, SAMPLE_UPLOAD, "R8_UNORM"):
		return
	if not _require_format(RenderingDevice.DATA_FORMAT_R8G8_UNORM, SAMPLE_UPLOAD, "R8G8_UNORM"):
		return
	if not _require_format(RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_OUT, "R8G8B8A8_UNORM"):
		return

	# 5x3 (15) + 2x1 (2) + 1x1 (1) = 18 texels per layer.
	# Read all 3 mips via compute because stock Godot's texture_get_data_async
	# computes (height >> mip) without max(1, ...), dropping mip 2 when height == 3.
	var texels_per_layer := 18
	var sampler := _nearest_sampler()
	var shader := _load_shader("res://read_array_mips.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))

	var r8_l0 := PackedByteArray()
	var r8_l1 := PackedByteArray()
	r8_l0.resize(texels_per_layer)
	r8_l1.resize(texels_per_layer)
	var r8_exp := PackedByteArray()
	r8_exp.resize(texels_per_layer * 2 * 4)
	for i in texels_per_layer:
		var v0 := (i * 11 + 3) & 255
		var v1 := (i * 13 + 101) & 255
		r8_l0[i] = v0
		r8_l1[i] = v1
		r8_exp[i * 4 + 0] = v0
		r8_exp[i * 4 + 1] = 0
		r8_exp[i * 4 + 2] = 0
		r8_exp[i * 4 + 3] = 255
		var o1 := (texels_per_layer + i) * 4
		r8_exp[o1 + 0] = v1
		r8_exp[o1 + 1] = 0
		r8_exp[o1 + 2] = 0
		r8_exp[o1 + 3] = 255

	var fmt_r8 := RDTextureFormat.new()
	fmt_r8.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt_r8.width = 5
	fmt_r8.height = 3
	fmt_r8.mipmaps = 3
	fmt_r8.array_layers = 2
	fmt_r8.format = RenderingDevice.DATA_FORMAT_R8_UNORM
	fmt_r8.usage_bits = SAMPLE_UPLOAD
	var tex_r8 := _keep(_rd.texture_create(fmt_r8, RDTextureView.new()))
	_rd.texture_update(tex_r8, 0, r8_l0)
	_rd.texture_update(tex_r8, 1, r8_l1)

	var dst_r8 := _tex_2d(texels_per_layer, 2, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_OUT)
	var uset_r8 := _keep(_rd.uniform_set_create([
		_uniform_sampler_tex(0, sampler, tex_r8),
		_uniform_image(1, dst_r8),
	], shader, 0))
	var cl_r8 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl_r8, pipe)
	_rd.compute_list_bind_uniform_set(cl_r8, uset_r8, 0)
	_rd.compute_list_dispatch(cl_r8, texels_per_layer, 2, 1)
	_rd.compute_list_end()
	_expect_bytes(dst_r8, r8_exp, 0, "r8")

	var rg8_l0 := PackedByteArray()
	var rg8_l1 := PackedByteArray()
	rg8_l0.resize(texels_per_layer * 2)
	rg8_l1.resize(texels_per_layer * 2)
	var rg8_exp := PackedByteArray()
	rg8_exp.resize(texels_per_layer * 2 * 4)
	for i in texels_per_layer:
		var r0 := (i * 7 + 5) & 255
		var g0 := (i * 9 + 50) & 255
		var r1 := (i * 5 + 120) & 255
		var g1 := (i * 3 + 200) & 255
		rg8_l0[i * 2 + 0] = r0
		rg8_l0[i * 2 + 1] = g0
		rg8_l1[i * 2 + 0] = r1
		rg8_l1[i * 2 + 1] = g1
		rg8_exp[i * 4 + 0] = r0
		rg8_exp[i * 4 + 1] = g0
		rg8_exp[i * 4 + 2] = 0
		rg8_exp[i * 4 + 3] = 255
		var o1 := (texels_per_layer + i) * 4
		rg8_exp[o1 + 0] = r1
		rg8_exp[o1 + 1] = g1
		rg8_exp[o1 + 2] = 0
		rg8_exp[o1 + 3] = 255

	var fmt_rg8 := RDTextureFormat.new()
	fmt_rg8.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt_rg8.width = 5
	fmt_rg8.height = 3
	fmt_rg8.mipmaps = 3
	fmt_rg8.array_layers = 2
	fmt_rg8.format = RenderingDevice.DATA_FORMAT_R8G8_UNORM
	fmt_rg8.usage_bits = SAMPLE_UPLOAD
	var tex_rg8 := _keep(_rd.texture_create(fmt_rg8, RDTextureView.new()))
	_rd.texture_update(tex_rg8, 0, rg8_l0)
	_rd.texture_update(tex_rg8, 1, rg8_l1)

	var dst_rg8 := _tex_2d(texels_per_layer, 2, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_OUT)
	var uset_rg8 := _keep(_rd.uniform_set_create([
		_uniform_sampler_tex(0, sampler, tex_rg8),
		_uniform_image(1, dst_rg8),
	], shader, 0))
	var cl_rg8 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl_rg8, pipe)
	_rd.compute_list_bind_uniform_set(cl_rg8, uset_rg8, 0)
	_rd.compute_list_dispatch(cl_rg8, texels_per_layer, 2, 1)
	_rd.compute_list_end()
	_expect_bytes(dst_rg8, rg8_exp, 0, "rg8")


# 9. buffer_update, buffer_copy, and buffer_clear on a 32-byte storage buffer.
func _check_buffer_ranges() -> void:
	var src_init := PackedByteArray()
	var dst_init := PackedByteArray()
	src_init.resize(32)
	dst_init.resize(32)
	for i in 32:
		src_init[i] = 0x50 + i
		dst_init[i] = 0x10 + i

	var src_buf := _keep(_rd.storage_buffer_create(32, src_init))
	var dst_buf := _keep(_rd.storage_buffer_create(32, dst_init))
	var patch := PackedByteArray([0xaa, 0xbb, 0xcc, 0xdd])
	_rd.buffer_update(dst_buf, 4, 4, patch)
	_rd.buffer_copy(src_buf, dst_buf, 4, 12, 8)
	_rd.buffer_clear(dst_buf, 8, 8)

	var expected := dst_init.duplicate()
	# After update at 4..7:
	for i in 4:
		expected[4 + i] = patch[i]
	# After copy src[4..11] -> dst[12..19]:
	for i in 8:
		expected[12 + i] = src_init[4 + i]
	# After clear 8..15:
	for i in 8:
		expected[8 + i] = 0

	_expect_buffer_bytes(dst_buf, expected)


# 10. Two compute shaders sharing uniform set 3 (storage buffer), one without push constants
#     and one with push constants; one uniform set created from the first is bound for both.
func _check_set3_push_constants() -> void:
	var init := PackedByteArray()
	init.resize(8)
	init.fill(0)
	var buf := _keep(_rd.storage_buffer_create(8, init))

	var shader_no_pc := _load_shader("res://set3_no_pc.glsl")
	var shader_with_pc := _load_shader("res://set3_with_pc.glsl")
	var pipe_no_pc := _keep(_rd.compute_pipeline_create(shader_no_pc))
	var pipe_with_pc := _keep(_rd.compute_pipeline_create(shader_with_pc))

	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, buf)], shader_no_pc, 3))

	var pc := PackedByteArray()
	pc.resize(16)
	pc.encode_u32(0, 0x55667788)
	pc.encode_u32(4, 0)
	pc.encode_u32(8, 0)
	pc.encode_u32(12, 0)

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe_no_pc)
	_rd.compute_list_bind_uniform_set(cl, uset, 3)
	_rd.compute_list_dispatch(cl, 1, 1, 1)

	_rd.compute_list_bind_compute_pipeline(cl, pipe_with_pc)
	_rd.compute_list_bind_uniform_set(cl, uset, 3)
	_rd.compute_list_set_push_constant(cl, pc, pc.size())
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	var expected := PackedByteArray()
	expected.resize(8)
	expected.encode_u32(0, 0x11223344)
	expected.encode_u32(4, 0x55667788)
	_expect_buffer_bytes(buf, expected)
