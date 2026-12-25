extends Node
## RenderingDevice fixed-function pipeline state checks.
## Exercises blending, depth, stencil, multisampling, sample mask, alpha to
## coverage, sample shading, and logic ops against exact expected values
## computed in GDScript from the Vulkan specification.

const COLOR_ATT := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const COLOR_RESOLVE_DST := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_TO_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const DEPTH_ATT := RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT

# Exact dyadic fractions (k / 32) from 12 distinct {k, 32-k} pairs so all 12
# channels and their (1 - x) complements are distinct, and every product sum or
# difference stays bit-exact in R16G16B16A16_SFLOAT.
const BLEND_SRC := Color(3.0 / 32.0, 11.0 / 32.0, 25.0 / 32.0, 19.0 / 32.0)
const BLEND_DST := Color(5.0 / 32.0, 15.0 / 32.0, 23.0 / 32.0, 22.0 / 32.0)
const BLEND_CONST := Color(2.0 / 32.0, 12.0 / 32.0, 26.0 / 32.0, 28.0 / 32.0)

const BLEND_FACTORS: Array[Dictionary] = [
	{"name": "ZERO", "op": RenderingDevice.BLEND_FACTOR_ZERO},
	{"name": "ONE", "op": RenderingDevice.BLEND_FACTOR_ONE},
	{"name": "SRC_COLOR", "op": RenderingDevice.BLEND_FACTOR_SRC_COLOR},
	{"name": "ONE_MINUS_SRC_COLOR", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_COLOR},
	{"name": "DST_COLOR", "op": RenderingDevice.BLEND_FACTOR_DST_COLOR},
	{"name": "ONE_MINUS_DST_COLOR", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_COLOR},
	{"name": "SRC_ALPHA", "op": RenderingDevice.BLEND_FACTOR_SRC_ALPHA},
	{"name": "ONE_MINUS_SRC_ALPHA", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_ALPHA},
	{"name": "DST_ALPHA", "op": RenderingDevice.BLEND_FACTOR_DST_ALPHA},
	{"name": "ONE_MINUS_DST_ALPHA", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_ALPHA},
	{"name": "CONSTANT_COLOR", "op": RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR},
	{"name": "ONE_MINUS_CONSTANT_COLOR", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR},
	{"name": "CONSTANT_ALPHA", "op": RenderingDevice.BLEND_FACTOR_CONSTANT_ALPHA},
	{"name": "ONE_MINUS_CONSTANT_ALPHA", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA},
	{"name": "SRC_ALPHA_SATURATE", "op": RenderingDevice.BLEND_FACTOR_SRC_ALPHA_SATURATE},
]

const BLEND_OPS: Array[Dictionary] = [
	{"name": "ADD", "op": RenderingDevice.BLEND_OP_ADD},
	{"name": "SUBTRACT", "op": RenderingDevice.BLEND_OP_SUBTRACT},
	{"name": "REVERSE_SUBTRACT", "op": RenderingDevice.BLEND_OP_REVERSE_SUBTRACT},
	{"name": "MINIMUM", "op": RenderingDevice.BLEND_OP_MINIMUM},
	{"name": "MAXIMUM", "op": RenderingDevice.BLEND_OP_MAXIMUM},
]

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

const STENCIL_OPS: Array[Dictionary] = [
	{"name": "KEEP", "op": RenderingDevice.STENCIL_OP_KEEP},
	{"name": "ZERO", "op": RenderingDevice.STENCIL_OP_ZERO},
	{"name": "REPLACE", "op": RenderingDevice.STENCIL_OP_REPLACE},
	{"name": "INCREMENT_AND_CLAMP", "op": RenderingDevice.STENCIL_OP_INCREMENT_AND_CLAMP},
	{"name": "DECREMENT_AND_CLAMP", "op": RenderingDevice.STENCIL_OP_DECREMENT_AND_CLAMP},
	{"name": "INVERT", "op": RenderingDevice.STENCIL_OP_INVERT},
	{"name": "INCREMENT_AND_WRAP", "op": RenderingDevice.STENCIL_OP_INCREMENT_AND_WRAP},
	{"name": "DECREMENT_AND_WRAP", "op": RenderingDevice.STENCIL_OP_DECREMENT_AND_WRAP},
]

const LOGIC_OPS: Array[Dictionary] = [
	{"name": "CLEAR", "op": RenderingDevice.LOGIC_OP_CLEAR},
	{"name": "AND", "op": RenderingDevice.LOGIC_OP_AND},
	{"name": "AND_REVERSE", "op": RenderingDevice.LOGIC_OP_AND_REVERSE},
	{"name": "COPY", "op": RenderingDevice.LOGIC_OP_COPY},
	{"name": "AND_INVERTED", "op": RenderingDevice.LOGIC_OP_AND_INVERTED},
	{"name": "NO_OP", "op": RenderingDevice.LOGIC_OP_NO_OP},
	{"name": "XOR", "op": RenderingDevice.LOGIC_OP_XOR},
	{"name": "OR", "op": RenderingDevice.LOGIC_OP_OR},
	{"name": "NOR", "op": RenderingDevice.LOGIC_OP_NOR},
	{"name": "EQUIVALENT", "op": RenderingDevice.LOGIC_OP_EQUIVALENT},
	{"name": "INVERT", "op": RenderingDevice.LOGIC_OP_INVERT},
	{"name": "OR_REVERSE", "op": RenderingDevice.LOGIC_OP_OR_REVERSE},
	{"name": "COPY_INVERTED", "op": RenderingDevice.LOGIC_OP_COPY_INVERTED},
	{"name": "OR_INVERTED", "op": RenderingDevice.LOGIC_OP_OR_INVERTED},
	{"name": "NAND", "op": RenderingDevice.LOGIC_OP_NAND},
	{"name": "SET", "op": RenderingDevice.LOGIC_OP_SET},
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
		print("Fixed function check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "blend_factors", "fn": _check_blend_factors},
		{"name": "blend_ops", "fn": _check_blend_ops},
		{"name": "blend_constant_alpha", "fn": _check_blend_constant_alpha},
		{"name": "blend_constant_dynamic", "fn": _check_blend_constant_dynamic},
		{"name": "blend_per_target", "fn": _check_blend_per_target},
		{"name": "depth_compare", "fn": _check_depth_compare},
		{"name": "depth_clear_and_load", "fn": _check_depth_clear_and_load},
		{"name": "stencil_compare", "fn": _check_stencil_compare},
		{"name": "stencil_ops", "fn": _check_stencil_ops},
		{"name": "stencil_two_sided", "fn": _check_stencil_two_sided},
		{"name": "stencil_two_sided_masks", "fn": _check_stencil_two_sided_masks},
		{"name": "stencil_culled_front", "fn": _check_stencil_culled_front},
		{"name": "depth_bias", "fn": _check_depth_bias},
		{"name": "multisample", "fn": _check_multisample},
		{"name": "sample_mask", "fn": _check_sample_mask},
		{"name": "alpha_to_coverage", "fn": _check_alpha_to_coverage},
		{"name": "sample_shading_and_id", "fn": _check_sample_shading_and_id},
		{"name": "logic_ops", "fn": _check_logic_ops},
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
		print("Fixed function check: passed")
	else:
		print("Fixed function check: FAILED (%s)" % ", ".join(_failed_checks))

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


func _pick_float_blend_format() -> RenderingDevice.DataFormat:
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT, COLOR_ATT):
		return RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, COLOR_ATT):
		return RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT
	return RenderingDevice.DATA_FORMAT_MAX


func _pick_depth_stencil_format() -> RenderingDevice.DataFormat:
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT, DEPTH_ATT):
		return RenderingDevice.DATA_FORMAT_D32_SFLOAT_S8_UINT
	if _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_D24_UNORM_S8_UINT, DEPTH_ATT):
		return RenderingDevice.DATA_FORMAT_D24_UNORM_S8_UINT
	return RenderingDevice.DATA_FORMAT_MAX


func _tex_2d(
	w: int,
	h: int,
	fmt_id: RenderingDevice.DataFormat,
	usage: int,
	samples: RenderingDevice.TextureSamples = RenderingDevice.TEXTURE_SAMPLES_1,
	is_resolve: bool = false
) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = w
	fmt.height = h
	fmt.format = fmt_id
	fmt.usage_bits = usage
	fmt.samples = samples
	fmt.is_resolve_buffer = is_resolve
	return _keep(_rd.texture_create(fmt, RDTextureView.new(), []))


func _pack_solid_pc(col: Color, depth_val: float = 0.5, winding: int = 0, slope_z: float = 0.0) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(32)
	out.encode_float(0, col.r)
	out.encode_float(4, col.g)
	out.encode_float(8, col.b)
	out.encode_float(12, col.a)
	out.encode_float(16, depth_val)
	out.encode_s32(20, winding)
	out.encode_float(24, slope_z)
	out.encode_float(28, 0.0)
	return out


func _pack_vec4(col: Color) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_float(0, col.r)
	out.encode_float(4, col.g)
	out.encode_float(8, col.b)
	out.encode_float(12, col.a)
	return out


func _pack_ivec4(a: int, b: int, c: int, d: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_s32(0, a)
	out.encode_s32(4, b)
	out.encode_s32(8, c)
	out.encode_s32(12, d)
	return out


func _pack_uvec4(a: int, b: int, c: int, d: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(16)
	out.encode_u32(0, a & 0xFFFFFFFF)
	out.encode_u32(4, b & 0xFFFFFFFF)
	out.encode_u32(8, c & 0xFFFFFFFF)
	out.encode_u32(12, d & 0xFFFFFFFF)
	return out


func _make_pipeline(
	shader: RID,
	fb_fmt: int,
	color_count: int = 1,
	rast: RDPipelineRasterizationState = null,
	ms: RDPipelineMultisampleState = null,
	ds: RDPipelineDepthStencilState = null,
	bs: RDPipelineColorBlendState = null,
	dynamic_state_flags: int = 0
) -> RID:
	var r_state := rast
	if r_state == null:
		r_state = RDPipelineRasterizationState.new()
		r_state.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var m_state := ms if ms != null else RDPipelineMultisampleState.new()
	var d_state := ds if ds != null else RDPipelineDepthStencilState.new()
	var b_state := bs
	if b_state == null:
		b_state = RDPipelineColorBlendState.new()
		for _i in color_count:
			b_state.attachments.append(RDPipelineColorBlendStateAttachment.new())
	return _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		r_state, m_state, d_state, b_state, dynamic_state_flags
	))


func _make_blend_state(
	src_c: RenderingDevice.BlendFactor,
	dst_c: RenderingDevice.BlendFactor,
	op_c: RenderingDevice.BlendOperation,
	src_a: RenderingDevice.BlendFactor,
	dst_a: RenderingDevice.BlendFactor,
	op_a: RenderingDevice.BlendOperation,
	cnst: Color = BLEND_CONST
) -> RDPipelineColorBlendState:
	var bs := RDPipelineColorBlendState.new()
	bs.blend_constant = cnst
	var att := RDPipelineColorBlendStateAttachment.new()
	att.enable_blend = true
	att.src_color_blend_factor = src_c
	att.dst_color_blend_factor = dst_c
	att.color_blend_op = op_c
	att.src_alpha_blend_factor = src_a
	att.dst_alpha_blend_factor = dst_a
	att.alpha_blend_op = op_a
	bs.attachments.append(att)
	return bs


func _make_write_mask_blend(wr: bool, wg: bool, wb: bool, wa: bool) -> RDPipelineColorBlendState:
	var bs := RDPipelineColorBlendState.new()
	var att := RDPipelineColorBlendStateAttachment.new()
	att.write_r = wr
	att.write_g = wg
	att.write_b = wb
	att.write_a = wa
	bs.attachments.append(att)
	return bs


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


func _decode_float_pixel(data: PackedByteArray, fmt_id: RenderingDevice.DataFormat, w: int, px: int, py: int) -> Color:
	var idx := py * w + px
	if fmt_id == RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT:
		var off := idx * 8
		return Color(
			data.decode_half(off + 0),
			data.decode_half(off + 2),
			data.decode_half(off + 4),
			data.decode_half(off + 6)
		)
	var off := idx * 16
	return Color(
		data.decode_float(off + 0),
		data.decode_float(off + 4),
		data.decode_float(off + 8),
		data.decode_float(off + 12)
	)


