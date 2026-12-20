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

	driver->_drain_retire_list(driver->device_lost);
	driver->_prune_completed_submissions(p_ctx);
	memdelete(p_ctx);
}

void RenderingDeviceDriverWebGPU::_destroy_and_release(RetiredResource::Kind p_kind, void *p_handle) {
	if (!p_handle) {
		return;
	}
	switch (p_kind) {
		case RetiredResource::KIND_BUFFER: {
			WGPUBuffer buf = static_cast<WGPUBuffer>(p_handle);
			wgpuBufferDestroy(buf);
			wgpuBufferRelease(buf);
		} break;
		case RetiredResource::KIND_TEXTURE: {
			WGPUTexture tex = static_cast<WGPUTexture>(p_handle);
			wgpuTextureDestroy(tex);
			wgpuTextureRelease(tex);
		} break;
		case RetiredResource::KIND_TEXTURE_VIEW: {
			WGPUTextureView view = static_cast<WGPUTextureView>(p_handle);
			wgpuTextureViewRelease(view);
		} break;
		case RetiredResource::KIND_SAMPLER: {
			WGPUSampler samp = static_cast<WGPUSampler>(p_handle);
			wgpuSamplerRelease(samp);
		} break;
	}
}

void RenderingDeviceDriverWebGPU::_retire_resource(RetiredResource::Kind p_kind, void *p_handle, uint64_t p_last_use_generation) {
	if (!p_handle) {
		return;
	}
	if (device_lost || completed_generation >= p_last_use_generation) {
		_destroy_and_release(p_kind, p_handle);
		return;
	}
	RetiredResource retired;
	retired.generation = p_last_use_generation;
	retired.kind = p_kind;
	retired.handle = p_handle;
	retire_list.push_back(retired);
}

void RenderingDeviceDriverWebGPU::_drain_retire_list(bool p_force) {
	uint32_t write_idx = 0;
	for (uint32_t i = 0; i < retire_list.size(); i++) {
		const RetiredResource &entry = retire_list[i];
		if (p_force || device_lost || completed_generation >= entry.generation) {
			_destroy_and_release(entry.kind, entry.handle);
			continue;
		}
		if (write_idx != i) {
			retire_list[write_idx] = entry;
		}
		write_idx++;
	}
	retire_list.resize(write_idx);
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
	ERR_FAIL_COND_V_MSG(p_device_index != 0, ERR_INVALID_PARAMETER, "WebGPU: only device index 0 is supported.");
	ERR_FAIL_NULL_V_MSG(context_driver, ERR_UNCONFIGURED, "WebGPU: context driver is null.");

	instance = context_driver->wgpu_instance();
	device = context_driver->wgpu_device();
	WGPUQueue queue = context_driver->wgpu_queue();
	ERR_FAIL_NULL_V_MSG(instance, ERR_UNCONFIGURED, "WebGPU: instance is not initialized.");
	ERR_FAIL_NULL_V_MSG(device, ERR_UNCONFIGURED, "WebGPU: device is not initialized.");
	ERR_FAIL_NULL_V_MSG(queue, ERR_UNCONFIGURED, "WebGPU: queue is not initialized.");

	frame_count = MAX(1U, p_frame_count);

	limits = WGPU_LIMITS_INIT;
	WGPUStatus status = wgpuDeviceGetLimits(device, &limits);
	ERR_FAIL_COND_V_MSG(status != WGPUStatus_Success, FAILED, "WebGPU: failed to query device limits.");

	features.shader_f16 = wgpuDeviceHasFeature(device, WGPUFeatureName_ShaderF16) != 0;
	features.float32_filterable = wgpuDeviceHasFeature(device, WGPUFeatureName_Float32Filterable) != 0;
	features.float32_blendable = wgpuDeviceHasFeature(device, WGPUFeatureName_Float32Blendable) != 0;
	features.rg11b10ufloat_renderable = wgpuDeviceHasFeature(device, WGPUFeatureName_RG11B10UfloatRenderable) != 0;
	features.bgra8unorm_storage = wgpuDeviceHasFeature(device, WGPUFeatureName_BGRA8UnormStorage) != 0;
	features.depth32float_stencil8 = wgpuDeviceHasFeature(device, WGPUFeatureName_Depth32FloatStencil8) != 0;
	features.texture_compression_bc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionBC) != 0;
	features.texture_compression_etc2 = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionETC2) != 0;
	features.texture_compression_astc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionASTC) != 0;
	features.timestamp_query = wgpuDeviceHasFeature(device, WGPUFeatureName_TimestampQuery) != 0;
	features.indirect_first_instance = wgpuDeviceHasFeature(device, WGPUFeatureName_IndirectFirstInstance) != 0;
	features.depth_clip_control = wgpuDeviceHasFeature(device, WGPUFeatureName_DepthClipControl) != 0;
	features.subgroups = wgpuDeviceHasFeature(device, WGPUFeatureName_Subgroups) != 0;

	// DeviceFamily does not have a DEVICE_WEBGPU enumerator; leave DEVICE_UNKNOWN.
	capabilities.device_family = DEVICE_UNKNOWN;
	capabilities.version_major = 1;
	capabilities.version_minor = 0;

	// Multiview, FSR and FDM are unsupported in WebGPU.
	multiview_capabilities = MultiviewCapabilities();
	fsr_capabilities = FragmentShadingRateCapabilities();
	fdm_capabilities = FragmentDensityMapCapabilities();

	return OK;
}

/*****************/
/**** BUFFERS ****/
/*****************/

RDD::BufferID RenderingDeviceDriverWebGPU::buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) {
	ERR_FAIL_NULL_V_MSG(device, BufferID(), "WebGPU: device is not initialized.");
	ERR_FAIL_COND_V_MSG(p_size == 0, BufferID(), "WebGPU: buffer size must be greater than zero.");

	const bool is_persistent = p_usage.has_flag(BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT);
	const bool is_cpu_visible = (p_allocation_type == MEMORY_ALLOCATION_TYPE_CPU) || is_persistent;
	const bool is_readback = (p_allocation_type == MEMORY_ALLOCATION_TYPE_CPU) && p_usage.has_flag(BUFFER_USAGE_TRANSFER_TO_BIT);

	uint64_t aligned_size = STEPIFY(p_size, 4ULL);
	uint32_t slice_count = 1;
	if (is_persistent) {
		slice_count = MAX(1U, frame_count);
		uint64_t min_align = 4ULL;
		if (limits.minUniformBufferOffsetAlignment > 0 && limits.minUniformBufferOffsetAlignment != WGPU_LIMIT_U32_UNDEFINED) {
			min_align = MAX(min_align, uint64_t(limits.minUniformBufferOffsetAlignment));
		}
		if (limits.minStorageBufferOffsetAlignment > 0 && limits.minStorageBufferOffsetAlignment != WGPU_LIMIT_U32_UNDEFINED) {
			min_align = MAX(min_align, uint64_t(limits.minStorageBufferOffsetAlignment));
		}
		aligned_size = STEPIFY(p_size, min_align);
	}

	const uint64_t total_size = aligned_size * slice_count;
	if (limits.maxBufferSize != WGPU_LIMIT_U64_UNDEFINED && total_size > limits.maxBufferSize) {
		ERR_FAIL_V_MSG(BufferID(), vformat("WebGPU: buffer allocation size %d exceeds maxBufferSize %d.", total_size, limits.maxBufferSize));
	}

	WGPUBufferUsage wgpu_usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
	if (p_usage.has_flag(BUFFER_USAGE_UNIFORM_BIT)) {
		wgpu_usage |= WGPUBufferUsage_Uniform;
	}
	if ((p_usage.has_flag(BUFFER_USAGE_STORAGE_BIT) || p_usage.has_flag(BUFFER_USAGE_TEXEL_BIT)) && !is_readback) {
		wgpu_usage |= WGPUBufferUsage_Storage;
	}
	if (p_usage.has_flag(BUFFER_USAGE_INDEX_BIT)) {
		wgpu_usage |= WGPUBufferUsage_Index;
	}
	if (p_usage.has_flag(BUFFER_USAGE_VERTEX_BIT)) {
		wgpu_usage |= WGPUBufferUsage_Vertex;
	}
	if (p_usage.has_flag(BUFFER_USAGE_INDIRECT_BIT)) {
		wgpu_usage |= WGPUBufferUsage_Indirect;
	}

	WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
	desc.usage = wgpu_usage;
	desc.size = total_size;
	desc.mappedAtCreation = false;

	WGPUBuffer gpu_buf = wgpuDeviceCreateBuffer(device, &desc);
	ERR_FAIL_NULL_V_MSG(gpu_buf, BufferID(), "WebGPU: failed to create GPU buffer.");

	uint8_t *cpu_mem = nullptr;
	if (is_cpu_visible) {
		cpu_mem = static_cast<uint8_t *>(memalloc(size_t(total_size)));
		if (!cpu_mem) {
			wgpuBufferDestroy(gpu_buf);
			wgpuBufferRelease(gpu_buf);
			ERR_FAIL_V_MSG(BufferID(), "WebGPU: failed to allocate CPU backing memory for buffer.");
		}
		memset(cpu_mem, 0, size_t(total_size));
	}

	Buffer *buf = memnew(Buffer);
	buf->gpu = gpu_buf;
	buf->size = p_size;
	buf->alloc_size = total_size;
	buf->usage = p_usage;
	buf->cpu = cpu_mem;
	buf->slice_count = slice_count;
	buf->slice = 0;
	buf->slice_stride = aligned_size;
	buf->texel_format = DATA_FORMAT_MAX;
	buf->last_use_generation = 0;

	total_memory_used += total_size;
	return BufferID(buf);
}

bool RenderingDeviceDriverWebGPU::buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) {
	ERR_FAIL_COND_V(!p_buffer, false);
	Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_buffer.id));
	buf->texel_format = p_format;
	return true;
}

