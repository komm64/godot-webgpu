/**************************************************************************/
/*  rendering_device_driver_webgpu_pipeline.cpp                           */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "rendering_device_driver_webgpu.h"

#include "core/math/math_funcs.h"
#include "core/templates/hashfuncs.h"
#include "drivers/webgpu/rendering_context_driver_webgpu.h"

#include <webgpu/webgpu.h>

#include <cstdint>
#include <cstring>
#include <string>

extern "C" int godot_js_webgpu_suspend(); // library_godot_webgpu.js, suspends via JSPI.
extern "C" void godot_js_webgpu_resume(); // Same, ends that wait.
extern "C" int godot_js_webgpu_can_suspend(); // Same, 0 without JSPI or below a JavaScript frame.

namespace {

struct ErrorScopeContext {
	String context_name;
	void (*on_done)(bool p_failed, void *p_userdata) = nullptr;
	void *userdata = nullptr;
};

static void _error_scope_callback(
		WGPUPopErrorScopeStatus p_status,
		WGPUErrorType p_type,
		WGPUStringView p_message,
		void *p_userdata1,
		void *p_userdata2) {
	ErrorScopeContext *ctx = static_cast<ErrorScopeContext *>(p_userdata1);
	if (!ctx) {
		return;
	}

	bool failed = false;
	if (p_status != WGPUPopErrorScopeStatus_Success) {
		failed = true;
		ERR_PRINT(vformat("WebGPU: popErrorScope failed for %s (status %d).", ctx->context_name, int(p_status)));
	} else if (p_type != WGPUErrorType_NoError) {
		failed = true;
		String msg;
		if (p_message.data != nullptr) {
			if (p_message.length == WGPU_STRLEN) {
				msg = String::utf8(p_message.data);
			} else if (p_message.length > 0) {
				msg = String::utf8(p_message.data, int(p_message.length));
			}
		}
		ERR_PRINT(vformat("WebGPU: error in %s (type %d): %s", ctx->context_name, int(p_type), msg));
	}

	if (ctx->on_done) {
		ctx->on_done(failed, ctx->userdata);
	}

	memdelete(ctx);
}

static void _webgpu_pop_error_scope(WGPUDevice p_device, const String &p_context_name, void (*p_on_done)(bool, void *), void *p_userdata) {
	ErrorScopeContext *ctx = memnew(ErrorScopeContext);
	ctx->context_name = p_context_name;
	ctx->on_done = p_on_done;
	ctx->userdata = p_userdata;

	WGPUPopErrorScopeCallbackInfo cb = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = _error_scope_callback;
	cb.userdata1 = ctx;
	cb.userdata2 = nullptr;

	wgpuDevicePopErrorScope(p_device, cb);
}

} // namespace

void webgpu_pop_error_scope(WGPUDevice p_device, const String &p_context_name) {
	_webgpu_pop_error_scope(p_device, p_context_name, nullptr, nullptr);
}

namespace {

static WGPUCompareFunction _pipeline_compare_op_to_wgpu(RDD::CompareOperator p_op) {
	switch (p_op) {
		case RDD::COMPARE_OP_NEVER:
			return WGPUCompareFunction_Never;
		case RDD::COMPARE_OP_LESS:
			return WGPUCompareFunction_Less;
		case RDD::COMPARE_OP_EQUAL:
			return WGPUCompareFunction_Equal;
		case RDD::COMPARE_OP_LESS_OR_EQUAL:
			return WGPUCompareFunction_LessEqual;
		case RDD::COMPARE_OP_GREATER:
			return WGPUCompareFunction_Greater;
		case RDD::COMPARE_OP_NOT_EQUAL:
			return WGPUCompareFunction_NotEqual;
		case RDD::COMPARE_OP_GREATER_OR_EQUAL:
			return WGPUCompareFunction_GreaterEqual;
		case RDD::COMPARE_OP_ALWAYS:
		default:
			return WGPUCompareFunction_Always;
	}
}

static WGPUStencilOperation _stencil_op_to_wgpu(RDD::StencilOperation p_op) {
	switch (p_op) {
		case RDD::STENCIL_OP_KEEP:
			return WGPUStencilOperation_Keep;
		case RDD::STENCIL_OP_ZERO:
			return WGPUStencilOperation_Zero;
		case RDD::STENCIL_OP_REPLACE:
			return WGPUStencilOperation_Replace;
		case RDD::STENCIL_OP_INCREMENT_AND_CLAMP:
			return WGPUStencilOperation_IncrementClamp;
		case RDD::STENCIL_OP_DECREMENT_AND_CLAMP:
			return WGPUStencilOperation_DecrementClamp;
		case RDD::STENCIL_OP_INVERT:
			return WGPUStencilOperation_Invert;
		case RDD::STENCIL_OP_INCREMENT_AND_WRAP:
			return WGPUStencilOperation_IncrementWrap;
		case RDD::STENCIL_OP_DECREMENT_AND_WRAP:
			return WGPUStencilOperation_DecrementWrap;
		default:
			return WGPUStencilOperation_Keep;
	}
}

static WGPUBlendFactor _blend_factor_to_wgpu(RDD::BlendFactor p_factor) {
	switch (p_factor) {
		case RDD::BLEND_FACTOR_ZERO:
			return WGPUBlendFactor_Zero;
		case RDD::BLEND_FACTOR_ONE:
			return WGPUBlendFactor_One;
		case RDD::BLEND_FACTOR_SRC_COLOR:
			return WGPUBlendFactor_Src;
		case RDD::BLEND_FACTOR_ONE_MINUS_SRC_COLOR:
			return WGPUBlendFactor_OneMinusSrc;
		case RDD::BLEND_FACTOR_DST_COLOR:
			return WGPUBlendFactor_Dst;
		case RDD::BLEND_FACTOR_ONE_MINUS_DST_COLOR:
			return WGPUBlendFactor_OneMinusDst;
		case RDD::BLEND_FACTOR_SRC_ALPHA:
			return WGPUBlendFactor_SrcAlpha;
		case RDD::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
			return WGPUBlendFactor_OneMinusSrcAlpha;
		case RDD::BLEND_FACTOR_DST_ALPHA:
			return WGPUBlendFactor_DstAlpha;
		case RDD::BLEND_FACTOR_ONE_MINUS_DST_ALPHA:
			return WGPUBlendFactor_OneMinusDstAlpha;
		case RDD::BLEND_FACTOR_CONSTANT_COLOR:
		case RDD::BLEND_FACTOR_CONSTANT_ALPHA:
			return WGPUBlendFactor_Constant;
		case RDD::BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR:
		case RDD::BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA:
			return WGPUBlendFactor_OneMinusConstant;
		case RDD::BLEND_FACTOR_SRC_ALPHA_SATURATE:
			return WGPUBlendFactor_SrcAlphaSaturated;
		case RDD::BLEND_FACTOR_SRC1_COLOR:
			return WGPUBlendFactor_Src1;
		case RDD::BLEND_FACTOR_ONE_MINUS_SRC1_COLOR:
			return WGPUBlendFactor_OneMinusSrc1;
		case RDD::BLEND_FACTOR_SRC1_ALPHA:
			return WGPUBlendFactor_Src1Alpha;
		case RDD::BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA:
			return WGPUBlendFactor_OneMinusSrc1Alpha;
		default:
			return WGPUBlendFactor_One;
	}
}

static WGPUBlendOperation _blend_op_to_wgpu(RDD::BlendOperation p_op) {
	switch (p_op) {
		case RDD::BLEND_OP_ADD:
			return WGPUBlendOperation_Add;
		case RDD::BLEND_OP_SUBTRACT:
			return WGPUBlendOperation_Subtract;
		case RDD::BLEND_OP_REVERSE_SUBTRACT:
			return WGPUBlendOperation_ReverseSubtract;
		case RDD::BLEND_OP_MINIMUM:
			return WGPUBlendOperation_Min;
		case RDD::BLEND_OP_MAXIMUM:
			return WGPUBlendOperation_Max;
		default:
			return WGPUBlendOperation_Add;
	}
}

static bool _blend_op_uses_factors(RDD::BlendOperation p_op) {
	return p_op != RDD::BLEND_OP_MINIMUM && p_op != RDD::BLEND_OP_MAXIMUM;
}

static bool _blend_factor_is_constant_color(RDD::BlendFactor p_factor) {
	return p_factor == RDD::BLEND_FACTOR_CONSTANT_COLOR || p_factor == RDD::BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
}

static bool _blend_factor_is_constant_alpha(RDD::BlendFactor p_factor) {
	return p_factor == RDD::BLEND_FACTOR_CONSTANT_ALPHA || p_factor == RDD::BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
}

static WGPUBlendComponent _blend_component_to_wgpu(RDD::BlendOperation p_op, RDD::BlendFactor p_src, RDD::BlendFactor p_dst) {
	WGPUBlendComponent component = WGPU_BLEND_COMPONENT_INIT;
	component.operation = _blend_op_to_wgpu(p_op);
	// Minimum and maximum ignore the factors, and WebGPU accepts only One there.
	const bool ignores_factors = !_blend_op_uses_factors(p_op);
	component.srcFactor = ignores_factors ? WGPUBlendFactor_One : _blend_factor_to_wgpu(p_src);
	component.dstFactor = ignores_factors ? WGPUBlendFactor_One : _blend_factor_to_wgpu(p_dst);
	return component;
}

static bool _primitive_to_wgpu(RDD::RenderPrimitive p_prim, WGPUPrimitiveTopology &r_topology, bool &r_is_strip) {
	r_is_strip = false;
	switch (p_prim) {
		case RDD::RENDER_PRIMITIVE_POINTS:
			r_topology = WGPUPrimitiveTopology_PointList;
			return true;
		case RDD::RENDER_PRIMITIVE_LINES:
			r_topology = WGPUPrimitiveTopology_LineList;
			return true;
		case RDD::RENDER_PRIMITIVE_LINESTRIPS:
			r_topology = WGPUPrimitiveTopology_LineStrip;
			r_is_strip = true;
			return true;
		case RDD::RENDER_PRIMITIVE_TRIANGLES:
			r_topology = WGPUPrimitiveTopology_TriangleList;
			return true;
		case RDD::RENDER_PRIMITIVE_TRIANGLE_STRIPS:
		case RDD::RENDER_PRIMITIVE_TRIANGLE_STRIPS_WITH_RESTART_INDEX:
			r_topology = WGPUPrimitiveTopology_TriangleStrip;
			r_is_strip = true;
			return true;
		default:
			return false;
	}
}

static WGPUCullMode _cull_mode_to_wgpu(RDD::PolygonCullMode p_mode) {
	switch (p_mode) {
		case RDD::POLYGON_CULL_FRONT:
			return WGPUCullMode_Front;
		case RDD::POLYGON_CULL_BACK:
			return WGPUCullMode_Back;
		case RDD::POLYGON_CULL_DISABLED:
		default:
			return WGPUCullMode_None;
	}
}

// Godot flips nothing on Vulkan; keep a single direct CW/CCW mapping.
static WGPUFrontFace _front_face_to_wgpu(RDD::PolygonFrontFace p_face) {
	return (p_face == RDD::POLYGON_FRONT_FACE_COUNTER_CLOCKWISE) ? WGPUFrontFace_CCW : WGPUFrontFace_CW;
}

static void _build_stage_constants(
		const LocalVector<RDD::ShaderSpecializationConstant> &p_shader_specs,
		const LocalVector<uint32_t> &p_unsigned_ids,
		const RDD::PipelineSpecializationConstant *p_values,
		uint32_t p_value_count,
		RDD::ShaderStage p_stage_bit,
		LocalVector<std::string> &r_key_storage,
		LocalVector<WGPUConstantEntry> &r_entries) {
	r_key_storage.clear();
	r_entries.clear();
	if (p_value_count == 0 || !p_values) {
		return;
	}
	r_key_storage.reserve(p_value_count);
	r_entries.reserve(p_value_count);

	for (uint32_t i = 0; i < p_value_count; i++) {
		const RDD::PipelineSpecializationConstant &sc = p_values[i];
		// Only pass specialization constants that the shader declares for this stage: WebGPU
		// rejects a key that the module does not declare.
		bool used_in_stage = false;
		for (uint32_t s = 0; s < p_shader_specs.size(); s++) {
			if (p_shader_specs[s].constant_id == sc.constant_id) {
				used_in_stage = p_shader_specs[s].stages.has_flag(p_stage_bit);
				break;
			}
		}
		if (!used_in_stage) {
			continue;
		}

		r_key_storage.push_back(std::to_string(sc.constant_id));
		WGPUConstantEntry entry = WGPU_CONSTANT_ENTRY_INIT;
		entry.key = WGPUStringView{ nullptr, 0 }; // Fixed up below after vector stops reallocating.
		switch (sc.type) {
			case RDD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL:
				entry.value = sc.bool_value ? 1.0 : 0.0;
				break;
			case RDD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT:
				// A u32 override needs the unsigned value: uint constants with bit 31 set would
				// otherwise become negative and fail pipeline creation.
				entry.value = p_unsigned_ids.has(sc.constant_id) ? double(uint32_t(sc.int_value)) : double(int32_t(sc.int_value));
				break;
			case RDD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT:
				entry.value = double(sc.float_value);
				break;
		}
		r_entries.push_back(entry);
	}

	for (uint32_t i = 0; i < r_entries.size(); i++) {
		r_entries[i].key = WGPUStringView{ r_key_storage[i].c_str(), r_key_storage[i].size() };
	}
}

static bool _wgpu_format_is_uint(WGPUTextureFormat p_fmt) {
	switch (p_fmt) {
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGB10A2Uint:
			return true;
		default:
			return false;
	}
}

static bool _wgpu_format_is_sint(WGPUTextureFormat p_fmt) {
	switch (p_fmt) {
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_RG8Sint:
		case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_RG16Sint:
		case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA32Sint:
			return true;
		default:
			return false;
	}
}

} // namespace

/******************/
/**** PIPELINE ****/
/******************/

// Pipelines are created asynchronously and in parallel. Drawing with one that is
// still compiling waits in _wait_for_used_pipelines(), or creates it synchronously
// where the frame can't wait.
// Creations queue and start a few at a time, except that the ones a frame waits for
// never queue behind the others.
void RenderingDeviceDriverWebGPU::_pipeline_job_queue(Pipeline *p_pipeline, const String &p_label, WGPURenderPipeline *p_render_slot, WGPUIndexFormat p_strip_index_format) {
	PipelineJob *job = memnew(PipelineJob);
	job->driver = this;
	job->pipeline = p_pipeline;
	job->render_slot = p_render_slot;
	job->strip_index_format = p_strip_index_format;
	job->label = p_label;
	if (const Pipeline::RenderDesc *rd = p_pipeline->render_desc) {
		uint32_t h = hash_murmur3_one_64(uint64_t(uintptr_t(rd->vert_module)));
		h = hash_murmur3_one_64(uint64_t(uintptr_t(rd->frag_module)), h);
		for (const PipelineSpecializationConstant &sc : rd->spec_constants) {
			h = hash_murmur3_one_32(sc.constant_id, h);
			h = hash_murmur3_one_32(sc.int_value, h);
		}
		job->program_hash = hash_fmix32(h);
	}
	pipeline_jobs.push_back(job);
	// The others are requested on first use. If the frame can't wait for them, _pipeline_await()
	// creates them right away, and a request sent here would compile them twice.
	if (p_render_slot != &p_pipeline->render_pipeline_undefined && !godot_js_webgpu_can_suspend()) {
		return;
	}
	_pipeline_jobs_pump();
	if (job->started) {
		_pipeline_requests_flush();
	}
}

