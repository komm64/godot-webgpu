extends Node
## RenderingDevice render pass, clear order, and pipeline state checks.

const STORAGE_NO_COLOR := (
	RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_TO_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
)
const COLOR_ATT := (
	RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
)
const COLOR_AND_INPUT_ATT := (
	COLOR_ATT
	| RenderingDevice.TEXTURE_USAGE_INPUT_ATTACHMENT_BIT
	| RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
)
const DEPTH_ATT := RenderingDevice.TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT

const SPEC_UINT_VALUE := 0x80000001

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
		print("Render state check: FAILED (no RenderingDevice)")
		if not OS.has_feature("web"):
			get_tree().quit(1)
		return

	var checks: Array[Dictionary] = [
		{"name": "compute_then_clear", "fn": _check_compute_then_clear},
		{"name": "clear_then_compute_copy", "fn": _check_clear_then_compute_copy},
		{"name": "spec_constant_uint", "fn": _check_spec_constant_uint},
		{"name": "depth_test_disabled_no_write", "fn": _check_depth_test_disabled_no_write},
		{"name": "discard_primitives", "fn": _check_discard_primitives},
		{"name": "multipass_two_attachments", "fn": _check_multipass_two_attachments},
		{"name": "multipass_input_attachment", "fn": _check_multipass_input_attachment},
		{"name": "dynamic_blend_constants", "fn": _check_dynamic_blend_constants},
		{"name": "shareable_format_view", "fn": _check_shareable_format_view},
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
		print("Render state check: passed")
	else:
		print("Render state check: FAILED (%s)" % ", ".join(_failed_checks))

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


func _expect_bytes(tex: RID, expected: PackedByteArray, is_u32: bool = false, tag: String = "") -> void:
	if not tex.is_valid():
		_record_error("invalid texture", "valid texture")
		return
	_pending += 1
	_expected_count += 1
	var err := _rd.texture_get_data_async(tex, 0, _on_readback.bind(expected, is_u32, tag))
	if err != OK:
		_pending -= 1
		_record_error("readback error %d" % err, "OK")


func _on_readback(actual: PackedByteArray, expected: PackedByteArray, is_u32: bool, tag: String) -> void:
	if actual != expected:
		var prefix := (tag + " ") if not tag.is_empty() else ""
		if actual.size() != expected.size():
			_record_error("%s%d bytes" % [prefix, actual.size()], "%d bytes" % expected.size())
		elif is_u32:
			for i in range(0, actual.size(), 4):
				var got_u := actual.decode_u32(i)
				var exp_u := expected.decode_u32(i)
				if got_u != exp_u:
					_record_error("%s0x%08x at elem %d" % [prefix, got_u, i / 4], "0x%08x" % exp_u)
					break
		else:
			for i in range(0, actual.size(), 4):
				if actual.slice(i, i + 4) != expected.slice(i, i + 4):
					var got_s := "(%d,%d,%d,%d)" % [actual[i], actual[i + 1], actual[i + 2], actual[i + 3]]
					var exp_s := "(%d,%d,%d,%d)" % [expected[i], expected[i + 1], expected[i + 2], expected[i + 3]]
					_record_error("%s%s at px %d" % [prefix, got_s, i / 4], exp_s)
					break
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


func _tex_2d(w: int, h: int, format: RenderingDevice.DataFormat, usage: int, initial: Array[PackedByteArray] = []) -> RID:
	var fmt := RDTextureFormat.new()
	fmt.width = w
	fmt.height = h
	fmt.format = format
	fmt.usage_bits = usage
	return _keep(_rd.texture_create(fmt, RDTextureView.new(), initial))


func _rgba_fill(c: Color, count: int) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(count * 4)
	for i in count:
		out[i * 4 + 0] = c.r8
		out[i * 4 + 1] = c.g8
		out[i * 4 + 2] = c.b8
		out[i * 4 + 3] = c.a8
	return out


func _rgba_split_x(w: int, h: int, split_x: int, left: Color, right: Color) -> PackedByteArray:
	var out := PackedByteArray()
	out.resize(w * h * 4)
	for y in h:
		for x in w:
			var c := left if x < split_x else right
			var idx := (y * w + x) * 4
			out[idx + 0] = c.r8
			out[idx + 1] = c.g8
			out[idx + 2] = c.b8
			out[idx + 3] = c.a8
	return out


func _push_color_depth(c: Color, depth: float = 0.0) -> PackedByteArray:
	var buf := PackedFloat32Array([c.r, c.g, c.b, c.a, depth, 0.0, 0.0, 0.0])
	return buf.to_byte_array()


func _uniform_image(binding: int, tex: RID) -> RDUniform:
	var u := RDUniform.new()
	u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
	u.binding = binding
	u.add_id(tex)
	return u


func _default_blend_state() -> RDPipelineColorBlendState:
	var bs := RDPipelineColorBlendState.new()
	bs.attachments.append(RDPipelineColorBlendStateAttachment.new())
	return bs


# 1a. Compute writes storage texture (no color attachment usage), then texture_clear in same frame.
func _check_compute_then_clear() -> void:
	var tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_NO_COLOR)
	var shader := _load_shader("res://write_color.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_image(0, tex)], shader, 0))

	var pc := PackedFloat32Array([1.0, 0.0, 0.0, 1.0]).to_byte_array()
	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_set_push_constant(cl, pc, pc.size())
	_rd.compute_list_dispatch(cl, 4, 4, 1)
	_rd.compute_list_end()

	_rd.texture_clear(tex, Color.GREEN, 0, 1, 0, 1)
	_expect_bytes(tex, _rgba_fill(Color.GREEN, 16))


# 1b. texture_clear on storage texture (no color attachment usage), then compute copies it.
func _check_clear_then_compute_copy() -> void:
	var src := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_NO_COLOR, [_rgba_fill(Color.RED, 16)])
	var dst := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, STORAGE_NO_COLOR, [_rgba_fill(Color.BLUE, 16)])
	var shader := _load_shader("res://copy_image.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))
	var uset := _keep(_rd.uniform_set_create([_uniform_image(0, src), _uniform_image(1, dst)], shader, 0))

	_rd.texture_clear(src, Color.GREEN, 0, 1, 0, 1)

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 4, 4, 1)
	_rd.compute_list_end()

	_expect_bytes(dst, _rgba_fill(Color.GREEN, 16))