void RenderingDeviceDriverWebGPU::buffer_free(BufferID p_buffer) {
	ERR_FAIL_COND(!p_buffer);
	Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_buffer.id));
	if (total_memory_used >= buf->alloc_size) {
		total_memory_used -= buf->alloc_size;
	} else {
		total_memory_used = 0;
	}
	if (buf->cpu) {
		memfree(buf->cpu);
		buf->cpu = nullptr;
	}
	_retire_resource(RetiredResource::KIND_BUFFER, buf->gpu, buf->last_use_generation);
	memdelete(buf);
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_allocation_size(BufferID p_buffer) {
	ERR_FAIL_COND_V(!p_buffer, 0);
	const Buffer *buf = reinterpret_cast<const Buffer *>(uintptr_t(p_buffer.id));
	return buf->alloc_size;
}

uint8_t *RenderingDeviceDriverWebGPU::buffer_map(BufferID p_buffer) {
	ERR_FAIL_COND_V(!p_buffer, nullptr);
	Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_buffer.id));
	ERR_FAIL_COND_V_MSG(buf->is_dynamic(), nullptr, "Buffer must NOT have BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT. Use buffer_persistent_map_advance() instead.");
	ERR_FAIL_NULL_V_MSG(buf->cpu, nullptr, "WebGPU: cannot map a non-CPU-visible buffer.");
	return buf->cpu;
}

void RenderingDeviceDriverWebGPU::buffer_unmap(BufferID p_buffer) {
	ERR_FAIL_COND(!p_buffer);
	// CPU-visible buffers stay backed in CPU memory; bytes are uploaded on submission.
}

uint8_t *RenderingDeviceDriverWebGPU::buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) {
	ERR_FAIL_COND_V(!p_buffer, nullptr);
	Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_buffer.id));
	ERR_FAIL_COND_V_MSG(!buf->is_dynamic(), nullptr, "Buffer must have BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT. Use buffer_map() instead.");
	ERR_FAIL_NULL_V_MSG(buf->cpu, nullptr, "WebGPU: persistent buffer has no CPU backing memory.");
#ifdef DEBUG_ENABLED
	ERR_FAIL_COND_V_MSG(buf->last_frame_mapped == p_frames_drawn, nullptr, "Buffers with BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT must only be mapped once per frame. Otherwise there could be race conditions with the GPU. Amalgamate all data uploading into one map(), use an extra buffer, or remove the bit.");
	buf->last_frame_mapped = p_frames_drawn;
