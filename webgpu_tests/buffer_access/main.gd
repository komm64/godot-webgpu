extends Node
## RenderingDevice buffer ordering checks: CPU updates, GPU writes/reads,
## copies, clears, indirect arguments, and async readbacks.

const COLOR_TARGET_USAGE := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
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
var _next_frame_fn := Callable()

# State carried across frames for gpu_write_next_frame_update.
var _cross_frame_src := RID()
var _cross_frame_dst := RID()
var _cross_frame_expected := PackedByteArray()


func _ready() -> void:
	if RenderingServer.get_rendering_device() == null:
		print("Buffer access check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "gpu_write_then_partial_update", "fn": _check_gpu_write_then_partial_update},
		{"name": "update_then_gpu_add_then_update", "fn": _check_update_then_gpu_add_then_update},
		{"name": "gpu_write_next_frame_update", "fn": _check_gpu_write_next_frame_update},
		{"name": "uniform_buffer_between_dispatches", "fn": _check_uniform_buffer_between_dispatches},
		{"name": "uniform_buffer_between_draws", "fn": _check_uniform_buffer_between_draws},
		{"name": "vertex_and_index_update", "fn": _check_vertex_and_index_update},
		{"name": "compute_written_vertices", "fn": _check_compute_written_vertices},
		{"name": "indirect_dispatch", "fn": _check_indirect_dispatch},
		{"name": "indirect_draw", "fn": _check_indirect_draw},
		{"name": "read_ranges", "fn": _check_read_ranges},
		{"name": "copy_chain", "fn": _check_copy_chain},
		{"name": "two_reads_one_frame", "fn": _check_two_reads_one_frame},
		{"name": "large_update", "fn": _check_large_update},
	]

	for check in checks:
		_current_name = check["name"]
		_current_error = ""
		_current_skip = ""
		_pending = 0
		_expected_count = 0
		_check_done = false
		_next_frame_fn = Callable()
		_cross_frame_src = RID()
		_cross_frame_dst = RID()
		_cross_frame_expected = PackedByteArray()

		RenderingServer.call_on_render_thread(_run_check.bind(check["fn"]))
		while not _check_done:
			await RenderingServer.frame_post_draw
			if _next_frame_fn.is_valid():
				var continuation := _next_frame_fn
				_next_frame_fn = Callable()
				RenderingServer.call_on_render_thread(_run_continuation.bind(continuation))
		RenderingServer.call_on_render_thread(_release_resources)
		await RenderingServer.frame_post_draw

	if _failed_checks.is_empty():
		print("Buffer access check: passed")
	else:
		print("Buffer access check: FAILED (%s)" % ", ".join(_failed_checks))

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func _run_check(fn: Callable) -> void:
	_rd = RenderingServer.get_rendering_device()
	fn.call()
	if _next_frame_fn.is_valid():
		return
	if _current_skip.is_empty() and _expected_count == 0 and _current_error.is_empty():
		_record_error("no readback queued", "at least one readback")
	if _pending == 0:
		call_deferred("_finish_check")


func _run_continuation(fn: Callable) -> void:
	fn.call()
	if _next_frame_fn.is_valid():
		return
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


func _expect_bytes(tex: RID, expected: PackedByteArray, layer: int = 0, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, layer, _on_bytes_readback.bind(expected, tag))
	if err != OK:
		_pending -= 1
		_record_error("texture readback error %d" % err, "OK")


func _expect_buffer_bytes(buf: RID, expected: PackedByteArray, tag: String = "", offset: int = 0, size: int = 0) -> void:
	if not buf.is_valid():
		_record_error("invalid buffer", "valid buffer")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.buffer_get_data_async(buf, _on_bytes_readback.bind(expected, tag), offset, size)
	if err != OK:
		_pending -= 1
		_record_error("buffer readback error %d" % err, "OK")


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


func _color_target_4x4() -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = 4
	fmt.height = 4
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.usage_bits = COLOR_TARGET_USAGE
	return _keep(_rd.texture_create(fmt, RDTextureView.new()))


