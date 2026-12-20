/**************************************************************************/
/*  rendering_device_driver_webgpu.cpp                                    */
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

#include "rendering_context_driver_webgpu.h"

#include "core/config/project_settings.h"

#include <webgpu/webgpu.h>

#include <cstdint>

static void _work_done_callback(WGPUQueueWorkDoneStatus p_status, void *p_userdata1, void *p_userdata2) {
	RenderingDeviceDriverWebGPU::_on_work_done(p_status, static_cast<RenderingDeviceDriverWebGPU::WorkDoneContext *>(p_userdata1));
}

void RenderingDeviceDriverWebGPU::_on_work_done(WGPUQueueWorkDoneStatus p_status, WorkDoneContext *p_ctx) {
	if (!p_ctx) {
		return;
	}
	RenderingDeviceDriverWebGPU *driver = p_ctx->driver;
	uint64_t gen = p_ctx->generation;
	if (!driver) {
		memdelete(p_ctx);
		return;
	}

	if (p_status == WGPUQueueWorkDoneStatus_Success) {
		if (gen > driver->completed_generation) {
			driver->completed_generation = gen;
		}
	} else {
		driver->device_lost = true;
		ERR_PRINT(vformat("WebGPU: queue work done failed with status %d.", int(p_status)));
	}

	driver->_prune_completed_submissions(p_ctx);
	memdelete(p_ctx);
}

void RenderingDeviceDriverWebGPU::_prune_completed_submissions(WorkDoneContext *p_fired_ctx) {
	uint32_t write_idx = 0;
	for (uint32_t i = 0; i < pending_submissions.size(); i++) {
		PendingSubmission &entry = pending_submissions[i];
		if (entry.context == p_fired_ctx) {
			continue;
		}
		if (entry.generation <= completed_generation) {
			if (entry.context) {
				entry.context->driver = nullptr;
			}
			continue;
		}
		if (write_idx != i) {
			pending_submissions[write_idx] = entry;
		}
		write_idx++;
	}
	pending_submissions.resize(write_idx);
}

Error RenderingDeviceDriverWebGPU::_submit_and_signal(Fence *p_fence, uint64_t *r_generation) {
	if (device_lost) {
		ERR_FAIL_V_MSG(FAILED, "WebGPU: cannot submit because the device was lost.");
	}
	WGPUQueue queue = context_driver ? context_driver->wgpu_queue() : nullptr;
	ERR_FAIL_NULL_V_MSG(queue, FAILED, "WebGPU: cannot submit without a valid queue.");

	// C2: replay recorded command buffers into a WGPUCommandBuffer list before submitting.
	wgpuQueueSubmit(queue, 0, nullptr);

	uint64_t gen = ++submitted_generation;
	if (p_fence) {
		p_fence->generation = gen;
	}
	if (r_generation) {
		*r_generation = gen;
	}

	WorkDoneContext *ctx = memnew(WorkDoneContext);
	ctx->driver = this;
	ctx->generation = gen;

	WGPUQueueWorkDoneCallbackInfo cb = {};
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = _work_done_callback;
	cb.userdata1 = ctx;
	cb.userdata2 = nullptr;

	WGPUFuture future = wgpuQueueOnSubmittedWorkDone(queue, cb);
	// Guard against the callback having already fired synchronously during registration.
	if (completed_generation < gen && !device_lost) {
		PendingSubmission pending;
		pending.generation = gen;
		pending.future = future;
		pending.context = ctx;
		pending_submissions.push_back(pending);
	}
	return OK;
}

/*****************/
/**** GENERIC ****/
/*****************/

Error RenderingDeviceDriverWebGPU::initialize(uint32_t p_device_index, uint32_t p_frame_count) {
	ERR_FAIL_V_MSG(ERR_UNAVAILABLE, "WebGPU: initialize is not implemented yet.");
}

/*****************/
/**** BUFFERS ****/
/*****************/

