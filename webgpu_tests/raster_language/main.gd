extends Node
## RenderingDevice raster shader and pipeline state checks.
## Runs small vertex+fragment pipelines into small targets and verifies every
## output pixel or buffer element against fixed expected values from Vulkan / GLSL 4.50.

const COLOR_ATT := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const COLOR_ATT_SAMPLED := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const DEPTH_ATT := RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
const SAMPLE_UPLOAD := (
	RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const STORAGE_READBACK := (
	RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)

# Small tolerance for hardware sub-pixel barycentric quantization in interpolation
# and depth interpolation where Vulkan leaves rounding freedom.
const INTERP_TOL := 1e-4

var _rd: RenderingDevice
var _resources: Array[RID] = []
var _failed_checks: Array[String] = []
var _current_name := ""
var _current_error := ""
var _current_skip := ""
var _pending := 0
var _expected_count := 0
var _check_done := false


func _ready() -> void:
	if RenderingServer.get_rendering_device() == null:
		print("Raster language check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "vertex_builtins", "fn": _check_vertex_builtins},
		{"name": "interpolation", "fn": _check_interpolation},
		{"name": "varying_packing", "fn": _check_varying_packing},
		{"name": "varying_components", "fn": _check_varying_components},
		{"name": "frag_coord", "fn": _check_frag_coord},
		{"name": "front_facing", "fn": _check_front_facing},
		{"name": "frag_depth", "fn": _check_frag_depth},
		{"name": "early_fragment_tests", "fn": _check_early_fragment_tests},
		{"name": "discard", "fn": _check_discard},
		{"name": "multiple_targets", "fn": _check_multiple_targets},
		{"name": "derivatives", "fn": _check_derivatives},
		{"name": "implicit_lod", "fn": _check_implicit_lod},
		{"name": "point_list", "fn": _check_point_list},
		{"name": "clip_and_viewport", "fn": _check_clip_and_viewport},
		{"name": "vertex_reads", "fn": _check_vertex_reads},
		{"name": "y_orientation", "fn": _check_y_orientation},
	]

	for check in checks:
		_current_name = check["name"]
		_current_error = ""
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
		print("Raster language check: passed")
	else:
		print("Raster language check: FAILED (%s)" % ", ".join(_failed_checks))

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


func _record_error(got: String, expected_text: String) -> void:
	if _current_error.is_empty():
		_current_error = "%s expected %s" % [got, expected_text]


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
	var spirv := file.get_spirv()
	if spirv == null:
		_record_error("null SPIR-V for " + path, "compiled SPIR-V")
		return RID()
	return _keep(_rd.shader_create_from_spirv(spirv))


func _tex_2d(w: int, h: int, fmt_id: RenderingDevice.DataFormat, usage: int, mipmaps: int = 1, data: Array[PackedByteArray] = []) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = w
	fmt.height = h
	fmt.mipmaps = mipmaps
	fmt.format = fmt_id
	fmt.usage_bits = usage
	return _keep(_rd.texture_create(fmt, RDTextureView.new(), data))


func _nearest_sampler(repeat: bool = false) -> RID:
	var state := RDSamplerState.new()
	state.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.min_lod = 0.0
	state.max_lod = 16.0
	if repeat:
		state.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
		state.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_REPEAT
	else:
		state.repeat_u = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
		state.repeat_v = RenderingDevice.SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE
	return _keep(_rd.sampler_create(state))


func _uniform_storage_buffer(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _uniform_uniform_buffer(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_UNIFORM_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _uniform_sampler_tex(binding: int, sampler: RID, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
	u.binding = binding
	u.add_id(sampler)
	u.add_id(tex)
	return u


func _uniform_image(binding: int, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
	u.binding = binding
	u.add_id(tex)
	return u


func _zero_bytes(n: int) -> PackedByteArray:
	var b := PackedByteArray()
	b.resize(n)
	b.fill(0)
	return b


func _pack_ivec4(a: int, b: int, c: int, d: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_s32(0, a)
	out.encode_s32(4, b)
	out.encode_s32(8, c)
	out.encode_s32(12, d)
	return out


func _pack_vec4(a: float, b: float, c: float, d: float) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_float(0, a)
	out.encode_float(4, b)
	out.encode_float(8, c)
	out.encode_float(12, d)
	return out


func _make_pipeline(
	shader: RID,
	fb_fmt: int,
	color_count: int = 1,
	primitive: RenderingDevice.RenderPrimitive = RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
	vertex_fmt: int = RenderingDevice.INVALID_ID,
	rast: RDPipelineRasterizationState = null,
	ds: RDPipelineDepthStencilState = null,
	bs: RDPipelineColorBlendState = null
) -> RID:
	var r_state := rast
	if r_state == null:
		r_state = RDPipelineRasterizationState.new()
		r_state.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var d_state := ds if ds != null else RDPipelineDepthStencilState.new()
	var b_state := bs
	if b_state == null:
		b_state = RDPipelineColorBlendState.new()
		for _i in color_count:
			b_state.attachments.append(RDPipelineColorBlendStateAttachment.new())
	return _keep(_rd.render_pipeline_create(
		shader, fb_fmt, vertex_fmt, primitive,
		r_state, RDPipelineMultisampleState.new(), d_state, b_state
	))


func _make_vertex_format(fmt_id: RenderingDevice.DataFormat, stride: int) -> int:
	var attr := RDVertexAttribute.new()
	attr.location = 0
	attr.offset = 0
	attr.format = fmt_id
	attr.stride = stride
	attr.frequency = RenderingDevice.VERTEX_FREQUENCY_VERTEX
	return _rd.vertex_format_create([attr])


func _make_vertex_array_vec2(points: Array[Vector2], vertex_fmt: int) -> RID:
	var data := PackedByteArray()
	data.resize(points.size() * 8)
	for i in points.size():
		data.encode_float(i * 8 + 0, points[i].x)
		data.encode_float(i * 8 + 4, points[i].y)
	var vbuf := _keep(_rd.vertex_buffer_create(data.size(), data))
	return _keep(_rd.vertex_array_create(points.size(), vertex_fmt, [vbuf]))


func _make_vertex_array_vec3(points: Array[Vector3], vertex_fmt: int) -> RID:
	var data := PackedByteArray()
	data.resize(points.size() * 12)
	for i in points.size():
		data.encode_float(i * 12 + 0, points[i].x)
		data.encode_float(i * 12 + 4, points[i].y)
		data.encode_float(i * 12 + 8, points[i].z)
	var vbuf := _keep(_rd.vertex_buffer_create(data.size(), data))
	return _keep(_rd.vertex_array_create(points.size(), vertex_fmt, [vbuf]))


func _make_index_array_u16(indices: Array[int], use_restart: bool = false) -> RID:
	var data := PackedByteArray()
	data.resize(indices.size() * 2)
	for i in indices.size():
		data.encode_u16(i * 2, indices[i] & 0xFFFF)
	var ibuf := _keep(_rd.index_buffer_create(
		indices.size(), RenderingDevice.INDEX_BUFFER_FORMAT_UINT16, data, use_restart
	))
	return _keep(_rd.index_array_create(ibuf, 0, indices.size()))


func _expect_rgba8(tex: RID, w: int, h: int, expected_bytes: PackedByteArray, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, 0, _on_rgba8_readback.bind(w, h, expected_bytes, tag))
	if err != OK:
		_pending -= 1
		_record_error("texture readback error %d" % err, "OK")


func _on_rgba8_readback(actual: PackedByteArray, w: int, h: int, expected_bytes: PackedByteArray, tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	if actual.size() != expected_bytes.size():
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_bytes.size())
	elif actual != expected_bytes:
		for py in h:
			var found := false
			for px in w:
				var off := (py * w + px) * 4
				if (
					actual[off] != expected_bytes[off]
					or actual[off + 1] != expected_bytes[off + 1]
					or actual[off + 2] != expected_bytes[off + 2]
					or actual[off + 3] != expected_bytes[off + 3]
				):
					_record_error(
						"%s(%d,%d): (%d,%d,%d,%d)" % [
							prefix, px, py,
							actual[off], actual[off + 1], actual[off + 2], actual[off + 3]
						],
						"(%d,%d,%d,%d)" % [
							expected_bytes[off], expected_bytes[off + 1],
							expected_bytes[off + 2], expected_bytes[off + 3]
						]
					)
					found = true
					break
			if found:
				break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _expect_f32_tex(tex: RID, w: int, h: int, channels: int, expected_vals: PackedFloat32Array, tol: float = 0.0, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, 0, _on_f32_readback.bind(w, h, channels, expected_vals, tol, tag))
	if err != OK:
		_pending -= 1
		_record_error("texture readback error %d" % err, "OK")


func _on_f32_readback(actual: PackedByteArray, w: int, h: int, channels: int, expected_vals: PackedFloat32Array, tol: float, tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	var expected_size := w * h * channels * 4
	if actual.size() != expected_size:
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_size)
	else:
		for py in h:
			var found := false
			for px in w:
				var base_idx := (py * w + px) * channels
				for ch in channels:
					var idx := base_idx + ch
					var got := actual.decode_float(idx * 4)
					var want := expected_vals[idx]
					var bad := is_nan(got) or is_inf(got)
					if not bad:
						if tol == 0.0:
							bad = got != want
						else:
							bad = absf(got - want) > tol
					if bad:
						if tol == 0.0:
							_record_error("%s(%d,%d)[%d]: %.6f" % [prefix, px, py, ch, got], "%.6f" % want)
						else:
							_record_error("%s(%d,%d)[%d]: %.6f" % [prefix, px, py, ch, got], "%.6f (tol %.6f)" % [want, tol])
						found = true
						break
				if found:
					break
			if found:
				break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _expect_s32_tex(tex: RID, w: int, h: int, channels: int, expected_vals: PackedInt32Array, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, 0, _on_s32_readback.bind(w, h, channels, expected_vals, tag))
	if err != OK:
		_pending -= 1
		_record_error("texture readback error %d" % err, "OK")


func _on_s32_readback(actual: PackedByteArray, w: int, h: int, channels: int, expected_vals: PackedInt32Array, tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	var expected_size := w * h * channels * 4
	if actual.size() != expected_size:
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_size)
	else:
		for py in h:
			var found := false
			for px in w:
				var base_idx := (py * w + px) * channels
				for ch in channels:
					var idx := base_idx + ch
					var got := actual.decode_s32(idx * 4)
					var want := expected_vals[idx]
					if got != want:
						_record_error("%s(%d,%d)[%d]: %d" % [prefix, px, py, ch, got], "%d" % want)
						found = true
						break
				if found:
					break
			if found:
				break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _expect_u32_tex(tex: RID, w: int, h: int, channels: int, expected_vals: Array[int], tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, 0, _on_u32_tex_readback.bind(w, h, channels, expected_vals, tag))
	if err != OK:
		_pending -= 1
		_record_error("texture readback error %d" % err, "OK")


func _on_u32_tex_readback(actual: PackedByteArray, w: int, h: int, channels: int, expected_vals: Array[int], tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	var expected_size := w * h * channels * 4
	if actual.size() != expected_size:
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_size)
	else:
		for py in h:
			var found := false
			for px in w:
				var base_idx := (py * w + px) * channels
				for ch in channels:
					var idx := base_idx + ch
					var got := actual.decode_u32(idx * 4)
					var want := expected_vals[idx] & 0xFFFFFFFF
					if got != want:
						_record_error("%s(%d,%d)[%d]: 0x%08x (%d)" % [prefix, px, py, ch, got, got], "0x%08x (%d)" % [want, want])
						found = true
						break
				if found:
					break
			if found:
				break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _expect_u32_buf(buf: RID, expected_vals: Array[int], tag: String = "") -> void:
	if not buf.is_valid():
		_record_error("invalid buffer", "valid buffer")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.buffer_get_data_async(buf, _on_u32_buf_readback.bind(expected_vals, tag))
	if err != OK:
		_pending -= 1
		_record_error("buffer readback error %d" % err, "OK")


func _on_u32_buf_readback(actual: PackedByteArray, expected_vals: Array[int], tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	var expected_size := expected_vals.size() * 4
	if actual.size() != expected_size:
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_size)
	else:
		for i in expected_vals.size():
			var got := actual.decode_u32(i * 4)
			var want := expected_vals[i] & 0xFFFFFFFF
			if got != want:
				_record_error("%s#%d: 0x%08x (%d)" % [prefix, i, got, got], "0x%08x (%d)" % [want, want])
				break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _set_rgba8_pixel(buf: PackedByteArray, w: int, px: int, py: int, r: int, g: int, b: int, a: int) -> void:
	var off := (py * w + px) * 4
	buf[off + 0] = r
	buf[off + 1] = g
	buf[off + 2] = b
	buf[off + 3] = a


func _fill_rgba8(w: int, h: int, r: int, g: int, b: int, a: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(w * h * 4)
	for i in w * h:
		out[i * 4 + 0] = r
		out[i * 4 + 1] = g
		out[i * 4 + 2] = b
		out[i * 4 + 3] = a
	return out


func _to_s32(v: int) -> int:
	var u := v & 0xFFFFFFFF
	return u - 0x100000000 if u >= 0x80000000 else u


func _float_bits_to_s32(v: float) -> int:
	var b := PackedByteArray()
	b.resize(4)
	b.encode_float(0, v)
	return b.decode_s32(0)


# 1. vertex_builtins
func _check_vertex_builtins() -> void:
	const W := 8
	const H := 4
	var tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://vertex_builtins.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_POINTS)

	var indices: Array[int] = [5, 2, 7, 0]
	var idx_arr := _make_index_array_u16(indices, false)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)

	# Non-indexed instanced draw: 2 instances x 4 vertices -> rows 0..1, cols 0..3.
	var pc0 := _pack_ivec4(0, 10, W, H)
	_rd.draw_list_set_push_constant(dl, pc0, pc0.size())
	_rd.draw_list_draw(dl, false, 2, 4)

	# Indexed instanced draw: 2 instances x [5, 2, 7, 0] -> rows 2..3.
	var pc1 := _pack_ivec4(2, 20, W, H)
	_rd.draw_list_set_push_constant(dl, pc1, pc1.size())
	_rd.draw_list_bind_index_array(dl, idx_arr)
	_rd.draw_list_draw(dl, true, 2, 0)
	_rd.draw_list_end()

	var expected := PackedInt32Array()
	expected.resize(W * H * 4)
	expected.fill(0)
	for inst in 2:
		for v in 4:
			var base := (inst * W + v) * 4
			expected[base + 0] = v
			expected[base + 1] = inst
			expected[base + 2] = 10
			expected[base + 3] = 1
	for inst in 2:
		for v in indices:
			var base := ((2 + inst) * W + v) * 4
			expected[base + 0] = v
			expected[base + 1] = inst
			expected[base + 2] = 20
			expected[base + 3] = 1

	_expect_s32_tex(tex, W, H, 4, expected)


# 2. interpolation
func _check_interpolation() -> void:
	const W := 8
	const H := 8
	var f_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var i_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([f_tex, i_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://interpolation.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt, 2)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL,
		PackedColorArray([Color(0, 0, 0, 0), Color(0, 0, 0, 0)])
	)
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	var exp_f := PackedFloat32Array()
	exp_f.resize(W * H * 4)
	var exp_i := PackedInt32Array()
	exp_i.resize(W * H * 4)
	var flat_u_s32 := _to_s32(0xDEADBEEF)
	var flat_f_bits := _float_bits_to_s32(-3.75)

	for py in H:
		for px in W:
			var u := (float(px) + 0.5) / float(W)
			var v := (float(py) + 0.5) / float(H)
			var b1 := u * 0.5
			var b2 := v * 0.5
			var b0 := 1.0 - b1 - b2
			# Linear (noperspective): b0*0 + b1*4 + b2*8.
			var val_nopersp := 4.0 * b1 + 8.0 * b2
			# Perspective-correct (smooth) with w0=1, w1=4, w2=2.
			var denom := b0 / 1.0 + b1 / 4.0 + b2 / 2.0
			var val_smooth := (b1 * (4.0 / 4.0) + b2 * (8.0 / 2.0)) / denom

			var base := (py * W + px) * 4
			exp_f[base + 0] = val_smooth
			exp_f[base + 1] = val_nopersp
			exp_f[base + 2] = -3.75
			exp_f[base + 3] = 1.0

			exp_i[base + 0] = -123456
			exp_i[base + 1] = flat_u_s32
			exp_i[base + 2] = flat_f_bits
			exp_i[base + 3] = 1

	_expect_f32_tex(f_tex, W, H, 4, exp_f, INTERP_TOL, "float")
	_expect_s32_tex(i_tex, W, H, 4, exp_i, "flat")


# 3. varying_packing
func _check_varying_packing() -> void:
	const W := 4
	const H := 4
	var tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var vals := PackedFloat32Array([
		# packed0: v_f0, v_c12.x, v_c12.y, v_c3
		1.25, 2.5, -3.75, 4.5,
		# v2_and_v3xy: v_v2.x, v_v2.y, v_v3.x, v_v3.y
		-5.25, 6.5, 7.0, -8.25,
		# v3z_and_m0: v_v3.z, m3[0][0..2]
		9.5, 10.0, 11.25, -12.5,
		# m1_and_m2x: m3[1][0..2], m3[2][0]
		13.0, -14.75, 15.5, 16.0,
		# m2yz_and_a0: m3[2][1..2], arr[0].xy
		-17.25, 18.5, 20.0, -21.5,
		# a1_and_a2: arr[1].xy, arr[2].xy
		22.25, 23.75, -24.5, 25.0,
		# blk_a: vec4
		30.5, -31.25, 32.0, 33.75,
		# blk_bc: blk.b.xy, float(blk.c.xy)
		-34.5, 35.25, -100.0, 200.0,
	])
	var ubo := _keep(_rd.uniform_buffer_create(vals.size() * 4, vals.to_byte_array()))

	var shader := _load_shader("res://varying_packing.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt, 1)
	var uset := _keep(_rd.uniform_set_create([_uniform_uniform_buffer(0, ubo)], shader, 0))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	var exp_f := PackedFloat32Array()
	exp_f.resize(W * H * 4)
	for i in vals.size():
		exp_f[i] = vals[i]
	for idx in range(8, 16):
		exp_f[idx * 4 + 0] = 0.0
		exp_f[idx * 4 + 1] = 0.0
		exp_f[idx * 4 + 2] = 0.0
		exp_f[idx * 4 + 3] = 1.0

	_expect_f32_tex(tex, W, H, 4, exp_f, 0.0)


# 3b. varying_components
func _check_varying_components() -> void:
	const W := 4
	const H := 4

	# Part A & E: vertex writes 3 variables at location 0, fragment reads only plain component 0
	# and writes packed fragment outputs (vec3 at component 0 + float at component 3).
	var tex_partial := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var fb_partial := _keep(_rd.framebuffer_create([tex_partial]))
	var fb_partial_fmt := _rd.framebuffer_get_format(fb_partial)

	var sh_partial := _load_shader("res://varying_components_partial.glsl")
	if not sh_partial.is_valid():
		return
	var pipe_partial := _make_pipeline(sh_partial, fb_partial_fmt, 1)

	var dl_partial := _rd.draw_list_begin(
		fb_partial, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)])
	)
	_rd.draw_list_bind_render_pipeline(dl_partial, pipe_partial)
	_rd.draw_list_draw(dl_partial, false, 1, 3)
	_rd.draw_list_end()

	var exp_partial := PackedFloat32Array()
	exp_partial.resize(W * H * 4)
	for i in W * H:
		exp_partial[i * 4 + 0] = 0.25
		exp_partial[i * 4 + 1] = 0.5
		exp_partial[i * 4 + 2] = 0.75
		exp_partial[i * 4 + 3] = 0.875

	# Part B, C & D: packed noperspective/smooth floats, packed vec2[2] arrays across two locations,
	# and packed flat integers.
	var tex_f := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var tex_i := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT, COLOR_ATT)
	var fb_packed := _keep(_rd.framebuffer_create([tex_f, tex_i]))
	var fb_packed_fmt := _rd.framebuffer_get_format(fb_packed)

	var sh_packed := _load_shader("res://varying_components_packed.glsl")
	if not sh_packed.is_valid():
		return
	var pipe_packed := _make_pipeline(sh_packed, fb_packed_fmt, 2)

	var dl_packed := _rd.draw_list_begin(
		fb_packed, RenderingDevice.DRAW_CLEAR_COLOR_ALL,
		PackedColorArray([Color(0, 0, 0, 0), Color(0, 0, 0, 0)])
	)
	_rd.draw_list_bind_render_pipeline(dl_packed, pipe_packed)
	_rd.draw_list_draw(dl_packed, false, 1, 3)
	_rd.draw_list_end()

	var exp_f := PackedFloat32Array()
	exp_f.resize(W * H * 4)
	var exp_i := PackedInt32Array()
	exp_i.resize(W * H * 4)

	for py in H:
		for px in W:
			var u := (float(px) + 0.5) / float(W)
			var v := (float(py) + 0.5) / float(H)
			var b1 := u * 0.5
			var b2 := v * 0.5
			var b0 := 1.0 - b1 - b2
			var denom := b0 / 1.0 + b1 / 4.0 + b2 / 2.0

			var np0 := b0 * 1.0 + b1 * 5.0 + b2 * 9.0
			var np1 := b0 * 2.0 + b1 * 6.0 + b2 * (-2.0)
			var np2 := b0 * (-4.0) + b1 * 0.0 + b2 * 8.0
			var np3 := b0 * 0.5 + b1 * 4.5 + b2 * 2.5
			var sm0 := (b0 * (0.0 / 1.0) + b1 * (4.0 / 4.0) + b2 * (8.0 / 2.0)) / denom
			var sm2 := (b0 * (3.0 / 1.0) + b1 * (7.0 / 4.0) + b2 * (-1.0 / 2.0)) / denom

			var base := (py * W + px) * 4
			if py == 0:
				exp_f[base + 0] = np0
				exp_f[base + 1] = np1
				exp_f[base + 2] = np2
				exp_f[base + 3] = np3
			elif py == 1:
				exp_f[base + 0] = sm0
				exp_f[base + 1] = sm2
				exp_f[base + 2] = np0
				exp_f[base + 3] = np3
			elif py == 2:
				exp_f[base + 0] = 11.5
				exp_f[base + 1] = -12.25
				exp_f[base + 2] = 21.25
				exp_f[base + 3] = -22.5
			else:
				exp_f[base + 0] = 13.75
				exp_f[base + 1] = -14.5
				exp_f[base + 2] = 23.5
				exp_f[base + 3] = -24.75

			exp_i[base + 0] = -17
			exp_i[base + 1] = 42
			exp_i[base + 2] = -999
			exp_i[base + 3] = 123456

	_expect_f32_tex(tex_partial, W, H, 4, exp_partial, 0.0, "partial_and_frag_out")
	_expect_f32_tex(tex_f, W, H, 4, exp_f, INTERP_TOL, "packed_float")
	_expect_s32_tex(tex_i, W, H, 4, exp_i, "packed_flat_int")


# 4. frag_coord
func _check_frag_coord() -> void:
	const W := 8
	const H := 8
	var tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://frag_coord.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt, 1)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	var exp_f := PackedFloat32Array()
	exp_f.resize(W * H * 4)
	for py in H:
		for px in W:
			var cx := float(px) + 0.5
			var cy := float(py) + 0.5
			var b1 := cx / float(W * 2)
			var b2 := cy / float(H * 2)
			var z := 0.125 + 0.5 * b1 + 0.25 * b2
			var base := (py * W + px) * 4
			exp_f[base + 0] = cx
			exp_f[base + 1] = cy
			exp_f[base + 2] = z
			exp_f[base + 3] = 1.0

	# Depth interpolation has minor precision rounding on some GPUs; xy and w are exact.
	_expect_f32_tex(tex, W, H, 4, exp_f, INTERP_TOL)


# 5. front_facing
func _check_front_facing() -> void:
	const W := 8
	const H := 4
	var tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://front_facing.glsl")
	if not shader.is_valid():
		return

	var configs: Array[Dictionary] = [
		{"ff": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE, "cull": RenderingDevice.POLYGON_CULL_DISABLED},
		{"ff": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE, "cull": RenderingDevice.POLYGON_CULL_BACK},
		{"ff": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE, "cull": RenderingDevice.POLYGON_CULL_FRONT},
		{"ff": RenderingDevice.POLYGON_FRONT_FACE_COUNTER_CLOCKWISE, "cull": RenderingDevice.POLYGON_CULL_DISABLED},
		{"ff": RenderingDevice.POLYGON_FRONT_FACE_COUNTER_CLOCKWISE, "cull": RenderingDevice.POLYGON_CULL_BACK},
		{"ff": RenderingDevice.POLYGON_FRONT_FACE_COUNTER_CLOCKWISE, "cull": RenderingDevice.POLYGON_CULL_FRONT},
	]
	var pipes: Array[RID] = []
	for cfg in configs:
		var rast := RDPipelineRasterizationState.new()
		rast.front_face = cfg["ff"]
		rast.cull_mode = cfg["cull"]
		pipes.append(_make_pipeline(shader, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, rast))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	for col in configs.size():
		_rd.draw_list_bind_render_pipeline(dl, pipes[col])
		var pc := _pack_ivec4(col, W, H, 0)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 6)
	_rd.draw_list_end()

	var expected := PackedInt32Array()
	expected.resize(W * H * 4)
	expected.fill(0)
	for col in configs.size():
		var ff: int = configs[col]["ff"]
		var cull: int = configs[col]["cull"]
		for tri in 2:
			# tri == 0 is CW in framebuffer space (y down), tri == 1 is CCW.
			var is_front := (tri == 0) if (ff == RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE) else (tri == 1)
			var culled := (cull == RenderingDevice.POLYGON_CULL_FRONT and is_front) or (cull == RenderingDevice.POLYGON_CULL_BACK and not is_front)
			if not culled:
				var base := (tri * W + col) * 4
				expected[base + 0] = 1 if is_front else 0
				expected[base + 1] = tri + 1
				expected[base + 2] = 0
				expected[base + 3] = 1

	_expect_s32_tex(tex, W, H, 4, expected)


# 6. frag_depth
func _check_frag_depth() -> void:
	const W := 4
	const H := 4

	# Part A: gl_FragDepth with LESS then GREATER depth tests.
	var col_a := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var dep_a := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_ATT)
	var fb_a := _keep(_rd.framebuffer_create([col_a, dep_a]))
	var fb_a_fmt := _rd.framebuffer_get_format(fb_a)

	var sh_depth := _load_shader("res://frag_depth.glsl")
	if not sh_depth.is_valid():
		return

	var ds_less := RDPipelineDepthStencilState.new()
	ds_less.enable_depth_test = true
	ds_less.enable_depth_write = true
	ds_less.depth_compare_operator = RenderingDevice.COMPARE_OP_LESS
	var pipe_less := _make_pipeline(sh_depth, fb_a_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, ds_less)

	var ds_greater := RDPipelineDepthStencilState.new()
	ds_greater.enable_depth_test = true
	ds_greater.enable_depth_write = true
	ds_greater.depth_compare_operator = RenderingDevice.COMPARE_OP_GREATER
	var pipe_greater := _make_pipeline(sh_depth, fb_a_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, ds_greater)

	var dl_a := _rd.draw_list_begin(
		fb_a, RenderingDevice.DRAW_CLEAR_ALL,
		PackedColorArray([Color(0, 0, 0, 0)]), 0.5, 0
	)
	_rd.draw_list_bind_render_pipeline(dl_a, pipe_less)
	var pc0 := _pack_ivec4(0, 0, 0, 0)
	_rd.draw_list_set_push_constant(dl_a, pc0, pc0.size())
	_rd.draw_list_draw(dl_a, false, 1, 3)

	_rd.draw_list_bind_render_pipeline(dl_a, pipe_greater)
	var pc1 := _pack_ivec4(1, 0, 0, 0)
	_rd.draw_list_set_push_constant(dl_a, pc1, pc1.size())
	_rd.draw_list_draw(dl_a, false, 1, 3)
	_rd.draw_list_end()

	var row_depths := [0.125, 0.375, 0.625, 0.875]
	var exp_a := PackedFloat32Array()
	exp_a.resize(W * H * 4)
	for py in H:
		for px in W:
			var stored_d := 0.25 if px < 2 else 0.5
			var c := Color(1.0, 0.25, 0.0, 1.0) if px < 2 else Color(0.0, 0.0, 0.0, 0.0)
			if row_depths[py] > stored_d:
				c = Color(0.0, 0.5, 1.0, 1.0)
			var base := (py * W + px) * 4
			exp_a[base + 0] = c.r
			exp_a[base + 1] = c.g
			exp_a[base + 2] = c.b
			exp_a[base + 3] = c.a

	_expect_f32_tex(col_a, W, H, 4, exp_a, 0.0, "frag_depth")


# 6b. early_fragment_tests
func _check_early_fragment_tests() -> void:
	if OS.has_feature("web"):
		_current_skip = "WGSL has no early_fragment_tests qualifier, so occluded fragments still run side effects"
		return

	const W := 4
	const H := 4

	# layout(early_fragment_tests) in; must not run on occluded left half.
	var col_b := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var dep_b := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_ATT)
	var fb_b := _keep(_rd.framebuffer_create([col_b, dep_b]))
	var fb_b_fmt := _rd.framebuffer_get_format(fb_b)

	var sh_occ := _load_shader("res://frag_depth_occluder.glsl")
	var sh_early := _load_shader("res://frag_depth_early.glsl")
	if not sh_occ.is_valid() or not sh_early.is_valid():
		return

	var ds_less := RDPipelineDepthStencilState.new()
	ds_less.enable_depth_test = true
	ds_less.enable_depth_write = true
	ds_less.depth_compare_operator = RenderingDevice.COMPARE_OP_LESS
	var pipe_occ := _make_pipeline(sh_occ, fb_b_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, ds_less)

	var ds_early := RDPipelineDepthStencilState.new()
	ds_early.enable_depth_test = true
	ds_early.enable_depth_write = false
	ds_early.depth_compare_operator = RenderingDevice.COMPARE_OP_LESS
	var pipe_early := _make_pipeline(sh_early, fb_b_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, ds_early)

	var cnt_buf := _keep(_rd.storage_buffer_create(16, _zero_bytes(16)))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, cnt_buf)], sh_early, 0))

	var dl_b := _rd.draw_list_begin(
		fb_b, RenderingDevice.DRAW_CLEAR_ALL,
		PackedColorArray([Color(0, 0, 0, 1)]), 0.5, 0
	)
	_rd.draw_list_bind_render_pipeline(dl_b, pipe_occ)
	_rd.draw_list_draw(dl_b, false, 1, 6)
	_rd.draw_list_bind_render_pipeline(dl_b, pipe_early)
	_rd.draw_list_bind_uniform_set(dl_b, uset, 0)
	_rd.draw_list_draw(dl_b, false, 1, 3)
	_rd.draw_list_end()

	var exp_b := _fill_rgba8(W, H, 0, 0, 0, 255)
	for py in H:
		for px in W:
			if px < 2:
				_set_rgba8_pixel(exp_b, W, px, py, 255, 0, 0, 255)
			else:
				_set_rgba8_pixel(exp_b, W, px, py, 0, 255, 0, 255)

	_expect_rgba8(col_b, W, H, exp_b, "early_color")
	_expect_u32_buf(cnt_buf, [8, 0, 0, 0], "early_counter")


