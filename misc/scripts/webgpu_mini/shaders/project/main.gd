# SPDX-License-Identifier: MIT
extends Node

const VERTEX = """
#version 450
layout(location=0) in vec3 position;
layout(location=0) out vec2 uv;
layout(set=0, binding=%d, std140) uniform Params { vec4 xform; vec4 tint; } u;
void main() {
	vec2 point = %s;
	uv = position.xy * 0.5 + 0.5;
	gl_Position = vec4(point * u.xform.xy + u.xform.zw, position.z, 1.0);
}
"""
const FRAGMENT = """
#version 450
layout(location=0) in vec2 uv;
layout(location=0) out vec4 color;
layout(set=0, binding=%d, std140) uniform Params { vec4 xform; vec4 tint; } u;
void main() {
	ivec2 tile = ivec2(uv * vec2(4.0, 3.0));
	color = %s ? u.tint : u.tint.bgra;
}
"""

var rd: RenderingDevice
var owned: Array[RID] = []
var results := {}


func _ready() -> void:
	RenderingServer.call_on_render_thread(_run)


func _run() -> void:
	rd = RenderingServer.get_rendering_device()
	if not rd:
		push_error("Missing RenderingDevice")
		return
	for i in 4:
		_draw(i)


func _draw(i: int) -> void:
	var binding := 3 if i < 3 else 7
	var src := RDShaderSource.new()
	src.source_vertex = VERTEX % [binding, "position.xy" if i != 2 else "position.yx"]
	src.source_fragment = FRAGMENT % [binding, "((tile.x + tile.y) & 1) == 0" if i < 2 else "tile.x < 1"]
	var spv := rd.shader_compile_spirv_from_source(src, false)
	for stage in [RenderingDevice.SHADER_STAGE_VERTEX, RenderingDevice.SHADER_STAGE_FRAGMENT]:
		if not spv.get_stage_compile_error(stage).is_empty():
			push_error(spv.get_stage_compile_error(stage))
			return
	var shader := rd.shader_create_from_spirv(spv)
	if not shader.is_valid():
		push_error("Shader not created")
		return
	var fmt := RDTextureFormat.new()
	fmt.width = 32
	fmt.height = 24
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	var tex := rd.texture_create(fmt, RDTextureView.new())
	var fb := rd.framebuffer_create([tex])
	var shift := -0.25 if i == 0 else 0.25
	var green := 0.0 if i == 0 else 1.0
	var params := PackedFloat32Array([0.5, 0.5, shift, shift, 1.0, green, 0.0, 1.0])
	var ubo := rd.uniform_buffer_create(32, params.to_byte_array())
	var uniform := RDUniform.new()
	uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_UNIFORM_BUFFER
	uniform.binding = binding
	uniform.add_id(ubo)
	var set_id := rd.uniform_set_create([uniform], shader, 0)
	# Deliberately padded records: only location 0 at byte offset 4 is read.
	var vertices := PackedFloat32Array([
		9, -1, -1, 0, 9, 1, -1, 0, 9, -1, 1, 0,
		9, 1, -1, 0, 9, 1, 1, 0, 9, -1, 1, 0,
	])
	var buffer := rd.vertex_buffer_create(vertices.size() * 4, vertices.to_byte_array())
	var attr := RDVertexAttribute.new()
	attr.format = RenderingDevice.DATA_FORMAT_R32G32B32_SFLOAT
	attr.offset = 4
	attr.stride = 16
	var layout_id := rd.vertex_format_create([attr])
	var array := rd.vertex_array_create(6, layout_id, [buffer])
	var blend := RDPipelineColorBlendState.new()
	blend.attachments = [RDPipelineColorBlendStateAttachment.new()]
	var pipeline := rd.render_pipeline_create(shader, rd.framebuffer_get_format(fb), layout_id,
			RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RDPipelineRasterizationState.new(), RDPipelineMultisampleState.new(),
			RDPipelineDepthStencilState.new(), blend)
	var list := rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_0, PackedColorArray([Color.BLACK]))
	rd.draw_list_bind_render_pipeline(list, pipeline)
	rd.draw_list_bind_uniform_set(list, set_id, 0)
	rd.draw_list_bind_vertex_array(list, array)
	rd.draw_list_draw(list, false, 1, 0)
	rd.draw_list_end()
	owned.append_array([pipeline, set_id, array, fb, shader, ubo, buffer, tex])
	if rd.texture_get_data_async(tex, 0, _received.bind(i)) != OK:
		push_error("Readback rejected")


func _received(actual: PackedByteArray, i: int) -> void:
	if results.has(i) or actual.size() != 32 * 24 * 4:
		push_error("Duplicate or invalid result")
		return
	results[i] = true
	print("RD_PIXELS ", i, " ", Marshalls.raw_to_base64(actual))
	if results.size() == 4:
		call_deferred("_finish")


func _finish() -> void:
	RenderingServer.call_on_render_thread(func() -> void:
		for rid in owned:
			rd.free_rid(rid)
		print("RD_DONE")
		if not OS.has_feature("web"):
			get_tree().quit.call_deferred()
	)