#endif
	// Each recorded command must capture the slice index it used at record time
	// (README section 4), never read buf->slice at replay time.
	buf->slice = (buf->slice + 1U) % buf->slice_count;
	return buf->cpu + buf->slice * buf->slice_stride;
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_dynamic_offsets(Span<BufferID> p_buffers) {
	uint64_t mask = 0ULL;
	uint64_t shift = 0ULL;
	for (const BufferID &buf_id : p_buffers) {
		if (!buf_id) {
			continue;
		}
		const Buffer *buf = reinterpret_cast<const Buffer *>(uintptr_t(buf_id.id));
		if (!buf->is_dynamic()) {
			continue;
		}
		// Encodes 2 bits per dynamic buffer (frame_count <= 4). Recorded commands
		// capture this mask at record time so replay uses the exact slice written.
		mask |= uint64_t(buf->slice & 0x3U) << shift;
		shift += 2ULL;
	}
	return mask;
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_device_address(BufferID p_buffer) {
	return 0;
}

/*****************/
/**** TEXTURE ****/
/*****************/

static const WGPUTextureFormat RD_TO_WGPU_TEXTURE_FORMAT[RDD::DATA_FORMAT_MAX] = {
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R4G4_UNORM_PACK8
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R4G4B4A4_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B4G4R4A4_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R5G6B5_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B5G6R5_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R5G5B5A1_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B5G5R5A1_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A1R5G5B5_UNORM_PACK16
	WGPUTextureFormat_R8Unorm, // DATA_FORMAT_R8_UNORM
	WGPUTextureFormat_R8Snorm, // DATA_FORMAT_R8_SNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8_SSCALED
	WGPUTextureFormat_R8Uint, // DATA_FORMAT_R8_UINT
	WGPUTextureFormat_R8Sint, // DATA_FORMAT_R8_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8_SRGB
	WGPUTextureFormat_RG8Unorm, // DATA_FORMAT_R8G8_UNORM
	WGPUTextureFormat_RG8Snorm, // DATA_FORMAT_R8G8_SNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8_SSCALED
	WGPUTextureFormat_RG8Uint, // DATA_FORMAT_R8G8_UINT
	WGPUTextureFormat_RG8Sint, // DATA_FORMAT_R8G8_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8_SRGB
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8_SNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8_SSCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8_SRGB
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8_SNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8_SSCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8_SRGB
	WGPUTextureFormat_RGBA8Unorm, // DATA_FORMAT_R8G8B8A8_UNORM
	WGPUTextureFormat_RGBA8Snorm, // DATA_FORMAT_R8G8B8A8_SNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8A8_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R8G8B8A8_SSCALED
	WGPUTextureFormat_RGBA8Uint, // DATA_FORMAT_R8G8B8A8_UINT
	WGPUTextureFormat_RGBA8Sint, // DATA_FORMAT_R8G8B8A8_SINT
	WGPUTextureFormat_RGBA8UnormSrgb, // DATA_FORMAT_R8G8B8A8_SRGB
	WGPUTextureFormat_BGRA8Unorm, // DATA_FORMAT_B8G8R8A8_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8A8_SNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8A8_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8A8_SSCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8A8_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8A8_SINT
	WGPUTextureFormat_BGRA8UnormSrgb, // DATA_FORMAT_B8G8R8A8_SRGB
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A8B8G8R8_UNORM_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A8B8G8R8_SNORM_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A8B8G8R8_USCALED_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A8B8G8R8_SSCALED_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A8B8G8R8_UINT_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A8B8G8R8_SINT_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A8B8G8R8_SRGB_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2R10G10B10_UNORM_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2R10G10B10_SNORM_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2R10G10B10_USCALED_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2R10G10B10_SSCALED_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2R10G10B10_UINT_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2R10G10B10_SINT_PACK32
	WGPUTextureFormat_RGB10A2Unorm, // DATA_FORMAT_A2B10G10R10_UNORM_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2B10G10R10_SNORM_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2B10G10R10_USCALED_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2B10G10R10_SSCALED_PACK32
	WGPUTextureFormat_RGB10A2Uint, // DATA_FORMAT_A2B10G10R10_UINT_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_A2B10G10R10_SINT_PACK32
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16_UNORM (not in emdawnwebgpu WGPUTextureFormat)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16_SNORM (not in emdawnwebgpu WGPUTextureFormat)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16_SSCALED
	WGPUTextureFormat_R16Uint, // DATA_FORMAT_R16_UINT
	WGPUTextureFormat_R16Sint, // DATA_FORMAT_R16_SINT
	WGPUTextureFormat_R16Float, // DATA_FORMAT_R16_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16_UNORM (not in emdawnwebgpu WGPUTextureFormat)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16_SNORM (not in emdawnwebgpu WGPUTextureFormat)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16_SSCALED
	WGPUTextureFormat_RG16Uint, // DATA_FORMAT_R16G16_UINT
	WGPUTextureFormat_RG16Sint, // DATA_FORMAT_R16G16_SINT
	WGPUTextureFormat_RG16Float, // DATA_FORMAT_R16G16_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16_SNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16_SSCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16A16_UNORM (not in emdawnwebgpu WGPUTextureFormat)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16A16_SNORM (not in emdawnwebgpu WGPUTextureFormat)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16A16_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16G16B16A16_SSCALED
	WGPUTextureFormat_RGBA16Uint, // DATA_FORMAT_R16G16B16A16_UINT
	WGPUTextureFormat_RGBA16Sint, // DATA_FORMAT_R16G16B16A16_SINT
	WGPUTextureFormat_RGBA16Float, // DATA_FORMAT_R16G16B16A16_SFLOAT
	WGPUTextureFormat_R32Uint, // DATA_FORMAT_R32_UINT
	WGPUTextureFormat_R32Sint, // DATA_FORMAT_R32_SINT
	WGPUTextureFormat_R32Float, // DATA_FORMAT_R32_SFLOAT
	WGPUTextureFormat_RG32Uint, // DATA_FORMAT_R32G32_UINT
	WGPUTextureFormat_RG32Sint, // DATA_FORMAT_R32G32_SINT
	WGPUTextureFormat_RG32Float, // DATA_FORMAT_R32G32_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R32G32B32_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R32G32B32_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R32G32B32_SFLOAT
	WGPUTextureFormat_RGBA32Uint, // DATA_FORMAT_R32G32B32A32_UINT
	WGPUTextureFormat_RGBA32Sint, // DATA_FORMAT_R32G32B32A32_SINT
	WGPUTextureFormat_RGBA32Float, // DATA_FORMAT_R32G32B32A32_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64B64_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64B64_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64B64_SFLOAT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64B64A64_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64B64A64_SINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R64G64B64A64_SFLOAT
	WGPUTextureFormat_RG11B10Ufloat, // DATA_FORMAT_B10G11R11_UFLOAT_PACK32
	WGPUTextureFormat_RGB9E5Ufloat, // DATA_FORMAT_E5B9G9R9_UFLOAT_PACK32
	WGPUTextureFormat_Depth16Unorm, // DATA_FORMAT_D16_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_X8_D24_UNORM_PACK32
	WGPUTextureFormat_Depth32Float, // DATA_FORMAT_D32_SFLOAT
	WGPUTextureFormat_Stencil8, // DATA_FORMAT_S8_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_D16_UNORM_S8_UINT
	WGPUTextureFormat_Undefined, // DATA_FORMAT_D24_UNORM_S8_UINT (Depth24PlusStencil8 is not D24; Godot falls back to D32S8)
	WGPUTextureFormat_Depth32FloatStencil8, // DATA_FORMAT_D32_SFLOAT_S8_UINT
	WGPUTextureFormat_BC1RGBAUnorm, // DATA_FORMAT_BC1_RGB_UNORM_BLOCK
	WGPUTextureFormat_BC1RGBAUnormSrgb, // DATA_FORMAT_BC1_RGB_SRGB_BLOCK
	WGPUTextureFormat_BC1RGBAUnorm, // DATA_FORMAT_BC1_RGBA_UNORM_BLOCK
	WGPUTextureFormat_BC1RGBAUnormSrgb, // DATA_FORMAT_BC1_RGBA_SRGB_BLOCK
	WGPUTextureFormat_BC2RGBAUnorm, // DATA_FORMAT_BC2_UNORM_BLOCK
	WGPUTextureFormat_BC2RGBAUnormSrgb, // DATA_FORMAT_BC2_SRGB_BLOCK
	WGPUTextureFormat_BC3RGBAUnorm, // DATA_FORMAT_BC3_UNORM_BLOCK
	WGPUTextureFormat_BC3RGBAUnormSrgb, // DATA_FORMAT_BC3_SRGB_BLOCK
	WGPUTextureFormat_BC4RUnorm, // DATA_FORMAT_BC4_UNORM_BLOCK
	WGPUTextureFormat_BC4RSnorm, // DATA_FORMAT_BC4_SNORM_BLOCK
	WGPUTextureFormat_BC5RGUnorm, // DATA_FORMAT_BC5_UNORM_BLOCK
	WGPUTextureFormat_BC5RGSnorm, // DATA_FORMAT_BC5_SNORM_BLOCK
	WGPUTextureFormat_BC6HRGBUfloat, // DATA_FORMAT_BC6H_UFLOAT_BLOCK
	WGPUTextureFormat_BC6HRGBFloat, // DATA_FORMAT_BC6H_SFLOAT_BLOCK
	WGPUTextureFormat_BC7RGBAUnorm, // DATA_FORMAT_BC7_UNORM_BLOCK
	WGPUTextureFormat_BC7RGBAUnormSrgb, // DATA_FORMAT_BC7_SRGB_BLOCK
	WGPUTextureFormat_ETC2RGB8Unorm, // DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK
	WGPUTextureFormat_ETC2RGB8UnormSrgb, // DATA_FORMAT_ETC2_R8G8B8_SRGB_BLOCK
	WGPUTextureFormat_ETC2RGB8A1Unorm, // DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK
	WGPUTextureFormat_ETC2RGB8A1UnormSrgb, // DATA_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK
	WGPUTextureFormat_ETC2RGBA8Unorm, // DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK
	WGPUTextureFormat_ETC2RGBA8UnormSrgb, // DATA_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK
	WGPUTextureFormat_EACR11Unorm, // DATA_FORMAT_EAC_R11_UNORM_BLOCK
	WGPUTextureFormat_EACR11Snorm, // DATA_FORMAT_EAC_R11_SNORM_BLOCK
	WGPUTextureFormat_EACRG11Unorm, // DATA_FORMAT_EAC_R11G11_UNORM_BLOCK
	WGPUTextureFormat_EACRG11Snorm, // DATA_FORMAT_EAC_R11G11_SNORM_BLOCK
	WGPUTextureFormat_ASTC4x4Unorm, // DATA_FORMAT_ASTC_4x4_UNORM_BLOCK
	WGPUTextureFormat_ASTC4x4UnormSrgb, // DATA_FORMAT_ASTC_4x4_SRGB_BLOCK
	WGPUTextureFormat_ASTC5x4Unorm, // DATA_FORMAT_ASTC_5x4_UNORM_BLOCK
	WGPUTextureFormat_ASTC5x4UnormSrgb, // DATA_FORMAT_ASTC_5x4_SRGB_BLOCK
	WGPUTextureFormat_ASTC5x5Unorm, // DATA_FORMAT_ASTC_5x5_UNORM_BLOCK
	WGPUTextureFormat_ASTC5x5UnormSrgb, // DATA_FORMAT_ASTC_5x5_SRGB_BLOCK
	WGPUTextureFormat_ASTC6x5Unorm, // DATA_FORMAT_ASTC_6x5_UNORM_BLOCK
	WGPUTextureFormat_ASTC6x5UnormSrgb, // DATA_FORMAT_ASTC_6x5_SRGB_BLOCK
	WGPUTextureFormat_ASTC6x6Unorm, // DATA_FORMAT_ASTC_6x6_UNORM_BLOCK
	WGPUTextureFormat_ASTC6x6UnormSrgb, // DATA_FORMAT_ASTC_6x6_SRGB_BLOCK
	WGPUTextureFormat_ASTC8x5Unorm, // DATA_FORMAT_ASTC_8x5_UNORM_BLOCK
	WGPUTextureFormat_ASTC8x5UnormSrgb, // DATA_FORMAT_ASTC_8x5_SRGB_BLOCK
	WGPUTextureFormat_ASTC8x6Unorm, // DATA_FORMAT_ASTC_8x6_UNORM_BLOCK
	WGPUTextureFormat_ASTC8x6UnormSrgb, // DATA_FORMAT_ASTC_8x6_SRGB_BLOCK
	WGPUTextureFormat_ASTC8x8Unorm, // DATA_FORMAT_ASTC_8x8_UNORM_BLOCK
	WGPUTextureFormat_ASTC8x8UnormSrgb, // DATA_FORMAT_ASTC_8x8_SRGB_BLOCK
	WGPUTextureFormat_ASTC10x5Unorm, // DATA_FORMAT_ASTC_10x5_UNORM_BLOCK
	WGPUTextureFormat_ASTC10x5UnormSrgb, // DATA_FORMAT_ASTC_10x5_SRGB_BLOCK
	WGPUTextureFormat_ASTC10x6Unorm, // DATA_FORMAT_ASTC_10x6_UNORM_BLOCK
	WGPUTextureFormat_ASTC10x6UnormSrgb, // DATA_FORMAT_ASTC_10x6_SRGB_BLOCK
	WGPUTextureFormat_ASTC10x8Unorm, // DATA_FORMAT_ASTC_10x8_UNORM_BLOCK
	WGPUTextureFormat_ASTC10x8UnormSrgb, // DATA_FORMAT_ASTC_10x8_SRGB_BLOCK
	WGPUTextureFormat_ASTC10x10Unorm, // DATA_FORMAT_ASTC_10x10_UNORM_BLOCK
	WGPUTextureFormat_ASTC10x10UnormSrgb, // DATA_FORMAT_ASTC_10x10_SRGB_BLOCK
	WGPUTextureFormat_ASTC12x10Unorm, // DATA_FORMAT_ASTC_12x10_UNORM_BLOCK
	WGPUTextureFormat_ASTC12x10UnormSrgb, // DATA_FORMAT_ASTC_12x10_SRGB_BLOCK
	WGPUTextureFormat_ASTC12x12Unorm, // DATA_FORMAT_ASTC_12x12_UNORM_BLOCK
	WGPUTextureFormat_ASTC12x12UnormSrgb, // DATA_FORMAT_ASTC_12x12_SRGB_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G8B8G8R8_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B8G8R8G8_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G8_B8_R8_3PLANE_420_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G8_B8R8_2PLANE_420_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G8_B8_R8_3PLANE_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G8_B8R8_2PLANE_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G8_B8_R8_3PLANE_444_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R10X6_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R10X6G10X6_UNORM_2PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R10X6G10X6B10X6A10X6_UNORM_4PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G10X6B10X6G10X6R10X6_422_UNORM_4PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B10X6G10X6R10X6G10X6_422_UNORM_4PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G10X6_B10X6_R10X6_3PLANE_420_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G10X6_B10X6_R10X6_3PLANE_422_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G10X6_B10X6R10X6_2PLANE_422_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G10X6_B10X6_R10X6_3PLANE_444_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R12X4_UNORM_PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R12X4G12X4_UNORM_2PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R12X4G12X4B12X4A12X4_UNORM_4PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G12X4B12X4G12X4R12X4_422_UNORM_4PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B12X4G12X4R12X4G12X4_422_UNORM_4PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G12X4_B12X4_R12X4_3PLANE_420_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G12X4_B12X4R12X4_2PLANE_420_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G12X4_B12X4_R12X4_3PLANE_422_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G12X4_B12X4R12X4_2PLANE_422_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G12X4_B12X4_R12X4_3PLANE_444_UNORM_3PACK16
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G16B16G16R16_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_B16G16R16G16_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G16_B16_R16_3PLANE_420_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G16_B16R16_2PLANE_420_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G16_B16_R16_3PLANE_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G16_B16R16_2PLANE_422_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_G16_B16_R16_3PLANE_444_UNORM
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_4x4_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_5x4_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_5x5_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_6x5_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_6x6_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_8x5_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_8x6_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_8x8_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_10x5_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_10x6_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_10x8_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_10x10_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_12x10_SFLOAT_BLOCK
	WGPUTextureFormat_Undefined, // DATA_FORMAT_ASTC_12x12_SFLOAT_BLOCK
};

WGPUTextureFormat RenderingDeviceDriverWebGPU::_format_to_wgpu(DataFormat p_format) const {
	if (p_format < 0 || p_format >= DATA_FORMAT_MAX) {
		return WGPUTextureFormat_Undefined;
	}
	WGPUTextureFormat fmt = RD_TO_WGPU_TEXTURE_FORMAT[p_format];
	if (fmt == WGPUTextureFormat_Undefined) {
		return WGPUTextureFormat_Undefined;
	}
	if (fmt == WGPUTextureFormat_Depth32FloatStencil8 && !features.depth32float_stencil8) {
		return WGPUTextureFormat_Undefined;
	}
	if (fmt >= WGPUTextureFormat_BC1RGBAUnorm && fmt <= WGPUTextureFormat_BC7RGBAUnormSrgb && !features.texture_compression_bc) {
		return WGPUTextureFormat_Undefined;
	}
	if (fmt >= WGPUTextureFormat_ETC2RGB8Unorm && fmt <= WGPUTextureFormat_EACRG11Snorm && !features.texture_compression_etc2) {
		return WGPUTextureFormat_Undefined;
	}
	if (fmt >= WGPUTextureFormat_ASTC4x4Unorm && fmt <= WGPUTextureFormat_ASTC12x12UnormSrgb && !features.texture_compression_astc) {
		return WGPUTextureFormat_Undefined;
	}
	return fmt;
}

bool RenderingDeviceDriverWebGPU::_is_format_supported(DataFormat p_format) const {
	return _format_to_wgpu(p_format) != WGPUTextureFormat_Undefined;
}

bool RenderingDeviceDriverWebGPU::_are_formats_view_compatible(WGPUTextureFormat p_a, WGPUTextureFormat p_b) {
	if (p_a == WGPUTextureFormat_Undefined || p_b == WGPUTextureFormat_Undefined) {
		return false;
	}
	if (p_a == p_b) {
		return true;
	}
	auto srgb_base = [](WGPUTextureFormat p_f) -> WGPUTextureFormat {
		switch (p_f) {
			case WGPUTextureFormat_RGBA8UnormSrgb:
				return WGPUTextureFormat_RGBA8Unorm;
			case WGPUTextureFormat_BGRA8UnormSrgb:
				return WGPUTextureFormat_BGRA8Unorm;
			case WGPUTextureFormat_BC1RGBAUnormSrgb:
				return WGPUTextureFormat_BC1RGBAUnorm;
			case WGPUTextureFormat_BC2RGBAUnormSrgb:
				return WGPUTextureFormat_BC2RGBAUnorm;
			case WGPUTextureFormat_BC3RGBAUnormSrgb:
				return WGPUTextureFormat_BC3RGBAUnorm;
			case WGPUTextureFormat_BC7RGBAUnormSrgb:
				return WGPUTextureFormat_BC7RGBAUnorm;
			case WGPUTextureFormat_ETC2RGB8UnormSrgb:
				return WGPUTextureFormat_ETC2RGB8Unorm;
			case WGPUTextureFormat_ETC2RGB8A1UnormSrgb:
				return WGPUTextureFormat_ETC2RGB8A1Unorm;
			case WGPUTextureFormat_ETC2RGBA8UnormSrgb:
				return WGPUTextureFormat_ETC2RGBA8Unorm;
			case WGPUTextureFormat_ASTC4x4UnormSrgb:
				return WGPUTextureFormat_ASTC4x4Unorm;
			case WGPUTextureFormat_ASTC5x4UnormSrgb:
				return WGPUTextureFormat_ASTC5x4Unorm;
			case WGPUTextureFormat_ASTC5x5UnormSrgb:
				return WGPUTextureFormat_ASTC5x5Unorm;
			case WGPUTextureFormat_ASTC6x5UnormSrgb:
				return WGPUTextureFormat_ASTC6x5Unorm;
			case WGPUTextureFormat_ASTC6x6UnormSrgb:
				return WGPUTextureFormat_ASTC6x6Unorm;
			case WGPUTextureFormat_ASTC8x5UnormSrgb:
				return WGPUTextureFormat_ASTC8x5Unorm;
			case WGPUTextureFormat_ASTC8x6UnormSrgb:
				return WGPUTextureFormat_ASTC8x6Unorm;
			case WGPUTextureFormat_ASTC8x8UnormSrgb:
				return WGPUTextureFormat_ASTC8x8Unorm;
			case WGPUTextureFormat_ASTC10x5UnormSrgb:
				return WGPUTextureFormat_ASTC10x5Unorm;
			case WGPUTextureFormat_ASTC10x6UnormSrgb:
				return WGPUTextureFormat_ASTC10x6Unorm;
			case WGPUTextureFormat_ASTC10x8UnormSrgb:
				return WGPUTextureFormat_ASTC10x8Unorm;
			case WGPUTextureFormat_ASTC10x10UnormSrgb:
				return WGPUTextureFormat_ASTC10x10Unorm;
			case WGPUTextureFormat_ASTC12x10UnormSrgb:
				return WGPUTextureFormat_ASTC12x10Unorm;
			case WGPUTextureFormat_ASTC12x12UnormSrgb:
				return WGPUTextureFormat_ASTC12x12Unorm;
			default:
				return p_f;
		}
	};
	return srgb_base(p_a) == srgb_base(p_b);
}

WGPUTextureAspect RenderingDeviceDriverWebGPU::_default_aspect_for_format(DataFormat p_format) {
	return WGPUTextureAspect_All;
}

bool RenderingDeviceDriverWebGPU::_resolve_swizzle(const TextureView &p_view, TextureSwizzle r_swizzle[4]) {
	r_swizzle[0] = (p_view.swizzle_r == TEXTURE_SWIZZLE_IDENTITY) ? TEXTURE_SWIZZLE_R : p_view.swizzle_r;
	r_swizzle[1] = (p_view.swizzle_g == TEXTURE_SWIZZLE_IDENTITY) ? TEXTURE_SWIZZLE_G : p_view.swizzle_g;
	r_swizzle[2] = (p_view.swizzle_b == TEXTURE_SWIZZLE_IDENTITY) ? TEXTURE_SWIZZLE_B : p_view.swizzle_b;
	r_swizzle[3] = (p_view.swizzle_a == TEXTURE_SWIZZLE_IDENTITY) ? TEXTURE_SWIZZLE_A : p_view.swizzle_a;
	return r_swizzle[0] != TEXTURE_SWIZZLE_R || r_swizzle[1] != TEXTURE_SWIZZLE_G || r_swizzle[2] != TEXTURE_SWIZZLE_B || r_swizzle[3] != TEXTURE_SWIZZLE_A;
}

uint64_t RenderingDeviceDriverWebGPU::_compute_texture_size(const TextureFormat &p_format) const {
	const uint32_t layers = (p_format.texture_type == TEXTURE_TYPE_3D) ? 1U : MAX(1U, p_format.array_layers);
	const uint32_t depth = (p_format.texture_type == TEXTURE_TYPE_3D) ? MAX(1U, p_format.depth) : 1U;
	const uint64_t mip_chain_size = get_image_format_required_size(p_format.format, p_format.width, p_format.height, depth, MAX(1U, p_format.mipmaps));
	const uint32_t sample_count = (p_format.samples == TEXTURE_SAMPLES_4) ? 4U : 1U;
	return mip_chain_size * layers * sample_count;
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create(const TextureFormat &p_format, const TextureView &p_view) {
	ERR_FAIL_NULL_V_MSG(device, TextureID(), "WebGPU: device is not initialized.");

	WGPUTextureFormat wgpu_format = _format_to_wgpu(p_format.format);
	ERR_FAIL_COND_V_MSG(wgpu_format == WGPUTextureFormat_Undefined, TextureID(), vformat("WebGPU: unsupported texture format %d.", int(p_format.format)));

	uint32_t sample_count = 1;
	switch (p_format.samples) {
		case TEXTURE_SAMPLES_1:
			sample_count = 1;
			break;
		case TEXTURE_SAMPLES_4:
			sample_count = 4;
			break;
		default:
			ERR_FAIL_V_MSG(TextureID(), vformat("WebGPU: unsupported sample count %d (only 1 and 4 are supported).", int(TEXTURE_SAMPLES_COUNT[p_format.samples])));
	}

	WGPUTextureDimension dim = WGPUTextureDimension_2D;
	WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_2D;
	uint32_t depth_or_layers = 1;
	uint32_t view_layer_count = 1;
	uint32_t height = p_format.height;

	switch (p_format.texture_type) {
		case TEXTURE_TYPE_1D:
			dim = WGPUTextureDimension_1D;
			view_dim = WGPUTextureViewDimension_1D;
			height = 1;
			depth_or_layers = 1;
			view_layer_count = 1;
			break;
		case TEXTURE_TYPE_2D:
			dim = WGPUTextureDimension_2D;
			view_dim = WGPUTextureViewDimension_2D;
			depth_or_layers = 1;
			view_layer_count = 1;
			break;
		case TEXTURE_TYPE_3D:
			dim = WGPUTextureDimension_3D;
			view_dim = WGPUTextureViewDimension_3D;
			depth_or_layers = MAX(1U, p_format.depth);
			view_layer_count = 1;
			break;
		case TEXTURE_TYPE_CUBE:
			ERR_FAIL_COND_V_MSG(p_format.array_layers != 6, TextureID(), "WebGPU: cube texture must have 6 array layers.");
			dim = WGPUTextureDimension_2D;
			view_dim = WGPUTextureViewDimension_Cube;
			depth_or_layers = 6;
			view_layer_count = 6;
			break;
		case TEXTURE_TYPE_1D_ARRAY:
			// WebGPU has no 1D array texture; represent as 2D array with height 1.
			dim = WGPUTextureDimension_2D;
			view_dim = WGPUTextureViewDimension_2DArray;
			height = 1;
			depth_or_layers = MAX(1U, p_format.array_layers);
			view_layer_count = depth_or_layers;
			break;
		case TEXTURE_TYPE_2D_ARRAY:
			dim = WGPUTextureDimension_2D;
			view_dim = WGPUTextureViewDimension_2DArray;
			depth_or_layers = MAX(1U, p_format.array_layers);
			view_layer_count = depth_or_layers;
			break;
		case TEXTURE_TYPE_CUBE_ARRAY:
			ERR_FAIL_COND_V_MSG(p_format.array_layers == 0 || (p_format.array_layers % 6) != 0, TextureID(), "WebGPU: cube array texture layer count must be a non-zero multiple of 6.");
			dim = WGPUTextureDimension_2D;
			view_dim = WGPUTextureViewDimension_CubeArray;
			depth_or_layers = p_format.array_layers;
			view_layer_count = depth_or_layers;
			break;
		default:
			ERR_FAIL_V_MSG(TextureID(), vformat("WebGPU: invalid texture type %d.", int(p_format.texture_type)));
	}

	WGPUTextureUsage wgpu_usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;
	if (p_format.usage_bits & (TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
		wgpu_usage |= WGPUTextureUsage_RenderAttachment;
	}
	if (p_format.usage_bits & TEXTURE_USAGE_STORAGE_BIT) {
		wgpu_usage |= WGPUTextureUsage_StorageBinding;
	}

	LocalVector<WGPUTextureFormat> view_formats;
	auto add_view_format = [&](WGPUTextureFormat p_vf) {
		if (p_vf == WGPUTextureFormat_Undefined || p_vf == wgpu_format || !_are_formats_view_compatible(wgpu_format, p_vf)) {
			return;
		}
		for (uint32_t i = 0; i < view_formats.size(); i++) {
			if (view_formats[i] == p_vf) {
				return;
			}
		}
		view_formats.push_back(p_vf);
	};

	for (int i = 0; i < p_format.shareable_formats.size(); i++) {
		add_view_format(_format_to_wgpu(p_format.shareable_formats[i]));
	}

	DataFormat view_rd_format = (p_view.format != DATA_FORMAT_MAX) ? p_view.format : p_format.format;
	WGPUTextureFormat view_wgpu_format = _format_to_wgpu(view_rd_format);
	ERR_FAIL_COND_V_MSG(view_wgpu_format == WGPUTextureFormat_Undefined || !_are_formats_view_compatible(wgpu_format, view_wgpu_format), TextureID(), vformat("WebGPU: texture view format %d is not compatible with base format %d.", int(view_rd_format), int(p_format.format)));
	add_view_format(view_wgpu_format);

	WGPUTextureDescriptor tex_desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
	tex_desc.usage = wgpu_usage;
	tex_desc.dimension = dim;
	tex_desc.size.width = p_format.width;
	tex_desc.size.height = height;
	tex_desc.size.depthOrArrayLayers = depth_or_layers;
	tex_desc.format = wgpu_format;
	tex_desc.mipLevelCount = MAX(1U, p_format.mipmaps);
	tex_desc.sampleCount = sample_count;
	tex_desc.viewFormatCount = view_formats.size();
	tex_desc.viewFormats = view_formats.is_empty() ? nullptr : view_formats.ptr();

	WGPUTexture wgpu_tex = wgpuDeviceCreateTexture(device, &tex_desc);
	ERR_FAIL_NULL_V_MSG(wgpu_tex, TextureID(), "WebGPU: failed to create texture.");

	WGPUTextureViewDescriptor view_desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	view_desc.format = view_wgpu_format;
	view_desc.dimension = view_dim;
	view_desc.baseMipLevel = 0;
	view_desc.mipLevelCount = tex_desc.mipLevelCount;
	view_desc.baseArrayLayer = 0;
	view_desc.arrayLayerCount = view_layer_count;
	view_desc.aspect = _default_aspect_for_format(view_rd_format);

	WGPUTextureView wgpu_view = wgpuTextureCreateView(wgpu_tex, &view_desc);
	if (!wgpu_view) {
		wgpuTextureDestroy(wgpu_tex);
		wgpuTextureRelease(wgpu_tex);
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: failed to create default texture view.");
	}

	const uint64_t alloc_size = _compute_texture_size(p_format);

	Texture *tex = memnew(Texture);
	tex->tex = wgpu_tex;
	tex->view = wgpu_view;
	tex->owner = nullptr;
	tex->format = p_format;
	tex->wgpu_format = wgpu_format;
	tex->view_format = view_rd_format;
	tex->view_dim = view_dim;
	tex->base_mip = 0;
	tex->mip_count = tex_desc.mipLevelCount;
	tex->base_layer = 0;
	tex->layer_count = view_layer_count;
	tex->needs_shader_swizzle = _resolve_swizzle(p_view, tex->swizzle);
	tex->view_formats = view_formats;
	tex->alloc_size = alloc_size;
	tex->last_use_generation = 0;

	total_memory_used += alloc_size;
	return TextureID(tex);
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) {
	ERR_FAIL_V_MSG(TextureID(), "WebGPU: texture_create_from_extension is not supported.");
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_shared(TextureID p_original_texture, const TextureView &p_view) {
	ERR_FAIL_COND_V(!p_original_texture, TextureID());
	Texture *orig = reinterpret_cast<Texture *>(uintptr_t(p_original_texture.id));
	Texture *owner = orig->owner ? orig->owner : orig;

	DataFormat view_rd_format = (p_view.format != DATA_FORMAT_MAX) ? p_view.format : owner->format.format;
	bool raw_reinterp = false;
	ERR_FAIL_COND_V_MSG(!texture_can_make_shared_with_format(TextureID(owner), view_rd_format, raw_reinterp), TextureID(), vformat("WebGPU: cannot create shared texture view with format %d.", int(view_rd_format)));
	WGPUTextureFormat view_wgpu_format = _format_to_wgpu(view_rd_format);

	WGPUTextureViewDescriptor view_desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	view_desc.format = view_wgpu_format;
	view_desc.dimension = owner->view_dim;
	view_desc.baseMipLevel = 0;
	view_desc.mipLevelCount = owner->mip_count;
	view_desc.baseArrayLayer = 0;
	view_desc.arrayLayerCount = owner->layer_count;
	view_desc.aspect = _default_aspect_for_format(view_rd_format);

	WGPUTextureView wgpu_view = wgpuTextureCreateView(owner->tex, &view_desc);
	ERR_FAIL_NULL_V_MSG(wgpu_view, TextureID(), "WebGPU: failed to create shared texture view.");

	Texture *shared = memnew(Texture);
	shared->tex = owner->tex;
	shared->view = wgpu_view;
	shared->owner = owner;
	shared->format = owner->format;
	shared->wgpu_format = view_wgpu_format;
	shared->view_format = view_rd_format;
	shared->view_dim = owner->view_dim;
	shared->base_mip = 0;
	shared->mip_count = owner->mip_count;
	shared->base_layer = 0;
	shared->layer_count = owner->layer_count;
	shared->needs_shader_swizzle = _resolve_swizzle(p_view, shared->swizzle);
	shared->alloc_size = 0;
	shared->last_use_generation = 0;

	return TextureID(shared);
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) {
	ERR_FAIL_COND_V(!p_original_texture, TextureID());
	Texture *orig = reinterpret_cast<Texture *>(uintptr_t(p_original_texture.id));
	Texture *owner = orig->owner ? orig->owner : orig;

	DataFormat view_rd_format = (p_view.format != DATA_FORMAT_MAX) ? p_view.format : owner->format.format;
	bool raw_reinterp = false;
	ERR_FAIL_COND_V_MSG(!texture_can_make_shared_with_format(TextureID(owner), view_rd_format, raw_reinterp), TextureID(), vformat("WebGPU: cannot create shared texture slice with format %d.", int(view_rd_format)));
	WGPUTextureFormat view_wgpu_format = _format_to_wgpu(view_rd_format);

	WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_Undefined;
	switch (p_slice_type) {
		case TEXTURE_SLICE_2D:
			view_dim = WGPUTextureViewDimension_2D;
			break;
		case TEXTURE_SLICE_CUBEMAP:
			view_dim = WGPUTextureViewDimension_Cube;
			break;
		case TEXTURE_SLICE_3D:
			view_dim = WGPUTextureViewDimension_3D;
			break;
		case TEXTURE_SLICE_2D_ARRAY:
			view_dim = WGPUTextureViewDimension_2DArray;
			break;
		default:
			ERR_FAIL_V_MSG(TextureID(), vformat("WebGPU: invalid texture slice type %d.", int(p_slice_type)));
	}

	ERR_FAIL_COND_V_MSG(p_mipmaps == 0 || p_mipmap + p_mipmaps > owner->mip_count, TextureID(), "WebGPU: texture slice mip range out of bounds.");
	const uint32_t base_layer = (view_dim == WGPUTextureViewDimension_3D) ? 0U : p_layer;
	const uint32_t layer_count = (view_dim == WGPUTextureViewDimension_3D) ? 1U : p_layers;
	if (view_dim != WGPUTextureViewDimension_3D) {
		ERR_FAIL_COND_V_MSG(layer_count == 0 || base_layer + layer_count > owner->layer_count, TextureID(), "WebGPU: texture slice layer range out of bounds.");
	}

	WGPUTextureViewDescriptor view_desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	view_desc.format = view_wgpu_format;
	view_desc.dimension = view_dim;
	view_desc.baseMipLevel = p_mipmap;
	view_desc.mipLevelCount = p_mipmaps;
	view_desc.baseArrayLayer = base_layer;
	view_desc.arrayLayerCount = layer_count;
	view_desc.aspect = _default_aspect_for_format(view_rd_format);

	WGPUTextureView wgpu_view = wgpuTextureCreateView(owner->tex, &view_desc);
	ERR_FAIL_NULL_V_MSG(wgpu_view, TextureID(), "WebGPU: failed to create shared texture slice view.");

	Texture *shared = memnew(Texture);
	shared->tex = owner->tex;
	shared->view = wgpu_view;
	shared->owner = owner;
	shared->format = owner->format;
	shared->wgpu_format = view_wgpu_format;
	shared->view_format = view_rd_format;
	shared->view_dim = view_dim;
	shared->base_mip = p_mipmap;
	shared->mip_count = p_mipmaps;
	shared->base_layer = base_layer;
	shared->layer_count = layer_count;
	shared->needs_shader_swizzle = _resolve_swizzle(p_view, shared->swizzle);
	shared->alloc_size = 0;
	shared->last_use_generation = 0;

	return TextureID(shared);
}

void RenderingDeviceDriverWebGPU::texture_free(TextureID p_texture) {
	ERR_FAIL_COND(!p_texture);
	Texture *tex = reinterpret_cast<Texture *>(uintptr_t(p_texture.id));
	_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, tex->view, tex->last_use_generation);
	if (tex->owner == nullptr) {
		if (total_memory_used >= tex->alloc_size) {
			total_memory_used -= tex->alloc_size;
		} else {
			total_memory_used = 0;
		}
		_retire_resource(RetiredResource::KIND_TEXTURE, tex->tex, tex->last_use_generation);
	}
	memdelete(tex);
}

uint64_t RenderingDeviceDriverWebGPU::texture_get_allocation_size(TextureID p_texture) {
	ERR_FAIL_COND_V(!p_texture, 0);
	const Texture *tex = reinterpret_cast<const Texture *>(uintptr_t(p_texture.id));
	return tex->alloc_size;
}

void RenderingDeviceDriverWebGPU::texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) {
	ERR_FAIL_COND(!p_texture);
	ERR_FAIL_NULL(r_layout);
	const Texture *tex = reinterpret_cast<const Texture *>(uintptr_t(p_texture.id));

	const uint32_t w = MAX(1U, tex->format.width >> p_subresource.mipmap);
	const uint32_t h = MAX(1U, tex->format.height >> p_subresource.mipmap);
	const uint32_t d = (tex->format.texture_type == TEXTURE_TYPE_3D) ? MAX(1U, tex->format.depth >> p_subresource.mipmap) : 1U;

	uint32_t bw = 1;
	uint32_t bh = 1;
	get_compressed_image_format_block_dimensions(tex->format.format, bw, bh);
	const uint32_t blocks_w = (w + bw - 1) / bw;
	const uint32_t blocks_h = (h + bh - 1) / bh;

	uint64_t unaligned_row_pitch = 0;
	const uint32_t block_byte_size = get_compressed_image_format_block_byte_size(tex->format.format);
	if (bw > 1 || bh > 1) {
		unaligned_row_pitch = uint64_t(blocks_w) * block_byte_size;
	} else if (p_subresource.aspect == TEXTURE_ASPECT_STENCIL) {
		unaligned_row_pitch = uint64_t(w);
	} else if (p_subresource.aspect == TEXTURE_ASPECT_DEPTH && tex->format.format == DATA_FORMAT_D32_SFLOAT_S8_UINT) {
		unaligned_row_pitch = uint64_t(w) * 4ULL;
	} else {
		unaligned_row_pitch = uint64_t(w) * get_image_format_pixel_size(tex->format.format);
	}

	const uint64_t row_pitch = STEPIFY(unaligned_row_pitch, 256ULL);
	*r_layout = {};
	r_layout->row_pitch = row_pitch;
	r_layout->size = row_pitch * blocks_h * d;
}

Vector<uint8_t> RenderingDeviceDriverWebGPU::texture_get_data(TextureID p_texture, uint32_t p_layer) {
	ERR_FAIL_V_MSG(Vector<uint8_t>(), "WebGPU: texture_get_data is not implemented yet.");
}

BitField<RDD::TextureUsageBits> RenderingDeviceDriverWebGPU::texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) {
	WGPUTextureFormat fmt = _format_to_wgpu(p_format);
	if (fmt == WGPUTextureFormat_Undefined) {
		return 0;
	}

	BitField<TextureUsageBits> usage = {};
	usage.set_flag(TEXTURE_USAGE_SAMPLING_BIT);
	usage.set_flag(TEXTURE_USAGE_CAN_UPDATE_BIT);
	usage.set_flag(TEXTURE_USAGE_CAN_COPY_FROM_BIT);
	usage.set_flag(TEXTURE_USAGE_CAN_COPY_TO_BIT);
	usage.set_flag(TEXTURE_USAGE_CPU_READ_BIT);
	usage.set_flag(TEXTURE_USAGE_INPUT_ATTACHMENT_BIT);
	usage.set_flag(TEXTURE_USAGE_TRANSIENT_BIT);

	switch (fmt) {
		// Renderable color formats (WebGPU Texture Format Capabilities).
		case WGPUTextureFormat_R8Unorm:
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_R16Float:
		case WGPUTextureFormat_RG8Unorm:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_RG8Sint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_RG16Sint:
		case WGPUTextureFormat_RG16Float:
		case WGPUTextureFormat_RGBA8UnormSrgb:
		case WGPUTextureFormat_BGRA8UnormSrgb:
		case WGPUTextureFormat_RGB10A2Uint:
		case WGPUTextureFormat_RGB10A2Unorm:
			usage.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
			break;

		// Renderable + storage color formats.
		case WGPUTextureFormat_RGBA8Unorm:
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_RGBA16Float:
		case WGPUTextureFormat_R32Float:
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA32Float:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGBA32Sint:
			usage.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
			usage.set_flag(TEXTURE_USAGE_STORAGE_BIT);
			break;

		case WGPUTextureFormat_RGBA8Snorm:
			usage.set_flag(TEXTURE_USAGE_STORAGE_BIT);
			break;

		case WGPUTextureFormat_BGRA8Unorm:
			usage.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
			if (features.bgra8unorm_storage) {
				usage.set_flag(TEXTURE_USAGE_STORAGE_BIT);
			}
			break;

		case WGPUTextureFormat_RG11B10Ufloat:
			if (features.rg11b10ufloat_renderable) {
				usage.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
			}
			break;

		// Depth/stencil formats.
		case WGPUTextureFormat_Depth16Unorm:
		case WGPUTextureFormat_Depth32Float:
		case WGPUTextureFormat_Depth24Plus:
		case WGPUTextureFormat_Depth24PlusStencil8:
		case WGPUTextureFormat_Depth32FloatStencil8:
		case WGPUTextureFormat_Stencil8:
			usage.set_flag(TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
			break;

		default:
			break;
	}

	return usage;
}

bool RenderingDeviceDriverWebGPU::texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) {
	r_raw_reinterpretation = false;
	ERR_FAIL_COND_V(!p_texture, false);
	const Texture *tex = reinterpret_cast<const Texture *>(uintptr_t(p_texture.id));
	const Texture *owner = tex->owner ? tex->owner : tex;

	WGPUTextureFormat target = _format_to_wgpu(p_format);
	if (target == WGPUTextureFormat_Undefined) {
		return false;
	}
	if (target == owner->wgpu_format) {
		return true;
	}
	for (uint32_t i = 0; i < owner->view_formats.size(); i++) {
		if (owner->view_formats[i] == target) {
			return true;
		}
	}
	return false;
}

/*****************/
/**** SAMPLER ****/
/*****************/

static WGPUAddressMode _address_mode_to_wgpu(RDD::SamplerRepeatMode p_mode) {
	switch (p_mode) {
		case RDD::SAMPLER_REPEAT_MODE_REPEAT:
			return WGPUAddressMode_Repeat;
		case RDD::SAMPLER_REPEAT_MODE_MIRRORED_REPEAT:
			return WGPUAddressMode_MirrorRepeat;
		case RDD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE:
		case RDD::SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER:
		case RDD::SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE:
		default:
			return WGPUAddressMode_ClampToEdge;
	}
}

static WGPUCompareFunction _compare_op_to_wgpu(RDD::CompareOperator p_op) {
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
			return WGPUCompareFunction_Always;
		default:
			return WGPUCompareFunction_Undefined;
	}
}

