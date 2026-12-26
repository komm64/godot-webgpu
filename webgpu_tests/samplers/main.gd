extends Node
## RenderingDevice sampler state and texture sampling checks.
## Exercises filtering, repeat modes, border colours, mipmaps, LOD clamp/bias,
## anisotropy, depth compare, offsets and gather, cube/array textures, separate
## samplers, integer sampling, and unnormalized coordinates against expected
## values computed in GDScript from the Vulkan specification.

const SAMPLE_USAGE := (
	RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const COLOR_ATT := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const DEPTH_SAMPLED := (
	RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
)

# Tolerance for nearest UNORM/float conversions (Vulkan allows <= 1.5 ULP).
const EXACT_TOL := 1e-5
# Tolerance for linear filtering (8-bit quantized filter weights: 1/255 of [0, 1]).
const LINEAR_TOL := 1.0 / 255.0

const COMPARE_OPS: Array[Dictionary] = [
	{"name": "NEVER", "op": RenderingDevice.COMPARE_OP_NEVER},
	{"name": "LESS", "op": RenderingDevice.COMPARE_OP_LESS},
	{"name": "EQUAL", "op": RenderingDevice.COMPARE_OP_EQUAL},
	{"name": "LESS_OR_EQUAL", "op": RenderingDevice.COMPARE_OP_LESS_OR_EQUAL},
	{"name": "GREATER", "op": RenderingDevice.COMPARE_OP_GREATER},
	{"name": "NOT_EQUAL", "op": RenderingDevice.COMPARE_OP_NOT_EQUAL},
	{"name": "GREATER_OR_EQUAL", "op": RenderingDevice.COMPARE_OP_GREATER_OR_EQUAL},
	{"name": "ALWAYS", "op": RenderingDevice.COMPARE_OP_ALWAYS},
]

const FLOAT_BORDERS: Array[Dictionary] = [
	{"name": "FLOAT_TRANSPARENT_BLACK", "bc": RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK},
	{"name": "FLOAT_OPAQUE_BLACK", "bc": RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK},
	{"name": "FLOAT_OPAQUE_WHITE", "bc": RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_WHITE},
]

const INT_BORDERS: Array[Dictionary] = [
	{"name": "INT_TRANSPARENT_BLACK", "bc": RenderingDevice.SAMPLER_BORDER_COLOR_INT_TRANSPARENT_BLACK},
	{"name": "INT_OPAQUE_BLACK", "bc": RenderingDevice.SAMPLER_BORDER_COLOR_INT_OPAQUE_BLACK},
	{"name": "INT_OPAQUE_WHITE", "bc": RenderingDevice.SAMPLER_BORDER_COLOR_INT_OPAQUE_WHITE},
]

var _rd: RenderingDevice
var _resources: Array[RID] = []
var _failed_checks: Array[String] = []
var _current_name := ""
var _current_errors: Array[String] = []
var _current_skip := ""
var _pending := 0
var _expected_count := 0
var _check_done := false


func _ready() -> void:
	if RenderingServer.get_rendering_device() == null:
		print("Sampler check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "filter", "fn": _check_filter},
		{"name": "repeat_modes", "fn": _check_repeat_modes},
		{"name": "repeat_border_and_mirror_clamp", "fn": _check_repeat_border_and_mirror_clamp},
		{"name": "mipmaps", "fn": _check_mipmaps},
		{"name": "lod_bias", "fn": _check_lod_bias},
		{"name": "shader_bias", "fn": _check_shader_bias},
		{"name": "anisotropy", "fn": _check_anisotropy},
		{"name": "compare", "fn": _check_compare},
		{"name": "offsets_and_gather", "fn": _check_offsets_and_gather},
		{"name": "cube_and_array", "fn": _check_cube_and_array},
		{"name": "separate_samplers", "fn": _check_separate_samplers},
		{"name": "integer_textures", "fn": _check_integer_textures},
		{"name": "unnormalized", "fn": _check_unnormalized},
	]

	for check in checks:
		_current_name = check["name"]
		_current_errors = []
		_current_skip = ""
		_pending = 0
		_expected_count = 0
		_check_done = false
		RenderingServer.call_on_render_thread(_run_check.bind(check["fn"]))
		while not _check_done:
			await RenderingServer.frame_post_draw
		RenderingServer.call_on_render_thread(_release_resources)
		await RenderingServer.frame_post_draw

	if _failed_checks.is_empty():
		print("Sampler check: passed")
	else:
		print("Sampler check: FAILED (%s)" % ", ".join(_failed_checks))

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func _run_check(fn: Callable) -> void:
	_rd = RenderingServer.get_rendering_device()
	fn.call()
	if _current_skip.is_empty() and _expected_count == 0 and _current_errors.is_empty():
		_record_case_error("setup", "no readback queued", "at least one readback")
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
		_record_case_error("resource", "invalid RID", "valid RID")
	return rid


func _record_case_error(case_name: String, got_text: String, expected_text: String) -> void:
	_current_errors.append("%s: got %s expected %s" % [case_name, got_text, expected_text])


func _finish_check() -> void:
	if not _current_skip.is_empty():
		print("skipped: %s: %s" % [_current_name, _current_skip])
	elif _current_errors.is_empty():
		print("ok: ", _current_name)
	else:
		for err_line in _current_errors:
			print("FAILED: %s: %s" % [_current_name, err_line])
		_failed_checks.append(_current_name)
	_check_done = true


func _load_shader(path: String) -> RID:
	var file := load(path) as RDShaderFile
	if file == null:
		_record_case_error("shader", "missing " + path, "imported RDShaderFile")
		return RID()
	var spirv := file.get_spirv()
	if spirv == null:
		_record_case_error("shader", "null SPIR-V for " + path, "compiled SPIR-V")
		return RID()
	return _keep(_rd.shader_create_from_spirv(spirv))


func _pick_float_rt_format() -> RenderingDevice.DataFormat:
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT):
		return RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, COLOR_ATT):
		return RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
	return RenderingDevice.DATA_FORMAT_MAX


func _pick_depth_format() -> RenderingDevice.DataFormat:
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_SAMPLED):
		return RenderingDevice.DATA_FORMAT_D32_SFLOAT
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT, DEPTH_SAMPLED):
		return RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_D16_UNORM, DEPTH_SAMPLED):
		return RenderingDevice.DATA_FORMAT_D16_UNORM
	return RenderingDevice.DATA_FORMAT_MAX


func _has_stencil(fmt_id: RenderingDevice.DataFormat) -> bool:
	return fmt_id == RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT or fmt_id == RenderingDevice.DATA_FORMAT_D24_UNORM_S8_UINT


func _u_sampler_tex(binding: int, sampler: RID, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
	u.binding = binding
	u.add_id(sampler)
	u.add_id(tex)
	return u


func _u_tex(binding: int, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_TEXTURE
	u.binding = binding
	u.add_id(tex)
	return u


func _u_sampler(binding: int, samplers: Array[RID]) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER
	u.binding = binding
	for s in samplers:
		u.add_id(s)
	return u


func _u_storage(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _pack_vec4_array(items: Array[Vector4]) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(items.size() * 16)
	for i in items.size():
		var v := items[i]
		out.encode_float(i * 16 + 0, v.x)
		out.encode_float(i * 16 + 4, v.y)
		out.encode_float(i * 16 + 8, v.z)
		out.encode_float(i * 16 + 12, v.w)
	return out


func _pack_ivec4(a: int, b: int = 0, c: int = 0, d: int = 0) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_s32(0, a)
	out.encode_s32(4, b)
	out.encode_s32(8, c)
	out.encode_s32(12, d)
	return out


func _pack_vec4(v: Vector4) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_float(0, v.x)
	out.encode_float(4, v.y)
	out.encode_float(8, v.z)
	out.encode_float(12, v.w)
	return out


func _pack_frag_bias_pc(scale: Vector2, offset: Vector2, bias: float, use_bias: int, inv_size: float) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(32)
	out.encode_float(0, scale.x)
	out.encode_float(4, scale.y)
	out.encode_float(8, offset.x)
	out.encode_float(12, offset.y)
	out.encode_float(16, bias)
	out.encode_s32(20, use_bias)
	out.encode_float(24, inv_size)
	out.encode_s32(28, 0)
	return out


func _pack_depth_rect_pc(x0: float, y0: float, x1: float, y1: float, depth: float) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(32)
	out.encode_float(0, x0)
	out.encode_float(4, y0)
	out.encode_float(8, x1)
	out.encode_float(12, y1)
	out.encode_float(16, depth)
	out.encode_float(20, 0.0)
	out.encode_float(24, 0.0)
	out.encode_float(28, 0.0)
	return out


func _queue_buf_readback(buf: RID, handler: Callable) -> void:
	if not buf.is_valid():
		_record_case_error("readback", "invalid buffer", "valid buffer")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.buffer_get_data_async(buf, _on_readback.bind(handler))
	if err != OK:
		_pending -= 1
		_record_case_error("readback", "error %d" % err, "OK")


func _queue_tex_readback(tex: RID, handler: Callable) -> void:
	if not tex.is_valid():
		_record_case_error("readback", "invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, 0, _on_readback.bind(handler))
	if err != OK:
		_pending -= 1
		_record_case_error("readback", "error %d" % err, "OK")


func _on_readback(actual: PackedByteArray, handler: Callable) -> void:
	handler.call(actual)
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _decode_vec4(data: PackedByteArray, idx: int) -> Vector4:
	var off := idx * 16
	return Vector4(
		data.decode_float(off + 0),
		data.decode_float(off + 4),
		data.decode_float(off + 8),
		data.decode_float(off + 12)
	)


func _decode_float_pixel(data: PackedByteArray, fmt_id: RenderingDevice.DataFormat, w: int, px: int, py: int) -> Vector4:
	var idx := py * w + px
	if fmt_id == RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT:
		var off := idx * 8
		return Vector4(
			data.decode_half(off + 0),
			data.decode_half(off + 2),
			data.decode_half(off + 4),
			data.decode_half(off + 6)
		)
	return _decode_vec4(data, idx)


func _fmt_v4(v: Vector4) -> String:
	return "(%.6f, %.6f, %.6f, %.6f)" % [v.x, v.y, v.z, v.w]


func _v4_close(got: Vector4, want: Vector4, tol: float) -> bool:
	if is_nan(got.x) or is_nan(got.y) or is_nan(got.z) or is_nan(got.w):
		return false
	return (
		absf(got.x - want.x) <= tol
		and absf(got.y - want.y) <= tol
		and absf(got.z - want.z) <= tol
		and absf(got.w - want.w) <= tol
	)


func _make_color_pipe(shader: RID, fb_fmt: int) -> RID:
	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var bs := RDPipelineColorBlendState.new()
	bs.attachments.append(RDPipelineColorBlendStateAttachment.new())
	return _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), bs
	))


func _make_depth_pipe(shader: RID, fb_fmt: int) -> RID:
	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var ds := RDPipelineDepthStencilState.new()
	ds.enable_depth_test = true
	ds.enable_depth_write = true
	ds.depth_compare_operator = RenderingDevice.COMPARE_OP_ALWAYS
	return _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), ds, RDPipelineColorBlendState.new()
	))


func _make_rt_2d(w: int, h: int, fmt_id: RenderingDevice.DataFormat) -> RID:
	var tf := RDTextureFormat.new()
	tf.width = w
	tf.height = h
	tf.format = fmt_id
	tf.usage_bits = COLOR_ATT
	return _keep(_rd.texture_create(tf, RDTextureView.new(), []))