# 2. Compute pipeline with uint specialization constant 0x80000001 writes to R32_UINT image.
func _check_spec_constant_uint() -> void:
	var dst := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R32_UINT, STORAGE_NO_COLOR)
	var shader := _load_shader("res://spec_uint.glsl")
	var sc := RDPipelineSpecializationConstant.new()
	sc.constant_id = 0
	sc.value = SPEC_UINT_VALUE
	var pipe := _keep(_rd.compute_pipeline_create(shader, [sc]))
	var uset := _keep(_rd.uniform_set_create([_uniform_image(0, dst)], shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 4, 4, 1)
	_rd.compute_list_end()

	var expected := PackedByteArray()
	expected.resize(16 * 4)
	for i in 16:
		expected.encode_u32(i * 4, SPEC_UINT_VALUE)
	_expect_bytes(dst, expected, true)


# 3. Depth test disabled with depth write enabled must not write depth.
func _check_depth_test_disabled_no_write() -> void:
	var color_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var depth_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_D32_SFLOAT, DEPTH_ATT)
	var fb := _keep(_rd.framebuffer_create([color_tex, depth_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var shader := _load_shader("res://solid_tri.glsl")

	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED

	var ds1 := RDPipelineDepthStencilState.new()
	ds1.enable_depth_test = false
	ds1.enable_depth_write = true
	var pipe1 := _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), ds1, _default_blend_state()
	))

	var ds2 := RDPipelineDepthStencilState.new()
	ds2.enable_depth_test = true
	ds2.enable_depth_write = true
	ds2.depth_compare_operator = RenderingDevice.COMPARE_OP_LESS
	var pipe2 := _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), ds2, _default_blend_state()
	))

	var pc1 := _push_color_depth(Color.RED, 0.5)
	var pc2 := _push_color_depth(Color.GREEN, 0.7)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_ALL, PackedColorArray([Color.BLACK]), 1.0, 0
	)
	_rd.draw_list_bind_render_pipeline(dl, pipe1)
	_rd.draw_list_set_push_constant(dl, pc1, pc1.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	_rd.draw_list_bind_render_pipeline(dl, pipe2)
	_rd.draw_list_set_push_constant(dl, pc2, pc2.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(color_tex, _rgba_fill(Color.GREEN, 16))


# 4. Rasterization state discard_primitives = true followed by a normal draw in the same pass.
func _check_discard_primitives() -> void:
	var color_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([color_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var shader := _load_shader("res://solid_tri.glsl")

	var rast_discard := RDPipelineRasterizationState.new()
	rast_discard.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	rast_discard.discard_primitives = true
	var pipe_discard := _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast_discard, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), _default_blend_state()
	))

	var rast_normal := RDPipelineRasterizationState.new()
	rast_normal.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
	var pipe_normal := _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast_normal, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), _default_blend_state()
	))

	var pc_red := _push_color_depth(Color.RED)
	var pc_green := _push_color_depth(Color.GREEN)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLUE]))
	_rd.draw_list_bind_render_pipeline(dl, pipe_discard)
	_rd.draw_list_set_push_constant(dl, pc_red, pc_red.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	_rd.draw_list_enable_scissor(dl, Rect2(0, 0, 2, 4))
	_rd.draw_list_bind_render_pipeline(dl, pipe_normal)
	_rd.draw_list_set_push_constant(dl, pc_green, pc_green.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(color_tex, _rgba_split_x(4, 4, 2, Color.GREEN, Color.BLUE))


# 5a. Two subpasses with framebuffer_format_create_multipass, viewport set before first subpass.
func _check_multipass_two_attachments() -> void:
	var att0 := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var att1 := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)

	var af0 := RDAttachmentFormat.new()
	af0.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	af0.usage_flags = COLOR_ATT
	var af1 := RDAttachmentFormat.new()
	af1.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	af1.usage_flags = COLOR_ATT

	var pass0 := RDFramebufferPass.new()
	pass0.color_attachments = PackedInt32Array([0])
	var pass1 := RDFramebufferPass.new()
	pass1.color_attachments = PackedInt32Array([1])

	var fb_fmt := _rd.framebuffer_format_create_multipass([af0, af1], [pass0, pass1])
	var fb := _keep(_rd.framebuffer_create_multipass([att0, att1], [pass0, pass1], fb_fmt))
	var shader := _load_shader("res://solid_tri.glsl")

	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED

	var pipe0 := _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), _default_blend_state(),
		0, 0
	))
	var pipe1 := _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), _default_blend_state(),
		0, 1
	))

	var pc_red := _push_color_depth(Color.RED)
	var pc_green := _push_color_depth(Color.GREEN)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLUE, Color.YELLOW])
	)
	_rd.draw_list_enable_scissor(dl, Rect2(0, 0, 2, 4))
	_rd.draw_list_bind_render_pipeline(dl, pipe0)
	_rd.draw_list_set_push_constant(dl, pc_red, pc_red.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	dl = _rd.draw_list_switch_to_next_pass()
	_rd.draw_list_bind_render_pipeline(dl, pipe1)
	_rd.draw_list_set_push_constant(dl, pc_green, pc_green.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(att0, _rgba_split_x(4, 4, 2, Color.RED, Color.BLUE), false, "att0")
	_expect_bytes(att1, _rgba_split_x(4, 4, 2, Color.GREEN, Color.YELLOW), false, "att1")


# 5b. Two subpasses where the second subpass reads the first attachment as an input attachment.
func _check_multipass_input_attachment() -> void:
	var att0 := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_AND_INPUT_ATT)
	var att1 := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)

	var af0 := RDAttachmentFormat.new()
	af0.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	af0.usage_flags = COLOR_AND_INPUT_ATT
	var af1 := RDAttachmentFormat.new()
	af1.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	af1.usage_flags = COLOR_ATT

	var pass0 := RDFramebufferPass.new()
	pass0.color_attachments = PackedInt32Array([0])
	var pass1 := RDFramebufferPass.new()
	pass1.input_attachments = PackedInt32Array([0])
	pass1.color_attachments = PackedInt32Array([1])

	var fb_fmt := _rd.framebuffer_format_create_multipass([af0, af1], [pass0, pass1])
	var fb := _keep(_rd.framebuffer_create_multipass([att0, att1], [pass0, pass1], fb_fmt))

	var shader0 := _load_shader("res://solid_tri.glsl")
	var shader1 := _load_shader("res://input_att.glsl")

	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED

	var pipe0 := _keep(_rd.render_pipeline_create(
		shader0, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), _default_blend_state(),
		0, 0
	))
	var pipe1 := _keep(_rd.render_pipeline_create(
		shader1, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), _default_blend_state(),
		0, 1
	))

	var u_in := RDUniform.new()
	u_in.uniform_type = RenderingDevice.UNIFORM_TYPE_INPUT_ATTACHMENT
	u_in.binding = 0
	u_in.add_id(att0)
	var uset1 := _keep(_rd.uniform_set_create([u_in], shader1, 0))

	var src_color := Color8(64, 128, 192, 255)
	var pc0 := _push_color_depth(src_color)

	var dl := _rd.draw_list_begin(
		fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLACK, Color.BLACK])
	)
	_rd.draw_list_bind_render_pipeline(dl, pipe0)
	_rd.draw_list_set_push_constant(dl, pc0, pc0.size())
	_rd.draw_list_draw(dl, false, 1, 3)

	dl = _rd.draw_list_switch_to_next_pass()
	_rd.draw_list_bind_render_pipeline(dl, pipe1)
	_rd.draw_list_bind_uniform_set(dl, uset1, 0)
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(att1, _rgba_fill(Color8(192, 64, 128, 255), 16))


