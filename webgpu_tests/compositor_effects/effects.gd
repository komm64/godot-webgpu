extends RefCounted
## CompositorEffect subclasses and RenderingDevice helpers for the
## compositor_effects test suite.


class RdHelp:
	static func compile_compute(rd: RenderingDevice, code: String, errors: Array[String]) -> RID:
		var src := RDShaderSource.new()
		src.language = RenderingDevice.SHADER_LANGUAGE_GLSL
		src.source_compute = code
		var spirv := rd.shader_compile_spirv_from_source(src, false)
		if spirv == null or not spirv.compile_error_compute.is_empty():
			var msg := "null spirv" if spirv == null else spirv.compile_error_compute
			errors.append("compute compile failed: " + msg)
			return RID()
		var sh := rd.shader_create_from_spirv(spirv)
		if not sh.is_valid():
			errors.append("shader_create_from_spirv returned invalid RID")
		return sh

	static func compile_graphics(
		rd: RenderingDevice, vs_code: String, fs_code: String, errors: Array[String]
	) -> RID:
		var src := RDShaderSource.new()
		src.language = RenderingDevice.SHADER_LANGUAGE_GLSL
		src.source_vertex = vs_code
		src.source_fragment = fs_code
		var spirv := rd.shader_compile_spirv_from_source(src, false)
		if spirv == null:
			errors.append("graphics compile returned null spirv")
			return RID()
		if not spirv.compile_error_vertex.is_empty():
			errors.append("vertex compile failed: " + spirv.compile_error_vertex)
			return RID()
		if not spirv.compile_error_fragment.is_empty():
			errors.append("fragment compile failed: " + spirv.compile_error_fragment)
			return RID()
		var sh := rd.shader_create_from_spirv(spirv)
		if not sh.is_valid():
			errors.append("graphics shader_create_from_spirv returned invalid RID")
		return sh

	static func uniform_image(binding: int, tex: RID) -> RDUniform:
		var u := RDUniform.new()
		u.uniform_type = RenderingDevice.UNIFORM_TYPE_IMAGE
		u.binding = binding
		u.add_id(tex)
		return u

	static func uniform_sampler_texture(binding: int, sampler: RID, tex: RID) -> RDUniform:
		var u := RDUniform.new()
		u.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
		u.binding = binding
		u.add_id(sampler)
		u.add_id(tex)
		return u

	static func uniform_storage_buffer(binding: int, buf: RID) -> RDUniform:
		var u := RDUniform.new()
		u.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		u.binding = binding
		u.add_id(buf)
		return u

	static func uniform_buffer(binding: int, buf: RID) -> RDUniform:
		var u := RDUniform.new()
		u.uniform_type = RenderingDevice.UNIFORM_TYPE_UNIFORM_BUFFER
		u.binding = binding
		u.add_id(buf)
		return u

	static func free_rids(rd: RenderingDevice, rids: Array[RID]) -> void:
		if rd == null:
			return
		for i in range(rids.size() - 1, -1, -1):
			var r := rids[i]
			if r.is_valid():
				rd.free_rid(r)
		rids.clear()


static func compile_compute(rd: RenderingDevice, code: String, errors: Array[String]) -> RID:
	return RdHelp.compile_compute(rd, code, errors)


static func uniform_image(binding: int, tex: RID) -> RDUniform:
	return RdHelp.uniform_image(binding, tex)


static func uniform_storage_buffer(binding: int, buf: RID) -> RDUniform:
	return RdHelp.uniform_storage_buffer(binding, buf)


static func free_rids(rd: RenderingDevice, rids: Array[RID]) -> void:
	RdHelp.free_rids(rd, rids)


# ---------------------------------------------------------------------------
# 1. AffineColorEffect: color.rgb = color.rgb * scale + bias
# ---------------------------------------------------------------------------
class AffineColorEffect extends CompositorEffect:
	const SHADER_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform image2D color_image;