func _make_solid_rgba8(w: int, h: int, r: int, g: int, b: int, a: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(w * h * 4)
	for i in w * h:
		out[i * 4 + 0] = r
		out[i * 4 + 1] = g
		out[i * 4 + 2] = b
		out[i * 4 + 3] = a
	return out


func _make_mip_solid_tex(level_rgba: Array[Vector4i], base_size: int = 16) -> RID:
	var all_bytes := PackedByteArray()
	var sz := base_size
	for lvl in level_rgba.size():
		var c := level_rgba[lvl]
		all_bytes.append_array(_make_solid_rgba8(sz, sz, c.x, c.y, c.z, c.w))
		sz = maxi(1, sz >> 1)
	var tf := RDTextureFormat.new()
	tf.width = base_size
	tf.height = base_size
	tf.mipmaps = level_rgba.size()
	tf.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf.usage_bits = SAMPLE_USAGE
	return _keep(_rd.texture_create(tf, RDTextureView.new(), [all_bytes]))


func _rgba8_to_v4(c: Vector4i) -> Vector4:
	return Vector4(c.x / 255.0, c.y / 255.0, c.z / 255.0, c.w / 255.0)


func _dispatch_req_sample(
	shader: RID,
	pipe: RID,
	sampler: RID,
	tex: RID,
	reqs: Array[Vector4],
	out_elem_bytes: int,
	handler: Callable
) -> void:
	var req_bytes := _pack_vec4_array(reqs)
	var req_buf := _keep(_rd.storage_buffer_create(req_bytes.size(), req_bytes))
	var out_buf := _keep(_rd.storage_buffer_create(reqs.size() * out_elem_bytes))
	var uset := _keep(_rd.uniform_set_create([
		_u_sampler_tex(0, sampler, tex),
		_u_storage(1, req_buf),
		_u_storage(2, out_buf),
	], shader, 0))
	var pc := _pack_ivec4(reqs.size())
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_set_push_constant(cl, pc, pc.size())
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()
	_queue_buf_readback(out_buf, handler)


# ---------------------------------------------------------------------------
# Vulkan specification evaluators
# ---------------------------------------------------------------------------

func _eval_srgb_to_linear(c: float) -> float:
	if c <= 0.04045:
		return c / 12.92
	return pow((c + 0.055) / 1.055, 2.4)


func _eval_wrap(i: int, n: int, mode: RenderingDevice.SamplerRepeatMode) -> int:
	match mode:
		RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT:
			var r := i % n
			return r + n if r < 0 else r
		RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT:
			var period := 2 * n
			var m := i % period
			if m < 0:
				m += period
			return m if m < n else period - 1 - m
		RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE:
			return clampi(i, 0, n - 1)
		RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER:
			if i < 0 or i >= n:
				return -1
			return i
		RenderingDevice.SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE:
			var mirrored := i if i >= 0 else -(1 + i)
			return clampi(mirrored, 0, n - 1)
	return clampi(i, 0, n - 1)


func _eval_border_float(bc: RenderingDevice.SamplerBorderColor) -> Vector4:
	match bc:
		RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK:
			return Vector4(0.0, 0.0, 0.0, 0.0)
		RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK:
			return Vector4(0.0, 0.0, 0.0, 1.0)
		RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_WHITE:
			return Vector4(1.0, 1.0, 1.0, 1.0)
	return Vector4.ZERO


func _eval_border_int(bc: RenderingDevice.SamplerBorderColor) -> Array[int]:
	match bc:
		RenderingDevice.SAMPLER_BORDER_COLOR_INT_TRANSPARENT_BLACK:
			return [0, 0, 0, 0]
		RenderingDevice.SAMPLER_BORDER_COLOR_INT_OPAQUE_BLACK:
			return [0, 0, 0, 1]
		RenderingDevice.SAMPLER_BORDER_COLOR_INT_OPAQUE_WHITE:
			return [1, 1, 1, 1]
	return [0, 0, 0, 0]


func _fetch_rgba8_grid(
	bytes: PackedByteArray,
	w: int,
	h: int,
	ix: int,
	iy: int,
	wrap_u: RenderingDevice.SamplerRepeatMode,
	wrap_v: RenderingDevice.SamplerRepeatMode,
	bc: RenderingDevice.SamplerBorderColor,
	is_srgb: bool
) -> Vector4:
	var wx := _eval_wrap(ix, w, wrap_u)
	var wy := _eval_wrap(iy, h, wrap_v)
	if wx < 0 or wy < 0:
		return _eval_border_float(bc)
	var off := (wy * w + wx) * 4
	var r := bytes[off + 0] / 255.0
	var g := bytes[off + 1] / 255.0
	var b := bytes[off + 2] / 255.0
	var a := bytes[off + 3] / 255.0
	if is_srgb:
		return Vector4(_eval_srgb_to_linear(r), _eval_srgb_to_linear(g), _eval_srgb_to_linear(b), a)
	return Vector4(r, g, b, a)


func _eval_sample_2d(
	bytes: PackedByteArray,
	w: int,
	h: int,
	u: float,
	v: float,
	is_linear: bool,
	wrap_u: RenderingDevice.SamplerRepeatMode = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
	wrap_v: RenderingDevice.SamplerRepeatMode = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
	bc: RenderingDevice.SamplerBorderColor = RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
	is_srgb: bool = false,
	unnormalized: bool = false
) -> Vector4:
	var s := u if unnormalized else u * float(w)
	var t := v if unnormalized else v * float(h)
	if not is_linear:
		var ix := int(floor(s))
		var iy := int(floor(t))
		return _fetch_rgba8_grid(bytes, w, h, ix, iy, wrap_u, wrap_v, bc, is_srgb)
	var u_shift := s - 0.5
	var v_shift := t - 0.5
	var i0 := int(floor(u_shift))
	var j0 := int(floor(v_shift))
	var ax := u_shift - float(i0)
	var ay := v_shift - float(j0)
	var c00 := _fetch_rgba8_grid(bytes, w, h, i0, j0, wrap_u, wrap_v, bc, is_srgb)
	var c10 := _fetch_rgba8_grid(bytes, w, h, i0 + 1, j0, wrap_u, wrap_v, bc, is_srgb)
	var c01 := _fetch_rgba8_grid(bytes, w, h, i0, j0 + 1, wrap_u, wrap_v, bc, is_srgb)
	var c11 := _fetch_rgba8_grid(bytes, w, h, i0 + 1, j0 + 1, wrap_u, wrap_v, bc, is_srgb)
	var row0 := c00 * (1.0 - ax) + c10 * ax
	var row1 := c01 * (1.0 - ax) + c11 * ax
	return row0 * (1.0 - ay) + row1 * ay


func _fetch_3d_grid(
	bytes: PackedByteArray,
	w: int,
	h: int,
	d: int,
	ix: int,
	iy: int,
	iz: int,
	wrap_u: RenderingDevice.SamplerRepeatMode,
	wrap_v: RenderingDevice.SamplerRepeatMode,
	wrap_w: RenderingDevice.SamplerRepeatMode
) -> Vector4:
	var wx := _eval_wrap(ix, w, wrap_u)
	var wy := _eval_wrap(iy, h, wrap_v)
	var wz := _eval_wrap(iz, d, wrap_w)
	var off := ((wz * h + wy) * w + wx) * 4
	return Vector4(
		bytes[off + 0] / 255.0,
		bytes[off + 1] / 255.0,
		bytes[off + 2] / 255.0,
		bytes[off + 3] / 255.0
	)


func _eval_sample_3d(
	bytes: PackedByteArray,
	w: int,
	h: int,
	d: int,
	u: float,
	v: float,
	wc: float,
	is_linear: bool,
	wrap_u: RenderingDevice.SamplerRepeatMode,
	wrap_v: RenderingDevice.SamplerRepeatMode,
	wrap_w: RenderingDevice.SamplerRepeatMode
) -> Vector4:
	var s := u * float(w)
	var t := v * float(h)
	var r := wc * float(d)
	if not is_linear:
		return _fetch_3d_grid(bytes, w, h, d, int(floor(s)), int(floor(t)), int(floor(r)), wrap_u, wrap_v, wrap_w)
	var i0 := int(floor(s - 0.5))
	var j0 := int(floor(t - 0.5))
	var k0 := int(floor(r - 0.5))
	var ax := (s - 0.5) - float(i0)
	var ay := (t - 0.5) - float(j0)
	var az := (r - 0.5) - float(k0)
	var accum := Vector4.ZERO
	for dz in 2:
		var wz_f := az if dz == 1 else (1.0 - az)
		for dy in 2:
			var wy_f := ay if dy == 1 else (1.0 - ay)
			for dx in 2:
				var wx_f := ax if dx == 1 else (1.0 - ax)
				accum += _fetch_3d_grid(bytes, w, h, d, i0 + dx, j0 + dy, k0 + dz, wrap_u, wrap_v, wrap_w) * (wx_f * wy_f * wz_f)
	return accum


func _eval_mip_color(
	level_rgba: Array[Vector4i],
	raw_lod: float,
	min_lod: float,
	max_lod: float,
	mip_linear: bool
) -> Vector4:
	var q := level_rgba.size() - 1
	var clamped := clampf(raw_lod, min_lod, max_lod)
	var d := clampf(clamped, 0.0, float(q))
	if not mip_linear:
		var lvl := clampi(int(ceil(d + 0.5)) - 1, 0, q)
		return _rgba8_to_v4(level_rgba[lvl])
	var lo := int(floor(d))
	var hi := mini(lo + 1, q)
	var frac := d - float(lo)
	return _rgba8_to_v4(level_rgba[lo]) * (1.0 - frac) + _rgba8_to_v4(level_rgba[hi]) * frac


func _eval_aniso_lod(dx: float, dy: float, use_aniso: bool, max_aniso: float) -> float:
	var p_max := maxf(absf(dx), absf(dy))
	var p_min := minf(absf(dx), absf(dy))
	if not use_aniso or p_min <= 0.0:
		return log(p_max) / log(2.0)
	var n := minf(ceil(p_max / p_min), max_aniso)
	return log(p_max / n) / log(2.0)


func _eval_compare(op: RenderingDevice.CompareOperator, d_ref: float, d_tex: float) -> float:
	var pass_cmp := false
	match op:
		RenderingDevice.COMPARE_OP_NEVER:
			pass_cmp = false
		RenderingDevice.COMPARE_OP_LESS:
			pass_cmp = d_ref < d_tex
		RenderingDevice.COMPARE_OP_EQUAL:
			pass_cmp = d_ref == d_tex
		RenderingDevice.COMPARE_OP_LESS_OR_EQUAL:
			pass_cmp = d_ref <= d_tex
		RenderingDevice.COMPARE_OP_GREATER:
			pass_cmp = d_ref > d_tex
		RenderingDevice.COMPARE_OP_NOT_EQUAL:
			pass_cmp = d_ref != d_tex
		RenderingDevice.COMPARE_OP_GREATER_OR_EQUAL:
			pass_cmp = d_ref >= d_tex
		RenderingDevice.COMPARE_OP_ALWAYS:
			pass_cmp = true
	return 1.0 if pass_cmp else 0.0


func _eval_gather_2d(
	bytes: PackedByteArray,
	w: int,
	h: int,
	u: float,
	v: float,
	ox: int,
	oy: int,
	comp: int,
	wrap_u: RenderingDevice.SamplerRepeatMode,
	wrap_v: RenderingDevice.SamplerRepeatMode
) -> Vector4:
	var i0 := int(floor(u * float(w) - 0.5)) + ox
	var j0 := int(floor(v * float(h) - 0.5)) + oy
	var bc := RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK
	# Vulkan/GLSL gather order: x=(i0,j1), y=(i1,j1), z=(i1,j0), w=(i0,j0).
	var t_x := _fetch_rgba8_grid(bytes, w, h, i0, j0 + 1, wrap_u, wrap_v, bc, false)
	var t_y := _fetch_rgba8_grid(bytes, w, h, i0 + 1, j0 + 1, wrap_u, wrap_v, bc, false)
	var t_z := _fetch_rgba8_grid(bytes, w, h, i0 + 1, j0, wrap_u, wrap_v, bc, false)
	var t_w := _fetch_rgba8_grid(bytes, w, h, i0, j0, wrap_u, wrap_v, bc, false)
	return Vector4(t_x[comp], t_y[comp], t_z[comp], t_w[comp])


func _eval_cube_face_uv(dir: Vector3) -> Dictionary:
	var ax := absf(dir.x)
	var ay := absf(dir.y)
	var az := absf(dir.z)
	var face := 0
	var sc := 0.0
	var tc := 0.0
	var ma := 1.0
	if ax >= ay and ax >= az:
		ma = ax
		if dir.x >= 0.0:
			face = 0 # +X
			sc = -dir.z
			tc = -dir.y
		else:
			face = 1 # -X
			sc = dir.z
			tc = -dir.y
	elif ay >= ax and ay >= az:
		ma = ay
		if dir.y >= 0.0:
			face = 2 # +Y
			sc = dir.x
			tc = dir.z
		else:
			face = 3 # -Y
			sc = dir.x
			tc = -dir.z
	else:
		ma = az
		if dir.z >= 0.0:
			face = 4 # +Z
			sc = dir.x
			tc = -dir.y
		else:
			face = 5 # -Z
			sc = -dir.x
			tc = -dir.y
	return {
		"face": face,
		"u": 0.5 * (sc / ma + 1.0),
		"v": 0.5 * (tc / ma + 1.0),
	}


func _eval_array_layer(layer_f: float, layer_count: int) -> int:
	return clampi(int(round(layer_f)), 0, layer_count - 1)


# ---------------------------------------------------------------------------
# 1. filter: mag/min nearest and linear separately, plus sRGB linear filtering.
# ---------------------------------------------------------------------------

func _make_pattern_rgba8(w: int, h: int, seed_mul: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(w * h * 4)
	for y in h:
		for x in w:
			var off := (y * w + x) * 4
			out[off + 0] = ((x * 52 + y * 20 + seed_mul * 16) % 240) + 8
			out[off + 1] = ((232 - x * 28 + y * 44 + seed_mul * 12) % 240) + 8
			out[off + 2] = ((x * 36 + (h - 1 - y) * 48 + seed_mul * 24) % 240) + 8
			out[off + 3] = ((64 + x * 24 + y * 20 + seed_mul * 8) % 240) + 8
	return out


func _check_filter() -> void:
	var shader := _load_shader("res://sample_2d_lod.glsl")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader))

	# 2-mip 8x8 UNORM texture: mip 0 is 8x8 (sampled at lod=0 -> magFilter),
	# mip 1 is 4x4 (sampled at lod=1 -> minFilter).
	var mip0 := _make_pattern_rgba8(8, 8, 1)
	var mip1 := _make_pattern_rgba8(4, 4, 5)
	var combined := PackedByteArray()
	combined.append_array(mip0)
	combined.append_array(mip1)

	var tf := RDTextureFormat.new()
	tf.width = 8
	tf.height = 8
	tf.mipmaps = 2
	tf.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf.usage_bits = SAMPLE_USAGE
	var tex := _keep(_rd.texture_create(tf, RDTextureView.new(), [combined]))

	# Exact 1/4 and 3/4 weights between texel centres (away from 0.5 nearest tie).
	# Mip 0 (8x8): around (2, 3) -> u = (2.5 + ax)/8, v = (3.5 + ay)/8.
	# Mip 1 (4x4): around (1, 1) -> u = (1.5 + ax)/4, v = (1.5 + ay)/4.
	var weights: Array[Vector2] = [
		Vector2(0.25, 0.25),
		Vector2(0.75, 0.25),
		Vector2(0.25, 0.75),
		Vector2(0.75, 0.75),
	]
	var reqs: Array[Vector4] = []
	var labels: Array[String] = []
	for wv in weights:
		reqs.append(Vector4((2.5 + wv.x) / 8.0, (3.5 + wv.y) / 8.0, 0.0, 0.0))
		labels.append("mag_w(%.2f,%.2f)" % [wv.x, wv.y])
	for wv in weights:
		reqs.append(Vector4((1.5 + wv.x) / 4.0, (1.5 + wv.y) / 4.0, 1.0, 0.0))
		labels.append("min_w(%.2f,%.2f)" % [wv.x, wv.y])

	var combos: Array[Dictionary] = [
		{"name": "magN_minN", "mag": false, "min": false},
		{"name": "magL_minN", "mag": true, "min": false},
		{"name": "magN_minL", "mag": false, "min": true},
		{"name": "magL_minL", "mag": true, "min": true},
	]

	for combo in combos:
		var st := RDSamplerState.new()
		st.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR if combo["mag"] else RenderingDevice.SAMPLER_FILTER_NEAREST
		st.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR if combo["min"] else RenderingDevice.SAMPLER_FILTER_NEAREST
		st.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
		st.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
		st.min_lod = 0.0
		st.max_lod = 4.0
		var samp := _keep(_rd.sampler_create(st))

		var expected: Array[Vector4] = []
		var tols: Array[float] = []
		for i in reqs.size():
			var r := reqs[i]
			var is_min := r.z > 0.0
			var use_lin: bool = combo["min"] if is_min else combo["mag"]
			if is_min:
				expected.append(_eval_sample_2d(mip1, 4, 4, r.x, r.y, use_lin))
			else:
				expected.append(_eval_sample_2d(mip0, 8, 8, r.x, r.y, use_lin))
			tols.append(LINEAR_TOL if use_lin else EXACT_TOL)

		var cname: String = combo["name"]
		_dispatch_req_sample(shader, pipe, samp, tex, reqs, 16, func(actual: PackedByteArray) -> void:
			for i in reqs.size():
				var got := _decode_vec4(actual, i)
				if not _v4_close(got, expected[i], tols[i]):
					_record_case_error("%s_%s" % [cname, labels[i]], _fmt_v4(got), _fmt_v4(expected[i]))
		)

	# sRGB linear filtering: decoding must occur before filtering, alpha stays linear.
	var srgb_bytes := PackedByteArray()
	srgb_bytes.resize(4 * 4 * 4)
	for y in 4:
		for x in 4:
			var off := (y * 4 + x) * 4
			var checker := (x + y) & 1
			srgb_bytes[off + 0] = 0 if checker == 0 else 255
			srgb_bytes[off + 1] = 255 if checker == 0 else 0
			srgb_bytes[off + 2] = 64 if (x & 1) == 0 else 224
			srgb_bytes[off + 3] = 48 if (y & 1) == 0 else 208
	var tf_srgb := RDTextureFormat.new()
	tf_srgb.width = 4
	tf_srgb.height = 4
	tf_srgb.mipmaps = 1
	tf_srgb.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_SRGB
	tf_srgb.usage_bits = SAMPLE_USAGE
	var tex_srgb := _keep(_rd.texture_create(tf_srgb, RDTextureView.new(), [srgb_bytes]))

	var st_lin := RDSamplerState.new()
	st_lin.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_lin.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_lin.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_lin.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st_lin.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	var samp_lin := _keep(_rd.sampler_create(st_lin))

	var srgb_reqs: Array[Vector4] = [
		Vector4(1.0 / 4.0, 1.0 / 4.0, 0.0, 0.0),   # (0.5, 0.5) midpoint of (0,0)-(1,1)
		Vector4(1.75 / 4.0, 1.5 / 4.0, 0.0, 0.0),  # (0.25, 0.0) between (1,1) and (2,1)
		Vector4(1.75 / 4.0, 2.25 / 4.0, 0.0, 0.0), # (0.25, 0.75) in (1,1)-(2,2)
		Vector4(2.25 / 4.0, 1.75 / 4.0, 0.0, 0.0), # (0.75, 0.25) in (1,1)-(2,2)
	]
	var srgb_exp: Array[Vector4] = []
	for r in srgb_reqs:
		srgb_exp.append(_eval_sample_2d(
			srgb_bytes, 4, 4, r.x, r.y, true,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
			true
		))
	_dispatch_req_sample(shader, pipe, samp_lin, tex_srgb, srgb_reqs, 16, func(actual: PackedByteArray) -> void:
		for i in srgb_reqs.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, srgb_exp[i], LINEAR_TOL):
				_record_case_error("srgb_linear_%d" % i, _fmt_v4(got), _fmt_v4(srgb_exp[i]))
	)