# 7. discard
func _check_discard() -> void:
	const W := 4
	const H := 4
	var col_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var dep_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([col_tex, dep_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var sh_disc := _load_shader("res://discard.glsl")
	var sh_probe := _load_shader("res://discard_probe.glsl")
	if not sh_disc.is_valid() or not sh_probe.is_valid():
		return

	var ds_write := RDPipelineDepthStencilState.new()
	ds_write.enable_depth_test = true
	ds_write.enable_depth_write = true
	ds_write.depth_compare_operator = RenderingDevice.COMPARE_OP_LESS
	var pipe_disc := _make_pipeline(sh_disc, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, ds_write)

	var ds_test := RDPipelineDepthStencilState.new()
	ds_test.enable_depth_test = true
	ds_test.enable_depth_write = false
	ds_test.depth_compare_operator = RenderingDevice.COMPARE_OP_LESS
	var pipe_probe := _make_pipeline(sh_probe, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, ds_test)

	var side_buf := _keep(_rd.storage_buffer_create(64, _zero_bytes(64)))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, side_buf)], sh_disc, 0))

	var clear_col := Color(10.0 / 255.0, 20.0 / 255.0, 30.0 / 255.0, 1.0)
	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([clear_col]), 0.75, 0)
	_rd.draw_list_bind_render_pipeline(dl, pipe_disc)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_draw(dl, false, 1, 3)

	_rd.draw_list_bind_render_pipeline(dl, pipe_probe)
	_rd.draw_list_draw(dl, false, 1, 6)
	_rd.draw_list_end()

	var exp_col := _fill_rgba8(W, H, 10, 20, 30, 255)
	for py in H:
		for px in W:
			if px >= 2:
				_set_rgba8_pixel(exp_col, W, px, py, 200, 100, 50, 255)
			elif py >= 2:
				_set_rgba8_pixel(exp_col, W, px, py, 50, 200, 100, 255)

	var exp_side: Array[int] = []
	for i in 16:
		exp_side.append(i + 100)

	_expect_rgba8(col_tex, W, H, exp_col, "color")
	_expect_u32_buf(side_buf, exp_side, "side_effect")


