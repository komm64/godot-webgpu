extends Node
## RenderingDevice shader stage binding checks: mixed depth/plain sampling,
## shared storage buffers across vertex and fragment stages, unused storage images
## and buffers that are also bound to an unused binding.

const COLOR_ATT := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const DEPTH_SAMPLED := (
	RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
)
const STORAGE_TEX := RenderingDevice.TEXTURE_USAGE_STORAGE_BIT

var _rd: RenderingDevice
var _resources: Array[RID] = []
var _failed_checks: Array[String] = []
var _current_name := ""
var _current_error := ""
var _pending := 0
var _expected_count := 0
var _check_done := false


func _ready() -> void:
	if RenderingServer.get_rendering_device() == null:
		print("Shader stage check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "depth_plain_in_vertex", "fn": _check_depth_plain_in_vertex},
		{"name": "depth_plain_in_fragment", "fn": _check_depth_plain_in_fragment},
		{"name": "depth_both_in_fragment", "fn": _check_depth_both_in_fragment},
		{"name": "buffer_written_in_fragment", "fn": _check_buffer_written_in_fragment},
		{"name": "buffer_read_in_both", "fn": _check_buffer_read_in_both},
		{"name": "unused_image", "fn": _check_unused_image},
		{"name": "unused_buffer", "fn": _check_unused_buffer},
	]

	for check in checks:
		_current_name = check["name"]
		_current_error = ""
		_pending = 0
		_expected_count = 0
		_check_done = false
		RenderingServer.call_on_render_thread(_run_check.bind(check["fn"]))
		while not _check_done:
			await RenderingServer.frame_post_draw
		RenderingServer.call_on_render_thread(_release_resources)
		await RenderingServer.frame_post_draw

	if _failed_checks.is_empty():
		print("Shader stage check: passed")
	else:
		print("Shader stage check: FAILED (%s)" % ", ".join(_failed_checks))

	if not OS.has_feature("web"):
		get_tree().quit(0 if _failed_checks.is_empty() else 1)


func _run_check(fn: Callable) -> void:
	_rd = RenderingServer.get_rendering_device()
	fn.call()
	if _expected_count == 0 and _current_error.is_empty():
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


func _expect_bytes(tex: RID, expected: PackedByteArray, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, 0, _on_bytes_readback.bind(expected, tag))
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
	if _current_error.is_empty():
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


func _tex_2d(w: int, h: int, format: RenderingDevice.DataFormat, usage: int) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = w
	fmt.height = h
	fmt.format = format
	fmt.usage_bits = usage
	return _keep(_rd.texture_create(fmt, RDTextureView.new()))


func _rgba_fill(r: int, g: int, b: int, a: int, count: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(count * 4)
	for i in count:
		out[i * 4 + 0] = r
		out[i * 4 + 1] = g
		out[i * 4 + 2] = b
		out[i * 4 + 3] = a
	return out


func _nearest_sampler() -> RID:
	var state := RDSamplerState.new()
	state.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	return _keep(_rd.sampler_create(state))


func _compare_sampler() -> RID:
	var state := RDSamplerState.new()
	state.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	state.enable_compare = true
	state.compare_op = RenderingDevice.COMPARE_OP_GREATER
	return _keep(_rd.sampler_create(state))


func _uniform_texture(binding: int, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_TEXTURE
	u.binding = binding
	u.add_id(tex)
	return u


func _uniform_sampler(binding: int, samp: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER
	u.binding = binding
	u.add_id(samp)
	return u


func _uniform_storage_buffer(binding: int, buf: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	u.binding = binding
	u.add_id(buf)
	return u


func _uniform_image(binding: int, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
	u.binding = binding
	u.add_id(tex)
	return u


func _make_pipeline(shader: RID, fb_fmt: int) -> RID:
	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var bs := RDPipelineColorBlendState.new()
	bs.attachments.append(RDPipelineColorBlendStateAttachment.new())
	return _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), bs
	))


func _cleared_depth_tex(depth_value: float) -> RID:
	var depth_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_SAMPLED)
	var depth_fb := _keep(_rd.framebuffer_create([depth_tex]))
	_rd.draw_list_begin(depth_fb, RenderingDevice.DRAW_CLEAR_DEPTH, PackedColorArray(), depth_value, 0)
	_rd.draw_list_end()
	return depth_tex


func _run_depth_check(shader_path: String, expected: PackedByteArray) -> void:
	var depth_tex := _cleared_depth_tex(0.25)
	var color_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([color_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var shader := _load_shader(shader_path)
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt)
	var plain_samp := _nearest_sampler()
	var cmp_samp := _compare_sampler()
	var uset := _keep(_rd.uniform_set_create([
		_uniform_texture(0, depth_tex),
		_uniform_sampler(1, plain_samp),
		_uniform_sampler(2, cmp_samp),
	], shader, 0))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLACK]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(color_tex, expected)


# 1. Plain depth read in vertex, comparison sample in fragment.
func _check_depth_plain_in_vertex() -> void:
	_run_depth_check("res://depth_plain_in_vertex.glsl", _rgba_fill(64, 255, 0, 255, 16))


# 2. Comparison sample in vertex, plain depth read in fragment.
func _check_depth_plain_in_fragment() -> void:
	_run_depth_check("res://depth_plain_in_fragment.glsl", _rgba_fill(64, 255, 0, 255, 16))


# 3. Plain depth read in vertex, both plain and comparison in fragment.
func _check_depth_both_in_fragment() -> void:
	_run_depth_check("res://depth_both_in_fragment.glsl", _rgba_fill(64, 64, 255, 255, 16))


# 4. Storage buffer declared in both stages, written only in fragment.
func _check_buffer_written_in_fragment() -> void:
	var color_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([color_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var init := PackedByteArray()
	init.resize(16)
	init.fill(0)
	var buf := _keep(_rd.storage_buffer_create(16, init))

	var shader := _load_shader("res://buffer_written_in_fragment.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt)
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, buf)], shader, 0))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLACK]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	var expected := PackedByteArray()
	expected.resize(16)
	expected.encode_u32(0, 0x11223344)
	expected.encode_u32(4, 0x55667788)
	expected.encode_u32(8, 0x99aabbcc)
	expected.encode_u32(12, 0xdeadbeef)
	_expect_buffer_bytes(buf, expected)