# ---------------------------------------------------------------------------
# 2. repeat_modes: REPEAT, MIRRORED_REPEAT, CLAMP_TO_EDGE on a 3D texture,
#    different per axis, coordinates < 0 and > 1.
# ---------------------------------------------------------------------------

func _check_repeat_modes() -> void:
	var shader := _load_shader("res://sample_3d_lod.glsl")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader))

	# 4x4x4 3D texture where every texel (x, y, z) has a unique RGBA8 value.
	var vol := PackedByteArray()
	vol.resize(4 * 4 * 4 * 4)
	for z in 4:
		for y in 4:
			for x in 4:
				var off := ((z * 4 + y) * 4 + x) * 4
				vol[off + 0] = x * 64 + 32
				vol[off + 1] = y * 64 + 32
				vol[off + 2] = z * 64 + 32
				vol[off + 3] = (x + y * 4 + z * 16) * 4

	var tf := RDTextureFormat.new()
	tf.width = 4
	tf.height = 4
	tf.depth = 4
	tf.texture_type = RenderingDevice.TEXTURE_TYPE_3D
	tf.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf.usage_bits = SAMPLE_USAGE
	var tex := _keep(_rd.texture_create(tf, RDTextureView.new(), [vol]))

	var modes: Array[Dictionary] = [
		{
			"name": "R_MR_CE",
			"u": RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT,
			"v": RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT,
			"w": RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
		},
		{
			"name": "MR_CE_R",
			"u": RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT,
			"v": RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			"w": RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT,
		},
		{
			"name": "CE_R_MR",
			"u": RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			"v": RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT,
			"w": RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT,
		},
	]

	# Exact texel-centre coordinates (k + 0.125/0.375/0.625/0.875) across < 0 and > 1.
	var nearest_reqs: Array[Vector4] = [
		Vector4(-1.375, -0.625, -0.125, 0.0),
		Vector4(-0.875, -1.125, 1.375, 0.0),
		Vector4(-0.125, 1.125, 2.625, 0.0),
		Vector4(1.125, 1.625, -0.875, 0.0),
		Vector4(2.375, -0.375, 1.875, 0.0),
		Vector4(0.375, 2.875, -1.625, 0.0),
	]

	# Seam-crossing coordinates for linear filtering (exact 0.5/0.25 weights at seams 0 and 1).
	var linear_reqs: Array[Vector4] = [
		Vector4(0.0, 1.0, 0.0, 0.0),
		Vector4(1.0, 0.0, 1.0, 0.0),
		Vector4(-0.25, 1.25, -0.5, 0.0),
		Vector4(1.5, -0.25, 1.25, 0.0),
	]

	for m in modes:
		var st_n := RDSamplerState.new()
		st_n.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_n.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_n.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_n.repeat_u = m["u"]
		st_n.repeat_v = m["v"]
		st_n.repeat_w = m["w"]
		var samp_n := _keep(_rd.sampler_create(st_n))

		var exp_n: Array[Vector4] = []
		for r in nearest_reqs:
			exp_n.append(_eval_sample_3d(vol, 4, 4, 4, r.x, r.y, r.z, false, m["u"], m["v"], m["w"]))
		var mname: String = m["name"]
		_dispatch_req_sample(shader, pipe, samp_n, tex, nearest_reqs, 16, func(actual: PackedByteArray) -> void:
			for i in nearest_reqs.size():
				var got := _decode_vec4(actual, i)
				if not _v4_close(got, exp_n[i], EXACT_TOL):
					_record_case_error("%s_nearest_%d" % [mname, i], _fmt_v4(got), _fmt_v4(exp_n[i]))
		)

		var st_l := RDSamplerState.new()
		st_l.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
		st_l.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
		st_l.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_l.repeat_u = m["u"]
		st_l.repeat_v = m["v"]
		st_l.repeat_w = m["w"]
		var samp_l := _keep(_rd.sampler_create(st_l))

		var exp_l: Array[Vector4] = []
		for r in linear_reqs:
			exp_l.append(_eval_sample_3d(vol, 4, 4, 4, r.x, r.y, r.z, true, m["u"], m["v"], m["w"]))
		_dispatch_req_sample(shader, pipe, samp_l, tex, linear_reqs, 16, func(actual: PackedByteArray) -> void:
			for i in linear_reqs.size():
				var got := _decode_vec4(actual, i)
				if not _v4_close(got, exp_l[i], LINEAR_TOL):
					_record_case_error("%s_linear_%d" % [mname, i], _fmt_v4(got), _fmt_v4(exp_l[i]))
		)


# ---------------------------------------------------------------------------
# 3. repeat_border_and_mirror_clamp: all 6 border colours + mirror clamp to edge.
#    Skipped on the web because WebGPU replaces both by clamp to edge.
# ---------------------------------------------------------------------------