layout(push_constant, std430) uniform Params {
	vec4 scale;
	vec4 bias;
} params;
void main() {
	ivec2 uv = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(color_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	vec4 c = imageLoad(color_image, uv);
	imageStore(color_image, uv, vec4(c.rgb * params.scale.rgb + params.bias.rgb, c.a));
}
"""
	var scale := Vector3(1.0, 1.0, 1.0)
	var bias := Vector3(0.0, 0.0, 0.0)
	var use_resolved_name := false
	var mutex := Mutex.new()
	var run_count := 0
	var last_msaa := -1
	var last_samples := -1
	var errors: Array[String] = []

	var _shader := RID()
	var _pipeline := RID()
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		if not _shader.is_valid():
			var errs: Array[String] = []
			_shader = RdHelp.compile_compute(rd, SHADER_CODE, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_shader)
			_pipeline = rd.compute_pipeline_create(_shader)
			_owned.append(_pipeline)

		var sz := rb.get_internal_size()
		if sz.x == 0 or sz.y == 0:
			return

		var color_tex: RID
		if use_resolved_name:
			color_tex = rb.get_texture(&"render_buffers", &"color")
		else:
			color_tex = rb.get_color_layer(0)

		var u_color := RdHelp.uniform_image(0, color_tex)
		var uset := UniformSetCacheRD.get_cache(_shader, 0, [u_color])

		var pc := PackedFloat32Array([
			scale.x, scale.y, scale.z, 1.0,
			bias.x, bias.y, bias.z, 0.0,
		]).to_byte_array()

		var cl := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl, _pipeline)
		rd.compute_list_bind_uniform_set(cl, uset, 0)
		rd.compute_list_set_push_constant(cl, pc, pc.size())
		rd.compute_list_dispatch(cl, (sz.x - 1) / 8 + 1, (sz.y - 1) / 8 + 1, 1)
		rd.compute_list_end()

		mutex.lock()
		run_count += 1
		last_msaa = rb.get_msaa_3d()
		last_samples = rb.get_texture_samples()
		mutex.unlock()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_shader = RID()
		_pipeline = RID()


# ---------------------------------------------------------------------------
# 2. StageOrderEffect: logs stage callback order and optionally adds delta
# ---------------------------------------------------------------------------
class StageOrderEffect extends CompositorEffect:
	const SHADER_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform image2D color_image;
layout(push_constant, std430) uniform Params {
	vec4 delta;
} params;
void main() {
	ivec2 uv = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(color_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	vec4 c = imageLoad(color_image, uv);
	imageStore(color_image, uv, vec4(c.rgb + params.delta.rgb, c.a));
}
"""
	var stage_id := 0
	var delta := Vector3.ZERO
	var modify_color := true
	var shared_log: Dictionary = {} # {"mutex": Mutex, "frames": Array, "cur": Array, "errors": Array}

	var _shader := RID()
	var _pipeline := RID()
	var _owned: Array[RID] = []

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		var mtx: Mutex = shared_log["mutex"]
		mtx.lock()
		if p_callback_type != effect_callback_type:
			shared_log["errors"].append("callback type mismatch: got %d expected %d" % [p_callback_type, effect_callback_type])
		if stage_id == 0 and not shared_log["cur"].is_empty():
			shared_log["frames"].append(shared_log["cur"].duplicate())
			shared_log["cur"].clear()
		shared_log["cur"].append(stage_id)
		mtx.unlock()

		if not modify_color:
			return

		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		if not _shader.is_valid():
			var errs: Array[String] = []
			_shader = RdHelp.compile_compute(rd, SHADER_CODE, errs)
			if not errs.is_empty():
				mtx.lock()
				shared_log["errors"].append_array(errs)
				mtx.unlock()
				return
			_owned.append(_shader)
			_pipeline = rd.compute_pipeline_create(_shader)
			_owned.append(_pipeline)

		var sz := rb.get_internal_size()
		if sz.x == 0 or sz.y == 0:
			return

		var color_tex := rb.get_color_layer(0)
		var u_color := RdHelp.uniform_image(0, color_tex)
		var uset := UniformSetCacheRD.get_cache(_shader, 0, [u_color])
		var pc := PackedFloat32Array([delta.x, delta.y, delta.z, 0.0]).to_byte_array()

		var cl := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl, _pipeline)
		rd.compute_list_bind_uniform_set(cl, uset, 0)
		rd.compute_list_set_push_constant(cl, pc, pc.size())
		rd.compute_list_dispatch(cl, (sz.x - 1) / 8 + 1, (sz.y - 1) / 8 + 1, 1)
		rd.compute_list_end()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_shader = RID()
		_pipeline = RID()


# ---------------------------------------------------------------------------
# 3. RasterDepthTestEffect: draw list on scene color + depth framebuffer
# ---------------------------------------------------------------------------
class RasterDepthTestEffect extends CompositorEffect:
	const VS_CODE := """#version 450
layout(push_constant, std430) uniform Params {
	vec4 color;
	float depth_z;
	float _p0;
	float _p1;
	float _p2;
} params;
void main() {
	vec2 pos[3] = vec2[3](
		vec2(-1.0, -1.0),
		vec2( 3.0, -1.0),
		vec2(-1.0,  3.0)
	);
	gl_Position = vec4(pos[gl_VertexIndex], params.depth_z, 1.0);
}
"""
	const FS_CODE := """#version 450
layout(push_constant, std430) uniform Params {
	vec4 color;
	float depth_z;
	float _p0;
	float _p1;
	float _p2;
} params;
layout(location = 0) out vec4 frag_color;
void main() {
	frag_color = params.color;
}
"""
	var draw_color := Color(0.1, 0.9, 0.2, 1.0)
	var draw_depth := 0.6
	var mutex := Mutex.new()
	var errors: Array[String] = []
	var run_count := 0

	var _shader := RID()
	var _pipeline := RID()
	var _pipeline_fb_fmt := -1
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		if not _shader.is_valid():
			var errs: Array[String] = []
			_shader = RdHelp.compile_graphics(rd, VS_CODE, FS_CODE, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_shader)

		var color_tex := rb.get_color_layer(0)
		var depth_tex := rb.get_depth_layer(0)
		var fb := FramebufferCacheRD.get_cache_multipass([color_tex, depth_tex], [], 1)
		var fb_fmt := rd.framebuffer_get_format(fb)

		if not _pipeline.is_valid() or _pipeline_fb_fmt != fb_fmt:
			if _pipeline.is_valid():
				rd.free_rid(_pipeline)
				_owned.erase(_pipeline)
			var rast := RDPipelineRasterizationState.new()
			rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
			var ms := RDPipelineMultisampleState.new()
			var ds := RDPipelineDepthStencilState.new()
			ds.enable_depth_test = true
			ds.enable_depth_write = false
			ds.depth_compare_operator = RenderingDevice.COMPARE_OP_GREATER_OR_EQUAL
			var blend := RDPipelineColorBlendState.new()
			var att := RDPipelineColorBlendStateAttachment.new()
			att.enable_blend = false
			blend.attachments = [att]
			_pipeline = rd.render_pipeline_create(
				_shader,
				fb_fmt,
				RenderingDevice.INVALID_FORMAT_ID,
				RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
				rast,
				ms,
				ds,
				blend
			)
			_pipeline_fb_fmt = fb_fmt
			_owned.append(_pipeline)

		var pc := PackedFloat32Array([
			draw_color.r, draw_color.g, draw_color.b, draw_color.a,
			draw_depth, 0.0, 0.0, 0.0,
		]).to_byte_array()

		var dl := rd.draw_list_begin(fb, RenderingDevice.DRAW_DEFAULT_ALL)
		rd.draw_list_bind_render_pipeline(dl, _pipeline)
		rd.draw_list_set_push_constant(dl, pc, pc.size())
		rd.draw_list_draw(dl, false, 1, 3)
		rd.draw_list_end()

		mutex.lock()
		run_count += 1
		mutex.unlock()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_shader = RID()
		_pipeline = RID()
		_pipeline_fb_fmt = -1