# 8. multiple_targets
func _check_multiple_targets() -> void:
	const W := 4
	const H := 4
	# Total bytes per sample = 8 + 4 + 8 + 8 = 28 (within WebGPU's 32-byte default limit).
	var t_float := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, COLOR_ATT)
	var t_unorm := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var t_sint := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32_SINT, COLOR_ATT)
	var t_uint := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32_UINT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([t_float, t_unorm, t_sint, t_uint]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://multiple_targets.glsl")
	if not shader.is_valid():
		return

	# Pipeline 0: partial write mask on float (R only), additive blend on unorm only, full write on sint/uint.
	var bs0 := RDPipelineColorBlendState.new()
	var att0_f := RDPipelineColorBlendStateAttachment.new()
	att0_f.write_r = true
	att0_f.write_g = false
	att0_f.write_b = false
	att0_f.write_a = false
	var att0_u := RDPipelineColorBlendStateAttachment.new()
	att0_u.enable_blend = true
	att0_u.src_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att0_u.dst_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att0_u.color_blend_op = RenderingDevice.BLEND_OP_ADD
	att0_u.src_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att0_u.dst_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att0_u.alpha_blend_op = RenderingDevice.BLEND_OP_ADD
	bs0.attachments = [
		att0_f,
		att0_u,
		RDPipelineColorBlendStateAttachment.new(),
		RDPipelineColorBlendStateAttachment.new(),
	]
	var pipe0 := _make_pipeline(shader, fb_fmt, 4, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, null, bs0)

	# Pipeline 1: float and sint completely masked out (write mask = 0), unorm blends again, uint updates.
	var bs1 := RDPipelineColorBlendState.new()
	var att1_masked := RDPipelineColorBlendStateAttachment.new()
	att1_masked.write_r = false
	att1_masked.write_g = false
	att1_masked.write_b = false
	att1_masked.write_a = false
	var att1_masked2 := RDPipelineColorBlendStateAttachment.new()
	att1_masked2.write_r = false
	att1_masked2.write_g = false
	att1_masked2.write_b = false
	att1_masked2.write_a = false
	bs1.attachments = [
		att1_masked,
		att0_u,
		att1_masked2,
		RDPipelineColorBlendStateAttachment.new(),
	]
	var pipe1 := _make_pipeline(shader, fb_fmt, 4, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, null, null, bs1)

	var clear_cols := PackedColorArray([
		Color(1.0, 2.0, 0.0, 0.0),
		Color(40.0 / 255.0, 80.0 / 255.0, 120.0 / 255.0, 1.0),
		Color(0, 0, 0, 0),
		Color(0, 0, 0, 0),
	])
	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, clear_cols)
	_rd.draw_list_bind_render_pipeline(dl, pipe0)
	var pc0 := _pack_ivec4(0, 0, 0, 0)
	_rd.draw_list_set_push_constant(dl, pc0, pc0.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	_rd.draw_list_bind_render_pipeline(dl, pipe1)
	var pc1 := _pack_ivec4(1, 0, 0, 0)
	_rd.draw_list_set_push_constant(dl, pc1, pc1.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	var exp_f := PackedFloat32Array()
	exp_f.resize(W * H * 2)
	var exp_s := PackedInt32Array()
	exp_s.resize(W * H * 2)
	var exp_u: Array[int] = []
	exp_u.resize(W * H * 2)
	for i in W * H:
		# Float target: R written in pass 0 (10.5), G masked out (stays clear 2.0), pass 1 masked out.
		exp_f[i * 2 + 0] = 10.5
		exp_f[i * 2 + 1] = 2.0
		# SINT target: written in pass 0 (-1000, 42), pass 1 completely masked out.
		exp_s[i * 2 + 0] = -1000
		exp_s[i * 2 + 1] = 42
		# UINT target: overwritten by pass 1.
		exp_u[i * 2 + 0] = 0x12345678
		exp_u[i * 2 + 1] = 0xFFFFFFFF

	# UNORM target: clear (40,80,120,255) + pass0 (60,70,30,0) + pass1 (10,20,30,0) = (110,170,180,255).
	var exp_unorm := _fill_rgba8(W, H, 110, 170, 180, 255)

	_expect_f32_tex(t_float, W, H, 2, exp_f, 0.0, "float")
	_expect_rgba8(t_unorm, W, H, exp_unorm, "unorm")
	_expect_s32_tex(t_sint, W, H, 2, exp_s, "sint")
	_expect_u32_tex(t_uint, W, H, 2, exp_u, "uint")


# 9. derivatives
func _check_derivatives() -> void:
	const W := 4
	const H := 4
	var tex_a := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var tex_b := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex_a, tex_b]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://derivatives.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt, 2)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL,
		PackedColorArray([Color(0, 0, 0, 0), Color(0, 0, 0, 0)])
	)
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	var exp_a := PackedFloat32Array()
	exp_a.resize(W * H * 4)
	var exp_b := PackedFloat32Array()
	exp_b.resize(W * H * 4)
	for i in W * H:
		exp_a[i * 4 + 0] = 3.0
		exp_a[i * 4 + 1] = -2.0
		exp_a[i * 4 + 2] = 5.0
		exp_a[i * 4 + 3] = 3.0

		exp_b[i * 4 + 0] = 3.0
		exp_b[i * 4 + 1] = 7.0
		exp_b[i * 4 + 2] = 7.0
		exp_b[i * 4 + 3] = 7.0

	_expect_f32_tex(tex_a, W, H, 4, exp_a, 0.0, "deriv_a")
	_expect_f32_tex(tex_b, W, H, 4, exp_b, 0.0, "deriv_b")