func _check_repeat_border_and_mirror_clamp() -> void:
	if OS.has_feature("web"):
		_current_skip = "WebGPU replaces clamp to border and mirror clamp to edge with clamp to edge"
		return

	var sh_f := _load_shader("res://sample_2d_lod.glsl")
	var sh_u := _load_shader("res://sample_2d_uint_lod.glsl")
	if not sh_f.is_valid() or not sh_u.is_valid():
		return
	var pipe_f := _keep(_rd.compute_pipeline_create(sh_f))
	var pipe_u := _keep(_rd.compute_pipeline_create(sh_u))

	# 4x4 UNORM texture with interior values away from 0 and 255.
	var fbytes := _make_pattern_rgba8(4, 4, 2)
	var tf_f := RDTextureFormat.new()
	tf_f.width = 4
	tf_f.height = 4
	tf_f.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf_f.usage_bits = SAMPLE_USAGE
	var tex_f := _keep(_rd.texture_create(tf_f, RDTextureView.new(), [fbytes]))

	# Float border colours: nearest outside all 4 edges + inside + linear on the border edge.
	var border_reqs: Array[Vector4] = [
		Vector4(0.375, 0.625, 0.0, 0.0),  # inside texel (1, 2)
		Vector4(-0.125, 0.375, 0.0, 0.0), # u < 0
		Vector4(1.125, 0.375, 0.0, 0.0),  # u > 1
		Vector4(0.375, -0.125, 0.0, 0.0), # v < 0
		Vector4(0.375, 1.125, 0.0, 0.0),  # v > 1
	]
	var border_lin_reqs: Array[Vector4] = [
		Vector4(0.0, 0.375, 0.0, 0.0),    # 50% border + 50% texel (0, 1)
		Vector4(1.0, 0.625, 0.0, 0.0),    # 50% texel (3, 2) + 50% border
	]

	for b in FLOAT_BORDERS:
		var bc: RenderingDevice.SamplerBorderColor = b["bc"]
		var bname: String = b["name"]

		var st_n := RDSamplerState.new()
		st_n.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_n.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_n.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_n.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
		st_n.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
		st_n.border_color = bc
		var samp_n := _keep(_rd.sampler_create(st_n))

		var exp_n: Array[Vector4] = []
		for r in border_reqs:
			exp_n.append(_eval_sample_2d(
				fbytes, 4, 4, r.x, r.y, false,
				RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER,
				RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER,
				bc
			))
		_dispatch_req_sample(sh_f, pipe_f, samp_n, tex_f, border_reqs, 16, func(actual: PackedByteArray) -> void:
			for i in border_reqs.size():
				var got := _decode_vec4(actual, i)
				if not _v4_close(got, exp_n[i], EXACT_TOL):
					_record_case_error("%s_nearest_%d" % [bname, i], _fmt_v4(got), _fmt_v4(exp_n[i]))
		)

		var st_l := RDSamplerState.new()
		st_l.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
		st_l.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
		st_l.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_l.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
		st_l.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
		st_l.border_color = bc
		var samp_l := _keep(_rd.sampler_create(st_l))

		var exp_l: Array[Vector4] = []
		for r in border_lin_reqs:
			exp_l.append(_eval_sample_2d(
				fbytes, 4, 4, r.x, r.y, true,
				RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER,
				RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER,
				bc
			))
		_dispatch_req_sample(sh_f, pipe_f, samp_l, tex_f, border_lin_reqs, 16, func(actual: PackedByteArray) -> void:
			for i in border_lin_reqs.size():
				var got := _decode_vec4(actual, i)
				if not _v4_close(got, exp_l[i], LINEAR_TOL):
					_record_case_error("%s_linear_%d" % [bname, i], _fmt_v4(got), _fmt_v4(exp_l[i]))
		)

	# Integer border colours with R8G8B8A8_UINT texture (interior values >= 10).
	var ubytes := PackedByteArray()
	ubytes.resize(4 * 4 * 4)
	for y in 4:
		for x in 4:
			var off := (y * 4 + x) * 4
			ubytes[off + 0] = 20 + x * 10
			ubytes[off + 1] = 30 + y * 10
			ubytes[off + 2] = 40 + x * 5 + y * 5
			ubytes[off + 3] = 50 + x + y
	var tf_u := RDTextureFormat.new()
	tf_u.width = 4
	tf_u.height = 4
	tf_u.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UINT
	tf_u.usage_bits = SAMPLE_USAGE
	var tex_u := _keep(_rd.texture_create(tf_u, RDTextureView.new(), [ubytes]))

	for b in INT_BORDERS:
		var bc: RenderingDevice.SamplerBorderColor = b["bc"]
		var bname: String = b["name"]
		var st_u := RDSamplerState.new()
		st_u.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_u.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_u.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_u.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
		st_u.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
		st_u.border_color = bc
		var samp_u := _keep(_rd.sampler_create(st_u))

		var exp_u: Array = []
		for r in border_reqs:
			var ix := _eval_wrap(int(floor(r.x * 4.0)), 4, RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER)
			var iy := _eval_wrap(int(floor(r.y * 4.0)), 4, RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER)
			if ix < 0 or iy < 0:
				exp_u.append(_eval_border_int(bc))
			else:
				var off := (iy * 4 + ix) * 4
				exp_u.append([ubytes[off], ubytes[off + 1], ubytes[off + 2], ubytes[off + 3]])
		_dispatch_req_sample(sh_u, pipe_u, samp_u, tex_u, border_reqs, 16, func(actual: PackedByteArray) -> void:
			for i in border_reqs.size():
				var got: Array[int] = [
					actual.decode_u32(i * 16 + 0),
					actual.decode_u32(i * 16 + 4),
					actual.decode_u32(i * 16 + 8),
					actual.decode_u32(i * 16 + 12),
				]
				var want: Array = exp_u[i]
				if got[0] != want[0] or got[1] != want[1] or got[2] != want[2] or got[3] != want[3]:
					_record_case_error("%s_%d" % [bname, i], str(got), str(want))
		)

	# Mirror clamp to edge: mirror(-1) = 0, mirror(-4) = 3, mirror(-5) -> clamp 3, >1 -> clamp 3.
	var st_mc := RDSamplerState.new()
	st_mc.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_mc.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_mc.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_mc.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE
	st_mc.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE
	var samp_mc := _keep(_rd.sampler_create(st_mc))

	var mc_reqs: Array[Vector4] = [
		Vector4(-1.125, 0.125, 0.0, 0.0),  # ix = -5 -> clamp(4) = 3
		Vector4(-0.875, -0.625, 0.0, 0.0), # ix = -4 -> 3, iy = -3 -> 2
		Vector4(-0.375, -0.125, 0.0, 0.0), # ix = -2 -> 1, iy = -1 -> 0
		Vector4(0.625, 1.375, 0.0, 0.0),   # ix = 2 -> 2, iy = 5 -> clamp(5) = 3
		Vector4(1.625, -1.375, 0.0, 0.0),  # ix = 6 -> 3, iy = -6 -> clamp(5) = 3
	]
	var mc_exp: Array[Vector4] = []
	for r in mc_reqs:
		mc_exp.append(_eval_sample_2d(
			fbytes, 4, 4, r.x, r.y, false,
			RenderingDevice.SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE,
			RenderingDevice.SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE
		))
	_dispatch_req_sample(sh_f, pipe_f, samp_mc, tex_f, mc_reqs, 16, func(actual: PackedByteArray) -> void:
		for i in mc_reqs.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, mc_exp[i], EXACT_TOL):
				_record_case_error("mirror_clamp_%d" % i, _fmt_v4(got), _fmt_v4(mc_exp[i]))
	)


# ---------------------------------------------------------------------------
# 4. mipmaps: nearest & linear mip filter with textureLod at whole and
#    fractional levels; min_lod/max_lod clamp (above 0 and fractional);
#    textureQueryLevels and textureSize per level.
# ---------------------------------------------------------------------------

func _mip_level_palette() -> Array[Vector4i]:
	return [
		Vector4i(20, 40, 200, 255),
		Vector4i(60, 120, 160, 255),
		Vector4i(100, 200, 120, 255),
		Vector4i(180, 80, 80, 255),
		Vector4i(220, 240, 40, 255),
	]