RDD::BufferID RenderingDeviceDriverWebGPU::buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) {
	ERR_FAIL_V_MSG(BufferID(), "WebGPU: buffer_create is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) {
	ERR_FAIL_V_MSG(false, "WebGPU: buffer_set_texel_format is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::buffer_free(BufferID p_buffer) {
	ERR_FAIL_MSG("WebGPU: buffer_free is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_allocation_size(BufferID p_buffer) {
	ERR_FAIL_V_MSG(0, "WebGPU: buffer_get_allocation_size is not implemented yet.");
}

uint8_t *RenderingDeviceDriverWebGPU::buffer_map(BufferID p_buffer) {
	ERR_FAIL_V_MSG(nullptr, "WebGPU: buffer_map is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::buffer_unmap(BufferID p_buffer) {
	ERR_FAIL_MSG("WebGPU: buffer_unmap is not implemented yet.");
}

uint8_t *RenderingDeviceDriverWebGPU::buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) {
	ERR_FAIL_V_MSG(nullptr, "WebGPU: buffer_persistent_map_advance is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_dynamic_offsets(Span<BufferID> p_buffers) {
	ERR_FAIL_V_MSG(0, "WebGPU: buffer_get_dynamic_offsets is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_device_address(BufferID p_buffer) {
	ERR_FAIL_V_MSG(0, "WebGPU: buffer_get_device_address is not implemented yet.");
}

/*****************/
/**** TEXTURE ****/
/*****************/

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create(const TextureFormat &p_format, const TextureView &p_view) {
	ERR_FAIL_V_MSG(TextureID(), "WebGPU: texture_create is not implemented yet.");
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) {
	ERR_FAIL_V_MSG(TextureID(), "WebGPU: texture_create_from_extension is not implemented yet.");
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_shared(TextureID p_original_texture, const TextureView &p_view) {
	ERR_FAIL_V_MSG(TextureID(), "WebGPU: texture_create_shared is not implemented yet.");
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) {
	ERR_FAIL_V_MSG(TextureID(), "WebGPU: texture_create_shared_from_slice is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::texture_free(TextureID p_texture) {
	ERR_FAIL_MSG("WebGPU: texture_free is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::texture_get_allocation_size(TextureID p_texture) {
	ERR_FAIL_V_MSG(0, "WebGPU: texture_get_allocation_size is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) {
	ERR_FAIL_MSG("WebGPU: texture_get_copyable_layout is not implemented yet.");
}

Vector<uint8_t> RenderingDeviceDriverWebGPU::texture_get_data(TextureID p_texture, uint32_t p_layer) {
	ERR_FAIL_V_MSG(Vector<uint8_t>(), "WebGPU: texture_get_data is not implemented yet.");
}

BitField<RDD::TextureUsageBits> RenderingDeviceDriverWebGPU::texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) {
	ERR_FAIL_V_MSG(BitField<TextureUsageBits>(), "WebGPU: texture_get_usages_supported_by_format is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) {
	ERR_FAIL_V_MSG(false, "WebGPU: texture_can_make_shared_with_format is not implemented yet.");
}

/*****************/
/**** SAMPLER ****/
/*****************/

RDD::SamplerID RenderingDeviceDriverWebGPU::sampler_create(const SamplerState &p_state) {
	ERR_FAIL_V_MSG(SamplerID(), "WebGPU: sampler_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::sampler_free(SamplerID p_sampler) {
	ERR_FAIL_MSG("WebGPU: sampler_free is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) {
	ERR_FAIL_V_MSG(false, "WebGPU: sampler_is_format_supported_for_filter is not implemented yet.");
}

/**********************/
/**** VERTEX ARRAY ****/
/**********************/

RDD::VertexFormatID RenderingDeviceDriverWebGPU::vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) {
	ERR_FAIL_V_MSG(VertexFormatID(), "WebGPU: vertex_format_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::vertex_format_free(VertexFormatID p_vertex_format) {
	ERR_FAIL_MSG("WebGPU: vertex_format_free is not implemented yet.");
}

/******************/
/**** BARRIERS ****/
/******************/

void RenderingDeviceDriverWebGPU::command_pipeline_barrier(
		CommandBufferID p_cmd_buffer,
		BitField<PipelineStageBits> p_src_stages,
		BitField<PipelineStageBits> p_dst_stages,
		VectorView<MemoryAccessBarrier> p_memory_barriers,
		VectorView<BufferBarrier> p_buffer_barriers,
		VectorView<TextureBarrier> p_texture_barriers,
		VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) {
	ERR_FAIL_MSG("WebGPU: command_pipeline_barrier is not implemented yet.");
}

/****************/
/**** FENCES ****/
/****************/

RDD::FenceID RenderingDeviceDriverWebGPU::fence_create() {
	Fence *fence = memnew(Fence);
	return FenceID(fence);
}

Error RenderingDeviceDriverWebGPU::fence_wait(FenceID p_fence) {
	ERR_FAIL_COND_V(!p_fence, ERR_INVALID_PARAMETER);
	const Fence *fence = reinterpret_cast<const Fence *>(uintptr_t(p_fence.id));

	if (device_lost) {
		ERR_FAIL_V_MSG(FAILED, "WebGPU: fence_wait failed because the device was lost.");
	}
	if (completed_generation >= fence->generation) {
		return OK;
	}

	WGPUInstance inst = context_driver ? context_driver->wgpu_instance() : nullptr;
	ERR_FAIL_NULL_V_MSG(inst, FAILED, "WebGPU: fence_wait called without a valid instance.");

	WGPUFuture target_future = {};
	bool found = false;
	for (uint32_t i = 0; i < pending_submissions.size(); i++) {
		if (pending_submissions[i].generation >= fence->generation) {
			target_future = pending_submissions[i].future;
			found = true;
			break;
		}
	}
	if (!found) {
		if (completed_generation >= fence->generation) {
			return OK;
		}
		ERR_FAIL_V_MSG(FAILED, "WebGPU: fence_wait could not find pending submission for fence generation.");
	}

	WGPUFutureWaitInfo wait_info = {};
	wait_info.future = target_future;
	wait_info.completed = false;

	WGPUWaitStatus status = wgpuInstanceWaitAny(inst, 1, &wait_info, UINT64_MAX);
	if (status != WGPUWaitStatus_Success) {
		device_lost = true;
		ERR_FAIL_V_MSG(FAILED, vformat("WebGPU: wgpuInstanceWaitAny failed with status %d.", int(status)));
	}
	if (device_lost) {
		ERR_FAIL_V_MSG(FAILED, "WebGPU: device was lost while waiting on fence.");
	}
	if (completed_generation < fence->generation) {
		ERR_FAIL_V_MSG(FAILED, "WebGPU: fence generation did not complete after wait.");
	}
	return OK;
}

void RenderingDeviceDriverWebGPU::fence_free(FenceID p_fence) {
	ERR_FAIL_COND(!p_fence);
	Fence *fence = reinterpret_cast<Fence *>(uintptr_t(p_fence.id));
	memdelete(fence);
}

/********************/
/**** SEMAPHORES ****/
/********************/

RDD::SemaphoreID RenderingDeviceDriverWebGPU::semaphore_create() {
	// WebGPU executes all submissions in order on a single queue.
	return SemaphoreID(uint64_t(1));
}

void RenderingDeviceDriverWebGPU::semaphore_free(SemaphoreID p_semaphore) {
}

/*************************/
/**** COMMAND BUFFERS ****/
/*************************/

// ----- QUEUE FAMILY -----

RDD::CommandQueueFamilyID RenderingDeviceDriverWebGPU::command_queue_family_get(BitField<CommandQueueFamilyBits> p_cmd_queue_family_bits, RenderingContextDriver::SurfaceID p_surface) {
	// Graphics, compute and transfer all share the single WebGPU queue.
	return CommandQueueFamilyID(uint64_t(1));
}

// ----- QUEUE -----

RDD::CommandQueueID RenderingDeviceDriverWebGPU::command_queue_create(CommandQueueFamilyID p_cmd_queue_family, bool p_identify_as_main_queue) {
	ERR_FAIL_COND_V(!p_cmd_queue_family, CommandQueueID());
	WGPUQueue queue = context_driver ? context_driver->wgpu_queue() : nullptr;
	ERR_FAIL_NULL_V_MSG(queue, CommandQueueID(), "WebGPU: queue is not initialized.");
	return CommandQueueID(queue);
}

Error RenderingDeviceDriverWebGPU::command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) {
	ERR_FAIL_COND_V(!p_cmd_queue, ERR_INVALID_PARAMETER);

	if (p_cmd_buffers.size() != 0) {
		// C2: replay recorded command buffers into WGPUCommandBuffer handles.
	}

	Fence *fence = p_cmd_fence ? reinterpret_cast<Fence *>(uintptr_t(p_cmd_fence.id)) : nullptr;
	uint64_t gen = 0;
	if (fence || p_swap_chains.size() != 0) {
		Error err = _submit_and_signal(fence, &gen);
		if (err != OK) {
			return err;
		}
	}

	if (p_swap_chains.size() != 0) {
		// C2: present swap chains (release surface textures so the browser composites them).
		present_generations[present_count % frame_queue_size] = gen;
		present_count++;
	}

	return OK;
}

void RenderingDeviceDriverWebGPU::command_queue_free(CommandQueueID p_cmd_queue) {
}

// ----- POOL -----

RDD::CommandPoolID RenderingDeviceDriverWebGPU::command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) {
	ERR_FAIL_V_MSG(CommandPoolID(), "WebGPU: command_pool_create is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::command_pool_reset(CommandPoolID p_cmd_pool) {
	ERR_FAIL_V_MSG(false, "WebGPU: command_pool_reset is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_pool_free(CommandPoolID p_cmd_pool) {
	ERR_FAIL_MSG("WebGPU: command_pool_free is not implemented yet.");
}

// ----- BUFFER -----

RDD::CommandBufferID RenderingDeviceDriverWebGPU::command_buffer_create(CommandPoolID p_cmd_pool) {
	ERR_FAIL_V_MSG(CommandBufferID(), "WebGPU: command_buffer_create is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::command_buffer_begin(CommandBufferID p_cmd_buffer) {
	ERR_FAIL_V_MSG(false, "WebGPU: command_buffer_begin is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) {
	ERR_FAIL_V_MSG(false, "WebGPU: command_buffer_begin_secondary is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_buffer_end(CommandBufferID p_cmd_buffer) {
	ERR_FAIL_MSG("WebGPU: command_buffer_end is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) {
	ERR_FAIL_MSG("WebGPU: command_buffer_execute_secondary is not implemented yet.");
}

/********************/
/**** SWAP CHAIN ****/
/********************/

RDD::SwapChainID RenderingDeviceDriverWebGPU::swap_chain_create(RenderingContextDriver::SurfaceID p_surface) {
	ERR_FAIL_V_MSG(SwapChainID(), "WebGPU: swap_chain_create is not implemented yet.");
}

Error RenderingDeviceDriverWebGPU::swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) {
	ERR_FAIL_V_MSG(ERR_UNAVAILABLE, "WebGPU: swap_chain_resize is not implemented yet.");
}

RDD::FramebufferID RenderingDeviceDriverWebGPU::swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) {
	ERR_FAIL_V_MSG(FramebufferID(), "WebGPU: swap_chain_acquire_framebuffer is not implemented yet.");
}

RDD::RenderPassID RenderingDeviceDriverWebGPU::swap_chain_get_render_pass(SwapChainID p_swap_chain) {
	ERR_FAIL_V_MSG(RenderPassID(), "WebGPU: swap_chain_get_render_pass is not implemented yet.");
}

RDD::DataFormat RenderingDeviceDriverWebGPU::swap_chain_get_format(SwapChainID p_swap_chain) {
	ERR_FAIL_V_MSG(DATA_FORMAT_MAX, "WebGPU: swap_chain_get_format is not implemented yet.");
}

RDD::ColorSpace RenderingDeviceDriverWebGPU::swap_chain_get_color_space(SwapChainID p_swap_chain) {
	ERR_FAIL_V_MSG(COLOR_SPACE_MAX, "WebGPU: swap_chain_get_color_space is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) {
	ERR_FAIL_V_MSG(false, "WebGPU: swap_chain_get_hdr_output_supported is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::swap_chain_free(SwapChainID p_swap_chain) {
	ERR_FAIL_MSG("WebGPU: swap_chain_free is not implemented yet.");
}

/*********************/
/**** FRAMEBUFFER ****/
/*********************/

RDD::FramebufferID RenderingDeviceDriverWebGPU::framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) {
	ERR_FAIL_V_MSG(FramebufferID(), "WebGPU: framebuffer_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::framebuffer_free(FramebufferID p_framebuffer) {
	ERR_FAIL_MSG("WebGPU: framebuffer_free is not implemented yet.");
}

/****************/
/**** SHADER ****/
/****************/

RDD::ShaderID RenderingDeviceDriverWebGPU::shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) {
	ERR_FAIL_V_MSG(ShaderID(), "WebGPU: shader_create_from_container is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::shader_free(ShaderID p_shader) {
	ERR_FAIL_MSG("WebGPU: shader_free is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::shader_destroy_modules(ShaderID p_shader) {
	ERR_FAIL_MSG("WebGPU: shader_destroy_modules is not implemented yet.");
}

/*********************/
/**** UNIFORM SET ****/
/*********************/

RDD::UniformSetID RenderingDeviceDriverWebGPU::uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) {
	ERR_FAIL_V_MSG(UniformSetID(), "WebGPU: uniform_set_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::uniform_set_free(UniformSetID p_uniform_set) {
	ERR_FAIL_MSG("WebGPU: uniform_set_free is not implemented yet.");
}

uint32_t RenderingDeviceDriverWebGPU::uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const {
	ERR_FAIL_V_MSG(0, "WebGPU: uniform_sets_get_dynamic_offsets is not implemented yet.");
}

// ----- COMMANDS -----

void RenderingDeviceDriverWebGPU::command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {
	ERR_FAIL_MSG("WebGPU: command_uniform_set_prepare_for_use is not implemented yet.");
}

/******************/
/**** TRANSFER ****/
/******************/

void RenderingDeviceDriverWebGPU::command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) {
	ERR_FAIL_MSG("WebGPU: command_clear_buffer is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) {
	ERR_FAIL_MSG("WebGPU: command_copy_buffer is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) {
	ERR_FAIL_MSG("WebGPU: command_copy_texture is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) {
	ERR_FAIL_MSG("WebGPU: command_resolve_texture is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) {
	ERR_FAIL_MSG("WebGPU: command_clear_color_texture is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) {
	ERR_FAIL_MSG("WebGPU: command_clear_depth_stencil_texture is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) {
	ERR_FAIL_MSG("WebGPU: command_copy_buffer_to_texture is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) {
	ERR_FAIL_MSG("WebGPU: command_copy_texture_to_buffer is not implemented yet.");
}

/******************/
/**** PIPELINE ****/
/******************/

void RenderingDeviceDriverWebGPU::pipeline_free(PipelineID p_pipeline) {
	ERR_FAIL_MSG("WebGPU: pipeline_free is not implemented yet.");
}

// ----- BINDING -----

void RenderingDeviceDriverWebGPU::command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) {
	ERR_FAIL_MSG("WebGPU: command_bind_push_constants is not implemented yet.");
}

// ----- CACHE -----

bool RenderingDeviceDriverWebGPU::pipeline_cache_create(const Vector<uint8_t> &p_data) {
	return false;
}

void RenderingDeviceDriverWebGPU::pipeline_cache_free() {
	ERR_FAIL_MSG("WebGPU: pipeline_cache_free is not implemented yet.");
}

size_t RenderingDeviceDriverWebGPU::pipeline_cache_query_size() {
	return 0;
}

Vector<uint8_t> RenderingDeviceDriverWebGPU::pipeline_cache_serialize() {
	return Vector<uint8_t>();
}

/*******************/
/**** RENDERING ****/
/*******************/

// ----- SUBPASS -----

RDD::RenderPassID RenderingDeviceDriverWebGPU::render_pass_create(VectorView<Attachment> p_attachments, VectorView<Subpass> p_subpasses, VectorView<SubpassDependency> p_subpass_dependencies, uint32_t p_view_count, AttachmentReference p_fragment_density_map_attachment) {
	ERR_FAIL_V_MSG(RenderPassID(), "WebGPU: render_pass_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::render_pass_free(RenderPassID p_render_pass) {
	ERR_FAIL_MSG("WebGPU: render_pass_free is not implemented yet.");
}

// ----- COMMANDS -----

void RenderingDeviceDriverWebGPU::command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) {
	ERR_FAIL_MSG("WebGPU: command_begin_render_pass is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_end_render_pass(CommandBufferID p_cmd_buffer) {
	ERR_FAIL_MSG("WebGPU: command_end_render_pass is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) {
	ERR_FAIL_MSG("WebGPU: command_next_render_subpass is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) {
	ERR_FAIL_MSG("WebGPU: command_render_set_viewport is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) {
	ERR_FAIL_MSG("WebGPU: command_render_set_scissor is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) {
	ERR_FAIL_MSG("WebGPU: command_render_clear_attachments is not implemented yet.");
}

// Binding.

void RenderingDeviceDriverWebGPU::command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	ERR_FAIL_MSG("WebGPU: command_bind_render_pipeline is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	ERR_FAIL_MSG("WebGPU: command_bind_render_uniform_sets is not implemented yet.");
}

// Drawing.

void RenderingDeviceDriverWebGPU::command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) {
	ERR_FAIL_MSG("WebGPU: command_render_draw is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) {
	ERR_FAIL_MSG("WebGPU: command_render_draw_indexed is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {
	ERR_FAIL_MSG("WebGPU: command_render_draw_indexed_indirect is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {
	ERR_FAIL_MSG("WebGPU: command_render_draw_indexed_indirect_count is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {
	ERR_FAIL_MSG("WebGPU: command_render_draw_indirect is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {
	ERR_FAIL_MSG("WebGPU: command_render_draw_indirect_count is not implemented yet.");
}

// Buffer binding.

void RenderingDeviceDriverWebGPU::command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) {
	ERR_FAIL_MSG("WebGPU: command_render_bind_vertex_buffers is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) {
	ERR_FAIL_MSG("WebGPU: command_render_bind_index_buffer is not implemented yet.");
}

// Dynamic state.

void RenderingDeviceDriverWebGPU::command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) {
	ERR_FAIL_MSG("WebGPU: command_render_set_blend_constants is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) {
	ERR_FAIL_MSG("WebGPU: command_render_set_line_width is not implemented yet.");
}

// ----- PIPELINE -----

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
	ERR_FAIL_V_MSG(PipelineID(), "WebGPU: render_pipeline_create is not implemented yet.");
}

/*****************/
/**** COMPUTE ****/
/*****************/

// ----- COMMANDS -----

// Binding.

void RenderingDeviceDriverWebGPU::command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	ERR_FAIL_MSG("WebGPU: command_bind_compute_pipeline is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	ERR_FAIL_MSG("WebGPU: command_bind_compute_uniform_sets is not implemented yet.");
}

// Dispatching.

void RenderingDeviceDriverWebGPU::command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) {
	ERR_FAIL_MSG("WebGPU: command_compute_dispatch is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) {
	ERR_FAIL_MSG("WebGPU: command_compute_dispatch_indirect is not implemented yet.");
}

// ----- PIPELINE -----

RDD::PipelineID RenderingDeviceDriverWebGPU::compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	ERR_FAIL_V_MSG(PipelineID(), "WebGPU: compute_pipeline_create is not implemented yet.");
}

/********************/
/**** RAYTRACING ****/
/********************/

// ----- ACCELERATION STRUCTURE -----

RDD::AccelerationStructureID RenderingDeviceDriverWebGPU::blas_create(VectorView<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags) {
	ERR_FAIL_V_MSG(AccelerationStructureID(), "WebGPU: blas_create is not implemented yet.");
}

RDD::AccelerationStructureID RenderingDeviceDriverWebGPU::tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags) {
	ERR_FAIL_V_MSG(AccelerationStructureID(), "WebGPU: tlas_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::acceleration_structure_instance_write(uint8_t *r_driver_instance, const AccelerationStructureInstance &p_instance) {
	ERR_FAIL_MSG("WebGPU: acceleration_structure_instance_write is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::acceleration_structure_free(AccelerationStructureID p_acceleration_structure) {
	ERR_FAIL_MSG("WebGPU: acceleration_structure_free is not implemented yet.");
}

uint32_t RenderingDeviceDriverWebGPU::acceleration_structure_get_scratch_size_bytes(AccelerationStructureID p_acceleration_structure) {
	ERR_FAIL_V_MSG(0, "WebGPU: acceleration_structure_get_scratch_size_bytes is not implemented yet.");
}

// ----- PIPELINE -----

RDD::RaytracingPipelineID RenderingDeviceDriverWebGPU::raytracing_pipeline_create(VectorView<PipelineShader> p_shaders, VectorView<uint32_t> p_raygen_shader_indices, VectorView<uint32_t> p_miss_shader_indices, VectorView<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth, ShaderID p_layout_defining_shader) {
	ERR_FAIL_V_MSG(RaytracingPipelineID(), "WebGPU: raytracing_pipeline_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::raytracing_pipeline_free(RaytracingPipelineID p_pipeline) {
	ERR_FAIL_MSG("WebGPU: raytracing_pipeline_free is not implemented yet.");
}

bool RenderingDeviceDriverWebGPU::raytracing_pipeline_get_shader_group_handles(RaytracingPipelineID p_pipeline, uint32_t p_group_index_offset, VectorView<uint32_t> p_group_indices, uint8_t *r_data, uint32_t p_data_stride_bytes) {
	ERR_FAIL_V_MSG(false, "WebGPU: raytracing_pipeline_get_shader_group_handles is not implemented yet.");
}

// ----- COMMANDS -----

void RenderingDeviceDriverWebGPU::command_build_blas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer) {
	ERR_FAIL_MSG("WebGPU: command_build_blas is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_build_tlas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer, BufferID p_instance_buffer, uint32_t p_instance_offset, uint32_t p_instance_count) {
	ERR_FAIL_MSG("WebGPU: command_build_tlas is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_bind_raytracing_pipeline(CommandBufferID p_cmd_buffer, RaytracingPipelineID p_pipeline) {
	ERR_FAIL_MSG("WebGPU: command_bind_raytracing_pipeline is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_bind_raytracing_uniform_set(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {
	ERR_FAIL_MSG("WebGPU: command_bind_raytracing_uniform_set is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_trace_rays(CommandBufferID p_cmd_buffer, const ShaderBindingTable &p_raygen_sbt, const ShaderBindingTable &p_miss_sbt, const ShaderBindingTable &p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth) {
	ERR_FAIL_MSG("WebGPU: command_trace_rays is not implemented yet.");
}

/*****************/
/**** QUERIES ****/
/*****************/

// ----- TIMESTAMP -----

// Basic.

RDD::QueryPoolID RenderingDeviceDriverWebGPU::timestamp_query_pool_create(uint32_t p_query_count) {
	ERR_FAIL_V_MSG(QueryPoolID(), "WebGPU: timestamp_query_pool_create is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::timestamp_query_pool_free(QueryPoolID p_pool_id) {
	ERR_FAIL_MSG("WebGPU: timestamp_query_pool_free is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) {
	ERR_FAIL_MSG("WebGPU: timestamp_query_pool_get_results is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::timestamp_query_result_to_time(uint64_t p_result) {
	ERR_FAIL_V_MSG(0, "WebGPU: timestamp_query_result_to_time is not implemented yet.");
}

// Commands.

void RenderingDeviceDriverWebGPU::command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) {
	ERR_FAIL_MSG("WebGPU: command_timestamp_query_pool_reset is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) {
	ERR_FAIL_MSG("WebGPU: command_timestamp_write is not implemented yet.");
}

/****************/
/**** LABELS ****/
/****************/

void RenderingDeviceDriverWebGPU::command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) {
	ERR_FAIL_MSG("WebGPU: command_begin_label is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::command_end_label(CommandBufferID p_cmd_buffer) {
	ERR_FAIL_MSG("WebGPU: command_end_label is not implemented yet.");
}

/****************/
/**** DEBUG *****/
/****************/

void RenderingDeviceDriverWebGPU::command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) {
	ERR_FAIL_MSG("WebGPU: command_insert_breadcrumb is not implemented yet.");
}

/********************/
/**** SUBMISSION ****/
/********************/

void RenderingDeviceDriverWebGPU::begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) {
	ERR_FAIL_MSG("WebGPU: begin_segment is not implemented yet.");
}

void RenderingDeviceDriverWebGPU::end_segment() {
	ERR_FAIL_MSG("WebGPU: end_segment is not implemented yet.");
}

/**************/
/**** MISC ****/
/**************/

void RenderingDeviceDriverWebGPU::set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) {
	ERR_FAIL_MSG("WebGPU: set_object_name is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::get_resource_native_handle(DriverResource p_type, ID p_driver_id) {
	ERR_FAIL_V_MSG(0, "WebGPU: get_resource_native_handle is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::get_total_memory_used() {
	ERR_FAIL_V_MSG(0, "WebGPU: get_total_memory_used is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::get_lazily_memory_used() {
	ERR_FAIL_V_MSG(0, "WebGPU: get_lazily_memory_used is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::limit_get(Limit p_limit) {
	ERR_FAIL_V_MSG(0, "WebGPU: limit_get is not implemented yet.");
}

uint64_t RenderingDeviceDriverWebGPU::api_trait_get(ApiTrait p_trait) {
	switch (p_trait) {
		case API_TRAIT_HONORS_PIPELINE_BARRIERS:
			return 0;
		default:
			return RenderingDeviceDriver::api_trait_get(p_trait);
	}
}

bool RenderingDeviceDriverWebGPU::has_feature(Features p_feature) {
	ERR_FAIL_V_MSG(false, "WebGPU: has_feature is not implemented yet.");
}

const RDD::MultiviewCapabilities &RenderingDeviceDriverWebGPU::get_multiview_capabilities() {
	ERR_FAIL_V_MSG(multiview_capabilities, "WebGPU: get_multiview_capabilities is not implemented yet.");
}

const RDD::FragmentShadingRateCapabilities &RenderingDeviceDriverWebGPU::get_fragment_shading_rate_capabilities() {
	ERR_FAIL_V_MSG(fsr_capabilities, "WebGPU: get_fragment_shading_rate_capabilities is not implemented yet.");
}

const RDD::FragmentDensityMapCapabilities &RenderingDeviceDriverWebGPU::get_fragment_density_map_capabilities() {
	ERR_FAIL_V_MSG(fdm_capabilities, "WebGPU: get_fragment_density_map_capabilities is not implemented yet.");
}

String RenderingDeviceDriverWebGPU::get_api_name() const {
	return "WebGPU";
}

String RenderingDeviceDriverWebGPU::get_api_version() const {
	return "1.0";
}

String RenderingDeviceDriverWebGPU::get_pipeline_cache_uuid() const {
	return String();
}

const RDD::Capabilities &RenderingDeviceDriverWebGPU::get_capabilities() const {
	ERR_FAIL_V_MSG(capabilities, "WebGPU: get_capabilities is not implemented yet.");
}

const RenderingShaderContainerFormat &RenderingDeviceDriverWebGPU::get_shader_container_format() const {
	return shader_container_format;
}

/******************/

bool RenderingDeviceDriverWebGPU::frame_ready() const {
	// RD's swap_buffers() submits the current frame slot and then immediately
	// calls _begin_frame() on the next slot, which waits on that slot's fence.
	// With Q frame slots, before iteration k runs there have been k presents;
	// the upcoming iteration will submit slot (k % Q) and then _begin_frame()
	// will wait on slot ((k + 1) % Q), which was submitted Q - 1 presents ago.
	// While fewer than Q - 1 presents have occurred, that slot has never been
	// submitted yet, so the gate is open.
	const uint64_t slots_ahead = frame_queue_size - 1;
	if (present_count < slots_ahead) {
		return true;
	}
	const uint64_t required_gen = present_generations[(present_count - slots_ahead) % frame_queue_size];
	return completed_generation >= required_gen;
}

RenderingDeviceDriverWebGPU::RenderingDeviceDriverWebGPU(RenderingContextDriverWebGPU *p_context_driver) :
		context_driver(p_context_driver) {
	frame_queue_size = MAX(2U, uint32_t(GLOBAL_GET("rendering/rendering_device/vsync/frame_queue_size")));
	present_generations.resize(frame_queue_size);
	for (uint32_t i = 0; i < frame_queue_size; i++) {
		present_generations[i] = 0;
	}
}

RenderingDeviceDriverWebGPU::~RenderingDeviceDriverWebGPU() {
	for (uint32_t i = 0; i < pending_submissions.size(); i++) {
		if (pending_submissions[i].context) {
			pending_submissions[i].context->driver = nullptr;
		}
	}
	pending_submissions.clear();
}