# 10. implicit_lod
func _check_implicit_lod() -> void:
	const W := 12
	const H := 8
	var mip_colors: Array[Array] = [
		[255, 0, 0, 255],    # mip 0: Red
		[0, 255, 0, 255],    # mip 1: Green
		[0, 0, 255, 255],    # mip 2: Blue
		[255, 255, 0, 255],  # mip 3: Yellow
		[0, 255, 255, 255],  # mip 4: Cyan
	]
	var total_px := 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2 + 1 * 1
	var src_bytes := PackedByteArray()
	src_bytes.resize(total_px * 4)
	var off := 0
	for mip in 5:
		var dim := 16 >> mip
		var mc: Array = mip_colors[mip]
		for _i in dim * dim:
			src_bytes[off + 0] = mc[0]
			src_bytes[off + 1] = mc[1]
			src_bytes[off + 2] = mc[2]
			src_bytes[off + 3] = mc[3]
			off += 4

	var src_tex := _tex_2d(16, 16, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, SAMPLE_UPLOAD, 5, [src_bytes])
	var samp := _nearest_sampler(true)

	var dst_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([dst_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://implicit_lod.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt, 1)
	var uset := _keep(_rd.uniform_set_create([_uniform_sampler_tex(0, samp, src_tex)], shader, 0))

	# Six 4x4 tiles aligned on 4-pixel boundaries (so 2x2 quads never cross tiles).
	var tile_expected_mip: Array[int] = [0, 1, 2, 3, 4, 1]

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 1)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	for mode in 6:
		var tx := (mode % 3) * 4
		var ty := (mode / 3) * 4
		_rd.draw_list_enable_scissor(dl, Rect2(tx, ty, 4, 4))
		var pc := _pack_ivec4(mode, 0, 0, 0)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	var exp_bytes := _fill_rgba8(W, H, 0, 0, 0, 255)
	for mode in 6:
		var tx := (mode % 3) * 4
		var ty := (mode / 3) * 4
		var mc: Array = mip_colors[tile_expected_mip[mode]]
		for dy in 4:
			for dx in 4:
				_set_rgba8_pixel(exp_bytes, W, tx + dx, ty + dy, mc[0], mc[1], mc[2], mc[3])

	_expect_rgba8(dst_tex, W, H, exp_bytes)


# 11. point_list
func _check_point_list() -> void:
	const W := 8
	const H := 8
	var tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader("res://point_list.glsl")
	if not shader.is_valid():
		return
	var vfmt := _make_vertex_format(RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, 8)

	var pipe_pts := _make_pipeline(shader, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_POINTS, vfmt)
	var pipe_lines := _make_pipeline(shader, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_LINES, vfmt)
	var pipe_lstrip := _make_pipeline(shader, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_LINESTRIPS, vfmt)
	var pipe_tstrip := _make_pipeline(shader, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLE_STRIPS, vfmt)

	# 1. Points on row 0: pixel centers (1,0), (3,0), (5,0), (7,0).
	var va_pts := _make_vertex_array_vec2([
		Vector2(1.5, 0.5), Vector2(3.5, 0.5), Vector2(5.5, 0.5), Vector2(7.5, 0.5),
	], vfmt)

	# 2. Line list on row 1 (endpoints offset by 0.25 inside diamonds for exact diamond-exit pixels).
	# Segment A: (0.25, 1.5) -> (3.25, 1.5) hits (0,1), (1,1), (2,1).
	# Segment B: (5.25, 1.5) -> (7.25, 1.5) hits (5,1), (6,1).
	var va_lines := _make_vertex_array_vec2([
		Vector2(0.25, 1.5), Vector2(3.25, 1.5),
		Vector2(5.25, 1.5), Vector2(7.25, 1.5),
	], vfmt)

	# 3. Line strip on rows 2..3: (1.25, 2.5) -> (4.5, 2.5) -> (4.5, 4.25).
	# Hits (1,2), (2,2), (3,2), (4,2), (4,3).
	var va_lstrip := _make_vertex_array_vec2([
		Vector2(1.25, 2.5), Vector2(4.5, 2.5), Vector2(4.5, 4.25),
	], vfmt)

	# 4. Non-indexed triangle strip: 3x2 rect [0, 3] x [5, 7] (3+2=5 odd -> no pixel center on diagonal).
	var va_tstrip_nonidx := _make_vertex_array_vec2([
		Vector2(0.0, 5.0), Vector2(3.0, 5.0), Vector2(0.0, 7.0), Vector2(3.0, 7.0),
	], vfmt)

	# 5. Indexed triangle strip: 3x2 rect [4, 7] x [5, 7] (3+2=5 odd, non-sequential index order).
	# Primitive restart is left out because stock Godot 4.7.2 fails draw_list_draw validation for
	# RENDER_PRIMITIVE_TRIANGLE_STRIPS_WITH_RESTART_INDEX (draw_list_bind_index_array never updates
	# index_buffer_uses_restart_indices).
	var va_tstrip_idx := _make_vertex_array_vec2([
		Vector2(7.0, 7.0), Vector2(4.0, 5.0), Vector2(7.0, 5.0), Vector2(4.0, 7.0),
	], vfmt)
	var ia_tstrip_idx := _make_index_array_u16([1, 2, 3, 0], false)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 1)]))

	_rd.draw_list_bind_render_pipeline(dl, pipe_pts)
	_rd.draw_list_bind_vertex_array(dl, va_pts)
	var c_pts := _pack_vec4(1.0, 0.0, 0.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c_pts, c_pts.size())
	_rd.draw_list_draw(dl, false, 1, 0)

	_rd.draw_list_bind_render_pipeline(dl, pipe_lines)
	_rd.draw_list_bind_vertex_array(dl, va_lines)
	var c_lines := _pack_vec4(0.0, 1.0, 0.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c_lines, c_lines.size())
	_rd.draw_list_draw(dl, false, 1, 0)

	_rd.draw_list_bind_render_pipeline(dl, pipe_lstrip)
	_rd.draw_list_bind_vertex_array(dl, va_lstrip)
	var c_lstrip := _pack_vec4(0.0, 0.0, 1.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c_lstrip, c_lstrip.size())
	_rd.draw_list_draw(dl, false, 1, 0)

	_rd.draw_list_bind_render_pipeline(dl, pipe_tstrip)
	_rd.draw_list_bind_vertex_array(dl, va_tstrip_nonidx)
	var c_tstrip := _pack_vec4(1.0, 1.0, 0.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c_tstrip, c_tstrip.size())
	_rd.draw_list_draw(dl, false, 1, 0)

	_rd.draw_list_bind_vertex_array(dl, va_tstrip_idx)
	_rd.draw_list_bind_index_array(dl, ia_tstrip_idx)
	var c_tstrip_idx := _pack_vec4(0.0, 1.0, 1.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c_tstrip_idx, c_tstrip_idx.size())
	_rd.draw_list_draw(dl, true, 1, 0)

	_rd.draw_list_end()

	var exp_bytes := _fill_rgba8(W, H, 0, 0, 0, 255)
	for px in [1, 3, 5, 7]:
		_set_rgba8_pixel(exp_bytes, W, px, 0, 255, 0, 0, 255)
	for px in [0, 1, 2, 5, 6]:
		_set_rgba8_pixel(exp_bytes, W, px, 1, 0, 255, 0, 255)
	for p in [Vector2i(1, 2), Vector2i(2, 2), Vector2i(3, 2), Vector2i(4, 2), Vector2i(4, 3)]:
		_set_rgba8_pixel(exp_bytes, W, p.x, p.y, 0, 0, 255, 255)
	for py in range(5, 7):
		for px in range(0, 3):
			_set_rgba8_pixel(exp_bytes, W, px, py, 255, 255, 0, 255)
		for px in range(4, 7):
			_set_rgba8_pixel(exp_bytes, W, px, py, 0, 255, 255, 255)

	_expect_rgba8(tex, W, H, exp_bytes)