# ---------------------------------------------------------------------------
# 4. ReadDepthEffect: samples scene depth in compute and writes derived RGB
# ---------------------------------------------------------------------------
class ReadDepthEffect extends CompositorEffect:
	const SHADER_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D color_image;
layout(set = 0, binding = 1) uniform sampler2D depth_tex;
void main() {
	ivec2 uv = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(color_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	vec2 fuv = (vec2(uv) + vec2(0.5)) / vec2(sz);
	float d = textureLod(depth_tex, fuv, 0.0).r;
	imageStore(color_image, uv, vec4(d, 1.0 - d, d * 0.5, 1.0));
}
"""
	var mutex := Mutex.new()
	var errors: Array[String] = []
	var run_count := 0

	var _shader := RID()
	var _pipeline := RID()
	var _sampler := RID()
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		if not _shader.is_valid():
			var errs: Array[String] = []
			_shader = RdHelp.compile_compute(rd, SHADER_CODE, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_shader)
			_pipeline = rd.compute_pipeline_create(_shader)
			_owned.append(_pipeline)
			var st := RDSamplerState.new()
			st.mag_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
			st.min_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
			st.mip_filter = RenderingDevice.SAMPLER_FILTER_NEAREST
			_sampler = rd.sampler_create(st)
			_owned.append(_sampler)

		var sz := rb.get_internal_size()
		if sz.x == 0 or sz.y == 0:
			return

		var color_tex := rb.get_color_layer(0)
		var depth_tex := rb.get_depth_layer(0)
		var helper := RdHelp
		var uset := UniformSetCacheRD.get_cache(_shader, 0, [
			helper.uniform_image(0, color_tex),
			helper.uniform_sampler_texture(1, _sampler, depth_tex),
		])

		var cl := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl, _pipeline)
		rd.compute_list_bind_uniform_set(cl, uset, 0)
		rd.compute_list_dispatch(cl, (sz.x - 1) / 8 + 1, (sz.y - 1) / 8 + 1, 1)
		rd.compute_list_end()

		mutex.lock()
		run_count += 1
		mutex.unlock()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_shader = RID()
		_pipeline = RID()
		_sampler = RID()


# ---------------------------------------------------------------------------
# 5. BuffersContextEffect: custom RenderSceneBuffersRD context lifecycle
# ---------------------------------------------------------------------------
class BuffersContextEffect extends CompositorEffect:
	const CTX := &"custom_test_ctx"
	const TEX_NAME := &"persistent_buf"

	const FILL_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D dst_image;
layout(push_constant, std430) uniform Params {
	vec4 fill_color;
} params;
void main() {
	ivec2 uv = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(dst_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	imageStore(dst_image, uv, params.fill_color);
}
"""
	const COPY_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform readonly image2D src_image;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image2D dst_image;
void main() {
	ivec2 uv = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(dst_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	imageStore(dst_image, uv, imageLoad(src_image, uv));
}
"""
	var mutex := Mutex.new()
	var init_color := Color(0.25, 0.5, 0.75, 1.0)
	var request_clear := false
	var clear_removed_texture := false
	var creations := 0
	var reused_frames := 0
	var last_rid := RID()
	var last_tex_size := Vector2i.ZERO
	var rid_history: Array[RID] = []
	var errors: Array[String] = []

	var _fill_shader := RID()
	var _fill_pipe := RID()
	var _copy_shader := RID()
	var _copy_pipe := RID()
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		var helper := RdHelp
		if not _fill_shader.is_valid():
			var errs: Array[String] = []
			_fill_shader = helper.compile_compute(rd, FILL_CODE, errs)
			_copy_shader = helper.compile_compute(rd, COPY_CODE, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_fill_shader)
			_fill_pipe = rd.compute_pipeline_create(_fill_shader)
			_owned.append(_fill_pipe)
			_owned.append(_copy_shader)
			_copy_pipe = rd.compute_pipeline_create(_copy_shader)
			_owned.append(_copy_pipe)

		var sz := rb.get_internal_size()
		if sz.x == 0 or sz.y == 0:
			return

		mutex.lock()
		var do_clear := request_clear
		request_clear = false
		var cur_init := init_color
		mutex.unlock()

		if do_clear:
			rb.clear_context(CTX)
			var still_has := rb.has_texture(CTX, TEX_NAME)
			mutex.lock()
			clear_removed_texture = not still_has
			mutex.unlock()

		var existed := rb.has_texture(CTX, TEX_NAME)
		var custom_tex := rb.create_texture(
			CTX,
			TEX_NAME,
			RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT,
			RenderingDevice.TEXTURE_USAGE_STORAGE_BIT | RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT,
			RenderingDevice.TEXTURE_SAMPLES_1,
			sz,
			1,
			1,
			true,
			false
		)

		var gx := (sz.x - 1) / 8 + 1
		var gy := (sz.y - 1) / 8 + 1

		if not existed:
			# Initialize once when newly created; subsequent frames only read it.
			var u_fill := UniformSetCacheRD.get_cache(_fill_shader, 0, [
				helper.uniform_image(0, custom_tex),
			])
			var pc := PackedFloat32Array([
				cur_init.r, cur_init.g, cur_init.b, cur_init.a,
			]).to_byte_array()
			var cl_fill := rd.compute_list_begin()
			rd.compute_list_bind_compute_pipeline(cl_fill, _fill_pipe)
			rd.compute_list_bind_uniform_set(cl_fill, u_fill, 0)
			rd.compute_list_set_push_constant(cl_fill, pc, pc.size())
			rd.compute_list_dispatch(cl_fill, gx, gy, 1)
			rd.compute_list_end()

		var color_tex := rb.get_color_layer(0)
		var u_copy := UniformSetCacheRD.get_cache(_copy_shader, 0, [
			helper.uniform_image(0, custom_tex),
			helper.uniform_image(1, color_tex),
		])
		var cl_copy := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl_copy, _copy_pipe)
		rd.compute_list_bind_uniform_set(cl_copy, u_copy, 0)
		rd.compute_list_dispatch(cl_copy, gx, gy, 1)
		rd.compute_list_end()

		var slice_sz := rb.get_texture_slice_size(CTX, TEX_NAME, 0)
		var fetched := rb.get_texture(CTX, TEX_NAME)

		mutex.lock()
		if not existed:
			creations += 1
		elif fetched == last_rid:
			reused_frames += 1
		last_rid = fetched
		last_tex_size = slice_sz
		if rid_history.is_empty() or rid_history[rid_history.size() - 1] != fetched:
			rid_history.append(fetched)
		mutex.unlock()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_fill_shader = RID()
		_fill_pipe = RID()
		_copy_shader = RID()
		_copy_pipe = RID()


# ---------------------------------------------------------------------------
# 8. PingPongEffect: two storage textures swapping roles for 20 frames
# ---------------------------------------------------------------------------
class PingPongEffect extends CompositorEffect:
	const GRID := 8
	const TOTAL_STEPS := 20

	const STEP_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform readonly image2D src_img;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image2D dst_img;
layout(push_constant, std430) uniform Params {
	int step_idx;
	int _p0;
	int _p1;
	int _p2;
} params;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(src_img);
	if (p.x >= sz.x || p.y >= sz.y) {
		return;
	}
	vec4 c = imageLoad(src_img, p);
	vec4 l = imageLoad(src_img, clamp(p + ivec2(-1, 0), ivec2(0), sz - 1));
	vec4 r = imageLoad(src_img, clamp(p + ivec2( 1, 0), ivec2(0), sz - 1));
	vec4 u = imageLoad(src_img, clamp(p + ivec2( 0,-1), ivec2(0), sz - 1));
	vec4 d = imageLoad(src_img, clamp(p + ivec2( 0, 1), ivec2(0), sz - 1));
	vec4 next_v = 0.5 * c + 0.125 * (l + r + u + d);
	float add_b = float((params.step_idx % 4) + 1) * 0.015625;
	next_v.b = min(next_v.b + add_b, 1.0);
	imageStore(dst_img, p, vec4(next_v.rgb, 1.0));
}
"""
	const BLIT_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform readonly image2D grid_img;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image2D color_image;
void main() {
	ivec2 uv = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(color_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	ivec2 gsz = imageSize(grid_img);
	ivec2 gp = (uv * gsz) / sz;
	vec4 v = imageLoad(grid_img, gp);
	imageStore(color_image, uv, vec4(v.rgb, 1.0));
}
"""
	var initial_bytes: PackedByteArray
	var mutex := Mutex.new()
	var steps_done := 0
	var errors: Array[String] = []

	var _step_shader := RID()
	var _step_pipe := RID()
	var _blit_shader := RID()
	var _blit_pipe := RID()
	var _tex_a := RID()
	var _tex_b := RID()
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		var helper := RdHelp
		if not _step_shader.is_valid():
			var errs: Array[String] = []
			_step_shader = helper.compile_compute(rd, STEP_CODE, errs)
			_blit_shader = helper.compile_compute(rd, BLIT_CODE, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_step_shader)
			_step_pipe = rd.compute_pipeline_create(_step_shader)
			_owned.append(_step_pipe)
			_owned.append(_blit_shader)
			_blit_pipe = rd.compute_pipeline_create(_blit_shader)
			_owned.append(_blit_pipe)

			var fmt := RDTextureFormat.new()
			fmt.width = GRID
			fmt.height = GRID
			fmt.format = RenderingDevice.DATA_FORMAT_R16G16B16A16_SFLOAT
			fmt.usage_bits = (
				RenderingDevice.TEXTURE_USAGE_STORAGE_BIT
				| RenderingDevice.TEXTURE_USAGE_CAN_UPDATE_BIT
			)
			_tex_a = rd.texture_create(fmt, RDTextureView.new(), [initial_bytes])
			_tex_b = rd.texture_create(fmt, RDTextureView.new())
			_owned.append(_tex_a)
			_owned.append(_tex_b)

		var cur_step: int
		mutex.lock()
		cur_step = steps_done
		mutex.unlock()

		if cur_step < TOTAL_STEPS:
			var src_tex := _tex_a if (cur_step % 2 == 0) else _tex_b
			var dst_tex := _tex_b if (cur_step % 2 == 0) else _tex_a
			var u_step := UniformSetCacheRD.get_cache(_step_shader, 0, [
				helper.uniform_image(0, src_tex),
				helper.uniform_image(1, dst_tex),
			])
			var pc := PackedInt32Array([cur_step, 0, 0, 0]).to_byte_array()
			var cl := rd.compute_list_begin()
			rd.compute_list_bind_compute_pipeline(cl, _step_pipe)
			rd.compute_list_bind_uniform_set(cl, u_step, 0)
			rd.compute_list_set_push_constant(cl, pc, pc.size())
			rd.compute_list_dispatch(cl, 1, 1, 1)
			rd.compute_list_end()

			cur_step += 1
			mutex.lock()
			steps_done = cur_step
			mutex.unlock()

		var active_tex := _tex_a if (cur_step % 2 == 0) else _tex_b
		var sz := rb.get_internal_size()
		if sz.x == 0 or sz.y == 0:
			return
		var color_tex := rb.get_color_layer(0)
		var u_blit := UniformSetCacheRD.get_cache(_blit_shader, 0, [
			helper.uniform_image(0, active_tex),
			helper.uniform_image(1, color_tex),
		])
		var cl_b := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl_b, _blit_pipe)
		rd.compute_list_bind_uniform_set(cl_b, u_blit, 0)
		rd.compute_list_dispatch(cl_b, (sz.x - 1) / 8 + 1, (sz.y - 1) / 8 + 1, 1)
		rd.compute_list_end()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_step_shader = RID()
		_step_pipe = RID()
		_blit_shader = RID()
		_blit_pipe = RID()
		_tex_a = RID()
		_tex_b = RID()


# ---------------------------------------------------------------------------
# 9. IndirectEffect: compute writes dispatch & draw indirect args, both used
#    in the same frame
# ---------------------------------------------------------------------------
class IndirectEffect extends CompositorEffect:
	const WRITE_ARGS_CODE := """#version 450
layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;
layout(std430, set = 0, binding = 0) buffer DispatchArgs {
	uint gx;
	uint gy;
	uint gz;
	uint _pad;
} d_args;
layout(std430, set = 0, binding = 1) buffer DrawArgs {
	uint vertex_count;
	uint instance_count;
	uint first_vertex;
	uint first_instance;
} r_args;
void main() {
	d_args.gx = 4u;
	d_args.gy = 4u;
	d_args.gz = 1u;
	d_args._pad = 0u;
	r_args.vertex_count = 3u;
	r_args.instance_count = 1u;
	r_args.first_vertex = 0u;
	r_args.first_instance = 0u;
}
"""
	const DISPATCH_FILL_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D color_image;
void main() {
	ivec2 uv = ivec2(gl_GlobalInvocationID.xy);
	ivec2 sz = imageSize(color_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	imageStore(color_image, uv, vec4(0.2, 0.7, 0.9, 1.0));
}
"""
	const DRAW_VS := """#version 450
layout(location = 0) in vec2 a_pos;
void main() {
	gl_Position = vec4(a_pos, 0.5, 1.0);
}
"""
	const DRAW_FS := """#version 450
layout(location = 0) out vec4 frag_color;
void main() {
	frag_color = vec4(0.9, 0.5, 0.1, 1.0);
}
"""
	var mutex := Mutex.new()
	var errors: Array[String] = []
	var run_count := 0

	var _write_shader := RID()
	var _write_pipe := RID()
	var _fill_shader := RID()
	var _fill_pipe := RID()
	var _draw_shader := RID()
	var _draw_pipe := RID()
	var _draw_fb_fmt := -1
	var _dispatch_args_buf := RID()
	var _draw_args_buf := RID()
	var _vbuf := RID()
	var _va := RID()
	var _vfmt := -1
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		var helper := RdHelp
		if not _write_shader.is_valid():
			var errs: Array[String] = []
			_write_shader = helper.compile_compute(rd, WRITE_ARGS_CODE, errs)
			_fill_shader = helper.compile_compute(rd, DISPATCH_FILL_CODE, errs)
			_draw_shader = helper.compile_graphics(rd, DRAW_VS, DRAW_FS, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_write_shader)
			_write_pipe = rd.compute_pipeline_create(_write_shader)
			_owned.append(_write_pipe)
			_owned.append(_fill_shader)
			_fill_pipe = rd.compute_pipeline_create(_fill_shader)
			_owned.append(_fill_pipe)
			_owned.append(_draw_shader)

			var zeros := PackedByteArray()
			zeros.resize(16)
			zeros.fill(0)
			_dispatch_args_buf = rd.storage_buffer_create(
				16, zeros, RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT
			)
			_draw_args_buf = rd.storage_buffer_create(
				16, zeros, RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT
			)
			_owned.append(_dispatch_args_buf)
			_owned.append(_draw_args_buf)

			# Right-half covering triangle: x in [0, 2], y in [-1, 3].
			var verts := PackedFloat32Array([
				0.0, -1.0,
				2.0, -1.0,
				0.0,  3.0,
			]).to_byte_array()
			_vbuf = rd.vertex_buffer_create(verts.size(), verts)
			_owned.append(_vbuf)

			var attr := RDVertexAttribute.new()
			attr.location = 0
			attr.format = RenderingDevice.DATA_FORMAT_R32G32_SFLOAT
			attr.stride = 8
			attr.offset = 0
			_vfmt = rd.vertex_format_create([attr])
			_va = rd.vertex_array_create(3, _vfmt, [_vbuf])
			_owned.append(_va)

		var color_tex := rb.get_color_layer(0)

		# Clear indirect argument buffers each frame so Pass 2 and Pass 3 must
		# see the values written by Pass 1 in this same frame.
		rd.buffer_clear(_dispatch_args_buf, 0, 16)
		rd.buffer_clear(_draw_args_buf, 0, 16)

		# Pass 1: Compute writes both indirect argument buffers.
		var u_write := UniformSetCacheRD.get_cache(_write_shader, 0, [
			helper.uniform_storage_buffer(0, _dispatch_args_buf),
			helper.uniform_storage_buffer(1, _draw_args_buf),
		])
		var cl1 := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl1, _write_pipe)
		rd.compute_list_bind_uniform_set(cl1, u_write, 0)
		rd.compute_list_dispatch(cl1, 1, 1, 1)
		rd.compute_list_end()

		# Pass 2: compute_list_dispatch_indirect fills top-left 32x32 (4x4 groups of 8x8).
		var u_fill := UniformSetCacheRD.get_cache(_fill_shader, 0, [
			helper.uniform_image(0, color_tex),
		])
		var cl2 := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl2, _fill_pipe)
		rd.compute_list_bind_uniform_set(cl2, u_fill, 0)
		rd.compute_list_dispatch_indirect(cl2, _dispatch_args_buf, 0)
		rd.compute_list_end()

		# Pass 3: draw_list_draw_indirect draws right half (x in [32, 64)) in the same frame.
		var fb := FramebufferCacheRD.get_cache_multipass([color_tex], [], 1)
		var fb_fmt := rd.framebuffer_get_format(fb)
		if not _draw_pipe.is_valid() or _draw_fb_fmt != fb_fmt:
			if _draw_pipe.is_valid():
				rd.free_rid(_draw_pipe)
				_owned.erase(_draw_pipe)
			var rast := RDPipelineRasterizationState.new()
			rast.cull_mode = RenderingDevice.POLYGON_CULL_DISABLED
			var ms := RDPipelineMultisampleState.new()
			var ds := RDPipelineDepthStencilState.new()
			var blend := RDPipelineColorBlendState.new()
			var att := RDPipelineColorBlendStateAttachment.new()
			att.enable_blend = false
			blend.attachments = [att]
			_draw_pipe = rd.render_pipeline_create(
				_draw_shader,
				fb_fmt,
				_vfmt,
				RenderingDevice.RENDER_PRIMITIVE_TRIANGLES,
				rast,
				ms,
				ds,
				blend
			)
			_draw_fb_fmt = fb_fmt
			_owned.append(_draw_pipe)

		var dl := rd.draw_list_begin(fb, RenderingDevice.DRAW_DEFAULT_ALL)
		rd.draw_list_bind_render_pipeline(dl, _draw_pipe)
		rd.draw_list_bind_vertex_array(dl, _va)
		rd.draw_list_draw_indirect(dl, false, _draw_args_buf, 0, 1, 16)
		rd.draw_list_end()

		mutex.lock()
		run_count += 1
		mutex.unlock()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_write_shader = RID()
		_write_pipe = RID()
		_fill_shader = RID()
		_fill_pipe = RID()
		_draw_shader = RID()
		_draw_pipe = RID()
		_draw_fb_fmt = -1
		_dispatch_args_buf = RID()
		_draw_args_buf = RID()
		_vbuf = RID()
		_va = RID()


# ---------------------------------------------------------------------------
# 10. PushConstantsSetsEffect: many dispatches in one compute list, changing
#     push constants and uniform sets, without and with compute_list_add_barrier
# ---------------------------------------------------------------------------
class PushConstantsSetsEffect extends CompositorEffect:
	# Part A (no barrier): 8 disjoint 8x8 tiles in top row y in [0, 8),
	# reading 4 different uniform buffers and per-dispatch push constants.
	const TILE_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform writeonly image2D color_image;
layout(std140, set = 1, binding = 0) uniform Palette {
	vec4 base_color;
} pal;
layout(push_constant, std430) uniform Params {
	int tile_x;
	int tile_y;
	float scale_r;
	float add_b;
} params;
void main() {
	ivec2 uv = ivec2(params.tile_x * 8, params.tile_y * 8) + ivec2(gl_LocalInvocationID.xy);
	ivec2 sz = imageSize(color_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	vec3 rgb = vec3(pal.base_color.r * params.scale_r, pal.base_color.g, pal.base_color.b + params.add_b);
	imageStore(color_image, uv, vec4(rgb, 1.0));
}
"""
	# Part B (with barrier): 6-step read-after-write chain on an 8-element vec4
	# storage buffer, changing uniform sets and push constants on every step,
	# then copying to bottom row y in [8, 16) inside the SAME compute list.
	const CHAIN_INIT_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 1, local_size_z = 1) in;
layout(std430, set = 0, binding = 0) buffer ChainBuf {
	vec4 vals[8];
} chain_buf;
layout(push_constant, std430) uniform Params {
	vec4 init_base;
} params;
void main() {
	uint i = gl_GlobalInvocationID.x;
	if (i >= 8u) {
		return;
	}
	float lane = float(i) * 0.05;
	chain_buf.vals[i] = vec4(params.init_base.r + lane, params.init_base.g + lane * 0.5, params.init_base.b, 1.0);
}
"""
	const CHAIN_STEP_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 1, local_size_z = 1) in;
layout(std430, set = 0, binding = 0) buffer ChainBuf {
	vec4 vals[8];
} chain_buf;
layout(std140, set = 1, binding = 0) uniform StepWeights {
	vec4 mul_w;
} sw;
layout(push_constant, std430) uniform Params {
	vec4 add_v;
} params;
void main() {
	uint i = gl_GlobalInvocationID.x;
	if (i >= 8u) {
		return;
	}
	vec4 prev = chain_buf.vals[i];
	chain_buf.vals[i] = vec4(prev.rgb * sw.mul_w.rgb + params.add_v.rgb, 1.0);
}
"""
	const CHAIN_OUT_CODE := """#version 450
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(std430, set = 0, binding = 0) readonly buffer ChainBuf {
	vec4 vals[8];
} chain_buf;
layout(rgba16f, set = 0, binding = 1) uniform writeonly image2D color_image;
void main() {
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	ivec2 uv = ivec2(p.x, p.y + 8);
	ivec2 sz = imageSize(color_image);
	if (uv.x >= sz.x || uv.y >= sz.y) {
		return;
	}
	int lane = clamp(p.x / 8, 0, 7);
	imageStore(color_image, uv, vec4(chain_buf.vals[lane].rgb, 1.0));
}
"""
	var palettes: Array[Color] = []
	var tile_scales: Array[float] = []
	var tile_adds: Array[float] = []
	var chain_init_base := Color(0.1, 0.2, 0.05, 1.0)
	var chain_weights: Array[Vector3] = []
	var chain_adds: Array[Vector3] = []
	var mutex := Mutex.new()
	var errors: Array[String] = []
	var run_count := 0

	var _tile_shader := RID()
	var _tile_pipe := RID()
	var _init_shader := RID()
	var _init_pipe := RID()
	var _step_shader := RID()
	var _step_pipe := RID()
	var _out_shader := RID()
	var _out_pipe := RID()
	var _pal_ubos: Array[RID] = []
	var _weight_ubos: Array[RID] = []
	var _chain_buf := RID()
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_TRANSPARENT

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		var helper := RdHelp
		if not _tile_shader.is_valid():
			var errs: Array[String] = []
			_tile_shader = helper.compile_compute(rd, TILE_CODE, errs)
			_init_shader = helper.compile_compute(rd, CHAIN_INIT_CODE, errs)
			_step_shader = helper.compile_compute(rd, CHAIN_STEP_CODE, errs)
			_out_shader = helper.compile_compute(rd, CHAIN_OUT_CODE, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_tile_shader)
			_tile_pipe = rd.compute_pipeline_create(_tile_shader)
			_owned.append(_tile_pipe)
			_owned.append(_init_shader)
			_init_pipe = rd.compute_pipeline_create(_init_shader)
			_owned.append(_init_pipe)
			_owned.append(_step_shader)
			_step_pipe = rd.compute_pipeline_create(_step_shader)
			_owned.append(_step_pipe)
			_owned.append(_out_shader)
			_out_pipe = rd.compute_pipeline_create(_out_shader)
			_owned.append(_out_pipe)

			for pal in palettes:
				var bytes := PackedFloat32Array([pal.r, pal.g, pal.b, 1.0]).to_byte_array()
				var ubo := rd.uniform_buffer_create(16, bytes)
				_pal_ubos.append(ubo)
				_owned.append(ubo)

			for w in chain_weights:
				var bytes := PackedFloat32Array([w.x, w.y, w.z, 1.0]).to_byte_array()
				var ubo := rd.uniform_buffer_create(16, bytes)
				_weight_ubos.append(ubo)
				_owned.append(ubo)

			var zeros := PackedByteArray()
			zeros.resize(8 * 16)
			zeros.fill(0)
			_chain_buf = rd.storage_buffer_create(zeros.size(), zeros)
			_owned.append(_chain_buf)

		var color_tex := rb.get_color_layer(0)

		var u_tile_dst := UniformSetCacheRD.get_cache(_tile_shader, 0, [
			helper.uniform_image(0, color_tex),
		])
		var u_chain_init := UniformSetCacheRD.get_cache(_init_shader, 0, [
			helper.uniform_storage_buffer(0, _chain_buf),
		])
		var u_chain_step := UniformSetCacheRD.get_cache(_step_shader, 0, [
			helper.uniform_storage_buffer(0, _chain_buf),
		])
		var u_chain_out := UniformSetCacheRD.get_cache(_out_shader, 0, [
			helper.uniform_storage_buffer(0, _chain_buf),
			helper.uniform_image(1, color_tex),
		])

		# Single compute list combining:
		# - 8 independent tile dispatches (no barrier between them)
		# - init + 5 dependent chain dispatches + output copy (with barriers)
		var cl := rd.compute_list_begin()

		rd.compute_list_bind_compute_pipeline(cl, _tile_pipe)
		rd.compute_list_bind_uniform_set(cl, u_tile_dst, 0)
		for i in range(8):
			var u_pal := UniformSetCacheRD.get_cache(_tile_shader, 1, [
				helper.uniform_buffer(0, _pal_ubos[i % _pal_ubos.size()]),
			])
			rd.compute_list_bind_uniform_set(cl, u_pal, 1)
			var pc := PackedByteArray()
			pc.resize(16)
			pc.encode_s32(0, i)
			pc.encode_s32(4, 0)
			pc.encode_float(8, tile_scales[i])
			pc.encode_float(12, tile_adds[i])
			rd.compute_list_set_push_constant(cl, pc, pc.size())
			rd.compute_list_dispatch(cl, 1, 1, 1)
			# No barrier: disjoint 8x8 tiles and immutable UBOs.

		# Dependent chain: each step reads what the previous step wrote.
		rd.compute_list_bind_compute_pipeline(cl, _init_pipe)
		rd.compute_list_bind_uniform_set(cl, u_chain_init, 0)
		var pc_init := PackedFloat32Array([
			chain_init_base.r, chain_init_base.g, chain_init_base.b, 1.0,
		]).to_byte_array()
		rd.compute_list_set_push_constant(cl, pc_init, pc_init.size())
		rd.compute_list_dispatch(cl, 1, 1, 1)
		rd.compute_list_add_barrier(cl)

		rd.compute_list_bind_compute_pipeline(cl, _step_pipe)
		rd.compute_list_bind_uniform_set(cl, u_chain_step, 0)
		for k in range(chain_adds.size()):
			var u_w := UniformSetCacheRD.get_cache(_step_shader, 1, [
				helper.uniform_buffer(0, _weight_ubos[k % _weight_ubos.size()]),
			])
			rd.compute_list_bind_uniform_set(cl, u_w, 1)
			var a := chain_adds[k]
			var pc_step := PackedFloat32Array([a.x, a.y, a.z, 0.0]).to_byte_array()
			rd.compute_list_set_push_constant(cl, pc_step, pc_step.size())
			rd.compute_list_dispatch(cl, 1, 1, 1)
			rd.compute_list_add_barrier(cl)

		rd.compute_list_bind_compute_pipeline(cl, _out_pipe)
		rd.compute_list_bind_uniform_set(cl, u_chain_out, 0)
		rd.compute_list_dispatch(cl, 8, 1, 1)

		rd.compute_list_end()

		mutex.lock()
		run_count += 1
		mutex.unlock()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_tile_shader = RID()
		_tile_pipe = RID()
		_init_shader = RID()
		_init_pipe = RID()
		_step_shader = RID()
		_step_pipe = RID()
		_out_shader = RID()
		_out_pipe = RID()
		_pal_ubos.clear()
		_weight_ubos.clear()
		_chain_buf = RID()


# ---------------------------------------------------------------------------
# 11. MsaaPostOpaqueProbeEffect: verifies access_resolved_color triggers a
#     mid-frame resolve at POST_OPAQUE by sampling resolved color into a buffer
# ---------------------------------------------------------------------------
class MsaaPostOpaqueProbeEffect extends CompositorEffect:
	const PROBE_CODE := """#version 450
layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;
layout(rgba16f, set = 0, binding = 0) uniform readonly image2D resolved_color;
layout(std430, set = 0, binding = 1) writeonly buffer OutBuf {
	vec4 samples[3];
} out_buf;
layout(push_constant, std430) uniform Params {
	ivec2 pt_inside;
	ivec2 pt_outside;
	ivec2 pt_edge;
	ivec2 _pad;
} params;
void main() {
	out_buf.samples[0] = imageLoad(resolved_color, params.pt_inside);
	out_buf.samples[1] = imageLoad(resolved_color, params.pt_outside);
	out_buf.samples[2] = imageLoad(resolved_color, params.pt_edge);
}
"""
	var pt_inside := Vector2i(6, 24)
	var pt_outside := Vector2i(24, 6)
	var pt_edge := Vector2i(16, 16)
	var mutex := Mutex.new()
	var errors: Array[String] = []
	var probe_buf := RID()

	var _shader := RID()
	var _pipeline := RID()
	var _owned: Array[RID] = []

	func _init() -> void:
		effect_callback_type = EFFECT_CALLBACK_TYPE_POST_OPAQUE
		access_resolved_color = true

	func _render_callback(p_callback_type: int, p_render_data: RenderData) -> void:
		if p_callback_type != effect_callback_type:
			return
		var rd := RenderingServer.get_rendering_device()
		var rb := p_render_data.get_render_scene_buffers() as RenderSceneBuffersRD
		if rd == null or rb == null:
			return

		var helper := RdHelp
		if not _shader.is_valid():
			var errs: Array[String] = []
			_shader = helper.compile_compute(rd, PROBE_CODE, errs)
			if not errs.is_empty():
				mutex.lock()
				errors.append_array(errs)
				mutex.unlock()
				return
			_owned.append(_shader)
			_pipeline = rd.compute_pipeline_create(_shader)
			_owned.append(_pipeline)
			var zeros := PackedByteArray()
			zeros.resize(3 * 16)
			zeros.fill(0)
			probe_buf = rd.storage_buffer_create(zeros.size(), zeros)
			_owned.append(probe_buf)

		var resolved := rb.get_texture(&"render_buffers", &"color")
		var uset := UniformSetCacheRD.get_cache(_shader, 0, [
			helper.uniform_image(0, resolved),
			helper.uniform_storage_buffer(1, probe_buf),
		])
		var pc := PackedInt32Array([
			pt_inside.x, pt_inside.y,
			pt_outside.x, pt_outside.y,
			pt_edge.x, pt_edge.y,
			0, 0,
		]).to_byte_array()

		var cl := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cl, _pipeline)
		rd.compute_list_bind_uniform_set(cl, uset, 0)
		rd.compute_list_set_push_constant(cl, pc, pc.size())
		rd.compute_list_dispatch(cl, 1, 1, 1)
		rd.compute_list_end()

	func cleanup() -> void:
		RdHelp.free_rids(RenderingServer.get_rendering_device(), _owned)
		_shader = RID()
		_pipeline = RID()
		probe_buf = RID()
