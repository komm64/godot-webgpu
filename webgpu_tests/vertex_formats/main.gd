extends Node
## RenderingDevice vertex format, layout, indexing, instancing and
## compute-to-vertex buffer checks.
## Compares async readback bytes against expected values computed in GDScript
## from the Vulkan specification.

const COLOR_ATT := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const NORM_TOL := 1e-6

# Exact IEEE-754 binary32 bit patterns:
# 0.0, 1.0, +FLT_MAX, -FLT_MAX, +FLT_MIN (smallest positive normal), -12.625.
const F32_SAMPLES: Array[int] = [
	0x00000000,
	0x3F800000,
	0x7F7FFFFF,
	0xFF7FFFFF,
	0x00800000,
	0xC14A0000,
]

# Exact IEEE-754 binary16 bit patterns:
# 0.0, 1.0, +65504.0 (max), -65504.0 (min), +2^-14 (min positive normal), -0.8125.
const F16_SAMPLES: Array[int] = [
	0x0000,
	0x3C00,
	0x7BFF,
	0xFBFF,
	0x0400,
	0xBA80,
]

const U8_SAMPLES: Array[int] = [0, 1, 255, 127, 128, 85]
const S8_SAMPLES: Array[int] = [0, 1, 127, -128, -127, -42]
const U16_SAMPLES: Array[int] = [0, 1, 65535, 32767, 32768, 21845]
const S16_SAMPLES: Array[int] = [0, 1, 32767, -32768, -32767, -12345]
const U32_SAMPLES: Array[int] = [0, 1, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0x12345678]
const S32_SAMPLES: Array[int] = [0, 1, 2147483647, -2147483648, -1, -305419896]