// The browser may hold requests back until the current task ends, and loading can keep
// one running for seconds. A submission sends them now, so that they compile meanwhile.
void RenderingDeviceDriverWebGPU::_pipeline_requests_flush() {
	wgpuQueueSubmit(context_driver->wgpu_queue(), 0, nullptr);
}

bool RenderingDeviceDriverWebGPU::_pipeline_job_program_in_flight(const PipelineJob *p_job) const {
	if (p_job->program_hash == 0) {
		return false;
	}
	for (const PipelineJob *job : pipeline_jobs) {
		if (job->started && job->program_hash == p_job->program_hash) {
			return true;
		}
	}
	return false;
}

// The limit leaves out those a frame waits for: the next frame often needs what was
// requested early, and must not wait for a compile that starts only then.
// Pipelines that differ only in fixed state (sample count, formats, culling) start one
// after the other: the browser reuses the compiled shaders of a finished pipeline, but
// compiles them once more for one requested meanwhile.
void RenderingDeviceDriverWebGPU::_pipeline_jobs_pump() {
	for (uint32_t i = 0; i < pipeline_jobs.size(); i++) {
		if (started_pipeline_jobs - awaited_pipeline_jobs >= max_background_pipeline_jobs) {
			return;
		}
		if (!pipeline_jobs[i]->started && !_pipeline_job_program_in_flight(pipeline_jobs[i])) {
			_pipeline_job_start(pipeline_jobs[i]);
		}
	}
}

void RenderingDeviceDriverWebGPU::_pipeline_job_start(PipelineJob *p_job) {
	p_job->started = true;
	started_pipeline_jobs++;
	if (p_job->pipeline->is_compute) {
		_compute_pipeline_job_start(p_job);
	} else {
		_render_pipeline_job_start(p_job);
	}
}

void RenderingDeviceDriverWebGPU::_pipeline_job_finish(PipelineJob *p_job, WGPURenderPipeline p_render, WGPUComputePipeline p_compute, WGPUCreatePipelineAsyncStatus p_status, WGPUStringView p_message) {
	const bool success = p_status == WGPUCreatePipelineAsyncStatus_Success;
	RenderingDeviceDriverWebGPU *driver = p_job->driver;
	if (p_job->pipeline && !p_job->pipeline->is_strip) {
		_render_desc_free(p_job->pipeline);
	}
	if (success && p_job->pipeline) {
		if (p_job->render_slot) {
			*p_job->render_slot = p_render;
		} else {
			p_job->pipeline->compute_pipeline = p_compute;
		}
	} else {
		if (p_render) {
			wgpuRenderPipelineRelease(p_render);
		}
		if (p_compute) {
			wgpuComputePipelineRelease(p_compute);
		}
		if (!success && p_job->pipeline) {
			String msg;
			if (p_message.data != nullptr) {
				msg = p_message.length == WGPU_STRLEN ? String::utf8(p_message.data) : String::utf8(p_message.data, int(p_message.length));
			}
			ERR_PRINT(vformat("WebGPU: failed to create %s pipeline '%s' (status %d): %s", p_job->render_slot ? "render" : "compute", p_job->label, int(p_status), msg));
		}
	}
	if (driver) {
		DeviceScope scope(driver, false);
		if (p_job->pipeline && p_job->render_slot == &p_job->pipeline->render_pipeline_undefined && !*p_job->render_slot) {
			p_job->pipeline->render_pipeline_failed = true;
		}
		driver->pipeline_jobs.erase(p_job);
		driver->started_pipeline_jobs--;
		const bool resume = p_job->awaited && --driver->awaited_pipeline_jobs == 0;
		driver->_pipeline_jobs_pump();
		if (resume) {
			godot_js_webgpu_resume();
		}
	}
	memdelete(p_job);
}

void RenderingDeviceDriverWebGPU::_sync_pipeline_scope_done(bool p_failed, void *p_userdata) {
	SyncPipelineScope *scope = static_cast<SyncPipelineScope *>(p_userdata);
	if (scope->driver) {
		DeviceScope device_scope(scope->driver, false);
		scope->driver->sync_pipeline_scopes.erase(scope);
		if (p_failed && scope->pipeline) {
			if (scope->render_slot) {
				if (scope->render_handle && *scope->render_slot == scope->render_handle) {
					*scope->render_slot = nullptr;
					if (scope->render_slot == &scope->pipeline->render_pipeline_undefined) {
						scope->pipeline->render_pipeline_failed = true;
					}
					scope->driver->_retire_resource(RetiredResource::KIND_RENDER_PIPELINE, scope->render_handle, scope->pipeline->last_use_generation);
				}
			} else if (scope->compute_handle && scope->pipeline->compute_pipeline == scope->compute_handle) {
				scope->pipeline->compute_pipeline = nullptr;
				scope->driver->_retire_resource(RetiredResource::KIND_COMPUTE_PIPELINE, scope->compute_handle, scope->pipeline->last_use_generation);
			}
		}
	}
	memdelete(scope);
}

void RenderingDeviceDriverWebGPU::_pipeline_await(const Pipeline *p_pipeline) {
	DeviceScope scope(this);
	const bool can_suspend = godot_js_webgpu_can_suspend();
	for (uint32_t i = 0; i < pipeline_jobs.size(); i++) {
		PipelineJob *job = pipeline_jobs[i];
		if (job->pipeline != p_pipeline || job->awaited) {
			continue;
		}
		if (can_suspend) {
			job->awaited = true;
			awaited_pipeline_jobs++;
			if (!job->started) {
				_pipeline_job_start(job);
			}
			continue;
		}
		if (job->pipeline->is_compute) {
			_compute_pipeline_job_start(job, true);
		} else {
			_render_pipeline_job_start(job, true);
		}
		if (job->started) {
			job->pipeline = nullptr; // Its callback releases the late handle.
		} else {
			memdelete(job);
			pipeline_jobs.remove_at(i--);
		}
	}
}

// Suspends once, before the encoder and the canvas texture exist, until every
// pipeline used by these command buffers is ready.
void RenderingDeviceDriverWebGPU::_wait_for_used_pipelines(VectorView<CommandBufferID> p_cmd_buffers) {
	using CmdType = WebGPUCommandList::CmdType;
	Pipeline *compute_pipeline = nullptr;
	ReplayState::BoundUniformSetSlot compute_sets[ReplayState::MAX_BIND_GROUPS];
	for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
		if (!p_cmd_buffers[i].id) {
			continue;
		}
		const WebGPUCommandList *cmd_list = reinterpret_cast<const WebGPUCommandList *>(uintptr_t(p_cmd_buffers[i].id));
		Pipeline *render_pipeline = nullptr;
		WGPUIndexFormat index_format = WGPUIndexFormat_Undefined;
		for (uint32_t c = 0; c < cmd_list->cmds.size(); c++) {
			const auto &cmd = cmd_list->cmds[c];
			switch (cmd.type) {
				case CmdType::BIND_INDEX_BUFFER: {
					index_format = cmd.bind_index_buffer.format == INDEX_BUFFER_FORMAT_UINT16 ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32;
				} break;
				case CmdType::BIND_RENDER_PIPELINE: {
					render_pipeline = reinterpret_cast<Pipeline *>(uintptr_t(cmd.bind_pipeline.pipeline.id));
					for (const Pipeline *p = render_pipeline; p && !pipeline_jobs.is_empty(); p = p->next_view) {
						_pipeline_await(p);
					}
				} break;
				case CmdType::BIND_COMPUTE_PIPELINE: {
					compute_pipeline = reinterpret_cast<Pipeline *>(uintptr_t(cmd.bind_pipeline.pipeline.id));
				} break;
				case CmdType::BIND_COMPUTE_UNIFORM_SETS: {
					const UniformSetID *sets = cmd_list->get_array<UniformSetID>(cmd.data_offset);
					for (uint32_t s = 0; s < cmd.bind_uniform_sets.set_count; s++) {
						const uint32_t group = cmd.bind_uniform_sets.first_set_index + s;
						if (group < ReplayState::MAX_BIND_GROUPS) {
							compute_sets[group].set = s < cmd.data_count ? reinterpret_cast<UniformSet *>(uintptr_t(sets[s].id)) : nullptr;
						}
					}
				} break;
				case CmdType::DISPATCH:
				case CmdType::DISPATCH_INDIRECT: {
					Pipeline *used = _compute_pipeline_for_sets(compute_pipeline, compute_sets);
					if (used && !used->compute_pipeline) {
						if (!used->compute_requested) { // First use, see compute_pipeline_create().
							used->compute_requested = true;
							if (_shader_get_pipeline_layout(used->shader) && _shader_get_module(used->shader, SHADER_STAGE_COMPUTE)) {
								_pipeline_job_queue(used, used->shader->name);
							}
						}
						_pipeline_await(used);
					}
				} break;
				case CmdType::DRAW_INDEXED:
				case CmdType::DRAW_INDEXED_INDIRECT:
				case CmdType::DRAW_INDEXED_INDIRECT_COUNT: {
					// Indexed strips need a variant per index format, requested on first use.
					if (render_pipeline && render_pipeline->is_strip) {
						for (Pipeline *p = render_pipeline; p; p = p->next_view) {
							if (!_render_pipeline_get_variant(p, index_format)) {
								_pipeline_await(p);
							}
						}
					}
				} break;
				default:
					break;
			}
		}
	}
	_pipeline_jobs_pump();
	if (awaited_pipeline_jobs > 0 && !godot_js_webgpu_suspend()) {
		for (PipelineJob *job : pipeline_jobs) {
			job->awaited = false;
		}
		awaited_pipeline_jobs = 0;
		ERR_PRINT("WebGPU: could not wait for pipeline compilation.");
	}
}

bool RenderingDeviceDriverWebGPU::render_pipeline_is_ready(PipelineID p_pipeline) {
	return render_pipeline_get_status(p_pipeline) == RENDER_PIPELINE_STATUS_READY;
}

RDD::RenderPipelineStatus RenderingDeviceDriverWebGPU::render_pipeline_get_status(PipelineID p_pipeline) {
	DeviceScope scope(this);
	RenderPipelineStatus status = RENDER_PIPELINE_STATUS_READY;
	for (const Pipeline *p = reinterpret_cast<const Pipeline *>(uintptr_t(p_pipeline.id)); p; p = p->next_view) {
		if (p->render_pipeline_undefined) {
			continue;
		}
		if (p->render_pipeline_failed) {
			return RENDER_PIPELINE_STATUS_FAILED;
		}
		status = RENDER_PIPELINE_STATUS_PENDING;
	}
	return status;
}

void RenderingDeviceDriverWebGPU::_render_pipeline_job_start(PipelineJob *p_job, bool p_synchronous) {
	const Pipeline::RenderDesc &rd = *p_job->pipeline->render_desc;

	// Build contiguous vertex buffer layouts indexed by binding slot.
	uint32_t max_vb_slot = 0;
	for (uint32_t i = 0; i < rd.vertex_bindings.size(); i++) {
		if (rd.vertex_bindings[i].binding + 1U > max_vb_slot) {
			max_vb_slot = rd.vertex_bindings[i].binding + 1U;
		}
	}

	LocalVector<WGPUVertexBufferLayout> vb_layouts;
	vb_layouts.resize(max_vb_slot);
	for (uint32_t i = 0; i < max_vb_slot; i++) {
		vb_layouts[i] = WGPU_VERTEX_BUFFER_LAYOUT_INIT;
		vb_layouts[i].stepMode = WGPUVertexStepMode_Undefined;
		vb_layouts[i].arrayStride = 0;
		vb_layouts[i].attributeCount = 0;
		vb_layouts[i].attributes = nullptr;
	}
	for (uint32_t i = 0; i < rd.vertex_bindings.size(); i++) {
		const RenderingDeviceDriverWebGPU::VertexFormat::Binding &b = rd.vertex_bindings[i];
		WGPUVertexBufferLayout &vbl = vb_layouts[b.binding];
		vbl.stepMode = b.step_mode;
		vbl.arrayStride = b.stride;
		vbl.attributeCount = b.attributes.size();
		vbl.attributes = b.attributes.is_empty() ? nullptr : b.attributes.ptr();
	}

	LocalVector<std::string> vert_const_keys;
	LocalVector<WGPUConstantEntry> vert_consts;
	_build_stage_constants(rd.shader_spec_constants, rd.unsigned_constant_ids, rd.spec_constants.ptr(), rd.spec_constants.size(), RDD::SHADER_STAGE_VERTEX_BIT, vert_const_keys, vert_consts);

	LocalVector<std::string> frag_const_keys;
	LocalVector<WGPUConstantEntry> frag_consts;
	if (rd.frag_module && rd.frag_module != empty_fragment) {
		_build_stage_constants(rd.shader_spec_constants, rd.unsigned_constant_ids, rd.spec_constants.ptr(), rd.spec_constants.size(), RDD::SHADER_STAGE_FRAGMENT_BIT, frag_const_keys, frag_consts);
	}

	// Rebind color target blend pointers into the local blend_states copy.
	LocalVector<WGPUColorTargetState> targets;
	targets.resize(rd.color_targets.size());
	for (uint32_t i = 0; i < rd.color_targets.size(); i++) {
		targets[i] = rd.color_targets[i];
	}
	for (uint32_t i = 0; i < targets.size(); i++) {
		if (i < rd.color_target_has_blend.size() && rd.color_target_has_blend[i] && i < rd.blend_states.size()) {
			targets[i].blend = &rd.blend_states[i];
		} else {
			targets[i].blend = nullptr;
		}
	}

	CharString label_utf8 = p_job->label.utf8();
	WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
	desc.label = WGPUStringView{ label_utf8.get_data(), size_t(label_utf8.length()) };
	desc.layout = rd.pipeline_layout;

	desc.vertex.module = rd.vert_module;
	desc.vertex.entryPoint = WGPU_STRING_VIEW_INIT;
	desc.vertex.constantCount = vert_consts.size();
	desc.vertex.constants = vert_consts.is_empty() ? nullptr : vert_consts.ptr();
	desc.vertex.bufferCount = vb_layouts.size();
	desc.vertex.buffers = vb_layouts.is_empty() ? nullptr : vb_layouts.ptr();

	desc.primitive.topology = rd.topology;
	desc.primitive.stripIndexFormat = p_job->strip_index_format;
	desc.primitive.frontFace = rd.front_face;
	desc.primitive.cullMode = rd.cull_mode;
	desc.primitive.unclippedDepth = rd.unclipped_depth;

	WGPUDepthStencilState ds = rd.depth_stencil;
	desc.depthStencil = rd.has_depth_stencil ? &ds : nullptr;

	desc.multisample.count = rd.sample_count;
	desc.multisample.mask = rd.sample_mask;
	// Vulkan ignores alpha to coverage without multisampling; WebGPU rejects it.
	desc.multisample.alphaToCoverageEnabled = rd.alpha_to_coverage && rd.sample_count > 1;

	WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
	if (rd.frag_module) {
		frag.module = rd.frag_module;
		frag.entryPoint = WGPU_STRING_VIEW_INIT;
		frag.constantCount = frag_consts.size();
		frag.constants = frag_consts.is_empty() ? nullptr : frag_consts.ptr();
		frag.targetCount = targets.size();
		frag.targets = targets.is_empty() ? nullptr : targets.ptr();
		desc.fragment = &frag;
	} else {
		desc.fragment = nullptr;
	}

	if (p_synchronous) {
		wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
		WGPURenderPipeline handle = wgpuDeviceCreateRenderPipeline(device, &desc);
		*p_job->render_slot = handle;
		if (!handle && p_job->render_slot == &p_job->pipeline->render_pipeline_undefined) {
			p_job->pipeline->render_pipeline_failed = true;
		}
		SyncPipelineScope *scope = memnew(SyncPipelineScope);
		scope->driver = this;
		scope->pipeline = p_job->pipeline;
		scope->render_slot = p_job->render_slot;
		scope->render_handle = handle;
		sync_pipeline_scopes.push_back(scope);
		_webgpu_pop_error_scope(device, vformat("render pipeline '%s'", p_job->label), _sync_pipeline_scope_done, scope);
		if (!p_job->pipeline->is_strip) {
			_render_desc_free(p_job->pipeline);
		}
		return;
	}

	WGPUCreateRenderPipelineAsyncCallbackInfo cb = WGPU_CREATE_RENDER_PIPELINE_ASYNC_CALLBACK_INFO_INIT;
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = [](WGPUCreatePipelineAsyncStatus p_status, WGPURenderPipeline p_handle, WGPUStringView p_message, void *p_job, void *) {
		_pipeline_job_finish(static_cast<PipelineJob *>(p_job), p_handle, nullptr, p_status, p_message);
	};
	cb.userdata1 = p_job;
	wgpuDeviceCreateRenderPipelineAsync(device, &desc, cb);
}