func _decode_rgba8_pixel(data: PackedByteArray, w: int, px: int, py: int) -> Vector4i:
	var off := (py * w + px) * 4
	return Vector4i(data[off], data[off + 1], data[off + 2], data[off + 3])


func _fmt_color(c: Color) -> String:
	return "(%.6f, %.6f, %.6f, %.6f)" % [c.r, c.g, c.b, c.a]


func _fmt_rgba8(v: Vector4i) -> String:
	return "(%d, %d, %d, %d)" % [v.x, v.y, v.z, v.w]


func _color_matches(got: Color, want: Color, tol: float = 0.0) -> bool:
	if is_nan(got.r) or is_nan(got.g) or is_nan(got.b) or is_nan(got.a):
		return false
	if tol == 0.0:
		return got.r == want.r and got.g == want.g and got.b == want.b and got.a == want.a
	return (
		absf(got.r - want.r) <= tol
		and absf(got.g - want.g) <= tol
		and absf(got.b - want.b) <= tol
		and absf(got.a - want.a) <= tol
	)


# --- Vulkan specification evaluators ---

func _eval_blend_factor_rgb(factor: RenderingDevice.BlendFactor, s: Color, d: Color, c: Color) -> Vector3:
	match factor:
		RenderingDevice.BLEND_FACTOR_ZERO:
			return Vector3(0.0, 0.0, 0.0)
		RenderingDevice.BLEND_FACTOR_ONE:
			return Vector3(1.0, 1.0, 1.0)
		RenderingDevice.BLEND_FACTOR_SRC_COLOR:
			return Vector3(s.r, s.g, s.b)
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_COLOR:
			return Vector3(1.0 - s.r, 1.0 - s.g, 1.0 - s.b)
		RenderingDevice.BLEND_FACTOR_DST_COLOR:
			return Vector3(d.r, d.g, d.b)
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_COLOR:
			return Vector3(1.0 - d.r, 1.0 - d.g, 1.0 - d.b)
		RenderingDevice.BLEND_FACTOR_SRC_ALPHA:
			return Vector3(s.a, s.a, s.a)
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
			return Vector3(1.0 - s.a, 1.0 - s.a, 1.0 - s.a)
		RenderingDevice.BLEND_FACTOR_DST_ALPHA:
			return Vector3(d.a, d.a, d.a)
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_ALPHA:
			return Vector3(1.0 - d.a, 1.0 - d.a, 1.0 - d.a)
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR:
			return Vector3(c.r, c.g, c.b)
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR:
			return Vector3(1.0 - c.r, 1.0 - c.g, 1.0 - c.b)
		RenderingDevice.BLEND_FACTOR_CONSTANT_ALPHA:
			return Vector3(c.a, c.a, c.a)
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA:
			return Vector3(1.0 - c.a, 1.0 - c.a, 1.0 - c.a)
		RenderingDevice.BLEND_FACTOR_SRC_ALPHA_SATURATE:
			var f := minf(s.a, 1.0 - d.a)
			return Vector3(f, f, f)
	return Vector3.ZERO


func _eval_blend_factor_alpha(factor: RenderingDevice.BlendFactor, s: Color, d: Color, c: Color) -> float:
	match factor:
		RenderingDevice.BLEND_FACTOR_ZERO:
			return 0.0
		RenderingDevice.BLEND_FACTOR_ONE:
			return 1.0
		RenderingDevice.BLEND_FACTOR_SRC_COLOR, RenderingDevice.BLEND_FACTOR_SRC_ALPHA:
			return s.a
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_COLOR, RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
			return 1.0 - s.a
		RenderingDevice.BLEND_FACTOR_DST_COLOR, RenderingDevice.BLEND_FACTOR_DST_ALPHA:
			return d.a
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_COLOR, RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_ALPHA:
			return 1.0 - d.a
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR, RenderingDevice.BLEND_FACTOR_CONSTANT_ALPHA:
			return c.a
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA:
			return 1.0 - c.a
		RenderingDevice.BLEND_FACTOR_SRC_ALPHA_SATURATE:
			return 1.0
	return 0.0


func _eval_blend_op_scalar(op: RenderingDevice.BlendOperation, sv: float, dv: float, fs: float, fd: float) -> float:
	match op:
		RenderingDevice.BLEND_OP_ADD:
			return sv * fs + dv * fd
		RenderingDevice.BLEND_OP_SUBTRACT:
			return sv * fs - dv * fd
		RenderingDevice.BLEND_OP_REVERSE_SUBTRACT:
			return dv * fd - sv * fs
		RenderingDevice.BLEND_OP_MINIMUM:
			return minf(sv, dv)
		RenderingDevice.BLEND_OP_MAXIMUM:
			return maxf(sv, dv)
	return 0.0


func _eval_blend(
	s: Color,
	d: Color,
	c: Color,
	src_c: RenderingDevice.BlendFactor,
	dst_c: RenderingDevice.BlendFactor,
	op_c: RenderingDevice.BlendOperation,
	src_a: RenderingDevice.BlendFactor,
	dst_a: RenderingDevice.BlendFactor,
	op_a: RenderingDevice.BlendOperation
) -> Color:
	var fs_rgb := _eval_blend_factor_rgb(src_c, s, d, c)
	var fd_rgb := _eval_blend_factor_rgb(dst_c, s, d, c)
	var fs_a := _eval_blend_factor_alpha(src_a, s, d, c)
	var fd_a := _eval_blend_factor_alpha(dst_a, s, d, c)
	return Color(
		_eval_blend_op_scalar(op_c, s.r, d.r, fs_rgb.x, fd_rgb.x),
		_eval_blend_op_scalar(op_c, s.g, d.g, fs_rgb.y, fd_rgb.y),
		_eval_blend_op_scalar(op_c, s.b, d.b, fs_rgb.z, fd_rgb.z),
		_eval_blend_op_scalar(op_a, s.a, d.a, fs_a, fd_a)
	)


func _eval_compare(op: RenderingDevice.CompareOperator, lhs: float, rhs: float) -> bool:
	match op:
		RenderingDevice.COMPARE_OP_NEVER:
			return false
		RenderingDevice.COMPARE_OP_LESS:
			return lhs < rhs
		RenderingDevice.COMPARE_OP_EQUAL:
			return lhs == rhs
		RenderingDevice.COMPARE_OP_LESS_OR_EQUAL:
			return lhs <= rhs
		RenderingDevice.COMPARE_OP_GREATER:
			return lhs > rhs
		RenderingDevice.COMPARE_OP_NOT_EQUAL:
			return lhs != rhs
		RenderingDevice.COMPARE_OP_GREATER_OR_EQUAL:
			return lhs >= rhs
		RenderingDevice.COMPARE_OP_ALWAYS:
			return true
	return false


func _eval_stencil_op(op: RenderingDevice.StencilOperation, old_val: int, ref_val: int, write_mask: int) -> int:
	var s := old_val & 0xFF
	var r := ref_val & 0xFF
	var res := s
	match op:
		RenderingDevice.STENCIL_OP_KEEP:
			res = s
		RenderingDevice.STENCIL_OP_ZERO:
			res = 0
		RenderingDevice.STENCIL_OP_REPLACE:
			res = r
		RenderingDevice.STENCIL_OP_INCREMENT_AND_CLAMP:
			res = mini(s + 1, 255)
		RenderingDevice.STENCIL_OP_DECREMENT_AND_CLAMP:
			res = maxi(s - 1, 0)
		RenderingDevice.STENCIL_OP_INVERT:
			res = (~s) & 0xFF
		RenderingDevice.STENCIL_OP_INCREMENT_AND_WRAP:
			res = (s + 1) & 0xFF
		RenderingDevice.STENCIL_OP_DECREMENT_AND_WRAP:
			res = (s - 1) & 0xFF
	var wm := write_mask & 0xFF
	return (s & ((~wm) & 0xFF)) | (res & wm)


func _eval_logic_op(op: RenderingDevice.LogicOperation, s: int, d: int) -> int:
	var res := 0
	match op:
		RenderingDevice.LOGIC_OP_CLEAR:
			res = 0
		RenderingDevice.LOGIC_OP_AND:
			res = s & d
		RenderingDevice.LOGIC_OP_AND_REVERSE:
			res = s & (~d)
		RenderingDevice.LOGIC_OP_COPY:
			res = s
		RenderingDevice.LOGIC_OP_AND_INVERTED:
			res = (~s) & d
		RenderingDevice.LOGIC_OP_NO_OP:
			res = d
		RenderingDevice.LOGIC_OP_XOR:
			res = s ^ d
		RenderingDevice.LOGIC_OP_OR:
			res = s | d
		RenderingDevice.LOGIC_OP_NOR:
			res = ~(s | d)
		RenderingDevice.LOGIC_OP_EQUIVALENT:
			res = ~(s ^ d)
		RenderingDevice.LOGIC_OP_INVERT:
			res = ~d
		RenderingDevice.LOGIC_OP_OR_REVERSE:
			res = s | (~d)
		RenderingDevice.LOGIC_OP_COPY_INVERTED:
			res = ~s
		RenderingDevice.LOGIC_OP_OR_INVERTED:
			res = (~s) | d
		RenderingDevice.LOGIC_OP_NAND:
			res = ~(s & d)
		RenderingDevice.LOGIC_OP_SET:
			res = 0xFF
	return res & 0xFF


# Helper: run a table of blend cases into a float color target and verify each case.
func _run_blend_table(cases: Array[Dictionary], dst_clear: Color) -> void:
	var fmt_id := _pick_float_blend_format()
	if fmt_id == RenderingDevice.DATA_FORMAT_MAX:
		_current_skip = "neither R16G16B16A16_SFLOAT nor R32G32B32A32_SFLOAT is supported"
		return
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var count := cases.size()
	var w := mini(count, 8)
	var h := (count + w - 1) / w
	var tex := _tex_2d(w, h, fmt_id, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var pipes: Array[RID] = []
	for entry in cases:
		var bs := _make_blend_state(
			entry["src_c"], entry["dst_c"], entry["op_c"],
			entry["src_a"], entry["dst_a"], entry["op_a"],
			entry["cnst"]
		)
		pipes.append(_make_pipeline(shader, fb_fmt, 1, null, null, null, bs))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([dst_clear]))
	for i in count:
		var px := i % w
		var py := i / w
		_rd.draw_list_enable_scissor(dl, Rect2(px, py, 1, 1))
		_rd.draw_list_bind_render_pipeline(dl, pipes[i])
		var pc := _pack_solid_pc(cases[i]["src"])
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		var bpp := 8 if fmt_id == RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT else 16
		if actual.size() != w * h * bpp:
			_record_case_error("size", "%d bytes" % actual.size(), "%d bytes" % (w * h * bpp))
			return
		for i in count:
			var entry: Dictionary = cases[i]
			var got := _decode_float_pixel(actual, fmt_id, w, i % w, i / w)
			var want := _eval_blend(
				entry["src"], dst_clear, entry["cnst"],
				entry["src_c"], entry["dst_c"], entry["op_c"],
				entry["src_a"], entry["dst_a"], entry["op_a"]
			)
			if not _color_matches(got, want, 0.0):
				_record_case_error(entry["name"], _fmt_color(got), _fmt_color(want))
	)