# 12. clip_and_viewport
func _check_clip_and_viewport() -> void:
	const W := 16
	const H := 16
	var tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var sh_base := _load_shader("res://clip_and_viewport.glsl")
	var sh_clip := _load_shader("res://clip_distance.glsl")
	if not sh_base.is_valid() or not sh_clip.is_valid():
		return

	var vfmt := _make_vertex_format(RenderingDevice.DATA_FORMAT_R32G32B32_SFLOAT, 12)
	var pipe_base := _make_pipeline(sh_base, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, vfmt)
	var pipe_clip := _make_pipeline(sh_clip, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, vfmt)

	# Draw 1: oversized XY quad [-1.5, 1.5] clipped to viewport [2, 14) x [2, 14).
	var va_xy := _make_vertex_array_vec3([
		Vector3(-1.5, -1.5, 0.5), Vector3(1.5, -1.5, 0.5), Vector3(-1.5, 1.5, 0.5),
		Vector3(1.5, -1.5, 0.5), Vector3(1.5, 1.5, 0.5), Vector3(-1.5, 1.5, 0.5),
	], vfmt)

	# Draw 2: top half of viewport (y_ndc in [-1, 0], py = 2..7), z tilts from -0.5 at x=-1 to +1.5 at x=+1.
	# z in [0, 1] corresponds to x_ndc in [-0.5, +0.5], i.e. px in [5, 11).
	var va_z := _make_vertex_array_vec3([
		Vector3(-1.0, -1.0, -0.5), Vector3(1.0, -1.0, 1.5), Vector3(-1.0, 0.0, -0.5),
		Vector3(1.0, -1.0, 1.5), Vector3(1.0, 0.0, 1.5), Vector3(-1.0, 0.0, -0.5),
	], vfmt)

	# Draw 3: full-viewport quad clipped by scissor Rect2(4, 6, 8, 4) -> px in [4, 12), py in [6, 10).
	var va_full := _make_vertex_array_vec3([
		Vector3(-1.0, -1.0, 0.5), Vector3(1.0, -1.0, 0.5), Vector3(-1.0, 1.0, 0.5),
		Vector3(1.0, -1.0, 0.5), Vector3(1.0, 1.0, 0.5), Vector3(-1.0, 1.0, 0.5),
	], vfmt)

	# Draw 4: bottom third of viewport (y_ndc in [1/3, 1], py = 10..13), gl_ClipDistance[0] = x_ndc.
	# Clipped where x_ndc < 0 -> drawn for px in [8, 14), py in [10, 14).
	var va_cd := _make_vertex_array_vec3([
		Vector3(-1.0, 1.0 / 3.0, 0.5), Vector3(1.0, 1.0 / 3.0, 0.5), Vector3(-1.0, 1.0, 0.5),
		Vector3(1.0, 1.0 / 3.0, 0.5), Vector3(1.0, 1.0, 0.5), Vector3(-1.0, 1.0, 0.5),
	], vfmt)

	var clear_col := Color(10.0 / 255.0, 10.0 / 255.0, 10.0 / 255.0, 1.0)
	# Clear the full 16x16 target first, then draw into a smaller 12x12 viewport region.
	_rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([clear_col]))
	_rd.draw_list_end()

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_DEFAULT_ALL,
		PackedColorArray(), 1.0, 0, Rect2(2, 2, 12, 12)
	)

	_rd.draw_list_bind_render_pipeline(dl, pipe_base)
	_rd.draw_list_bind_vertex_array(dl, va_xy)
	var c1 := _pack_vec4(40.0 / 255.0, 80.0 / 255.0, 120.0 / 255.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c1, c1.size())
	_rd.draw_list_draw(dl, false, 1, 0)

	_rd.draw_list_bind_vertex_array(dl, va_z)
	var c2 := _pack_vec4(200.0 / 255.0, 50.0 / 255.0, 50.0 / 255.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c2, c2.size())
	_rd.draw_list_draw(dl, false, 1, 0)

	# Scissor coordinates in RenderingDevice are relative to the draw list viewport (2, 2).
	_rd.draw_list_enable_scissor(dl, Rect2(2, 4, 8, 4))
	_rd.draw_list_bind_vertex_array(dl, va_full)
	var c3 := _pack_vec4(50.0 / 255.0, 200.0 / 255.0, 80.0 / 255.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c3, c3.size())
	_rd.draw_list_draw(dl, false, 1, 0)
	_rd.draw_list_disable_scissor(dl)

	_rd.draw_list_bind_render_pipeline(dl, pipe_clip)
	_rd.draw_list_bind_vertex_array(dl, va_cd)
	var c4 := _pack_vec4(240.0 / 255.0, 220.0 / 255.0, 40.0 / 255.0, 1.0)
	_rd.draw_list_set_push_constant(dl, c4, c4.size())
	_rd.draw_list_draw(dl, false, 1, 0)

	_rd.draw_list_end()

	var exp_bytes := _fill_rgba8(W, H, 10, 10, 10, 255)
	for py in range(2, 14):
		for px in range(2, 14):
			_set_rgba8_pixel(exp_bytes, W, px, py, 40, 80, 120, 255)
	for py in range(2, 8):
		for px in range(5, 11):
			_set_rgba8_pixel(exp_bytes, W, px, py, 200, 50, 50, 255)
	for py in range(6, 10):
		for px in range(4, 12):
			_set_rgba8_pixel(exp_bytes, W, px, py, 50, 200, 80, 255)
	for py in range(10, 14):
		for px in range(8, 14):
			_set_rgba8_pixel(exp_bytes, W, px, py, 240, 220, 40, 255)

	_expect_rgba8(tex, W, H, exp_bytes)