RDD::PipelineID RenderingDeviceDriverWebGPU::render_pipeline_create(
		ShaderID p_shader,
		VertexFormatID p_vertex_format,
		RenderPrimitive p_render_primitive,
		PipelineRasterizationState p_rasterization_state,
		PipelineMultisampleState p_multisample_state,
		PipelineDepthStencilState p_depth_stencil_state,
		PipelineColorBlendState p_blend_state,
		VectorView<int32_t> p_color_attachments,
		BitField<PipelineDynamicStateFlags> p_dynamic_state,
		RenderPassID p_render_pass,
		uint32_t p_render_subpass,
		VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	ERR_FAIL_NULL_V_MSG(device, PipelineID(), "WebGPU: device is not initialized.");
	ERR_FAIL_COND_V(!p_shader.id, PipelineID());
	ERR_FAIL_COND_V(!p_render_pass.id, PipelineID());

	Shader *shader = reinterpret_cast<Shader *>(uintptr_t(p_shader.id));
	const RenderPass *rp = reinterpret_cast<const RenderPass *>(uintptr_t(p_render_pass.id));
	ERR_FAIL_COND_V_MSG(p_render_subpass >= rp->subpasses.size(), PipelineID(), "WebGPU: render_pipeline_create subpass index out of range.");
	const Subpass &sp = rp->subpasses[p_render_subpass];

	WGPUPrimitiveTopology topology = WGPUPrimitiveTopology_TriangleList;
	bool is_strip = false;
	if (!_primitive_to_wgpu(p_render_primitive, topology, is_strip)) {
		ERR_FAIL_V_MSG(PipelineID(), vformat("WebGPU: unsupported render primitive %d.", int(p_render_primitive)));
	}

	if (p_rasterization_state.line_width != 1.0f) {
		ERR_PRINT_ONCE("WebGPU: line width other than 1.0 is not supported.");
	}
	if (p_rasterization_state.wireframe) {
		WARN_PRINT_ONCE("WebGPU: wireframe polygon mode is not supported.");
	}
	if (p_rasterization_state.enable_depth_clamp && !features.depth_clip_control) {
		WARN_PRINT_ONCE("WebGPU: depth clamp requested without depth-clip-control feature.");
	}

	const WGPUFrontFace front_face = _front_face_to_wgpu(p_rasterization_state.front_face);
	const WGPUCullMode cull_mode = _cull_mode_to_wgpu(p_rasterization_state.cull_mode);
	const bool unclipped_depth = p_rasterization_state.enable_depth_clamp && features.depth_clip_control;

	const uint32_t sample_count = webgpu_sample_count(p_multisample_state.sample_count);
	// A mask written for a count WebGPU rounded up would leave samples unwritten.
	const bool rounded = TEXTURE_SAMPLES_COUNT[p_multisample_state.sample_count] != sample_count;
	const uint32_t sample_mask = (rounded || p_multisample_state.sample_mask.is_empty()) ? 0xFFFFFFFFU : p_multisample_state.sample_mask[0];
	const bool alpha_to_coverage = p_multisample_state.enable_alpha_to_coverage;
	if (p_multisample_state.enable_alpha_to_one) {
		WARN_PRINT_ONCE("WebGPU: alpha to one is not supported.");
	}

	// Vertex format bindings.
	LocalVector<VertexFormat::Binding> vertex_bindings;
	if (p_vertex_format.id) {
		const VertexFormat *vf = reinterpret_cast<const VertexFormat *>(uintptr_t(p_vertex_format.id));
		vertex_bindings = vf->bindings;
	}

	// Depth / stencil state (only if the subpass has a depth/stencil attachment).
	const bool is_polygon = topology == WGPUPrimitiveTopology_TriangleList || topology == WGPUPrimitiveTopology_TriangleStrip;
	// Points and lines are always front faces; back_op applies only when triangles cull front faces.
	const PipelineDepthStencilState::StencilOperationState &stencil_op =
			(is_polygon && p_rasterization_state.cull_mode == POLYGON_CULL_FRONT)
			? p_depth_stencil_state.back_op
			: p_depth_stencil_state.front_op;
	bool has_depth_stencil = false;
	WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
	const AttachmentReference &ds_ref = sp.depth_stencil_reference;
	if (ds_ref.attachment != AttachmentReference::UNUSED && ds_ref.attachment < rp->attachments.size()) {
		const WGPUTextureFormat ds_fmt = _format_to_wgpu(rp->attachments[ds_ref.attachment].format);
		const bool has_depth = _wgpu_format_has_depth(ds_fmt);
		const bool has_stencil = _wgpu_format_has_stencil(ds_fmt);
		if (ds_fmt != WGPUTextureFormat_Undefined && (has_depth || has_stencil)) {
			has_depth_stencil = true;
			ds.format = ds_fmt;
			if (has_depth) {
				ds.depthWriteEnabled = (!p_rasterization_state.discard_primitives && p_depth_stencil_state.enable_depth_test && p_depth_stencil_state.enable_depth_write) ? WGPUOptionalBool_True : WGPUOptionalBool_False;
				ds.depthCompare = p_depth_stencil_state.enable_depth_test
						? _pipeline_compare_op_to_wgpu(p_depth_stencil_state.depth_compare_operator)
						: WGPUCompareFunction_Always;
			} else {
				ds.depthWriteEnabled = WGPUOptionalBool_False;
				ds.depthCompare = WGPUCompareFunction_Undefined;
			}

			if (p_rasterization_state.depth_bias_enabled && is_polygon) {
				ds.depthBias = int32_t(p_rasterization_state.depth_bias_constant_factor);
				ds.depthBiasSlopeScale = p_rasterization_state.depth_bias_slope_factor;
				ds.depthBiasClamp = p_rasterization_state.depth_bias_clamp;
			}

			if (!p_rasterization_state.discard_primitives && has_stencil && p_depth_stencil_state.enable_stencil) {
				ds.stencilFront.compare = _pipeline_compare_op_to_wgpu(p_depth_stencil_state.front_op.compare);
				ds.stencilFront.failOp = _stencil_op_to_wgpu(p_depth_stencil_state.front_op.fail);
				ds.stencilFront.depthFailOp = _stencil_op_to_wgpu(p_depth_stencil_state.front_op.depth_fail);
				ds.stencilFront.passOp = _stencil_op_to_wgpu(p_depth_stencil_state.front_op.pass);

				ds.stencilBack.compare = _pipeline_compare_op_to_wgpu(p_depth_stencil_state.back_op.compare);
				ds.stencilBack.failOp = _stencil_op_to_wgpu(p_depth_stencil_state.back_op.fail);
				ds.stencilBack.depthFailOp = _stencil_op_to_wgpu(p_depth_stencil_state.back_op.depth_fail);
				ds.stencilBack.passOp = _stencil_op_to_wgpu(p_depth_stencil_state.back_op.pass);

				ds.stencilReadMask = stencil_op.compare_mask;
				ds.stencilWriteMask = stencil_op.write_mask;

				if (is_polygon && p_rasterization_state.cull_mode == POLYGON_CULL_DISABLED) {
					const PipelineDepthStencilState::StencilOperationState &front = p_depth_stencil_state.front_op;
					const PipelineDepthStencilState::StencilOperationState &back = p_depth_stencil_state.back_op;
					const bool back_compares = back.compare != COMPARE_OP_ALWAYS && back.compare != COMPARE_OP_NEVER;
					const bool back_writes = back.fail != STENCIL_OP_KEEP || back.pass != STENCIL_OP_KEEP || back.depth_fail != STENCIL_OP_KEEP;
					const bool back_uses_ref = back_compares || back.fail == STENCIL_OP_REPLACE || back.pass == STENCIL_OP_REPLACE || back.depth_fail == STENCIL_OP_REPLACE;
					if ((back_compares && front.compare_mask != back.compare_mask) ||
							(back_writes && front.write_mask != back.write_mask) ||
							(back_uses_ref && front.reference != back.reference)) {
						WARN_PRINT_ONCE("WebGPU: stencil reference and masks are shared by both faces; using the front face values.");
					}
				}
			} else {
				ds.stencilFront.compare = WGPUCompareFunction_Always;
				ds.stencilFront.failOp = WGPUStencilOperation_Keep;
				ds.stencilFront.depthFailOp = WGPUStencilOperation_Keep;
				ds.stencilFront.passOp = WGPUStencilOperation_Keep;
				ds.stencilBack = ds.stencilFront;
				ds.stencilReadMask = 0xFFFFFFFFU;
				ds.stencilWriteMask = 0U;
			}
		}
	}

	// Color targets from the subpass, matched with p_blend_state and p_color_attachments.
	const bool has_fragment = !p_rasterization_state.discard_primitives && shader->stages_bits.has_flag(SHADER_STAGE_FRAGMENT_BIT);
	LocalVector<WGPUColorTargetState> color_targets;
	LocalVector<WGPUBlendState> blend_states;
	LocalVector<bool> color_target_has_blend;
	bool uses_constant_color = false;
	bool uses_constant_alpha = false;
	bool uses_alpha_constant = false;

	const bool has_attachments = _subpass_has_attachments(*rp, sp);
	// The pipeline must have the color targets of the pass. One without attachments gets a placeholder.
	const bool needs_empty_fragment = !has_fragment && (!has_attachments || !sp.color_references.is_empty());
	if (has_fragment || needs_empty_fragment) {
		const uint32_t target_count = has_attachments ? sp.color_references.size() : 1;
		color_targets.resize(target_count);
		blend_states.resize(target_count);
		color_target_has_blend.resize(target_count);

		for (uint32_t i = 0; i < target_count; i++) {
			color_targets[i] = WGPU_COLOR_TARGET_STATE_INIT;
			blend_states[i] = WGPU_BLEND_STATE_INIT;
			color_target_has_blend[i] = false;

			if (!has_attachments) {
				color_targets[i].format = UNUSED_TARGET_FORMAT;
				color_targets[i].writeMask = WGPUColorWriteMask_None;
				continue;
			}

			const AttachmentReference &ref = sp.color_references[i];
			if (ref.attachment == AttachmentReference::UNUSED || ref.attachment >= rp->attachments.size()) {
				color_targets[i].format = WGPUTextureFormat_Undefined;
				color_targets[i].writeMask = WGPUColorWriteMask_None;
				continue;
			}
			const WGPUTextureFormat fmt = _format_to_wgpu(rp->attachments[ref.attachment].format);
			if (fmt == WGPUTextureFormat_Undefined) {
				ERR_FAIL_V_MSG(PipelineID(), vformat("WebGPU: unsupported color attachment format %d in render_pipeline_create.", int(rp->attachments[ref.attachment].format)));
			}
			color_targets[i].format = fmt;
			color_targets[i].writeMask = WGPUColorWriteMask_None;
		}

		auto apply_blend_attachment = [&](uint32_t p_target_idx, const PipelineColorBlendState::Attachment &p_ba) {
			if (p_target_idx >= target_count || color_targets[p_target_idx].format == WGPUTextureFormat_Undefined) {
				return;
			}
			WGPUColorWriteMask mask = WGPUColorWriteMask_None;
			if (p_ba.write_r) {
				mask |= WGPUColorWriteMask_Red;
			}
			if (p_ba.write_g) {
				mask |= WGPUColorWriteMask_Green;
			}
			if (p_ba.write_b) {
				mask |= WGPUColorWriteMask_Blue;
			}
			if (p_ba.write_a) {
				mask |= WGPUColorWriteMask_Alpha;
			}
			color_targets[p_target_idx].writeMask = mask;

			// WebGPU rejects a blend state on formats that can't blend. Other APIs ignore it on integer ones.
			const WGPUTextureFormat format = color_targets[p_target_idx].format;
			if (!p_ba.enable_blend || _wgpu_format_is_uint(format) || _wgpu_format_is_sint(format)) {
				return;
			}
			if (!features.float32_blendable && (format == WGPUTextureFormat_R32Float || format == WGPUTextureFormat_RG32Float || format == WGPUTextureFormat_RGBA32Float)) {
				WARN_PRINT_ONCE("WebGPU: this device cannot blend 32-bit float color attachments. Draws replace their contents instead.");
				return;
			}
			WGPUBlendState &bs = blend_states[p_target_idx];
			bs.color = _blend_component_to_wgpu(p_ba.color_blend_op, p_ba.src_color_blend_factor, p_ba.dst_color_blend_factor);
			bs.alpha = _blend_component_to_wgpu(p_ba.alpha_blend_op, p_ba.src_alpha_blend_factor, p_ba.dst_alpha_blend_factor);
			color_target_has_blend[p_target_idx] = true;

			if (_blend_op_uses_factors(p_ba.color_blend_op)) {
				uses_constant_color = uses_constant_color || _blend_factor_is_constant_color(p_ba.src_color_blend_factor) || _blend_factor_is_constant_color(p_ba.dst_color_blend_factor);
				uses_constant_alpha = uses_constant_alpha || _blend_factor_is_constant_alpha(p_ba.src_color_blend_factor) || _blend_factor_is_constant_alpha(p_ba.dst_color_blend_factor);
			}
			if (_blend_op_uses_factors(p_ba.alpha_blend_op)) {
				uses_alpha_constant = uses_alpha_constant ||
						_blend_factor_is_constant_color(p_ba.src_alpha_blend_factor) || _blend_factor_is_constant_alpha(p_ba.src_alpha_blend_factor) ||
						_blend_factor_is_constant_color(p_ba.dst_alpha_blend_factor) || _blend_factor_is_constant_alpha(p_ba.dst_alpha_blend_factor);
			}
		};

		// Slot i is color target i; p_color_attachments[i] is the framebuffer
		// attachment index behind it (UNUSED leaves the slot masked off).
		for (uint32_t i = 0; has_fragment && has_attachments && i < target_count && i < uint32_t(p_blend_state.attachments.size()); i++) {
			if (i < p_color_attachments.size() && p_color_attachments[i] == ATTACHMENT_UNUSED) {
				continue;
			}
			apply_blend_attachment(i, p_blend_state.attachments[i]);
		}
	}

	if (uses_constant_color && uses_constant_alpha) {
		WARN_PRINT_ONCE("WebGPU: blending colours with both constant colour and constant alpha factors in one pipeline is not supported; using the constant colour.");
	}

	Pipeline *pipe = memnew(Pipeline);
	pipe->is_compute = false;
	pipe->is_strip = is_strip;
	pipe->enable_stencil = has_depth_stencil && _wgpu_format_has_stencil(ds.format) && p_depth_stencil_state.enable_stencil;
	pipe->stencil_reference = stencil_op.reference;
	pipe->sample_count = sample_count;
	pipe->has_static_blend_constant = !p_dynamic_state.has_flag(DYNAMIC_STATE_BLEND_CONSTANTS);
	pipe->uses_blend_constant = uses_constant_color || uses_constant_alpha || uses_alpha_constant;
	pipe->blend_constant_is_alpha = uses_constant_alpha && !uses_constant_color;
	pipe->blend_constant = p_blend_state.blend_constant;
	pipe->shader = shader;

	// The job may start after shader_destroy_modules(), so keep references.
	Pipeline::RenderDesc *rd = memnew(Pipeline::RenderDesc);
	rd->topology = topology;
	rd->front_face = front_face;
	rd->cull_mode = cull_mode;
	rd->unclipped_depth = unclipped_depth;
	rd->sample_count = sample_count;
	rd->sample_mask = sample_mask;
	rd->alpha_to_coverage = has_fragment && alpha_to_coverage;
	rd->has_depth_stencil = has_depth_stencil;
	rd->depth_stencil = ds;
	rd->vertex_bindings = vertex_bindings;
	rd->color_targets = color_targets;
	rd->blend_states = blend_states;
	rd->color_target_has_blend = color_target_has_blend;
	rd->shader_spec_constants = shader->specialization_constants;
	rd->spec_constants.resize(p_specialization_constants.size());
	for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
		rd->spec_constants[i] = p_specialization_constants[i];
	}
	pipe->render_desc = rd;
	pipe->unread_alias_mask = _unread_alias_mask(shader, p_specialization_constants);

	_on_device([=] {
		// On another thread the caller already has the pipeline, so a failure here must be recorded.
		pipe->render_pipeline_failed = !_shader_get_pipeline_layout(shader);
		ERR_FAIL_COND(pipe->render_pipeline_failed);
		WGPUShaderModule vert = _shader_get_module(shader, SHADER_STAGE_VERTEX);
		pipe->render_pipeline_failed = !vert;
		ERR_FAIL_NULL_MSG(vert, vformat("WebGPU: missing vertex module for shader '%s'.", shader->name));
		if (needs_empty_fragment && !empty_fragment) {
			WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
			source.code = WGPUStringView{ "@fragment fn main() {}", WGPU_STRLEN };
			WGPUShaderModuleDescriptor desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
			desc.nextInChain = &source.chain;
			empty_fragment = wgpuDeviceCreateShaderModule(device, &desc);
		}
		WGPUShaderModule frag = has_fragment ? _shader_get_module(shader, SHADER_STAGE_FRAGMENT) : (needs_empty_fragment ? empty_fragment : nullptr);
		pipe->render_pipeline_failed = (has_fragment || needs_empty_fragment) && !frag;
		ERR_FAIL_COND_MSG(pipe->render_pipeline_failed, vformat("WebGPU: missing fragment module for shader '%s'.", shader->name));
		rd->vert_module = vert;
		wgpuShaderModuleAddRef(vert);
		rd->frag_module = frag;
		if (rd->frag_module) {
			wgpuShaderModuleAddRef(rd->frag_module);
		}
		rd->unsigned_constant_ids = shader->unsigned_constant_ids; // Known once the modules exist.
		rd->pipeline_layout = shader->pipeline_layout;
		wgpuPipelineLayoutAddRef(rd->pipeline_layout);
		_pipeline_job_queue(pipe, shader->name, &pipe->render_pipeline_undefined);
	});
	if (Thread::is_main_thread() && pipe->render_desc && !pipe->render_desc->vert_module) {
		_pipeline_free(PipelineID(pipe));
		return PipelineID();
	}

	// Emulated multiview: one pipeline per view, each with the view index override set.
	bool shader_reads_view_index = false;
	for (const ShaderSpecializationConstant &sc : shader->specialization_constants) {
		shader_reads_view_index = shader_reads_view_index || sc.constant_id == VIEW_INDEX_CONSTANT_ID;
	}
	bool view_index_given = false;
	for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
		view_index_given = view_index_given || p_specialization_constants[i].constant_id == VIEW_INDEX_CONSTANT_ID;
	}
	if (rp->view_count > 1 && shader_reads_view_index && !view_index_given) {
		LocalVector<PipelineSpecializationConstant> view_constants;
		for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
			view_constants.push_back(p_specialization_constants[i]);
		}
		PipelineSpecializationConstant view_index;
		view_index.type = PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
		view_index.constant_id = VIEW_INDEX_CONSTANT_ID;
		view_constants.push_back(view_index);

		Pipeline *tail = pipe;
		for (uint32_t v = 1; v < rp->view_count; v++) {
			view_constants[view_constants.size() - 1].int_value = v;
			const PipelineID next = render_pipeline_create(p_shader, p_vertex_format, p_render_primitive, p_rasterization_state, p_multisample_state,
					p_depth_stencil_state, p_blend_state, p_color_attachments, p_dynamic_state, p_render_pass, p_render_subpass, view_constants);
			if (!next.id) {
				pipeline_free(PipelineID(pipe));
				return PipelineID();
			}
			tail->next_view = reinterpret_cast<Pipeline *>(uintptr_t(next.id));
			tail = tail->next_view;
		}
	}

	return PipelineID(pipe);
}

