extends RefCounted


# Float32 images must still be readable at full precision, even if textureLod
# needs a filterable copy. Test the actual two shader binding kinds and update
# the image in place (CPU transfer, storage write or color attachment clear) to exercise invalidation.
static func run(rd: RenderingDevice) -> bool:
	var source := RDShaderSource.new()
	source.source_compute = """#version 450
layout(local_size_x = 1) in;
layout(set = 0, binding = 0) uniform sampler2D filtered_tex;
layout(set = 0, binding = 1) uniform sampler2D loaded_tex;
layout(set = 0, binding = 2, std430) buffer Result { vec4 v[2]; } result;
void main() {
	result.v[0] = textureLod(filtered_tex, vec2(0.5), 0.0);
	result.v[1] = texelFetch(loaded_tex, ivec2(0), 0);
}
"""
	var spirv := rd.shader_compile_spirv_from_source(source)
	if spirv == null or not spirv.compile_error_compute.is_empty():
		return false
	var shader := rd.shader_create_from_spirv(spirv)
	var pipeline := rd.compute_pipeline_create(shader)
	source.source_compute = """#version 450
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, r32f) uniform writeonly image2D dst;
void main() {
	imageStore(dst, ivec2(int(gl_GlobalInvocationID.x), 0), vec4(0.125 + 0.5 * float(gl_GlobalInvocationID.x)));
}
"""
	spirv = rd.shader_compile_spirv_from_source(source)
	if spirv == null or not spirv.compile_error_compute.is_empty():
		rd.free_rid(pipeline)
		rd.free_rid(shader)
		return false
	var write_shader := rd.shader_create_from_spirv(spirv)
	var write_pipeline := rd.compute_pipeline_create(write_shader)
	var sampler_state := RDSamplerState.new()
	sampler_state.mag_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	sampler_state.min_filter = RenderingDevice.SAMPLER_FILTER_LINEAR
	var sampler := rd.sampler_create(sampler_state)
	var nearest := rd.sampler_create(RDSamplerState.new())
	var result := rd.storage_buffer_create(32)
	var ok := shader.is_valid() and pipeline.is_valid() and write_shader.is_valid() and write_pipeline.is_valid()
	if not ok:
		for rid: RID in [pipeline, shader, write_pipeline, write_shader, sampler, nearest, result]:
			if rid.is_valid():
				rd.free_rid(rid)
		return false
	var formats := [RenderingDevice.DATA_FORMAT_R32_SFLOAT, RenderingDevice.DATA_FORMAT_R32G32_SFLOAT, RenderingDevice.DATA_FORMAT_R32G32B32A32_SFLOAT, RenderingDevice.DATA_FORMAT_R32_SFLOAT, RenderingDevice.DATA_FORMAT_R32_SFLOAT, RenderingDevice.DATA_FORMAT_R32_SFLOAT]
	for i in formats.size():
		var format: int = formats[i]
		var swizzled := i == 3
		var storage := i == 4
		var attachment := i == 5
		var channels := 1 if format == RenderingDevice.DATA_FORMAT_R32_SFLOAT else (2 if format == RenderingDevice.DATA_FORMAT_R32G32_SFLOAT else 4)
		var config := RDTextureFormat.new()
		config.format = format
		config.width = 2
		config.height = 1
		config.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT | RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
		if storage:
			config.usage_bits |= RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
		if attachment:
			config.usage_bits |= RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT
		var data := PackedFloat32Array()
		for x in 2:
			for c in channels:
				data.append(0.25001 + 0.5 * x + 0.0625 * c)
		var view := RDTextureView.new()
		if swizzled:
			view.swizzle_g = RenderingDevice.TEXTURE_SWIZZLE_R
			view.swizzle_b = RenderingDevice.TEXTURE_SWIZZLE_R
		var texture := rd.texture_create(config, view, [data.to_byte_array()])
		if not texture.is_valid():
			ok = false
			continue
		var filtered := RDUniform.new()
		filtered.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
		filtered.binding = 0
		filtered.add_id(sampler)
		filtered.add_id(texture)
		var loaded := RDUniform.new()
		loaded.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
		loaded.binding = 1
		loaded.add_id(nearest)
		loaded.add_id(texture)
		var output := RDUniform.new()
		output.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		output.binding = 2
		output.add_id(result)
		var uniforms := rd.uniform_set_create([filtered, loaded, output], shader, 0)
		if not uniforms.is_valid():
			ok = false
			rd.free_rid(texture)
			continue
		var write_set: RID
		var framebuffer: RID
		for frame in 2:
			if frame == 1:
				if storage:
					var image_uniform := RDUniform.new()
					image_uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
					image_uniform.add_id(texture)
					write_set = rd.uniform_set_create([image_uniform], write_shader, 0)
					if not write_set.is_valid():
						ok = false
						continue
					var write_list := rd.compute_list_begin()
					rd.compute_list_bind_compute_pipeline(write_list, write_pipeline)
					rd.compute_list_bind_uniform_set(write_list, write_set, 0)
					rd.compute_list_dispatch(write_list, 2, 1, 1)
					rd.compute_list_end()
					data = PackedFloat32Array([0.125, 0.625])
				elif attachment:
					framebuffer = rd.framebuffer_create([texture])
					if not framebuffer.is_valid():
						ok = false
						continue
					rd.draw_list_begin(framebuffer, RenderingDevice.DRAW_CLEAR_COLOR_ALL, PackedColorArray([Color(0.375, 0, 0, 1)]))
					rd.draw_list_end()
					data = PackedFloat32Array([0.375, 0.375])
				else:
					for j in data.size():
						data[j] -= 0.125
					ok = (rd.texture_update(texture, 0, data.to_byte_array()) == OK) and ok
			var list := rd.compute_list_begin()
			rd.compute_list_bind_compute_pipeline(list, pipeline)
			rd.compute_list_bind_uniform_set(list, uniforms, 0)
			rd.compute_list_dispatch(list, 1, 1, 1)
			rd.compute_list_end()
			var got := rd.buffer_get_data(result).to_float32_array()
			if got.size() != 8:
				ok = false
				continue
			for c in 4:
				var component := 0 if swizzled and c < 3 else c
				var first := data[component] if component < channels else (1.0 if c == 3 else 0.0)
				var average := (data[component] + data[channels + component]) * 0.5 if component < channels else first
				ok = absf(got[c] - average) < 0.001 and ok
				ok = got[c + 4] == first and ok
			ok = (rd.texture_get_data(texture, 0) == data.to_byte_array()) and ok
		if write_set.is_valid():
			rd.free_rid(write_set)
		if framebuffer.is_valid():
			rd.free_rid(framebuffer)
		rd.free_rid(uniforms)
		rd.free_rid(texture)
	for rid: RID in [pipeline, shader, write_pipeline, write_shader, sampler, nearest, result]:
		if rid.is_valid():
			rd.free_rid(rid)
	return ok