func _check_mipmaps() -> void:
	var sh_s := _load_shader("res://sample_2d_lod.glsl")
	var sh_q := _load_shader("res://query_levels_size.glsl")
	if not sh_s.is_valid() or not sh_q.is_valid():
		return
	var pipe_s := _keep(_rd.compute_pipeline_create(sh_s))
	var pipe_q := _keep(_rd.compute_pipeline_create(sh_q))

	var palette := _mip_level_palette()
	var tex := _make_mip_solid_tex(palette, 16)

	var lods_nearest: Array[float] = [0.0, 0.25, 0.75, 1.0, 1.25, 1.75, 2.0, 2.25, 2.75, 3.0, 3.25, 3.75, 4.0]
	var reqs_n: Array[Vector4] = []
	for l in lods_nearest:
		reqs_n.append(Vector4(0.5, 0.5, l, 0.0))

	var st_n := RDSamplerState.new()
	st_n.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_n.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_n.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_n.min_lod = 0.0
	st_n.max_lod = 10.0
	var samp_n := _keep(_rd.sampler_create(st_n))

	var exp_n: Array[Vector4] = []
	for l in lods_nearest:
		exp_n.append(_eval_mip_color(palette, l, 0.0, 10.0, false))
	_dispatch_req_sample(sh_s, pipe_s, samp_n, tex, reqs_n, 16, func(actual: PackedByteArray) -> void:
		for i in lods_nearest.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_n[i], EXACT_TOL):
				_record_case_error("mip_nearest_lod_%.2f" % lods_nearest[i], _fmt_v4(got), _fmt_v4(exp_n[i]))
	)

	var lods_linear: Array[float] = [0.0, 0.25, 0.5, 0.75, 1.0, 1.25, 2.0, 2.75, 3.5, 4.0]
	var reqs_l: Array[Vector4] = []
	for l in lods_linear:
		reqs_l.append(Vector4(0.5, 0.5, l, 0.0))

	var st_l := RDSamplerState.new()
	st_l.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_l.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_l.mip_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_l.min_lod = 0.0
	st_l.max_lod = 10.0
	var samp_l := _keep(_rd.sampler_create(st_l))

	var exp_l: Array[Vector4] = []
	for l in lods_linear:
		exp_l.append(_eval_mip_color(palette, l, 0.0, 10.0, true))
	_dispatch_req_sample(sh_s, pipe_s, samp_l, tex, reqs_l, 16, func(actual: PackedByteArray) -> void:
		for i in lods_linear.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_l[i], LINEAR_TOL):
				_record_case_error("mip_linear_lod_%.2f" % lods_linear[i], _fmt_v4(got), _fmt_v4(exp_l[i]))
	)

	# min_lod / max_lod clamping: integer above 0 (1.0..3.0) and fractional above 0 (1.25..2.75).
	var clamp_cases: Array[Dictionary] = [
		{"name": "clamp_int_lin", "min": 1.0, "max": 3.0, "mip_lin": true},
		{"name": "clamp_frac_lin", "min": 1.25, "max": 2.75, "mip_lin": true},
		{"name": "clamp_frac_near", "min": 1.25, "max": 2.75, "mip_lin": false},
	]
	var clamp_lods: Array[float] = [0.0, 0.5, 1.0, 2.0, 3.5, 4.0]
	var clamp_reqs: Array[Vector4] = []
	for l in clamp_lods:
		clamp_reqs.append(Vector4(0.5, 0.5, l, 0.0))

	for cc in clamp_cases:
		var st_c := RDSamplerState.new()
		var flt := RenderingDevice.SAMPLER_FILTER_LINEAR if cc["mip_lin"] else RenderingDevice.SAMPLER_FILTER_NEAREST
		st_c.mag_filter = flt
		st_c.min_filter = flt
		st_c.mip_filter = flt
		st_c.min_lod = cc["min"]
		st_c.max_lod = cc["max"]
		var samp_c := _keep(_rd.sampler_create(st_c))

		var exp_c: Array[Vector4] = []
		for l in clamp_lods:
			exp_c.append(_eval_mip_color(palette, l, cc["min"], cc["max"], cc["mip_lin"]))
		var cname: String = cc["name"]
		var tol := LINEAR_TOL if cc["mip_lin"] else EXACT_TOL
		_dispatch_req_sample(sh_s, pipe_s, samp_c, tex, clamp_reqs, 16, func(actual: PackedByteArray) -> void:
			for i in clamp_lods.size():
				var got := _decode_vec4(actual, i)
				if not _v4_close(got, exp_c[i], tol):
					_record_case_error("%s_lod_%.2f" % [cname, clamp_lods[i]], _fmt_v4(got), _fmt_v4(exp_c[i]))
		)

	# textureQueryLevels and textureSize per level.
	var q_out := _keep(_rd.storage_buffer_create(6 * 16))
	var q_uset := _keep(_rd.uniform_set_create([
		_u_sampler_tex(0, samp_n, tex),
		_u_storage(1, q_out),
	], sh_q, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe_q)
	_rd.compute_list_bind_uniform_set(cl, q_uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	_queue_buf_readback(q_out, func(actual: PackedByteArray) -> void:
		var got_levels := actual.decode_s32(0)
		if got_levels != 5:
			_record_case_error("textureQueryLevels", str(got_levels), "5")
		for m in 5:
			var want_sz := 16 >> m
			var gx := actual.decode_s32((1 + m) * 16 + 0)
			var gy := actual.decode_s32((1 + m) * 16 + 4)
			if gx != want_sz or gy != want_sz:
				_record_case_error("textureSize_mip_%d" % m, "(%d, %d)" % [gx, gy], "(%d, %d)" % [want_sz, want_sz])
	)


# ---------------------------------------------------------------------------
# 5. lod_bias: sampler lod_bias (applies to implicit-LOD fragment sampling).
#    Skipped on the web because WebGPU ignores sampler lod_bias.
# ---------------------------------------------------------------------------

func _run_frag_mip_case(
	shader: RID,
	rt_fmt: RenderingDevice.DataFormat,
	tex: RID,
	samp: RID,
	scale: Vector2,
	shader_bias: float,
	use_bias: bool,
	case_name: String,
	expected: Vector4,
	tol: float
) -> void:
	const SZ := 16
	var rt := _make_rt_2d(SZ, SZ, rt_fmt)
	var fb := _keep(_rd.framebuffer_create([rt]))
	var pipe := _make_color_pipe(shader, _rd.framebuffer_get_format(fb))
	var uset := _keep(_rd.uniform_set_create([_u_sampler_tex(0, samp, tex)], shader, 0))
	var pc := _pack_frag_bias_pc(scale, Vector2.ZERO, shader_bias, 1 if use_bias else 0, 1.0 / float(SZ))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_queue_tex_readback(rt, func(actual: PackedByteArray) -> void:
		var got := _decode_float_pixel(actual, rt_fmt, SZ, 8, 8)
		if not _v4_close(got, expected, tol):
			_record_case_error(case_name, _fmt_v4(got), _fmt_v4(expected))
	)


func _check_lod_bias() -> void:
	if OS.has_feature("web"):
		_current_skip = "WebGPU ignores sampler lod_bias"
		return

	var rt_fmt := _pick_float_rt_format()
	var shader := _load_shader("res://frag_bias_aniso.glsl")
	if rt_fmt == RenderingDevice.DATA_FORMAT_MAX or not shader.is_valid():
		return

	var palette := _mip_level_palette()
	var tex := _make_mip_solid_tex(palette, 16)

	var cases: Array[Dictionary] = [
		{"name": "bias_pos_1", "scale": 1.0, "s_bias": 1.0, "sh_bias": 0.0, "use_sh": false, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_pos_2_25", "scale": 1.0, "s_bias": 2.25, "sh_bias": 0.0, "use_sh": false, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_neg_1", "scale": 4.0, "s_bias": -1.0, "sh_bias": 0.0, "use_sh": false, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_clamped_max", "scale": 1.0, "s_bias": 3.0, "sh_bias": 0.0, "use_sh": false, "min": 0.0, "max": 1.5, "lin": true},
		{"name": "bias_plus_shader", "scale": 1.0, "s_bias": 1.0, "sh_bias": 1.25, "use_sh": true, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_nearest_mip", "scale": 1.0, "s_bias": 2.75, "sh_bias": 0.0, "use_sh": false, "min": 0.0, "max": 10.0, "lin": false},
	]

	for c in cases:
		var st := RDSamplerState.new()
		var flt := RenderingDevice.SAMPLER_FILTER_LINEAR if c["lin"] else RenderingDevice.SAMPLER_FILTER_NEAREST
		st.mag_filter = flt
		st.min_filter = flt
		st.mip_filter = flt
		st.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
		st.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
		st.lod_bias = c["s_bias"]
		st.min_lod = c["min"]
		st.max_lod = c["max"]
		var samp := _keep(_rd.sampler_create(st))

		var base_lod := log(float(c["scale"])) / log(2.0)
		var raw_lod := base_lod + float(c["s_bias"]) + (float(c["sh_bias"]) if c["use_sh"] else 0.0)
		var exp_col := _eval_mip_color(palette, raw_lod, c["min"], c["max"], c["lin"])
		var tol := LINEAR_TOL if c["lin"] else EXACT_TOL
		_run_frag_mip_case(shader, rt_fmt, tex, samp, Vector2(c["scale"], c["scale"]), c["sh_bias"], c["use_sh"], c["name"], exp_col, tol)


# ---------------------------------------------------------------------------
# 6. shader_bias: bias argument of texture() in a fragment shader (not skipped).
# ---------------------------------------------------------------------------

func _check_shader_bias() -> void:
	var rt_fmt := _pick_float_rt_format()
	var shader := _load_shader("res://frag_bias_aniso.glsl")
	if rt_fmt == RenderingDevice.DATA_FORMAT_MAX or not shader.is_valid():
		return

	var palette := _mip_level_palette()
	var tex := _make_mip_solid_tex(palette, 16)

	var cases: Array[Dictionary] = [
		{"name": "bias_0", "scale": 1.0, "bias": 0.0, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_pos_1", "scale": 1.0, "bias": 1.0, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_pos_2_25", "scale": 1.0, "bias": 2.25, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_pos_3_75", "scale": 1.0, "bias": 3.75, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_neg_1", "scale": 4.0, "bias": -1.0, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_neg_1_25", "scale": 4.0, "bias": -1.25, "min": 0.0, "max": 10.0, "lin": true},
		{"name": "bias_clamp_max", "scale": 1.0, "bias": 3.5, "min": 0.0, "max": 2.0, "lin": true},
		{"name": "bias_clamp_min", "scale": 4.0, "bias": -3.0, "min": 1.0, "max": 10.0, "lin": true},
		{"name": "bias_nearest_2_25", "scale": 1.0, "bias": 2.25, "min": 0.0, "max": 10.0, "lin": false},
		{"name": "bias_nearest_2_75", "scale": 1.0, "bias": 2.75, "min": 0.0, "max": 10.0, "lin": false},
	]

	for c in cases:
		var st := RDSamplerState.new()
		var flt := RenderingDevice.SAMPLER_FILTER_LINEAR if c["lin"] else RenderingDevice.SAMPLER_FILTER_NEAREST
		st.mag_filter = flt
		st.min_filter = flt
		st.mip_filter = flt
		st.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
		st.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
		st.min_lod = c["min"]
		st.max_lod = c["max"]
		var samp := _keep(_rd.sampler_create(st))

		var base_lod := log(float(c["scale"])) / log(2.0)
		var exp_col := _eval_mip_color(palette, base_lod + float(c["bias"]), c["min"], c["max"], c["lin"])
		var tol := LINEAR_TOL if c["lin"] else EXACT_TOL
		_run_frag_mip_case(shader, rt_fmt, tex, samp, Vector2(c["scale"], c["scale"]), c["bias"], true, c["name"], exp_col, tol)


# ---------------------------------------------------------------------------
# 7. anisotropy: compare only what the specification fixes (constant colour
#    per mip level for axis-aligned gradients, and exact texel centres).
# ---------------------------------------------------------------------------

func _check_anisotropy() -> void:
	var rt_fmt := _pick_float_rt_format()
	var sh_frag := _load_shader("res://frag_bias_aniso.glsl")
	var sh_comp := _load_shader("res://sample_2d_lod.glsl")
	if rt_fmt == RenderingDevice.DATA_FORMAT_MAX or not sh_frag.is_valid() or not sh_comp.is_valid():
		return
	var pipe_comp := _keep(_rd.compute_pipeline_create(sh_comp))

	var palette := _mip_level_palette()
	var tex_mips := _make_mip_solid_tex(palette, 16)

	var st_off := RDSamplerState.new()
	st_off.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_off.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_off.mip_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_off.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st_off.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st_off.use_anisotropy = false
	var samp_off := _keep(_rd.sampler_create(st_off))

	var st_aniso8 := RDSamplerState.new()
	st_aniso8.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_aniso8.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_aniso8.mip_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_aniso8.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st_aniso8.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st_aniso8.use_anisotropy = true
	st_aniso8.anisotropy_max = 8.0
	var samp_aniso8 := _keep(_rd.sampler_create(st_aniso8))

	# Axis-aligned gradients with constant colour per level:
	# - Isotropic (1,1) -> lod 0; (4,4) -> lod 2.
	# - Stretched (4,1): without anisotropy -> lod 2; with aniso max 8 -> lod 0.
	# - Stretched (1,4): vertical axis with aniso max 8 -> lod 0.
	# - Stretched (8,2): ratio 4 <= 8 -> lod log2(8/4) = 1.
	var frag_cases: Array[Dictionary] = [
		{"name": "iso_1x1", "scale": Vector2(1.0, 1.0), "samp": samp_aniso8, "aniso": true, "max_a": 8.0},
		{"name": "iso_4x4", "scale": Vector2(4.0, 4.0), "samp": samp_aniso8, "aniso": true, "max_a": 8.0},
		{"name": "stretch_4x1_no_aniso", "scale": Vector2(4.0, 1.0), "samp": samp_off, "aniso": false, "max_a": 1.0},
		{"name": "stretch_4x1_aniso8", "scale": Vector2(4.0, 1.0), "samp": samp_aniso8, "aniso": true, "max_a": 8.0},
		{"name": "stretch_1x4_aniso8", "scale": Vector2(1.0, 4.0), "samp": samp_aniso8, "aniso": true, "max_a": 8.0},
		{"name": "stretch_8x2_aniso8", "scale": Vector2(8.0, 2.0), "samp": samp_aniso8, "aniso": true, "max_a": 8.0},
	]
	for fc in frag_cases:
		var sc: Vector2 = fc["scale"]
		var lod := _eval_aniso_lod(sc.x, sc.y, fc["aniso"], fc["max_a"])
		var exp_col := _eval_mip_color(palette, lod, 0.0, 10.0, true)
		_run_frag_mip_case(sh_frag, rt_fmt, tex_mips, fc["samp"], sc, 0.0, false, fc["name"], exp_col, LINEAR_TOL)

	# Patterned 4x4 single-mip texture sampled at exact texel centres with aniso enabled
	# (isotropic 1:1 fragment pass and explicit lod 0 compute pass).
	var pat := _make_pattern_rgba8(4, 4, 3)
	var tf_p := RDTextureFormat.new()
	tf_p.width = 4
	tf_p.height = 4
	tf_p.mipmaps = 1
	tf_p.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf_p.usage_bits = SAMPLE_USAGE
	var tex_pat := _keep(_rd.texture_create(tf_p, RDTextureView.new(), [pat]))

	# Fragment pass: 4x4 target with scale (1,1) hits exact texel centres (px + 0.5)/4.
	var rt4 := _make_rt_2d(4, 4, rt_fmt)
	var fb4 := _keep(_rd.framebuffer_create([rt4]))
	var pipe4 := _make_color_pipe(sh_frag, _rd.framebuffer_get_format(fb4))
	var uset4 := _keep(_rd.uniform_set_create([_u_sampler_tex(0, samp_aniso8, tex_pat)], sh_frag, 0))
	var pc4 := _pack_frag_bias_pc(Vector2(1.0, 1.0), Vector2.ZERO, 0.0, 0, 1.0 / 4.0)
	var dl4 := _rd.draw_list_begin(fb4, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl4, pipe4)
	_rd.draw_list_bind_uniform_set(dl4, uset4, 0)
	_rd.draw_list_set_push_constant(dl4, pc4, pc4.size())
	_rd.draw_list_draw(dl4, false, 1, 3)
	_rd.draw_list_end()

	_queue_tex_readback(rt4, func(actual: PackedByteArray) -> void:
		for py in 4:
			for px in 4:
				var got := _decode_float_pixel(actual, rt_fmt, 4, px, py)
				var want := _eval_sample_2d(pat, 4, 4, (px + 0.5) / 4.0, (py + 0.5) / 4.0, false)
				if not _v4_close(got, want, LINEAR_TOL):
					_record_case_error("centre_frag_(%d,%d)" % [px, py], _fmt_v4(got), _fmt_v4(want))
	)

	# Compute textureLod at exact texel centres with anisotropic sampler.
	var centre_reqs: Array[Vector4] = []
	var centre_exp: Array[Vector4] = []
	for py in 4:
		for px in 4:
			var u := (px + 0.5) / 4.0
			var v := (py + 0.5) / 4.0
			centre_reqs.append(Vector4(u, v, 0.0, 0.0))
			centre_exp.append(_eval_sample_2d(pat, 4, 4, u, v, false))
	_dispatch_req_sample(sh_comp, pipe_comp, samp_aniso8, tex_pat, centre_reqs, 16, func(actual: PackedByteArray) -> void:
		for i in centre_reqs.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, centre_exp[i], LINEAR_TOL):
				_record_case_error("centre_lod_%d" % i, _fmt_v4(got), _fmt_v4(centre_exp[i]))
	)


# ---------------------------------------------------------------------------
# 8. compare: all 8 compare ops with sampler2DShadow (nearest); linear only
#    where all 4 texels give the same result; sampler2DArrayShadow;
#    samplerCubeShadow.
# ---------------------------------------------------------------------------

func _fill_depth_slice_uniform(tex_slice: RID, depth_val: float, has_stencil: bool) -> void:
	var fb := _keep(_rd.framebuffer_create([tex_slice]))
	var flags := RenderingDevice.DRAW_CLEAR_DEPTH | (RenderingDevice.DRAW_CLEAR_STENCIL if has_stencil else 0)
	var dl := _rd.draw_list_begin(fb, flags, PackedColorArray(), depth_val, 0)
	_rd.draw_list_end()


func _fill_depth_quadrants(
	tex: RID,
	sh_fill: RID,
	has_stencil: bool,
	d_tl: float,
	d_tr: float,
	d_bl: float,
	d_br: float
) -> void:
	var fb := _keep(_rd.framebuffer_create([tex]))
	var pipe := _make_depth_pipe(sh_fill, _rd.framebuffer_get_format(fb))
	var flags := RenderingDevice.DRAW_CLEAR_DEPTH | (RenderingDevice.DRAW_CLEAR_STENCIL if has_stencil else 0)
	var quads: Array[Array] = [
		[-1.0, -1.0, 0.0, 0.0, d_tl],
		[0.0, -1.0, 1.0, 0.0, d_tr],
		[-1.0, 0.0, 0.0, 1.0, d_bl],
		[0.0, 0.0, 1.0, 1.0, d_br],
	]
	var dl := _rd.draw_list_begin(fb, flags, PackedColorArray(), 1.0, 0)
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	for q in quads:
		var pc := _pack_depth_rect_pc(q[0], q[1], q[2], q[3], q[4])
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 6)
	_rd.draw_list_end()


func _check_compare() -> void:
	var depth_fmt := _pick_depth_format()
	var rt_fmt := _pick_float_rt_format()
	var sh_fill := _load_shader("res://depth_fill.glsl")
	var sh_2d := _load_shader("res://compare_2d.glsl")
	var sh_arr := _load_shader("res://compare_array.glsl")
	var sh_cube := _load_shader("res://compare_cube.glsl")
	if (
		depth_fmt == RenderingDevice.DATA_FORMAT_MAX
		or rt_fmt == RenderingDevice.DATA_FORMAT_MAX
		or not sh_fill.is_valid()
		or not sh_2d.is_valid()
		or not sh_arr.is_valid()
		or not sh_cube.is_valid()
	):
		return
	var has_st := _has_stencil(depth_fmt)
	var pipe_2d := _keep(_rd.compute_pipeline_create(sh_2d))

	# 4x4 depth texture filled uniformly to 0.5 for exact <, ==, > checks across all 8 ops.
	var tf2d := RDTextureFormat.new()
	tf2d.width = 4
	tf2d.height = 4
	tf2d.format = depth_fmt
	tf2d.usage_bits = DEPTH_SAMPLED
	var dtex_uni := _keep(_rd.texture_create(tf2d, RDTextureView.new(), []))
	_fill_depth_slice_uniform(dtex_uni, 0.5, has_st)

	var drefs: Array[float] = [0.25, 0.5, 0.75]
	var cmp_reqs: Array[Vector4] = []
	for dref in drefs:
		cmp_reqs.append(Vector4(0.375, 0.375, dref, 0.0))

	for entry in COMPARE_OPS:
		var op: RenderingDevice.CompareOperator = entry["op"]
		var oname: String = entry["name"]
		var st := RDSamplerState.new()
		st.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st.enable_compare = true
		st.compare_op = op
		var samp := _keep(_rd.sampler_create(st))

		var exp_vals: Array[float] = []
		for dref in drefs:
			exp_vals.append(_eval_compare(op, dref, 0.5))
		_dispatch_req_sample(sh_2d, pipe_2d, samp, dtex_uni, cmp_reqs, 4, func(actual: PackedByteArray) -> void:
			for i in drefs.size():
				var got := actual.decode_float(i * 4)
				if is_nan(got) or absf(got - exp_vals[i]) > EXACT_TOL:
					_record_case_error("2d_%s_ref_%.2f" % [oname, drefs[i]], "%.6f" % got, "%.6f" % exp_vals[i])
		)

	# Linear compare filtering ONLY where all 4 sampled texels produce the same result.
	var dtex_quads := _keep(_rd.texture_create(tf2d, RDTextureView.new(), []))
	_fill_depth_quadrants(dtex_quads, sh_fill, has_st, 0.25, 0.75, 0.25, 0.75)
	# (0.25, 0.25) samples 2x2 texels {(0,0),(1,0),(0,1),(1,1)} all == 0.25.
	# (0.75, 0.75) samples 2x2 texels {(2,2),(3,2),(2,3),(3,3)} all == 0.75.
	var lin_reqs: Array[Vector4] = [
		Vector4(0.25, 0.25, 0.125, 0.0), # all 4: 0.125 vs 0.25
		Vector4(0.25, 0.25, 0.50, 0.0),  # all 4: 0.50 vs 0.25
		Vector4(0.75, 0.75, 0.50, 0.0),  # all 4: 0.50 vs 0.75
		Vector4(0.75, 0.75, 0.875, 0.0), # all 4: 0.875 vs 0.75
	]
	var lin_tex_depths: Array[float] = [0.25, 0.25, 0.75, 0.75]
	for lin_op in [
		{"name": "LESS", "op": RenderingDevice.COMPARE_OP_LESS},
		{"name": "GREATER", "op": RenderingDevice.COMPARE_OP_GREATER},
	]:
		var op: RenderingDevice.CompareOperator = lin_op["op"]
		var oname: String = lin_op["name"]
		var st_l := RDSamplerState.new()
		st_l.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
		st_l.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
		st_l.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
		st_l.enable_compare = true
		st_l.compare_op = op
		var samp_l := _keep(_rd.sampler_create(st_l))

		var exp_l: Array[float] = []
		for i in lin_reqs.size():
			exp_l.append(_eval_compare(op, lin_reqs[i].z, lin_tex_depths[i]))
		_dispatch_req_sample(sh_2d, pipe_2d, samp_l, dtex_quads, lin_reqs, 4, func(actual: PackedByteArray) -> void:
			for i in lin_reqs.size():
				var got := actual.decode_float(i * 4)
				if is_nan(got) or absf(got - exp_l[i]) > EXACT_TOL:
					_record_case_error("2d_linear_%s_%d" % [oname, i], "%.6f" % got, "%.6f" % exp_l[i])
		)

	# sampler2DArrayShadow (4x4, 3 layers with depths 0.25, 0.5, 0.75).
	var tf_arr := RDTextureFormat.new()
	tf_arr.width = 4
	tf_arr.height = 4
	tf_arr.array_layers = 3
	tf_arr.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	tf_arr.format = depth_fmt
	tf_arr.usage_bits = DEPTH_SAMPLED
	var dtex_arr := _keep(_rd.texture_create(tf_arr, RDTextureView.new(), []))
	var arr_depths: Array[float] = [0.25, 0.5, 0.75]
	for layer in 3:
		var sl := _keep(_rd.texture_create_shared_from_slice(
			RDTextureView.new(), dtex_arr, layer, 0, 1, RenderingDevice.TEXTURE_SLICE_2D
		))
		_fill_depth_slice_uniform(sl, arr_depths[layer], has_st)

	var st_less := RDSamplerState.new()
	st_less.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_less.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_less.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_less.enable_compare = true
	st_less.compare_op = RenderingDevice.COMPARE_OP_LESS
	var samp_less := _keep(_rd.sampler_create(st_less))

	var st_gt := RDSamplerState.new()
	st_gt.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_gt.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_gt.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_gt.enable_compare = true
	st_gt.compare_op = RenderingDevice.COMPARE_OP_GREATER
	var samp_gt := _keep(_rd.sampler_create(st_gt))

	var arr_rt := _make_rt_2d(2, 2, rt_fmt)
	var arr_fb := _keep(_rd.framebuffer_create([arr_rt]))
	var pipe_arr := _make_color_pipe(sh_arr, _rd.framebuffer_get_format(arr_fb))
	var uset_arr_less := _keep(_rd.uniform_set_create([_u_sampler_tex(0, samp_less, dtex_arr)], sh_arr, 0))
	var uset_arr_gt := _keep(_rd.uniform_set_create([_u_sampler_tex(0, samp_gt, dtex_arr)], sh_arr, 0))

	for layer in 3:
		for cmp_cfg in [
			{"name": "LESS", "op": RenderingDevice.COMPARE_OP_LESS, "uset": uset_arr_less},
			{"name": "GREATER", "op": RenderingDevice.COMPARE_OP_GREATER, "uset": uset_arr_gt},
		]:
			var rt := _make_rt_2d(2, 2, rt_fmt)
			var fb := _keep(_rd.framebuffer_create([rt]))
			var pc := _pack_vec4(Vector4(0.5, 0.5, float(layer), 0.5))
			var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
			_rd.draw_list_bind_render_pipeline(dl, pipe_arr)
			_rd.draw_list_bind_uniform_set(dl, cmp_cfg["uset"], 0)
			_rd.draw_list_set_push_constant(dl, pc, pc.size())
			_rd.draw_list_draw(dl, false, 1, 3)
			_rd.draw_list_end()

			var want := _eval_compare(cmp_cfg["op"], 0.5, arr_depths[layer])
			var cname := "array_L%d_%s" % [layer, cmp_cfg["name"]]
			_queue_tex_readback(rt, func(actual: PackedByteArray) -> void:
				var got := _decode_float_pixel(actual, rt_fmt, 2, 0, 0).x
				if is_nan(got) or absf(got - want) > EXACT_TOL:
					_record_case_error(cname, "%.6f" % got, "%.6f" % want)
			)

	# samplerCubeShadow (4x4, 6 faces with distinct depths).
	var tf_cube := RDTextureFormat.new()
	tf_cube.width = 4
	tf_cube.height = 4
	tf_cube.array_layers = 6
	tf_cube.texture_type = RenderingDevice.TEXTURE_TYPE_CUBE
	tf_cube.format = depth_fmt
	tf_cube.usage_bits = DEPTH_SAMPLED
	var dtex_cube := _keep(_rd.texture_create(tf_cube, RDTextureView.new(), []))
	var face_depths: Array[float] = [0.125, 0.25, 0.375, 0.625, 0.75, 0.875]
	var face_dirs: Array[Vector3] = [
		Vector3(1.0, 0.0, 0.0),
		Vector3(-1.0, 0.0, 0.0),
		Vector3(0.0, 1.0, 0.0),
		Vector3(0.0, -1.0, 0.0),
		Vector3(0.0, 0.0, 1.0),
		Vector3(0.0, 0.0, -1.0),
	]
	for face in 6:
		var sl := _keep(_rd.texture_create_shared_from_slice(
			RDTextureView.new(), dtex_cube, face, 0, 1, RenderingDevice.TEXTURE_SLICE_2D
		))
		_fill_depth_slice_uniform(sl, face_depths[face], has_st)

	var cube_rt := _make_rt_2d(2, 2, rt_fmt)
	var cube_fb := _keep(_rd.framebuffer_create([cube_rt]))
	var pipe_cube := _make_color_pipe(sh_cube, _rd.framebuffer_get_format(cube_fb))
	var uset_cube_less := _keep(_rd.uniform_set_create([_u_sampler_tex(0, samp_less, dtex_cube)], sh_cube, 0))
	var uset_cube_gt := _keep(_rd.uniform_set_create([_u_sampler_tex(0, samp_gt, dtex_cube)], sh_cube, 0))

	for face in 6:
		for cmp_cfg in [
			{"name": "LESS", "op": RenderingDevice.COMPARE_OP_LESS, "uset": uset_cube_less},
			{"name": "GREATER", "op": RenderingDevice.COMPARE_OP_GREATER, "uset": uset_cube_gt},
		]:
			var rt := _make_rt_2d(2, 2, rt_fmt)
			var fb := _keep(_rd.framebuffer_create([rt]))
			var d := face_dirs[face]
			var pc := _pack_vec4(Vector4(d.x, d.y, d.z, 0.5))
			var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
			_rd.draw_list_bind_render_pipeline(dl, pipe_cube)
			_rd.draw_list_bind_uniform_set(dl, cmp_cfg["uset"], 0)
			_rd.draw_list_set_push_constant(dl, pc, pc.size())
			_rd.draw_list_draw(dl, false, 1, 3)
			_rd.draw_list_end()

			var want := _eval_compare(cmp_cfg["op"], 0.5, face_depths[face])
			var cname := "cube_F%d_%s" % [face, cmp_cfg["name"]]
			_queue_tex_readback(rt, func(actual: PackedByteArray) -> void:
				var got := _decode_float_pixel(actual, rt_fmt, 2, 0, 0).x
				if is_nan(got) or absf(got - want) > EXACT_TOL:
					_record_case_error(cname, "%.6f" % got, "%.6f" % want)
			)


# ---------------------------------------------------------------------------
# 9. offsets_and_gather: textureOffset, textureLodOffset, textureGather (0..3),
#    textureGatherOffset, and textureGather with a depth reference.
# ---------------------------------------------------------------------------

func _check_offsets_and_gather() -> void:
	var rt_fmt := _pick_float_rt_format()
	var depth_fmt := _pick_depth_format()
	var sh_frag := _load_shader("res://texture_offset_frag.glsl")
	var sh_comp := _load_shader("res://offsets_gather_color.glsl")
	var sh_gsh := _load_shader("res://gather_shadow.glsl")
	var sh_fill := _load_shader("res://depth_fill.glsl")
	if (
		rt_fmt == RenderingDevice.DATA_FORMAT_MAX
		or depth_fmt == RenderingDevice.DATA_FORMAT_MAX
		or not sh_frag.is_valid()
		or not sh_comp.is_valid()
		or not sh_gsh.is_valid()
		or not sh_fill.is_valid()
	):
		return

	# 8x8 texture with 2 mip levels (8x8 and 4x4), unique RGBA per texel.
	var mip0 := _make_pattern_rgba8(8, 8, 1)
	var mip1 := _make_pattern_rgba8(4, 4, 4)
	var combined := PackedByteArray()
	combined.append_array(mip0)
	combined.append_array(mip1)
	var tf := RDTextureFormat.new()
	tf.width = 8
	tf.height = 8
	tf.mipmaps = 2
	tf.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf.usage_bits = SAMPLE_USAGE
	var tex := _keep(_rd.texture_create(tf, RDTextureView.new(), [combined]))

	var st := RDSamplerState.new()
	st.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st.min_lod = 0.0
	st.max_lod = 4.0
	var samp := _keep(_rd.sampler_create(st))

	# Fragment textureOffset (3 offset modes across an 8x8 target).
	var frag_offsets: Array[Vector2i] = [Vector2i(2, -1), Vector2i(-3, 2), Vector2i(0, 3)]
	var uset_frag := _keep(_rd.uniform_set_create([_u_sampler_tex(0, samp, tex)], sh_frag, 0))
	for mode in 3:
		var rt := _make_rt_2d(8, 8, rt_fmt)
		var fb := _keep(_rd.framebuffer_create([rt]))
		var pipe := _make_color_pipe(sh_frag, _rd.framebuffer_get_format(fb))
		var pc := _pack_ivec4(mode)
		var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
		_rd.draw_list_bind_render_pipeline(dl, pipe)
		_rd.draw_list_bind_uniform_set(dl, uset_frag, 0)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)
		_rd.draw_list_end()

		var off_v := frag_offsets[mode]
		_queue_tex_readback(rt, func(actual: PackedByteArray) -> void:
			for py in 8:
				for px in 8:
					var got := _decode_float_pixel(actual, rt_fmt, 8, px, py)
					var want := _fetch_rgba8_grid(
						mip0, 8, 8, px + off_v.x, py + off_v.y,
						RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT,
						RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT,
						RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
						false
					)
					if not _v4_close(got, want, EXACT_TOL):
						_record_case_error("textureOffset_m%d_(%d,%d)" % [mode, px, py], _fmt_v4(got), _fmt_v4(want))
						return
		)

	# Compute textureLodOffset, textureGather (0..3), and textureGatherOffset.
	var pipe_comp := _keep(_rd.compute_pipeline_create(sh_comp))
	var out_c := _keep(_rd.storage_buffer_create(13 * 16))
	var uset_c := _keep(_rd.uniform_set_create([
		_u_sampler_tex(0, samp, tex),
		_u_storage(1, out_c),
	], sh_comp, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe_comp)
	_rd.compute_list_bind_uniform_set(cl, uset_c, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	var rep := RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	var bc := RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK
	var exp_c: Array[Vector4] = [
		_fetch_rgba8_grid(mip0, 8, 8, 3 + 2, 3 - 1, rep, rep, bc, false),
		_fetch_rgba8_grid(mip0, 8, 8, 3 - 3, 3 + 2, rep, rep, bc, false),
		_fetch_rgba8_grid(mip0, 8, 8, 3 + 4, 3 + 4, rep, rep, bc, false),
		_fetch_rgba8_grid(mip1, 4, 4, 1 + 1, 1 - 1, rep, rep, bc, false),
		_fetch_rgba8_grid(mip1, 4, 4, 1 - 1, 1 + 2, rep, rep, bc, false),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, 0, 0, 0, rep, rep),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, 0, 0, 1, rep, rep),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, 0, 0, 2, rep, rep),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, 0, 0, 3, rep, rep),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, 2, -2, 0, rep, rep),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, 2, -2, 1, rep, rep),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, -2, 3, 2, rep, rep),
		_eval_gather_2d(mip0, 8, 8, 3.0 / 8.0, 4.0 / 8.0, -2, 3, 3, rep, rep),
	]
	var names_c: Array[String] = [
		"lodOffset_m0_a", "lodOffset_m0_b", "lodOffset_m0_c",
		"lodOffset_m1_a", "lodOffset_m1_b",
		"gather_c0", "gather_c1", "gather_c2", "gather_c3",
		"gatherOffset_c0", "gatherOffset_c1", "gatherOffset_c2", "gatherOffset_c3",
	]
	_queue_buf_readback(out_c, func(actual: PackedByteArray) -> void:
		for i in exp_c.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_c[i], EXACT_TOL):
				_record_case_error(names_c[i], _fmt_v4(got), _fmt_v4(exp_c[i]))
	)

	# textureGather with depth reference on 4x4 quadrant depth texture.
	var tf_d := RDTextureFormat.new()
	tf_d.width = 4
	tf_d.height = 4
	tf_d.format = depth_fmt
	tf_d.usage_bits = DEPTH_SAMPLED
	var dtex := _keep(_rd.texture_create(tf_d, RDTextureView.new(), []))
	# (1,1)=0.125 (.w), (2,1)=0.375 (.z), (1,2)=0.625 (.x), (2,2)=0.875 (.y).
	_fill_depth_quadrants(dtex, sh_fill, _has_stencil(depth_fmt), 0.125, 0.375, 0.625, 0.875)

	var st_sh := RDSamplerState.new()
	st_sh.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_sh.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_sh.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_sh.enable_compare = true
	st_sh.compare_op = RenderingDevice.COMPARE_OP_LESS
	var samp_sh := _keep(_rd.sampler_create(st_sh))

	var pipe_gsh := _keep(_rd.compute_pipeline_create(sh_gsh))
	var out_sh := _keep(_rd.storage_buffer_create(3 * 16))
	var uset_sh := _keep(_rd.uniform_set_create([
		_u_sampler_tex(0, samp_sh, dtex),
		_u_storage(1, out_sh),
	], sh_gsh, 0))
	var cl2 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl2, pipe_gsh)
	_rd.compute_list_bind_uniform_set(cl2, uset_sh, 0)
	_rd.compute_list_dispatch(cl2, 1, 1, 1)
	_rd.compute_list_end()

	var sh_drefs: Array[float] = [0.25, 0.50, 0.75]
	var exp_sh: Array[Vector4] = []
	for dref in sh_drefs:
		exp_sh.append(Vector4(
			_eval_compare(RenderingDevice.COMPARE_OP_LESS, dref, 0.625), # .x = (1, 2)
			_eval_compare(RenderingDevice.COMPARE_OP_LESS, dref, 0.875), # .y = (2, 2)
			_eval_compare(RenderingDevice.COMPARE_OP_LESS, dref, 0.375), # .z = (2, 1)
			_eval_compare(RenderingDevice.COMPARE_OP_LESS, dref, 0.125)  # .w = (1, 1)
		))
	_queue_buf_readback(out_sh, func(actual: PackedByteArray) -> void:
		for i in sh_drefs.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_sh[i], EXACT_TOL):
				_record_case_error("gather_depth_ref_%.2f" % sh_drefs[i], _fmt_v4(got), _fmt_v4(exp_sh[i]))
	)