RDD::SamplerID RenderingDeviceDriverWebGPU::sampler_create(const SamplerState &p_state) {
	ERR_FAIL_NULL_V_MSG(device, SamplerID(), "WebGPU: device is not initialized.");

	WGPUSamplerDescriptor desc = WGPU_SAMPLER_DESCRIPTOR_INIT;
	desc.addressModeU = _address_mode_to_wgpu(p_state.repeat_u);
	desc.addressModeV = _address_mode_to_wgpu(p_state.repeat_v);
	desc.addressModeW = _address_mode_to_wgpu(p_state.repeat_w);
	desc.magFilter = (p_state.mag_filter == SAMPLER_FILTER_LINEAR) ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
	desc.minFilter = (p_state.min_filter == SAMPLER_FILTER_LINEAR) ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
	desc.mipmapFilter = (p_state.mip_filter == SAMPLER_FILTER_LINEAR) ? WGPUMipmapFilterMode_Linear : WGPUMipmapFilterMode_Nearest;
	desc.lodMinClamp = MAX(0.0f, p_state.min_lod);
	desc.lodMaxClamp = MAX(desc.lodMinClamp, p_state.max_lod);
	if (p_state.enable_compare) {
		desc.compare = _compare_op_to_wgpu(p_state.compare_op);
	} else {
		desc.compare = WGPUCompareFunction_Undefined;
	}

	// WebGPU validation requires maxAnisotropy == 1 unless all three filters are linear.
	if (p_state.use_anisotropy &&
			desc.magFilter == WGPUFilterMode_Linear &&
			desc.minFilter == WGPUFilterMode_Linear &&
			desc.mipmapFilter == WGPUMipmapFilterMode_Linear) {
		desc.maxAnisotropy = uint16_t(CLAMP(int(p_state.anisotropy_max), 1, 16));
	} else {
		desc.maxAnisotropy = 1;
	}

	WGPUSampler wgpu_sampler = wgpuDeviceCreateSampler(device, &desc);
	ERR_FAIL_NULL_V_MSG(wgpu_sampler, SamplerID(), "WebGPU: failed to create sampler.");

	Sampler *samp = memnew(Sampler);
	samp->sampler = wgpu_sampler;
	samp->last_use_generation = 0;
	return SamplerID(samp);
}