# 5. Storage buffer declared without readonly in both stages, read by both.
func _check_buffer_read_in_both() -> void:
	var color_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([color_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var init := PackedFloat32Array([
		64.0 / 255.0, 128.0 / 255.0, 0.0, 0.0,
		0.0, 0.0, 192.0 / 255.0, 1.0,
	]).to_byte_array()
	var buf := _keep(_rd.storage_buffer_create(init.size(), init))

	var shader := _load_shader("res://buffer_read_in_both.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt)
	var uset := _keep(_rd.uniform_set_create([_uniform_storage_buffer(0, buf)], shader, 0))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLACK]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(color_tex, _rgba_fill(64, 128, 192, 255, 16))


# 6. Fragment shader declares an unused storage image with an unsupported WebGPU format.
func _check_unused_image() -> void:
	var color_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([color_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)

	var img_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_TEX)

	var shader := _load_shader("res://unused_image.glsl")
	if not shader.is_valid():
		return
	var pipe := _make_pipeline(shader, fb_fmt)
	var uset := _keep(_rd.uniform_set_create([_uniform_image(0, img_tex)], shader, 0))

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLACK]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_bind_uniform_set(dl, uset, 0)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(color_tex, _rgba_fill(64, 128, 192, 255, 16))


# 7. Compute shaders that write or only read a buffer, which is bound to an unused binding as well.
func _check_unused_buffer() -> void:
	var shader_write := _load_shader("res://unused_buffer_write.glsl")
	var shader_read := _load_shader("res://unused_buffer_read.glsl")
	if not shader_write.is_valid() or not shader_read.is_valid():
		return
	var pipe_write := _keep(_rd.compute_pipeline_create(shader_write))
	var pipe_read := _keep(_rd.compute_pipeline_create(shader_read))

	var values := _keep(_rd.storage_buffer_create(16, PackedInt32Array([1, 2, 3, 4]).to_byte_array()))
	var result := _keep(_rd.storage_buffer_create(16))
	var set_write := _keep(_rd.uniform_set_create(
		[_uniform_storage_buffer(0, values), _uniform_storage_buffer(1, values), _uniform_storage_buffer(2, values)],
		shader_write, 0
	))
	var set_read := _keep(_rd.uniform_set_create(
		[_uniform_storage_buffer(0, values), _uniform_storage_buffer(1, values), _uniform_storage_buffer(2, result)],
		shader_read, 0
	))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe_write)
	_rd.compute_list_bind_uniform_set(cl, set_write, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_add_barrier(cl)
	_rd.compute_list_bind_compute_pipeline(cl, pipe_read)
	_rd.compute_list_bind_uniform_set(cl, set_read, 0)
	_rd.compute_list_dispatch(cl, 1, 1, 1)
	_rd.compute_list_end()

	_expect_buffer_bytes(values, PackedInt32Array([101, 103, 105, 107]).to_byte_array(), "values")
	_expect_buffer_bytes(result, PackedInt32Array([202, 206, 210, 214]).to_byte_array(), "result")