# Helper: read the 8-bit stencil buffer bit-by-bit into the R channel of an RGBA8 target.
func _make_stencil_read_pipelines(shader: RID, fb_fmt: int) -> Array[RID]:
	var pipes: Array[RID] = []
	for bit in 8:
		var bit_mask := 1 << bit
		var ds := RDPipelineDepthStencilState.new()
		ds.enable_depth_test = false
		ds.enable_depth_write = false
		ds.enable_stencil = true
		ds.front_op_compare = RenderingDevice.COMPARE_OP_EQUAL
		ds.front_op_compare_mask = bit_mask
		ds.front_op_write_mask = 0
		ds.front_op_reference = bit_mask
		ds.front_op_fail = RenderingDevice.STENCIL_OP_KEEP
		ds.front_op_pass = RenderingDevice.STENCIL_OP_KEEP
		ds.front_op_depth_fail = RenderingDevice.STENCIL_OP_KEEP
		ds.back_op_compare = RenderingDevice.COMPARE_OP_EQUAL
		ds.back_op_compare_mask = bit_mask
		ds.back_op_write_mask = 0
		ds.back_op_reference = bit_mask
		ds.back_op_fail = RenderingDevice.STENCIL_OP_KEEP
		ds.back_op_pass = RenderingDevice.STENCIL_OP_KEEP
		ds.back_op_depth_fail = RenderingDevice.STENCIL_OP_KEEP
		var bs := _make_blend_state(
			RenderingDevice.BLEND_FACTOR_ONE,
			RenderingDevice.BLEND_FACTOR_ONE,
			RenderingDevice.BLEND_OP_ADD,
			RenderingDevice.BLEND_FACTOR_ONE,
			RenderingDevice.BLEND_FACTOR_ZERO,
			RenderingDevice.BLEND_OP_ADD
		)
		pipes.append(_make_pipeline(shader, fb_fmt, 1, null, null, ds, bs))
	return pipes


func _emit_stencil_bit_reads(dl: int, read_pipes: Array[RID]) -> void:
	_rd.draw_list_disable_scissor(dl)
	for bit in 8:
		_rd.draw_list_bind_render_pipeline(dl, read_pipes[bit])
		var pc := _pack_solid_pc(Color(float(1 << bit) / 255.0, 0.0, 0.0, 1.0))
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)


func _make_stencil_set_pipeline(shader: RID, fb_fmt: int, val: int) -> RID:
	var ds := RDPipelineDepthStencilState.new()
	ds.enable_depth_test = false
	ds.enable_depth_write = false
	ds.enable_stencil = true
	ds.front_op_compare = RenderingDevice.COMPARE_OP_ALWAYS
	ds.front_op_compare_mask = 0xFF
	ds.front_op_write_mask = 0xFF
	ds.front_op_reference = val & 0xFF
	ds.front_op_pass = RenderingDevice.STENCIL_OP_REPLACE
	ds.front_op_fail = RenderingDevice.STENCIL_OP_KEEP
	ds.front_op_depth_fail = RenderingDevice.STENCIL_OP_KEEP
	ds.back_op_compare = RenderingDevice.COMPARE_OP_ALWAYS
	ds.back_op_compare_mask = 0xFF
	ds.back_op_write_mask = 0xFF
	ds.back_op_reference = val & 0xFF
	ds.back_op_pass = RenderingDevice.STENCIL_OP_REPLACE
	ds.back_op_fail = RenderingDevice.STENCIL_OP_KEEP
	ds.back_op_depth_fail = RenderingDevice.STENCIL_OP_KEEP
	var bs := _make_write_mask_blend(false, false, false, false)
	return _make_pipeline(shader, fb_fmt, 1, null, null, ds, bs)


# 1. blend_factors
func _check_blend_factors() -> void:
	var cases: Array[Dictionary] = []
	var n := BLEND_FACTORS.size()
	for i in n:
		var f: Dictionary = BLEND_FACTORS[i]
		var sa_entry: Dictionary = BLEND_FACTORS[(i + 5) % n]
		var da_entry: Dictionary = BLEND_FACTORS[(i + 9) % n]
		cases.append({
			"name": "src_rgb=%s(a=%s/%s)" % [f["name"], sa_entry["name"], da_entry["name"]],
			"src": BLEND_SRC,
			"cnst": BLEND_CONST,
			"src_c": f["op"],
			"dst_c": RenderingDevice.BLEND_FACTOR_ONE,
			"op_c": RenderingDevice.BLEND_OP_ADD,
			"src_a": sa_entry["op"],
			"dst_a": da_entry["op"],
			"op_a": RenderingDevice.BLEND_OP_ADD,
		})
	for i in n:
		var f: Dictionary = BLEND_FACTORS[i]
		var sa_entry: Dictionary = BLEND_FACTORS[(i + 7) % n]
		var da_entry: Dictionary = BLEND_FACTORS[(i + 11) % n]
		cases.append({
			"name": "dst_rgb=%s(a=%s/%s)" % [f["name"], sa_entry["name"], da_entry["name"]],
			"src": BLEND_SRC,
			"cnst": BLEND_CONST,
			"src_c": RenderingDevice.BLEND_FACTOR_ONE,
			"dst_c": f["op"],
			"op_c": RenderingDevice.BLEND_OP_ADD,
			"src_a": sa_entry["op"],
			"dst_a": da_entry["op"],
			"op_a": RenderingDevice.BLEND_OP_ADD,
		})
	# Second branch of SRC_ALPHA_SATURATE where Sa < 1 - Da (4/32 < 10/32).
	var low_sa_src := Color(BLEND_SRC.r, BLEND_SRC.g, BLEND_SRC.b, 4.0 / 32.0)
	cases.append({
		"name": "src_rgb=SRC_ALPHA_SATURATE_low_sa",
		"src": low_sa_src,
		"cnst": BLEND_CONST,
		"src_c": RenderingDevice.BLEND_FACTOR_SRC_ALPHA_SATURATE,
		"dst_c": RenderingDevice.BLEND_FACTOR_ZERO,
		"op_c": RenderingDevice.BLEND_OP_ADD,
		"src_a": RenderingDevice.BLEND_FACTOR_SRC_ALPHA_SATURATE,
		"dst_a": RenderingDevice.BLEND_FACTOR_ZERO,
		"op_a": RenderingDevice.BLEND_OP_ADD,
	})
	_run_blend_table(cases, BLEND_DST)


# 2. blend_ops
func _check_blend_ops() -> void:
	# Mix of channels where S < D and S > D so MIN/MAX select from both.
	var dst_col := Color(23.0 / 32.0, 9.0 / 32.0, 19.0 / 32.0, 11.0 / 32.0)
	var src_hi_a := Color(3.0 / 32.0, 25.0 / 32.0, 7.0 / 32.0, 21.0 / 32.0)
	var src_lo_a := Color(27.0 / 32.0, 5.0 / 32.0, 29.0 / 32.0, 6.0 / 32.0)

	var cases: Array[Dictionary] = []
	var n := BLEND_OPS.size()
	for i in n:
		var oc: Dictionary = BLEND_OPS[i]
		var oa: Dictionary = BLEND_OPS[(i + 1) % n]
		cases.append({
			"name": "rgb=%s_a=%s_hi_a" % [oc["name"], oa["name"]],
			"src": src_hi_a,
			"cnst": BLEND_CONST,
			"src_c": RenderingDevice.BLEND_FACTOR_SRC_ALPHA,
			"dst_c": RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
			"op_c": oc["op"],
			"src_a": RenderingDevice.BLEND_FACTOR_DST_ALPHA,
			"dst_a": RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
			"op_a": oa["op"],
		})
	for i in n:
		var oa: Dictionary = BLEND_OPS[i]
		var oc: Dictionary = BLEND_OPS[(i + 2) % n]
		# Use ZERO / CONSTANT_COLOR so MINIMUM/MAXIMUM fail if factors are not ignored.
		var fc_src := RenderingDevice.BLEND_FACTOR_ZERO if (oc["op"] == RenderingDevice.BLEND_OP_MINIMUM or oc["op"] == RenderingDevice.BLEND_OP_MAXIMUM) else RenderingDevice.BLEND_FACTOR_DST_ALPHA
		var fc_dst := RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR if (oc["op"] == RenderingDevice.BLEND_OP_MINIMUM or oc["op"] == RenderingDevice.BLEND_OP_MAXIMUM) else RenderingDevice.BLEND_FACTOR_SRC_ALPHA
		var fa_src := RenderingDevice.BLEND_FACTOR_ZERO if (oa["op"] == RenderingDevice.BLEND_OP_MINIMUM or oa["op"] == RenderingDevice.BLEND_OP_MAXIMUM) else RenderingDevice.BLEND_FACTOR_ONE_MINUS_DST_ALPHA
		var fa_dst := RenderingDevice.BLEND_FACTOR_ZERO if (oa["op"] == RenderingDevice.BLEND_OP_MINIMUM or oa["op"] == RenderingDevice.BLEND_OP_MAXIMUM) else RenderingDevice.BLEND_FACTOR_SRC_ALPHA
		cases.append({
			"name": "rgb=%s_a=%s_lo_a" % [oc["name"], oa["name"]],
			"src": src_lo_a,
			"cnst": BLEND_CONST,
			"src_c": fc_src,
			"dst_c": fc_dst,
			"op_c": oc["op"],
			"src_a": fa_src,
			"dst_a": fa_dst,
			"op_a": oa["op"],
		})
	_run_blend_table(cases, dst_col)


# 3. blend_constant_alpha
func _check_blend_constant_alpha() -> void:
	var cnst_factors: Array[Dictionary] = [
		{"name": "CONSTANT_COLOR", "op": RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR},
		{"name": "ONE_MINUS_CONSTANT_COLOR", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR},
		{"name": "CONSTANT_ALPHA", "op": RenderingDevice.BLEND_FACTOR_CONSTANT_ALPHA},
		{"name": "ONE_MINUS_CONSTANT_ALPHA", "op": RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA},
	]
	var cases: Array[Dictionary] = []
	for f in cnst_factors:
		cases.append({
			"name": "src_rgb=%s" % f["name"],
			"src": BLEND_SRC,
			"cnst": BLEND_CONST,
			"src_c": f["op"],
			"dst_c": RenderingDevice.BLEND_FACTOR_ZERO,
			"op_c": RenderingDevice.BLEND_OP_ADD,
			"src_a": RenderingDevice.BLEND_FACTOR_ONE,
			"dst_a": RenderingDevice.BLEND_FACTOR_ZERO,
			"op_a": RenderingDevice.BLEND_OP_ADD,
		})
		cases.append({
			"name": "dst_rgb=%s" % f["name"],
			"src": BLEND_SRC,
			"cnst": BLEND_CONST,
			"src_c": RenderingDevice.BLEND_FACTOR_ZERO,
			"dst_c": f["op"],
			"op_c": RenderingDevice.BLEND_OP_ADD,
			"src_a": RenderingDevice.BLEND_FACTOR_ONE,
			"dst_a": RenderingDevice.BLEND_FACTOR_ZERO,
			"op_a": RenderingDevice.BLEND_OP_ADD,
		})
		cases.append({
			"name": "src_alpha=%s" % f["name"],
			"src": BLEND_SRC,
			"cnst": BLEND_CONST,
			"src_c": RenderingDevice.BLEND_FACTOR_ONE,
			"dst_c": RenderingDevice.BLEND_FACTOR_ZERO,
			"op_c": RenderingDevice.BLEND_OP_ADD,
			"src_a": f["op"],
			"dst_a": RenderingDevice.BLEND_FACTOR_ZERO,
			"op_a": RenderingDevice.BLEND_OP_ADD,
		})
		cases.append({
			"name": "dst_alpha=%s" % f["name"],
			"src": BLEND_SRC,
			"cnst": BLEND_CONST,
			"src_c": RenderingDevice.BLEND_FACTOR_ONE,
			"dst_c": RenderingDevice.BLEND_FACTOR_ZERO,
			"op_c": RenderingDevice.BLEND_OP_ADD,
			"src_a": RenderingDevice.BLEND_FACTOR_ZERO,
			"dst_a": f["op"],
			"op_a": RenderingDevice.BLEND_OP_ADD,
		})
	_run_blend_table(cases, BLEND_DST)