func _repeat_rgba(r: int, g: int, b: int, a: int, count: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(count * 4)
	for i in count:
		out[i * 4 + 0] = r
		out[i * 4 + 1] = g
		out[i * 4 + 2] = b
		out[i * 4 + 3] = a
	return out


func _push_u32_4(a: int, b: int, c: int = 0, d: int = 0) -> PackedByteArray:
	var pc := PackedByteArray()
	pc.resize(16)
	pc.encode_u32(0, a)
	pc.encode_u32(4, b)
	pc.encode_u32(8, c)
	pc.encode_u32(12, d)
	return pc


func _make_u32_bytes(values: Array[int]) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(values.size() * 4)
	for i in values.size():
		out.encode_u32(i * 4, values[i])
	return out


func _make_ubo_uvec4(a: int, b: int, c: int, d: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(64)
	out.fill(0)
	out.encode_u32(0, a)
	out.encode_u32(4, b)
	out.encode_u32(8, c)
	out.encode_u32(12, d)
	return out


func _make_ubo_color(r: int, g: int, b: int, a: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(64)
	out.fill(0)
	out.encode_float(0, r / 255.0)
	out.encode_float(4, g / 255.0)
	out.encode_float(8, b / 255.0)
	out.encode_float(12, a / 255.0)
	return out


func _encode_vertex(buf: PackedByteArray, vertex_index: int, x: float, y: float, r: int, g: int, b: int, a: int) -> void:
	var base := vertex_index * 32
	buf.encode_float(base + 0, x)
	buf.encode_float(base + 4, y)
	buf.encode_float(base + 8, 0.0)
	buf.encode_float(base + 12, 1.0)
	buf.encode_float(base + 16, r / 255.0)
	buf.encode_float(base + 20, g / 255.0)
	buf.encode_float(base + 24, b / 255.0)
	buf.encode_float(base + 28, a / 255.0)


func _create_pos_color_vertex_format() -> int:
	var pos_attr := RDVertexAttribute.new()
	pos_attr.location = 0
	pos_attr.format = RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT
	pos_attr.offset = 0
	pos_attr.stride = 32
	pos_attr.frequency = RenderingDevice.VERTEX_FREQUENCY_VERTEX

	var col_attr := RDVertexAttribute.new()
	col_attr.location = 1
	col_attr.format = RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT
	col_attr.offset = 16
	col_attr.stride = 32
	col_attr.frequency = RenderingDevice.VERTEX_FREQUENCY_VERTEX

	return _rd.vertex_format_create([pos_attr, col_attr])


func _create_simple_render_pipeline(shader: RID, fb_format: int, vertex_format: int) -> RID:
	var raster := RDPipelineRasterizationState.new()
	raster.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED

	var multisample := RDPipelineMultisampleState.new()
	var depth_stencil := RDPipelineDepthStencilState.new()
	var blend := RDPipelineColorBlendState.new()
	blend.attachments = [RDPipelineColorBlendStateAttachment.new()]

	return _keep(_rd.render_pipeline_create(
		shader,
		fb_format,
		vertex_format,
		RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		raster,
		multisample,
		depth_stencil,
		blend
	))


# 1. Compute writes the whole storage buffer, then buffer_update of 4 bytes in the middle.
func _check_gpu_write_then_partial_update() -> void:
	var count := 16
	var init := PackedByteArray()
	init.resize(count * 4)
	init.fill(0)
	var buf := _keep(_rd.storage_buffer_create(count * 4, init))

	var shader := _load_shader("res://fill_pattern.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, buf)], shader, 0))
	var pc := _push_u32_4(0x1000, 0x11)

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_set_push_constant(cl, pc, pc.size())
	_rd.compute_list_dispatch(cl, count, 1, 1)
	_rd.compute_list_end()

	var patch := _make_u32_bytes([0xdeadbeef])
	_rd.buffer_update(buf, 24, 4, patch)

	var expected := PackedByteArray()
	expected.resize(count * 4)
	for i in count:
		expected.encode_u32(i * 4, 0x1000 + i * 0x11)
	expected.encode_u32(24, 0xdeadbeef)

	_expect_buffer_bytes(buf, expected)


# 2. buffer_update of all, compute adds 1, buffer_update of first half, compute adds 1 again.
func _check_update_then_gpu_add_then_update() -> void:
	var count := 16
	var init := PackedByteArray()
	init.resize(count * 4)
	init.fill(0)
	var buf := _keep(_rd.storage_buffer_create(count * 4, init))

	var full_data := PackedByteArray()
	full_data.resize(count * 4)
	for i in count:
		full_data.encode_u32(i * 4, 100 + i * 7)
	_rd.buffer_update(buf, 0, full_data.size(), full_data)

	var shader := _load_shader("res://add_one.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, buf)], shader, 0))

	var cl1 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl1, pipe)
	_rd.compute_list_bind_uniform_set(cl1, uset, 0)
	_rd.compute_list_dispatch(cl1, count, 1, 1)
	_rd.compute_list_end()

	var first_half := PackedByteArray()
	first_half.resize((count / 2) * 4)
	for i in count / 2:
		first_half.encode_u32(i * 4, 500 + i * 13)
	_rd.buffer_update(buf, 0, first_half.size(), first_half)

	var cl2 := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl2, pipe)
	_rd.compute_list_bind_uniform_set(cl2, uset, 0)
	_rd.compute_list_dispatch(cl2, count, 1, 1)
	_rd.compute_list_end()

	var expected := PackedByteArray()
	expected.resize(count * 4)
	for i in count / 2:
		expected.encode_u32(i * 4, 500 + i * 13 + 1)
	for i in range(count / 2, count):
		expected.encode_u32(i * 4, 100 + i * 7 + 2)

	_expect_buffer_bytes(buf, expected)


# 3. Frame 1: compute writes buffer. Frame 2: buffer_update 4 bytes, compute copies to second buffer.
func _check_gpu_write_next_frame_update() -> void:
	var count := 16
	var zeros := PackedByteArray()
	zeros.resize(count * 4)
	zeros.fill(0)

	_cross_frame_src = _keep(_rd.storage_buffer_create(count * 4, zeros))
	_cross_frame_dst = _keep(_rd.storage_buffer_create(count * 4, zeros))

	var shader := _load_shader("res://fill_pattern.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, _cross_frame_src)], shader, 0))
	var pc := _push_u32_4(0x2000, 0x13)

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_set_push_constant(cl, pc, pc.size())
	_rd.compute_list_dispatch(cl, count, 1, 1)
	_rd.compute_list_end()

	_cross_frame_expected = PackedByteArray()
	_cross_frame_expected.resize(count * 4)
	for i in count:
		_cross_frame_expected.encode_u32(i * 4, 0x2000 + i * 0x13)
	_cross_frame_expected.encode_u32(16, 0xcafebabe)

	_next_frame_fn = _check_gpu_write_next_frame_update_frame2


func _check_gpu_write_next_frame_update_frame2() -> void:
	var count := 16
	var patch := _make_u32_bytes([0xcafebabe])
	_rd.buffer_update(_cross_frame_src, 16, 4, patch)

	var copy_shader := _load_shader("res://copy_buf.glsl")
	var copy_pipe := _keep(_rd.compute_pipeline_create(copy_shader))
	var copy_uset := _keep(_rd.uniform_set_create([
		_uniform_storage_buffer(0, _cross_frame_src),
		_uniform_storage_buffer(1, _cross_frame_dst),
	], copy_shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, copy_pipe)
	_rd.compute_list_bind_uniform_set(cl, copy_uset, 0)
	_rd.compute_list_dispatch(cl, count, 1, 1)
	_rd.compute_list_end()

	_expect_buffer_bytes(_cross_frame_dst, _cross_frame_expected)


# 4. One uniform buffer updated between three dispatches in one frame (separate compute lists).
func _check_uniform_buffer_between_dispatches() -> void:
	var ubo := _keep(_rd.uniform_buffer_create(64, _make_ubo_uvec4(0x101, 0x102, 0x103, 0x104)))
	var out_init := PackedByteArray()
	out_init.resize(64)
	out_init.fill(0)
	var out_buf := _keep(_rd.storage_buffer_create(64, out_init))

	var shader := _load_shader("res://ubo_append.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([
		_uniform_uniform_buffer(0, ubo),
		_uniform_storage_buffer(1, out_buf),
	], shader, 0))

	var updates: Array[PackedByteArray] = [
		_make_ubo_uvec4(0x101, 0x102, 0x103, 0x104),
		_make_ubo_uvec4(0x205, 0x206, 0x207, 0x208),
		_make_ubo_uvec4(0x309, 0x30a, 0x30b, 0x30c),
	]

	for pass_idx in 3:
		if pass_idx > 0:
			_rd.buffer_update(ubo, 0, 64, updates[pass_idx])
		var cl := _rd.compute_list_begin()
		_rd.compute_list_bind_compute_pipeline(cl, pipe)
		_rd.compute_list_bind_uniform_set(cl, uset, 0)
		_rd.compute_list_dispatch(cl, 1, 1, 1)
		_rd.compute_list_end()

	var expected := PackedByteArray()
	expected.resize(64)
	expected.fill(0)
	expected.encode_u32(0, 3)
	expected.encode_u32(16, 0x101)
	expected.encode_u32(20, 0x102)
	expected.encode_u32(24, 0x103)
	expected.encode_u32(28, 0x104)
	expected.encode_u32(32, 0x205)
	expected.encode_u32(36, 0x206)
	expected.encode_u32(40, 0x207)
	expected.encode_u32(44, 0x208)
	expected.encode_u32(48, 0x309)
	expected.encode_u32(52, 0x30a)
	expected.encode_u32(56, 0x30b)
	expected.encode_u32(60, 0x30c)

	_expect_buffer_bytes(out_buf, expected)


# 5. One uniform buffer updated between three draw lists on a 4x4 target each.
func _check_uniform_buffer_between_draws() -> void:
	var colors: Array[Array] = [
		[64, 128, 192, 255],
		[224, 32, 96, 255],
		[16, 240, 48, 255],
	]

	var ubo := _keep(_rd.uniform_buffer_create(64, _make_ubo_color(colors[0][0], colors[0][1], colors[0][2], colors[0][3])))
	var targets: Array[RID] = []
	var fbs: Array[RID] = []
	for _i in 3:
		var t := _color_target_4x4()
		targets.append(t)
		fbs.append(_keep(_rd.framebuffer_create([t])))

	var shader := _load_shader("res://ubo_draw.glsl")
	var pipe := _create_simple_render_pipeline(shader, _rd.framebuffer_get_format(fbs[0]), RenderingDevice.INVALID_FORMAT_ID)
	var uset := _keep(_rd.uniform_set_create([_uniform_uniform_buffer(0, ubo)], shader, 0))

	for i in 3:
		if i > 0:
			var c: Array = colors[i]
			_rd.buffer_update(ubo, 0, 64, _make_ubo_color(c[0], c[1], c[2], c[3]))
		var dl := _rd.draw_list_begin(fbs[i], RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 0)]), 1.0, 0)
		_rd.draw_list_bind_render_pipeline(dl, pipe)
		_rd.draw_list_bind_uniform_set(dl, uset, 0)
		_rd.draw_list_draw(dl, false, 1, 3)
		_rd.draw_list_end()

	for i in 3:
		var c: Array = colors[i]
		_expect_bytes(targets[i], _repeat_rgba(c[0], c[1], c[2], c[3], 16), 0, "draw%d" % i)