# 13. vertex_reads
func _check_vertex_reads() -> void:
	const W := 4
	const H := 4
	var dst_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([dst_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var tex_vals := PackedFloat32Array()
	var ssbo_vals := PackedFloat32Array()
	var ubo_vals := PackedFloat32Array()
	tex_vals.resize(16)
	ssbo_vals.resize(16)
	ubo_vals.resize(16)
	for i in 16:
		tex_vals[i] = float(i + 1) * 0.5
		ssbo_vals[i] = float(100 + i * 3)
		ubo_vals[i] = float(-20 - i) * 0.25

	var src_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32_SFLOAT, SAMPLE_UPLOAD, 1, [tex_vals.to_byte_array()])
	var samp := _nearest_sampler(false)
	var ssbo := _keep(_rd.storage_buffer_create(ssbo_vals.size() * 4, ssbo_vals.to_byte_array()))
	var ubo := _keep(_rd.uniform_buffer_create(ubo_vals.size() * 4, ubo_vals.to_byte_array()))

	var shader := _load_shader("res://vertex_reads.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_POINTS)
	var uset := _keep(_rd.uniform_set_create([
		_uniform_sampler_tex(0, samp, src_tex),
		_uniform_storage_buffer(1, ssbo),
		_uniform_uniform_buffer(2, ubo),
	], shader, 0))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_draw(dl, false, 1, 16)
	_rd.draw_list_end()

	var exp_f := PackedFloat32Array()
	exp_f.resize(16 * 4)
	for i in 16:
		var t := tex_vals[i]
		var s := ssbo_vals[i]
		var u := ubo_vals[i]
		exp_f[i * 4 + 0] = t
		exp_f[i * 4 + 1] = s
		exp_f[i * 4 + 2] = u
		exp_f[i * 4 + 3] = t + s + u

	_expect_f32_tex(dst_tex, W, H, 4, exp_f, 0.0)


# 14. y_orientation
func _check_y_orientation() -> void:
	const W := 8
	const H := 8

	# Stage 1: draw four CW quadrants into tex_a with back-face culling enabled.
	var tex_a := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT_SAMPLED)
	var fb_a := _keep(_rd.framebuffer_create([tex_a]))
	var fb_a_fmt := _rd.framebuffer_get_format(fb_a)

	var sh_draw := _load_shader("res://y_orientation_draw.glsl")
	var sh_sample := _load_shader("res://y_orientation_sample.glsl")
	var sh_copy := _load_shader("res://y_orientation_copy.glsl")
	if not sh_draw.is_valid() or not sh_sample.is_valid() or not sh_copy.is_valid():
		return

	var rast_cw := RDPipelineRasterizationState.new()
	rast_cw.front_face = RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE
	rast_cw.cull_mode = RenderingDevice.POLYGON_CULL_BACK
	var pipe_draw := _make_pipeline(sh_draw, fb_a_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, rast_cw)

	var dl_a := _rd.draw_list_begin(fb_a, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl_a, pipe_draw)
	_rd.draw_list_draw(dl_a, false, 1, 24)
	_rd.draw_list_end()

	# Stage 2: sample tex_a with matching coordinates into tex_b.
	var tex_b := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT_SAMPLED)
	var fb_b := _keep(_rd.framebuffer_create([tex_b]))
	var fb_b_fmt := _rd.framebuffer_get_format(fb_b)

	var pipe_sample := _make_pipeline(sh_sample, fb_b_fmt, 1, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RenderingDevice.INVALID_ID, rast_cw)
	var samp := _nearest_sampler(false)
	var uset_sample := _keep(_rd.uniform_set_create([_uniform_sampler_tex(0, samp, tex_a)], sh_sample, 0))

	var dl_b := _rd.draw_list_begin(fb_b, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl_b, pipe_sample)
	_rd.draw_list_bind_uniform_set(dl_b, uset_sample, 0)
	_rd.draw_list_draw(dl_b, false, 1, 3)
	_rd.draw_list_end()

	# Stage 3: copy tex_b into tex_c with a compute shader.
	var tex_c := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_READBACK)
	var pipe_copy := _keep(_rd.compute_pipeline_create(sh_copy))
	var uset_copy := _keep(_rd.uniform_set_create([
		_uniform_sampler_tex(0, samp, tex_b),
		_uniform_image(1, tex_c),
	], sh_copy, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe_copy)
	_rd.compute_list_bind_uniform_set(cl, uset_copy, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	var exp_bytes := _fill_rgba8(W, H, 0, 0, 0, 0)
	for py in H:
		for px in W:
			if py < 4 and px < 4:
				_set_rgba8_pixel(exp_bytes, W, px, py, 220, 40, 20, 255)
			elif py < 4 and px >= 4:
				_set_rgba8_pixel(exp_bytes, W, px, py, 40, 220, 20, 255)
			elif py >= 4 and px < 4:
				_set_rgba8_pixel(exp_bytes, W, px, py, 20, 40, 220, 255)
			else:
				_set_rgba8_pixel(exp_bytes, W, px, py, 220, 200, 40, 255)

	_expect_rgba8(tex_a, W, H, exp_bytes, "draw")
	_expect_rgba8(tex_b, W, H, exp_bytes, "sample")
	_expect_rgba8(tex_c, W, H, exp_bytes, "compute")