WGPURenderPipeline RenderingDeviceDriverWebGPU::_render_pipeline_get_variant(Pipeline *p_pipeline, WGPUIndexFormat p_strip_index_format) {
	ERR_FAIL_NULL_V(p_pipeline, nullptr);
	if (!p_pipeline->is_strip || !p_pipeline->render_desc->vert_module || p_strip_index_format == WGPUIndexFormat_Undefined) {
		return p_pipeline->render_pipeline_undefined;
	}

	WGPURenderPipeline *slot = (p_strip_index_format == WGPUIndexFormat_Uint16)
			? &p_pipeline->render_pipeline_u16
			: &p_pipeline->render_pipeline_u32;
	bool &requested = (p_strip_index_format == WGPUIndexFormat_Uint16) ? p_pipeline->u16_requested : p_pipeline->u32_requested;
	if (requested) {
		return *slot; // Null while compiling or after a failure.
	}
	requested = true;

	const String label = (p_pipeline->shader ? p_pipeline->shader->name : String("strip")) +
			((p_strip_index_format == WGPUIndexFormat_Uint16) ? " [u16]" : " [u32]");

	_pipeline_job_queue(p_pipeline, label, slot, p_strip_index_format);
	return *slot;
}

// The browser gets the module and the pipeline when a submission first dispatches it. The renderer
// creates more than a hundred at startup, most of them for effects that a project never uses. Their
// results would push the pipelines of the scene out of the browser's small shader cache, and a
// browser that compiles one shader at a time would delay the first frame by all of them.
RDD::PipelineID RenderingDeviceDriverWebGPU::compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	ERR_FAIL_NULL_V_MSG(device, PipelineID(), "WebGPU: device is not initialized.");
	ERR_FAIL_COND_V(!p_shader.id, PipelineID());

	Shader *shader = reinterpret_cast<Shader *>(uintptr_t(p_shader.id));
	ERR_FAIL_COND_V_MSG(!shader->is_compute, PipelineID(), vformat("WebGPU: shader '%s' has no compute stage.", shader->name));
	Pipeline *pipe = memnew(Pipeline);
	pipe->is_compute = true;
	pipe->shader = shader;
	pipe->unread_alias_mask = _unread_alias_mask(shader, p_specialization_constants);
	for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
		pipe->specialization_constants.push_back(p_specialization_constants[i]);
	}
	return PipelineID(pipe);
}

void RenderingDeviceDriverWebGPU::_compute_pipeline_job_start(PipelineJob *p_job, bool p_synchronous) {
	Pipeline *pipe = p_job->pipeline;
	LocalVector<std::string> const_keys;
	LocalVector<WGPUConstantEntry> consts;
	_build_stage_constants(
			pipe->shader->specialization_constants,
			pipe->shader->unsigned_constant_ids,
			pipe->specialization_constants.ptr(),
			pipe->specialization_constants.size(),
			SHADER_STAGE_COMPUTE_BIT,
			const_keys,
			consts);

	CharString label_utf8 = p_job->label.utf8();
	WGPUComputePipelineDescriptor desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
	desc.label = WGPUStringView{ label_utf8.get_data(), size_t(label_utf8.length()) };
	desc.layout = pipe->shader->pipeline_layout;
	desc.compute.module = pipe->shader->modules[SHADER_STAGE_COMPUTE];
	desc.compute.entryPoint = WGPU_STRING_VIEW_INIT;
	desc.compute.constantCount = consts.size();
	desc.compute.constants = consts.is_empty() ? nullptr : consts.ptr();

	if (p_synchronous) {
		wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
		WGPUComputePipeline handle = wgpuDeviceCreateComputePipeline(device, &desc);
		pipe->compute_pipeline = handle;
		SyncPipelineScope *scope = memnew(SyncPipelineScope);
		scope->driver = this;
		scope->pipeline = pipe;
		scope->compute_handle = handle;
		sync_pipeline_scopes.push_back(scope);
		_webgpu_pop_error_scope(device, vformat("compute pipeline '%s'", p_job->label), _sync_pipeline_scope_done, scope);
		return;
	}

	WGPUCreateComputePipelineAsyncCallbackInfo cb = WGPU_CREATE_COMPUTE_PIPELINE_ASYNC_CALLBACK_INFO_INIT;
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = [](WGPUCreatePipelineAsyncStatus p_status, WGPUComputePipeline p_handle, WGPUStringView p_message, void *p_job, void *) {
		_pipeline_job_finish(static_cast<PipelineJob *>(p_job), nullptr, p_handle, p_status, p_message);
	};
	cb.userdata1 = p_job;
	wgpuDeviceCreateComputePipelineAsync(device, &desc, cb);
}

// Returns the variant of a compute pipeline that declares the formats of the bound storage images,
// which is nearly always the pipeline itself. The first use of a variant creates it.
RenderingDeviceDriverWebGPU::Pipeline *RenderingDeviceDriverWebGPU::_compute_pipeline_for_sets(Pipeline *p_pipeline, const ReplayState::BoundUniformSetSlot *p_sets) {
	if (!p_pipeline || !p_pipeline->shader || p_pipeline->shader->source.is_null()) {
		return p_pipeline;
	}
	const Shader *shader = p_pipeline->shader;
	const uint32_t count = shader->storage_textures.size();
	DataFormat *formats = ALLOCA_ARRAY(DataFormat, count);
	bool is_declared = true;
	for (uint32_t i = 0; i < count; i++) {
		const Shader::StorageTexture &st = shader->storage_textures[i];
		formats[i] = st.format;
		const UniformSet *set = p_sets[st.group].set;
		if (!set) {
			continue;
		}
		for (const UniformSet::Binding &binding : set->bindings) {
			if (binding.wgpu_binding != st.binding || binding.texture_count == 0) {
				continue;
			}
			// Elements that the shader doesn't use are in neither the layout nor the WGSL.
			const Texture *first_used = nullptr;
			for (uint32_t j = 0; j < binding.texture_count; j++) {
				if (_bitset_test(shader->omitted_bindings[st.group], st.binding + j)) {
					continue;
				}
				const Texture *texture = set->textures[binding.texture_offset + j];
				if (!first_used) {
					first_used = texture;
				}
				ERR_FAIL_COND_V_MSG(texture->view_format != first_used->view_format, nullptr, vformat("WebGPU: shader '%s' set %d binding %d is an array of storage images of different formats.", shader->name, st.group, st.binding));
			}
			if (first_used && _format_to_wgpu(first_used->view_format) != _format_to_wgpu(st.format)) {
				// A format substitution keeps the WGSL storage texture and its access mode.
				// It cannot switch the declaration to a buffer like the initial translation can.
				ERR_FAIL_COND_V_MSG(!_storage_access_native(_format_to_wgpu(first_used->view_format), st.access), nullptr, vformat("WebGPU: shader '%s' set %d binding %d requires storage access unsupported by format %s.", shader->name, st.group, st.binding, FORMAT_NAMES[first_used->view_format]));
				formats[i] = first_used->view_format;
				is_declared = false;
			}
			break;
		}
	}
	if (is_declared) {
		return p_pipeline;
	}

	for (const Pipeline::StorageVariant &variant : p_pipeline->storage_variants) {
		if (memcmp(variant.formats.ptr(), formats, count * sizeof(DataFormat)) == 0) {
			return variant.pipeline;
		}
	}
	Pipeline::StorageVariant variant;
	variant.formats.resize(count);
	memcpy(variant.formats.ptr(), formats, count * sizeof(DataFormat));
	Shader *variant_shader = _shader_create_storage_variant(shader, VectorView<DataFormat>(formats, count));
	if (variant_shader) {
		variant.pipeline = reinterpret_cast<Pipeline *>(uintptr_t(compute_pipeline_create(ShaderID(variant_shader), p_pipeline->specialization_constants).id));
		if (!variant.pipeline) {
			shader_free(ShaderID(variant_shader));
		}
	}
	p_pipeline->storage_variants.push_back(variant);
	return variant.pipeline;
}

void RenderingDeviceDriverWebGPU::_render_desc_free(Pipeline *p_pipeline) {
	Pipeline::RenderDesc *rd = p_pipeline->render_desc;
	if (!rd) {
		return;
	}
	// The browser keeps what a pending creation needs.
	if (rd->vert_module) {
		wgpuShaderModuleRelease(rd->vert_module);
	}
	if (rd->frag_module) {
		wgpuShaderModuleRelease(rd->frag_module);
	}
	if (rd->pipeline_layout) {
		wgpuPipelineLayoutRelease(rd->pipeline_layout);
	}
	memdelete(rd);
	p_pipeline->render_desc = nullptr;
}