# 6. Vertex buffer and index buffer updated between two draw lists in one frame.
func _check_vertex_and_index_update() -> void:
	# 6 vertices (192 bytes): v0..v2 used by draw 0, v3..v5 used by draw 1.
	var verts_v1 := PackedByteArray()
	verts_v1.resize(6 * 32)
	verts_v1.fill(0)
	_encode_vertex(verts_v1, 0, -1.0, -1.0, 32, 64, 192, 255)
	_encode_vertex(verts_v1, 1, 3.0, -1.0, 32, 64, 192, 255)
	_encode_vertex(verts_v1, 2, -1.0, 3.0, 32, 64, 192, 255)
	_encode_vertex(verts_v1, 3, -1.0, -1.0, 255, 16, 16, 255)
	_encode_vertex(verts_v1, 4, 3.0, -1.0, 255, 16, 16, 255)
	_encode_vertex(verts_v1, 5, -1.0, 3.0, 255, 16, 16, 255)

	var idx_v1 := PackedByteArray()
	idx_v1.resize(64)
	idx_v1.fill(0)
	idx_v1.encode_u32(0, 0)
	idx_v1.encode_u32(4, 1)
	idx_v1.encode_u32(8, 2)

	var vbuf := _keep(_rd.vertex_buffer_create(verts_v1.size(), verts_v1))
	var ibuf := _keep(_rd.index_buffer_create(16, RenderingDevice.INDEX_BUFFER_FORMAT_UINT32, idx_v1))
	var vfmt := _create_pos_color_vertex_format()
	var va := _keep(_rd.vertex_array_create(6, vfmt, [vbuf, vbuf]))
	var ia := _keep(_rd.index_array_create(ibuf, 0, 3))

	var t0 := _color_target_4x4()
	var t1 := _color_target_4x4()
	var fb0 := _keep(_rd.framebuffer_create([t0]))
	var fb1 := _keep(_rd.framebuffer_create([t1]))

	var shader := _load_shader("res://vertex_draw.glsl")
	var pipe := _create_simple_render_pipeline(shader, _rd.framebuffer_get_format(fb0), vfmt)

	var dl0 := _rd.draw_list_begin(fb0, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 0)]), 1.0, 0)
	_rd.draw_list_bind_render_pipeline(dl0, pipe)
	_rd.draw_list_bind_vertex_array(dl0, va)
	_rd.draw_list_bind_index_array(dl0, ia)
	_rd.draw_list_draw(dl0, true, 1)
	_rd.draw_list_end()

	# Update vertices: v0..v2 become red (wrong if indices aren't updated), v3..v5 become green.
	var verts_v2 := PackedByteArray()
	verts_v2.resize(6 * 32)
	verts_v2.fill(0)
	_encode_vertex(verts_v2, 0, -1.0, -1.0, 240, 16, 16, 255)
	_encode_vertex(verts_v2, 1, 3.0, -1.0, 240, 16, 16, 255)
	_encode_vertex(verts_v2, 2, -1.0, 3.0, 240, 16, 16, 255)
	_encode_vertex(verts_v2, 3, -1.0, -1.0, 48, 208, 96, 255)
	_encode_vertex(verts_v2, 4, 3.0, -1.0, 48, 208, 96, 255)
	_encode_vertex(verts_v2, 5, -1.0, 3.0, 48, 208, 96, 255)

	var idx_v2 := PackedByteArray()
	idx_v2.resize(64)
	idx_v2.fill(0)
	idx_v2.encode_u32(0, 3)
	idx_v2.encode_u32(4, 4)
	idx_v2.encode_u32(8, 5)

	_rd.buffer_update(vbuf, 0, verts_v2.size(), verts_v2)
	_rd.buffer_update(ibuf, 0, idx_v2.size(), idx_v2)

	var dl1 := _rd.draw_list_begin(fb1, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 0)]), 1.0, 0)
	_rd.draw_list_bind_render_pipeline(dl1, pipe)
	_rd.draw_list_bind_vertex_array(dl1, va)
	_rd.draw_list_bind_index_array(dl1, ia)
	_rd.draw_list_draw(dl1, true, 1)
	_rd.draw_list_end()

	_expect_bytes(t0, _repeat_rgba(32, 64, 192, 255, 16), 0, "draw0")
	_expect_bytes(t1, _repeat_rgba(48, 208, 96, 255, 16), 0, "draw1")