# 3b. blend_constant_dynamic
func _check_blend_constant_dynamic() -> void:
	var fmt_id := _pick_float_blend_format()
	if fmt_id == RenderingDevice.DATA_FORMAT_MAX:
		_current_skip = "neither R16G16B16A16_SFLOAT nor R32G32B32A32_SFLOAT is supported"
		return
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	const W := 7
	const H := 1
	var tex := _tex_2d(W, H, fmt_id, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var c1 := BLEND_CONST
	var c2 := Color(6.0 / 32.0, 18.0 / 32.0, 30.0 / 32.0, 10.0 / 32.0)

	# Static blend_constant differs from c1/c2 so ignoring DYNAMIC_STATE_BLEND_CONSTANTS fails.
	var bs_color := _make_blend_state(
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR,
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
		RenderingDevice.BLEND_OP_ADD,
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR,
		RenderingDevice.BLEND_FACTOR_ZERO,
		RenderingDevice.BLEND_OP_ADD,
		Color(0.0, 0.0, 0.0, 0.0)
	)
	var bs_alpha := _make_blend_state(
		RenderingDevice.BLEND_FACTOR_CONSTANT_ALPHA,
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
		RenderingDevice.BLEND_OP_ADD,
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
		RenderingDevice.BLEND_FACTOR_ZERO,
		RenderingDevice.BLEND_OP_ADD,
		Color(0.0, 0.0, 0.0, 0.0)
	)
	var dyn := RenderingDevice.DYNAMIC_STATE_BLEND_CONSTANTS
	var p_color := _make_pipeline(shader, fb_fmt, 1, null, null, null, bs_color, dyn)
	var p_alpha := _make_pipeline(shader, fb_fmt, 1, null, null, null, bs_alpha, dyn)

	var pc := _pack_solid_pc(BLEND_SRC)
	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([BLEND_DST]))

	# 0: constant colour, set before binding.
	_rd.draw_list_enable_scissor(dl, Rect2(0, 0, 1, 1))
	_rd.draw_list_set_blend_constants(dl, c1)
	_rd.draw_list_bind_render_pipeline(dl, p_color)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	# 1: switch colour -> alpha without setting the constant again.
	_rd.draw_list_enable_scissor(dl, Rect2(1, 0, 1, 1))
	_rd.draw_list_bind_render_pipeline(dl, p_alpha)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	# 2: switch alpha -> colour without setting the constant again.
	_rd.draw_list_enable_scissor(dl, Rect2(2, 0, 1, 1))
	_rd.draw_list_bind_render_pipeline(dl, p_color)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	# 3: constant colour, set after binding.
	_rd.draw_list_enable_scissor(dl, Rect2(3, 0, 1, 1))
	_rd.draw_list_set_blend_constants(dl, c2)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	# 4: constant alpha, set after binding.
	_rd.draw_list_enable_scissor(dl, Rect2(4, 0, 1, 1))
	_rd.draw_list_bind_render_pipeline(dl, p_alpha)
	_rd.draw_list_set_blend_constants(dl, c1)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	# 5: constant alpha, updated while the same pipeline stays bound.
	_rd.draw_list_enable_scissor(dl, Rect2(5, 0, 1, 1))
	_rd.draw_list_set_blend_constants(dl, c2)
	_rd.draw_list_set_push_constant(dl, pc, pc.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	# 6: constant alpha, set before any pipeline is bound in a new draw list.
	var dl2 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_DEFAULT_ALL)
	_rd.draw_list_enable_scissor(dl2, Rect2(6, 0, 1, 1))
	_rd.draw_list_set_blend_constants(dl2, c1)
	_rd.draw_list_bind_render_pipeline(dl2, p_alpha)
	_rd.draw_list_set_push_constant(dl2, pc, pc.size())
	_rd.draw_list_draw(dl2, false, 1, 3)
	_rd.draw_list_disable_scissor(dl2)
	_rd.draw_list_end()

	var exp_color_c1 := _eval_blend(
		BLEND_SRC, BLEND_DST, c1,
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR, RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, RenderingDevice.BLEND_OP_ADD,
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR, RenderingDevice.BLEND_FACTOR_ZERO, RenderingDevice.BLEND_OP_ADD
	)
	var exp_color_c2 := _eval_blend(
		BLEND_SRC, BLEND_DST, c2,
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR, RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR, RenderingDevice.BLEND_OP_ADD,
		RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR, RenderingDevice.BLEND_FACTOR_ZERO, RenderingDevice.BLEND_OP_ADD
	)
	var exp_alpha_c1 := _eval_blend(
		BLEND_SRC, BLEND_DST, c1,
		RenderingDevice.BLEND_FACTOR_CONSTANT_ALPHA, RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, RenderingDevice.BLEND_OP_ADD,
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, RenderingDevice.BLEND_FACTOR_ZERO, RenderingDevice.BLEND_OP_ADD
	)
	var exp_alpha_c2 := _eval_blend(
		BLEND_SRC, BLEND_DST, c2,
		RenderingDevice.BLEND_FACTOR_CONSTANT_ALPHA, RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, RenderingDevice.BLEND_OP_ADD,
		RenderingDevice.BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA, RenderingDevice.BLEND_FACTOR_ZERO, RenderingDevice.BLEND_OP_ADD
	)

	var expected: Array[Dictionary] = [
		{"name": "color_before_bind", "px": 0, "want": exp_color_c1},
		{"name": "switch_color_to_alpha", "px": 1, "want": exp_alpha_c1},
		{"name": "switch_alpha_to_color", "px": 2, "want": exp_color_c1},
		{"name": "color_after_bind", "px": 3, "want": exp_color_c2},
		{"name": "alpha_after_bind", "px": 4, "want": exp_alpha_c1},
		{"name": "alpha_updated_bound", "px": 5, "want": exp_alpha_c2},
		{"name": "alpha_before_bind", "px": 6, "want": exp_alpha_c1},
	]
	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		for c in expected:
			var got := _decode_float_pixel(actual, fmt_id, W, c["px"], 0)
			if not _color_matches(got, c["want"], 0.0):
				_record_case_error(c["name"], _fmt_color(got), _fmt_color(c["want"]))
	)