void RenderingDeviceDriverWebGPU::pipeline_free(PipelineID p_pipeline) {
	_on_device([=] { _pipeline_free(p_pipeline); });
}

void RenderingDeviceDriverWebGPU::_pipeline_free(PipelineID p_pipeline) {
	ERR_FAIL_COND(!p_pipeline.id);
	Pipeline *pipe = reinterpret_cast<Pipeline *>(uintptr_t(p_pipeline.id));

	if (pipe->next_view) {
		_pipeline_free(PipelineID(pipe->next_view));
		pipe->next_view = nullptr;
	}
	for (const Pipeline::StorageVariant &variant : pipe->storage_variants) {
		if (variant.pipeline) {
			const ShaderID variant_shader = ShaderID(variant.pipeline->shader);
			_pipeline_free(PipelineID(variant.pipeline));
			_shader_free(variant_shader);
		}
	}
	pipe->storage_variants.clear();
	for (uint32_t i = 0; i < pipeline_jobs.size(); i++) {
		PipelineJob *job = pipeline_jobs[i];
		if (job->pipeline != pipe) {
			continue;
		}
		if (job->started) {
			job->pipeline = nullptr; // Its callback releases the late handle.
		} else {
			memdelete(job);
			pipeline_jobs.remove_at(i--);
		}
	}
	for (SyncPipelineScope *scope : sync_pipeline_scopes) {
		if (scope->pipeline == pipe) {
			scope->pipeline = nullptr;
		}
	}
	if (pipe->compute_pipeline) {
		_retire_resource(RetiredResource::KIND_COMPUTE_PIPELINE, pipe->compute_pipeline, pipe->last_use_generation);
		pipe->compute_pipeline = nullptr;
	}
	if (pipe->render_pipeline_undefined) {
		_retire_resource(RetiredResource::KIND_RENDER_PIPELINE, pipe->render_pipeline_undefined, pipe->last_use_generation);
		pipe->render_pipeline_undefined = nullptr;
	}
	if (pipe->render_pipeline_u16) {
		_retire_resource(RetiredResource::KIND_RENDER_PIPELINE, pipe->render_pipeline_u16, pipe->last_use_generation);
		pipe->render_pipeline_u16 = nullptr;
	}
	if (pipe->render_pipeline_u32) {
		_retire_resource(RetiredResource::KIND_RENDER_PIPELINE, pipe->render_pipeline_u32, pipe->last_use_generation);
		pipe->render_pipeline_u32 = nullptr;
	}
	_render_desc_free(pipe);

	memdelete(pipe);
}

/************************/
/**** PUSH CONSTANTS ****/
/************************/

void RenderingDeviceDriverWebGPU::_push_ring_init() {
	const uint32_t slot_count = MAX(1U, frame_count);
	push_rings.resize(slot_count);
	current_frame_slot = 0;
}

void RenderingDeviceDriverWebGPU::_push_ring_shutdown() {
	for (uint32_t i = 0; i < push_rings.size(); i++) {
		if (push_rings[i].gpu) {
			_retire_resource(RetiredResource::KIND_BUFFER, push_rings[i].gpu, push_rings[i].last_use_generation);
			push_rings[i].gpu = nullptr;
		}
		push_rings[i].staging.clear();
		push_rings[i].capacity = 0;
		push_rings[i].cursor = 0;
		push_rings[i].submit_start = 0;
	}
	push_rings.clear();
}

bool RenderingDeviceDriverWebGPU::_push_ring_allocate(
		ReplayState &r_state,
		uint32_t p_slice_bytes,
		const uint8_t *p_data,
		uint32_t p_data_bytes,
		WGPUBuffer &r_buffer,
		uint64_t &r_ring_id,
		uint32_t &r_offset) {
	ERR_FAIL_NULL_V(device, false);
	if (push_rings.is_empty()) {
		_push_ring_init();
	}

	PushConstantRing &ring = push_rings[current_frame_slot % push_rings.size()];
	const uint64_t align = (limits.minUniformBufferOffsetAlignment > 0 && limits.minUniformBufferOffsetAlignment != WGPU_LIMIT_U32_UNDEFINED)
			? uint64_t(limits.minUniformBufferOffsetAlignment)
			: 256ULL;
	const uint64_t slice_size = STEPIFY(MAX(16ULL, uint64_t(p_slice_bytes)), align);

	if (!ring.gpu || ring.cursor + slice_size > ring.capacity) {
		// Flush any staged writes targeting the previous ring buffer before retiring it.
		if (ring.gpu && !ring.staging.is_empty() && r_state.queue) {
			wgpuQueueWriteBuffer(r_state.queue, ring.gpu, ring.submit_start, ring.staging.ptr(), ring.staging.size());
			ring.staging.clear();
		}
		if (ring.gpu) {
			_retire_resource(RetiredResource::KIND_BUFFER, ring.gpu, ring.last_use_generation);
			ring.gpu = nullptr;
		}

		uint64_t new_cap = (ring.capacity > 0) ? (ring.capacity * 2ULL) : 65536ULL;
		while (new_cap < slice_size) {
			new_cap *= 2ULL;
		}

		WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
		desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
		desc.size = new_cap;
		desc.mappedAtCreation = false;

		ring.gpu = wgpuDeviceCreateBuffer(device, &desc);
		ERR_FAIL_NULL_V_MSG(ring.gpu, false, "WebGPU: failed to allocate push constant ring buffer.");
		ring.ring_id = next_push_ring_id++;
		ring.capacity = new_cap;
		ring.submit_start = 0;
		ring.cursor = 0;
		ring.staging.clear();
	}

	const uint64_t offset = ring.cursor;
	ring.cursor += slice_size;

	const uint32_t old_staging_size = ring.staging.size();
	ring.staging.resize(old_staging_size + uint32_t(slice_size));
	uint8_t *dst = ring.staging.ptr() + old_staging_size;
	memset(dst, 0, size_t(slice_size));
	const uint32_t copy_len = MIN(p_data_bytes, uint32_t(slice_size));
	if (p_data && copy_len > 0) {
		memcpy(dst, p_data, copy_len);
	}

	ring.last_use_generation = submitted_generation + 1;
	r_buffer = ring.gpu;
	r_ring_id = ring.ring_id;
	r_offset = uint32_t(offset);
	return true;
}

void RenderingDeviceDriverWebGPU::_push_ring_flush(WGPUQueue p_queue) {
	if (!p_queue || push_rings.is_empty()) {
		return;
	}
	for (uint32_t i = 0; i < push_rings.size(); i++) {
		PushConstantRing &ring = push_rings[i];
		if (ring.gpu && !ring.staging.is_empty()) {
			wgpuQueueWriteBuffer(p_queue, ring.gpu, ring.submit_start, ring.staging.ptr(), ring.staging.size());
			ring.submit_start = ring.cursor;
			ring.staging.clear();
		}
	}
}

WGPUBindGroup RenderingDeviceDriverWebGPU::_shader_get_push_bind_group(
		Shader *p_shader,
		WGPUBuffer p_buffer,
		uint64_t p_ring_id,
		uint32_t p_offset,
		bool &r_retire_after_submit) {
	r_retire_after_submit = false;
	ERR_FAIL_NULL_V(p_shader, nullptr);
	ERR_FAIL_NULL_V(p_buffer, nullptr);
	ERR_FAIL_COND_V(p_shader->push_constant_group >= p_shader->bind_group_layouts.size(), nullptr);

	WGPUBindGroupLayout bgl = p_shader->bind_group_layouts[p_shader->push_constant_group];
	ERR_FAIL_NULL_V(bgl, nullptr);

	if (p_shader->push_constant_dynamic_offset) {
		for (uint32_t i = 0; i < p_shader->push_bind_groups.size(); i++) {
			Shader::PushBindGroupEntry &entry = p_shader->push_bind_groups[i];
			if (entry.ring_id == p_ring_id) {
				entry.last_use_generation = submitted_generation + 1;
				return entry.bind_group;
			}
		}

		WGPUBindGroupEntry bg_entry = WGPU_BIND_GROUP_ENTRY_INIT;
		bg_entry.binding = p_shader->manifest.header.push_constant_binding;
		bg_entry.buffer = p_buffer;
		bg_entry.offset = 0;
		bg_entry.size = p_shader->push_constant_size;

		WGPUBindGroupDescriptor bg_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
		bg_desc.layout = bgl;
		bg_desc.entryCount = 1;
		bg_desc.entries = &bg_entry;

		WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &bg_desc);
		ERR_FAIL_NULL_V_MSG(bg, nullptr, "WebGPU: failed to create push-constant bind group.");

		Shader::PushBindGroupEntry entry;
		entry.ring_id = p_ring_id;
		entry.bind_group = bg;
		entry.last_use_generation = submitted_generation + 1;
		p_shader->push_bind_groups.push_back(entry);
		return bg;
	}

	// Fallback when device has 0 dynamic UBO slots: transient static bind group at p_offset.
	WGPUBindGroupEntry bg_entry = WGPU_BIND_GROUP_ENTRY_INIT;
	bg_entry.binding = p_shader->manifest.header.push_constant_binding;
	bg_entry.buffer = p_buffer;
	bg_entry.offset = p_offset;
	bg_entry.size = p_shader->push_constant_size;

	WGPUBindGroupDescriptor bg_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
	bg_desc.layout = bgl;
	bg_desc.entryCount = 1;
	bg_desc.entries = &bg_entry;

	WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &bg_desc);
	ERR_FAIL_NULL_V_MSG(bg, nullptr, "WebGPU: failed to create static push-constant bind group.");
	r_retire_after_submit = true;
	return bg;
}

Error RenderingDeviceDriverWebGPU::_copy_buffer_bytes(ReplayState &r_state, Buffer *p_src, uint64_t p_src_offset, Buffer *p_dst, uint64_t p_dst_offset, uint64_t p_size) {
	if (p_src) {
		Error err = _upload_cpu_buffer_range(r_state, p_src, p_src_offset, p_size);
		if (err != OK) {
			return err;
		}
	}
	if (!byte_copy_pipeline) {
		WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
		source.code = WGPUStringView{ R"(
@group(0) @binding(0) var<storage, read> src: array<u32>;
@group(0) @binding(1) var<storage, read_write> dst: array<u32>;
@group(0) @binding(2) var<uniform> region: vec4u;

@compute @workgroup_size(64)
fn main(@builtin(global_invocation_id) id: vec3u) {
	if (id.x >= arrayLength(&dst)) { return; }
	var word = dst[id.x];
	for (var i = 0u; i < 4u; i++) {
		let offset = id.x * 4u + i - region.y;
		if (offset < region.z) {
			let pos = region.x + offset;
			var value = 0u;
			if (region.w != 0u) {
				value = (src[pos / 4u] >> ((pos % 4u) * 8u)) & 255u;
			}
			word = (word & ~(255u << (8u * i))) | (value << (8u * i));
		}
	}
	dst[id.x] = word;
}
)",
			WGPU_STRLEN };
		WGPUShaderModuleDescriptor module_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
		module_desc.nextInChain = &source.chain;
		WGPUShaderModule module = wgpuDeviceCreateShaderModule(device, &module_desc);
		ERR_FAIL_NULL_V(module, FAILED);
		WGPUComputePipelineDescriptor desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
		desc.compute.module = module;
		byte_copy_pipeline = wgpuDeviceCreateComputePipeline(device, &desc);
		wgpuShaderModuleRelease(module);
		ERR_FAIL_NULL_V(byte_copy_pipeline, FAILED);
	}

	if (p_dst->readback) {
		// A MapRead buffer can't be a copy source, so the bytes in front of the
		// range can't be kept. RenderingDevice aligns its download offsets.
		ERR_FAIL_COND_V_MSG(p_dst_offset % 4, ERR_INVALID_PARAMETER, "WebGPU: a download must start at a multiple of 4 bytes.");
		_queue_readback(p_dst, p_dst_offset, p_size);
	}
	// Bound both storage bindings and the dispatch. Finish each non-final chunk on a word boundary.
	while (p_size) {
		const uint32_t src_head = p_src_offset % 4;
		const uint32_t dst_head = p_dst_offset % 4;
		const uint32_t size = uint32_t(MIN(p_size, uint64_t(8 * 1024 * 1024 - dst_head)));
		const uint32_t region[4] = { src_head, dst_head, size, uint32_t(p_src != nullptr) };
		const uint32_t sizes[3] = { p_src ? STEPIFY(src_head + size, 4U) : 4U, STEPIFY(dst_head + size, 4U), sizeof(region) };
		WGPUBindGroupEntry entries[3] = { WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT };
		for (uint32_t i = 0; i < 3; i++) {
			WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			desc.size = sizes[i];
			desc.usage = WGPUBufferUsage_CopyDst | (i == 2 ? WGPUBufferUsage_Uniform : WGPUBufferUsage_Storage);
			if (i == 1) {
				desc.usage |= WGPUBufferUsage_CopySrc;
			}
			entries[i].binding = i;
			entries[i].buffer = wgpuDeviceCreateBuffer(device, &desc);
			ERR_FAIL_NULL_V(entries[i].buffer, FAILED);
			_retire_resource(RetiredResource::KIND_BUFFER, entries[i].buffer, submitted_generation + 1);
		}
		wgpuQueueWriteBuffer(r_state.queue, entries[2].buffer, 0, region, sizeof(region));
		WGPUBindGroupDescriptor group = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
		group.layout = wgpuComputePipelineGetBindGroupLayout(byte_copy_pipeline, 0);
		group.entryCount = 3;
		group.entries = entries;
		WGPUBindGroup bind_group = wgpuDeviceCreateBindGroup(device, &group);
		wgpuBindGroupLayoutRelease(group.layout);
		ERR_FAIL_NULL_V(bind_group, FAILED);

		if (p_src) {
			wgpuCommandEncoderCopyBufferToBuffer(r_state.encoder, p_src->gpu, p_src_offset - src_head, entries[0].buffer, 0, sizes[0]);
		}
		if (!p_dst->readback) {
			wgpuCommandEncoderCopyBufferToBuffer(r_state.encoder, p_dst->gpu, p_dst_offset - dst_head, entries[1].buffer, 0, sizes[1]);
		}
		WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(r_state.encoder, nullptr);
		wgpuComputePassEncoderSetPipeline(pass, byte_copy_pipeline);
		wgpuComputePassEncoderSetBindGroup(pass, 0, bind_group, 0, nullptr);
		wgpuComputePassEncoderDispatchWorkgroups(pass, (sizes[1] + 255) / 256, 1, 1);
		wgpuComputePassEncoderEnd(pass);
		wgpuComputePassEncoderRelease(pass);
		_retire_resource(RetiredResource::KIND_BIND_GROUP, bind_group, submitted_generation + 1);
		wgpuCommandEncoderCopyBufferToBuffer(r_state.encoder, entries[1].buffer, 0, p_dst->gpu, p_dst_offset - dst_head, sizes[1]);
		p_src_offset += size;
		p_dst_offset += size;
		p_size -= size;
	}
	return OK;
}

/**************************/
/**** CONVERTED COPIES ****/
/**************************/