# 7. Vertex buffer created with BUFFER_CREATION_AS_STORAGE_BIT, written by compute,
#    then drawn in the same frame. (Index buffers with BUFFER_CREATION_AS_STORAGE_BIT
#    cannot be bound as UNIFORM_TYPE_STORAGE_BUFFER in stock Godot 4.7.2.)
func _check_compute_written_vertices() -> void:
	var vinit := PackedByteArray()
	vinit.resize(3 * 32)
	vinit.fill(0)

	var vbuf := _keep(_rd.vertex_buffer_create(
		vinit.size(),
		vinit,
		RenderingDevice.BUFFER_CREATION_AS_STORAGE_BIT
	))

	var write_shader := _load_shader("res://write_verts.glsl")
	var write_pipe := _keep(_rd.compute_pipeline_create(write_shader))
	var write_uset := _keep(_rd.uniform_set_create([
		_uniform_storage_buffer(0, vbuf),
	], write_shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, write_pipe)
	_rd.compute_list_bind_uniform_set(cl, write_uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	var vfmt := _create_pos_color_vertex_format()
	var va := _keep(_rd.vertex_array_create(3, vfmt, [vbuf, vbuf]))

	var target := _color_target_4x4()
	var fb := _keep(_rd.framebuffer_create([target]))
	var draw_shader := _load_shader("res://vertex_draw.glsl")
	var draw_pipe := _create_simple_render_pipeline(draw_shader, _rd.framebuffer_get_format(fb), vfmt)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 0)]), 1.0, 0)
	_rd.draw_list_bind_render_pipeline(dl, draw_pipe)
	_rd.draw_list_bind_vertex_array(dl, va)
	_rd.draw_list_draw(dl, false, 1)
	_rd.draw_list_end()

	_expect_bytes(target, _repeat_rgba(80, 160, 240, 255, 16))