void RenderingDeviceDriverWebGPU::sampler_free(SamplerID p_sampler) {
	ERR_FAIL_COND(!p_sampler);
	Sampler *samp = reinterpret_cast<Sampler *>(uintptr_t(p_sampler.id));
	_retire_resource(RetiredResource::KIND_SAMPLER, samp->sampler, samp->last_use_generation);
	memdelete(samp);
}

bool RenderingDeviceDriverWebGPU::sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) {
	WGPUTextureFormat fmt = _format_to_wgpu(p_format);
	if (fmt == WGPUTextureFormat_Undefined) {
		return false;
	}

	switch (fmt) {
		// Integer and stencil formats never filter.
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_RG8Sint:
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_RG16Sint:
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGBA32Sint:
		case WGPUTextureFormat_RGB10A2Uint:
		case WGPUTextureFormat_Stencil8:
			return false;

		// 32-bit float formats require float32-filterable for linear filtering.
		case WGPUTextureFormat_R32Float:
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RGBA32Float:
			return (p_filter == SAMPLER_FILTER_NEAREST) || features.float32_filterable;

		// Depth formats are not linearly filterable with regular samplers in WebGPU.
		case WGPUTextureFormat_Depth16Unorm:
		case WGPUTextureFormat_Depth24Plus:
		case WGPUTextureFormat_Depth24PlusStencil8:
		case WGPUTextureFormat_Depth32Float:
		case WGPUTextureFormat_Depth32FloatStencil8:
			return p_filter == SAMPLER_FILTER_NEAREST;

		default:
			return true;
	}
}