void RenderingDeviceDriverWebGPU::_convert_texture_copy(WGPUCommandEncoder p_encoder, const WGPUTexelCopyBufferInfo &p_buffer, const Texture *p_texture, const WGPUTexelCopyTextureInfo &p_info, const WGPUExtent3D &p_size, bool p_pack, uint64_t p_copy_bytes) {
	const UnpackedFormat *unpacked = _get_unpacked_format(p_texture->format.format);
	const bool is_3d = p_texture->format.texture_type == TEXTURE_TYPE_3D;

	WGPUComputePipeline pipeline = nullptr;
	for (const UnpackPipeline &candidate : unpack_pipelines) {
		if (candidate.format == unpacked->format && candidate.is_3d == is_3d && candidate.pack == p_pack) {
			pipeline = candidate.pipeline;
		}
	}
	const uint32_t pixel_size = get_image_format_pixel_size(unpacked->format);
	const uint32_t pixels = p_pack && pixel_size == 2 ? 2 : 1;
	if (!pipeline) {
		String texel;
		for (uint32_t i = 0; i < 4; i++) {
			if (!unpacked->bits[i]) {
				if (!p_pack) {
					texel += i == 3 ? ", 1.0" : ", 0.0";
				}
				continue;
			}
			const uint32_t max_value = (1U << (unpacked->bits[i] - (unpacked->is_signed ? 1 : 0))) - 1U;
			if (p_pack) {
				texel += vformat("  result[%d] |= (u32(i32(round(clamp(value[%d], %s, 1.0) * %d.0))) & %du) << %du;\n",
						unpacked->shift[i] / 32, i, unpacked->is_signed ? "-1.0" : "0.0", max_value, (1U << unpacked->bits[i]) - 1U, unpacked->shift[i] % 32);
				continue;
			}
			texel += i ? ", " : "";
			const String field = vformat("(bit + %du) / 32u], (bit + %du) %% 32u, %du)", unpacked->shift[i], unpacked->shift[i], unpacked->bits[i]);
			texel += unpacked->is_signed ? vformat("max(-1.0, f32(extractBits(bitcast<i32>(src[%s) / %d.0)", field.replace("], ", "]), "), max_value)
										 : vformat("f32(extractBits(src[%s) / %d.0", field, max_value);
		}
		String source = "struct Copy { origin: vec3u, offset: u32, size: vec3u, bytes_per_row: u32, rows_per_image: u32 }\n"
						"@group(0) @binding(2) var<uniform> copy: Copy;\n";
		const char *dimension = is_3d ? "3d" : "2d_array";
		const char *coords = is_3d ? "pos" : "pos.xy, pos.z";
		if (p_pack) {
			source += vformat(
					"@group(0) @binding(0) var<storage, read_write> dst: array<u32>;\n"
					"@group(0) @binding(1) var src: texture_%s<f32>;\n"
					"fn pack(id: vec3u) -> vec2u {\n"
					"  if (id.x >= copy.size.x) { return vec2u(0u); }\n"
					"  let pos = copy.origin + id;\n"
					"  let value = textureLoad(src, %s, 0);\n"
					"  var result: vec2u;\n%s"
					"  return result;\n}\n"
					"@compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id: vec3u) {\n"
					"  let pixel = vec3u(id.x * %du, id.yz);\n"
					"  if (any(pixel >= copy.size)) { return; }\n"
					"  let word = (id.z * copy.rows_per_image + id.y) * (copy.bytes_per_row / 4u) + id.x * %du;\n"
					"  let bits = pack(pixel);\n"
					"  dst[word] = bits.x%s;\n%s}\n",
					dimension, coords, texel, pixels, pixel_size == 8 ? 2 : 1,
					pixels == 2 ? " | (pack(pixel + vec3u(1u, 0u, 0u)).x << 16u)" : "",
					pixel_size == 8 ? "  dst[word + 1u] = bits.y;\n" : "");
		} else {
			source += vformat(
					"@group(0) @binding(0) var<storage, read> src: array<u32>;\n"
					"@group(0) @binding(1) var dst: texture_storage_%s<%s, write>;\n"
					"@compute @workgroup_size(8, 8) fn main(@builtin(global_invocation_id) id: vec3u) {\n"
					"  if (any(id >= copy.size)) { return; }\n"
					"  let bit = (copy.offset + (id.z * copy.rows_per_image + id.y) * copy.bytes_per_row + id.x * %du) * 8u;\n"
					"  let texel = vec4f(%s);\n"
					"  let pos = copy.origin + id;\n"
					"  textureStore(dst, %s, texel);\n}\n",
					dimension, p_texture->wgpu_format == WGPUTextureFormat_RGBA16Float ? "rgba16float" : "rgba8unorm",
					pixel_size, texel, coords);
		}
		const CharString wgsl = source.utf8();
		WGPUShaderSourceWGSL wgsl_src = WGPU_SHADER_SOURCE_WGSL_INIT;
		wgsl_src.code = WGPUStringView{ wgsl.get_data(), size_t(wgsl.length()) };
		WGPUShaderModuleDescriptor mod_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
		mod_desc.nextInChain = &wgsl_src.chain;
		WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device, &mod_desc);
		WGPUComputePipelineDescriptor pipe_desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
		pipe_desc.compute.module = mod;
		pipeline = wgpuDeviceCreateComputePipeline(device, &pipe_desc);
		wgpuShaderModuleRelease(mod);
		ERR_FAIL_NULL(pipeline);
		unpack_pipelines.push_back({ unpacked->format, is_3d, p_pack, pipeline });
	}

	// Storage bindings must start at a multiple of 256; the shader adds the rest.
	const uint64_t offset = p_pack ? 0 : p_buffer.layout.offset;
	const uint64_t base = offset & ~uint64_t(255);
	const uint32_t copy[12] = {
		p_info.origin.x, p_info.origin.y, p_info.origin.z, uint32_t(offset - base),
		p_size.width, p_size.height, p_size.depthOrArrayLayers, p_buffer.layout.bytesPerRow, p_buffer.layout.rowsPerImage
	};
	WGPUBufferDescriptor copy_desc = WGPU_BUFFER_DESCRIPTOR_INIT;
	copy_desc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
	copy_desc.size = sizeof(copy);
	WGPUBuffer copy_buffer = wgpuDeviceCreateBuffer(device, &copy_desc);
	wgpuQueueWriteBuffer(context_driver->wgpu_queue(), copy_buffer, 0, copy, sizeof(copy));

	WGPUTextureViewDescriptor view_desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	view_desc.dimension = is_3d ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2DArray;
	view_desc.baseMipLevel = p_info.mipLevel;
	view_desc.mipLevelCount = 1;
	WGPUTextureView view = wgpuTextureCreateView(p_texture->tex, &view_desc);

	WGPUBindGroupEntry entries[3] = { WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT, WGPU_BIND_GROUP_ENTRY_INIT };
	entries[0].binding = 0;
	if (p_pack) {
		// MapRead buffers cannot be storage bindings.
		WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
		desc.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc;
		desc.size = STEPIFY(p_copy_bytes, uint64_t(4));
		entries[0].buffer = wgpuDeviceCreateBuffer(device, &desc);
	} else {
		entries[0].buffer = p_buffer.buffer;
		entries[0].offset = base;
		entries[0].size = MIN(wgpuBufferGetSize(p_buffer.buffer) - base, STEPIFY(copy[3] + p_copy_bytes, uint64_t(4)));
	}
	entries[1].binding = 1;
	entries[1].textureView = view;
	entries[2].binding = 2;
	entries[2].buffer = copy_buffer;
	WGPUBindGroupDescriptor bg_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
	bg_desc.layout = wgpuComputePipelineGetBindGroupLayout(pipeline, 0);
	bg_desc.entryCount = 3;
	bg_desc.entries = entries;
	WGPUBindGroup bind_group = wgpuDeviceCreateBindGroup(device, &bg_desc);

	WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(p_encoder, nullptr);
	wgpuComputePassEncoderSetPipeline(pass, pipeline);
	wgpuComputePassEncoderSetBindGroup(pass, 0, bind_group, 0, nullptr);
	wgpuComputePassEncoderDispatchWorkgroups(pass, ((copy[4] + pixels - 1) / pixels + 7) / 8, (copy[5] + 7) / 8, copy[6]);
	wgpuComputePassEncoderEnd(pass);
	wgpuComputePassEncoderRelease(pass);

	if (p_pack) {
		const uint64_t available = wgpuBufferGetSize(p_buffer.buffer) - p_buffer.layout.offset;
		wgpuCommandEncoderCopyBufferToBuffer(p_encoder, entries[0].buffer, 0, p_buffer.buffer, p_buffer.layout.offset, MIN(STEPIFY(p_copy_bytes, uint64_t(4)), available & ~uint64_t(3)));
		_retire_resource(RetiredResource::KIND_BUFFER, entries[0].buffer, submitted_generation + 1);
	}

	wgpuBindGroupLayoutRelease(bg_desc.layout);
	_retire_resource(RetiredResource::KIND_BIND_GROUP, bind_group, submitted_generation + 1);
	_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, view, submitted_generation + 1);
	_retire_resource(RetiredResource::KIND_BUFFER, copy_buffer, submitted_generation + 1);
}

/****************************/
/****** SAMPLED COPIES ******/
/****************************/

// WebGPU rejects depth textures in float texture slots, and a depth slot can't use a
// filtering sampler. Shaders that sample depth with one read a float copy instead.
// Without native swizzles, colour views also use a sampled copy.
// It is filled by fullscreen blits before a pass in which a draw or dispatch reads it,
// if the source was written since. A copy that nothing reads is not made.

// Which conditional aliases a pipeline with these specialization constants never reads.
uint32_t RenderingDeviceDriverWebGPU::_unread_alias_mask(const Shader *p_shader, VectorView<PipelineSpecializationConstant> p_constants) {
	auto bits = [](const PipelineSpecializationConstant &p_constant) {
		return p_constant.type == PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL ? uint32_t(p_constant.bool_value) : p_constant.int_value;
	};
	uint32_t unread = 0;
	for (uint32_t i = 0; i < p_shader->conditional_aliases.size(); i++) {
		const WebGPUCondition &condition = p_shader->conditional_aliases[i].condition;
		if (condition.source != WEBGPU_CONDITION_SPECIALIZATION_CONSTANT) {
			continue;
		}
		uint32_t value = UINT32_MAX; // An unknown constant counts as set.
		for (const ShaderSpecializationConstant &constant : p_shader->specialization_constants) {
			if (constant.constant_id == condition.index) {
				value = bits(constant);
			}
		}
		for (uint32_t j = 0; j < p_constants.size(); j++) {
			if (p_constants[j].constant_id == condition.index) {
				value = bits(p_constants[j]);
			}
		}
		if ((value & condition.mask) == 0) {
			unread |= 1U << i;
		}
	}
	return unread;
}

WGPUTextureView RenderingDeviceDriverWebGPU::_sampled_placeholder_view(WGPUTextureViewDimension p_dimension) {
	for (const SampledPlaceholderView &placeholder : sampled_placeholder_views) {
		if (placeholder.dimension == p_dimension) {
			return placeholder.view;
		}
	}
	const bool is_3d = p_dimension == WGPUTextureViewDimension_3D;
	WGPUTexture &placeholder = sampled_placeholder[is_3d];
	if (!placeholder) {
		WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
		td.usage = WGPUTextureUsage_TextureBinding;
		td.dimension = is_3d ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
		td.size = { 1, 1, is_3d ? 1U : 6U };
		td.format = WGPUTextureFormat_R16Float;
		placeholder = wgpuDeviceCreateTexture(device, &td);
		ERR_FAIL_NULL_V(placeholder, nullptr);
	}
	WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	vd.dimension = p_dimension;
	vd.arrayLayerCount = is_3d || p_dimension == WGPUTextureViewDimension_2D ? 1 : 6;
	WGPUTextureView view = wgpuTextureCreateView(placeholder, &vd);
	sampled_placeholder_views.push_back({ p_dimension, view });
	return view;
}

// The format that a swizzled copy of a sampled float format needs to keep its values.
static WGPUTextureFormat _swizzled_format(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_ASTC10x10UnormSrgb:
		case WGPUTextureFormat_ASTC10x5UnormSrgb:
		case WGPUTextureFormat_ASTC10x6UnormSrgb:
		case WGPUTextureFormat_ASTC10x8UnormSrgb:
		case WGPUTextureFormat_ASTC12x10UnormSrgb:
		case WGPUTextureFormat_ASTC12x12UnormSrgb:
		case WGPUTextureFormat_ASTC4x4UnormSrgb:
		case WGPUTextureFormat_ASTC5x4UnormSrgb:
		case WGPUTextureFormat_ASTC5x5UnormSrgb:
		case WGPUTextureFormat_ASTC6x5UnormSrgb:
		case WGPUTextureFormat_ASTC6x6UnormSrgb:
		case WGPUTextureFormat_ASTC8x5UnormSrgb:
		case WGPUTextureFormat_ASTC8x6UnormSrgb:
		case WGPUTextureFormat_ASTC8x8UnormSrgb:
		case WGPUTextureFormat_BC1RGBAUnormSrgb:
		case WGPUTextureFormat_BC2RGBAUnormSrgb:
		case WGPUTextureFormat_BC3RGBAUnormSrgb:
		case WGPUTextureFormat_BC7RGBAUnormSrgb:
		case WGPUTextureFormat_BGRA8UnormSrgb:
		case WGPUTextureFormat_ETC2RGB8A1UnormSrgb:
		case WGPUTextureFormat_ETC2RGB8UnormSrgb:
		case WGPUTextureFormat_ETC2RGBA8UnormSrgb:
		case WGPUTextureFormat_RGBA8UnormSrgb:
			return WGPUTextureFormat_RGBA8UnormSrgb;
		case WGPUTextureFormat_ASTC10x10Unorm:
		case WGPUTextureFormat_ASTC10x5Unorm:
		case WGPUTextureFormat_ASTC10x6Unorm:
		case WGPUTextureFormat_ASTC10x8Unorm:
		case WGPUTextureFormat_ASTC12x10Unorm:
		case WGPUTextureFormat_ASTC12x12Unorm:
		case WGPUTextureFormat_ASTC4x4Unorm:
		case WGPUTextureFormat_ASTC5x4Unorm:
		case WGPUTextureFormat_ASTC5x5Unorm:
		case WGPUTextureFormat_ASTC6x5Unorm:
		case WGPUTextureFormat_ASTC6x6Unorm:
		case WGPUTextureFormat_ASTC8x5Unorm:
		case WGPUTextureFormat_ASTC8x6Unorm:
		case WGPUTextureFormat_ASTC8x8Unorm:
		case WGPUTextureFormat_BC1RGBAUnorm:
		case WGPUTextureFormat_BC2RGBAUnorm:
		case WGPUTextureFormat_BC3RGBAUnorm:
		case WGPUTextureFormat_BC4RUnorm:
		case WGPUTextureFormat_BC5RGUnorm:
		case WGPUTextureFormat_BC7RGBAUnorm:
		case WGPUTextureFormat_BGRA8Unorm:
		case WGPUTextureFormat_ETC2RGB8A1Unorm:
		case WGPUTextureFormat_ETC2RGB8Unorm:
		case WGPUTextureFormat_ETC2RGBA8Unorm:
		case WGPUTextureFormat_R8Unorm:
		case WGPUTextureFormat_RG8Unorm:
		case WGPUTextureFormat_RGBA8Unorm:
			return WGPUTextureFormat_RGBA8Unorm;
		case WGPUTextureFormat_R32Float:
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RGBA32Float:
			return WGPUTextureFormat_RGBA32Float;
		default:
			return WGPUTextureFormat_RGBA16Float;
	}
}