# 8. Indirect dispatch: variant A from compute, variant B from buffer_update changed between dispatches.
func _check_indirect_dispatch() -> void:
	var zeros := PackedByteArray()
	zeros.resize(64)
	zeros.fill(0)

	var count_shader := _load_shader("res://atomic_count.glsl")
	var count_pipe := _keep(_rd.compute_pipeline_create(count_shader))

	# Variant A: compute writes (2, 1, 1) into indirect buffer -> 2 * 4 = 8 invocations.
	var args_gpu := _keep(_rd.storage_buffer_create(64, zeros, RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT))
	var out_gpu := _keep(_rd.storage_buffer_create(64, zeros))

	var write_shader := _load_shader("res://write_indirect_dispatch.glsl")
	var write_pipe := _keep(_rd.compute_pipeline_create(write_shader))
	var write_uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, args_gpu)], write_shader, 0))

	var cl_write := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl_write, write_pipe)
	_rd.compute_list_bind_uniform_set(cl_write, write_uset, 0)
	_rd.compute_list_dispatch(cl_write, 1, 1, 1)
	_rd.compute_list_end()

	var count_uset_gpu := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, out_gpu)], count_shader, 0))
	var cl_gpu := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl_gpu, count_pipe)
	_rd.compute_list_bind_uniform_set(cl_gpu, count_uset_gpu, 0)
	_rd.compute_list_dispatch_indirect(cl_gpu, args_gpu, 0)
	_rd.compute_list_end()

	var expected_gpu := zeros.duplicate()
	expected_gpu.encode_u32(0, 8)
	for i in 8:
		expected_gpu.encode_u32((1 + i) * 4, 0x100 + i)
	_expect_buffer_bytes(out_gpu, expected_gpu, "gpu_args")

	# Variant B: buffer_update indirect args changed between two dispatches in the same frame.
	var args_cpu := _keep(_rd.storage_buffer_create(64, zeros, RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT))
	var out_a := _keep(_rd.storage_buffer_create(64, zeros))
	var out_b := _keep(_rd.storage_buffer_create(64, zeros))
	var uset_a := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, out_a)], count_shader, 0))
	var uset_b := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, out_b)], count_shader, 0))

	var args_1 := _make_u32_bytes([1, 1, 1])
	_rd.buffer_update(args_cpu, 0, args_1.size(), args_1)
	var cl_a := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl_a, count_pipe)
	_rd.compute_list_bind_uniform_set(cl_a, uset_a, 0)
	_rd.compute_list_dispatch_indirect(cl_a, args_cpu, 0)
	_rd.compute_list_end()

	var args_3 := _make_u32_bytes([3, 1, 1])
	_rd.buffer_update(args_cpu, 0, args_3.size(), args_3)
	var cl_b := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl_b, count_pipe)
	_rd.compute_list_bind_uniform_set(cl_b, uset_b, 0)
	_rd.compute_list_dispatch_indirect(cl_b, args_cpu, 0)
	_rd.compute_list_end()

	var expected_a := zeros.duplicate()
	expected_a.encode_u32(0, 4)
	for i in 4:
		expected_a.encode_u32((1 + i) * 4, 0x100 + i)

	var expected_b := zeros.duplicate()
	expected_b.encode_u32(0, 12)
	for i in 12:
		expected_b.encode_u32((1 + i) * 4, 0x100 + i)

	_expect_buffer_bytes(out_a, expected_a, "cpu_args_a")
	_expect_buffer_bytes(out_b, expected_b, "cpu_args_b")


