extends Node
## RenderingDevice GLSL shader language feature checks.
## Runs small compute shaders with buffer-backed inputs and verifies every
## output value against the GLSL 4.50 specification.

const SAMPLE_UPLOAD := (
	RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const REL_TOL := 1e-5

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
		print("Shader language check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "integer_ops", "fn": _check_integer_ops},
		{"name": "bit_functions", "fn": _check_bit_functions},
		{"name": "packing", "fn": _check_packing},
		{"name": "float_functions", "fn": _check_float_functions},
		{"name": "std430_layout", "fn": _check_std430_layout},
		{"name": "std140_layout", "fn": _check_std140_layout},
		{"name": "push_constants", "fn": _check_push_constants},
		{"name": "specialization_constants", "fn": _check_specialization_constants},
		{"name": "matrix_ops", "fn": _check_matrix_ops},
		{"name": "shared_and_atomics", "fn": _check_shared_and_atomics},
		{"name": "workgroup_barrier", "fn": _check_workgroup_barrier},
		{"name": "builtins", "fn": _check_builtins},
		{"name": "control_flow", "fn": _check_control_flow},
		{"name": "vectors", "fn": _check_vectors},
		{"name": "texture_functions", "fn": _check_texture_functions},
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
		print("Shader language check: passed")
	else:
		print("Shader language check: FAILED (%s)" % ", ".join(_failed_checks))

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
	return _keep(_rd.shader_create_from_spirv(file.get_spirv()))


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


func _nearest_sampler() -> RID:
	var state := RDSamplerState.new()
	state.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.min_lod = 0.0
	state.max_lod = 16.0
	return _keep(_rd.sampler_create(state))


func _zero_bytes(n: int) -> PackedByteArray:
	var b := PackedByteArray()
	b.resize(n)
	b.fill(0)
	return b


func _spec(elem_name: String, kind: String, target_val: Variant) -> Dictionary:
	return {"name": elem_name, "kind": kind, "val": target_val}


func _add_u32(specs: Array[Dictionary], elem_name: String, target_val: int) -> void:
	specs.append(_spec(elem_name, "u32", target_val & 0xFFFFFFFF))


func _add_s32(specs: Array[Dictionary], elem_name: String, target_val: int) -> void:
	specs.append(_spec(elem_name, "s32", _to_s32(target_val)))


func _add_f32(specs: Array[Dictionary], elem_name: String, target_val: float, rel: bool = false) -> void:
	specs.append(_spec(elem_name, "f32_rel" if rel else "f32_exact", target_val))


func _to_s32(v: int) -> int:
	var u := v & 0xFFFFFFFF
	return u - 0x100000000 if u >= 0x80000000 else u


func _pack_specs_bytes(specs: Array[Dictionary]) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(specs.size() * 4)
	for i in specs.size():
		var item := specs[i]
		var kind: String = item["kind"]
		if kind == "u32":
			out.encode_u32(i * 4, int(item["val"]) & 0xFFFFFFFF)
		elif kind == "s32":
			out.encode_s32(i * 4, int(item["val"]))
		else:
			out.encode_float(i * 4, float(item["val"]))
	return out


func _format_elem_label(index: int, elem_name: String) -> String:
	if elem_name.is_empty():
		return "#%d" % index
	return "#%d (%s)" % [index, elem_name]


func _expect_buffer_bytes(buf: RID, expected_bytes: PackedByteArray, specs: Array[Dictionary] = [], tag: String = "") -> void:
	if not buf.is_valid():
		_record_error("invalid buffer", "valid buffer")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.buffer_get_data_async(buf, _on_bytes_readback.bind(expected_bytes, specs, tag))
	if err != OK:
		_pending -= 1
		_record_error("buffer readback error %d" % err, "OK")


func _expect_buffer_specs(buf: RID, specs: Array[Dictionary], tag: String = "") -> void:
	var all_exact := true
	for item in specs:
		if item["kind"] == "f32_rel":
			all_exact = false
			break
	if all_exact:
		_expect_buffer_bytes(buf, _pack_specs_bytes(specs), specs, tag)
		return
	if not buf.is_valid():
		_record_error("invalid buffer", "valid buffer")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.buffer_get_data_async(buf, _on_specs_readback.bind(specs, tag))
	if err != OK:
		_pending -= 1
		_record_error("buffer readback error %d" % err, "OK")


func _on_bytes_readback(actual: PackedByteArray, expected_bytes: PackedByteArray, specs: Array[Dictionary], tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	if actual.size() != expected_bytes.size():
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_bytes.size())
	elif actual != expected_bytes:
		if not specs.is_empty() and actual.size() == specs.size() * 4:
			for i in specs.size():
				var item := specs[i]
				var kind: String = item["kind"]
				var label := _format_elem_label(i, item["name"])
				if kind == "u32":
					var got_u := actual.decode_u32(i * 4)
					var want_u := expected_bytes.decode_u32(i * 4)
					if got_u != want_u:
						_record_error("%s%s: 0x%08x (%d)" % [prefix, label, got_u, got_u], "0x%08x (%d)" % [want_u, want_u])
						break
				elif kind == "s32":
					var got_s := actual.decode_s32(i * 4)
					var want_s := expected_bytes.decode_s32(i * 4)
					if got_s != want_s:
						_record_error("%s%s: %d" % [prefix, label, got_s], "%d" % want_s)
						break
				else:
					var got_f := actual.decode_float(i * 4)
					var want_f := expected_bytes.decode_float(i * 4)
					var got_b := actual.decode_u32(i * 4)
					var want_b := expected_bytes.decode_u32(i * 4)
					if got_b != want_b:
						if not (got_f == 0.0 and want_f == 0.0 and not is_nan(got_f)):
							_record_error("%s%s: %.6f (0x%08x)" % [prefix, label, got_f, got_b], "%.6f (0x%08x)" % [want_f, want_b])
							break
		else:
			for i in actual.size():
				if actual[i] != expected_bytes[i]:
					_record_error("%s0x%02x at byte %d" % [prefix, actual[i], i], "0x%02x" % expected_bytes[i])
					break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _on_specs_readback(actual: PackedByteArray, specs: Array[Dictionary], tag: String) -> void:
	var prefix := (tag + " ") if not tag.is_empty() else ""
	var expected_size := specs.size() * 4
	if actual.size() != expected_size:
		_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected_size)
	else:
		for i in specs.size():
			var item := specs[i]
			var kind: String = item["kind"]
			var label := _format_elem_label(i, item["name"])
			if kind == "u32":
				var got_u := actual.decode_u32(i * 4)
				var want_u: int = int(item["val"]) & 0xFFFFFFFF
				if got_u != want_u:
					_record_error("%s%s: 0x%08x (%d)" % [prefix, label, got_u, got_u], "0x%08x (%d)" % [want_u, want_u])
					break
			elif kind == "s32":
				var got_s := actual.decode_s32(i * 4)
				var want_s: int = int(item["val"])
				if got_s != want_s:
					_record_error("%s%s: %d" % [prefix, label, got_s], "%d" % want_s)
					break
			elif kind == "f32_exact":
				var got_f := actual.decode_float(i * 4)
				var want_f: float = float(item["val"])
				if is_nan(got_f) or got_f != want_f:
					_record_error("%s%s: %.6f" % [prefix, label, got_f], "%.6f" % want_f)
					break
			elif kind == "f32_rel":
				var got_f := actual.decode_float(i * 4)
				var want_f: float = float(item["val"])
				var tol := maxf(absf(want_f) * REL_TOL, 1e-6)
				if is_nan(got_f) or is_inf(got_f) or absf(got_f - want_f) > tol:
					_record_error("%s%s: %.6f" % [prefix, label, got_f], "%.6f (tol %.6f)" % [want_f, tol])
					break
	_pending -= 1
	if _pending == 0:
		call_deferred("_finish_check")


func _dispatch_simple(shader_path: String, in_bytes: PackedByteArray, out_size: int, gx: int = 1, gy: int = 1, gz: int = 1) -> RID:
	var shader := _load_shader(shader_path)
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var in_buf := _keep(_rd.storage_buffer_create(in_bytes.size(), in_bytes))
	var out_buf := _keep(_rd.storage_buffer_create(out_size, _zero_bytes(out_size)))
	var uset := _keep(_rd.uniform_set_create([
		_uniform_storage_buffer(0, in_buf),
		_uniform_storage_buffer(1, out_buf),
	], shader, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, gx, gy, gz)
	_rd.compute_list_end()
	return out_buf


# 1. integer_ops
func _check_integer_ops() -> void:
	var si := [
		17, 5, 1000003, 97,
		0x01234567, 4, -17, 2,
		-1, 7, -1024, 0x12345678,
		0x0F0F0F0F, 70000, 100000, 30000,
	]
	var ui := [
		0x80000013, 5, 0x01234567, 8,
		0xFFFFFFEF, 2, 0x80000000, 31,
		0xF0F00F0F, 0xA5A55A5A, 0xFFFF0000, 0x10001,
		0x80000003, 10, 0x90000000, 0xFFFFFFFE,
		0x41280000, 0xC0600000,
	]
	var fi := [-2.7, 2.9, 3.9, -3.5, 1.5, 2.0, 0.0, 0.0]

	var inp := PackedByteArray()
	inp.resize(si.size() * 4 + ui.size() * 4 + fi.size() * 4)
	var off := 0
	for v in si:
		inp.encode_s32(off, v)
		off += 4
	for v in ui:
		inp.encode_u32(off, v)
		off += 4
	for v in fi:
		inp.encode_float(off, v)
		off += 4

	var specs: Array[Dictionary] = []
	_add_s32(specs, "sdiv_17_5", 3)
	_add_s32(specs, "smod_17_5", 2)
	_add_s32(specs, "sdiv_big", 10309)
	_add_s32(specs, "smod_big", 30)
	_add_u32(specs, "udiv_hi", 429496733)
	_add_u32(specs, "umod_hi", 2)

	_add_s32(specs, "shl_int", 0x12345670)
	_add_u32(specs, "shl_uint", 0x23456700)
	_add_s32(specs, "asr_neg17", -5)
	_add_s32(specs, "asr_neg1", -1)
	_add_s32(specs, "asr_neg1024", -64)
	_add_u32(specs, "lsr_hi", 0x3FFFFFFB)
	_add_u32(specs, "lsr_31", 1)

	_add_s32(specs, "not_int", _to_s32(~0x12345678))
	_add_u32(specs, "not_uint", 0x0F0FF0F0)
	_add_s32(specs, "xor_int", 0x12345678 ^ 0x0F0F0F0F)
	_add_u32(specs, "xor_uint", 0x5A5A5A5A)

	_add_u32(specs, "umul_ovf_a", (0x10001 * 0x10001) & 0xFFFFFFFF)
	_add_u32(specs, "umul_ovf_b", (0x80000003 * 5) & 0xFFFFFFFF)
	_add_s32(specs, "imul_ovf_pos", _to_s32(70000 * 70000))
	_add_s32(specs, "imul_ovf_neg", _to_s32(-70000 * 70000))
	_add_s32(specs, "imul_ovf_big", _to_s32(100000 * 30000))

	_add_s32(specs, "abs_neg", 17)
	_add_s32(specs, "abs_pos", 17)
	_add_s32(specs, "abs_zero", 0)
	_add_s32(specs, "sign_neg", -1)
	_add_s32(specs, "sign_zero", 0)
	_add_s32(specs, "sign_pos", 1)

	_add_s32(specs, "min_int", -17)
	_add_s32(specs, "max_int", 5)
	_add_s32(specs, "clamp_int_lo", -3)
	_add_s32(specs, "clamp_int_hi", 7)
	_add_s32(specs, "clamp_int_mid", 5)

	_add_u32(specs, "min_uint", 10)
	_add_u32(specs, "max_uint", 0x80000013)
	_add_u32(specs, "clamp_uint_hi", 0x80000000)
	_add_u32(specs, "clamp_uint_lo", 5)

	_add_s32(specs, "int_neg2p7", -2)
	_add_s32(specs, "int_2p9", 2)
	_add_u32(specs, "uint_3p9", 3)
	_add_f32(specs, "float_neg17", -17.0)
	_add_f32(specs, "float_u31", 2147483648.0)
	_add_u32(specs, "uint_neg1", 0xFFFFFFFF)
	_add_s32(specs, "int_u_neg2", -2)

	_add_u32(specs, "floatBitsToUint", 0xC0600000)
	_add_f32(specs, "uintBitsToFloat", 10.5)
	_add_f32(specs, "uintBitsToFloat_add", 12.0)
	_add_f32(specs, "uintBitsToFloat_mul", -7.0)

	var out_buf := _dispatch_simple("res://integer_ops.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 2. bit_functions
func _check_bit_functions() -> void:
	var u := [
		0xFEDCBA98, 0xFFFFFFFF, 0x89ABCDEF, 0x12345678,
		0x000000AB, 0xF0550F01, 0, 0x00108000,
		0x80000000, 100, 200, 5,
		10, 0x80000001, 3, 0,
	]
	var s := [
		4, 8, _to_s32(0xFEDCBA98), 0x12345678,
		5, 0, -1, 32,
		12, _to_s32(0x80000001), -8, 0x00012345,
		1, -2, -9, -256,
		0x40000001, -4, -100000, -100000,
	]

	var inp := _zero_bytes(272)
	var off := 0
	for v in u:
		inp.encode_u32(off, v)
		off += 4
	for v in s:
		inp.encode_s32(off, v)
		off += 4
	# u4_a (144..159), u4_b (160..175)
	var u4_a := [0xFFFFFFFF, 0, 0x80000000, 0x12345678]
	var u4_b := [0xFFFFFFFF, 0xFEDCBA98, 0x80000000, 0x9ABCDEF0]
	for i in 4:
		inp.encode_u32(144 + i * 4, u4_a[i])
		inp.encode_u32(160 + i * 4, u4_b[i])
	# u3_a (176..187), s_min (188), u3_b (192..203), u_zero (204)
	var u3_a := [200, 5, 5]
	var u3_b := [100, 5, 10]
	for i in 3:
		inp.encode_u32(176 + i * 4, u3_a[i])
		inp.encode_u32(192 + i * 4, u3_b[i])
	inp.encode_s32(188, _to_s32(0x80000000))
	inp.encode_u32(204, 0)
	# u2_a (208..215), u2_b (216..223), i2_a (224..231), i2_b (232..239)
	inp.encode_u32(208, 0xFFFFFFFF)
	inp.encode_u32(212, 100)
	inp.encode_u32(216, 1)
	inp.encode_u32(220, 200)
	inp.encode_s32(224, _to_s32(0x80000000))
	inp.encode_s32(228, -123456789)
	inp.encode_s32(232, -1)
	inp.encode_s32(236, 987654321)
	# lcg_seed (240..247), lcg_mult (248..255), lcg_inc (256..263)
	inp.encode_u32(240, 0x12345678)
	inp.encode_u32(244, 0x9ABCDEF0)
	inp.encode_u32(248, 0x4C957F2D)
	inp.encode_u32(252, 0x5851F42D)
	inp.encode_u32(256, 0xF767814F)
	inp.encode_u32(260, 0x14057B7E)

	var specs: Array[Dictionary] = []
	_add_u32(specs, "bf_ext_u", 0xA9)
	_add_s32(specs, "bf_ext_s_neg", -87)
	_add_s32(specs, "bf_ext_s_pos", 0x67)
	_add_u32(specs, "bf_ext_u_0bits", 0)
	_add_s32(specs, "bf_ext_s_0bits", 0)
	_add_u32(specs, "bf_ext_u_32bits", 0x89ABCDEF)

	_add_u32(specs, "bf_ins_u", 0x1234AB78)
	_add_s32(specs, "bf_ins_s", 0x1234FFF8)
	_add_u32(specs, "bf_ins_0bits", 0x12345678)

	_add_u32(specs, "bf_rev_u", 0x1E6A2C48)
	_add_s32(specs, "bf_rev_s", _to_s32(0x80000001))

	_add_s32(specs, "bitcount_u", 13)
	_add_s32(specs, "bitcount_neg1", 32)
	_add_s32(specs, "bitcount_0", 0)

	_add_s32(specs, "findLSB_mid", 15)
	_add_s32(specs, "findLSB_31", 31)
	_add_s32(specs, "findLSB_0", -1)
	_add_s32(specs, "findLSB_neg8", 3)

	_add_s32(specs, "findMSB_pos", 16)
	_add_s32(specs, "findMSB_one", 0)
	_add_s32(specs, "findMSB_u31", 31)
	_add_s32(specs, "findMSB_u0", -1)
	_add_s32(specs, "findMSB_s0", -1)
	_add_s32(specs, "findMSB_neg1", -1)
	_add_s32(specs, "findMSB_neg2", 0)
	_add_s32(specs, "findMSB_neg9", 3)
	_add_s32(specs, "findMSB_neg256", 7)

	_add_u32(specs, "uadd_nocarry_sum", 300)
	_add_u32(specs, "uadd_nocarry_c", 0)
	_add_u32(specs, "uadd_carry_sum", 4)
	_add_u32(specs, "uadd_carry_c", 1)
	_add_u32(specs, "uadd_half_sum", 0)
	_add_u32(specs, "uadd_half_c", 1)

	_add_u32(specs, "usub_noborrow_d", 100)
	_add_u32(specs, "usub_noborrow_b", 0)
	_add_u32(specs, "usub_eq_d", 0)
	_add_u32(specs, "usub_eq_b", 0)
	_add_u32(specs, "usub_borrow_d", 0xFFFFFFFB)
	_add_u32(specs, "usub_borrow_b", 1)

	_add_u32(specs, "umul_msb0", 1)
	_add_u32(specs, "umul_lsb0", 0x80000003)
	_add_u32(specs, "umul_msb1", 0xFFFFFFFE)
	_add_u32(specs, "umul_lsb1", 1)

	_add_s32(specs, "imul_msb0", -2)
	_add_s32(specs, "imul_lsb0", -4)
	_add_s32(specs, "imul_msb1", 2)
	_add_s32(specs, "imul_lsb1", 1410065408)

	_add_u32(specs, "umul_zero_msb", 0)
	_add_u32(specs, "umul_zero_lsb", 0)
	_add_s32(specs, "imul_min_neg1_msb", 0)
	_add_s32(specs, "imul_min_neg1_lsb", _to_s32(0x80000000))
	_add_s32(specs, "imul_min_min_msb", 0x40000000)
	_add_s32(specs, "imul_min_min_lsb", 0)
	_add_s32(specs, "imul_zero_msb", 0)
	_add_s32(specs, "imul_zero_lsb", 0)

	_add_u32(specs, "uadd_v2_sum_x", 0)
	_add_u32(specs, "uadd_v2_sum_y", 300)
	_add_u32(specs, "uadd_v2_c_x", 1)
	_add_u32(specs, "uadd_v2_c_y", 0)

	_add_u32(specs, "usub_v3_d_x", 100)
	_add_u32(specs, "usub_v3_d_y", 0)
	_add_u32(specs, "usub_v3_d_z", 0xFFFFFFFB)
	_add_u32(specs, "usub_v3_b_x", 0)
	_add_u32(specs, "usub_v3_b_y", 0)
	_add_u32(specs, "usub_v3_b_z", 1)

	_add_u32(specs, "umul_v4_msb_x", 0xFFFFFFFE)
	_add_u32(specs, "umul_v4_msb_y", 0)
	_add_u32(specs, "umul_v4_msb_z", 0x40000000)
	_add_u32(specs, "umul_v4_msb_w", 0x0B00EA4E)
	_add_u32(specs, "umul_v4_lsb_x", 1)
	_add_u32(specs, "umul_v4_lsb_y", 0)
	_add_u32(specs, "umul_v4_lsb_z", 0)
	_add_u32(specs, "umul_v4_lsb_w", 0x242D2080)

	_add_s32(specs, "imul_v2_msb_x", 0)
	_add_s32(specs, "imul_v2_msb_y", -28389653)
	_add_s32(specs, "imul_v2_lsb_x", _to_s32(0x80000000))
	_add_s32(specs, "imul_v2_lsb_y", 67153019)

	_add_u32(specs, "lcg4_hi", 0xB618E764)
	_add_u32(specs, "lcg4_lo", 0x7E3767AC)

	var out_buf := _dispatch_simple("res://bit_functions.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 3. packing
func _check_packing() -> void:
	var inp := _zero_bytes(128)
	# h_in0 (0..7), h_in1 (8..15)
	inp.encode_float(0, 1.5)
	inp.encode_float(4, -2.25)
	inp.encode_float(8, 0.0)
	inp.encode_float(12, 65504.0)
	# u4_in0 (16..31), u4_in1 (32..47), s4_in0 (48..63)
	inp.encode_float(16, -0.25)
	inp.encode_float(20, 51.0 / 255.0)
	inp.encode_float(24, 204.0 / 255.0)
	inp.encode_float(28, 1.25)
	inp.encode_float(32, 0.0)
	inp.encode_float(36, 17.0 / 255.0)
	inp.encode_float(40, 85.0 / 255.0)
	inp.encode_float(44, 1.0)
	inp.encode_float(48, -1.5)
	inp.encode_float(52, -63.0 / 127.0)
	inp.encode_float(56, 0.0)
	inp.encode_float(60, 1.5)
	# u2_in0 (64..71), u2_in1 (72..79), s2_in0 (80..87), s2_in1 (88..95)
	inp.encode_float(64, -0.5)
	inp.encode_float(68, 1.5)
	inp.encode_float(72, 13107.0 / 65535.0)
	inp.encode_float(76, 52428.0 / 65535.0)
	inp.encode_float(80, -1.5)
	inp.encode_float(84, 1.5)
	inp.encode_float(88, -10000.0 / 32767.0)
	inp.encode_float(92, 20000.0 / 32767.0)
	# packed uints (96..123)
	inp.encode_u32(96, 0xC0803E00)
	inp.encode_u32(100, 0xFFCC3300)
	inp.encode_u32(104, 0x7F80C181)
	inp.encode_u32(108, 0xFFFF0000)
	inp.encode_u32(112, 0xCCCC3333)
	inp.encode_u32(116, 0x7FFF8000)
	inp.encode_u32(120, 0x4E20D8F0)

	var specs: Array[Dictionary] = []
	_add_u32(specs, "packHalf2x16_a", 0xC0803E00)
	_add_u32(specs, "packHalf2x16_b", 0x7BFF0000)
	_add_f32(specs, "unpackHalf2x16_x", 1.5)
	_add_f32(specs, "unpackHalf2x16_y", -2.25)

	_add_u32(specs, "packUnorm4x8_a", 0xFFCC3300)
	_add_u32(specs, "packUnorm4x8_b", 0xFF551100)
	_add_f32(specs, "unpackUnorm4x8_x", 0.0)
	_add_f32(specs, "unpackUnorm4x8_y", 51.0 / 255.0, true)
	_add_f32(specs, "unpackUnorm4x8_z", 204.0 / 255.0, true)
	_add_f32(specs, "unpackUnorm4x8_w", 1.0)

	_add_u32(specs, "packSnorm4x8", 0x7F00C181)
	_add_f32(specs, "unpackSnorm4x8_x", -1.0)
	_add_f32(specs, "unpackSnorm4x8_y", -63.0 / 127.0, true)
	_add_f32(specs, "unpackSnorm4x8_z", -1.0)
	_add_f32(specs, "unpackSnorm4x8_w", 1.0)

	_add_u32(specs, "packUnorm2x16_clamp", 0xFFFF0000)
	_add_u32(specs, "packUnorm2x16_mid", 0xCCCC3333)
	_add_f32(specs, "unpackUnorm2x16_a_x", 0.0)
	_add_f32(specs, "unpackUnorm2x16_a_y", 1.0)
	_add_f32(specs, "unpackUnorm2x16_b_x", 13107.0 / 65535.0, true)
	_add_f32(specs, "unpackUnorm2x16_b_y", 52428.0 / 65535.0, true)

	_add_u32(specs, "packSnorm2x16_clamp", 0x7FFF8001)
	_add_u32(specs, "packSnorm2x16_mid", 0x4E20D8F0)
	_add_f32(specs, "unpackSnorm2x16_a_x", -1.0)
	_add_f32(specs, "unpackSnorm2x16_a_y", 1.0)
	_add_f32(specs, "unpackSnorm2x16_b_x", -10000.0 / 32767.0, true)
	_add_f32(specs, "unpackSnorm2x16_b_y", 20000.0 / 32767.0, true)

	var out_buf := _dispatch_simple("res://packing.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 4. float_functions
func _check_float_functions() -> void:
	var f_in := [
		-1.25, 2.0, 1.25, -2.0,
		-5.5, 2.75, -2.75, -2.25,
		2.25, 0.5, 1.5, 2.5,
		1.0, 3.0, 4.0, 10.0,
		0.25, -3.5, 0.375, 0.75,
		-0.625, 12.0, -0.15625, 0.0,
		3.75, -3.75, 0.0, 0.0,
		0.0, 0.0, 0.0, 0.0,
	]
	var si_in := [4, -2, 0, 0, 0, 0, 0, 0]
	var ui_in := [0x7FC00000, 0x7F800000, 0xFF800000, 0x3F800000, 0, 0, 0, 0]
	var va := [1.0, 2.0, 3.0, 4.0]
	var vb := [10.0, 20.0, 30.0, 40.0]
	var vcond := [-1.0, 1.0, -0.5, 2.0]

	var inp := _zero_bytes(240)
	var off := 0
	for v in f_in:
		inp.encode_float(off, v)
		off += 4
	for v in si_in:
		inp.encode_s32(off, v)
		off += 4
	for v in ui_in:
		inp.encode_u32(off, v)
		off += 4
	for v in va:
		inp.encode_float(off, v)
		off += 4
	for v in vb:
		inp.encode_float(off, v)
		off += 4
	for v in vcond:
		inp.encode_float(off, v)
		off += 4

	var specs: Array[Dictionary] = []
	_add_f32(specs, "mod_neg_pos", 0.75)
	_add_f32(specs, "mod_pos_neg", -0.75)
	_add_f32(specs, "mod_neg_neg", -1.5)

	_add_f32(specs, "fract_pos", 0.75)
	_add_f32(specs, "fract_neg", 0.25)
	_add_f32(specs, "floor_neg", -3.0)
	_add_f32(specs, "floor_pos", 2.0)
	_add_f32(specs, "ceil_neg", -2.0)
	_add_f32(specs, "ceil_pos", 3.0)
	_add_f32(specs, "trunc_neg", -2.0)
	_add_f32(specs, "trunc_pos", 2.0)

	_add_f32(specs, "roundEven_0p5", 0.0)
	_add_f32(specs, "roundEven_1p5", 2.0)
	_add_f32(specs, "roundEven_2p5", 2.0)
	_add_f32(specs, "roundEven_neg1p5", -2.0)
	_add_f32(specs, "roundEven_neg2p5", -2.0)

	_add_f32(specs, "step_below", 0.0)
	_add_f32(specs, "step_equal", 1.0)
	_add_f32(specs, "step_above", 1.0)
	_add_f32(specs, "smoothstep_below", 0.0)
	_add_f32(specs, "smoothstep_qtr", 0.15625, true)
	_add_f32(specs, "smoothstep_half", 0.5, true)
	_add_f32(specs, "smoothstep_above", 1.0)

	_add_f32(specs, "mix_float", 4.0)
	_add_f32(specs, "mix_bvec_x", 1.0)
	_add_f32(specs, "mix_bvec_y", 20.0)
	_add_f32(specs, "mix_bvec_z", 3.0)
	_add_f32(specs, "mix_bvec_w", 40.0)

	_add_f32(specs, "fma_a", 6.5)
	_add_f32(specs, "fma_b", -3.0)

	_add_f32(specs, "ldexp_pos", 12.0)
	_add_f32(specs, "ldexp_neg", -0.15625)
	_add_f32(specs, "frexp_sig0", 0.75)
	_add_s32(specs, "frexp_exp0", 4)
	_add_f32(specs, "frexp_sig1", -0.625)
	_add_s32(specs, "frexp_exp1", -2)
	_add_f32(specs, "frexp_sig2", 0.0)
	_add_s32(specs, "frexp_exp2", 0)

	_add_f32(specs, "modf_frac_pos", 0.75)
	_add_f32(specs, "modf_int_pos", 3.0)
	_add_f32(specs, "modf_frac_neg", -0.75)
	_add_f32(specs, "modf_int_neg", -3.0)

	_add_f32(specs, "atan_q1", atan2(2.0, 1.0), true)
	_add_f32(specs, "atan_q2", atan2(2.0, -1.0), true)
	_add_f32(specs, "atan_q3", atan2(-2.0, -1.0), true)
	_add_f32(specs, "atan_q4", atan2(-2.0, 1.0), true)

	_add_f32(specs, "inversesqrt_4", 0.5, true)
	_add_f32(specs, "inversesqrt_0p25", 2.0, true)
	_add_f32(specs, "inversesqrt_2", 1.0 / sqrt(2.0), true)

	_add_u32(specs, "isnan_nan", 1)
	_add_u32(specs, "isinf_nan", 0)
	_add_u32(specs, "isnan_pinf", 0)
	_add_u32(specs, "isinf_pinf", 1)
	_add_u32(specs, "isinf_ninf", 1)
	_add_u32(specs, "isnan_one", 0)
	_add_u32(specs, "isinf_one", 0)

	var out_buf := _dispatch_simple("res://float_functions.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 5. std430_layout
func _check_std430_layout() -> void:
	# Total size 512 bytes (multiple of 256 so Vulkan minStorageBufferOffsetAlignment
	# never pads the buffer beyond the CPU size and tail.length() is exact: (512 - 352) / 4 = 40).
	var inp := _zero_bytes(512)
	var specs: Array[Dictionary] = []

	# f0 at 0
	inp.encode_float(0, 1.25)
	_add_f32(specs, "f0", 1.25)

	# v2 at 8
	inp.encode_float(8, 2.5)
	inp.encode_float(12, -3.5)
	_add_f32(specs, "v2.x", 2.5)
	_add_f32(specs, "v2.y", -3.5)

	# v3 at 16, f_after_v3 at 28
	inp.encode_float(16, 4.0)
	inp.encode_float(20, 5.0)
	inp.encode_float(24, 6.0)
	inp.encode_float(28, 7.25)
	_add_f32(specs, "v3.x", 4.0)
	_add_f32(specs, "v3.y", 5.0)
	_add_f32(specs, "v3.z", 6.0)
	_add_f32(specs, "f_after_v3", 7.25)

	# m3 at 32 (3 columns of vec3, stride 16)
	for c in 3:
		for r in 3:
			var val := float(10 + c * 3 + r)
			inp.encode_float(32 + c * 16 + r * 4, val)
			_add_f32(specs, "m3[%d][%d]" % [c, r], val)

	# m4 at 80 (4 columns of vec4, stride 16)
	for c in 4:
		for r in 4:
			var val := float(20 + c * 4 + r)
			inp.encode_float(80 + c * 16 + r * 4, val)
			_add_f32(specs, "m4[%d][%d]" % [c, r], val)

	# row_major mat4 rm4 at 144 (4 rows of vec4, stride 16; rm4[c][r] is at 144 + r*16 + c*4)
	for r in 4:
		for c in 4:
			var val := float(100 + r * 10 + c)
			inp.encode_float(144 + r * 16 + c * 4, val)
	for c in 4:
		for r in 4:
			var val := float(100 + r * 10 + c)
			_add_f32(specs, "rm4[%d][%d]" % [c, r], val)

	# mat3x4 m3x4 at 208 (3 columns of vec4, stride 16)
	for c in 3:
		for r in 4:
			var val := float(200 + c * 10 + r)
			inp.encode_float(208 + c * 16 + r * 4, val)
			_add_f32(specs, "m3x4[%d][%d]" % [c, r], val)

	# float farr[5] at 256 (stride 4)
	for i in 5:
		var val := float(300 + i) + 0.5
		inp.encode_float(256 + i * 4, val)
		_add_f32(specs, "farr[%d]" % i, val)

	# Vec3Uint items[2] at 288 (stride 16: vec3 at +0, uint at +12)
	for i in 2:
		var base := 288 + i * 16
		var px := float(400 + i * 10 + 1)
		var py := float(400 + i * 10 + 2)
		var pz := float(400 + i * 10 + 3)
		var id_val := 0xA0000001 + i * 17
		inp.encode_float(base + 0, px)
		inp.encode_float(base + 4, py)
		inp.encode_float(base + 8, pz)
		inp.encode_u32(base + 12, id_val)
		_add_f32(specs, "items[%d].p.x" % i, px)
		_add_f32(specs, "items[%d].p.y" % i, py)
		_add_f32(specs, "items[%d].p.z" % i, pz)
		_add_u32(specs, "items[%d].id" % i, id_val)

	# Outer nested at 320 (x at 320, sub.a at 328, sub.b at 336, y at 344)
	inp.encode_float(320, 501.0)
	inp.encode_float(328, 502.5)
	inp.encode_float(332, -503.25)
	inp.encode_float(336, 504.0)
	inp.encode_u32(344, 0xCAFE0005)
	_add_f32(specs, "nested.x", 501.0)
	_add_f32(specs, "nested.sub.a.x", 502.5)
	_add_f32(specs, "nested.sub.a.y", -503.25)
	_add_f32(specs, "nested.sub.b", 504.0)
	_add_u32(specs, "nested.y", 0xCAFE0005)

	# Runtime-sized tail[] at 352 (40 uints to fill 512 bytes).
	var tail_count := 40
	for i in tail_count:
		inp.encode_u32(352 + i * 4, 0x10000000 + i * 0x010101 + 1)
	_add_u32(specs, "tail.length", tail_count)
	for i in 4:
		_add_u32(specs, "tail[%d]" % i, 0x10000000 + i * 0x010101 + 1)
	_add_u32(specs, "tail[last]", 0x10000000 + (tail_count - 1) * 0x010101 + 1)

	var out_buf := _dispatch_simple("res://std430_layout.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 6. std140_layout
func _check_std140_layout() -> void:
	var ubo := _zero_bytes(320)
	var specs: Array[Dictionary] = []

	# farr[3] at 0, 16, 32
	for i in 3:
		var val := float(11 + i) + 0.25
		ubo.encode_float(i * 16, val)
		_add_f32(specs, "farr[%d]" % i, val)

	# v2arr[3] at 48, 64, 80
	for i in 3:
		var vx := float(20 + i * 2)
		var vy := float(21 + i * 2)
		ubo.encode_float(48 + i * 16 + 0, vx)
		ubo.encode_float(48 + i * 16 + 4, vy)
		_add_f32(specs, "v2arr[%d].x" % i, vx)
		_add_f32(specs, "v2arr[%d].y" % i, vy)

	# m3 at 96 (3 columns of vec3, stride 16)
	for c in 3:
		for r in 3:
			var val := float(30 + c * 3 + r)
			ubo.encode_float(96 + c * 16 + r * 4, val)
			_add_f32(specs, "m3[%d][%d]" % [c, r], val)

	# m2 at 144 (2 columns of vec2, stride 16 in std140!)
	for c in 2:
		for r in 2:
			var val := float(50 + c * 2 + r) + 0.5
			ubo.encode_float(144 + c * 16 + r * 4, val)
			_add_f32(specs, "m2[%d][%d]" % [c, r], val)

	# row_major mat3x4 rm3x4 at 176 (4 rows of vec3, stride 16)
	for r in 4:
		for c in 3:
			var val := float(100 + r * 10 + c)
			ubo.encode_float(176 + r * 16 + c * 4, val)
	for c in 3:
		for r in 4:
			var val := float(100 + r * 10 + c)
			_add_f32(specs, "rm3x4[%d][%d]" % [c, r], val)

	# PadOuter nested at 240: head at 240, inner at 256 (a at 256, b at 264, c at 272), tail at 288
	ubo.encode_float(240, 201.0)
	ubo.encode_float(256, 202.0)
	ubo.encode_float(264, 203.25)
	ubo.encode_float(268, -204.5)
	ubo.encode_float(272, 205.0)
	ubo.encode_float(288, 206.0)
	# after_nested at 304 (after PadOuter's 16-byte-rounded end padding)
	ubo.encode_float(304, 207.75)

	_add_f32(specs, "nested.head", 201.0)
	_add_f32(specs, "nested.inner.a", 202.0)
	_add_f32(specs, "nested.inner.b.x", 203.25)
	_add_f32(specs, "nested.inner.b.y", -204.5)
	_add_f32(specs, "nested.inner.c", 205.0)
	_add_f32(specs, "nested.tail", 206.0)
	_add_f32(specs, "after_nested", 207.75)

	var shader := _load_shader("res://std140_layout.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var ubo_buf := _keep(_rd.uniform_buffer_create(ubo.size(), ubo))
	var out_buf := _keep(_rd.storage_buffer_create(specs.size() * 4, _zero_bytes(specs.size() * 4)))
	var uset := _keep(_rd.uniform_set_create([
		_uniform_uniform_buffer(0, ubo_buf),
		_uniform_storage_buffer(1, out_buf),
	], shader, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	_expect_buffer_specs(out_buf, specs)


# 7. push_constants
func _build_pc_block(base_f: float, iv0: int, iv1: int, u_val: int, dst_offset: int, tag_val: int, specs: Array[Dictionary], prefix: String) -> PackedByteArray:
	var pc := _zero_bytes(128)
	for c in 4:
		for r in 4:
			var val := base_f + float(c * 4 + r)
			pc.encode_float((c * 4 + r) * 4, val)
			_add_f32(specs, "%s_m[%d][%d]" % [prefix, c, r], val)
	for i in 4:
		var val := base_f + 20.0 + float(i) * 0.5
		pc.encode_float(64 + i * 4, val)
		_add_f32(specs, "%s_v4[%d]" % [prefix, i], val)
	pc.encode_s32(80, iv0)
	pc.encode_s32(84, iv1)
	_add_s32(specs, "%s_iv2.x" % prefix, iv0)
	_add_s32(specs, "%s_iv2.y" % prefix, iv1)
	var f_val := base_f + 33.25
	pc.encode_float(88, f_val)
	_add_f32(specs, "%s_f" % prefix, f_val)
	pc.encode_u32(92, u_val)
	_add_u32(specs, "%s_u" % prefix, u_val)
	pc.encode_float(96, base_f + 40.5)
	pc.encode_float(100, -(base_f + 41.5))
	_add_f32(specs, "%s_v2.x" % prefix, base_f + 40.5)
	_add_f32(specs, "%s_v2.y" % prefix, -(base_f + 41.5))
	pc.encode_float(104, base_f + 50.0)
	pc.encode_float(108, base_f + 51.0)
	pc.encode_float(112, base_f + 52.0)
	pc.encode_float(116, base_f + 53.0)
	_add_f32(specs, "%s_arr0.x" % prefix, base_f + 50.0)
	_add_f32(specs, "%s_arr0.y" % prefix, base_f + 51.0)
	_add_f32(specs, "%s_arr1.x" % prefix, base_f + 52.0)
	_add_f32(specs, "%s_arr1.y" % prefix, base_f + 53.0)
	pc.encode_u32(120, dst_offset)
	pc.encode_u32(124, tag_val)
	_add_u32(specs, "%s_tag" % prefix, tag_val)
	return pc


func _check_push_constants() -> void:
	var specs: Array[Dictionary] = []
	var pc_a := _build_pc_block(1.0, -13, 27, 0xA1B2C3D4, 0, 0x11112222, specs, "d0")
	var pc_b := _build_pc_block(100.0, 99, -205, 0x80000077, 31, 0x33334444, specs, "d1")

	var shader := _load_shader("res://push_constants.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var out_buf := _keep(_rd.storage_buffer_create(specs.size() * 4, _zero_bytes(specs.size() * 4)))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, out_buf)], shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_set_push_constant(cl, pc_a, pc_a.size())
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_set_push_constant(cl, pc_b, pc_b.size())
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	_expect_buffer_specs(out_buf, specs)


# 8. specialization_constants
func _make_spec_const(const_id: int, val: Variant) -> RDPipelineSpecializationConstant:
	var sc := RDPipelineSpecializationConstant.new()
	sc.constant_id = const_id
	sc.value = val
	return sc


func _check_specialization_constants() -> void:
	var arr_vals: Array[float] = [1.5, 2.0, -0.5, 3.0, 4.5, 1.0, 2.0, 3.0]
	var loop_vals: Array[int] = [5, -2, 11, 7, 13, -4, 9, 2]
	var inp := _zero_bytes(84)
	inp.encode_s32(0, 111)
	inp.encode_s32(4, -222)
	inp.encode_s32(8, 25)
	inp.encode_u32(12, 0x00FF00FF)
	inp.encode_float(16, 4.0)
	for i in 8:
		inp.encode_float(20 + i * 4, arr_vals[i])
		inp.encode_s32(52 + i * 4, loop_vals[i])

	var shader := _load_shader("res://specialization_constants.glsl")
	var pipe_def := _keep(_rd.compute_pipeline_create(shader))
	var pipe_ovr := _keep(_rd.compute_pipeline_create(shader, [
		_make_spec_const(0, false),
		_make_spec_const(1, 19),
		_make_spec_const(2, 0x9000000A),
		_make_spec_const(3, -1.75),
		_make_spec_const(4, 5),
		_make_spec_const(5, 6),
	]))

	var in_buf := _keep(_rd.storage_buffer_create(inp.size(), inp))
	var out_def := _keep(_rd.storage_buffer_create(32, _zero_bytes(32)))
	var out_ovr := _keep(_rd.storage_buffer_create(32, _zero_bytes(32)))
	var uset_def := _keep(_rd.uniform_set_create([
		_uniform_storage_buffer(0, in_buf),
		_uniform_storage_buffer(1, out_def),
	], shader, 0))
	var uset_ovr := _keep(_rd.uniform_set_create([
		_uniform_storage_buffer(0, in_buf),
		_uniform_storage_buffer(1, out_ovr),
	], shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe_def)
	_rd.compute_list_bind_uniform_set(cl, uset_def, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_bind_compute_pipeline(cl, pipe_ovr)
	_rd.compute_list_bind_uniform_set(cl, uset_ovr, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	# Defaults: true, -7, 0x80000005, 2.5, 3, 4.
	var def_arr_sum := arr_vals[0] * 1.0 + arr_vals[1] * 2.0 + arr_vals[2] * 3.0
	var def_loop_sum := loop_vals[0] + loop_vals[1] + loop_vals[2] + loop_vals[3]
	var specs_def: Array[Dictionary] = []
	_add_s32(specs_def, "bool_sel", 111)
	_add_s32(specs_def, "int_res", -7 + 25)
	_add_u32(specs_def, "uint_res", 0x80000005 ^ 0x00FF00FF)
	_add_f32(specs_def, "float_res", 2.5 * 4.0)
	_add_f32(specs_def, "arr_sum", def_arr_sum)
	_add_s32(specs_def, "loop_sum", def_loop_sum)
	_add_s32(specs_def, "arr_len", 3)
	_add_s32(specs_def, "loop_cnt", 4)

	# Overrides: false, 19, 0x9000000A, -1.75, 5, 6.
	var ovr_arr_sum := 0.0
	for i in 5:
		ovr_arr_sum += arr_vals[i] * float(i + 1)
	var ovr_loop_sum := 0
	for i in 6:
		ovr_loop_sum += loop_vals[i]
	var specs_ovr: Array[Dictionary] = []
	_add_s32(specs_ovr, "bool_sel", -222)
	_add_s32(specs_ovr, "int_res", 19 + 25)
	_add_u32(specs_ovr, "uint_res", 0x9000000A ^ 0x00FF00FF)
	_add_f32(specs_ovr, "float_res", -1.75 * 4.0)
	_add_f32(specs_ovr, "arr_sum", ovr_arr_sum)
	_add_s32(specs_ovr, "loop_sum", ovr_loop_sum)
	_add_s32(specs_ovr, "arr_len", 5)
	_add_s32(specs_ovr, "loop_cnt", 6)

	_expect_buffer_specs(out_def, specs_def, "defaults")
	_expect_buffer_specs(out_ovr, specs_ovr, "overrides")


# Matrix helpers (matrices stored as array of rows: m[row][col]).
func _mat_mul(a: Array, b: Array) -> Array:
	var rows := a.size()
	var inner := b.size()
	var cols: int = b[0].size()
	var res := []
	for r in rows:
		var row := []
		for c in cols:
			var acc := 0.0
			for k in inner:
				acc += float(a[r][k]) * float(b[k][c])
			row.append(acc)
		res.append(row)
	return res


func _encode_col_major_mat(buf: PackedByteArray, base_off: int, m_rows: Array, col_stride: int) -> void:
	var rows := m_rows.size()
	var cols: int = m_rows[0].size()
	for c in cols:
		for r in rows:
			buf.encode_float(base_off + c * col_stride + r * 4, float(m_rows[r][c]))


# 9. matrix_ops
func _check_matrix_ops() -> void:
	# Construct invertible mat3 = L3 * D3 * U3 with det = -2 and exact half-integer inverse.
	var l3 := [
		[1.0, 0.0, 0.0],
		[1.0, 1.0, 0.0],
		[-1.0, 2.0, 1.0],
	]
	var l3_inv := [
		[1.0, 0.0, 0.0],
		[-1.0, 1.0, 0.0],
		[3.0, -2.0, 1.0],
	]
	var d3 := [
		[1.0, 0.0, 0.0],
		[0.0, -2.0, 0.0],
		[0.0, 0.0, 1.0],
	]
	var d3_inv := [
		[1.0, 0.0, 0.0],
		[0.0, -0.5, 0.0],
		[0.0, 0.0, 1.0],
	]
	var u3 := [
		[1.0, 1.0, -1.0],
		[0.0, 1.0, 2.0],
		[0.0, 0.0, 1.0],
	]
	var u3_inv := [
		[1.0, -1.0, 3.0],
		[0.0, 1.0, -2.0],
		[0.0, 0.0, 1.0],
	]
	var m3a := _mat_mul(_mat_mul(l3, d3), u3)
	var m3a_inv := _mat_mul(_mat_mul(u3_inv, d3_inv), l3_inv)

	var m3b := [
		[2.0, -1.0, 3.0],
		[0.5, 4.0, -2.0],
		[-1.5, 1.0, 2.0],
	]

	# Construct invertible mat4 = L4 * D4 * U4 with det = -2 and exact half-integer inverse.
	var l4 := [
		[1.0, 0.0, 0.0, 0.0],
		[1.0, 1.0, 0.0, 0.0],
		[-1.0, 1.0, 1.0, 0.0],
		[2.0, -1.0, 1.0, 1.0],
	]
	var l4_inv := [
		[1.0, 0.0, 0.0, 0.0],
		[-1.0, 1.0, 0.0, 0.0],
		[2.0, -1.0, 1.0, 0.0],
		[-5.0, 2.0, -1.0, 1.0],
	]
	var d4 := [
		[1.0, 0.0, 0.0, 0.0],
		[0.0, 2.0, 0.0, 0.0],
		[0.0, 0.0, -1.0, 0.0],
		[0.0, 0.0, 0.0, 1.0],
	]
	var d4_inv := [
		[1.0, 0.0, 0.0, 0.0],
		[0.0, 0.5, 0.0, 0.0],
		[0.0, 0.0, -1.0, 0.0],
		[0.0, 0.0, 0.0, 1.0],
	]
	var u4 := [
		[1.0, -1.0, 1.0, 0.0],
		[0.0, 1.0, 1.0, -1.0],
		[0.0, 0.0, 1.0, 2.0],
		[0.0, 0.0, 0.0, 1.0],
	]
	var u4_inv := [
		[1.0, 1.0, -2.0, 5.0],
		[0.0, 1.0, -1.0, 3.0],
		[0.0, 0.0, 1.0, -2.0],
		[0.0, 0.0, 0.0, 1.0],
	]
	var m4 := _mat_mul(_mat_mul(l4, d4), u4)
	var m4_inv := _mat_mul(_mat_mul(u4_inv, d4_inv), l4_inv)

	var v4 := [1.5, -2.0, 3.0, 0.5]
	# mat2x3: 2 columns, 3 rows.
	var m2x3 := [
		[1.0, 4.0],
		[-2.0, 5.0],
		[3.0, -6.0],
	]
	var v2 := [2.5, -1.5]
	var v3a := [2.0, -3.0, 4.5]
	var col_idx := 2
	var row_idx := 1
	var w_col := 1
	var w_row := 3
	var w_val := -99.5

	var inp := _zero_bytes(256)
	_encode_col_major_mat(inp, 0, m4, 16)
	for i in 4:
		inp.encode_float(64 + i * 4, v4[i])
	_encode_col_major_mat(inp, 80, m3a, 16)
	_encode_col_major_mat(inp, 128, m3b, 16)
	_encode_col_major_mat(inp, 176, m2x3, 16)
	inp.encode_float(208, v2[0])
	inp.encode_float(212, v2[1])
	for i in 3:
		inp.encode_float(224 + i * 4, v3a[i])
	inp.encode_s32(236, col_idx)
	inp.encode_s32(240, row_idx)
	inp.encode_s32(244, w_col)
	inp.encode_s32(248, w_row)
	inp.encode_float(252, w_val)

	var specs: Array[Dictionary] = []
	# mat4 * vec4
	for r in 4:
		var acc := 0.0
		for c in 4:
			acc += m4[r][c] * v4[c]
		_add_f32(specs, "m4_v4[%d]" % r, acc)
	# vec4 * mat4
	for c in 4:
		var acc := 0.0
		for r in 4:
			acc += v4[r] * m4[r][c]
		_add_f32(specs, "v4_m4[%d]" % c, acc)
	# mat3 * mat3
	var mm3 := _mat_mul(m3a, m3b)
	for c in 3:
		for r in 3:
			_add_f32(specs, "mm3[%d][%d]" % [c, r], mm3[r][c])
	# mat2x3 * vec2
	for r in 3:
		_add_f32(specs, "m2x3_v2[%d]" % r, m2x3[r][0] * v2[0] + m2x3[r][1] * v2[1])
	# transpose(mat2x3) -> mat3x2 (3 cols, 2 rows: tm[c][r] = m2x3[c][r])
	for c in 3:
		for r in 2:
			_add_f32(specs, "tm[%d][%d]" % [c, r], m2x3[c][r])
	# determinant
	_add_f32(specs, "det_m3", -2.0, true)
	_add_f32(specs, "det_m4", -2.0, true)
	# inverse(mat3) and inverse(mat4)
	for c in 3:
		for r in 3:
			_add_f32(specs, "inv3[%d][%d]" % [c, r], m3a_inv[r][c], true)
	for c in 4:
		for r in 4:
			_add_f32(specs, "inv4[%d][%d]" % [c, r], m4_inv[r][c], true)
	# outerProduct(v3a, v2) -> mat2x3 (col c, row r = v3a[r] * v2[c])
	for c in 2:
		for r in 3:
			_add_f32(specs, "outer[%d][%d]" % [c, r], v3a[r] * v2[c])
	# matrixCompMult(m3a, m3b)
	for c in 3:
		for r in 3:
			_add_f32(specs, "compmul[%d][%d]" % [c, r], m3a[r][c] * m3b[r][c])
	# Dynamic column and element read on m4
	for r in 4:
		_add_f32(specs, "dcol4[%d]" % r, m4[r][col_idx])
	_add_f32(specs, "delem4", m4[row_idx][col_idx])
	# Dynamic write to mw[w_col][w_row]
	for c in 4:
		for r in 4:
			var expected_val: float = w_val if (c == w_col and r == w_row) else m4[r][c]
			_add_f32(specs, "mw[%d][%d]" % [c, r], expected_val)
	_add_f32(specs, "mw_readback", w_val)
	# Dynamic column/element read on m3b
	for r in 3:
		_add_f32(specs, "dcol3[%d]" % r, m3b[r][col_idx])
	_add_f32(specs, "delem3", m3b[row_idx][col_idx])

	var out_buf := _dispatch_simple("res://matrix_ops.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 10. shared_and_atomics
func _check_shared_and_atomics() -> void:
	var add_vals: Array[int] = []
	var u_minmax: Array[int] = [
		0x80000005, 0x90000000, 0x7FFFFFFF, 0x80000000,
		0x85000001, 0x80000002, 0xA1234567, 0x80000010,
		0x80000003, 0x8F000000, 0x7FFFFFFE, 0x9ABCDEF0,
		0x80000099, 0x7FFFFF00, 0x88888888, 0x81234567,
	]
	var and_masks: Array[int] = []
	var or_masks: Array[int] = []
	var xor_masks: Array[int] = []
	var s_minmax: Array[int] = [
		-50, 12, -1000, 0,
		500, -1, 1000000000, -2000000000,
		42, -77, 15, -3,
		999, -500, 7, -19,
	]
	var s_all_neg: Array[int] = [
		-500, -300, -17, -1000,
		-200, -45, -888, -19,
		-777, -60, -25, -400,
		-150, -33, -999, -120,
	]
	for i in 16:
		add_vals.append((i + 1) * 7)
		# Clear even bits in the lower 16 via AND, set odd bits via OR.
		and_masks.append((~(1 << (i * 2))) & 0xFFFFFFFF if i < 16 else 0xFFFFFFFF)
		or_masks.append((1 << i) if (i % 3 == 0) else 0)
		xor_masks.append((i * 0x1101 + 3) & 0xFFFFFFFF)

	var exch_init := 0x11223344
	var exch_new := 0xAABBCCDD
	var cas_init := 0x12345678
	var cas_miss_cmp := 0x99999999
	var cas_miss_val := 0xDEADBEEF
	var cas_hit_cmp := 0x12345678
	var cas_hit_val := 0xCAFEBABE
	var s_exch_init := 0x22334455
	var s_exch_new := 0xCCDD0011
	var s_cas_init := 0x87654321
	var s_cas_miss_cmp := 0x11111111
	var s_cas_hit_cmp := 0x87654321
	var s_cas_hit_val := 0xFACEB00C

	var inp := _zero_bytes(492)
	var off := 0
	for v in add_vals:
		inp.encode_u32(off, v)
		off += 4
	for v in u_minmax:
		inp.encode_u32(off, v)
		off += 4
	for v in and_masks:
		inp.encode_u32(off, v)
		off += 4
	for v in or_masks:
		inp.encode_u32(off, v)
		off += 4
	for v in xor_masks:
		inp.encode_u32(off, v)
		off += 4
	for v in s_minmax:
		inp.encode_s32(off, v)
		off += 4
	for v in s_all_neg:
		inp.encode_s32(off, v)
		off += 4
	for v in [exch_new, cas_miss_cmp, cas_miss_val, cas_hit_cmp, cas_hit_val,
			s_exch_init, s_exch_new, s_cas_init, s_cas_miss_cmp, s_cas_hit_cmp, s_cas_hit_val]:
		inp.encode_u32(off, v)
		off += 4

	# Pre-initialize OutBuf (29 32-bit fields = 116 bytes).
	var out_init := _zero_bytes(116)
	out_init.encode_u32(1 * 4, 100) # b_uadd
	out_init.encode_u32(2 * 4, 0xFFFFFFFF) # b_umin
	out_init.encode_u32(3 * 4, 0) # b_umax
	out_init.encode_u32(4 * 4, 0xFFFFFFFF) # b_uand
	out_init.encode_u32(5 * 4, 0) # b_uor
	out_init.encode_u32(6 * 4, 0x55AA00FF) # b_uxor
	out_init.encode_u32(7 * 4, exch_init) # b_uexch
	out_init.encode_u32(9 * 4, cas_init) # b_ucas
	out_init.encode_s32(12 * 4, 2147483647) # b_imin
	out_init.encode_s32(13 * 4, -2147483647) # b_imax
	out_init.encode_s32(14 * 4, -2000000000) # b_imax_neg

	# Compute expected reductions from inputs.
	var exp_sum := 0
	var exp_umin := 0xFFFFFFFF
	var exp_umax := 0
	var exp_uand := 0xFFFFFFFF
	var exp_uor := 0
	var exp_uxor := 0x55AA00FF
	var exp_imin := 2147483647
	var exp_imax := -2147483647
	var exp_imax_neg := -2000000000
	for i in 16:
		exp_sum += add_vals[i]
		if u_minmax[i] < exp_umin:
			exp_umin = u_minmax[i]
		if u_minmax[i] > exp_umax:
			exp_umax = u_minmax[i]
		exp_uand &= and_masks[i]
		exp_uor |= or_masks[i]
		exp_uxor ^= xor_masks[i]
		if s_minmax[i] < exp_imin:
			exp_imin = s_minmax[i]
		if s_minmax[i] > exp_imax:
			exp_imax = s_minmax[i]
		if s_all_neg[i] > exp_imax_neg:
			exp_imax_neg = s_all_neg[i]

	var specs: Array[Dictionary] = []
	_add_u32(specs, "shared_sum", exp_sum)
	_add_u32(specs, "b_uadd", 100 + exp_sum)
	_add_u32(specs, "b_umin", exp_umin)
	_add_u32(specs, "b_umax", exp_umax)
	_add_u32(specs, "b_uand", exp_uand)
	_add_u32(specs, "b_uor", exp_uor)
	_add_u32(specs, "b_uxor", exp_uxor)
	_add_u32(specs, "b_uexch", exch_new)
	_add_u32(specs, "b_uexch_old", exch_init)
	_add_u32(specs, "b_ucas", cas_hit_val)
	_add_u32(specs, "b_ucas_miss_ret", cas_init)
	_add_u32(specs, "b_ucas_hit_ret", cas_init)
	_add_s32(specs, "b_imin", exp_imin)
	_add_s32(specs, "b_imax", exp_imax)
	_add_s32(specs, "b_imax_neg", exp_imax_neg)

	_add_u32(specs, "s_uadd_out", 100 + exp_sum)
	_add_u32(specs, "s_umin_out", exp_umin)
	_add_u32(specs, "s_umax_out", exp_umax)
	_add_u32(specs, "s_uand_out", exp_uand)
	_add_u32(specs, "s_uor_out", exp_uor)
	_add_u32(specs, "s_uxor_out", exp_uxor)
	_add_u32(specs, "s_uexch_out", s_exch_new)
	_add_u32(specs, "s_uexch_old", s_exch_init)
	_add_u32(specs, "s_ucas_out", s_cas_hit_val)
	_add_u32(specs, "s_ucas_miss_ret", s_cas_init)
	_add_u32(specs, "s_ucas_hit_ret", s_cas_init)
	_add_s32(specs, "s_imin_out", exp_imin)
	_add_s32(specs, "s_imax_out", exp_imax)
	_add_s32(specs, "s_imax_neg_out", exp_imax_neg)

	var shader := _load_shader("res://shared_and_atomics.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var in_buf := _keep(_rd.storage_buffer_create(inp.size(), inp))
	var out_buf := _keep(_rd.storage_buffer_create(out_init.size(), out_init))
	var uset := _keep(_rd.uniform_set_create([
		_uniform_storage_buffer(0, in_buf),
		_uniform_storage_buffer(1, out_buf),
	], shader, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	_expect_buffer_specs(out_buf, specs)


# A barrier after an early return that depends on the workgroup ID.
func _check_workgroup_barrier() -> void:
	var specs: Array[Dictionary] = []
	for group in 4:
		for lid in 4:
			var value := 0 if group == 1 else group * 100 + (3 - lid) + 1
			_add_u32(specs, "group %d lid %d" % [group, lid], value)

	var shader := _load_shader("res://workgroup_barrier.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var out_buf := _keep(_rd.storage_buffer_create(specs.size() * 4, _zero_bytes(specs.size() * 4)))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, out_buf)], shader, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 4, 1, 1)
	_rd.compute_list_end()

	_expect_buffer_specs(out_buf, specs)


# 11. builtins
func _check_builtins() -> void:
	var nwg_x := 2
	var nwg_y := 3
	var nwg_z := 1
	var ls_x := 4
	var ls_y := 2
	var ls_z := 3
	var total_invocations := (nwg_x * ls_x) * (nwg_y * ls_y) * (nwg_z * ls_z)
	var fields := ["nwg.x", "nwg.y", "nwg.z", "wg.x", "wg.y", "wg.z",
		"lid.x", "lid.y", "lid.z", "gid.x", "gid.y", "gid.z", "lidx"]

	var specs: Array[Dictionary] = []
	specs.resize(total_invocations * 13)
	for gz in nwg_z * ls_z:
		for gy in nwg_y * ls_y:
			for gx in nwg_x * ls_x:
				var slot := (gz * 6 + gy) * 8 + gx
				var wgx := gx / ls_x
				var wgy := gy / ls_y
				var wgz := gz / ls_z
				var lx := gx % ls_x
				var ly := gy % ls_y
				var lz := gz % ls_z
				var lidx := lz * (ls_x * ls_y) + ly * ls_x + lx
				var vals := [nwg_x, nwg_y, nwg_z, wgx, wgy, wgz, lx, ly, lz, gx, gy, gz, lidx]
				for f in 13:
					specs[slot * 13 + f] = _spec("g(%d,%d,%d).%s" % [gx, gy, gz, fields[f]], "u32", vals[f])

	var shader := _load_shader("res://builtins.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var out_buf := _keep(_rd.storage_buffer_create(specs.size() * 4, _zero_bytes(specs.size() * 4)))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, out_buf)], shader, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, nwg_x, nwg_y, nwg_z)
	_rd.compute_list_end()

	_expect_buffer_specs(out_buf, specs)


# 12. control_flow
func _check_control_flow() -> void:
	var inp := _zero_bytes(192)
	inp.encode_s32(0, 6) # outer_n
	inp.encode_s32(4, 2) # skip_i
	inp.encode_s32(8, 5) # stop_i
	inp.encode_s32(12, 6) # inner_n
	inp.encode_s32(16, 1) # skip_j
	inp.encode_s32(20, 4) # stop_j
	inp.encode_s32(24, 10) # do_a_start
	inp.encode_s32(28, 5) # do_a_limit
	inp.encode_s32(32, 1) # do_b_start
	inp.encode_s32(36, 16) # do_b_limit
	var sw_in := [1, 2, 3, 99]
	for i in 4:
		inp.encode_s32(40 + i * 4, sw_in[i])
	var ret_in := [-5, 10, 200]
	for i in 3:
		inp.encode_s32(56 + i * 4, ret_in[i])
	var arr_in := [7, -3, 15, 4]
	for i in 4:
		inp.encode_s32(68 + i * 4, arr_in[i])
	inp.encode_s32(84, 50) # acc_init
	inp.encode_s32(88, 9) # pair_x
	inp.encode_float(92, 3.25) # pair_y
	inp.encode_s32(96, 8) # cond_a
	inp.encode_s32(100, 3) # cond_b
	# t_va at 112, t_vb at 128
	var t_va := [1.5, -2.5, 3.5, -4.5]
	var t_vb := [10.0, 20.0, 30.0, 40.0]
	for i in 4:
		inp.encode_float(112 + i * 4, t_va[i])
		inp.encode_float(128 + i * 4, t_vb[i])
	# t_iva at 144, t_ivb at 160
	var t_iva := [11, 22, 33]
	var t_ivb := [-7, -8, -9]
	for i in 3:
		inp.encode_s32(144 + i * 4, t_iva[i])
		inp.encode_s32(160 + i * 4, t_ivb[i])
	# sc_false at 172, sc_true at 176
	inp.encode_s32(172, 0)
	inp.encode_s32(176, 1)

	# Expected nested loop sum/count: i in {0, 1, 3, 4}, j in {0, 2, 3}.
	var loop_sum := 0
	var loop_cnt := 0
	for i in [0, 1, 3, 4]:
		for j in [0, 2, 3]:
			loop_sum += i * 100 + j
			loop_cnt += 1

	var specs: Array[Dictionary] = []
	_add_s32(specs, "nested_sum", loop_sum)
	_add_s32(specs, "nested_cnt", loop_cnt)
	_add_s32(specs, "do_once_val", 13)
	_add_s32(specs, "do_once_iters", 1)
	_add_s32(specs, "do_multi_val", 16)
	_add_s32(specs, "do_multi_iters", 4)
	_add_s32(specs, "switch_1_fall", 30)
	_add_s32(specs, "switch_2", 20)
	_add_s32(specs, "switch_3_fall_def", 107)
	_add_s32(specs, "switch_default", 7)
	_add_s32(specs, "ret_neg", -100)
	_add_s32(specs, "ret_loop_early", 4)
	_add_s32(specs, "ret_fallthrough", 999)
	# process_arr: sum = 7-3+15+4 = 23, arr[0] becomes 107 locally, return 23+107 = 130, acc = 50+23 = 73, max = 15, caller arr[0] unchanged = 7.
	_add_s32(specs, "arr_ret", 130)
	_add_s32(specs, "arr_inout_acc", 73)
	_add_s32(specs, "arr_out_max", 15)
	_add_s32(specs, "arr_byval_unchanged", 7)
	# make_pair(9, 3.25) -> a=28, b=6.0, c=(7, 14).
	_add_s32(specs, "pair.a", 28)
	_add_f32(specs, "pair.b", 6.0)
	_add_s32(specs, "pair.c.x", 7)
	_add_s32(specs, "pair.c.y", 14)
	for i in 4:
		_add_f32(specs, "tern_true[%d]" % i, t_va[i])
	for i in 4:
		_add_f32(specs, "tern_false[%d]" % i, t_vb[i])
	for i in 3:
		_add_s32(specs, "tern_ivec[%d]" % i, t_ivb[i])
	# Short-circuit: r0=false (cnt=0), r1=true (cnt=1), r2=true (cnt=1), r3=true (cnt=2).
	_add_u32(specs, "sc_and_skip_res", 0)
	_add_s32(specs, "sc_and_skip_cnt", 0)
	_add_u32(specs, "sc_and_eval_res", 1)
	_add_s32(specs, "sc_and_eval_cnt", 1)
	_add_u32(specs, "sc_or_skip_res", 1)
	_add_s32(specs, "sc_or_skip_cnt", 1)
	_add_u32(specs, "sc_or_eval_res", 1)
	_add_s32(specs, "sc_or_eval_cnt", 2)

	var out_buf := _dispatch_simple("res://control_flow.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 13. vectors
func _check_vectors() -> void:
	var inp := _zero_bytes(192)
	# v4 at 0
	inp.encode_float(0, 1.0)
	inp.encode_float(4, 2.0)
	inp.encode_float(8, 3.0)
	inp.encode_float(12, 4.0)
	# v2 at 16
	inp.encode_float(16, 10.0)
	inp.encode_float(20, 20.0)
	# iv4 at 32
	inp.encode_s32(32, 100)
	inp.encode_s32(36, 200)
	inp.encode_s32(40, 300)
	inp.encode_s32(44, 400)
	# iv3 at 48
	inp.encode_s32(48, -10)
	inp.encode_s32(52, -20)
	inp.encode_s32(56, -30)
	# ua at 64, ub at 80, u_lo at 96, u_hi at 112
	var ua := [0x80000001, 5, 100, 0xFFFFFFFF]
	var ub := [10, 5, 0x80000000, 0xFFFFFFFE]
	var u_lo := [1, 2, 3, 4]
	var u_hi := [10, 20, 30, 40]
	for i in 4:
		inp.encode_u32(64 + i * 4, ua[i])
		inp.encode_u32(80 + i * 4, ub[i])
		inp.encode_u32(96 + i * 4, u_lo[i])
		inp.encode_u32(112 + i * 4, u_hi[i])
	# Scalars at 128..183
	inp.encode_s32(128, 1) # idx_r0
	inp.encode_s32(132, 3) # idx_r1
	inp.encode_s32(136, 2) # idx_w0
	inp.encode_s32(140, 0) # idx_w1
	inp.encode_float(144, -7.5) # w_val0
	inp.encode_float(148, 8.25) # w_val1
	inp.encode_s32(152, 2) # u_idx_r
	inp.encode_s32(156, 1) # u_idx_w
	inp.encode_u32(160, 0xDEADC0DE) # u_wval
	inp.encode_s32(164, 1) # lut_fi0 -> -2.5
	inp.encode_s32(168, 4) # lut_fi1 -> 5.5
	inp.encode_s32(172, 2) # lut_v2i -> (-4.0, 0.5)
	inp.encode_s32(176, 2) # lut_ui0 -> 0x80000003
	inp.encode_s32(180, 4) # lut_ui1 -> 0xFEDCBA98

	var specs: Array[Dictionary] = []
	# v = (1,2,3,4) -> v.zx=(10,20) => (20,2,10,4) -> v.wy=v.xz+(0.5,-0.5)=(20.5,9.5) => (20, 9.5, 10, 20.5)
	_add_f32(specs, "swiz_v.x", 20.0)
	_add_f32(specs, "swiz_v.y", 9.5)
	_add_f32(specs, "swiz_v.z", 10.0)
	_add_f32(specs, "swiz_v.w", 20.5)
	# iv = (100,200,300,400); iv.bgr = (-10,-20,-30) => (-30,-20,-10,400)
	_add_s32(specs, "swiz_iv.x", -30)
	_add_s32(specs, "swiz_iv.y", -20)
	_add_s32(specs, "swiz_iv.z", -10)
	_add_s32(specs, "swiz_iv.w", 400)

	# Dynamic reads of v[1]=9.5, v[3]=20.5
	_add_f32(specs, "dyn_read_0", 9.5)
	_add_f32(specs, "dyn_read_1", 20.5)
	# vw = (1,2,3,4); vw[2]=-7.5; vw[0]+=8.25 => (9.25, 2.0, -7.5, 4.0)
	_add_f32(specs, "dyn_write_v.x", 9.25)
	_add_f32(specs, "dyn_write_v.y", 2.0)
	_add_f32(specs, "dyn_write_v.z", -7.5)
	_add_f32(specs, "dyn_write_v.w", 4.0)
	# uw = ua; ur = ua[2] = 100; uw[1] = 0xDEADC0DE
	_add_u32(specs, "dyn_read_u", 100)
	_add_u32(specs, "dyn_write_u.x", 0x80000001)
	_add_u32(specs, "dyn_write_u.y", 0xDEADC0DE)
	_add_u32(specs, "dyn_write_u.z", 100)
	_add_u32(specs, "dyn_write_u.w", 0xFFFFFFFF)

	# lessThan(ua, ub) = (false, false, true, false)
	# equal(ua, ub) = (false, true, false, false)
	# not(lt) = (true, true, false, true)
	for i in 4:
		var lt_v := 1.0 if ua[i] < ub[i] else 0.0
		_add_f32(specs, "bvec_lt[%d]" % i, lt_v)
	for i in 4:
		var eq_v := 1.0 if ua[i] == ub[i] else 0.0
		_add_f32(specs, "bvec_eq[%d]" % i, eq_v)
	for i in 4:
		var nlt_v := 0.0 if ua[i] < ub[i] else 1.0
		_add_f32(specs, "bvec_not_lt[%d]" % i, nlt_v)

	_add_u32(specs, "any_lt", 1)
	_add_u32(specs, "all_lt", 0)
	_add_u32(specs, "any_false", 0)
	_add_u32(specs, "all_true", 1)

	_add_f32(specs, "lut_f0", -2.5)
	_add_f32(specs, "lut_f1", 5.5)
	_add_f32(specs, "lut_v2.x", -4.0)
	_add_f32(specs, "lut_v2.y", 0.5)
	_add_u32(specs, "lut_u0", 0x80000003)
	_add_u32(specs, "lut_u1", 0xFEDCBA98)

	var out_buf := _dispatch_simple("res://vectors.glsl", inp, specs.size() * 4)
	_expect_buffer_specs(out_buf, specs)


# 14. texture_functions
func _tex2d_val(mip: int, x: int, y: int) -> float:
	return float(mip * 100 + y * 10 + x + 1)


func _texarr_val(layer: int, mip: int, x: int, y: int) -> float:
	return float(1000 + layer * 100 + mip * 50 + y * 10 + x + 1)


func _check_texture_functions() -> void:
	if not _rd.texture_is_format_supported_for_usage(RenderingDevice.DATA_FORMAT_R32_SFLOAT, SAMPLE_UPLOAD):
		_current_skip = "R32_SFLOAT"
		return

	# 8x8 R32_SFLOAT with 4 mips (8x8, 4x4, 2x2, 1x1).
	var tex2d_bytes := PackedByteArray()
	tex2d_bytes.resize((64 + 16 + 4 + 1) * 4)
	var off := 0
	for mip in 4:
		var dim := 8 >> mip
		for y in dim:
			for x in dim:
				tex2d_bytes.encode_float(off, _tex2d_val(mip, x, y))
				off += 4

	var fmt2d := RDTextureFormat.new()
	fmt2d.width = 8
	fmt2d.height = 8
	fmt2d.mipmaps = 4
	fmt2d.format = RenderingDevice.DATA_FORMAT_R32_SFLOAT
	fmt2d.usage_bits = SAMPLE_UPLOAD
	var tex2d := _keep(_rd.texture_create(fmt2d, RDTextureView.new(), [tex2d_bytes]))

	# 4x4 R32_SFLOAT 2D array with 3 layers and 2 mips (4x4, 2x2).
	var arr_layers: Array[PackedByteArray] = []
	for layer in 3:
		var lb := PackedByteArray()
		lb.resize((16 + 4) * 4)
		var loff := 0
		for mip in 2:
			var dim := 4 >> mip
			for y in dim:
				for x in dim:
					lb.encode_float(loff, _texarr_val(layer, mip, x, y))
					loff += 4
		arr_layers.append(lb)

	var fmt_arr := RDTextureFormat.new()
	fmt_arr.texture_type = RenderingDevice.TEXTURE_TYPE_2D_ARRAY
	fmt_arr.width = 4
	fmt_arr.height = 4
	fmt_arr.mipmaps = 2
	fmt_arr.array_layers = 3
	fmt_arr.format = RenderingDevice.DATA_FORMAT_R32_SFLOAT
	fmt_arr.usage_bits = SAMPLE_UPLOAD
	var tex_arr := _keep(_rd.texture_create(fmt_arr, RDTextureView.new(), arr_layers))

	var sampler := _nearest_sampler()

	var inp := _zero_bytes(224)
	# fetch_c0..c3 (0..31)
	inp.encode_s32(0, 5); inp.encode_s32(4, 3) # mip 0: (5, 3)
	inp.encode_s32(8, 2); inp.encode_s32(12, 1) # mip 1: (2, 1)
	inp.encode_s32(16, 1); inp.encode_s32(20, 0) # mip 2: (1, 0)
	inp.encode_s32(24, 0); inp.encode_s32(28, 0) # mip 3: (0, 0)
	# offset_c0..c1 (32..47): shader adds ivec2(2, -1) and ivec2(-1, 1)
	inp.encode_s32(32, 3); inp.encode_s32(36, 4) # + (2,-1) -> (5, 3) at mip 0
	inp.encode_s32(40, 2); inp.encode_s32(44, 1) # + (-1,1) -> (1, 2) at mip 1
	# mips[4] (48..63)
	for i in 4:
		inp.encode_s32(48 + i * 4, i)
	# lod_uv0..uv3 (64..95) at exact texel centers: (x + 0.5) / dim
	inp.encode_float(64, (6.0 + 0.5) / 8.0); inp.encode_float(68, (2.0 + 0.5) / 8.0) # mip 0: (6, 2)
	inp.encode_float(72, (3.0 + 0.5) / 4.0); inp.encode_float(76, (2.0 + 0.5) / 4.0) # mip 1: (3, 2)
	inp.encode_float(80, (0.0 + 0.5) / 2.0); inp.encode_float(84, (1.0 + 0.5) / 2.0) # mip 2: (0, 1)
	inp.encode_float(88, 0.5); inp.encode_float(92, 0.5) # mip 3: (0, 0)
	# lods[4] (96..111)
	for i in 4:
		inp.encode_float(96 + i * 4, float(i))
	# gather_uv (112..119): midpoint of 2x2 quad (2..3, 3..4) = (3/8, 4/8)
	inp.encode_float(112, 3.0 / 8.0); inp.encode_float(116, 4.0 / 8.0)
	# lod_off_uv0 (120..127): base (4, 1) at mip 0 + (-1, 2) -> (3, 3)
	inp.encode_float(120, (4.0 + 0.5) / 8.0); inp.encode_float(124, (1.0 + 0.5) / 8.0)
	# lod_off_uv1 (128..135): base (1, 2) at mip 1 + (1, -1) -> (2, 1)
	inp.encode_float(128, (1.0 + 0.5) / 4.0); inp.encode_float(132, (2.0 + 0.5) / 4.0)
	# arr_c0..c3 (ivec3 at 144, 160, 176, 192)
	inp.encode_s32(144, 1); inp.encode_s32(148, 2); inp.encode_s32(152, 0) # layer 0, mip 0: (1, 2)
	inp.encode_s32(160, 3); inp.encode_s32(164, 0); inp.encode_s32(168, 1) # layer 1, mip 0: (3, 0)
	inp.encode_s32(176, 2); inp.encode_s32(180, 3); inp.encode_s32(184, 2) # layer 2, mip 0: (2, 3)
	inp.encode_s32(192, 1); inp.encode_s32(196, 1); inp.encode_s32(200, 2) # layer 2, mip 1: (1, 1)
	# arr_mip0 (204), arr_mip1 (208)
	inp.encode_s32(204, 0)
	inp.encode_s32(208, 1)

	var specs: Array[Dictionary] = []
	_add_f32(specs, "texelFetch_m0", _tex2d_val(0, 5, 3))
	_add_f32(specs, "texelFetch_m1", _tex2d_val(1, 2, 1))
	_add_f32(specs, "texelFetch_m2", _tex2d_val(2, 1, 0))
	_add_f32(specs, "texelFetch_m3", _tex2d_val(3, 0, 0))

	_add_f32(specs, "texelFetchOffset_m0", _tex2d_val(0, 5, 3))
	_add_f32(specs, "texelFetchOffset_m1", _tex2d_val(1, 1, 2))

	for m in 4:
		var dim := 8 >> m
		_add_s32(specs, "texSize_m%d.x" % m, dim)
		_add_s32(specs, "texSize_m%d.y" % m, dim)

	_add_s32(specs, "queryLevels_2d", 4)

	_add_f32(specs, "textureLod_m0", _tex2d_val(0, 6, 2))
	_add_f32(specs, "textureLod_m1", _tex2d_val(1, 3, 2))
	_add_f32(specs, "textureLod_m2", _tex2d_val(2, 0, 1))
	_add_f32(specs, "textureLod_m3", _tex2d_val(3, 0, 0))

	# GLSL textureGather component order: x=(i0,j1), y=(i1,j1), z=(i1,j0), w=(i0,j0).
	_add_f32(specs, "gather.x_i0j1", _tex2d_val(0, 2, 4))
	_add_f32(specs, "gather.y_i1j1", _tex2d_val(0, 3, 4))
	_add_f32(specs, "gather.z_i1j0", _tex2d_val(0, 3, 3))
	_add_f32(specs, "gather.w_i0j0", _tex2d_val(0, 2, 3))

	_add_f32(specs, "textureLodOffset_m0", _tex2d_val(0, 3, 3))
	_add_f32(specs, "textureLodOffset_m1", _tex2d_val(1, 2, 1))

	_add_f32(specs, "arr_fetch_l0", _texarr_val(0, 0, 1, 2))
	_add_f32(specs, "arr_fetch_l1", _texarr_val(1, 0, 3, 0))
	_add_f32(specs, "arr_fetch_l2", _texarr_val(2, 0, 2, 3))
	_add_f32(specs, "arr_fetch_l2_m1", _texarr_val(2, 1, 1, 1))

	_add_s32(specs, "arr_size_m0.x", 4)
	_add_s32(specs, "arr_size_m0.y", 4)
	_add_s32(specs, "arr_size_m0.z", 3)
	_add_s32(specs, "arr_size_m1.x", 2)
	_add_s32(specs, "arr_size_m1.y", 2)
	_add_s32(specs, "arr_size_m1.z", 3)

	_add_s32(specs, "queryLevels_arr", 2)

	var shader := _load_shader("res://texture_functions.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var in_buf := _keep(_rd.storage_buffer_create(inp.size(), inp))
	var out_buf := _keep(_rd.storage_buffer_create(specs.size() * 4, _zero_bytes(specs.size() * 4)))
	var uset := _keep(_rd.uniform_set_create([
		_uniform_sampler_tex(0, sampler, tex2d),
		_uniform_sampler_tex(1, sampler, tex_arr),
		_uniform_storage_buffer(2, in_buf),
		_uniform_storage_buffer(3, out_buf),
	], shader, 0))
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	_expect_buffer_specs(out_buf, specs)