/**********************/
/**** VERTEX ARRAY ****/
/**********************/

static WGPUVertexFormat _vertex_format_to_wgpu(RDD::DataFormat p_format) {
	switch (p_format) {
		case RDD::DATA_FORMAT_R8_UINT:
			return WGPUVertexFormat_Uint8;
		case RDD::DATA_FORMAT_R8G8_UINT:
			return WGPUVertexFormat_Uint8x2;
		case RDD::DATA_FORMAT_R8G8B8A8_UINT:
			return WGPUVertexFormat_Uint8x4;
		case RDD::DATA_FORMAT_R8_SINT:
			return WGPUVertexFormat_Sint8;
		case RDD::DATA_FORMAT_R8G8_SINT:
			return WGPUVertexFormat_Sint8x2;
		case RDD::DATA_FORMAT_R8G8B8A8_SINT:
			return WGPUVertexFormat_Sint8x4;
		case RDD::DATA_FORMAT_R8_UNORM:
			return WGPUVertexFormat_Unorm8;
		case RDD::DATA_FORMAT_R8G8_UNORM:
			return WGPUVertexFormat_Unorm8x2;
		case RDD::DATA_FORMAT_R8G8B8A8_UNORM:
			return WGPUVertexFormat_Unorm8x4;
		case RDD::DATA_FORMAT_R8_SNORM:
			return WGPUVertexFormat_Snorm8;
		case RDD::DATA_FORMAT_R8G8_SNORM:
			return WGPUVertexFormat_Snorm8x2;
		case RDD::DATA_FORMAT_R8G8B8A8_SNORM:
			return WGPUVertexFormat_Snorm8x4;
		case RDD::DATA_FORMAT_B8G8R8A8_UNORM:
			return WGPUVertexFormat_Unorm8x4BGRA;
		case RDD::DATA_FORMAT_R16_UINT:
			return WGPUVertexFormat_Uint16;
		case RDD::DATA_FORMAT_R16G16_UINT:
			return WGPUVertexFormat_Uint16x2;
		case RDD::DATA_FORMAT_R16G16B16A16_UINT:
			return WGPUVertexFormat_Uint16x4;
		case RDD::DATA_FORMAT_R16_SINT:
			return WGPUVertexFormat_Sint16;
		case RDD::DATA_FORMAT_R16G16_SINT:
			return WGPUVertexFormat_Sint16x2;
		case RDD::DATA_FORMAT_R16G16B16A16_SINT:
			return WGPUVertexFormat_Sint16x4;
		case RDD::DATA_FORMAT_R16_UNORM:
			return WGPUVertexFormat_Unorm16;
		case RDD::DATA_FORMAT_R16G16_UNORM:
			return WGPUVertexFormat_Unorm16x2;
		case RDD::DATA_FORMAT_R16G16B16A16_UNORM:
			return WGPUVertexFormat_Unorm16x4;
		case RDD::DATA_FORMAT_R16_SNORM:
			return WGPUVertexFormat_Snorm16;
		case RDD::DATA_FORMAT_R16G16_SNORM:
			return WGPUVertexFormat_Snorm16x2;
		case RDD::DATA_FORMAT_R16G16B16A16_SNORM:
			return WGPUVertexFormat_Snorm16x4;
		case RDD::DATA_FORMAT_R16_SFLOAT:
			return WGPUVertexFormat_Float16;
		case RDD::DATA_FORMAT_R16G16_SFLOAT:
			return WGPUVertexFormat_Float16x2;
		case RDD::DATA_FORMAT_R16G16B16A16_SFLOAT:
			return WGPUVertexFormat_Float16x4;
		case RDD::DATA_FORMAT_R32_SFLOAT:
			return WGPUVertexFormat_Float32;
		case RDD::DATA_FORMAT_R32G32_SFLOAT:
			return WGPUVertexFormat_Float32x2;
		case RDD::DATA_FORMAT_R32G32B32_SFLOAT:
			return WGPUVertexFormat_Float32x3;
		case RDD::DATA_FORMAT_R32G32B32A32_SFLOAT:
			return WGPUVertexFormat_Float32x4;
		case RDD::DATA_FORMAT_R32_UINT:
			return WGPUVertexFormat_Uint32;
		case RDD::DATA_FORMAT_R32G32_UINT:
			return WGPUVertexFormat_Uint32x2;
		case RDD::DATA_FORMAT_R32G32B32_UINT:
			return WGPUVertexFormat_Uint32x3;
		case RDD::DATA_FORMAT_R32G32B32A32_UINT:
			return WGPUVertexFormat_Uint32x4;
		case RDD::DATA_FORMAT_R32_SINT:
			return WGPUVertexFormat_Sint32;
		case RDD::DATA_FORMAT_R32G32_SINT:
			return WGPUVertexFormat_Sint32x2;
		case RDD::DATA_FORMAT_R32G32B32_SINT:
			return WGPUVertexFormat_Sint32x3;
		case RDD::DATA_FORMAT_R32G32B32A32_SINT:
			return WGPUVertexFormat_Sint32x4;
		case RDD::DATA_FORMAT_A2B10G10R10_UNORM_PACK32:
			return WGPUVertexFormat_Unorm10_10_10_2;
		default:
			return WGPUVertexFormat(0);
	}
}