RenderingDeviceDriverWebGPU::CopyPipeline *RenderingDeviceDriverWebGPU::_copy_pipeline_get(WGPUTextureFormat p_format, bool p_is_3d, const char *p_swizzle) {
	for (CopyPipeline &cached : copy_pipelines) {
		if (cached.format == p_format && cached.is_3d == p_is_3d && strcmp(cached.swizzle, p_swizzle) == 0) {
			return &cached;
		}
	}
	const bool depth = !p_swizzle[0];
	CopyPipeline item = {};
	item.format = p_format;
	item.is_3d = p_is_3d;
	if (!depth) {
		memcpy(item.swizzle, p_swizzle, 4);
	}
	WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
	entry.binding = 0;
	entry.visibility = WGPUShaderStage_Fragment;
	entry.texture.sampleType = depth ? WGPUTextureSampleType_Depth : WGPUTextureSampleType_UnfilterableFloat;
	entry.texture.viewDimension = p_is_3d ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2D;
	WGPUBindGroupLayoutDescriptor bgl_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
	bgl_desc.entryCount = 1;
	bgl_desc.entries = &entry;
	item.layout = wgpuDeviceCreateBindGroupLayout(device, &bgl_desc);
	ERR_FAIL_NULL_V(item.layout, nullptr);

	WGPUPipelineLayoutDescriptor pl_desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
	pl_desc.bindGroupLayoutCount = 1;
	pl_desc.bindGroupLayouts = &item.layout;
	WGPUPipelineLayout pipeline_layout = wgpuDeviceCreatePipelineLayout(device, &pl_desc);

	String wgsl = "@group(0) @binding(0) var src: ";
	wgsl += depth ? "texture_depth_2d;\n" : (p_is_3d ? "texture_3d<f32>;\n" : "texture_2d<f32>;\n");
	wgsl += "struct V { @builtin(position) pos: vec4f, @location(0) @interpolate(flat) slice: u32 }\n"
			"@vertex fn vs_main(@builtin(vertex_index) i: u32, @builtin(instance_index) slice: u32) -> V {\n"
			"  return V(vec4f(f32(i & 1u) * 4.0 - 1.0, f32(i >> 1u) * 4.0 - 1.0, 0.0, 1.0), slice);\n}\n"
			"@fragment fn fs_main(v: V) -> @location(0) ";
	if (depth) {
		wgsl += "f32 { return textureLoad(src, vec2i(v.pos.xy), 0); }\n";
	} else {
		wgsl += "vec4f {\n  let c = textureLoad(src, ";
		wgsl += p_is_3d ? "vec3i(vec2i(v.pos.xy), i32(v.slice))" : "vec2i(v.pos.xy)";
		wgsl += ", 0);\n  return vec4f(";
		for (int i = 0; i < 4; i++) {
			if (i) {
				wgsl += ", ";
			}
			const char channel = p_swizzle[i];
			if (channel == '0' || channel == '1') {
				wgsl += channel == '0' ? "0.0" : "1.0";
			} else {
				wgsl += "c.";
				wgsl += char32_t(channel);
			}
		}
		wgsl += ");\n}\n";
	}
	const CharString code = wgsl.utf8();
	WGPUShaderSourceWGSL wgsl_src = WGPU_SHADER_SOURCE_WGSL_INIT;
	wgsl_src.code = WGPUStringView{ code.get_data(), size_t(code.length()) };
	WGPUShaderModuleDescriptor mod_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
	mod_desc.nextInChain = &wgsl_src.chain;
	WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device, &mod_desc);

	WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
	target.format = p_format;
	WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
	frag.module = mod;
	frag.entryPoint = WGPUStringView{ "fs_main", 7 };
	frag.targetCount = 1;
	frag.targets = &target;
	WGPURenderPipelineDescriptor pipe_desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
	pipe_desc.layout = pipeline_layout;
	pipe_desc.vertex.module = mod;
	pipe_desc.vertex.entryPoint = WGPUStringView{ "vs_main", 7 };
	pipe_desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
	pipe_desc.fragment = &frag;
	item.pipeline = wgpuDeviceCreateRenderPipeline(device, &pipe_desc);
	wgpuShaderModuleRelease(mod);
	wgpuPipelineLayoutRelease(pipeline_layout);
	if (!item.pipeline) {
		wgpuBindGroupLayoutRelease(item.layout);
		return nullptr;
	}
	copy_pipelines.push_back(item);
	return &copy_pipelines[copy_pipelines.size() - 1];
}

RenderingDeviceDriverWebGPU::SampledCopy *RenderingDeviceDriverWebGPU::_sampled_copy_get(Texture *p_tex, bool p_filterable_float) {
	SampledCopy *&cached = p_filterable_float ? p_tex->filterable_copy : p_tex->sampled_copy;
	if (cached) {
		return cached;
	}
	const bool is_3d = p_tex->view_dim == WGPUTextureViewDimension_3D;
	const bool color_copy = p_filterable_float || p_tex->swizzled_copy;
	ERR_FAIL_COND_V(p_tex->view_dim == WGPUTextureViewDimension_1D || (is_3d && !color_copy), nullptr);
	const WGPUTextureFormat src_format = _format_to_wgpu(p_tex->view_format);
	// Keep the original f32 image intact for storage, attachments, loads and readback.
	// The filterable layout alone needs a half-float image. Apply any view swizzle in
	// the same blit, including swizzles that a native sampled view would do.
	const WGPUTextureFormat format = p_filterable_float ? WGPUTextureFormat_RGBA16Float : (color_copy ? _swizzled_format(src_format) : (features.float32_filterable ? WGPUTextureFormat_R32Float : WGPUTextureFormat_R16Float));
	const char *swizzle = color_copy ? ((p_tex->swizzled_copy || p_tex->needs_shader_swizzle) ? p_tex->swizzle : "rgba") : "";
	const CopyPipeline *pipeline = _copy_pipeline_get(format, is_3d, swizzle);
	ERR_FAIL_NULL_V(pipeline, nullptr);
	const uint32_t width = MAX(1U, wgpuTextureGetWidth(p_tex->tex) >> p_tex->base_mip);
	const uint32_t height = MAX(1U, wgpuTextureGetHeight(p_tex->tex) >> p_tex->base_mip);
	SampledCopy *copy = memnew(SampledCopy);
	copy->source = p_tex;
	copy->pipeline = pipeline->pipeline;
	if (color_copy && (p_tex->format.usage_bits & TEXTURE_USAGE_STORAGE_BIT)) {
		storage_copy_count++;
	}
	WGPUTextureDescriptor td = WGPU_TEXTURE_DESCRIPTOR_INIT;
	td.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
	td.dimension = is_3d ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
	td.size = { width, height, is_3d ? MAX(1U, wgpuTextureGetDepthOrArrayLayers(p_tex->tex) >> p_tex->base_mip) : p_tex->layer_count };
	td.mipLevelCount = p_tex->mip_count;
	td.format = format;
	copy->tex = wgpuDeviceCreateTexture(device, &td);
	WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	vd.dimension = p_tex->view_dim;
	vd.arrayLayerCount = is_3d ? 1 : p_tex->layer_count;
	copy->view = wgpuTextureCreateView(copy->tex, &vd);

	for (uint32_t mip = 0; mip < td.mipLevelCount; mip++) {
		for (uint32_t layer = 0; layer < vd.arrayLayerCount; layer++) {
			WGPUTextureViewDescriptor layer_vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
			layer_vd.dimension = is_3d ? WGPUTextureViewDimension_3D : WGPUTextureViewDimension_2D;
			layer_vd.baseMipLevel = mip;
			layer_vd.mipLevelCount = 1;
			layer_vd.baseArrayLayer = layer;
			layer_vd.arrayLayerCount = 1;
			copy->layer_targets.push_back(wgpuTextureCreateView(copy->tex, &layer_vd));
			WGPUTextureViewDescriptor src_vd = layer_vd;
			src_vd.baseMipLevel += p_tex->base_mip;
			src_vd.usage = WGPUTextureUsage_TextureBinding;
			if (!is_3d) {
				src_vd.baseArrayLayer += p_tex->base_layer;
			}
			if (color_copy) {
				src_vd.format = src_format;
			} else {
				src_vd.aspect = WGPUTextureAspect_DepthOnly;
			}
			WGPUTextureView src_view = wgpuTextureCreateView(p_tex->tex, &src_vd);
			WGPUBindGroupEntry bg_entry = WGPU_BIND_GROUP_ENTRY_INIT;
			bg_entry.binding = 0;
			bg_entry.textureView = src_view;
			WGPUBindGroupDescriptor bg_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
			bg_desc.layout = pipeline->layout;
			bg_desc.entryCount = 1;
			bg_desc.entries = &bg_entry;
			copy->layer_bind_groups.push_back(wgpuDeviceCreateBindGroup(device, &bg_desc));
			wgpuTextureViewRelease(src_view);
		}
	}
	sampled_copies.push_back(copy);
	cached = copy;
	return copy;
}

void RenderingDeviceDriverWebGPU::_mark_sampled_copies_dirty(const Texture *p_tex) {
	for (SampledCopy *copy : sampled_copies) {
		if (copy->source->tex == p_tex->tex) {
			copy->dirty = true;
		}
	}
}

void RenderingDeviceDriverWebGPU::_fill_sampled_copies(ReplayState &r_state) {
	for (SampledCopy *copy : pending_sampled_copies) {
		_mark_texture_used(copy->source);
		const bool is_3d = copy->source->view_dim == WGPUTextureViewDimension_3D;
		const uint32_t slices = is_3d ? wgpuTextureGetDepthOrArrayLayers(copy->tex) : 1;
		for (uint32_t layer = 0; layer < copy->layer_targets.size(); layer++) {
			const uint32_t count = is_3d ? MAX(1U, slices >> layer) : 1;
			for (uint32_t slice = 0; slice < count; slice++) {
				WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
				ca.view = copy->layer_targets[layer];
				if (is_3d) {
					ca.depthSlice = slice;
				}
				ca.loadOp = WGPULoadOp_Clear;
				ca.storeOp = WGPUStoreOp_Store;
				WGPURenderPassDescriptor rp_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
				rp_desc.colorAttachmentCount = 1;
				rp_desc.colorAttachments = &ca;
				WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(r_state.encoder, &rp_desc);
				wgpuRenderPassEncoderSetPipeline(pass, copy->pipeline);
				wgpuRenderPassEncoderSetBindGroup(pass, 0, copy->layer_bind_groups[layer], 0, nullptr);
				wgpuRenderPassEncoderDraw(pass, 3, 1, 0, slice);
				wgpuRenderPassEncoderEnd(pass);
				wgpuRenderPassEncoderRelease(pass);
			}
		}
	}
	pending_sampled_copies.clear();
}

void RenderingDeviceDriverWebGPU::_free_sampled_copy(Texture *p_tex) {
	// Freeing an owner also frees the copies of its views: their blits read its memory.
	for (uint32_t i = 0; i < sampled_copies.size();) {
		SampledCopy *copy = sampled_copies[i];
		if (copy->source != p_tex && (p_tex->owner || copy->source->tex != p_tex->tex)) {
			i++;
			continue;
		}
		const uint64_t generation = MAX(p_tex->last_use_generation, copy->source->last_use_generation);
		for (WGPUBindGroup bg : copy->layer_bind_groups) {
			_retire_resource(RetiredResource::KIND_BIND_GROUP, bg, generation);
		}
		for (WGPUTextureView view : copy->layer_targets) {
			_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, view, generation);
		}
		_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, copy->view, generation);
		_retire_resource(RetiredResource::KIND_TEXTURE, copy->tex, generation);
		if (copy->flat_view) {
			_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, copy->flat_view, generation);
		}
		const bool filterable = copy == copy->source->filterable_copy;
		if ((filterable || copy->source->swizzled_copy) && (copy->source->format.usage_bits & TEXTURE_USAGE_STORAGE_BIT)) {
			storage_copy_count--;
		}
		if (filterable) {
			copy->source->filterable_copy = nullptr;
		} else {
			copy->source->sampled_copy = nullptr;
		}
		memdelete(copy);
		sampled_copies.remove_at_unordered(i);
	}
}

void RenderingDeviceDriverWebGPU::_sampled_copies_shutdown() {
	while (!sampled_copies.is_empty()) {
		_free_sampled_copy(sampled_copies[0]->source);
	}
	for (const SampledPlaceholderView &placeholder : sampled_placeholder_views) {
		_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, placeholder.view, submitted_generation);
	}
	sampled_placeholder_views.clear();
	for (WGPUTexture &placeholder : sampled_placeholder) {
		if (placeholder) {
			_retire_resource(RetiredResource::KIND_TEXTURE, placeholder, submitted_generation);
			placeholder = nullptr;
		}
	}
	for (const CopyPipeline &item : copy_pipelines) {
		_retire_resource(RetiredResource::KIND_RENDER_PIPELINE, item.pipeline, submitted_generation);
		_retire_resource(RetiredResource::KIND_BIND_GROUP_LAYOUT, item.layout, submitted_generation);
	}
	copy_pipelines.clear();
}

/***************************/
/**** CLEAR ATTACHMENTS ****/
/***************************/

void RenderingDeviceDriverWebGPU::_clear_pipelines_shutdown() {
	for (uint32_t i = 0; i < clear_pipelines.size(); i++) {
		if (clear_pipelines[i].pipeline) {
			_retire_resource(RetiredResource::KIND_RENDER_PIPELINE, clear_pipelines[i].pipeline, submitted_generation);
		}
	}
	clear_pipelines.clear();

	for (uint32_t i = 0; i < clear_bind_groups.size(); i++) {
		if (clear_bind_groups[i].bind_group) {
			_retire_resource(RetiredResource::KIND_BIND_GROUP, clear_bind_groups[i].bind_group, clear_bind_groups[i].last_use_generation);
		}
	}
	clear_bind_groups.clear();

	if (clear_pipeline_layout) {
		_retire_resource(RetiredResource::KIND_PIPELINE_LAYOUT, clear_pipeline_layout, submitted_generation);
		clear_pipeline_layout = nullptr;
	}
	if (clear_bind_group_layout) {
		_retire_resource(RetiredResource::KIND_BIND_GROUP_LAYOUT, clear_bind_group_layout, submitted_generation);
		clear_bind_group_layout = nullptr;
	}

	for (const UnpackPipeline &unpack : unpack_pipelines) {
		_retire_resource(RetiredResource::KIND_COMPUTE_PIPELINE, unpack.pipeline, submitted_generation);
	}
	unpack_pipelines.clear();
	if (byte_copy_pipeline) {
		wgpuComputePipelineRelease(byte_copy_pipeline);
		byte_copy_pipeline = nullptr;
	}
	if (empty_fragment) {
		wgpuShaderModuleRelease(empty_fragment);
		empty_fragment = nullptr;
	}
}