# 9. draw_list_draw_indirect with arguments written by compute.
func _check_indirect_draw() -> void:
	var zeros := PackedByteArray()
	zeros.resize(64)
	zeros.fill(0)
	var args_buf := _keep(_rd.storage_buffer_create(64, zeros, RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT))

	var write_shader := _load_shader("res://write_indirect_draw.glsl")
	var write_pipe := _keep(_rd.compute_pipeline_create(write_shader))
	var write_uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, args_buf)], write_shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, write_pipe)
	_rd.compute_list_bind_uniform_set(cl, write_uset, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	var verts := PackedByteArray()
	verts.resize(3 * 32)
	verts.fill(0)
	_encode_vertex(verts, 0, -1.0, -1.0, 112, 48, 224, 255)
	_encode_vertex(verts, 1, 3.0, -1.0, 112, 48, 224, 255)
	_encode_vertex(verts, 2, -1.0, 3.0, 112, 48, 224, 255)

	var vbuf := _keep(_rd.vertex_buffer_create(verts.size(), verts))
	var vfmt := _create_pos_color_vertex_format()
	var va := _keep(_rd.vertex_array_create(3, vfmt, [vbuf, vbuf]))

	var target := _color_target_4x4()
	var fb := _keep(_rd.framebuffer_create([target]))
	var draw_shader := _load_shader("res://vertex_draw.glsl")
	var draw_pipe := _create_simple_render_pipeline(draw_shader, _rd.framebuffer_get_format(fb), vfmt)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color(0, 0, 0, 0)]), 1.0, 0)
	_rd.draw_list_bind_render_pipeline(dl, draw_pipe)
	_rd.draw_list_bind_vertex_array(dl, va)
	_rd.draw_list_draw_indirect(dl, false, args_buf, 0, 1, 16)
	_rd.draw_list_end()

	_expect_bytes(target, _repeat_rgba(112, 48, 224, 255, 16))