RDD::VertexFormatID RenderingDeviceDriverWebGPU::vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) {
	VertexFormat *vf = memnew(VertexFormat);
	vf->bindings.reserve(p_vertex_bindings.size());

	for (const VertexAttributeBindingsMap::KV &kv : p_vertex_bindings) {
		VertexFormat::Binding b;
		b.binding = kv.key;
		b.stride = kv.value.stride;
		b.step_mode = (kv.value.frequency == VERTEX_FREQUENCY_INSTANCE) ? WGPUVertexStepMode_Instance : WGPUVertexStepMode_Vertex;
		vf->bindings.push_back(b);
	}

	for (uint32_t i = 0; i < p_vertex_attribs.size(); i++) {
		const VertexAttribute &attr = p_vertex_attribs[i];
		WGPUVertexFormat wgpu_fmt = _vertex_format_to_wgpu(attr.format);
		if (wgpu_fmt == WGPUVertexFormat(0)) {
			const char *fmt_name = (attr.format >= 0 && attr.format < DATA_FORMAT_MAX) ? FORMAT_NAMES[attr.format] : "unknown";
			memdelete(vf);
			ERR_FAIL_V_MSG(VertexFormatID(), vformat("WebGPU: unsupported vertex attribute format '%s' (%d).", fmt_name, int(attr.format)));
		}

		const uint32_t binding_idx = (attr.binding == UINT32_MAX) ? i : attr.binding;
		VertexFormat::Binding *target_binding = nullptr;
		for (uint32_t j = 0; j < vf->bindings.size(); j++) {
			if (vf->bindings[j].binding == binding_idx) {
				target_binding = &vf->bindings[j];
				break;
			}
		}
		if (!target_binding) {
			VertexFormat::Binding b;
			b.binding = binding_idx;
			b.stride = attr.stride;
			b.step_mode = (attr.frequency == VERTEX_FREQUENCY_INSTANCE) ? WGPUVertexStepMode_Instance : WGPUVertexStepMode_Vertex;
			vf->bindings.push_back(b);
			target_binding = &vf->bindings[vf->bindings.size() - 1];
		}

		WGPUVertexAttribute wgpu_attr = WGPU_VERTEX_ATTRIBUTE_INIT;
		wgpu_attr.format = wgpu_fmt;
		wgpu_attr.offset = attr.offset;
		wgpu_attr.shaderLocation = attr.location;
		target_binding->attributes.push_back(wgpu_attr);
	}

	return VertexFormatID(vf);
}