# 4. blend_per_target
func _check_blend_per_target() -> void:
	const W := 2
	const H := 2
	var fmt_id := _pick_float_blend_format()
	if fmt_id == RenderingDevice.DATA_FORMAT_MAX:
		_current_skip = "no supported float blend format"
		return
	var shader := _load_shader("res://mrt_blend.glsl")
	if not shader.is_valid():
		return

	# Three attachments: 8 + 8 + 8 = 24 bytes/pixel (within WebGPU's 32-byte default).
	var t0 := _tex_2d(W, H, fmt_id, COLOR_ATT)
	var t1 := _tex_2d(W, H, fmt_id, COLOR_ATT)
	var t2 := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R32G32_SINT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([t0, t1, t2]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var bs := RDPipelineColorBlendState.new()
	var att0 := RDPipelineColorBlendStateAttachment.new()
	att0.enable_blend = true
	att0.src_color_blend_factor = RenderingDevice.BLEND_FACTOR_SRC_ALPHA
	att0.dst_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
	att0.color_blend_op = RenderingDevice.BLEND_OP_ADD
	att0.src_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att0.dst_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att0.alpha_blend_op = RenderingDevice.BLEND_OP_ADD

	var att1 := RDPipelineColorBlendStateAttachment.new()
	att1.enable_blend = true
	att1.src_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att1.dst_color_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att1.color_blend_op = RenderingDevice.BLEND_OP_REVERSE_SUBTRACT
	att1.src_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ZERO
	att1.dst_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ZERO
	att1.alpha_blend_op = RenderingDevice.BLEND_OP_MAXIMUM

	var att2 := RDPipelineColorBlendStateAttachment.new()
	att2.enable_blend = false

	bs.attachments = [att0, att1, att2]
	var pipe := _make_pipeline(shader, fb_fmt, 3, null, null, null, bs)

	var clear0 := Color(0.25, 0.5, 0.125, 0.25)
	var clear1 := Color(0.5, 0.75, 0.25, 0.5)
	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL,
		PackedColorArray([clear0, clear1, Color(0, 0, 0, 0)])
	)
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	var pc0 := _pack_ivec4(0, 0, 0, 0)
	_rd.draw_list_set_push_constant(dl, pc0, pc0.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	var pc1 := _pack_ivec4(1, 0, 0, 0)
	_rd.draw_list_set_push_constant(dl, pc1, pc1.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	var s0_p0 := Color(0.75, 0.25, 0.5, 0.5)
	var s0_p1 := Color(0.25, 0.75, 0.125, 0.25)
	var exp0 := _eval_blend(
		s0_p0, clear0, Color.BLACK,
		att0.src_color_blend_factor, att0.dst_color_blend_factor, att0.color_blend_op,
		att0.src_alpha_blend_factor, att0.dst_alpha_blend_factor, att0.alpha_blend_op
	)
	exp0 = _eval_blend(
		s0_p1, exp0, Color.BLACK,
		att0.src_color_blend_factor, att0.dst_color_blend_factor, att0.color_blend_op,
		att0.src_alpha_blend_factor, att0.dst_alpha_blend_factor, att0.alpha_blend_op
	)

	var s1_p0 := Color(0.125, 0.625, 0.375, 0.75)
	var s1_p1 := Color(0.5, 0.25, 0.75, 0.25)
	var exp1 := _eval_blend(
		s1_p0, clear1, Color.BLACK,
		att1.src_color_blend_factor, att1.dst_color_blend_factor, att1.color_blend_op,
		att1.src_alpha_blend_factor, att1.dst_alpha_blend_factor, att1.alpha_blend_op
	)
	exp1 = _eval_blend(
		s1_p1, exp1, Color.BLACK,
		att1.src_color_blend_factor, att1.dst_color_blend_factor, att1.color_blend_op,
		att1.src_alpha_blend_factor, att1.dst_alpha_blend_factor, att1.alpha_blend_op
	)

	_queue_readback(t0, func(actual: PackedByteArray) -> void:
		var got := _decode_float_pixel(actual, fmt_id, W, 0, 0)
		if not _color_matches(got, exp0, 0.0):
			_record_case_error("target0_mix_add", _fmt_color(got), _fmt_color(exp0))
	)
	_queue_readback(t1, func(actual: PackedByteArray) -> void:
		var got := _decode_float_pixel(actual, fmt_id, W, 0, 0)
		if not _color_matches(got, exp1, 0.0):
			_record_case_error("target1_revsub_max", _fmt_color(got), _fmt_color(exp1))
	)
	_queue_readback(t2, func(actual: PackedByteArray) -> void:
		var gx := actual.decode_s32(0)
		var gy := actual.decode_s32(4)
		if gx != 77 or gy != -33:
			_record_case_error("target2_sint_noblend", "(%d, %d)" % [gx, gy], "(77, -33)")
	)


# 5. depth_compare
func _check_depth_compare() -> void:
	const W := 8
	const H := 6
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var col_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var dep_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([col_tex, dep_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var test_depths: Array[Dictionary] = [
		{"name": "lt", "z": 0.25},
		{"name": "eq", "z": 0.5},
		{"name": "gt", "z": 0.75},
	]
	var cases: Array[Dictionary] = []
	var test_pipes: Array[RID] = []
	for di in test_depths.size():
		for wi in 2:
			var write_on := wi == 1
			var row := di * 2 + wi
			for oi in COMPARE_OPS.size():
				var op_entry: Dictionary = COMPARE_OPS[oi]
				var ds := RDPipelineDepthStencilState.new()
				ds.enable_depth_test = true
				ds.enable_depth_write = write_on
				ds.depth_compare_operator = op_entry["op"]
				var bs := _make_write_mask_blend(true, false, false, true)
				test_pipes.append(_make_pipeline(shader, fb_fmt, 1, null, null, ds, bs))
				cases.append({
					"name": "%s_%s_w%d" % [op_entry["name"], test_depths[di]["name"], wi],
					"px": oi,
					"py": row,
					"op": op_entry["op"],
					"z": test_depths[di]["z"],
					"write": write_on,
				})

	# Probe pipeline: EQUAL depth test, writes only G channel to encode stored depth.
	var ds_probe := RDPipelineDepthStencilState.new()
	ds_probe.enable_depth_test = true
	ds_probe.enable_depth_write = false
	ds_probe.depth_compare_operator = RenderingDevice.COMPARE_OP_EQUAL
	var bs_probe := _make_write_mask_blend(false, true, false, false)
	var pipe_probe := _make_pipeline(shader, fb_fmt, 1, null, null, ds_probe, bs_probe)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_ALL,
		PackedColorArray([Color(0, 0, 0, 1)]), 0.5, 0
	)
	for i in cases.size():
		var c: Dictionary = cases[i]
		_rd.draw_list_enable_scissor(dl, Rect2(c["px"], c["py"], 1, 1))
		_rd.draw_list_bind_render_pipeline(dl, test_pipes[i])
		var pc := _pack_solid_pc(Color(200.0 / 255.0, 0.0, 0.0, 1.0), c["z"])
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)

	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_bind_render_pipeline(dl, pipe_probe)
	for probe in [
		{"z": 0.25, "g": 64.0 / 255.0},
		{"z": 0.5, "g": 128.0 / 255.0},
		{"z": 0.75, "g": 255.0 / 255.0},
	]:
		var pc := _pack_solid_pc(Color(0.0, probe["g"], 0.0, 1.0), probe["z"])
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_queue_readback(col_tex, func(actual: PackedByteArray) -> void:
		for c in cases:
			var passed := _eval_compare(c["op"], c["z"], 0.5)
			var stored_z: float = c["z"] if (passed and c["write"]) else 0.5
			var exp_r := 200 if passed else 0
			var exp_g := 64 if stored_z == 0.25 else (128 if stored_z == 0.5 else 255)
			var want := Vector4i(exp_r, exp_g, 0, 255)
			var got := _decode_rgba8_pixel(actual, W, c["px"], c["py"])
			if got != want:
				_record_case_error(c["name"], _fmt_rgba8(got), _fmt_rgba8(want))
	)


# 6. depth_clear_and_load
func _check_depth_clear_and_load() -> void:
	const W := 4
	const H := 2
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var col_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var dep_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([col_tex, dep_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var make_depth_pipe := func(op: RenderingDevice.CompareOperator, write_d: bool, wr: bool, wg: bool, wb: bool, wa: bool) -> RID:
		var ds := RDPipelineDepthStencilState.new()
		ds.enable_depth_test = true
		ds.enable_depth_write = write_d
		ds.depth_compare_operator = op
		return _make_pipeline(shader, fb_fmt, 1, null, null, ds, _make_write_mask_blend(wr, wg, wb, wa))

	var p_le_r: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_LESS_OR_EQUAL, false, true, false, false, false)
	var p_lt_g: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_LESS, false, false, true, false, false)
	var p_gt_b: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_GREATER, false, false, false, true, false)
	var p_ge_r: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_GREATER_OR_EQUAL, false, true, false, false, false)
	var p_gt_g: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_GREATER, false, false, true, false, false)
	var p_lt_b: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_LESS, false, false, false, true, false)
	var p_eq_r: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_EQUAL, false, true, false, false, false)
	var p_eq_g: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_EQUAL, false, false, true, false, false)
	var p_eq_b: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_EQUAL, false, false, false, true, false)
	var p_lt_a: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_LESS, false, false, false, false, true)
	var p_write_r: RID = make_depth_pipe.call(RenderingDevice.COMPARE_OP_ALWAYS, true, true, false, false, false)

	var draw_one := func(dl: int, pipe: RID, col: Color, z: float) -> void:
		_rd.draw_list_bind_render_pipeline(dl, pipe)
		var pc := _pack_solid_pc(col, z)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)

	# Pass 1: clear color (0,0,0,1) and depth to 0.0 -> check col 0.
	var dl1 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 1)]), 0.0, 0)
	_rd.draw_list_enable_scissor(dl1, Rect2(0, 0, 1, H))
	draw_one.call(dl1, p_le_r, Color(200.0 / 255.0, 0, 0, 1), 0.0)    # 0.0 <= 0.0: pass
	draw_one.call(dl1, p_lt_g, Color(0, 200.0 / 255.0, 0, 1), 0.0)    # 0.0 < 0.0: fail
	draw_one.call(dl1, p_gt_b, Color(0, 0, 200.0 / 255.0, 1), 0.125)  # 0.125 > 0.0: pass
	_rd.draw_list_end()

	# Pass 2: preserve color, clear depth to 1.0 -> check col 1.
	var dl2 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_DEPTH, PackedColorArray(), 1.0, 0)
	_rd.draw_list_enable_scissor(dl2, Rect2(1, 0, 1, H))
	draw_one.call(dl2, p_ge_r, Color(200.0 / 255.0, 0, 0, 1), 1.0)    # 1.0 >= 1.0: pass
	draw_one.call(dl2, p_gt_g, Color(0, 200.0 / 255.0, 0, 1), 1.0)    # 1.0 > 1.0: fail
	draw_one.call(dl2, p_lt_b, Color(0, 0, 200.0 / 255.0, 1), 0.875)  # 0.875 < 1.0: pass
	_rd.draw_list_end()

	# Pass 3: preserve color, clear depth to 0.5 -> check col 2, write depth into col 3.
	var dl3 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_DEPTH, PackedColorArray(), 0.5, 0)
	_rd.draw_list_enable_scissor(dl3, Rect2(2, 0, 1, H))
	draw_one.call(dl3, p_eq_r, Color(200.0 / 255.0, 0, 0, 1), 0.5)    # 0.5 == 0.5: pass
	draw_one.call(dl3, p_lt_g, Color(0, 200.0 / 255.0, 0, 1), 0.25)   # 0.25 < 0.5: pass
	draw_one.call(dl3, p_lt_b, Color(0, 0, 200.0 / 255.0, 1), 0.75)   # 0.75 < 0.5: fail
	_rd.draw_list_enable_scissor(dl3, Rect2(3, 0, 1, 1))
	draw_one.call(dl3, p_write_r, Color(100.0 / 255.0, 0, 0, 1), 0.25)
	_rd.draw_list_enable_scissor(dl3, Rect2(3, 1, 1, 1))
	draw_one.call(dl3, p_write_r, Color(100.0 / 255.0, 0, 0, 1), 0.75)
	_rd.draw_list_end()

	# Pass 4: load both color and depth from Pass 3 -> verify col 3 depth survived across draw lists.
	var dl4 := _rd.draw_list_begin(fb, RenderingDevice.DRAW_DEFAULT_ALL, PackedColorArray(), 1.0, 0)
	_rd.draw_list_enable_scissor(dl4, Rect2(3, 0, 1, H))
	draw_one.call(dl4, p_eq_g, Color(0, 200.0 / 255.0, 0, 1), 0.25)   # row 0 passes
	draw_one.call(dl4, p_eq_b, Color(0, 0, 200.0 / 255.0, 1), 0.75)   # row 1 passes
	draw_one.call(dl4, p_lt_a, Color(0, 0, 0, 128.0 / 255.0), 0.5)    # row 1 passes (0.5 < 0.75)
	_rd.draw_list_end()

	var expected_cases: Array[Dictionary] = [
		{"name": "clear_0.0", "px": 0, "py": 0, "want": Vector4i(200, 0, 200, 255)},
		{"name": "clear_1.0", "px": 1, "py": 0, "want": Vector4i(200, 0, 200, 255)},
		{"name": "clear_0.5", "px": 2, "py": 0, "want": Vector4i(200, 200, 0, 255)},
		{"name": "load_depth_0.25", "px": 3, "py": 0, "want": Vector4i(100, 200, 0, 255)},
		{"name": "load_depth_0.75", "px": 3, "py": 1, "want": Vector4i(100, 0, 200, 128)},
	]
	_queue_readback(col_tex, func(actual: PackedByteArray) -> void:
		for c in expected_cases:
			var got := _decode_rgba8_pixel(actual, W, c["px"], c["py"])
			if got != c["want"]:
				_record_case_error(c["name"], _fmt_rgba8(got), _fmt_rgba8(c["want"]))
	)