# ---------------------------------------------------------------------------
# 10. cube_and_array: 6 cube faces by direction (centre + off-centre UV),
#     cube array, 2D array with layer rounding and out-of-range clamping.
# ---------------------------------------------------------------------------

func _make_face_rgba8(face_tag: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(4 * 4 * 4)
	for y in 4:
		for x in 4:
			var off := (y * 4 + x) * 4
			out[off + 0] = (face_tag * 20 + 15) & 0xFF
			out[off + 1] = x * 64 + 32
			out[off + 2] = y * 64 + 32
			out[off + 3] = 255 - face_tag * 12
	return out


func _check_cube_and_array() -> void:
	var sh_cube := _load_shader("res://sample_cube_lod.glsl")
	var sh_ca := _load_shader("res://sample_cube_array_lod.glsl")
	var sh_arr := _load_shader("res://sample_2d_array_lod.glsl")
	if not sh_cube.is_valid() or not sh_ca.is_valid() or not sh_arr.is_valid():
		return
	var pipe_cube := _keep(_rd.compute_pipeline_create(sh_cube))
	var pipe_ca := _keep(_rd.compute_pipeline_create(sh_ca))
	var pipe_arr := _keep(_rd.compute_pipeline_create(sh_arr))

	var st := RDSamplerState.new()
	st.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	var samp := _keep(_rd.sampler_create(st))

	# Cube map: 6 faces with unique per-texel colours to check both face selection and UV axes.
	var cube_faces: Array[PackedByteArray] = []
	for f in 6:
		cube_faces.append(_make_face_rgba8(f))
	var tf_cube := RDTextureFormat.new()
	tf_cube.width = 4
	tf_cube.height = 4
	tf_cube.array_layers = 6
	tf_cube.texture_type = RenderingDevice.TEXTURE_TYPE_CUBE
	tf_cube.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf_cube.usage_bits = SAMPLE_USAGE
	var tex_cube := _keep(_rd.texture_create(tf_cube, RDTextureView.new(), cube_faces))

	# 6 centre directions + 6 asymmetric off-centre directions hitting exact texel centres (0.125, 0.625).
	var cube_dirs: Array[Vector3] = [
		Vector3(1.0, 0.0, 0.0),
		Vector3(-1.0, 0.0, 0.0),
		Vector3(0.0, 1.0, 0.0),
		Vector3(0.0, -1.0, 0.0),
		Vector3(0.0, 0.0, 1.0),
		Vector3(0.0, 0.0, -1.0),
		Vector3(1.0, -0.25, 0.75),  # +X: sc=-0.75 -> u=0.125, tc=+0.25 -> v=0.625
		Vector3(-1.0, -0.25, -0.75), # -X: sc=-0.75 -> u=0.125, tc=+0.25 -> v=0.625
		Vector3(-0.75, 1.0, 0.25),  # +Y: sc=-0.75 -> u=0.125, tc=+0.25 -> v=0.625
		Vector3(-0.75, -1.0, -0.25), # -Y: sc=-0.75 -> u=0.125, tc=+0.25 -> v=0.625
		Vector3(-0.75, -0.25, 1.0), # +Z: sc=-0.75 -> u=0.125, tc=+0.25 -> v=0.625
		Vector3(0.75, -0.25, -1.0), # -Z: sc=-0.75 -> u=0.125, tc=+0.25 -> v=0.625
	]
	var cube_reqs: Array[Vector4] = []
	var cube_exp: Array[Vector4] = []
	for d in cube_dirs:
		cube_reqs.append(Vector4(d.x, d.y, d.z, 0.0))
		var mapped := _eval_cube_face_uv(d)
		cube_exp.append(_eval_sample_2d(cube_faces[mapped["face"]], 4, 4, mapped["u"], mapped["v"], false))
	_dispatch_req_sample(sh_cube, pipe_cube, samp, tex_cube, cube_reqs, 16, func(actual: PackedByteArray) -> void:
		for i in cube_reqs.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, cube_exp[i], EXACT_TOL):
				_record_case_error("cube_%d" % i, _fmt_v4(got), _fmt_v4(cube_exp[i]))
	)

	# Cube array (2 cubes = 12 faces).
	var ca_faces: Array[PackedByteArray] = []
	for layer in 12:
		ca_faces.append(_make_face_rgba8(layer))
	var tf_ca := RDTextureFormat.new()
	tf_ca.width = 4
	tf_ca.height = 4
	tf_ca.array_layers = 12
	tf_ca.texture_type = RenderingDevice.TEXTURE_TYPE_CUBE_ARRAY
	tf_ca.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf_ca.usage_bits = SAMPLE_USAGE
	var tex_ca := _keep(_rd.texture_create(tf_ca, RDTextureView.new(), ca_faces))

	var ca_reqs: Array[Vector4] = []
	var ca_exp: Array[Vector4] = []
	for c_idx in 2:
		for f in 6:
			var d := cube_dirs[6 + f]
			ca_reqs.append(Vector4(d.x, d.y, d.z, float(c_idx)))
			var mapped := _eval_cube_face_uv(d)
			ca_exp.append(_eval_sample_2d(ca_faces[c_idx * 6 + mapped["face"]], 4, 4, mapped["u"], mapped["v"], false))
	# Cube array layer rounding and clamping.
	for extra_layer in [-1.0, 0.25, 0.75, 5.0]:
		var d := cube_dirs[6]
		ca_reqs.append(Vector4(d.x, d.y, d.z, extra_layer))
		var mapped := _eval_cube_face_uv(d)
		var cl_idx := _eval_array_layer(extra_layer, 2)
		ca_exp.append(_eval_sample_2d(ca_faces[cl_idx * 6 + mapped["face"]], 4, 4, mapped["u"], mapped["v"], false))

	_dispatch_req_sample(sh_ca, pipe_ca, samp, tex_ca, ca_reqs, 16, func(actual: PackedByteArray) -> void:
		for i in ca_reqs.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, ca_exp[i], EXACT_TOL):
				_record_case_error("cube_array_%d" % i, _fmt_v4(got), _fmt_v4(ca_exp[i]))
	)

	# 2D array (4 layers): exact, fractional rounding (away from .5 ties), and out-of-range clamping.
	var arr_layers: Array[PackedByteArray] = []
	for l in 4:
		arr_layers.append(_make_face_rgba8(l))
	var tf_arr := RDTextureFormat.new()
	tf_arr.width = 4
	tf_arr.height = 4
	tf_arr.array_layers = 4
	tf_arr.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	tf_arr.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf_arr.usage_bits = SAMPLE_USAGE
	var tex_arr := _keep(_rd.texture_create(tf_arr, RDTextureView.new(), arr_layers))

	var arr_layer_coords: Array[float] = [-2.0, -0.6, 0.0, 0.25, 0.75, 1.0, 1.25, 1.75, 2.0, 2.25, 2.75, 3.0, 3.6, 10.0]
	var arr_reqs: Array[Vector4] = []
	var arr_exp: Array[Vector4] = []
	for lf in arr_layer_coords:
		arr_reqs.append(Vector4(0.375, 0.625, lf, 0.0))
		var li := _eval_array_layer(lf, 4)
		arr_exp.append(_eval_sample_2d(arr_layers[li], 4, 4, 0.375, 0.625, false))
	_dispatch_req_sample(sh_arr, pipe_arr, samp, tex_arr, arr_reqs, 16, func(actual: PackedByteArray) -> void:
		for i in arr_layer_coords.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, arr_exp[i], EXACT_TOL):
				_record_case_error("array2d_layer_%.2f" % arr_layer_coords[i], _fmt_v4(got), _fmt_v4(arr_exp[i]))
	)