# A2B10G10R10_UNORM_PACK32 test vertices: [R(10), G(10), B(10), A(2)].
const A2B10G10R10_SAMPLES: Array[Array] = [
	[0, 0, 0, 0],
	[1023, 1023, 1023, 3],
	[1, 512, 1023, 1],
	[511, 1, 341, 2],
	[1023, 0, 1, 3],
	[682, 341, 768, 0],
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
		print("Vertex format check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "float_formats", "fn": _check_float_formats},
		{"name": "norm_formats", "fn": _check_norm_formats},
		{"name": "int_formats", "fn": _check_int_formats},
		{"name": "packed_formats", "fn": _check_packed_formats},
		{"name": "three_component_formats", "fn": _check_three_component_formats},
		{"name": "offsets_and_strides", "fn": _check_offsets_and_strides},
		{"name": "unaligned_layouts", "fn": _check_unaligned_layouts},
		{"name": "instance_data", "fn": _check_instance_data},
		{"name": "index_formats", "fn": _check_index_formats},
		{"name": "sparse_locations", "fn": _check_sparse_locations},
		{"name": "unused_attributes", "fn": _check_unused_attributes},
		{"name": "storage_and_vertex_buffer", "fn": _check_storage_and_vertex_buffer},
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
		print("Vertex format check: passed")
	else:
		print("Vertex format check: FAILED (%s)" % ", ".join(_failed_checks))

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


func _tex_2d(w: int, h: int, fmt_id: RenderingDevice.DataFormat, usage: int = COLOR_ATT) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = w
	fmt.height = h
	fmt.format = fmt_id
	fmt.usage_bits = usage
	return _keep(_rd.texture_create(fmt, RDTextureView.new(), []))


func _make_attr(
	binding: int,
	location: int,
	offset: int,
	fmt_id: RenderingDevice.DataFormat,
	stride: int,
	freq: RenderingDevice.VertexFrequency = RenderingDevice.VERTEX_FREQUENCY_VERTEX
) -> RDVertexAttribute:
	var a := RDVertexAttribute.new()
	a.binding = binding
	a.location = location
	a.offset = offset
	a.format = fmt_id
	a.stride = stride
	a.frequency = freq
	return a


func _make_pipeline(
	shader: RID,
	fb_fmt: int,
	vfmt: int,
	primitive: RenderingDevice.RenderPrimitive = RenderingDevice.RENDER_PRIMITIVE_POINTS,
	color_count: int = 1,
	bs: RDPipelineColorBlendState = null
) -> RID:
	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var ms := RDPipelineMultisampleState.new()
	var ds := RDPipelineDepthStencilState.new()
	var b_state := bs
	if b_state == null:
		b_state = RDPipelineColorBlendState.new()
		for _i in color_count:
			b_state.attachments.append(RDPipelineColorBlendStateAttachment.new())
	return _keep(_rd.render_pipeline_create(
		shader, fb_fmt, vfmt, primitive, rast, ms, ds, b_state
	))


func _pack_ivec4(a: int, b: int, c: int, d: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_s32(0, a)
	out.encode_s32(4, b)
	out.encode_s32(8, c)
	out.encode_s32(12, d)
	return out


func _queue_readback(tex: RID, handler: Callable) -> void:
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


# --- Exact / Vulkan specification helpers ---

func _f16_bits_to_f32_bits(h: int) -> int:
	var sign := (h >> 15) & 1
	var exp := (h >> 10) & 0x1F
	var mant := h & 0x3FF
	if exp == 0 and mant == 0:
		return sign << 31
	return (sign << 31) | ((exp + 112) << 23) | (mant << 13)


func _float_to_f32_bits(v: float) -> int:
	var b := PackedByteArray()
	b.resize(4)
	b.encode_float(0, v)
	return b.decode_u32(0)


func _f32_bits_to_float(bits: int) -> float:
	var b := PackedByteArray()
	b.resize(4)
	b.encode_u32(0, bits)
	return b.decode_float(0)


func _unorm_to_float(val: int, bits: int) -> float:
	return float(val) / float((1 << bits) - 1)


func _snorm_to_float(val: int, bits: int) -> float:
	return maxf(float(val) / float((1 << (bits - 1)) - 1), -1.0)


func _decode_f32_bits_pixel(data: PackedByteArray, w: int, px: int, py: int) -> Array[int]:
	var off := (py * w + px) * 16
	return [
		data.decode_u32(off + 0),
		data.decode_u32(off + 4),
		data.decode_u32(off + 8),
		data.decode_u32(off + 12),
	]


func _decode_f32_pixel(data: PackedByteArray, w: int, px: int, py: int) -> Array[float]:
	var off := (py * w + px) * 16
	return [
		data.decode_float(off + 0),
		data.decode_float(off + 4),
		data.decode_float(off + 8),
		data.decode_float(off + 12),
	]


func _decode_f16_pixel(data: PackedByteArray, w: int, px: int, py: int) -> Array[float]:
	var off := (py * w + px) * 8
	return [
		data.decode_half(off + 0),
		data.decode_half(off + 2),
		data.decode_half(off + 4),
		data.decode_half(off + 6),
	]


func _decode_u32_pixel(data: PackedByteArray, w: int, px: int, py: int) -> Array[int]:
	var off := (py * w + px) * 16
	return [
		data.decode_u32(off + 0),
		data.decode_u32(off + 4),
		data.decode_u32(off + 8),
		data.decode_u32(off + 12),
	]


func _decode_s32_pixel(data: PackedByteArray, w: int, px: int, py: int) -> Array[int]:
	var off := (py * w + px) * 16
	return [
		data.decode_s32(off + 0),
		data.decode_s32(off + 4),
		data.decode_s32(off + 8),
		data.decode_s32(off + 12),
	]


func _fmt_f32_bits(v: Array[int]) -> String:
	return "(0x%08X [%s], 0x%08X [%s], 0x%08X [%s], 0x%08X [%s])" % [
		v[0], str(_f32_bits_to_float(v[0])),
		v[1], str(_f32_bits_to_float(v[1])),
		v[2], str(_f32_bits_to_float(v[2])),
		v[3], str(_f32_bits_to_float(v[3])),
	]


func _fmt_f4(v: Array[float]) -> String:
	return "(%.7f, %.7f, %.7f, %.7f)" % [v[0], v[1], v[2], v[3]]


func _fmt_i4(v: Array[int]) -> String:
	return "(%d, %d, %d, %d)" % [v[0], v[1], v[2], v[3]]


func _f4_matches(got: Array[float], want: Array[float], tol: float) -> bool:
	for i in 4:
		if is_nan(got[i]):
			return false
		if tol == 0.0:
			if got[i] != want[i]:
				return false
		else:
			if absf(got[i] - want[i]) > tol:
				return false
	return true


func _i4_matches(got: Array[int], want: Array[int]) -> bool:
	return got[0] == want[0] and got[1] == want[1] and got[2] == want[2] and got[3] == want[3]


# Rotate samples per component so every vertex has distinct component values
# while every component exercises all sample values.
func _sample_at(samples: Array[int], vert_idx: int, comp_idx: int) -> int:
	return samples[(vert_idx + comp_idx) % samples.size()]


# Build a single-attribute format row and expected values for float/norm/int formats.
# Uses 4-byte aligned strides (>= 4) with non-zero sentinel padding bytes so
# missing components are verified not to leak from adjacent buffer bytes.
func _build_format_row(spec: Dictionary) -> Dictionary:
	var kind: String = spec["kind"]
	var comps: int = spec["comps"]
	var bits: int = spec["bits"]
	var bgra: bool = spec.get("bgra", false)
	var elem_bytes := (bits / 8) * comps
	var stride := ((elem_bytes + 3) / 4) * 4
	var samples: Array[int]
	match kind:
		"f32":
			samples = F32_SAMPLES
		"f16":
			samples = F16_SAMPLES
		"unorm":
			samples = U8_SAMPLES if bits == 8 else U16_SAMPLES
		"snorm":
			samples = S8_SAMPLES if bits == 8 else S16_SAMPLES
		"uint":
			samples = U8_SAMPLES if bits == 8 else (U16_SAMPLES if bits == 16 else U32_SAMPLES)
		"sint":
			samples = S8_SAMPLES if bits == 8 else (S16_SAMPLES if bits == 16 else S32_SAMPLES)
	var vert_count := samples.size()
	var buf := PackedByteArray()
	# Pad tail by 4 bytes so RenderingDevice's get_format_vertex_size() check
	# always passes even for 3-component 16-bit formats.
	buf.resize(vert_count * stride + 4)
	buf.fill(0xA5)

	var expected_list: Array = []
	for v in vert_count:
		var base := v * stride
		var raw: Array[int] = []
		for c in comps:
			raw.append(_sample_at(samples, v, c))
		if bgra:
			# Memory layout is [B, G, R, A]; shader receives (R, G, B, A).
			buf.encode_u8(base + 0, raw[2])
			buf.encode_u8(base + 1, raw[1])
			buf.encode_u8(base + 2, raw[0])
			buf.encode_u8(base + 3, raw[3])
		else:
			for c in comps:
				var off := base + c * (bits / 8)
				match kind:
					"f32":
						buf.encode_u32(off, raw[c])
					"f16":
						buf.encode_u16(off, raw[c])
					"unorm", "uint":
						if bits == 8:
							buf.encode_u8(off, raw[c])
						elif bits == 16:
							buf.encode_u16(off, raw[c])
						else:
							buf.encode_u32(off, raw[c])
					"snorm", "sint":
						if bits == 8:
							buf.encode_s8(off, raw[c])
						elif bits == 16:
							buf.encode_s16(off, raw[c])
						else:
							buf.encode_s32(off, raw[c])

		if kind == "f32":
			var exp_bits: Array[int] = [0x00000000, 0x00000000, 0x00000000, 0x3F800000]
			for c in comps:
				exp_bits[c] = raw[c]
			expected_list.append(exp_bits)
		elif kind == "f16":
			var exp_bits: Array[int] = [0x00000000, 0x00000000, 0x00000000, 0x3F800000]
			for c in comps:
				exp_bits[c] = _f16_bits_to_f32_bits(raw[c])
			expected_list.append(exp_bits)
		elif kind == "unorm":
			var exp_f: Array[float] = [0.0, 0.0, 0.0, 1.0]
			for c in comps:
				exp_f[c] = _unorm_to_float(raw[c], bits)
			expected_list.append(exp_f)
		elif kind == "snorm":
			var exp_f: Array[float] = [0.0, 0.0, 0.0, 1.0]
			for c in comps:
				exp_f[c] = _snorm_to_float(raw[c], bits)
			expected_list.append(exp_f)
		else:
			var exp_i: Array[int] = [0, 0, 0, 1]
			for c in comps:
				exp_i[c] = raw[c]
			expected_list.append(exp_i)

	return {
		"name": spec["name"],
		"format": spec["format"],
		"kind": kind,
		"stride": stride,
		"vert_count": vert_count,
		"data": buf,
		"expected": expected_list,
	}


# Draw a list of single-attribute format rows into one target texture and verify.
func _run_format_batch(
	specs: Array[Dictionary],
	shader_path: String,
	target_fmt: RenderingDevice.DataFormat,
	mode: String
) -> void:
	var shader := _load_shader(shader_path)
	if not shader.is_valid():
		return

	var rows: Array[Dictionary] = []
	var max_w := 0
	for spec in specs:
		var row := _build_format_row(spec)
		rows.append(row)
		max_w = maxi(max_w, row["vert_count"])

	var h := rows.size()
	var tex := _tex_2d(max_w, h, target_fmt)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var pipes: Array[RID] = []
	var vas: Array[RID] = []
	for row in rows:
		var attr := _make_attr(0, 0, 0, row["format"], row["stride"])
		var vfmt := _rd.vertex_format_create([attr])
		if vfmt == RenderingDevice.INVALID_ID:
			_record_case_error(row["name"], "vertex_format_create failed", "valid format")
			return
		var vb := _keep(_rd.vertex_buffer_create(row["data"].size(), row["data"]))
		var va := _keep(_rd.vertex_array_create(row["vert_count"], vfmt, [vb]))
		var pipe := _make_pipeline(shader, fb_fmt, vfmt)
		pipes.append(pipe)
		vas.append(va)

	var clear_col := Color(-1234.5, -1234.5, -1234.5, -1234.5) if (mode == "f32_exact" or mode == "norm") else Color(0, 0, 0, 0)
	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([clear_col]))
	for r in h:
		_rd.draw_list_bind_render_pipeline(dl, pipes[r])
		_rd.draw_list_bind_vertex_array(dl, vas[r])
		var pc := _pack_ivec4(r, max_w, h, 0)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		var want_bytes := max_w * h * 16
		if actual.size() != want_bytes:
			_record_case_error(mode + "_size", "%d bytes" % actual.size(), "%d bytes" % want_bytes)
			return
		for r in h:
			var row: Dictionary = rows[r]
			var vcount: int = row["vert_count"]
			for v in vcount:
				var cname := "%s[v%d]" % [row["name"], v]
				if mode == "f32_exact":
					var got := _decode_f32_bits_pixel(actual, max_w, v, r)
					var want: Array[int] = row["expected"][v]
					if not _i4_matches(got, want):
						_record_case_error(cname, _fmt_f32_bits(got), _fmt_f32_bits(want))
				elif mode == "norm":
					var got := _decode_f32_pixel(actual, max_w, v, r)
					var want: Array[float] = row["expected"][v]
					if not _f4_matches(got, want, NORM_TOL):
						_record_case_error(cname, _fmt_f4(got), _fmt_f4(want))
				elif mode == "uint":
					var got := _decode_u32_pixel(actual, max_w, v, r)
					var want: Array[int] = row["expected"][v]
					if not _i4_matches(got, want):
						_record_case_error(cname, _fmt_i4(got), _fmt_i4(want))
				elif mode == "sint":
					var got := _decode_s32_pixel(actual, max_w, v, r)
					var want: Array[int] = row["expected"][v]
					if not _i4_matches(got, want):
						_record_case_error(cname, _fmt_i4(got), _fmt_i4(want))
	)


# 1. float_formats
func _check_float_formats() -> void:
	var specs: Array[Dictionary] = [
		{"name": "R32_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R32_SFLOAT, "kind": "f32", "comps": 1, "bits": 32},
		{"name": "R32G32_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, "kind": "f32", "comps": 2, "bits": 32},
		{"name": "R32G32B32_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R32G32B32_SFLOAT, "kind": "f32", "comps": 3, "bits": 32},
		{"name": "R32G32B32A32_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, "kind": "f32", "comps": 4, "bits": 32},
		{"name": "R16_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R16_SFLOAT, "kind": "f16", "comps": 1, "bits": 16},
		{"name": "R16G16_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R16G16_SFLOAT, "kind": "f16", "comps": 2, "bits": 16},
		{"name": "R16G16B16A16_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, "kind": "f16", "comps": 4, "bits": 16},
	]
	_run_format_batch(specs, "res://attr_float.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, "f32_exact")


# 2. norm_formats
func _check_norm_formats() -> void:
	var specs: Array[Dictionary] = [
		{"name": "R8_UNORM", "format": RenderingDevice.DATA_FORMAT_R8_UNORM, "kind": "unorm", "comps": 1, "bits": 8},
		{"name": "R8G8_UNORM", "format": RenderingDevice.DATA_FORMAT_R8G8_UNORM, "kind": "unorm", "comps": 2, "bits": 8},
		{"name": "R8G8B8A8_UNORM", "format": RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, "kind": "unorm", "comps": 4, "bits": 8},
		{"name": "B8G8R8A8_UNORM", "format": RenderingDevice.DATA_FORMAT_B8G8R8A8_UNORM, "kind": "unorm", "comps": 4, "bits": 8, "bgra": true},
		{"name": "R8_SNORM", "format": RenderingDevice.DATA_FORMAT_R8_SNORM, "kind": "snorm", "comps": 1, "bits": 8},
		{"name": "R8G8_SNORM", "format": RenderingDevice.DATA_FORMAT_R8G8_SNORM, "kind": "snorm", "comps": 2, "bits": 8},
		{"name": "R8G8B8A8_SNORM", "format": RenderingDevice.DATA_FORMAT_R8G8B8A8_SNORM, "kind": "snorm", "comps": 4, "bits": 8},
		{"name": "R16_UNORM", "format": RenderingDevice.DATA_FORMAT_R16_UNORM, "kind": "unorm", "comps": 1, "bits": 16},
		{"name": "R16G16_UNORM", "format": RenderingDevice.DATA_FORMAT_R16G16_UNORM, "kind": "unorm", "comps": 2, "bits": 16},
		{"name": "R16G16B16A16_UNORM", "format": RenderingDevice.DATA_FORMAT_R16G16B16A16_UNORM, "kind": "unorm", "comps": 4, "bits": 16},
		{"name": "R16_SNORM", "format": RenderingDevice.DATA_FORMAT_R16_SNORM, "kind": "snorm", "comps": 1, "bits": 16},
		{"name": "R16G16_SNORM", "format": RenderingDevice.DATA_FORMAT_R16G16_SNORM, "kind": "snorm", "comps": 2, "bits": 16},
		{"name": "R16G16B16A16_SNORM", "format": RenderingDevice.DATA_FORMAT_R16G16B16A16_SNORM, "kind": "snorm", "comps": 4, "bits": 16},
	]
	_run_format_batch(specs, "res://attr_float.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, "norm")


# 3. int_formats
func _check_int_formats() -> void:
	var uint_specs: Array[Dictionary] = [
		{"name": "R8_UINT", "format": RenderingDevice.DATA_FORMAT_R8_UINT, "kind": "uint", "comps": 1, "bits": 8},
		{"name": "R8G8_UINT", "format": RenderingDevice.DATA_FORMAT_R8G8_UINT, "kind": "uint", "comps": 2, "bits": 8},
		{"name": "R8G8B8A8_UINT", "format": RenderingDevice.DATA_FORMAT_R8G8B8A8_UINT, "kind": "uint", "comps": 4, "bits": 8},
		{"name": "R16_UINT", "format": RenderingDevice.DATA_FORMAT_R16_UINT, "kind": "uint", "comps": 1, "bits": 16},
		{"name": "R16G16_UINT", "format": RenderingDevice.DATA_FORMAT_R16G16_UINT, "kind": "uint", "comps": 2, "bits": 16},
		{"name": "R16G16B16A16_UINT", "format": RenderingDevice.DATA_FORMAT_R16G16B16A16_UINT, "kind": "uint", "comps": 4, "bits": 16},
		{"name": "R32_UINT", "format": RenderingDevice.DATA_FORMAT_R32_UINT, "kind": "uint", "comps": 1, "bits": 32},
		{"name": "R32G32_UINT", "format": RenderingDevice.DATA_FORMAT_R32G32_UINT, "kind": "uint", "comps": 2, "bits": 32},
		{"name": "R32G32B32_UINT", "format": RenderingDevice.DATA_FORMAT_R32G32B32_UINT, "kind": "uint", "comps": 3, "bits": 32},
		{"name": "R32G32B32A32_UINT", "format": RenderingDevice.DATA_FORMAT_R32G32B32A32_UINT, "kind": "uint", "comps": 4, "bits": 32},
	]
	var sint_specs: Array[Dictionary] = [
		{"name": "R8_SINT", "format": RenderingDevice.DATA_FORMAT_R8_SINT, "kind": "sint", "comps": 1, "bits": 8},
		{"name": "R8G8_SINT", "format": RenderingDevice.DATA_FORMAT_R8G8_SINT, "kind": "sint", "comps": 2, "bits": 8},
		{"name": "R8G8B8A8_SINT", "format": RenderingDevice.DATA_FORMAT_R8G8B8A8_SINT, "kind": "sint", "comps": 4, "bits": 8},
		{"name": "R16_SINT", "format": RenderingDevice.DATA_FORMAT_R16_SINT, "kind": "sint", "comps": 1, "bits": 16},
		{"name": "R16G16_SINT", "format": RenderingDevice.DATA_FORMAT_R16G16_SINT, "kind": "sint", "comps": 2, "bits": 16},
		{"name": "R16G16B16A16_SINT", "format": RenderingDevice.DATA_FORMAT_R16G16B16A16_SINT, "kind": "sint", "comps": 4, "bits": 16},
		{"name": "R32_SINT", "format": RenderingDevice.DATA_FORMAT_R32_SINT, "kind": "sint", "comps": 1, "bits": 32},
		{"name": "R32G32_SINT", "format": RenderingDevice.DATA_FORMAT_R32G32_SINT, "kind": "sint", "comps": 2, "bits": 32},
		{"name": "R32G32B32_SINT", "format": RenderingDevice.DATA_FORMAT_R32G32B32_SINT, "kind": "sint", "comps": 3, "bits": 32},
		{"name": "R32G32B32A32_SINT", "format": RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT, "kind": "sint", "comps": 4, "bits": 32},
	]
	_run_format_batch(uint_specs, "res://attr_uint.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_UINT, "uint")
	_run_format_batch(sint_specs, "res://attr_sint.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT, "sint")


# 4. packed_formats
func _check_packed_formats() -> void:
	var shader := _load_shader("res://attr_float.glsl")
	if not shader.is_valid():
		return

	var vcount := A2B10G10R10_SAMPLES.size()
	var buf := PackedByteArray()
	buf.resize(vcount * 4)
	var expected: Array = []
	for i in vcount:
		var s: Array = A2B10G10R10_SAMPLES[i]
		var r: int = s[0]
		var g: int = s[1]
		var b: int = s[2]
		var a: int = s[3]
		var packed := (r & 0x3FF) | ((g & 0x3FF) << 10) | ((b & 0x3FF) << 20) | ((a & 0x3) << 30)
		buf.encode_u32(i * 4, packed)
		expected.append([
			float(r) / 1023.0,
			float(g) / 1023.0,
			float(b) / 1023.0,
			float(a) / 3.0,
		])

	var attr := _make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_A2B10G10R10_UNORM_PACK32, 4)
	var vfmt := _rd.vertex_format_create([attr])
	if vfmt == RenderingDevice.INVALID_ID:
		_record_case_error("A2B10G10R10_UNORM_PACK32", "vertex_format_create failed", "valid format")
		return

	var vb := _keep(_rd.vertex_buffer_create(buf.size(), buf))
	var va := _keep(_rd.vertex_array_create(vcount, vfmt, [vb]))
	var tex := _tex_2d(vcount, 1, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var pipe := _make_pipeline(shader, fb_fmt, vfmt)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(-1234.5, -1234.5, -1234.5, -1234.5)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_vertex_array(dl, va)
	var pc := _pack_ivec4(0, vcount, 1, 0)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		if actual.size() != vcount * 16:
			_record_case_error("size", "%d bytes" % actual.size(), "%d bytes" % (vcount * 16))
			return
		for i in vcount:
			var got := _decode_f32_pixel(actual, vcount, i, 0)
			var want: Array[float] = []
			for c in 4:
				want.append(expected[i][c])
			if not _f4_matches(got, want, NORM_TOL):
				_record_case_error("A2B10G10R10_UNORM_PACK32[v%d]" % i, _fmt_f4(got), _fmt_f4(want))
	)


# 5. three_component_formats (3-component 8-bit and 16-bit formats; skipped on web)
func _check_three_component_formats() -> void:
	if OS.has_feature("web"):
		_current_skip = "WebGPU has no 3-component 8-bit or 16-bit vertex formats"
		return

	var f16_specs: Array[Dictionary] = [
		{"name": "R16G16B16_SFLOAT", "format": RenderingDevice.DATA_FORMAT_R16G16B16_SFLOAT, "kind": "f16", "comps": 3, "bits": 16},
	]
	var norm_specs: Array[Dictionary] = [
		{"name": "R8G8B8_UNORM", "format": RenderingDevice.DATA_FORMAT_R8G8B8_UNORM, "kind": "unorm", "comps": 3, "bits": 8},
		{"name": "R8G8B8_SNORM", "format": RenderingDevice.DATA_FORMAT_R8G8B8_SNORM, "kind": "snorm", "comps": 3, "bits": 8},
		{"name": "R16G16B16_UNORM", "format": RenderingDevice.DATA_FORMAT_R16G16B16_UNORM, "kind": "unorm", "comps": 3, "bits": 16},
		{"name": "R16G16B16_SNORM", "format": RenderingDevice.DATA_FORMAT_R16G16B16_SNORM, "kind": "snorm", "comps": 3, "bits": 16},
	]
	var uint_specs: Array[Dictionary] = [
		{"name": "R8G8B8_UINT", "format": RenderingDevice.DATA_FORMAT_R8G8B8_UINT, "kind": "uint", "comps": 3, "bits": 8},
		{"name": "R16G16B16_UINT", "format": RenderingDevice.DATA_FORMAT_R16G16B16_UINT, "kind": "uint", "comps": 3, "bits": 16},
	]
	var sint_specs: Array[Dictionary] = [
		{"name": "R8G8B8_SINT", "format": RenderingDevice.DATA_FORMAT_R8G8B8_SINT, "kind": "sint", "comps": 3, "bits": 8},
		{"name": "R16G16B16_SINT", "format": RenderingDevice.DATA_FORMAT_R16G16B16_SINT, "kind": "sint", "comps": 3, "bits": 16},
	]
	_run_format_batch(f16_specs, "res://attr_float.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, "f32_exact")
	_run_format_batch(norm_specs, "res://attr_float.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, "norm")
	_run_format_batch(uint_specs, "res://attr_uint.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_UINT, "uint")
	_run_format_batch(sint_specs, "res://attr_sint.glsl", RenderingDevice.DATA_FORMAT_R32G32B32A32_SINT, "sint")


# 6. offsets_and_strides
# Binding 0 (array offset 32, stride 64):
#   gap 0..7, loc1 vec2 at 8..15, gap 16..19, loc2 vec2 at 20..27,
#   loc0 vec4 at 28..43 (out of location order),
#   loc3 vec2 at 32..39 (overlaps loc0.yz),
#   loc4 vec2 at 36..43 (overlaps loc0.zw and loc3.y),
#   trailing gap 44..63 (stride 64 > data end 44).
# Binding 1 (array offset 48, stride 36):
#   gap 0..3, loc5 vec3 at 4..15, trailing gap 16..35.
func _check_offsets_and_strides() -> void:
	var shader := _load_shader("res://offsets_strides.glsl")
	if not shader.is_valid():
		return

	const VCOUNT := 4
	const ARRAY_OFF_0 := 32
	const STRIDE_0 := 64
	const ARRAY_OFF_1 := 48
	const STRIDE_1 := 36

	var b0 := PackedByteArray()
	b0.resize(ARRAY_OFF_0 + VCOUNT * STRIDE_0)
	for i in range(0, b0.size(), 4):
		b0.encode_float(i, -999.0)

	var b1 := PackedByteArray()
	b1.resize(ARRAY_OFF_1 + VCOUNT * STRIDE_1)
	for i in range(0, b1.size(), 4):
		b1.encode_float(i, -777.0)

	# Expected values per attribute (0..5) and vertex (0..3).
	var expected: Array = []
	for _a in 6:
		expected.append([])

	for v in VCOUNT:
		var base0 := ARRAY_OFF_0 + v * STRIDE_0
		var a1_x := 1.25 + float(v)
		var a1_y := -2.5 - float(v) * 0.5
		var a2_x := 10.5 + float(v) * 2.0
		var a2_y := -20.25 + float(v)
		var a0_x := 100.0 + float(v) * 4.0
		var a0_y := 200.5 + float(v) * 0.25
		var a0_z := -300.75 + float(v) * 1.5
		var a0_w := 400.125 - float(v) * 3.0

		b0.encode_float(base0 + 8, a1_x)
		b0.encode_float(base0 + 12, a1_y)
		b0.encode_float(base0 + 20, a2_x)
		b0.encode_float(base0 + 24, a2_y)
		b0.encode_float(base0 + 28, a0_x)
		b0.encode_float(base0 + 32, a0_y)
		b0.encode_float(base0 + 36, a0_z)
		b0.encode_float(base0 + 40, a0_w)

		var base1 := ARRAY_OFF_1 + v * STRIDE_1
		var a5_x := 50.5 + float(v)
		var a5_y := -60.25 + float(v) * 0.5
		var a5_z := 70.75 - float(v) * 2.0
		b1.encode_float(base1 + 4, a5_x)
		b1.encode_float(base1 + 8, a5_y)
		b1.encode_float(base1 + 12, a5_z)

		expected[0].append([a0_x, a0_y, a0_z, a0_w])
		expected[1].append([a1_x, a1_y, 0.0, 1.0])
		expected[2].append([a2_x, a2_y, 0.0, 1.0])
		expected[3].append([a0_y, a0_z, 0.0, 1.0])
		expected[4].append([a0_z, a0_w, 0.0, 1.0])
		expected[5].append([a5_x, a5_y, a5_z, 1.0])

	var attrs: Array[RDVertexAttribute] = [
		_make_attr(0, 0, 28, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, STRIDE_0),
		_make_attr(0, 1, 8, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, STRIDE_0),
		_make_attr(0, 2, 20, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, STRIDE_0),
		_make_attr(0, 3, 32, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, STRIDE_0),
		_make_attr(0, 4, 36, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, STRIDE_0),
		_make_attr(1, 5, 4, RenderingDevice.DATA_FORMAT_R32G32B32_SFLOAT, STRIDE_1),
	]
	var vfmt := _rd.vertex_format_create(attrs)
	if vfmt == RenderingDevice.INVALID_ID:
		_record_case_error("vfmt", "vertex_format_create failed", "valid format")
		return

	var vb0 := _keep(_rd.vertex_buffer_create(b0.size(), b0))
	var vb1 := _keep(_rd.vertex_buffer_create(b1.size(), b1))
	var va := _keep(_rd.vertex_array_create(
		VCOUNT, vfmt, [vb0, vb1], PackedInt64Array([ARRAY_OFF_0, ARRAY_OFF_1])
	))

	var tex := _tex_2d(VCOUNT, 6, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var pipe := _make_pipeline(shader, fb_fmt, vfmt)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(-1234.5, -1234.5, -1234.5, -1234.5)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_vertex_array(dl, va)
	for attr_idx in 6:
		var pc := _pack_ivec4(attr_idx, attr_idx, VCOUNT, 6)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * 6 * 16:
			_record_case_error("size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * 6 * 16))
			return
		var labels := ["loc0_out_of_order", "loc1_after_gap", "loc2_middle", "loc3_overlap_yz", "loc4_overlap_zw", "loc5_buf1_offset"]
		for a in 6:
			for v in VCOUNT:
				var got := _decode_f32_pixel(actual, VCOUNT, v, a)
				var want: Array[float] = []
				for c in 4:
					want.append(expected[a][v][c])
				if not _f4_matches(got, want, 0.0):
					_record_case_error("%s[v%d]" % [labels[a], v], _fmt_f4(got), _fmt_f4(want))
	)


# 7. unaligned_layouts (skipped on web: WebGPU requires 4-byte aligned stride/offsets)
func _check_unaligned_layouts() -> void:
	if OS.has_feature("web"):
		_current_skip = "WebGPU requires 4-byte aligned vertex buffer strides and offsets"
		return

	var shader_u := _load_shader("res://unaligned_uint3.glsl")
	var shader_f := _load_shader("res://attr_float.glsl")
	if not shader_u.is_valid() or not shader_f.is_valid():
		return

	const VCOUNT := 6

	# Case A: 3 bytes per vertex (stride = 3), three R8_UINT attributes at offsets 0, 1, 2,
	# plus vertex array byte offset = 1.
	const OFF_A := 1
	const STRIDE_A := 3
	var buf_a := PackedByteArray()
	buf_a.resize(OFF_A + VCOUNT * STRIDE_A + 4)
	buf_a.fill(0xEE)
	var exp_a: Array = [[], [], []]
	for v in VCOUNT:
		var base := OFF_A + v * STRIDE_A
		var x0 := 10 + v * 7
		var x1 := 100 + v * 11
		var x2 := 200 + v * 9
		buf_a.encode_u8(base + 0, x0)
		buf_a.encode_u8(base + 1, x1)
		buf_a.encode_u8(base + 2, x2)
		exp_a[0].append([x0, 0, 0, 1])
		exp_a[1].append([x1, 0, 0, 1])
		exp_a[2].append([x2, 0, 0, 1])

	var vfmt_a := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R8_UINT, STRIDE_A),
		_make_attr(0, 1, 1, RenderingDevice.DATA_FORMAT_R8_UINT, STRIDE_A),
		_make_attr(0, 2, 2, RenderingDevice.DATA_FORMAT_R8_UINT, STRIDE_A),
	])

	# Case B: 6 bytes per vertex (stride = 6), vertex array offset = 2:
	#   loc 0: R8G8_UINT at offset 0
	#   loc 1: R16_UINT at offset 2 (2-byte aligned, not 4-byte aligned)
	#   loc 2: R8_UINT at offset 5 (odd offset)
	const OFF_B := 2
	const STRIDE_B := 6
	var buf_b := PackedByteArray()
	buf_b.resize(OFF_B + VCOUNT * STRIDE_B + 4)
	buf_b.fill(0xDD)
	var exp_b: Array = [[], [], []]
	for v in VCOUNT:
		var base := OFF_B + v * STRIDE_B
		var b0 := 3 + v * 13
		var b1 := 150 + v * 17
		var u16 := 1000 + v * 9753
		var b5 := 250 - v * 29
		buf_b.encode_u8(base + 0, b0)
		buf_b.encode_u8(base + 1, b1)
		buf_b.encode_u16(base + 2, u16)
		buf_b.encode_u8(base + 5, b5)
		exp_b[0].append([b0, b1, 0, 1])
		exp_b[1].append([u16, 0, 0, 1])
		exp_b[2].append([b5, 0, 0, 1])

	var vfmt_b := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R8G8_UINT, STRIDE_B),
		_make_attr(0, 1, 2, RenderingDevice.DATA_FORMAT_R16_UINT, STRIDE_B),
		_make_attr(0, 2, 5, RenderingDevice.DATA_FORMAT_R8_UINT, STRIDE_B),
	])

	# Case C: R8G8_UNORM at offset 1 with stride 3 (float target).
	const STRIDE_C := 3
	var buf_c := PackedByteArray()
	buf_c.resize(VCOUNT * STRIDE_C + 4)
	buf_c.fill(0xCC)
	var exp_c: Array = []
	for v in VCOUNT:
		var base := v * STRIDE_C
		var u0 := U8_SAMPLES[v]
		var u1 := U8_SAMPLES[(v + 2) % U8_SAMPLES.size()]
		buf_c.encode_u8(base + 1, u0)
		buf_c.encode_u8(base + 2, u1)
		exp_c.append([float(u0) / 255.0, float(u1) / 255.0, 0.0, 1.0])

	var vfmt_c := _rd.vertex_format_create([
		_make_attr(0, 0, 1, RenderingDevice.DATA_FORMAT_R8G8_UNORM, STRIDE_C),
	])

	if vfmt_a == RenderingDevice.INVALID_ID or vfmt_b == RenderingDevice.INVALID_ID or vfmt_c == RenderingDevice.INVALID_ID:
		_record_case_error("vfmt", "vertex_format_create failed", "valid formats")
		return

	var vb_a := _keep(_rd.vertex_buffer_create(buf_a.size(), buf_a))
	var va_a := _keep(_rd.vertex_array_create(VCOUNT, vfmt_a, [vb_a], PackedInt64Array([OFF_A])))
	var vb_b := _keep(_rd.vertex_buffer_create(buf_b.size(), buf_b))
	var va_b := _keep(_rd.vertex_array_create(VCOUNT, vfmt_b, [vb_b], PackedInt64Array([OFF_B])))
	var vb_c := _keep(_rd.vertex_buffer_create(buf_c.size(), buf_c))
	var va_c := _keep(_rd.vertex_array_create(VCOUNT, vfmt_c, [vb_c]))

	var tex_u := _tex_2d(VCOUNT, 6, RenderingDevice.DATA_FORMAT_R32G32B32A32_UINT)
	var fb_u := _keep(_rd.framebuffer_create([tex_u]))
	var fb_u_fmt := _rd.framebuffer_get_format(fb_u)
	var pipe_a := _make_pipeline(shader_u, fb_u_fmt, vfmt_a)
	var pipe_b := _make_pipeline(shader_u, fb_u_fmt, vfmt_b)

	var dl_u := _rd.draw_list_begin(fb_u, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl_u, pipe_a)
	_rd.draw_list_bind_vertex_array(dl_u, va_a)
	for a in 3:
		var pc := _pack_ivec4(a, a, VCOUNT, 6)
		_rd.draw_list_set_push_constant(dl_u, pc, pc.size())
		_rd.draw_list_draw(dl_u, false, 1)
	_rd.draw_list_bind_render_pipeline(dl_u, pipe_b)
	_rd.draw_list_bind_vertex_array(dl_u, va_b)
	for a in 3:
		var pc := _pack_ivec4(a, 3 + a, VCOUNT, 6)
		_rd.draw_list_set_push_constant(dl_u, pc, pc.size())
		_rd.draw_list_draw(dl_u, false, 1)
	_rd.draw_list_end()

	var tex_f := _tex_2d(VCOUNT, 1, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb_f := _keep(_rd.framebuffer_create([tex_f]))
	var fb_f_fmt := _rd.framebuffer_get_format(fb_f)
	var pipe_c := _make_pipeline(shader_f, fb_f_fmt, vfmt_c)

	var dl_f := _rd.draw_list_begin(fb_f, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(-1234.5, -1234.5, -1234.5, -1234.5)]))
	_rd.draw_list_bind_render_pipeline(dl_f, pipe_c)
	_rd.draw_list_bind_vertex_array(dl_f, va_c)
	var pc_c := _pack_ivec4(0, VCOUNT, 1, 0)
	_rd.draw_list_set_push_constant(dl_f, pc_c, pc_c.size())
	_rd.draw_list_draw(dl_f, false, 1)
	_rd.draw_list_end()

	_queue_readback(tex_u, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * 6 * 16:
			_record_case_error("uint_size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * 6 * 16))
			return
		for a in 3:
			for v in VCOUNT:
				var got_a := _decode_u32_pixel(actual, VCOUNT, v, a)
				var want_a: Array[int] = [exp_a[a][v][0], exp_a[a][v][1], exp_a[a][v][2], exp_a[a][v][3]]
				if not _i4_matches(got_a, want_a):
					_record_case_error("stride3_attr%d[v%d]" % [a, v], _fmt_i4(got_a), _fmt_i4(want_a))
				var got_b := _decode_u32_pixel(actual, VCOUNT, v, 3 + a)
				var want_b: Array[int] = [exp_b[a][v][0], exp_b[a][v][1], exp_b[a][v][2], exp_b[a][v][3]]
				if not _i4_matches(got_b, want_b):
					_record_case_error("stride6_attr%d[v%d]" % [a, v], _fmt_i4(got_b), _fmt_i4(want_b))
	)

	_queue_readback(tex_f, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * 16:
			_record_case_error("float_size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * 16))
			return
		for v in VCOUNT:
			var got := _decode_f32_pixel(actual, VCOUNT, v, 0)
			var want: Array[float] = [exp_c[v][0], exp_c[v][1], exp_c[v][2], exp_c[v][3]]
			if not _f4_matches(got, want, NORM_TOL):
				_record_case_error("stride3_unorm_off1[v%d]" % v, _fmt_f4(got), _fmt_f4(want))
	)


# 8. instance_data
func _check_instance_data() -> void:
	var shader := _load_shader("res://instance_data.glsl")
	if not shader.is_valid():
		return

	const VCOUNT := 4
	const INST_COUNT := 5
	const TOTAL_INST_SLOTS := INST_COUNT + 1
	const V_STRIDE := 24
	const I_STRIDE := 20

	var vbuf := PackedByteArray()
	vbuf.resize(VCOUNT * V_STRIDE)
	var v_a_vals: Array = []
	var v_b_vals: Array = []
	for v in VCOUNT:
		var base := v * V_STRIDE
		var va := Vector2(1.0 + float(v) * 0.5, -2.0 - float(v) * 0.25)
		var vb := Vector2(10.0 + float(v) * 3.0, -20.5 + float(v))
		vbuf.encode_float(base + 0, va.x)
		vbuf.encode_float(base + 4, va.y)
		vbuf.encode_float(base + 8, -999.0)
		vbuf.encode_float(base + 12, vb.x)
		vbuf.encode_float(base + 16, vb.y)
		vbuf.encode_float(base + 20, -999.0)
		v_a_vals.append(va)
		v_b_vals.append(vb)

	var ibuf := PackedByteArray()
	ibuf.resize(TOTAL_INST_SLOTS * I_STRIDE)
	var i_a_vals: Array = []
	var i_b_vals: Array = []
	for k in TOTAL_INST_SLOTS:
		var base := k * I_STRIDE
		var ia := Vector2(100.0 + float(k) * 7.5, -50.25 - float(k) * 2.0)
		var ib := Vector2(300.5 - float(k) * 4.0, 12.125 + float(k) * 5.0)
		ibuf.encode_float(base + 0, ia.x)
		ibuf.encode_float(base + 4, ia.y)
		ibuf.encode_float(base + 8, -888.0)
		ibuf.encode_float(base + 12, ib.x)
		ibuf.encode_float(base + 16, ib.y)
		i_a_vals.append(ia)
		i_b_vals.append(ib)

	var vfmt := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, V_STRIDE, RenderingDevice.VERTEX_FREQUENCY_VERTEX),
		_make_attr(0, 2, 12, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, V_STRIDE, RenderingDevice.VERTEX_FREQUENCY_VERTEX),
		_make_attr(1, 1, 0, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, I_STRIDE, RenderingDevice.VERTEX_FREQUENCY_INSTANCE),
		_make_attr(1, 3, 12, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, I_STRIDE, RenderingDevice.VERTEX_FREQUENCY_INSTANCE),
	])
	if vfmt == RenderingDevice.INVALID_ID:
		_record_case_error("vfmt", "vertex_format_create failed", "valid format")
		return

	var vb := _keep(_rd.vertex_buffer_create(vbuf.size(), vbuf))
	var ib := _keep(_rd.vertex_buffer_create(ibuf.size(), ibuf))
	var va0 := _keep(_rd.vertex_array_create(VCOUNT, vfmt, [vb, ib], PackedInt64Array([0, 0])))
	var va1 := _keep(_rd.vertex_array_create(VCOUNT, vfmt, [vb, ib], PackedInt64Array([0, I_STRIDE])))

	var h := INST_COUNT * 2
	var tex0 := _tex_2d(VCOUNT, h, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var tex1 := _tex_2d(VCOUNT, h, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb := _keep(_rd.framebuffer_create([tex0, tex1]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var pipe := _make_pipeline(shader, fb_fmt, vfmt, RenderingDevice.RENDER_PRIMITIVE_POINTS, 2)

	var clear_col := Color(-1234.5, -1234.5, -1234.5, -1234.5)
	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([clear_col, clear_col]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	# Draw 0: instances 0..4 (rows 0..4).
	_rd.draw_list_bind_vertex_array(dl, va0)
	var pc0 := _pack_ivec4(0, VCOUNT, h, 0)
	_rd.draw_list_set_push_constant(dl, pc0, pc0.size())
	_rd.draw_list_draw(dl, false, INST_COUNT)
	# Draw 1: instance buffer offset by 1 stride -> instances 1..5 (rows 5..9).
	_rd.draw_list_bind_vertex_array(dl, va1)
	var pc1 := _pack_ivec4(INST_COUNT, VCOUNT, h, 0)
	_rd.draw_list_set_push_constant(dl, pc1, pc1.size())
	_rd.draw_list_draw(dl, false, INST_COUNT)
	_rd.draw_list_end()

	_queue_readback(tex0, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * h * 16:
			_record_case_error("tex0_size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * h * 16))
			return
		for draw_idx in 2:
			for inst in INST_COUNT:
				var row := draw_idx * INST_COUNT + inst
				var ia: Vector2 = i_a_vals[inst + draw_idx]
				for v in VCOUNT:
					var va: Vector2 = v_a_vals[v]
					var got := _decode_f32_pixel(actual, VCOUNT, v, row)
					var want: Array[float] = [va.x, va.y, ia.x, ia.y]
					if not _f4_matches(got, want, 0.0):
						_record_case_error("pairA_draw%d[v%d,i%d]" % [draw_idx, v, inst], _fmt_f4(got), _fmt_f4(want))
	)

	_queue_readback(tex1, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * h * 16:
			_record_case_error("tex1_size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * h * 16))
			return
		for draw_idx in 2:
			for inst in INST_COUNT:
				var row := draw_idx * INST_COUNT + inst
				var ib_val: Vector2 = i_b_vals[inst + draw_idx]
				for v in VCOUNT:
					var vb_val: Vector2 = v_b_vals[v]
					var got := _decode_f32_pixel(actual, VCOUNT, v, row)
					var want: Array[float] = [vb_val.x, vb_val.y, ib_val.x, ib_val.y]
					if not _f4_matches(got, want, 0.0):
						_record_case_error("pairB_draw%d[v%d,i%d]" % [draw_idx, v, inst], _fmt_f4(got), _fmt_f4(want))
	)


# 9. index_formats
func _check_index_formats() -> void:
	var shader_pt := _load_shader("res://attr_float.glsl")
	var shader_tri := _load_shader("res://index_tri.glsl")
	if not shader_pt.is_valid() or not shader_tri.is_valid():
		return

	# Part A: Indexed points into R16G16B16A16_SFLOAT with additive blending
	# so repeated indices accumulate exact integer sums per vertex slot.
	const VCOUNT := 6
	var vdata := PackedByteArray()
	vdata.resize(VCOUNT * 16)
	var vvals: Array = []
	for k in VCOUNT:
		var val: Array[float] = [float(k + 1), float((k + 1) * 3), float((k + 1) * 7), 1.0]
		vdata.encode_float(k * 16 + 0, val[0])
		vdata.encode_float(k * 16 + 4, val[1])
		vdata.encode_float(k * 16 + 8, val[2])
		vdata.encode_float(k * 16 + 12, val[3])
		vvals.append(val)

	var vfmt_pt := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 16),
	])
	var vb_pt := _keep(_rd.vertex_buffer_create(vdata.size(), vdata))
	var va_pt := _keep(_rd.vertex_array_create(VCOUNT, vfmt_pt, [vb_pt]))

	# 16-bit odd count (5 indices = 10 bytes) with repeated indices.
	var idx16_odd: Array[int] = [3, 0, 5, 0, 3]
	var ib16_odd_bytes := PackedByteArray()
	ib16_odd_bytes.resize(idx16_odd.size() * 2)
	for i in idx16_odd.size():
		ib16_odd_bytes.encode_u16(i * 2, idx16_odd[i])
	var ib16_odd := _keep(_rd.index_buffer_create(idx16_odd.size(), RenderingDevice.INDEX_BUFFER_FORMAT_UINT16, ib16_odd_bytes))
	var ia16_odd := _keep(_rd.index_array_create(ib16_odd, 0, idx16_odd.size()))

	# 16-bit buffer of 7 indices (14 bytes) used with odd offset (1 -> 2 bytes) and even offset (2 -> 4 bytes).
	var idx16_off: Array[int] = [4, 2, 5, 2, 1, 2, 0]
	var ib16_off_bytes := PackedByteArray()
	ib16_off_bytes.resize(idx16_off.size() * 2)
	for i in idx16_off.size():
		ib16_off_bytes.encode_u16(i * 2, idx16_off[i])
	var ib16_off := _keep(_rd.index_buffer_create(idx16_off.size(), RenderingDevice.INDEX_BUFFER_FORMAT_UINT16, ib16_off_bytes))
	var ia16_off1 := _keep(_rd.index_array_create(ib16_off, 1, 5))
	var ia16_off2 := _keep(_rd.index_array_create(ib16_off, 2, 4))

	# 32-bit buffer of 7 indices used at offset 0 and offset 2.
	var idx32: Array[int] = [5, 1, 4, 1, 0, 4, 1]
	var ib32_bytes := PackedByteArray()
	ib32_bytes.resize(idx32.size() * 4)
	for i in idx32.size():
		ib32_bytes.encode_u32(i * 4, idx32[i])
	var ib32 := _keep(_rd.index_buffer_create(idx32.size(), RenderingDevice.INDEX_BUFFER_FORMAT_UINT32, ib32_bytes))
	var ia32_all := _keep(_rd.index_array_create(ib32, 0, idx32.size()))
	var ia32_off2 := _keep(_rd.index_array_create(ib32, 2, 4))

	var pt_rows: Array[Dictionary] = [
		{"name": "u16_odd5_repeat", "ia": ia16_odd, "seq": [3, 0, 5, 0, 3]},
		{"name": "u16_off1_cnt5", "ia": ia16_off1, "seq": [2, 5, 2, 1, 2]},
		{"name": "u16_off2_cnt4", "ia": ia16_off2, "seq": [5, 2, 1, 2]},
		{"name": "u32_full7_repeat", "ia": ia32_all, "seq": [5, 1, 4, 1, 0, 4, 1]},
		{"name": "u32_off2_cnt4", "ia": ia32_off2, "seq": [4, 1, 0, 4]},
	]

	var add_bs := RDPipelineColorBlendState.new()
	var att := RDPipelineColorBlendStateAttachment.new()
	att.enable_blend = true
	att.src_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att.dst_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att.color_blend_op = RenderingDevice.BLEND_OP_ADD
	att.src_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att.dst_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att.alpha_blend_op = RenderingDevice.BLEND_OP_ADD
	add_bs.attachments.append(att)

	var h := pt_rows.size()
	var tex_pt := _tex_2d(VCOUNT, h, RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT)
	var fb_pt := _keep(_rd.framebuffer_create([tex_pt]))
	var fb_pt_fmt := _rd.framebuffer_get_format(fb_pt)
	var pipe_pt := _make_pipeline(shader_pt, fb_pt_fmt, vfmt_pt, RenderingDevice.RENDER_PRIMITIVE_POINTS, 1, add_bs)

	var dl_pt := _rd.draw_list_begin(fb_pt, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl_pt, pipe_pt)
	_rd.draw_list_bind_vertex_array(dl_pt, va_pt)
	for r in h:
		_rd.draw_list_bind_index_array(dl_pt, pt_rows[r]["ia"])
		var pc := _pack_ivec4(r, VCOUNT, h, 0)
		_rd.draw_list_set_push_constant(dl_pt, pc, pc.size())
		_rd.draw_list_draw(dl_pt, true, 1)
	_rd.draw_list_end()

	_queue_readback(tex_pt, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * h * 8:
			_record_case_error("pt_size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * h * 8))
			return
		for r in h:
			var counts: Array[int] = []
			counts.resize(VCOUNT)
			counts.fill(0)
			for idx in pt_rows[r]["seq"]:
				counts[idx] += 1
			for k in VCOUNT:
				var got := _decode_f16_pixel(actual, VCOUNT, k, r)
				var cnt := float(counts[k])
				var want: Array[float] = [
					vvals[k][0] * cnt,
					vvals[k][1] * cnt,
					vvals[k][2] * cnt,
					vvals[k][3] * cnt,
				]
				if not _f4_matches(got, want, 0.0):
					_record_case_error("%s[v%d]" % [pt_rows[r]["name"], k], _fmt_f4(got), _fmt_f4(want))
	)

	# Part B: Indexed triangles with 9 uint16 indices (18 bytes, odd count) and shared vertices.
	var tri_verts: Array = [
		[Vector2(0.0, 0.0), [1.5, 2.5, 3.5, 4.5]],
		[Vector2(2.0, 0.0), [10.0, 20.0, 30.0, 40.0]],
		[Vector2(0.0, 2.0), [50.0, 60.0, 70.0, 80.0]],
		[Vector2(2.0, 2.0), [5.25, -6.5, 7.75, 8.125]],
		[Vector2(4.0, 0.0), [-11.5, 12.25, -13.75, 14.5]],
		[Vector2(4.0, 2.0), [90.0, 91.0, 92.0, 93.0]],
	]
	var tri_vb_data := PackedByteArray()
	tri_vb_data.resize(tri_verts.size() * 24)
	for i in tri_verts.size():
		var pos: Vector2 = tri_verts[i][0]
		var col: Array = tri_verts[i][1]
		tri_vb_data.encode_float(i * 24 + 0, pos.x)
		tri_vb_data.encode_float(i * 24 + 4, pos.y)
		tri_vb_data.encode_float(i * 24 + 8, col[0])
		tri_vb_data.encode_float(i * 24 + 12, col[1])
		tri_vb_data.encode_float(i * 24 + 16, col[2])
		tri_vb_data.encode_float(i * 24 + 20, col[3])

	var vfmt_tri := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, 24),
		_make_attr(0, 1, 8, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 24),
	])
	var vb_tri := _keep(_rd.vertex_buffer_create(tri_vb_data.size(), tri_vb_data))
	var va_tri := _keep(_rd.vertex_array_create(tri_verts.size(), vfmt_tri, [vb_tri]))

	# 3 triangles = 9 uint16 indices (18 bytes); vertices 1 and 2 are shared.
	# Tri 0 [0,1,2] covers pixel (0,0) with provoking vertex 0.
	# Tri 1 [3,2,1] covers pixel (1,1) with provoking vertex 3.
	# Tri 2 [4,5,1] covers pixel (3,0) with provoking vertex 4.
	var tri_indices: Array[int] = [0, 1, 2, 3, 2, 1, 4, 5, 1]
	var tri_ib_bytes := PackedByteArray()
	tri_ib_bytes.resize(tri_indices.size() * 2)
	for i in tri_indices.size():
		tri_ib_bytes.encode_u16(i * 2, tri_indices[i])
	var ib_tri := _keep(_rd.index_buffer_create(tri_indices.size(), RenderingDevice.INDEX_BUFFER_FORMAT_UINT16, tri_ib_bytes))
	var ia_tri := _keep(_rd.index_array_create(ib_tri, 0, tri_indices.size()))

	var tex_tri := _tex_2d(4, 2, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb_tri := _keep(_rd.framebuffer_create([tex_tri]))
	var fb_tri_fmt := _rd.framebuffer_get_format(fb_tri)
	var pipe_tri := _make_pipeline(shader_tri, fb_tri_fmt, vfmt_tri, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES)

	var dl_tri := _rd.draw_list_begin(fb_tri, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl_tri, pipe_tri)
	_rd.draw_list_bind_vertex_array(dl_tri, va_tri)
	_rd.draw_list_bind_index_array(dl_tri, ia_tri)
	var pc_tri := _pack_ivec4(4, 2, 0, 0)
	_rd.draw_list_set_push_constant(dl_tri, pc_tri, pc_tri.size())
	_rd.draw_list_draw(dl_tri, true, 1)
	_rd.draw_list_end()

	_queue_readback(tex_tri, func(actual: PackedByteArray) -> void:
		if actual.size() != 4 * 2 * 16:
			_record_case_error("tri_size", "%d bytes" % actual.size(), "%d bytes" % (4 * 2 * 16))
			return
		var probes: Array = [
			["tri0_v0", 0, 0, tri_verts[0][1]],
			["tri1_v3", 1, 1, tri_verts[3][1]],
			["tri2_v4", 3, 0, tri_verts[4][1]],
			["tri_empty", 2, 1, [0.0, 0.0, 0.0, 0.0]],
		]
		for p in probes:
			var got := _decode_f32_pixel(actual, 4, p[1], p[2])
			var want: Array[float] = [p[3][0], p[3][1], p[3][2], p[3][3]]
			if not _f4_matches(got, want, 0.0):
				_record_case_error(p[0], _fmt_f4(got), _fmt_f4(want))
	)


# 10. sparse_locations (locations with gaps + 16 attributes in one shader)
func _check_sparse_locations() -> void:
	var shader_gaps := _load_shader("res://sparse_gaps.glsl")
	var shader_16 := _load_shader("res://sixteen_attrs.glsl")
	if not shader_gaps.is_valid() or not shader_16.is_valid():
		return

	const VCOUNT := 4

	# Part A: Sparse locations 0, 3, 6, 11, 15 across 2 bindings.
	var gap_locs: Array[int] = [0, 3, 6, 11, 15]
	var gap_b0 := PackedByteArray()
	gap_b0.resize(VCOUNT * 48) # locs 0, 6, 15
	var gap_b1 := PackedByteArray()
	gap_b1.resize(VCOUNT * 32) # locs 3, 11
	var gap_expected: Array = []
	for _i in 5:
		gap_expected.append([])
	for v in VCOUNT:
		for li in 5:
			var loc := gap_locs[li]
			var vals: Array[float] = [
				float(loc * 10 + v) + 0.25,
				-float(loc + v * 3) - 0.5,
				float(v * 100 + loc),
				float(loc) * 0.125 + 1.0,
			]
			gap_expected[li].append(vals)
			if li == 0 or li == 2 or li == 4:
				var slot := li / 2
				var off := v * 48 + slot * 16
				for c in 4:
					gap_b0.encode_float(off + c * 4, vals[c])
			else:
				var slot := (li - 1) / 2
				var off := v * 32 + slot * 16
				for c in 4:
					gap_b1.encode_float(off + c * 4, vals[c])

	var vfmt_gaps := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 48),
		_make_attr(1, 3, 0, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 32),
		_make_attr(0, 6, 16, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 48),
		_make_attr(1, 11, 16, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 32),
		_make_attr(0, 15, 32, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 48),
	])

	# Part B: All 16 attributes (locations 0..15) packed into 2 bindings (8 each).
	var b16_0 := PackedByteArray()
	b16_0.resize(VCOUNT * 128)
	var b16_1 := PackedByteArray()
	b16_1.resize(VCOUNT * 128)
	var exp_16: Array = []
	for _i in 16:
		exp_16.append([])
	for v in VCOUNT:
		for loc in 16:
			var vals: Array[float] = [
				float(loc) + float(v) * 0.25,
				-float(loc * 2 + v) - 0.125,
				float(loc * loc + v),
				100.0 + float(loc) - float(v) * 0.5,
			]
			exp_16[loc].append(vals)
			if loc < 8:
				var off := v * 128 + loc * 16
				for c in 4:
					b16_0.encode_float(off + c * 4, vals[c])
			else:
				var off := v * 128 + (loc - 8) * 16
				for c in 4:
					b16_1.encode_float(off + c * 4, vals[c])

	var attrs_16: Array[RDVertexAttribute] = []
	for loc in 16:
		var binding := 0 if loc < 8 else 1
		var off := (loc % 8) * 16
		attrs_16.append(_make_attr(binding, loc, off, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 128))
	var vfmt_16 := _rd.vertex_format_create(attrs_16)

	if vfmt_gaps == RenderingDevice.INVALID_ID or vfmt_16 == RenderingDevice.INVALID_ID:
		_record_case_error("vfmt", "vertex_format_create failed", "valid formats")
		return

	var vb_g0 := _keep(_rd.vertex_buffer_create(gap_b0.size(), gap_b0))
	var vb_g1 := _keep(_rd.vertex_buffer_create(gap_b1.size(), gap_b1))
	var va_gaps := _keep(_rd.vertex_array_create(VCOUNT, vfmt_gaps, [vb_g0, vb_g1]))

	var vb_16_0 := _keep(_rd.vertex_buffer_create(b16_0.size(), b16_0))
	var vb_16_1 := _keep(_rd.vertex_buffer_create(b16_1.size(), b16_1))
	var va_16 := _keep(_rd.vertex_array_create(VCOUNT, vfmt_16, [vb_16_0, vb_16_1]))

	var total_rows := 5 + 16
	var tex := _tex_2d(VCOUNT, total_rows, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var pipe_gaps := _make_pipeline(shader_gaps, fb_fmt, vfmt_gaps)
	var pipe_16 := _make_pipeline(shader_16, fb_fmt, vfmt_16)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(-1234.5, -1234.5, -1234.5, -1234.5)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe_gaps)
	_rd.draw_list_bind_vertex_array(dl, va_gaps)
	for li in 5:
		var pc := _pack_ivec4(li, li, VCOUNT, total_rows)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1)
	_rd.draw_list_bind_render_pipeline(dl, pipe_16)
	_rd.draw_list_bind_vertex_array(dl, va_16)
	for loc in 16:
		var pc := _pack_ivec4(loc, 5 + loc, VCOUNT, total_rows)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * total_rows * 16:
			_record_case_error("size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * total_rows * 16))
			return
		for li in 5:
			for v in VCOUNT:
				var got := _decode_f32_pixel(actual, VCOUNT, v, li)
				var want: Array[float] = [gap_expected[li][v][0], gap_expected[li][v][1], gap_expected[li][v][2], gap_expected[li][v][3]]
				if not _f4_matches(got, want, 0.0):
					_record_case_error("sparse_loc%d[v%d]" % [gap_locs[li], v], _fmt_f4(got), _fmt_f4(want))
		for loc in 16:
			for v in VCOUNT:
				var got := _decode_f32_pixel(actual, VCOUNT, v, 5 + loc)
				var want: Array[float] = [exp_16[loc][v][0], exp_16[loc][v][1], exp_16[loc][v][2], exp_16[loc][v][3]]
				if not _f4_matches(got, want, 0.0):
					_record_case_error("attr16_loc%d[v%d]" % [loc, v], _fmt_f4(got), _fmt_f4(want))
	)


# 11. unused_attributes
func _check_unused_attributes() -> void:
	var shader := _load_shader("res://unused_attrs.glsl")
	if not shader.is_valid():
		return

	const VCOUNT := 4
	# Binding 0 (stride 48): loc 0 unused vec4, loc 1 USED vec4, loc 2 unused RGBA8_UNORM, loc 3 unused R32G32_SINT.
	var b0 := PackedByteArray()
	b0.resize(VCOUNT * 48)
	b0.fill(0x55)
	# Binding 1 (stride 32): loc 4 USED vec4, loc 5 unused RGBA16F.
	var b1 := PackedByteArray()
	b1.resize(VCOUNT * 32)
	b1.fill(0xAA)
	# Binding 2 (stride 16): loc 6 unused vec4 (entire binding unused by shader).
	var b2 := PackedByteArray()
	b2.resize(VCOUNT * 16)
	b2.fill(0x77)

	var exp_a: Array = []
	var exp_b: Array = []
	for v in VCOUNT:
		var va: Array[float] = [2.25 + float(v), -4.5 - float(v) * 0.5, 8.75 + float(v) * 2.0, 16.0 - float(v)]
		var vb_val: Array[float] = [-32.5 + float(v) * 3.0, 64.125 - float(v), -1.75 + float(v) * 0.25, 0.5 + float(v) * 4.0]
		exp_a.append(va)
		exp_b.append(vb_val)
		for c in 4:
			b0.encode_float(v * 48 + 16 + c * 4, va[c])
			b1.encode_float(v * 32 + 0 + c * 4, vb_val[c])

	var vfmt := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 48),
		_make_attr(0, 1, 16, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 48),
		_make_attr(0, 2, 32, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, 48),
		_make_attr(0, 3, 40, RenderingDevice.DATA_FORMAT_R32G32_SINT, 48),
		_make_attr(1, 4, 0, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 32),
		_make_attr(1, 5, 16, RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, 32),
		_make_attr(2, 6, 0, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, 16),
	])
	if vfmt == RenderingDevice.INVALID_ID:
		_record_case_error("vfmt", "vertex_format_create failed", "valid format")
		return

	var vb0 := _keep(_rd.vertex_buffer_create(b0.size(), b0))
	var vb1 := _keep(_rd.vertex_buffer_create(b1.size(), b1))
	var vb2 := _keep(_rd.vertex_buffer_create(b2.size(), b2))
	var va := _keep(_rd.vertex_array_create(VCOUNT, vfmt, [vb0, vb1, vb2]))

	var tex := _tex_2d(VCOUNT, 2, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var pipe := _make_pipeline(shader, fb_fmt, vfmt)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(-1234.5, -1234.5, -1234.5, -1234.5)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_vertex_array(dl, va)
	for a in 2:
		var pc := _pack_ivec4(a, a, VCOUNT, 2)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * 2 * 16:
			_record_case_error("size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * 2 * 16))
			return
		for v in VCOUNT:
			var got0 := _decode_f32_pixel(actual, VCOUNT, v, 0)
			var want0: Array[float] = [exp_a[v][0], exp_a[v][1], exp_a[v][2], exp_a[v][3]]
			if not _f4_matches(got0, want0, 0.0):
				_record_case_error("used_loc1[v%d]" % v, _fmt_f4(got0), _fmt_f4(want0))
			var got1 := _decode_f32_pixel(actual, VCOUNT, v, 1)
			var want1: Array[float] = [exp_b[v][0], exp_b[v][1], exp_b[v][2], exp_b[v][3]]
			if not _f4_matches(got1, want1, 0.0):
				_record_case_error("used_loc4[v%d]" % v, _fmt_f4(got1), _fmt_f4(want1))
	)


# 12. storage_and_vertex_buffer
func _check_storage_and_vertex_buffer() -> void:
	var comp_shader := _load_shader("res://compute_fill_vb.glsl")
	var draw_shader := _load_shader("res://two_attrs.glsl")
	if not comp_shader.is_valid() or not draw_shader.is_valid():
		return

	const VCOUNT := 8
	const STRIDE := 32

	var init_data := PackedByteArray()
	init_data.resize(VCOUNT * STRIDE)
	for i in range(0, init_data.size(), 4):
		init_data.encode_float(i, -1.0)

	var vb := _keep(_rd.vertex_buffer_create(
		init_data.size(), init_data, RenderingDevice.BUFFER_CREATION_AS_STORAGE_BIT
	))
	var vfmt := _rd.vertex_format_create([
		_make_attr(0, 0, 0, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, STRIDE),
		_make_attr(0, 1, 16, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, STRIDE),
	])
	if vfmt == RenderingDevice.INVALID_ID:
		_record_case_error("vfmt", "vertex_format_create failed", "valid format")
		return
	var va := _keep(_rd.vertex_array_create(VCOUNT, vfmt, [vb]))

	var comp_pipe := _keep(_rd.compute_pipeline_create(comp_shader))
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u.binding = 0
	u.add_id(vb)
	var uset := _keep(_rd.uniform_set_create([u], comp_shader, 0))

	var tex := _tex_2d(VCOUNT, 4, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var draw_pipe := _make_pipeline(draw_shader, fb_fmt, vfmt)

	# Phase 0: compute writes vb, draw reads vb into rows 0..1.
	var cl0 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl0, comp_pipe)
	_rd.compute_list_bind_uniform_set(cl0, uset, 0)
	var cpc0 := _pack_ivec4(0, VCOUNT, 0, 0)
	_rd.compute_list_set_push_constant(cl0, cpc0, cpc0.size())
	_rd.compute_list_dispatch(cl0, VCOUNT, 1, 1)
	_rd.compute_list_end()

	var dl0 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(-1234.5, -1234.5, -1234.5, -1234.5)]))
	_rd.draw_list_bind_render_pipeline(dl0, draw_pipe)
	_rd.draw_list_bind_vertex_array(dl0, va)
	for a in 2:
		var pc := _pack_ivec4(a, a, VCOUNT, 4)
		_rd.draw_list_set_push_constant(dl0, pc, pc.size())
		_rd.draw_list_draw(dl0, false, 1)
	_rd.draw_list_end()

	# Phase 1 (same frame): compute overwrites vb, second draw reads updated vb into rows 2..3.
	var cl1 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl1, comp_pipe)
	_rd.compute_list_bind_uniform_set(cl1, uset, 0)
	var cpc1 := _pack_ivec4(1, VCOUNT, 0, 0)
	_rd.compute_list_set_push_constant(cl1, cpc1, cpc1.size())
	_rd.compute_list_dispatch(cl1, VCOUNT, 1, 1)
	_rd.compute_list_end()

	var dl1 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_DEFAULT_ALL)
	_rd.draw_list_bind_render_pipeline(dl1, draw_pipe)
	_rd.draw_list_bind_vertex_array(dl1, va)
	for a in 2:
		var pc := _pack_ivec4(a, 2 + a, VCOUNT, 4)
		_rd.draw_list_set_push_constant(dl1, pc, pc.size())
		_rd.draw_list_draw(dl1, false, 1)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		if actual.size() != VCOUNT * 4 * 16:
			_record_case_error("size", "%d bytes" % actual.size(), "%d bytes" % (VCOUNT * 4 * 16))
			return
		for phase in 2:
			var fp := float(phase)
			for i in VCOUNT:
				var fi := float(i)
				var want0: Array[float] = [
					fi * 1.5 + 0.25 + fp * 10.0,
					-fi * 2.25 - fp * 4.0,
					fi * fi + 0.5,
					100.0 + fi + fp * 32.0,
				]
				var want1: Array[float] = [
					float(i + 1) * 0.125 + fp,
					float(7 - i) * 3.5,
					-0.75 - fi - fp * 2.0,
					fi * 16.0 + fp * 0.5,
				]
				var got0 := _decode_f32_pixel(actual, VCOUNT, i, phase * 2 + 0)
				if not _f4_matches(got0, want0, 0.0):
					_record_case_error("phase%d_attr0[v%d]" % [phase, i], _fmt_f4(got0), _fmt_f4(want0))
				var got1 := _decode_f32_pixel(actual, VCOUNT, i, phase * 2 + 1)
				if not _f4_matches(got1, want1, 0.0):
					_record_case_error("phase%d_attr1[v%d]" % [phase, i], _fmt_f4(got1), _fmt_f4(want1))
	)