# 10. buffer_get_data_async with offset 12, size 20, and non-multiple-of-4 offset 7, size 13.
func _check_read_ranges() -> void:
	var count := 16
	var zeros := PackedByteArray()
	zeros.resize(count * 4)
	zeros.fill(0)
	var buf := _keep(_rd.storage_buffer_create(count * 4, zeros))

	var shader := _load_shader("res://fill_pattern.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, buf)], shader, 0))
	var pc := _push_u32_4(0x30000100, 0x01020304)

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_set_push_constant(cl, pc, pc.size())
	_rd.compute_list_dispatch(cl, count, 1, 1)
	_rd.compute_list_end()

	var full := PackedByteArray()
	full.resize(count * 4)
	for i in count:
		full.encode_u32(i * 4, 0x30000100 + i * 0x01020304)

	_expect_buffer_bytes(buf, full.slice(12, 32), "aligned_12_20", 12, 20)
	_expect_buffer_bytes(buf, full.slice(7, 20), "unaligned_7_13", 7, 13)


# 11. buffer_copy A->B, buffer_update A, buffer_copy A->C, buffer_clear part of B, in one frame.
func _check_copy_chain() -> void:
	var size := 128
	var a_init := PackedByteArray()
	var b_init := PackedByteArray()
	var c_init := PackedByteArray()
	a_init.resize(size)
	b_init.resize(size)
	c_init.resize(size)
	for i in size:
		a_init[i] = (0x10 + i * 3) & 0xff
		b_init[i] = (0x80 + i) & 0xff
		c_init[i] = (0xc0 + i) & 0xff

	var buf_a := _keep(_rd.storage_buffer_create(size, a_init))
	var buf_b := _keep(_rd.storage_buffer_create(size, b_init))
	var buf_c := _keep(_rd.storage_buffer_create(size, c_init))

	var patch := PackedByteArray()
	patch.resize(48)
	for i in 48:
		patch[i] = (0xa0 + i * 5) & 0xff

	_rd.buffer_copy(buf_a, buf_b, 0, 0, size)
	_rd.buffer_update(buf_a, 16, 48, patch)
	_rd.buffer_copy(buf_a, buf_c, 0, 0, size)
	_rd.buffer_clear(buf_b, 32, 32)

	var expected_a := a_init.duplicate()
	for i in 48:
		expected_a[16 + i] = patch[i]

	var expected_b := a_init.duplicate()
	for i in 32:
		expected_b[32 + i] = 0

	var expected_c := expected_a.duplicate()

	_expect_buffer_bytes(buf_a, expected_a, "A")
	_expect_buffer_bytes(buf_b, expected_b, "B")
	_expect_buffer_bytes(buf_c, expected_c, "C")


# 12. Queue buffer_get_data_async, then compute write, then second buffer_get_data_async in one frame.
func _check_two_reads_one_frame() -> void:
	var count := 16
	var old_data := PackedByteArray()
	old_data.resize(count * 4)
	for i in count:
		old_data.encode_u32(i * 4, 0x1100 + i * 0x17)

	var buf := _keep(_rd.storage_buffer_create(count * 4, old_data))

	_expect_buffer_bytes(buf, old_data, "before_write")

	var shader := _load_shader("res://fill_pattern.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, buf)], shader, 0))
	var pc := _push_u32_4(0x9900, 0x29)

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_set_push_constant(cl, pc, pc.size())
	_rd.compute_list_dispatch(cl, count, 1, 1)
	_rd.compute_list_end()

	var new_data := PackedByteArray()
	new_data.resize(count * 4)
	for i in count:
		new_data.encode_u32(i * 4, 0x9900 + i * 0x29)

	_expect_buffer_bytes(buf, new_data, "after_write")


# 13. 1 MiB storage buffer filled by buffer_update in 65536-byte chunks, summed by compute.
func _check_large_update() -> void:
	var total_bytes := 1024 * 1024
	var chunk_bytes := 65536
	var chunk_count := total_bytes / chunk_bytes
	var uints_per_chunk := chunk_bytes / 4

	var src_buf := _keep(_rd.storage_buffer_create(total_bytes))
	var out_init := PackedByteArray()
	out_init.resize(64)
	out_init.fill(0)
	var out_buf := _keep(_rd.storage_buffer_create(64, out_init))

	var chunk := PackedByteArray()
	chunk.resize(chunk_bytes)
	var expected_sum := 0

	for c in chunk_count:
		var chunk_seed := (c + 1) * 0x100003
		for i in uints_per_chunk:
			var val := (chunk_seed + i * 2654435761) & 0xffffffff
			chunk.encode_u32(i * 4, val)
			expected_sum = (expected_sum + val) & 0xffffffff
		_rd.buffer_update(src_buf, c * chunk_bytes, chunk_bytes, chunk)

	var shader := _load_shader("res://sum_u32.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([
		_uniform_storage_buffer(0, src_buf),
		_uniform_storage_buffer(1, out_buf),
	], shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 256, 1, 1)
	_rd.compute_list_end()

	var expected := PackedByteArray()
	expected.resize(64)
	expected.fill(0)
	expected.encode_u32(0, expected_sum)

	_expect_buffer_bytes(out_buf, expected)