# 6. Dynamic blend constants set with draw_list_set_blend_constants.
func _check_dynamic_blend_constants() -> void:
	var color_tex := _tex_2d(4, 4, RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM, COLOR_ATT)
	var fb := _keep(_rd.framebuffer_create([color_tex]))
	var fb_fmt := _rd.framebuffer_get_format(fb)
	var shader := _load_shader("res://solid_tri.glsl")

	var rast := RDPipelineRasterizationState.new()
	rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED

	var att := RDPipelineColorBlendStateAttachment.new()
	att.enable_blend = true
	att.src_color_blend_factor = RenderingDevice.BLEND_FACTOR_CONSTANT_COLOR
	att.dst_color_blend_factor = RenderingDevice.BLEND_FACTOR_ZERO
	att.color_blend_op = RenderingDevice.BLEND_OP_ADD
	att.src_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ONE
	att.dst_alpha_blend_factor = RenderingDevice.BLEND_FACTOR_ZERO
	att.alpha_blend_op = RenderingDevice.BLEND_OP_ADD
	var bs := RDPipelineColorBlendState.new()
	bs.attachments.append(att)

	var pipe := _keep(_rd.render_pipeline_create(
		shader, fb_fmt, RenderingDevice.INVALID_ID, RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
		rast, RDPipelineMultisampleState.new(), RDPipelineDepthStencilState.new(), bs,
		RenderingDevice.DYNAMIC_STATE_BLEND_CONSTANTS
	))

	var blend_const := Color8(64, 128, 192, 255)
	var pc_white := _push_color_depth(Color.WHITE)

	var dl := _rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color.BLACK]))
	_rd.draw_list_bind_render_pipeline(dl, pipe)
	_rd.draw_list_set_blend_constants(dl, blend_const)
	_rd.draw_list_set_push_constant(dl, pc_white, pc_white.size())
	_rd.draw_list_draw(dl, false, 1, 3)
	_rd.draw_list_end()

	_expect_bytes(color_tex, _rgba_fill(blend_const, 16))