# 7. stencil_compare
func _check_stencil_compare() -> void:
	const W := 8
	const H := 3
	var ds_fmt := _pick_depth_stencil_format()
	if ds_fmt == RenderingDevice.DATA_FORMAT_MAX:
		_current_skip = "neither D32_SFLOAT_S8_UINT nor D24_UNORM_S8_UINT is supported"
		return
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var col_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var ds_tex := _tex_2d(W, H, ds_fmt, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([col_tex, ds_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	# Stored = 0xA6, mask = 0x0F -> stored & mask = 0x06.
	# Unmasked vs masked order flips for every reference so ignoring compare_mask fails.
	const STORED := 0xA6
	const MASK := 0x0F
	var refs: Array[Dictionary] = [
		{"name": "masked_lt", "ref": 0xF3}, # 0xF3 > 0xA6 unmasked, 0x03 < 0x06 masked
		{"name": "masked_eq", "ref": 0x56}, # 0x56 != 0xA6 unmasked, 0x06 == 0x06 masked
		{"name": "masked_gt", "ref": 0x1B}, # 0x1B < 0xA6 unmasked, 0x0B > 0x06 masked
	]

	var cases: Array[Dictionary] = []
	var pipes: Array[RID] = []
	for ri in refs.size():
		for oi in COMPARE_OPS.size():
			var op_entry: Dictionary = COMPARE_OPS[oi]
			var ref_val: int = refs[ri]["ref"]
			var ds := RDPipelineDepthStencilState.new()
			ds.enable_depth_test = false
			ds.enable_depth_write = false
			ds.enable_stencil = true
			ds.front_op_compare = op_entry["op"]
			ds.front_op_compare_mask = MASK
			ds.front_op_write_mask = 0
			ds.front_op_reference = ref_val
			ds.front_op_fail = RenderingDevice.STENCIL_OP_KEEP
			ds.front_op_pass = RenderingDevice.STENCIL_OP_KEEP
			ds.front_op_depth_fail = RenderingDevice.STENCIL_OP_KEEP
			ds.back_op_compare = op_entry["op"]
			ds.back_op_compare_mask = MASK
			ds.back_op_write_mask = 0
			ds.back_op_reference = ref_val
			ds.back_op_fail = RenderingDevice.STENCIL_OP_KEEP
			ds.back_op_pass = RenderingDevice.STENCIL_OP_KEEP
			ds.back_op_depth_fail = RenderingDevice.STENCIL_OP_KEEP
			pipes.append(_make_pipeline(shader, fb_fmt, 1, null, null, ds))
			cases.append({
				"name": "%s_%s" % [op_entry["name"], refs[ri]["name"]],
				"px": oi,
				"py": ri,
				"op": op_entry["op"],
				"ref": ref_val,
			})

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_ALL,
		PackedColorArray([Color(0, 0, 0, 1)]), 1.0, STORED
	)
	var pass_col := Color(200.0 / 255.0, 100.0 / 255.0, 50.0 / 255.0, 1.0)
	for i in cases.size():
		var c: Dictionary = cases[i]
		_rd.draw_list_enable_scissor(dl, Rect2(c["px"], c["py"], 1, 1))
		_rd.draw_list_bind_render_pipeline(dl, pipes[i])
		var pc := _pack_solid_pc(pass_col)
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	_queue_readback(col_tex, func(actual: PackedByteArray) -> void:
		for c in cases:
			var passed := _eval_compare(c["op"], float(c["ref"] & MASK), float(STORED & MASK))
			var want := Vector4i(200, 100, 50, 255) if passed else Vector4i(0, 0, 0, 255)
			var got := _decode_rgba8_pixel(actual, W, c["px"], c["py"])
			if got != want:
				_record_case_error(c["name"], _fmt_rgba8(got), _fmt_rgba8(want))
	)


# 8. stencil_ops
func _check_stencil_ops() -> void:
	const W := 8
	const H := 5
	var ds_fmt := _pick_depth_stencil_format()
	if ds_fmt == RenderingDevice.DATA_FORMAT_MAX:
		_current_skip = "neither D32_SFLOAT_S8_UINT nor D24_UNORM_S8_UINT is supported"
		return
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var col_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var ds_tex := _tex_2d(W, H, ds_fmt, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([col_tex, ds_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var cases: Array[Dictionary] = []
	# Rows 0..2: all 8 STENCIL_OP_* as pass, fail, depth_fail from init 0x5A, ref 0xC3, write_mask 0xFF.
	var paths: Array[Dictionary] = [
		{"name": "pass", "row": 0},
		{"name": "fail", "row": 1},
		{"name": "dfail", "row": 2},
	]
	for p in paths:
		for oi in STENCIL_OPS.size():
			var op_entry: Dictionary = STENCIL_OPS[oi]
			cases.append({
				"name": "%s_%s" % [p["name"], op_entry["name"]],
				"px": oi,
				"py": p["row"],
				"init": 0x5A,
				"ref": 0xC3,
				"wmask": 0xFF,
				"path": p["name"],
				"op": op_entry["op"],
			})

	# Row 3: saturation and wrap at range ends (0 and 255).
	var edge_cases: Array[Dictionary] = [
		{"name": "0_DEC_CLAMP", "init": 0x00, "op": RenderingDevice.STENCIL_OP_DECREMENT_AND_CLAMP},
		{"name": "0_DEC_WRAP", "init": 0x00, "op": RenderingDevice.STENCIL_OP_DECREMENT_AND_WRAP},
		{"name": "0_INC_CLAMP", "init": 0x00, "op": RenderingDevice.STENCIL_OP_INCREMENT_AND_CLAMP},
		{"name": "0_INC_WRAP", "init": 0x00, "op": RenderingDevice.STENCIL_OP_INCREMENT_AND_WRAP},
		{"name": "255_INC_CLAMP", "init": 0xFF, "op": RenderingDevice.STENCIL_OP_INCREMENT_AND_CLAMP},
		{"name": "255_INC_WRAP", "init": 0xFF, "op": RenderingDevice.STENCIL_OP_INCREMENT_AND_WRAP},
		{"name": "255_DEC_CLAMP", "init": 0xFF, "op": RenderingDevice.STENCIL_OP_DECREMENT_AND_CLAMP},
		{"name": "255_DEC_WRAP", "init": 0xFF, "op": RenderingDevice.STENCIL_OP_DECREMENT_AND_WRAP},
	]
	for ei in edge_cases.size():
		var ec: Dictionary = edge_cases[ei]
		cases.append({
			"name": ec["name"],
			"px": ei,
			"py": 3,
			"init": ec["init"],
			"ref": 0x77,
			"wmask": 0xFF,
			"path": "pass",
			"op": ec["op"],
		})

	# Row 4: all 8 ops with a non-0xFF write mask (0x3C) from init 0xA7, ref 0x5E.
	for oi in STENCIL_OPS.size():
		var op_entry: Dictionary = STENCIL_OPS[oi]
		cases.append({
			"name": "wmask3c_%s" % op_entry["name"],
			"px": oi,
			"py": 4,
			"init": 0xA7,
			"ref": 0x5E,
			"wmask": 0x3C,
			"path": "pass",
			"op": op_entry["op"],
		})

	var init_pipes := {}
	for c in cases:
		var iv: int = c["init"]
		if not init_pipes.has(iv):
			init_pipes[iv] = _make_stencil_set_pipeline(shader, fb_fmt, iv)

	var test_pipes: Array[RID] = []
	var no_color := _make_write_mask_blend(false, false, false, false)
	for c in cases:
		var ds := RDPipelineDepthStencilState.new()
		ds.enable_depth_test = true
		ds.enable_depth_write = false
		ds.enable_stencil = true
		var op: RenderingDevice.StencilOperation = c["op"]
		var decoy := RenderingDevice.STENCIL_OP_INVERT if op == RenderingDevice.STENCIL_OP_ZERO else RenderingDevice.STENCIL_OP_ZERO
		var op_pass := decoy
		var op_fail := decoy
		var op_dfail := decoy
		if c["path"] == "pass":
			ds.depth_compare_operator = RenderingDevice.COMPARE_OP_ALWAYS
			ds.front_op_compare = RenderingDevice.COMPARE_OP_ALWAYS
			op_pass = op
		elif c["path"] == "fail":
			ds.depth_compare_operator = RenderingDevice.COMPARE_OP_ALWAYS
			ds.front_op_compare = RenderingDevice.COMPARE_OP_NEVER
			op_fail = op
		else:
			ds.depth_compare_operator = RenderingDevice.COMPARE_OP_NEVER
			ds.front_op_compare = RenderingDevice.COMPARE_OP_ALWAYS
			op_dfail = op

		ds.front_op_compare_mask = 0xFF
		ds.front_op_write_mask = c["wmask"]
		ds.front_op_reference = c["ref"]
		ds.front_op_pass = op_pass
		ds.front_op_fail = op_fail
		ds.front_op_depth_fail = op_dfail

		ds.back_op_compare = ds.front_op_compare
		ds.back_op_compare_mask = 0xFF
		ds.back_op_write_mask = c["wmask"]
		ds.back_op_reference = c["ref"]
		ds.back_op_pass = op_pass
		ds.back_op_fail = op_fail
		ds.back_op_depth_fail = op_dfail
		test_pipes.append(_make_pipeline(shader, fb_fmt, 1, null, null, ds, no_color))

	var read_pipes := _make_stencil_read_pipelines(shader, fb_fmt)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_ALL,
		PackedColorArray([Color(0, 0, 0, 1)]), 0.5, 0
	)
	var dummy_pc := _pack_solid_pc(Color.BLACK)
	for i in cases.size():
		var c: Dictionary = cases[i]
		_rd.draw_list_enable_scissor(dl, Rect2(c["px"], c["py"], 1, 1))
		_rd.draw_list_bind_render_pipeline(dl, init_pipes[c["init"]])
		_rd.draw_list_set_push_constant(dl, dummy_pc, dummy_pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)

		_rd.draw_list_bind_render_pipeline(dl, test_pipes[i])
		_rd.draw_list_set_push_constant(dl, dummy_pc, dummy_pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)

	_emit_stencil_bit_reads(dl, read_pipes)
	_rd.draw_list_end()

	_queue_readback(col_tex, func(actual: PackedByteArray) -> void:
		for c in cases:
			var want_s := _eval_stencil_op(c["op"], c["init"], c["ref"], c["wmask"])
			var got_px := _decode_rgba8_pixel(actual, W, c["px"], c["py"])
			if got_px.x != want_s:
				_record_case_error(c["name"], "0x%02x (%d)" % [got_px.x, got_px.x], "0x%02x (%d)" % [want_s, want_s])
	)


# Helper for 9a & 9b: two-sided stencil cases (each case drawn with CW and CCW).
func _run_two_sided_stencil(cases: Array[Dictionary]) -> void:
	var ds_fmt := _pick_depth_stencil_format()
	if ds_fmt == RenderingDevice.DATA_FORMAT_MAX:
		_current_skip = "neither D32_SFLOAT_S8_UINT nor D24_UNORM_S8_UINT is supported"
		return
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var w := cases.size()
	const H := 2 # row 0 = CW draw, row 1 = CCW draw
	var col_tex := _tex_2d(w, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var ds_tex := _tex_2d(w, H, ds_fmt, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([col_tex, ds_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var init_pipes := {}
	var test_pipes: Array[RID] = []
	var no_color := _make_write_mask_blend(false, false, false, false)

	for c in cases:
		var iv: int = c["init"]
		if not init_pipes.has(iv):
			init_pipes[iv] = _make_stencil_set_pipeline(shader, fb_fmt, iv)

		var rast := RDPipelineRasterizationState.new()
		rast.cull_mode = c.get("cull_mode", RenderingDevice.POLYGON_CULL_DISABLED)
		rast.front_face = c["front_face"]

		var ds := RDPipelineDepthStencilState.new()
		ds.enable_depth_test = true
		ds.enable_depth_write = false
		ds.depth_compare_operator = c["depth_op"]
		ds.enable_stencil = true

		ds.front_op_compare = c["f_cmp"]
		ds.front_op_compare_mask = c["f_cmask"]
		ds.front_op_write_mask = c["f_wmask"]
		ds.front_op_reference = c["f_ref"]
		ds.front_op_pass = c["f_pass"]
		ds.front_op_fail = c["f_fail"]
		ds.front_op_depth_fail = c["f_dfail"]

		ds.back_op_compare = c["b_cmp"]
		ds.back_op_compare_mask = c["b_cmask"]
		ds.back_op_write_mask = c["b_wmask"]
		ds.back_op_reference = c["b_ref"]
		ds.back_op_pass = c["b_pass"]
		ds.back_op_fail = c["b_fail"]
		ds.back_op_depth_fail = c["b_dfail"]

		test_pipes.append(_make_pipeline(shader, fb_fmt, 1, rast, null, ds, no_color))

	var read_pipes := _make_stencil_read_pipelines(shader, fb_fmt)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_ALL,
		PackedColorArray([Color(0, 0, 0, 1)]), 0.5, 0
	)
	for i in cases.size():
		var c: Dictionary = cases[i]
		for winding in 2:
			_rd.draw_list_enable_scissor(dl, Rect2(i, winding, 1, 1))
			_rd.draw_list_bind_render_pipeline(dl, init_pipes[c["init"]])
			var pc_init := _pack_solid_pc(Color.BLACK, 0.5, 0)
			_rd.draw_list_set_push_constant(dl, pc_init, pc_init.size())
			_rd.draw_list_draw(dl, false, 1, 3)

			_rd.draw_list_bind_render_pipeline(dl, test_pipes[i])
			var pc_draw := _pack_solid_pc(Color.BLACK, 0.5, winding)
			_rd.draw_list_set_push_constant(dl, pc_draw, pc_draw.size())
			_rd.draw_list_draw(dl, false, 1, 3)

	_emit_stencil_bit_reads(dl, read_pipes)
	_rd.draw_list_end()

	_queue_readback(col_tex, func(actual: PackedByteArray) -> void:
		for i in cases.size():
			var c: Dictionary = cases[i]
			for winding in 2:
				var is_front: bool = (winding == 0) if (c["front_face"] == RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE) else (winding == 1)
				var cull_mode: RenderingDevice.PolygonCullMode = c.get("cull_mode", RenderingDevice.POLYGON_CULL_DISABLED)
				var culled: bool = (
					(cull_mode == RenderingDevice.POLYGON_CULL_FRONT and is_front)
					or (cull_mode == RenderingDevice.POLYGON_CULL_BACK and not is_front)
				)
				var want_s: int = c["init"]
				if not culled:
					var cmp_op: RenderingDevice.CompareOperator = c["f_cmp"] if is_front else c["b_cmp"]
					var cmask: int = c["f_cmask"] if is_front else c["b_cmask"]
					var wmask: int = c["f_wmask"] if is_front else c["b_wmask"]
					var ref_v: int = c["f_ref"] if is_front else c["b_ref"]
					var s_pass := _eval_compare(cmp_op, float(ref_v & cmask), float(c["init"] & cmask))
					var d_pass := _eval_compare(c["depth_op"], 0.5, 0.5)
					var chosen_op: RenderingDevice.StencilOperation
					if not s_pass:
						chosen_op = c["f_fail"] if is_front else c["b_fail"]
					elif not d_pass:
						chosen_op = c["f_dfail"] if is_front else c["b_dfail"]
					else:
						chosen_op = c["f_pass"] if is_front else c["b_pass"]
					want_s = _eval_stencil_op(chosen_op, c["init"], ref_v, wmask)
				var got_px := _decode_rgba8_pixel(actual, w, i, winding)
				var wlabel := "CW" if winding == 0 else "CCW"
				if got_px.x != want_s:
					_record_case_error("%s_%s" % [c["name"], wlabel], "0x%02x (%d)" % [got_px.x, got_px.x], "0x%02x (%d)" % [want_s, want_s])
	)


# 9a. stencil_two_sided (equal front/back reference and masks, different ops)
func _check_stencil_two_sided() -> void:
	var cases: Array[Dictionary] = [
		{
			"name": "pass_ops",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0x10,
			"f_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "f_cmask": 0xFF, "f_wmask": 0xFF, "f_ref": 0x55,
			"f_pass": RenderingDevice.STENCIL_OP_INCREMENT_AND_CLAMP, "f_fail": RenderingDevice.STENCIL_OP_ZERO, "f_dfail": RenderingDevice.STENCIL_OP_ZERO,
			"b_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "b_cmask": 0xFF, "b_wmask": 0xFF, "b_ref": 0x55,
			"b_pass": RenderingDevice.STENCIL_OP_REPLACE, "b_fail": RenderingDevice.STENCIL_OP_ZERO, "b_dfail": RenderingDevice.STENCIL_OP_ZERO,
		},
		{
			"name": "compare_ops",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0x40,
			"f_cmp": RenderingDevice.COMPARE_OP_LESS, "f_cmask": 0xFF, "f_wmask": 0xFF, "f_ref": 0x50,
			"f_pass": RenderingDevice.STENCIL_OP_REPLACE, "f_fail": RenderingDevice.STENCIL_OP_ZERO, "f_dfail": RenderingDevice.STENCIL_OP_KEEP,
			"b_cmp": RenderingDevice.COMPARE_OP_GREATER, "b_cmask": 0xFF, "b_wmask": 0xFF, "b_ref": 0x50,
			"b_pass": RenderingDevice.STENCIL_OP_INVERT, "b_fail": RenderingDevice.STENCIL_OP_ZERO, "b_dfail": RenderingDevice.STENCIL_OP_KEEP,
		},
		{
			"name": "depth_fail_ops",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_NEVER,
			"init": 0x20,
			"f_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "f_cmask": 0xFF, "f_wmask": 0xFF, "f_ref": 0x77,
			"f_pass": RenderingDevice.STENCIL_OP_ZERO, "f_fail": RenderingDevice.STENCIL_OP_ZERO, "f_dfail": RenderingDevice.STENCIL_OP_INCREMENT_AND_CLAMP,
			"b_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "b_cmask": 0xFF, "b_wmask": 0xFF, "b_ref": 0x77,
			"b_pass": RenderingDevice.STENCIL_OP_ZERO, "b_fail": RenderingDevice.STENCIL_OP_ZERO, "b_dfail": RenderingDevice.STENCIL_OP_DECREMENT_AND_CLAMP,
		},
		{
			"name": "ccw_front_face",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_COUNTER_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0x30,
			"f_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "f_cmask": 0xFF, "f_wmask": 0xFF, "f_ref": 0x99,
			"f_pass": RenderingDevice.STENCIL_OP_REPLACE, "f_fail": RenderingDevice.STENCIL_OP_KEEP, "f_dfail": RenderingDevice.STENCIL_OP_KEEP,
			"b_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "b_cmask": 0xFF, "b_wmask": 0xFF, "b_ref": 0x99,
			"b_pass": RenderingDevice.STENCIL_OP_INVERT, "b_fail": RenderingDevice.STENCIL_OP_KEEP, "b_dfail": RenderingDevice.STENCIL_OP_KEEP,
		},
	]
	_run_two_sided_stencil(cases)


# 9b. stencil_two_sided_masks (different front/back references and masks)
func _check_stencil_two_sided_masks() -> void:
	if OS.has_feature("web"):
		_current_skip = "WebGPU shares one stencil reference and mask pair across both faces"
		return
	var cases: Array[Dictionary] = [
		{
			"name": "diff_reference",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0x00,
			"f_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "f_cmask": 0xFF, "f_wmask": 0xFF, "f_ref": 0xAA,
			"f_pass": RenderingDevice.STENCIL_OP_REPLACE, "f_fail": RenderingDevice.STENCIL_OP_KEEP, "f_dfail": RenderingDevice.STENCIL_OP_KEEP,
			"b_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "b_cmask": 0xFF, "b_wmask": 0xFF, "b_ref": 0x55,
			"b_pass": RenderingDevice.STENCIL_OP_REPLACE, "b_fail": RenderingDevice.STENCIL_OP_KEEP, "b_dfail": RenderingDevice.STENCIL_OP_KEEP,
		},
		{
			"name": "diff_compare_mask",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0xA6,
			"f_cmp": RenderingDevice.COMPARE_OP_EQUAL, "f_cmask": 0x0F, "f_wmask": 0xFF, "f_ref": 0x56,
			"f_pass": RenderingDevice.STENCIL_OP_REPLACE, "f_fail": RenderingDevice.STENCIL_OP_ZERO, "f_dfail": RenderingDevice.STENCIL_OP_KEEP,
			"b_cmp": RenderingDevice.COMPARE_OP_EQUAL, "b_cmask": 0xF0, "b_wmask": 0xFF, "b_ref": 0x56,
			"b_pass": RenderingDevice.STENCIL_OP_REPLACE, "b_fail": RenderingDevice.STENCIL_OP_ZERO, "b_dfail": RenderingDevice.STENCIL_OP_KEEP,
		},
		{
			"name": "diff_write_mask",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0x00,
			"f_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "f_cmask": 0xFF, "f_wmask": 0x0F, "f_ref": 0xFF,
			"f_pass": RenderingDevice.STENCIL_OP_REPLACE, "f_fail": RenderingDevice.STENCIL_OP_KEEP, "f_dfail": RenderingDevice.STENCIL_OP_KEEP,
			"b_cmp": RenderingDevice.COMPARE_OP_ALWAYS, "b_cmask": 0xFF, "b_wmask": 0xF0, "b_ref": 0xFF,
			"b_pass": RenderingDevice.STENCIL_OP_REPLACE, "b_fail": RenderingDevice.STENCIL_OP_KEEP, "b_dfail": RenderingDevice.STENCIL_OP_KEEP,
		},
	]
	_run_two_sided_stencil(cases)


# 9c. stencil_culled_front (different front/back state with one face culled)
func _check_stencil_culled_front() -> void:
	var base_cases: Array[Dictionary] = [
		{
			"name": "masks_and_ref",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0xA6,
			"f_cmp": RenderingDevice.COMPARE_OP_EQUAL, "f_cmask": 0x0F, "f_wmask": 0x3C, "f_ref": 0x56,
			"f_pass": RenderingDevice.STENCIL_OP_REPLACE, "f_fail": RenderingDevice.STENCIL_OP_INVERT, "f_dfail": RenderingDevice.STENCIL_OP_KEEP,
			"b_cmp": RenderingDevice.COMPARE_OP_GREATER, "b_cmask": 0xF0, "b_wmask": 0x0F, "b_ref": 0xC3,
			"b_pass": RenderingDevice.STENCIL_OP_REPLACE, "b_fail": RenderingDevice.STENCIL_OP_ZERO, "b_dfail": RenderingDevice.STENCIL_OP_KEEP,
		},
		{
			"name": "ops_and_masks",
			"front_face": RenderingDevice.POLYGON_FRONT_FACE_CLOCKWISE,
			"depth_op": RenderingDevice.COMPARE_OP_ALWAYS,
			"init": 0x5A,
			"f_cmp": RenderingDevice.COMPARE_OP_EQUAL, "f_cmask": 0x0F, "f_wmask": 0xF0, "f_ref": 0x8A,
			"f_pass": RenderingDevice.STENCIL_OP_INVERT, "f_fail": RenderingDevice.STENCIL_OP_ZERO, "f_dfail": RenderingDevice.STENCIL_OP_KEEP,
			"b_cmp": RenderingDevice.COMPARE_OP_LESS, "b_cmask": 0xF0, "b_wmask": 0x0F, "b_ref": 0x3E,
			"b_pass": RenderingDevice.STENCIL_OP_INCREMENT_AND_CLAMP, "b_fail": RenderingDevice.STENCIL_OP_ZERO, "b_dfail": RenderingDevice.STENCIL_OP_KEEP,
		},
	]
	var cases: Array[Dictionary] = []
	for bc in base_cases:
		var cf := bc.duplicate()
		cf["name"] = "cull_front_" + bc["name"]
		cf["cull_mode"] = RenderingDevice.POLYGON_CULL_FRONT
		cases.append(cf)
		var cb := bc.duplicate()
		cb["name"] = "cull_back_" + bc["name"]
		cb["cull_mode"] = RenderingDevice.POLYGON_CULL_BACK
		cases.append(cb)
	_run_two_sided_stencil(cases)


# 10. depth_bias
func _check_depth_bias() -> void:
	const W := 10
	const H := 2
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var col_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var dep_tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([col_tex, dep_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	# Write unbiased reference depth first.
	var ds_base := RDPipelineDepthStencilState.new()
	ds_base.enable_depth_test = true
	ds_base.enable_depth_write = true
	ds_base.depth_compare_operator = RenderingDevice.COMPARE_OP_ALWAYS
	var pipe_base := _make_pipeline(shader, fb_fmt, 1, null, null, ds_base, _make_write_mask_blend(false, false, false, false))

	var cases: Array[Dictionary] = [
		{"name": "const_pos", "tx": 0, "slope_z": 0.0, "c_bias": 100.0, "s_bias": 0.0, "want": Vector4i(200, 0, 0, 255)},
		{"name": "const_neg", "tx": 2, "slope_z": 0.0, "c_bias": -100.0, "s_bias": 0.0, "want": Vector4i(0, 200, 0, 255)},
		{"name": "slope_on_flat", "tx": 4, "slope_z": 0.0, "c_bias": 0.0, "s_bias": 4.0, "want": Vector4i(0, 0, 200, 255)},
		{"name": "slope_pos", "tx": 6, "slope_z": 0.125, "c_bias": 0.0, "s_bias": 2.0, "want": Vector4i(200, 0, 0, 255)},
		{"name": "slope_neg", "tx": 8, "slope_z": 0.125, "c_bias": 0.0, "s_bias": -2.0, "want": Vector4i(0, 200, 0, 255)},
	]

	var case_pipes: Array[Dictionary] = []
	for c in cases:
		var rast := RDPipelineRasterizationState.new()
		rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
		rast.depth_bias_enabled = true
		rast.depth_bias_constant_factor = c["c_bias"]
		rast.depth_bias_slope_factor = c["s_bias"]
		rast.depth_bias_clamp = 0.0

		var mk := func(op: RenderingDevice.CompareOperator, wr: bool, wg: bool, wb: bool) -> RID:
			var ds := RDPipelineDepthStencilState.new()
			ds.enable_depth_test = true
			ds.enable_depth_write = false
			ds.depth_compare_operator = op
			return _make_pipeline(shader, fb_fmt, 1, rast, null, ds, _make_write_mask_blend(wr, wg, wb, false))

		case_pipes.append({
			"gt": mk.call(RenderingDevice.COMPARE_OP_GREATER, true, false, false),
			"lt": mk.call(RenderingDevice.COMPARE_OP_LESS, false, true, false),
			"eq": mk.call(RenderingDevice.COMPARE_OP_EQUAL, false, false, true),
		})

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_ALL,
		PackedColorArray([Color(0, 0, 0, 1)]), 1.0, 0
	)
	for i in cases.size():
		var c: Dictionary = cases[i]
		var cp: Dictionary = case_pipes[i]
		_rd.draw_list_enable_scissor(dl, Rect2(c["tx"], 0, 2, H))

		# 1. Store exact unbiased triangle depth.
		_rd.draw_list_bind_render_pipeline(dl, pipe_base)
		var pc_base := _pack_solid_pc(Color.BLACK, 0.5, 0, c["slope_z"])
		_rd.draw_list_set_push_constant(dl, pc_base, pc_base.size())
		_rd.draw_list_draw(dl, false, 1, 3)

		# 2. Re-draw identical triangle with bias and classify farther (R), nearer (G), equal (B).
		_rd.draw_list_bind_render_pipeline(dl, cp["gt"])
		var pc_gt := _pack_solid_pc(Color(200.0 / 255.0, 0, 0, 1), 0.5, 0, c["slope_z"])
		_rd.draw_list_set_push_constant(dl, pc_gt, pc_gt.size())
		_rd.draw_list_draw(dl, false, 1, 3)

		_rd.draw_list_bind_render_pipeline(dl, cp["lt"])
		var pc_lt := _pack_solid_pc(Color(0, 200.0 / 255.0, 0, 1), 0.5, 0, c["slope_z"])
		_rd.draw_list_set_push_constant(dl, pc_lt, pc_lt.size())
		_rd.draw_list_draw(dl, false, 1, 3)

		_rd.draw_list_bind_render_pipeline(dl, cp["eq"])
		var pc_eq := _pack_solid_pc(Color(0, 0, 200.0 / 255.0, 1), 0.5, 0, c["slope_z"])
		_rd.draw_list_set_push_constant(dl, pc_eq, pc_eq.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	_queue_readback(col_tex, func(actual: PackedByteArray) -> void:
		for c in cases:
			var got := _decode_rgba8_pixel(actual, W, c["tx"], 0)
			if got != c["want"]:
				_record_case_error(c["name"], _fmt_rgba8(got), _fmt_rgba8(c["want"]))
	)


# 11. multisample
func _check_multisample() -> void:
	const W := 4
	const H := 4
	var shader := _load_shader("res://msaa_edge.glsl")
	if not shader.is_valid():
		return

	var ms_state := RDPipelineMultisampleState.new()
	ms_state.sample_count = RenderingDevice.TEXTURE_SAMPLES_4

	var draw_col := Color(240.0 / 255.0, 80.0 / 255.0, 40.0 / 255.0, 1.0)
	var pc := _pack_vec4(draw_col)

	# Path A: resolve via framebuffer resolve attachment.
	var msaa_a := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_4)
	var res_a := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_1, true)
	var fb_a := _keep(_rd.framebuffer_create([msaa_a, res_a]))
	var pipe_a := _make_pipeline(shader, _rd.framebuffer_get_format(fb_a), 1, null, ms_state)

	var dl_a := _rd.draw_list_begin(
		fb_a,
		RenderingDevice.DRAW_CLEAR_COLOR_0 | RenderingDevice.DRAW_IGNORE_COLOR_1,
		PackedColorArray([Color(0, 0, 0, 1)])
	)
	_rd.draw_list_bind_render_pipeline(dl_a, pipe_a)
	_rd.draw_list_set_push_constant(dl_a, pc, pc.size())
	_rd.draw_list_draw(dl_a, false, 1, 3)
	_rd.draw_list_end()

	# Path B: resolve via texture_resolve_multisample.
	var msaa_b := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_4)
	var res_b := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_RESOLVE_DST, RenderingDevice.TEXTURE_SAMPLES_1, false)
	var fb_b := _keep(_rd.framebuffer_create([msaa_b]))
	var pipe_b := _make_pipeline(shader, _rd.framebuffer_get_format(fb_b), 1, null, ms_state)

	var dl_b := _rd.draw_list_begin(fb_b, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 1)]))
	_rd.draw_list_bind_render_pipeline(dl_b, pipe_b)
	_rd.draw_list_set_push_constant(dl_b, pc, pc.size())
	_rd.draw_list_draw(dl_b, false, 1, 3)
	_rd.draw_list_end()
	var res_err := _rd.texture_resolve_multisample(msaa_b, res_b)
	if res_err != OK:
		_record_case_error("resolve_call", "error %d" % res_err, "OK")

	var verify_msaa := func(actual: PackedByteArray, tag: String) -> void:
		var inside := _decode_rgba8_pixel(actual, W, 0, 1)
		var edge := _decode_rgba8_pixel(actual, W, 1, 1)
		var outside := _decode_rgba8_pixel(actual, W, 2, 1)
		var exp_in := Vector4i(240, 80, 40, 255)
		var exp_out := Vector4i(0, 0, 0, 255)
		if inside != exp_in:
			_record_case_error("%s_inside" % tag, _fmt_rgba8(inside), _fmt_rgba8(exp_in))
		if outside != exp_out:
			_record_case_error("%s_outside" % tag, _fmt_rgba8(outside), _fmt_rgba8(exp_out))
		if not (edge.x > 0 and edge.x < 240 and edge.y > 0 and edge.y < 80 and edge.z > 0 and edge.z < 40 and edge.w == 255):
			_record_case_error("%s_edge" % tag, _fmt_rgba8(edge), "strictly between (0,0,0,255) and (240,80,40,255)")

	_queue_readback(res_a, verify_msaa.bind("fb_resolve"))
	_queue_readback(res_b, verify_msaa.bind("cmd_resolve"))


# 12. sample_mask
func _check_sample_mask() -> void:
	const W := 4
	const H := 1
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var msaa := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_4)
	var res := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_1, true)
	var fb := _keep(_rd.framebuffer_create([msaa, res]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var cases: Array[Dictionary] = [
		{"name": "mask_0b0011", "mask": 0b0011, "want": Vector4i(100, 60, 40, 255)},
		{"name": "mask_0b1100", "mask": 0b1100, "want": Vector4i(100, 60, 40, 255)},
		{"name": "mask_0b0001", "mask": 0b0001, "want": Vector4i(50, 30, 20, 255)},
		{"name": "mask_0", "mask": 0, "want": Vector4i(0, 0, 0, 255)},
	]
	var pipes: Array[RID] = []
	for c in cases:
		var ms := RDPipelineMultisampleState.new()
		ms.sample_count = RenderingDevice.TEXTURE_SAMPLES_4
		# RenderingDevice validates sample_masks.size() == sample count; element 0 holds the 32-bit mask.
		var masks: Array[int] = [c["mask"], 0, 0, 0]
		ms.sample_masks = masks
		pipes.append(_make_pipeline(shader, fb_fmt, 1, null, ms))

	var dl := _rd.draw_list_begin(
		fb,
		RenderingDevice.DRAW_CLEAR_COLOR_0 | RenderingDevice.DRAW_IGNORE_COLOR_1,
		PackedColorArray([Color(0, 0, 0, 1)])
	)
	var pc := _pack_solid_pc(Color(200.0 / 255.0, 120.0 / 255.0, 80.0 / 255.0, 1.0))
	for i in cases.size():
		_rd.draw_list_enable_scissor(dl, Rect2(i, 0, 1, 1))
		_rd.draw_list_bind_render_pipeline(dl, pipes[i])
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	_queue_readback(res, func(actual: PackedByteArray) -> void:
		for i in cases.size():
			var c: Dictionary = cases[i]
			var got := _decode_rgba8_pixel(actual, W, i, 0)
			if got != c["want"]:
				_record_case_error(c["name"], _fmt_rgba8(got), _fmt_rgba8(c["want"]))
	)


# 13. alpha_to_coverage
func _check_alpha_to_coverage() -> void:
	const W := 4
	const H := 1
	var shader := _load_shader("res://solid.glsl")
	if not shader.is_valid():
		return

	var msaa := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_4)
	var res := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_1, true)
	var fb := _keep(_rd.framebuffer_create([msaa, res]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var ms := RDPipelineMultisampleState.new()
	ms.sample_count = RenderingDevice.TEXTURE_SAMPLES_4
	ms.enable_alpha_to_coverage = true
	var pipe := _make_pipeline(shader, fb_fmt, 1, null, ms)

	var dl := _rd.draw_list_begin(
		fb,
		RenderingDevice.DRAW_CLEAR_COLOR_0 | RenderingDevice.DRAW_IGNORE_COLOR_1,
		PackedColorArray([Color(0, 0, 0, 1)])
	)
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	var alphas := [0.0, 1.0, 0.5]
	for i in alphas.size():
		_rd.draw_list_enable_scissor(dl, Rect2(i, 0, 1, 1))
		var pc := _pack_solid_pc(Color(240.0 / 255.0, 160.0 / 255.0, 80.0 / 255.0, alphas[i]))
		_rd.draw_list_set_push_constant(dl, pc, pc.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	_queue_readback(res, func(actual: PackedByteArray) -> void:
		var p0 := _decode_rgba8_pixel(actual, W, 0, 0)
		var p1 := _decode_rgba8_pixel(actual, W, 1, 0)
		var p2 := _decode_rgba8_pixel(actual, W, 2, 0)
		if p0 != Vector4i(0, 0, 0, 255):
			_record_case_error("alpha_0", _fmt_rgba8(p0), "(0, 0, 0, 255)")
		if p1 != Vector4i(240, 160, 80, 255):
			_record_case_error("alpha_1", _fmt_rgba8(p1), "(240, 160, 80, 255)")
		if not (p2.x > 0 and p2.x < 240 and p2.y > 0 and p2.y < 160 and p2.z > 0 and p2.z < 80):
			_record_case_error("alpha_0.5", _fmt_rgba8(p2), "RGB strictly between (0,0,0) and (240,160,80)")
	)


# 14. sample_shading_and_id
func _check_sample_shading_and_id() -> void:
	const W := 3
	const H := 1
	var shader := _load_shader("res://sample_id.glsl")
	if not shader.is_valid():
		return

	var msaa := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_4)
	var res := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT, RenderingDevice.TEXTURE_SAMPLES_1, true)
	var fb := _keep(_rd.framebuffer_create([msaa, res]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	# Shader outputs per gl_SampleID s in 0..3:
	# s=0: (40, 200, 0), s=1: (80, 0, 20), s=2: (120, 0, 80), s=3: (160, 200, 180).
	var cases: Array[Dictionary] = [
		{"name": "all_samples", "mask": 0b1111, "want": Vector4i(100, 100, 70, 255)},
		{"name": "samples_0_2", "mask": 0b0101, "want": Vector4i(40, 50, 20, 255)},
		{"name": "samples_1_3", "mask": 0b1010, "want": Vector4i(60, 50, 50, 255)},
	]
	var pipes: Array[RID] = []
	for c in cases:
		var ms := RDPipelineMultisampleState.new()
		ms.sample_count = RenderingDevice.TEXTURE_SAMPLES_4
		ms.enable_sample_shading = true
		ms.min_sample_shading = 1.0
		var masks: Array[int] = [c["mask"], 0, 0, 0]
		ms.sample_masks = masks
		pipes.append(_make_pipeline(shader, fb_fmt, 1, null, ms))

	var dl := _rd.draw_list_begin(
		fb,
		RenderingDevice.DRAW_CLEAR_COLOR_0 | RenderingDevice.DRAW_IGNORE_COLOR_1,
		PackedColorArray([Color(0, 0, 0, 1)])
	)
	for i in cases.size():
		_rd.draw_list_enable_scissor(dl, Rect2(i, 0, 1, 1))
		_rd.draw_list_bind_render_pipeline(dl, pipes[i])
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	_queue_readback(res, func(actual: PackedByteArray) -> void:
		for i in cases.size():
			var c: Dictionary = cases[i]
			var got := _decode_rgba8_pixel(actual, W, i, 0)
			if got != c["want"]:
				_record_case_error(c["name"], _fmt_rgba8(got), _fmt_rgba8(c["want"]))
	)


# 15. logic_ops
func _check_logic_ops() -> void:
	if OS.has_feature("web"):
		_current_skip = "WebGPU has no logic ops"
		return
	const W := 16
	const H := 1
	var shader := _load_shader("res://logic_op.glsl")
	if not shader.is_valid():
		return

	var tex := _tex_2d(W, H, RenderingDevice.DATA_FORMAT_R8G8B8A8_UINT, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var pipe_init := _make_pipeline(shader, fb_fmt, 1)
	var op_pipes: Array[RID] = []
	for entry in LOGIC_OPS:
		var bs := RDPipelineColorBlendState.new()
		bs.enable_logic_op = true
		bs.logic_op = entry["op"]
		bs.attachments.append(RDPipelineColorBlendStateAttachment.new())
		op_pipes.append(_make_pipeline(shader, fb_fmt, 1, null, null, null, bs))

	# s = 0xCC (11001100), d = 0xAA (10101010) -> all 16 logic ops produce 16 distinct bytes.
	const SRC_BYTE := 0xCC
	const DST_BYTE := 0xAA
	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0, 0, 0, 0)]))
	_rd.draw_list_bind_render_pipeline(dl, pipe_init)
	var pc_dst := _pack_uvec4(DST_BYTE, DST_BYTE, DST_BYTE, DST_BYTE)
	_rd.draw_list_set_push_constant(dl, pc_dst, pc_dst.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	var pc_src := _pack_uvec4(SRC_BYTE, SRC_BYTE, SRC_BYTE, SRC_BYTE)
	for i in LOGIC_OPS.size():
		_rd.draw_list_enable_scissor(dl, Rect2(i, 0, 1, 1))
		_rd.draw_list_bind_render_pipeline(dl, op_pipes[i])
		_rd.draw_list_set_push_constant(dl, pc_src, pc_src.size())
		_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_disable_scissor(dl)
	_rd.draw_list_end()

	_queue_readback(tex, func(actual: PackedByteArray) -> void:
		for i in LOGIC_OPS.size():
			var entry: Dictionary = LOGIC_OPS[i]
			var exp_b := _eval_logic_op(entry["op"], SRC_BYTE, DST_BYTE)
			var want := Vector4i(exp_b, exp_b, exp_b, exp_b)
			var got := _decode_rgba8_pixel(actual, W, i, 0)
			if got != want:
				_record_case_error(entry["name"], _fmt_rgba8(got), _fmt_rgba8(want))
	)