# ---------------------------------------------------------------------------
# 11. separate_samplers: one texture with several samplers, an array of
#     samplers with constant indices, one sampler for several textures.
# ---------------------------------------------------------------------------

func _check_separate_samplers() -> void:
	var shader := _load_shader("res://separate_samplers.glsl")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader))

	var bytes_a := _make_pattern_rgba8(4, 4, 1)
	var bytes_b := _make_pattern_rgba8(4, 4, 6)
	var tf := RDTextureFormat.new()
	tf.width = 4
	tf.height = 4
	tf.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf.usage_bits = SAMPLE_USAGE
	var tex_a := _keep(_rd.texture_create(tf, RDTextureView.new(), [bytes_a]))
	var tex_b := _keep(_rd.texture_create(tf, RDTextureView.new(), [bytes_b]))

	var st_near := RDSamplerState.new()
	st_near.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_near.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_near.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_near.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st_near.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	var samp_near := _keep(_rd.sampler_create(st_near))

	var st_lin := RDSamplerState.new()
	st_lin.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_lin.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_lin.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_lin.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st_lin.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	var samp_lin := _keep(_rd.sampler_create(st_lin))

	var st_arr0 := RDSamplerState.new()
	st_arr0.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_arr0.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_arr0.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_arr0.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st_arr0.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	var samp_arr0 := _keep(_rd.sampler_create(st_arr0))

	var st_arr1 := RDSamplerState.new()
	st_arr1.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_arr1.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_arr1.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_arr1.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT
	st_arr1.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT
	var samp_arr1 := _keep(_rd.sampler_create(st_arr1))

	var out_buf := _keep(_rd.storage_buffer_create(8 * 16))
	var uset := _keep(_rd.uniform_set_create([
		_u_tex(0, tex_a),
		_u_tex(1, tex_b),
		_u_sampler(2, [samp_near]),
		_u_sampler(3, [samp_lin]),
		_u_sampler(4, [samp_arr0, samp_arr1, samp_lin]),
		_u_storage(5, out_buf),
	], shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	var u_f := 1.75 / 4.0
	var v_f := 2.25 / 4.0
	var u_n := -0.375
	var v_n := 0.375
	var exp_vals: Array[Vector4] = [
		_eval_sample_2d(bytes_a, 4, 4, u_f, v_f, false),
		_eval_sample_2d(bytes_a, 4, 4, u_f, v_f, true),
		_eval_sample_2d(bytes_a, 4, 4, u_n, v_n, false, RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT, RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT),
		_eval_sample_2d(bytes_a, 4, 4, u_n, v_n, false, RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT, RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT),
		_eval_sample_2d(bytes_a, 4, 4, u_f, v_f, true),
		_eval_sample_2d(bytes_b, 4, 4, u_f, v_f, true),
		_eval_sample_2d(bytes_b, 4, 4, u_f, v_f, false),
		_eval_sample_2d(bytes_b, 4, 4, u_n, v_n, false, RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT, RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT),
	]
	var tols: Array[float] = [EXACT_TOL, LINEAR_TOL, EXACT_TOL, EXACT_TOL, LINEAR_TOL, LINEAR_TOL, EXACT_TOL, EXACT_TOL]
	var names: Array[String] = [
		"texA_near", "texA_lin",
		"arr0_repeat", "arr1_mirror", "arr2_lin",
		"texB_lin", "texB_near", "texB_arr0",
	]
	_queue_buf_readback(out_buf, func(actual: PackedByteArray) -> void:
		for i in exp_vals.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_vals[i], tols[i]):
				_record_case_error(names[i], _fmt_v4(got), _fmt_v4(exp_vals[i]))
	)


# ---------------------------------------------------------------------------
# 12. integer_textures: nearest sampling of uint and sint textures.
# ---------------------------------------------------------------------------

func _make_uint32_mip(w: int, h: int, base: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(w * h * 16)
	for y in h:
		for x in w:
			var idx := y * w + x
			var off := idx * 16
			var r := (base + idx * 17) & 0xFFFFFFFF
			var g := (0x80000000 + base * 100 + idx * 97) & 0xFFFFFFFF
			var b := (0xFFFFFFFF - idx * 31 - base) & 0xFFFFFFFF
			var a := 0 if idx == 0 else ((idx * 1000003 + base) & 0xFFFFFFFF)
			out.encode_u32(off + 0, r)
			out.encode_u32(off + 4, g)
			out.encode_u32(off + 8, b)
			out.encode_u32(off + 12, a)
	return out


func _make_sint32_mip(w: int, h: int, base: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(w * h * 16)
	for y in h:
		for x in w:
			var idx := y * w + x
			var off := idx * 16
			var r := -2147483648 + idx * 1000 + base
			var g := -50000 + idx * 7777 - base * 13
			var b := 2147483647 - idx * 1000 - base
			var a := -1 if (idx & 1) == 0 else (idx * 12345 + base)
			out.encode_s32(off + 0, r)
			out.encode_s32(off + 4, g)
			out.encode_s32(off + 8, b)
			out.encode_s32(off + 12, a)
	return out


func _fetch_int32_grid(bytes: PackedByteArray, w: int, h: int, u: float, v: float, wrap_u: RenderingDevice.SamplerRepeatMode, wrap_v: RenderingDevice.SamplerRepeatMode, is_signed: bool) -> Array[int]:
	var ix := _eval_wrap(int(floor(u * float(w))), w, wrap_u)
	var iy := _eval_wrap(int(floor(v * float(h))), h, wrap_v)
	var off := (iy * w + ix) * 16
	if is_signed:
		return [
			bytes.decode_s32(off + 0),
			bytes.decode_s32(off + 4),
			bytes.decode_s32(off + 8),
			bytes.decode_s32(off + 12),
		]
	return [
		bytes.decode_u32(off + 0),
		bytes.decode_u32(off + 4),
		bytes.decode_u32(off + 8),
		bytes.decode_u32(off + 12),
	]


func _check_integer_textures() -> void:
	if OS.has_feature("web"):
		_current_skip = "WGSL cannot sample integer textures, only fetch texels"
		return

	var sh_u := _load_shader("res://sample_2d_uint_lod.glsl")
	var sh_s := _load_shader("res://sample_2d_sint_lod.glsl")
	if not sh_u.is_valid() or not sh_s.is_valid():
		return
	var pipe_u := _keep(_rd.compute_pipeline_create(sh_u))
	var pipe_s := _keep(_rd.compute_pipeline_create(sh_s))

	var u_m0 := _make_uint32_mip(4, 4, 1)
	var u_m1 := _make_uint32_mip(2, 2, 50)
	var u_all := PackedByteArray()
	u_all.append_array(u_m0)
	u_all.append_array(u_m1)
	var tf_u := RDTextureFormat.new()
	tf_u.width = 4
	tf_u.height = 4
	tf_u.mipmaps = 2
	tf_u.format = RenderingDevice.DATA_FORMAT_R32G32B32A32_UINT
	tf_u.usage_bits = SAMPLE_USAGE
	var tex_u := _keep(_rd.texture_create(tf_u, RDTextureView.new(), [u_all]))

	var s_m0 := _make_sint32_mip(4, 4, 1)
	var s_m1 := _make_sint32_mip(2, 2, 50)
	var s_all := PackedByteArray()
	s_all.append_array(s_m0)
	s_all.append_array(s_m1)
	var tf_s := RDTextureFormat.new()
	tf_s.width = 4
	tf_s.height = 4
	tf_s.mipmaps = 2
	tf_s.format = RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT
	tf_s.usage_bits = SAMPLE_USAGE
	var tex_s := _keep(_rd.texture_create(tf_s, RDTextureView.new(), [s_all]))

	# Off-centre nearest positions (avoiding 0.5 boundary), out-of-range coords, and mip 1.
	var reqs: Array[Vector4] = [
		Vector4(0.125, 0.125, 0.0, 0.0),   # (0, 0) centre
		Vector4(1.75 / 4.0, 2.25 / 4.0, 0.0, 0.0), # nearest -> (1, 2)
		Vector4(2.25 / 4.0, 1.75 / 4.0, 0.0, 0.0), # nearest -> (2, 1)
		Vector4(-0.375, 1.125, 0.0, 0.0),  # wrap u < 0, v > 1
		Vector4(1.375, -0.625, 0.0, 0.0),  # wrap u > 1, v < 0
		Vector4(0.25, 0.75, 1.0, 0.0),     # mip 1 (2x2): (0, 1)
		Vector4(0.75, 0.25, 1.0, 0.0),     # mip 1 (2x2): (1, 0)
	]

	var st := RDSamplerState.new()
	st.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	st.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT
	st.min_lod = 0.0
	st.max_lod = 4.0
	var samp := _keep(_rd.sampler_create(st))

	var exp_u: Array = []
	var exp_s: Array = []
	for r in reqs:
		var is_m1 := r.z > 0.5
		var w := 2 if is_m1 else 4
		exp_u.append(_fetch_int32_grid(u_m1 if is_m1 else u_m0, w, w, r.x, r.y, RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT, RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT, false))
		exp_s.append(_fetch_int32_grid(s_m1 if is_m1 else s_m0, w, w, r.x, r.y, RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT, RenderingDevice.SAMPLER_REPEAT_MODE_MIRRORED_REPEAT, true))

	_dispatch_req_sample(sh_u, pipe_u, samp, tex_u, reqs, 16, func(actual: PackedByteArray) -> void:
		for i in reqs.size():
			var got: Array[int] = [
				actual.decode_u32(i * 16 + 0),
				actual.decode_u32(i * 16 + 4),
				actual.decode_u32(i * 16 + 8),
				actual.decode_u32(i * 16 + 12),
			]
			var want: Array = exp_u[i]
			if got != want:
				_record_case_error("uint_%d" % i, str(got), str(want))
	)

	_dispatch_req_sample(sh_s, pipe_s, samp, tex_s, reqs, 16, func(actual: PackedByteArray) -> void:
		for i in reqs.size():
			var got: Array[int] = [
				actual.decode_s32(i * 16 + 0),
				actual.decode_s32(i * 16 + 4),
				actual.decode_s32(i * 16 + 8),
				actual.decode_s32(i * 16 + 12),
			]
			var want: Array = exp_s[i]
			if got != want:
				_record_case_error("sint_%d" % i, str(got), str(want))
	)


# ---------------------------------------------------------------------------
# 13. unnormalized: unnormalized_uvw on a non-square 8x4 texture.
#     Skipped on the web because WebGPU samplers require normalized coordinates.
# ---------------------------------------------------------------------------

func _check_unnormalized() -> void:
	if OS.has_feature("web"):
		_current_skip = "WebGPU samplers require normalized coordinates"
		return

	var shader := _load_shader("res://sample_2d_lod.glsl")
	if not shader.is_valid():
		return
	var pipe := _keep(_rd.compute_pipeline_create(shader))

	# Non-square 8x4 single-mip texture so normalized coords would fail immediately.
	var bytes := _make_pattern_rgba8(8, 4, 2)
	var tf := RDTextureFormat.new()
	tf.width = 8
	tf.height = 4
	tf.mipmaps = 1
	tf.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	tf.usage_bits = SAMPLE_USAGE
	var tex := _keep(_rd.texture_create(tf, RDTextureView.new(), [bytes]))

	# Nearest + CLAMP_TO_EDGE.
	var st_n := RDSamplerState.new()
	st_n.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_n.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_n.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_n.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st_n.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st_n.min_lod = 0.0
	st_n.max_lod = 0.0
	st_n.unnormalized_uvw = true
	var samp_n := _keep(_rd.sampler_create(st_n))

	var reqs_n: Array[Vector4] = [
		Vector4(0.5, 0.5, 0.0, 0.0),
		Vector4(5.25, 2.75, 0.0, 0.0),
		Vector4(7.5, 3.5, 0.0, 0.0),
		Vector4(-1.5, 1.5, 0.0, 0.0),
		Vector4(10.5, 5.5, 0.0, 0.0),
	]
	var exp_n: Array[Vector4] = []
	for r in reqs_n:
		exp_n.append(_eval_sample_2d(
			bytes, 8, 4, r.x, r.y, false,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
			false,
			true
		))
	_dispatch_req_sample(shader, pipe, samp_n, tex, reqs_n, 16, func(actual: PackedByteArray) -> void:
		for i in reqs_n.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_n[i], EXACT_TOL):
				_record_case_error("unnorm_nearest_%d" % i, _fmt_v4(got), _fmt_v4(exp_n[i]))
	)

	# Linear + CLAMP_TO_EDGE (exact 1/4 and 1/2 weights in texel units).
	var st_l := RDSamplerState.new()
	st_l.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_l.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	st_l.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_l.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st_l.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	st_l.min_lod = 0.0
	st_l.max_lod = 0.0
	st_l.unnormalized_uvw = true
	var samp_l := _keep(_rd.sampler_create(st_l))

	var reqs_l: Array[Vector4] = [
		Vector4(1.75, 1.25, 0.0, 0.0),
		Vector4(4.0, 2.0, 0.0, 0.0),
		Vector4(6.25, 2.75, 0.0, 0.0),
	]
	var exp_l: Array[Vector4] = []
	for r in reqs_l:
		exp_l.append(_eval_sample_2d(
			bytes, 8, 4, r.x, r.y, true,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE,
			RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
			false,
			true
		))
	_dispatch_req_sample(shader, pipe, samp_l, tex, reqs_l, 16, func(actual: PackedByteArray) -> void:
		for i in reqs_l.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_l[i], LINEAR_TOL):
				_record_case_error("unnorm_linear_%d" % i, _fmt_v4(got), _fmt_v4(exp_l[i]))
	)

	# Nearest + CLAMP_TO_BORDER (FLOAT_OPAQUE_WHITE).
	var st_b := RDSamplerState.new()
	st_b.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_b.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_b.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	st_b.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
	st_b.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER
	st_b.border_color = RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_WHITE
	st_b.min_lod = 0.0
	st_b.max_lod = 0.0
	st_b.unnormalized_uvw = true
	var samp_b := _keep(_rd.sampler_create(st_b))

	var reqs_b: Array[Vector4] = [
		Vector4(-0.5, 1.5, 0.0, 0.0),
		Vector4(8.5, 1.5, 0.0, 0.0),
		Vector4(3.5, 2.5, 0.0, 0.0),
	]
	var exp_b: Array[Vector4] = []
	for r in reqs_b:
		exp_b.append(_eval_sample_2d(
			bytes, 8, 4, r.x, r.y, false,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER,
			RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER,
			RenderingDevice.SAMPLER_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
			false,
			true
		))
	_dispatch_req_sample(shader, pipe, samp_b, tex, reqs_b, 16, func(actual: PackedByteArray) -> void:
		for i in reqs_b.size():
			var got := _decode_vec4(actual, i)
			if not _v4_close(got, exp_b[i], EXACT_TOL):
				_record_case_error("unnorm_border_%d" % i, _fmt_v4(got), _fmt_v4(exp_b[i]))
	)