void RenderingDeviceDriverWebGPU::vertex_format_free(VertexFormatID p_vertex_format) {
	ERR_FAIL_COND(!p_vertex_format);
	VertexFormat *vf = reinterpret_cast<VertexFormat *>(uintptr_t(p_vertex_format.id));
	memdelete(vf);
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
	switch (p_type) {
		case DRIVER_RESOURCE_LOGICAL_DEVICE: {
			return (uint64_t)(uintptr_t)device;
		}
		case DRIVER_RESOURCE_TOPMOST_OBJECT: {
			return (uint64_t)(uintptr_t)instance;
		}
		case DRIVER_RESOURCE_COMMAND_QUEUE: {
			return (uint64_t)(uintptr_t)(context_driver ? context_driver->wgpu_queue() : nullptr);
		}
		case DRIVER_RESOURCE_BUFFER: {
			if (!p_driver_id.id) {
				return 0;
			}
			const Buffer *buf = reinterpret_cast<const Buffer *>(uintptr_t(p_driver_id.id));
			return (uint64_t)(uintptr_t)buf->gpu;
		}
		case DRIVER_RESOURCE_TEXTURE: {
			if (!p_driver_id.id) {
				return 0;
			}
			const Texture *tex = reinterpret_cast<const Texture *>(uintptr_t(p_driver_id.id));
			return (uint64_t)(uintptr_t)tex->tex;
		}
		case DRIVER_RESOURCE_TEXTURE_VIEW: {
			if (!p_driver_id.id) {
				return 0;
			}
			const Texture *tex = reinterpret_cast<const Texture *>(uintptr_t(p_driver_id.id));
			return (uint64_t)(uintptr_t)tex->view;
		}
		case DRIVER_RESOURCE_TEXTURE_DATA_FORMAT: {
			if (!p_driver_id.id) {
				return 0;
			}
			const Texture *tex = reinterpret_cast<const Texture *>(uintptr_t(p_driver_id.id));
			return uint64_t(tex->wgpu_format);
		}
		case DRIVER_RESOURCE_SAMPLER: {
			if (!p_driver_id.id) {
				return 0;
			}
			const Sampler *samp = reinterpret_cast<const Sampler *>(uintptr_t(p_driver_id.id));
			return (uint64_t)(uintptr_t)samp->sampler;
		}
		default: {
			return 0;
		}
	}
}

uint64_t RenderingDeviceDriverWebGPU::get_total_memory_used() {
	return total_memory_used;
}

uint64_t RenderingDeviceDriverWebGPU::get_lazily_memory_used() {
	return 0;
}

uint64_t RenderingDeviceDriverWebGPU::limit_get(Limit p_limit) {
	switch (p_limit) {
		case LIMIT_MAX_BOUND_UNIFORM_SETS:
			// Reserve the last bind group for push constants.
			return limits.maxBindGroups > 1 ? limits.maxBindGroups - 1 : 0;
		case LIMIT_MAX_FRAMEBUFFER_COLOR_ATTACHMENTS:
			return limits.maxColorAttachments;
		case LIMIT_MAX_TEXTURES_PER_UNIFORM_SET:
			return MIN(limits.maxBindingsPerBindGroup, limits.maxSampledTexturesPerShaderStage);
		case LIMIT_MAX_SAMPLERS_PER_UNIFORM_SET:
			return MIN(limits.maxBindingsPerBindGroup, limits.maxSamplersPerShaderStage);
		case LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET:
			return MIN(limits.maxBindingsPerBindGroup, limits.maxStorageBuffersPerShaderStage);
		case LIMIT_MAX_STORAGE_IMAGES_PER_UNIFORM_SET:
			return MIN(limits.maxBindingsPerBindGroup, limits.maxStorageTexturesPerShaderStage);
		case LIMIT_MAX_UNIFORM_BUFFERS_PER_UNIFORM_SET:
			return MIN(limits.maxBindingsPerBindGroup, limits.maxUniformBuffersPerShaderStage);
		case LIMIT_MAX_DRAW_INDEXED_INDEX:
			// No WebGPU counterpart; matches Metal (UINT32_MAX - 1, reserving primitive restart).
			return UINT32_MAX - 1;
		case LIMIT_MAX_FRAMEBUFFER_HEIGHT:
			return limits.maxTextureDimension2D;
		case LIMIT_MAX_FRAMEBUFFER_WIDTH:
			return limits.maxTextureDimension2D;
		case LIMIT_MAX_TEXTURE_ARRAY_LAYERS:
			return limits.maxTextureArrayLayers;
		case LIMIT_MAX_TEXTURE_SIZE_1D:
			return limits.maxTextureDimension1D;
		case LIMIT_MAX_TEXTURE_SIZE_2D:
			return limits.maxTextureDimension2D;
		case LIMIT_MAX_TEXTURE_SIZE_3D:
			return limits.maxTextureDimension3D;
		case LIMIT_MAX_TEXTURE_SIZE_CUBE:
			return limits.maxTextureDimension2D;
		case LIMIT_MAX_TEXTURES_PER_SHADER_STAGE:
			return limits.maxSampledTexturesPerShaderStage;
		case LIMIT_MAX_SAMPLERS_PER_SHADER_STAGE:
			return limits.maxSamplersPerShaderStage;
		case LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE:
			return limits.maxStorageBuffersPerShaderStage;
		case LIMIT_MAX_STORAGE_IMAGES_PER_SHADER_STAGE:
			return limits.maxStorageTexturesPerShaderStage;
		case LIMIT_MAX_UNIFORM_BUFFERS_PER_SHADER_STAGE:
			return limits.maxUniformBuffersPerShaderStage;
		case LIMIT_MAX_PUSH_CONSTANT_SIZE:
			// Push constants are emulated in a uniform buffer; matches Metal returning max buffer size.
			return limits.maxUniformBufferBindingSize;
		case LIMIT_MAX_UNIFORM_BUFFER_SIZE:
			return limits.maxUniformBufferBindingSize;
		case LIMIT_MAX_VERTEX_INPUT_ATTRIBUTE_OFFSET:
			// No separate WebGPU attribute offset limit; matches Metal using max vertex layout stride.
			return limits.maxVertexBufferArrayStride;
		case LIMIT_MAX_VERTEX_INPUT_ATTRIBUTES:
			return limits.maxVertexAttributes;
		case LIMIT_MAX_VERTEX_INPUT_BINDINGS:
			return limits.maxVertexBuffers;
		case LIMIT_MAX_VERTEX_INPUT_BINDING_STRIDE:
			return limits.maxVertexBufferArrayStride;
		case LIMIT_MIN_UNIFORM_BUFFER_OFFSET_ALIGNMENT:
			return limits.minUniformBufferOffsetAlignment;
		case LIMIT_MAX_COMPUTE_SHARED_MEMORY_SIZE:
			return limits.maxComputeWorkgroupStorageSize;
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X:
			return limits.maxComputeWorkgroupsPerDimension;
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Y:
			return limits.maxComputeWorkgroupsPerDimension;
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Z:
			return limits.maxComputeWorkgroupsPerDimension;
		case LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS:
			return limits.maxComputeInvocationsPerWorkgroup;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_X:
			return limits.maxComputeWorkgroupSizeX;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_Y:
			return limits.maxComputeWorkgroupSizeY;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_Z:
			return limits.maxComputeWorkgroupSizeZ;
		case LIMIT_MAX_VIEWPORT_DIMENSIONS_X:
			return limits.maxTextureDimension2D;
		case LIMIT_MAX_VIEWPORT_DIMENSIONS_Y:
			return limits.maxTextureDimension2D;
		case LIMIT_SUBGROUP_SIZE:
			// Subgroups not exposed yet; matches Metal fallback without simdPermute.
			return 1;
		case LIMIT_SUBGROUP_MIN_SIZE:
			// Subgroups not exposed yet; matches Metal fallback without simdPermute.
			return 1;
		case LIMIT_SUBGROUP_MAX_SIZE:
			// Subgroups not exposed yet; matches Metal fallback without simdPermute.
			return 1;
		case LIMIT_SUBGROUP_IN_SHADERS:
			// Subgroups not exposed yet.
			return 0;
		case LIMIT_SUBGROUP_OPERATIONS:
			// Subgroups not exposed yet.
			return 0;
		case LIMIT_METALFX_TEMPORAL_SCALER_MIN_SCALE:
			// MetalFX is unsupported on WebGPU.
			return 0;
		case LIMIT_METALFX_TEMPORAL_SCALER_MAX_SCALE:
			// MetalFX is unsupported on WebGPU.
			return 0;
		case LIMIT_MAX_SHADER_VARYINGS:
			return limits.maxInterStageShaderVariables;
		default:
			return 0;
	}
}

uint64_t RenderingDeviceDriverWebGPU::api_trait_get(ApiTrait p_trait) {
	switch (p_trait) {
		case API_TRAIT_HONORS_PIPELINE_BARRIERS:
			return 0;
		case API_TRAIT_TEXTURE_TRANSFER_ALIGNMENT:
			return 256;
		case API_TRAIT_TEXTURE_DATA_ROW_PITCH_STEP:
			return 256;
		default:
			return RenderingDeviceDriver::api_trait_get(p_trait);
	}
}

bool RenderingDeviceDriverWebGPU::has_feature(Features p_feature) {
	switch (p_feature) {
		case SUPPORTS_HALF_FLOAT:
			return features.shader_f16;
		case SUPPORTS_FRAGMENT_SHADER_WITH_ONLY_SIDE_EFFECTS:
			return true;
		default:
			return false;
	}
}

const RDD::MultiviewCapabilities &RenderingDeviceDriverWebGPU::get_multiview_capabilities() {
	return multiview_capabilities;
}

const RDD::FragmentShadingRateCapabilities &RenderingDeviceDriverWebGPU::get_fragment_shading_rate_capabilities() {
	return fsr_capabilities;
}

const RDD::FragmentDensityMapCapabilities &RenderingDeviceDriverWebGPU::get_fragment_density_map_capabilities() {
	return fdm_capabilities;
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
	return capabilities;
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
	if (!device_lost && submitted_generation > completed_generation) {
		Fence idle_fence;
		idle_fence.generation = submitted_generation;
		fence_wait(FenceID(&idle_fence));
	}
	_drain_retire_list(true);
	for (uint32_t i = 0; i < pending_submissions.size(); i++) {
		if (pending_submissions[i].context) {
			pending_submissions[i].context->driver = nullptr;
		}
	}
	pending_submissions.clear();
}