void RenderingDeviceDriverWebGPU::_replay_clear_attachments(
		ReplayState &r_state,
		const AttachmentClear *p_clears,
		uint32_t p_clear_count,
		const Rect2i *p_rects,
		uint32_t p_rect_count,
		const Subpass *p_target) {
	if (!r_state.pass_encoder || !r_state.render_pass || !r_state.framebuffer || p_clear_count == 0 || p_rect_count == 0) {
		return;
	}

	const RenderPass *rp = r_state.render_pass;
	const Framebuffer *fb = r_state.framebuffer;
	if (r_state.subpass_index >= rp->subpasses.size()) {
		return;
	}
	const Subpass &sp = p_target ? *p_target : rp->subpasses[r_state.subpass_index];

	// Lazily create shared bind group layout & pipeline layout for clear draws.
	if (!clear_bind_group_layout) {
		WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
		entry.binding = 0;
		entry.visibility = WGPUShaderStage_Fragment;
		entry.buffer.type = WGPUBufferBindingType_Uniform;
		entry.buffer.hasDynamicOffset = true;
		entry.buffer.minBindingSize = 32;

		WGPUBindGroupLayoutDescriptor bgl_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
		bgl_desc.entryCount = 1;
		bgl_desc.entries = &entry;
		clear_bind_group_layout = wgpuDeviceCreateBindGroupLayout(device, &bgl_desc);
		ERR_FAIL_NULL(clear_bind_group_layout);

		WGPUPipelineLayoutDescriptor pl_desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
		pl_desc.bindGroupLayoutCount = 1;
		pl_desc.bindGroupLayouts = &clear_bind_group_layout;
		clear_pipeline_layout = wgpuDeviceCreatePipelineLayout(device, &pl_desc);
		ERR_FAIL_NULL(clear_pipeline_layout);
	}

	// Determine subpass formats and sample count.
	const uint32_t color_count = MIN(uint32_t(sp.color_references.size()), ClearPipelineKey::MAX_COLOR_TARGETS);
	WGPUTextureFormat color_formats[ClearPipelineKey::MAX_COLOR_TARGETS] = {};
	uint32_t sample_count = 0;
	for (uint32_t i = 0; i < color_count; i++) {
		const AttachmentReference &ref = sp.color_references[i];
		if (ref.attachment != AttachmentReference::UNUSED && ref.attachment < rp->attachments.size()) {
			color_formats[i] = _format_to_wgpu(rp->attachments[ref.attachment].format);
			if (!sample_count) {
				sample_count = webgpu_sample_count(rp->attachments[ref.attachment].samples);
			}
		} else {
			color_formats[i] = WGPUTextureFormat_Undefined;
		}
	}

	WGPUTextureFormat ds_format = WGPUTextureFormat_Undefined;
	if (sp.depth_stencil_reference.attachment != AttachmentReference::UNUSED && sp.depth_stencil_reference.attachment < rp->attachments.size()) {
		ds_format = _format_to_wgpu(rp->attachments[sp.depth_stencil_reference.attachment].format);
		if (!sample_count) {
			sample_count = webgpu_sample_count(rp->attachments[sp.depth_stencil_reference.attachment].samples);
		}
	}

	auto get_or_create_clear_pipeline = [&](const ClearPipelineKey &p_key) -> WGPURenderPipeline {
		for (uint32_t i = 0; i < clear_pipelines.size(); i++) {
			if (clear_pipelines[i].key == p_key) {
				return clear_pipelines[i].pipeline;
			}
		}

		// Build a minimal WGSL shader for this exact target signature.
		std::string wgsl =
				"struct ClearParams { color: vec4<f32>, depth: f32, _p0: f32, _p1: f32, _p2: f32 };\n"
				"@group(0) @binding(0) var<uniform> params: ClearParams;\n"
				"@vertex fn vs_main(@builtin(vertex_index) vid: u32) -> @builtin(position) vec4<f32> {\n"
				"  var pos = array<vec2<f32>, 3>(vec2<f32>(-1.0, -1.0), vec2<f32>(3.0, -1.0), vec2<f32>(-1.0, 3.0));\n"
				"  return vec4<f32>(pos[vid], 0.0, 1.0);\n"
				"}\n";

		bool has_outputs = p_key.clear_depth || (p_key.color_write_mask != 0);
		if (has_outputs) {
			wgsl += "struct FragOut {\n";
			for (uint32_t c = 0; c < p_key.color_count; c++) {
				if ((p_key.color_write_mask & (1U << c)) == 0) {
					continue;
				}
				const char *vec_ty = _wgpu_format_is_uint(p_key.color_formats[c])
						? "vec4<u32>"
						: (_wgpu_format_is_sint(p_key.color_formats[c]) ? "vec4<i32>" : "vec4<f32>");
				wgsl += "  @location(" + std::to_string(c) + ") c" + std::to_string(c) + ": " + vec_ty + ",\n";
			}
			if (p_key.clear_depth) {
				wgsl += "  @builtin(frag_depth) depth: f32,\n";
			}
			wgsl += "};\n@fragment fn fs_main() -> FragOut {\n  var o: FragOut;\n";
			for (uint32_t c = 0; c < p_key.color_count; c++) {
				if ((p_key.color_write_mask & (1U << c)) == 0) {
					continue;
				}
				if (_wgpu_format_is_uint(p_key.color_formats[c])) {
					wgsl += "  o.c" + std::to_string(c) + " = vec4<u32>(params.color);\n";
				} else if (_wgpu_format_is_sint(p_key.color_formats[c])) {
					wgsl += "  o.c" + std::to_string(c) + " = vec4<i32>(params.color);\n";
				} else {
					wgsl += "  o.c" + std::to_string(c) + " = params.color;\n";
				}
			}
			if (p_key.clear_depth) {
				wgsl += "  o.depth = params.depth;\n";
			}
			wgsl += "  return o;\n}\n";
		} else {
			wgsl += "@fragment fn fs_main() {}\n";
		}

		WGPUShaderSourceWGSL wgsl_src = WGPU_SHADER_SOURCE_WGSL_INIT;
		wgsl_src.code = WGPUStringView{ wgsl.c_str(), wgsl.size() };
		WGPUShaderModuleDescriptor mod_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
		mod_desc.nextInChain = &wgsl_src.chain;
		WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device, &mod_desc);
		ERR_FAIL_NULL_V(mod, nullptr);

		WGPUColorTargetState targets[ClearPipelineKey::MAX_COLOR_TARGETS];
		for (uint32_t c = 0; c < p_key.color_count; c++) {
			targets[c] = WGPU_COLOR_TARGET_STATE_INIT;
			targets[c].format = p_key.color_formats[c];
			targets[c].writeMask = (p_key.color_write_mask & (1U << c)) ? WGPUColorWriteMask_All : WGPUColorWriteMask_None;
		}

		WGPUFragmentState frag = WGPU_FRAGMENT_STATE_INIT;
		frag.module = mod;
		frag.entryPoint = WGPUStringView{ "fs_main", 7 };
		frag.targetCount = p_key.color_count;
		frag.targets = (p_key.color_count > 0) ? targets : nullptr;

		WGPUDepthStencilState ds = WGPU_DEPTH_STENCIL_STATE_INIT;
		const bool has_ds = (p_key.depth_stencil_format != WGPUTextureFormat_Undefined);
		if (has_ds) {
			const bool fmt_has_depth = _wgpu_format_has_depth(p_key.depth_stencil_format);
			ds.format = p_key.depth_stencil_format;
			ds.depthWriteEnabled = (fmt_has_depth && p_key.clear_depth) ? WGPUOptionalBool_True : WGPUOptionalBool_False;
			ds.depthCompare = fmt_has_depth ? WGPUCompareFunction_Always : WGPUCompareFunction_Undefined;
			if (p_key.clear_stencil) {
				ds.stencilFront.compare = WGPUCompareFunction_Always;
				ds.stencilFront.failOp = WGPUStencilOperation_Replace;
				ds.stencilFront.depthFailOp = WGPUStencilOperation_Replace;
				ds.stencilFront.passOp = WGPUStencilOperation_Replace;
				ds.stencilBack = ds.stencilFront;
				ds.stencilReadMask = 0xFFU;
				ds.stencilWriteMask = 0xFFU;
			} else {
				ds.stencilFront.compare = WGPUCompareFunction_Always;
				ds.stencilFront.failOp = WGPUStencilOperation_Keep;
				ds.stencilFront.depthFailOp = WGPUStencilOperation_Keep;
				ds.stencilFront.passOp = WGPUStencilOperation_Keep;
				ds.stencilBack = ds.stencilFront;
				ds.stencilReadMask = 0xFFU;
				ds.stencilWriteMask = 0U;
			}
		}

		WGPURenderPipelineDescriptor pipe_desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
		pipe_desc.layout = clear_pipeline_layout;
		pipe_desc.vertex.module = mod;
		pipe_desc.vertex.entryPoint = WGPUStringView{ "vs_main", 7 };
		pipe_desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
		pipe_desc.primitive.cullMode = WGPUCullMode_None;
		pipe_desc.multisample.count = p_key.sample_count;
		pipe_desc.multisample.mask = 0xFFFFFFFFU;
		pipe_desc.depthStencil = has_ds ? &ds : nullptr;
		pipe_desc.fragment = &frag;

		wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
		WGPURenderPipeline pipe = wgpuDeviceCreateRenderPipeline(device, &pipe_desc);
		webgpu_pop_error_scope(device, "internal clear_attachments pipeline");
		wgpuShaderModuleRelease(mod);
		if (!pipe) {
			return nullptr;
		}

		ClearPipelineEntry entry;
		entry.key = p_key;
		entry.pipeline = pipe;
		clear_pipelines.push_back(entry);
		return pipe;
	};

	auto get_clear_bind_group = [&](WGPUBuffer p_buffer, uint64_t p_ring_id) -> WGPUBindGroup {
		for (uint32_t i = 0; i < clear_bind_groups.size(); i++) {
			if (clear_bind_groups[i].ring_id == p_ring_id) {
				clear_bind_groups[i].last_use_generation = submitted_generation + 1;
				return clear_bind_groups[i].bind_group;
			}
		}
		WGPUBindGroupEntry bg_entry = WGPU_BIND_GROUP_ENTRY_INIT;
		bg_entry.binding = 0;
		bg_entry.buffer = p_buffer;
		bg_entry.offset = 0;
		bg_entry.size = 32;

		WGPUBindGroupDescriptor bg_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
		bg_desc.layout = clear_bind_group_layout;
		bg_desc.entryCount = 1;
		bg_desc.entries = &bg_entry;

		WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &bg_desc);
		ERR_FAIL_NULL_V(bg, nullptr);

		ClearBindGroupEntry entry;
		entry.ring_id = p_ring_id;
		entry.bind_group = bg;
		entry.last_use_generation = submitted_generation + 1;
		clear_bind_groups.push_back(entry);
		return bg;
	};

	struct ClearParams {
		float color[4];
		float depth;
		float pad[3];
	};

	wgpuRenderPassEncoderSetViewport(r_state.pass_encoder, 0.0f, 0.0f, float(fb->width), float(fb->height), 0.0f, 1.0f);

	for (uint32_t c = 0; c < p_clear_count; c++) {
		const AttachmentClear &ac = p_clears[c];
		ClearPipelineKey key;
		key.color_count = color_count;
		for (uint32_t i = 0; i < color_count; i++) {
			key.color_formats[i] = color_formats[i];
		}
		key.depth_stencil_format = ds_format;
		key.sample_count = sample_count;

		ClearParams params = {};
		if (ac.aspect.has_flag(TEXTURE_ASPECT_COLOR_BIT) && ac.color_attachment < color_count && color_formats[ac.color_attachment] != WGPUTextureFormat_Undefined) {
			key.color_write_mask = uint8_t(1U << ac.color_attachment);
			params.color[0] = ac.value.color.r;
			params.color[1] = ac.value.color.g;
			params.color[2] = ac.value.color.b;
			params.color[3] = ac.value.color.a;
		}
		if (ac.aspect.has_flag(TEXTURE_ASPECT_DEPTH_BIT) && _wgpu_format_has_depth(ds_format) && !r_state.subpass_depth_read_only) {
			key.clear_depth = true;
			params.depth = CLAMP(ac.value.depth, 0.0f, 1.0f);
		}
		if (ac.aspect.has_flag(TEXTURE_ASPECT_STENCIL_BIT) && _wgpu_format_has_stencil(ds_format) && !r_state.subpass_stencil_read_only) {
			key.clear_stencil = true;
		}

		if (key.color_write_mask == 0 && !key.clear_depth && !key.clear_stencil) {
			continue;
		}

		WGPURenderPipeline clear_pipe = get_or_create_clear_pipeline(key);
		if (!clear_pipe) {
			continue;
		}

		WGPUBuffer ring_buf = nullptr;
		uint64_t ring_id = 0;
		uint32_t ring_offset = 0;
		if (!_push_ring_allocate(r_state, sizeof(ClearParams), reinterpret_cast<const uint8_t *>(&params), sizeof(ClearParams), ring_buf, ring_id, ring_offset)) {
			continue;
		}
		WGPUBindGroup bg = get_clear_bind_group(ring_buf, ring_id);
		if (!bg) {
			continue;
		}

		wgpuRenderPassEncoderSetPipeline(r_state.pass_encoder, clear_pipe);
		_set_render_bind_group(r_state, 0, bg, 1, &ring_offset);
		if (key.clear_stencil) {
			_set_stencil_reference(r_state, ac.value.stencil);
		}

		for (uint32_t r = 0; r < p_rect_count; r++) {
			const Rect2i &rect = p_rects[r];
			const int32_t x0 = CLAMP(rect.position.x, 0, int32_t(fb->width));
			const int32_t y0 = CLAMP(rect.position.y, 0, int32_t(fb->height));
			const int32_t x1 = CLAMP(rect.position.x + rect.size.x, x0, int32_t(fb->width));
			const int32_t y1 = CLAMP(rect.position.y + rect.size.y, y0, int32_t(fb->height));
			const uint32_t rw = uint32_t(x1 - x0);
			const uint32_t rh = uint32_t(y1 - y0);
			if (rw == 0 || rh == 0) {
				continue;
			}
			wgpuRenderPassEncoderSetScissorRect(r_state.pass_encoder, uint32_t(x0), uint32_t(y0), rw, rh);
			wgpuRenderPassEncoderDraw(r_state.pass_encoder, 3, 1, 0, 0);
		}
	}

	// Restore viewport, scissor, stencil reference, and mark user pipeline/bindings dirty.
	if (r_state.has_viewport) {
		_apply_viewport(r_state);
	}
	if (r_state.has_scissor) {
		_apply_scissor(r_state);
	}
	if (r_state.has_stencil_reference) {
		_set_stencil_reference(r_state, r_state.stencil_reference);
	}
	r_state.active_wgpu_render_pipeline = nullptr;
	r_state.render_pipeline_dirty = true;
	r_state.render_sets_dirty_mask = 0xFFFFFFFFU;
	r_state.push_constants_dirty = true;
}