# 7. Shareable format view: R8_UNORM 16x16 with 2 mips and R8_UINT override read by compute.
func _check_shareable_format_view() -> void:
	var fmt := RDTextureFormat.new()
	fmt.width = 16
	fmt.height = 16
	fmt.mipmaps = 2
	fmt.format = RenderingDevice.DATA_FORMAT_R8_UNORM
	fmt.usage_bits = (
		RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
		| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
		| RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	)
	fmt.add_shareable_format(RenderingDevice.DATA_FORMAT_R8_UNORM)
	fmt.add_shareable_format(RenderingDevice.DATA_FORMAT_R8_UINT)

	var orig := _keep(_rd.texture_create(fmt, RDTextureView.new()))
	var view_cfg := RDTextureView.new()
	view_cfg.format_override = RenderingDevice.DATA_FORMAT_R8_UINT
	var shared := _keep(_rd.texture_create_shared(view_cfg, orig))

	var upload := PackedByteArray()
	upload.resize(16 * 16 + 8 * 8)
	var expected := PackedByteArray()
	expected.resize(16 * 24 * 4)
	expected.fill(0)

	for y in 16:
		for x in 16:
			var v := (x * 13 + y * 7 + 5) & 255
			upload[y * 16 + x] = v
			expected.encode_u32((y * 16 + x) * 4, v)

	var mip1_off := 16 * 16
	for y in 8:
		for x in 8:
			var v := (x * 19 + y * 11 + 100) & 255
			upload[mip1_off + y * 8 + x] = v
			expected.encode_u32(((16 + y) * 16 + x) * 4, v)

	_rd.texture_update(orig, 0, upload)

	var dst := _tex_2d(16, 24, RenderingDevice.DATA_FORMAT_R32_UINT, STORAGE_NO_COLOR)
	var sampler_state := RDSamplerState.new()
	sampler_state.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	sampler_state.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	sampler_state.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
	var sampler := _keep(_rd.sampler_create(sampler_state))

	var shader := _load_shader("res://read_shared_mips.glsl")
	var pipe := _keep(_rd.compute_pipeline_create(shader))

	var u_src := RDUniform.new()
	u_src.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
	u_src.binding = 0
	u_src.add_id(sampler)
	u_src.add_id(shared)

	var uset := _keep(_rd.uniform_set_create([u_src, _uniform_image(1, dst)], shader, 0))

	var cl := _rd.compute_list_begin()
	_rd.compute_list_bind_compute_pipeline(cl, pipe)
	_rd.compute_list_bind_uniform_set(cl, uset, 0)
	_rd.compute_list_dispatch(cl, 16, 24, 1)
	_rd.compute_list_end()

	_expect_bytes(dst, expected, true)
