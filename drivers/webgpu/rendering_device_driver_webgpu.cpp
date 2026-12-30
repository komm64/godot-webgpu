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
#include "webgpu_texture_compression.h"

#include "core/config/project_settings.h"
#include "core/io/marshalls.h"
#include "core/math/math_funcs.h"
#include "core/os/os.h"

#include <emscripten/emscripten.h>
#include <emscripten/eventloop.h>
#include <webgpu/webgpu.h>
#ifdef THREADS_ENABLED
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#endif

#include <cstdint>

extern "C" int godot_js_webgpu_suspend(); // library_godot_webgpu.js, suspends via JSPI.
extern "C" int godot_js_webgpu_is_active(); // Same, whether the main thread runs engine code.
extern "C" void godot_js_webgpu_resume(); // Same, ends that wait.
extern "C" int godot_js_webgpu_buffers_read(uint32_t p_count, const WGPUBuffer *p_buffers, const uint32_t *p_ranges, uint8_t *const *p_dsts); // Same, maps and copies back.
extern "C" int godot_js_webgpu_has_jspi(); // Same, 0 in Safari 26.
extern "C" int godot_js_webgpu_can_suspend(); // Same, 0 without JSPI or below a JavaScript frame.
extern "C" void godot_js_webgpu_hold(); // Same, the loop starts no frame until the matching release.
extern "C" void godot_js_webgpu_release();
extern "C" int godot_js_webgpu_buffer_read_sync(WGPUDevice p_device, WGPUBuffer p_buffer, uint32_t p_offset, uint32_t p_size, uint8_t *p_dst); // Same, through a canvas.
extern "C" int godot_js_webgpu_has_feature(WGPUDevice p_device, const char *p_name); // library_godot_webgpu.js.
extern "C" void godot_js_webgpu_on_device_lost(WGPUDevice p_device, void (*p_callback)(void *), void *p_userdata); // Same, calls back at most once.

static void _work_done_callback(WGPUQueueWorkDoneStatus p_status, WGPUStringView, void *p_userdata1, void *p_userdata2) {
	RenderingDeviceDriverWebGPU::_on_work_done(p_status, static_cast<RenderingDeviceDriverWebGPU::WorkDoneContext *>(p_userdata1));
}

#ifdef THREADS_ENABLED
extern "C" void godot_js_webgpu_run_idle(void (*p_callback)());

static BinaryMutex live_drivers_mutex;
static LocalVector<RenderingDeviceDriverWebGPU *> live_drivers;
static SafeFlag upload_flush_requested;

void RenderingDeviceDriverWebGPU::_flush_all_device_ops() {
	// The main thread can get here again below itself, see _wait_for_queued_uploads().
	if (!live_drivers_mutex.try_lock()) {
		return;
	}
	for (RenderingDeviceDriverWebGPU *driver : live_drivers) {
		driver->_device_ops_flush();
	}
	live_drivers_mutex.unlock();
}

void RenderingDeviceDriverWebGPU::_queue_device_op(DeviceOp *p_op) {
	bool was_pending;
	{
		MutexLock lock(device_ops_mutex);
		was_pending = device_ops_pending.is_set();
		device_ops.push_back(p_op);
		device_ops_pending.set();
	}
	// Hidden tabs may receive no animation frames to drain the queue.
	if (!was_pending) {
		godot_js_webgpu_run_idle(_flush_all_device_ops);
	}
}

void RenderingDeviceDriverWebGPU::_device_ops_flush() {
	if (!Thread::is_main_thread() || device_scopes || !device_ops_pending.is_set()) {
		return;
	}
	DeviceScope scope(this, false);
	upload_wait_timed_out.clear();
	while (device_ops_pending.is_set()) {
		LocalVector<DeviceOp *> batch;
		{
			MutexLock lock(device_ops_mutex);
			batch = std::move(device_ops);
			device_ops_pending.clear();
		}
		for (DeviceOp *op : batch) {
			op->run();
			memdelete(op);
		}
	}
}

// Runs on a worker, which can hold locks that the main thread wants. That is safe: a main
// thread that waits for a lock runs the calls proxied to it.
void RenderingDeviceDriverWebGPU::_wait_for_queued_uploads() {
	const uint64_t start = OS::get_singleton()->get_ticks_usec();
	while (queued_upload_bytes.get() > MAX_QUEUED_UPLOAD_BYTES && !upload_wait_timed_out.is_set()) {
		if (OS::get_singleton()->get_ticks_usec() - start >= MAX_UPLOAD_WAIT_USEC) {
			upload_wait_timed_out.set();
			return;
		}
		// Asks again after a refusal, see _device_ops_flush().
		if (upload_flush_requested.set_if_clear() &&
				!emscripten_proxy_async(emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(), _upload_flush_requested, nullptr)) {
			upload_flush_requested.clear();
		}
		OS::get_singleton()->delay_usec(1000);
	}
}

void RenderingDeviceDriverWebGPU::_upload_flush_requested(void *) {
	auto flush = [](void *) {
		upload_flush_requested.clear();
		_flush_all_device_ops();
	};
	if (godot_js_webgpu_is_active()) {
		flush(nullptr);
	} else {
		// This can be below a WebGPU callback that holds a lock of emdawnwebgpu. A new task is not.
		emscripten_set_immediate(flush, nullptr);
	}
}
#endif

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
	DeviceScope scope(driver, false);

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
	driver->_ensure_retirement_progress();
	driver->_release_waits();
	memdelete(p_ctx);
}

// Lets go on what waits for a generation that is done. After a device loss nothing has to wait.
void RenderingDeviceDriverWebGPU::_release_waits() {
	if (awaited_generation != 0 && (device_lost || completed_generation >= awaited_generation)) {
		awaited_generation = 0;
		godot_js_webgpu_resume();
	}
	if (held_generation != 0 && (device_lost || completed_generation >= held_generation)) {
		held_generation = 0;
		godot_js_webgpu_release();
	}
	if (device_lost && awaited_pipeline_jobs > 0) {
		// The jobs can still finish, and must not resume a second time.
		for (PipelineJob *job : pipeline_jobs) {
			job->awaited = false;
		}
		awaited_pipeline_jobs = 0;
		godot_js_webgpu_resume();
	}
}

// The browser reports finished work as successful after a loss too, so only this tells them apart.
void RenderingDeviceDriverWebGPU::_on_device_lost(void *p_ctx) {
	WorkDoneContext *ctx = static_cast<WorkDoneContext *>(p_ctx);
	RenderingDeviceDriverWebGPU *driver = ctx->driver;
	memdelete(ctx);
	if (!driver) {
		return; // The engine is done with the device.
	}
	driver->device_lost_context = nullptr;
	if (!driver->device_lost) {
		driver->device_lost = true;
		ERR_PRINT("WebGPU: the device was lost. Nothing can be rendered until the page is reloaded.");
	}
	driver->_release_waits();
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
		case RetiredResource::KIND_EXTERNAL_TEXTURE: {
			wgpuTextureRelease(static_cast<WGPUTexture>(p_handle));
		} break;
		case RetiredResource::KIND_TEXTURE_VIEW: {
			WGPUTextureView view = static_cast<WGPUTextureView>(p_handle);
			wgpuTextureViewRelease(view);
		} break;
		case RetiredResource::KIND_SAMPLER: {
			WGPUSampler samp = static_cast<WGPUSampler>(p_handle);
			wgpuSamplerRelease(samp);
		} break;
		case RetiredResource::KIND_SHADER_MODULE:
			wgpuShaderModuleRelease(static_cast<WGPUShaderModule>(p_handle));
			break;
		case RetiredResource::KIND_BIND_GROUP_LAYOUT:
			wgpuBindGroupLayoutRelease(static_cast<WGPUBindGroupLayout>(p_handle));
			break;
		case RetiredResource::KIND_PIPELINE_LAYOUT:
			wgpuPipelineLayoutRelease(static_cast<WGPUPipelineLayout>(p_handle));
			break;
		case RetiredResource::KIND_BIND_GROUP:
			wgpuBindGroupRelease(static_cast<WGPUBindGroup>(p_handle));
			break;
		case RetiredResource::KIND_RENDER_PIPELINE:
			wgpuRenderPipelineRelease(static_cast<WGPURenderPipeline>(p_handle));
			break;
		case RetiredResource::KIND_COMPUTE_PIPELINE:
			wgpuComputePipelineRelease(static_cast<WGPUComputePipeline>(p_handle));
			break;
		case RetiredResource::KIND_QUERY_SET:
			wgpuQuerySetDestroy(static_cast<WGPUQuerySet>(p_handle));
			wgpuQuerySetRelease(static_cast<WGPUQuerySet>(p_handle));
			break;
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
	if (p_last_use_generation <= submitted_generation) {
		_ensure_retirement_progress();
	}
}

void RenderingDeviceDriverWebGPU::_ensure_retirement_progress() {
	// A pending callback will check again, giving the next frame fence a chance to cover transfers.
	if (device_lost || !pending_submissions.is_empty() || registered_generation == submitted_generation) {
		return;
	}
	for (const RetiredResource &entry : retire_list) {
		if (entry.generation <= submitted_generation) {
			_register_work_done(entry.generation);
			return;
		}
	}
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

Error RenderingDeviceDriverWebGPU::_submit_and_signal(Fence *p_fence, WGPUCommandBuffer p_cmd_buf) {
	if (device_lost) {
		if (p_cmd_buf) {
			wgpuCommandBufferRelease(p_cmd_buf);
		}
		ERR_PRINT_ONCE("WebGPU: cannot submit because the device was lost."); // Not in every frame.
		return FAILED;
	}
	WGPUQueue queue = context_driver ? context_driver->wgpu_queue() : nullptr;
	if (!queue) {
		if (p_cmd_buf) {
			wgpuCommandBufferRelease(p_cmd_buf);
		}
		ERR_FAIL_V_MSG(FAILED, "WebGPU: cannot submit without a valid queue.");
	}

	if (p_cmd_buf) {
		wgpuQueueSubmit(queue, 1, &p_cmd_buf);
		wgpuCommandBufferRelease(p_cmd_buf);
	} else {
		wgpuQueueSubmit(queue, 0, nullptr);
	}

	uint64_t gen = ++submitted_generation;
	if (p_fence) {
		p_fence->detached = false;
		p_fence->generation = gen;
		_register_work_done(gen);
	} else {
		_ensure_retirement_progress();
	}
	return OK;
}

void RenderingDeviceDriverWebGPU::_register_work_done(uint64_t p_generation) {
	if (device_lost || p_generation <= registered_generation) {
		return;
	}
	// The callback covers everything queued at registration, including later unfenced submits.
	const uint64_t gen = submitted_generation;
	registered_generation = gen;
	WorkDoneContext *ctx = memnew(WorkDoneContext);
	ctx->driver = this;
	ctx->generation = gen;

	WGPUQueueWorkDoneCallbackInfo cb = {};
	cb.mode = WGPUCallbackMode_AllowSpontaneous;
	cb.callback = _work_done_callback;
	cb.userdata1 = ctx;
	cb.userdata2 = nullptr;

	WGPUFuture future = wgpuQueueOnSubmittedWorkDone(context_driver->wgpu_queue(), cb);
	// Guard against the callback having already fired synchronously during registration.
	if (completed_generation < gen && !device_lost) {
		PendingSubmission pending;
		pending.generation = gen;
		pending.future = future;
		pending.context = ctx;
		pending_submissions.push_back(pending);
	}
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

	has_jspi = godot_js_webgpu_has_jspi();
	frame_count = CLAMP(p_frame_count, 1U, MAX_BUFFER_SLICES);
	// Half the logical cores, less one for the main thread: a full set of background
	// compiles starves the pipelines a frame is waiting for. The browser is asked
	// because OS::get_processor_count() is limited to the engine's thread pool on Web.
	max_background_pipeline_jobs = MAX(EM_ASM_INT({ return navigator.hardwareConcurrency || 1; }) / 2 - 1, 1);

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
	features.texture_compression_bc_sliced_3d = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionBCSliced3D) != 0;
	features.texture_compression_etc2 = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionETC2) != 0;
	features.texture_compression_astc = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionASTC) != 0;
	features.texture_compression_astc_sliced_3d = wgpuDeviceHasFeature(device, WGPUFeatureName_TextureCompressionASTCSliced3D) != 0;
	features.timestamp_query = wgpuDeviceHasFeature(device, WGPUFeatureName_TimestampQuery) != 0;
	features.indirect_first_instance = wgpuDeviceHasFeature(device, WGPUFeatureName_IndirectFirstInstance) != 0;
	features.depth_clip_control = wgpuDeviceHasFeature(device, WGPUFeatureName_DepthClipControl) != 0;
	features.subgroups = wgpuDeviceHasFeature(device, WGPUFeatureName_Subgroups) != 0;
	features.component_swizzle = godot_js_webgpu_has_feature(device, "texture-component-swizzle") != 0;
	features.formats_tier1 = godot_js_webgpu_has_feature(device, "texture-formats-tier1") != 0;
	features.formats_tier2 = godot_js_webgpu_has_feature(device, "texture-formats-tier2") != 0;
	features.rg11b10ufloat_renderable = features.rg11b10ufloat_renderable || features.formats_tier1;

	// DeviceFamily does not have a DEVICE_WEBGPU enumerator; leave DEVICE_UNKNOWN.
	capabilities.device_family = DEVICE_UNKNOWN;
	capabilities.version_major = 1;
	capabilities.version_minor = 0;

	// WebGPU has no multiview; the driver emulates it by replaying the pass once per view.
	multiview_capabilities = MultiviewCapabilities();
	multiview_capabilities.is_supported = true;
	multiview_capabilities.max_view_count = MAX_EMULATED_VIEWS;
	multiview_capabilities.max_instance_count = UINT32_MAX;
	// FSR and FDM are unsupported in WebGPU.
	fsr_capabilities = FragmentShadingRateCapabilities();
	fdm_capabilities = FragmentDensityMapCapabilities();

	_push_ring_init();

	device_lost_context = memnew(WorkDoneContext);
	device_lost_context->driver = this;
	godot_js_webgpu_on_device_lost(device, _on_device_lost, device_lost_context);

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
	// A pure download target (RD's get_data / download staging) can be mapped for reading. WebGPU allows
	// MapRead only together with CopyDst, and without JSPI the read-back has to copy from the buffer.
	const bool is_download = is_readback && !is_persistent && (uint64_t(p_usage) & ~uint64_t(BUFFER_USAGE_TRANSFER_TO_BIT)) == 0;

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
	// Copies to a texture may have to read the buffer in a shader (_convert_texture_copy).
	if ((p_usage.has_flag(BUFFER_USAGE_STORAGE_BIT) || p_usage.has_flag(BUFFER_USAGE_TEXEL_BIT) || p_usage.has_flag(BUFFER_USAGE_TRANSFER_FROM_BIT)) && !is_readback) {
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

	if (is_download) { // A shader reads the buffer for godot_js_webgpu_buffer_read_sync().
		wgpu_usage = has_jspi ? WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst : wgpu_usage | WGPUBufferUsage_Storage;
	}

	WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
	desc.usage = wgpu_usage;
	desc.size = total_size;
	desc.mappedAtCreation = false;

	uint8_t *cpu_mem = nullptr;
	if (is_cpu_visible) {
		cpu_mem = static_cast<uint8_t *>(memalloc(size_t(total_size)));
		if (!cpu_mem) {
			ERR_FAIL_V_MSG(BufferID(), "WebGPU: failed to allocate CPU backing memory for buffer.");
		}
		memset(cpu_mem, 0, size_t(total_size));
	}

	Buffer *buf = memnew(Buffer);
	buf->size = p_size;
	buf->alloc_size = total_size;
	buf->usage = p_usage;
	buf->cpu = cpu_mem;
	buf->slice_count = slice_count;
	buf->slice = 0;
	buf->slice_stride = aligned_size;
	buf->texel_format = DATA_FORMAT_MAX;
	buf->last_use_generation = 0;
	buf->readback = is_download;

	_on_device([=] {
		buf->gpu = wgpuDeviceCreateBuffer(device, &desc);
		ERR_FAIL_NULL_MSG(buf->gpu, "WebGPU: failed to create GPU buffer.");
		if (is_persistent) {
			persistent_buffers.push_back(buf);
		}
		total_memory_used += total_size;
	});
	if (Thread::is_main_thread() && !buf->gpu) {
		_buffer_free(BufferID(buf));
		return BufferID();
	}
	return BufferID(buf);
}

bool RenderingDeviceDriverWebGPU::buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) {
	ERR_FAIL_COND_V(!p_buffer, false);
	Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_buffer.id));
	buf->texel_format = p_format;
	return true;
}

void RenderingDeviceDriverWebGPU::buffer_free(BufferID p_buffer) {
	_on_device([=] { _buffer_free(p_buffer); });
}

void RenderingDeviceDriverWebGPU::_buffer_free(BufferID p_buffer) {
	ERR_FAIL_COND(!p_buffer.id);
	Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_buffer.id));
	if (buf->is_dynamic()) {
		for (uint32_t i = 0; i < persistent_buffers.size(); i++) {
			if (persistent_buffers[i] == buf) {
				persistent_buffers.remove_at_unordered(i);
				break;
			}
		}
	}
	if (buf->gpu) {
		total_memory_used -= MIN(total_memory_used, buf->alloc_size);
	}
	if (buf->readback) {
		_drop_readback(buf);
		// One entry per submission that reads into the buffer.
		for (int64_t i = int64_t(pending_readbacks.size()) - 1; i >= 0; i--) {
			if (pending_readbacks[i].buffer == buf) {
				pending_readbacks.remove_at_unordered(uint32_t(i));
			}
		}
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
	if (const ReadbackContext *ctx = buf->running_readback) {
		// The caller wants the data in the frame that requested it, and the loop can't wait before that.
		const bool read = godot_js_webgpu_buffer_read_sync(device, buf->gpu, uint32_t(ctx->begin), uint32_t(ctx->end - ctx->begin), buf->cpu + ctx->begin);
		ERR_FAIL_COND_V_MSG(!read, nullptr, "WebGPU: this browser can neither wait for the GPU (WebAssembly JSPI is missing) nor read canvases. Use the asynchronous read-back instead.");
		_drop_readback(buf);
	}
	return buf->cpu;
}

void RenderingDeviceDriverWebGPU::buffer_unmap(BufferID p_buffer) {
	ERR_FAIL_COND(!p_buffer);
	// CPU-visible buffers stay backed in CPU memory; bytes are uploaded on submission.
}

uint8_t *RenderingDeviceDriverWebGPU::buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) {
	DeviceScope scope(this);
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
	buf->dirty_size[buf->slice] = buf->size; // Until a flush says how much was written.
	buf->slice_flushed = false;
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
		// Encodes 2 bits per dynamic buffer (MAX_BUFFER_SLICES). Recorded commands
		// capture this mask at record time so replay uses the exact slice written.
		mask |= uint64_t(buf->slice & 0x3U) << shift;
		shift += 2ULL;
	}
	return mask;
}

void RenderingDeviceDriverWebGPU::buffer_flush(BufferID p_buffer, uint32_t p_used_size) {
	DeviceScope scope(this);
	ERR_FAIL_COND(!p_buffer);
	Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_buffer.id));
	if (!buf->is_dynamic()) {
		return;
	}
	const uint64_t used_size = MIN(uint64_t(p_used_size), buf->size);
	// A slice can be flushed again after more data was appended to it.
	uint64_t &dirty_size = buf->dirty_size[buf->slice];
	dirty_size = buf->slice_flushed ? MAX(dirty_size, used_size) : used_size;
	buf->slice_flushed = true;
}

uint64_t RenderingDeviceDriverWebGPU::buffer_get_device_address(BufferID p_buffer) {
	return 0;
}

/*****************/
/**** TEXTURE ****/
/*****************/

static const WGPUTextureFormat RD_TO_WGPU_TEXTURE_FORMAT[RDD::DATA_FORMAT_MAX] = {
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R4G4_UNORM_PACK8
	WGPUTextureFormat_RGBA8Unorm, // DATA_FORMAT_R4G4B4A4_UNORM_PACK16 (see _get_unpacked_format)
	WGPUTextureFormat_RGBA8Unorm, // DATA_FORMAT_B4G4R4A4_UNORM_PACK16 (see _get_unpacked_format)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R5G6B5_UNORM_PACK16
	WGPUTextureFormat_RGBA8Unorm, // DATA_FORMAT_B5G6R5_UNORM_PACK16 (see _get_unpacked_format)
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
	WGPUTextureFormat_RGBA16Float, // DATA_FORMAT_R16_UNORM (see _get_unpacked_format)
	WGPUTextureFormat_RGBA16Float, // DATA_FORMAT_R16_SNORM (see _get_unpacked_format)
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16_USCALED
	WGPUTextureFormat_Undefined, // DATA_FORMAT_R16_SSCALED
	WGPUTextureFormat_R16Uint, // DATA_FORMAT_R16_UINT
	WGPUTextureFormat_R16Sint, // DATA_FORMAT_R16_SINT
	WGPUTextureFormat_R16Float, // DATA_FORMAT_R16_SFLOAT
	WGPUTextureFormat_RGBA16Float, // DATA_FORMAT_R16G16_UNORM (see _get_unpacked_format)
	WGPUTextureFormat_RGBA16Float, // DATA_FORMAT_R16G16_SNORM (see _get_unpacked_format)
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
	WGPUTextureFormat_RGBA16Float, // DATA_FORMAT_R16G16B16A16_UNORM (see _get_unpacked_format)
	WGPUTextureFormat_RGBA16Float, // DATA_FORMAT_R16G16B16A16_SNORM (see _get_unpacked_format)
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
	WGPUTextureFormat_Undefined, // DATA_FORMAT_D24_UNORM_S8_UINT (see _format_to_wgpu)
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
	if (p_format == DATA_FORMAT_D24_UNORM_S8_UINT && !features.depth32float_stencil8) {
		// The only depth-stencil format left. Its depth has at least 24 bits, but no defined
		// encoding, so the driver offers no transfers.
		return WGPUTextureFormat_Depth24PlusStencil8;
	}
	WGPUTextureFormat fmt = RD_TO_WGPU_TEXTURE_FORMAT[p_format];
	if (fmt == WGPUTextureFormat_Undefined) {
		return WGPUTextureFormat_Undefined;
	}
	if (fmt == WGPUTextureFormat_Depth32FloatStencil8 && !features.depth32float_stencil8) {
		return WGPUTextureFormat_Undefined;
	}
	const WebGPUTextureCompression compression = webgpu_texture_compression(fmt);
	if (compression == WebGPUTextureCompression::BC && !features.texture_compression_bc) {
		return WGPUTextureFormat_Undefined;
	}
	if (compression == WebGPUTextureCompression::ETC2 && !features.texture_compression_etc2) {
		return WGPUTextureFormat_Undefined;
	}
	if (compression == WebGPUTextureCompression::ASTC && !features.texture_compression_astc) {
		return WGPUTextureFormat_Undefined;
	}
	return fmt;
}

RDD::DataFormat RenderingDeviceDriverWebGPU::_wgpu_format_to_rd(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_BGRA8Unorm:
			return DATA_FORMAT_B8G8R8A8_UNORM;
		case WGPUTextureFormat_RGBA8Unorm:
			return DATA_FORMAT_R8G8B8A8_UNORM;
		case WGPUTextureFormat_BGRA8UnormSrgb:
			return DATA_FORMAT_B8G8R8A8_SRGB;
		case WGPUTextureFormat_RGBA8UnormSrgb:
			return DATA_FORMAT_R8G8B8A8_SRGB;
		case WGPUTextureFormat_RGBA16Float:
			return DATA_FORMAT_R16G16B16A16_SFLOAT;
		default:
			return DATA_FORMAT_MAX;
	}
}

bool RenderingDeviceDriverWebGPU::_wgpu_format_has_depth(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_Depth16Unorm:
		case WGPUTextureFormat_Depth24Plus:
		case WGPUTextureFormat_Depth24PlusStencil8:
		case WGPUTextureFormat_Depth32Float:
		case WGPUTextureFormat_Depth32FloatStencil8:
			return true;
		default:
			return false;
	}
}

bool RenderingDeviceDriverWebGPU::_wgpu_format_has_stencil(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_Stencil8:
		case WGPUTextureFormat_Depth24PlusStencil8:
		case WGPUTextureFormat_Depth32FloatStencil8:
			return true;
		default:
			return false;
	}
}

static WGPUTextureAspect _aspect_bits_to_wgpu(BitField<RDD::TextureAspectBits> p_aspect) {
	const bool has_depth = p_aspect.has_flag(RDD::TEXTURE_ASPECT_DEPTH_BIT);
	const bool has_stencil = p_aspect.has_flag(RDD::TEXTURE_ASPECT_STENCIL_BIT);
	if (has_depth && !has_stencil) {
		return WGPUTextureAspect_DepthOnly;
	}
	if (has_stencil && !has_depth) {
		return WGPUTextureAspect_StencilOnly;
	}
	return WGPUTextureAspect_All;
}

static WGPUTextureAspect _aspect_enum_to_wgpu(RDD::TextureAspect p_aspect) {
	switch (p_aspect) {
		case RDD::TEXTURE_ASPECT_DEPTH:
			return WGPUTextureAspect_DepthOnly;
		case RDD::TEXTURE_ASPECT_STENCIL:
			return WGPUTextureAspect_StencilOnly;
		default:
			return WGPUTextureAspect_All;
	}
}

static uint32_t _float_to_ufloat_11(float p_val) {
	if (p_val <= 0.0f) {
		return 0;
	}
	const uint16_t h = Math::make_half_float(p_val);
	// Half-float has 1 sign, 5 exp, 10 mantissa; 11-bit ufloat has 5 exp, 6 mantissa.
	return uint32_t((h & 0x7FFFU) >> 4U) & 0x7FFU;
}

static uint32_t _float_to_ufloat_10(float p_val) {
	if (p_val <= 0.0f) {
		return 0;
	}
	const uint16_t h = Math::make_half_float(p_val);
	// 10-bit ufloat has 5 exp, 5 mantissa.
	return uint32_t((h & 0x7FFFU) >> 5U) & 0x3FFU;
}

// Clamp in double precision so INT32_MAX and UINT32_MAX remain representable.
static WGPUColor _clear_value(RDD::DataFormat p_format, const Color &p_color) {
	double low = 0;
	double high = 0;
	switch (p_format) {
		case RDD::DATA_FORMAT_R8_UINT:
		case RDD::DATA_FORMAT_R8G8_UINT:
		case RDD::DATA_FORMAT_R8G8B8A8_UINT:
			high = UINT8_MAX;
			break;
		case RDD::DATA_FORMAT_R8_SINT:
		case RDD::DATA_FORMAT_R8G8_SINT:
		case RDD::DATA_FORMAT_R8G8B8A8_SINT:
			low = INT8_MIN;
			high = INT8_MAX;
			break;
		case RDD::DATA_FORMAT_R16_UINT:
		case RDD::DATA_FORMAT_R16G16_UINT:
		case RDD::DATA_FORMAT_R16G16B16A16_UINT:
			high = UINT16_MAX;
			break;
		case RDD::DATA_FORMAT_R16_SINT:
		case RDD::DATA_FORMAT_R16G16_SINT:
		case RDD::DATA_FORMAT_R16G16B16A16_SINT:
			low = INT16_MIN;
			high = INT16_MAX;
			break;
		case RDD::DATA_FORMAT_R32_UINT:
		case RDD::DATA_FORMAT_R32G32_UINT:
		case RDD::DATA_FORMAT_R32G32B32A32_UINT:
			high = UINT32_MAX;
			break;
		case RDD::DATA_FORMAT_R32_SINT:
		case RDD::DATA_FORMAT_R32G32_SINT:
		case RDD::DATA_FORMAT_R32G32B32A32_SINT:
			low = INT32_MIN;
			high = INT32_MAX;
			break;
		case RDD::DATA_FORMAT_A2B10G10R10_UINT_PACK32:
			high = 1023;
			break;
		default:
			return { p_color.r, p_color.g, p_color.b, p_color.a };
	}
	auto channel = [&](float p_value) -> double {
		return Math::is_nan(p_value) ? 0.0 : double(int64_t(CLAMP(double(p_value), low, high)));
	};
	WGPUColor value = { channel(p_color.r), channel(p_color.g), channel(p_color.b), channel(p_color.a) };
	if (p_format == RDD::DATA_FORMAT_A2B10G10R10_UINT_PACK32) {
		value.a = MIN(value.a, 3.0);
	}
	return value;
}

bool RenderingDeviceDriverWebGPU::_encode_clear_color_pixel(DataFormat p_format, const Color &p_color, uint8_t r_pixel[16], uint32_t &r_pixel_size) {
	memset(r_pixel, 0, 16);
	r_pixel_size = 0;

	auto to_unorm8 = [](float v) -> uint8_t {
		return uint8_t(CLAMP(Math::round(CLAMP(v, 0.0f, 1.0f) * 255.0f), 0.0f, 255.0f));
	};
	auto to_snorm8 = [](float v) -> int8_t {
		return int8_t(CLAMP(Math::round(CLAMP(v, -1.0f, 1.0f) * 127.0f), -127.0f, 127.0f));
	};

	const Color srgb = p_color.linear_to_srgb();
	const WGPUColor integer = _clear_value(p_format, p_color);

	switch (p_format) {
		case DATA_FORMAT_R8_UNORM:
			r_pixel[0] = to_unorm8(p_color.r);
			r_pixel_size = 1;
			return true;
		case DATA_FORMAT_R8_SNORM:
			r_pixel[0] = uint8_t(to_snorm8(p_color.r));
			r_pixel_size = 1;
			return true;
		case DATA_FORMAT_R8_UINT:
			r_pixel[0] = uint8_t(integer.r);
			r_pixel_size = 1;
			return true;
		case DATA_FORMAT_R8_SINT:
			r_pixel[0] = uint8_t(int8_t(integer.r));
			r_pixel_size = 1;
			return true;
		case DATA_FORMAT_R8G8_UNORM:
			r_pixel[0] = to_unorm8(p_color.r);
			r_pixel[1] = to_unorm8(p_color.g);
			r_pixel_size = 2;
			return true;
		case DATA_FORMAT_R8G8_SNORM:
			r_pixel[0] = uint8_t(to_snorm8(p_color.r));
			r_pixel[1] = uint8_t(to_snorm8(p_color.g));
			r_pixel_size = 2;
			return true;
		case DATA_FORMAT_R8G8_UINT:
			r_pixel[0] = uint8_t(integer.r);
			r_pixel[1] = uint8_t(integer.g);
			r_pixel_size = 2;
			return true;
		case DATA_FORMAT_R8G8_SINT:
			r_pixel[0] = uint8_t(int8_t(integer.r));
			r_pixel[1] = uint8_t(int8_t(integer.g));
			r_pixel_size = 2;
			return true;
		case DATA_FORMAT_R8G8B8A8_UNORM:
			r_pixel[0] = to_unorm8(p_color.r);
			r_pixel[1] = to_unorm8(p_color.g);
			r_pixel[2] = to_unorm8(p_color.b);
			r_pixel[3] = to_unorm8(p_color.a);
			r_pixel_size = 4;
			return true;
		case DATA_FORMAT_R8G8B8A8_SRGB:
			r_pixel[0] = to_unorm8(srgb.r);
			r_pixel[1] = to_unorm8(srgb.g);
			r_pixel[2] = to_unorm8(srgb.b);
			r_pixel[3] = to_unorm8(p_color.a);
			r_pixel_size = 4;
			return true;
		case DATA_FORMAT_B8G8R8A8_UNORM:
			r_pixel[0] = to_unorm8(p_color.b);
			r_pixel[1] = to_unorm8(p_color.g);
			r_pixel[2] = to_unorm8(p_color.r);
			r_pixel[3] = to_unorm8(p_color.a);
			r_pixel_size = 4;
			return true;
		case DATA_FORMAT_B8G8R8A8_SRGB:
			r_pixel[0] = to_unorm8(srgb.b);
			r_pixel[1] = to_unorm8(srgb.g);
			r_pixel[2] = to_unorm8(srgb.r);
			r_pixel[3] = to_unorm8(p_color.a);
			r_pixel_size = 4;
			return true;
		case DATA_FORMAT_R8G8B8A8_SNORM:
			r_pixel[0] = uint8_t(to_snorm8(p_color.r));
			r_pixel[1] = uint8_t(to_snorm8(p_color.g));
			r_pixel[2] = uint8_t(to_snorm8(p_color.b));
			r_pixel[3] = uint8_t(to_snorm8(p_color.a));
			r_pixel_size = 4;
			return true;
		case DATA_FORMAT_R8G8B8A8_UINT:
			r_pixel[0] = uint8_t(integer.r);
			r_pixel[1] = uint8_t(integer.g);
			r_pixel[2] = uint8_t(integer.b);
			r_pixel[3] = uint8_t(integer.a);
			r_pixel_size = 4;
			return true;
		case DATA_FORMAT_R8G8B8A8_SINT:
			r_pixel[0] = uint8_t(int8_t(integer.r));
			r_pixel[1] = uint8_t(int8_t(integer.g));
			r_pixel[2] = uint8_t(int8_t(integer.b));
			r_pixel[3] = uint8_t(int8_t(integer.a));
			r_pixel_size = 4;
			return true;
		case DATA_FORMAT_R4G4B4A4_UNORM_PACK16:
		case DATA_FORMAT_B4G4R4A4_UNORM_PACK16:
		case DATA_FORMAT_B5G6R5_UNORM_PACK16: {
			// The texture is rgba8unorm. Round to the bits of the packed format first, so that
			// it holds the same texels as after an upload.
			const UnpackedFormat *unpacked = _get_unpacked_format(p_format);
			for (uint32_t i = 0; i < 4; i++) {
				const float max_value = float((1U << unpacked->bits[i]) - 1U);
				r_pixel[i] = unpacked->bits[i] ? to_unorm8(Math::round(CLAMP(p_color[i], 0.0f, 1.0f) * max_value) / max_value) : 255;
			}
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_A2B10G10R10_UNORM_PACK32: {
			uint32_t r = uint32_t(CLAMP(Math::round(CLAMP(p_color.r, 0.0f, 1.0f) * 1023.0f), 0.0f, 1023.0f));
			uint32_t g = uint32_t(CLAMP(Math::round(CLAMP(p_color.g, 0.0f, 1.0f) * 1023.0f), 0.0f, 1023.0f));
			uint32_t b = uint32_t(CLAMP(Math::round(CLAMP(p_color.b, 0.0f, 1.0f) * 1023.0f), 0.0f, 1023.0f));
			uint32_t a = uint32_t(CLAMP(Math::round(CLAMP(p_color.a, 0.0f, 1.0f) * 3.0f), 0.0f, 3.0f));
			uint32_t packed = r | (g << 10U) | (b << 20U) | (a << 30U);
			memcpy(r_pixel, &packed, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_A2B10G10R10_UINT_PACK32: {
			uint32_t r = uint32_t(integer.r);
			uint32_t g = uint32_t(integer.g);
			uint32_t b = uint32_t(integer.b);
			uint32_t a = uint32_t(integer.a);
			uint32_t packed = r | (g << 10U) | (b << 20U) | (a << 30U);
			memcpy(r_pixel, &packed, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_B10G11R11_UFLOAT_PACK32: {
			uint32_t r = _float_to_ufloat_11(p_color.r);
			uint32_t g = _float_to_ufloat_11(p_color.g);
			uint32_t b = _float_to_ufloat_10(p_color.b);
			uint32_t packed = r | (g << 11U) | (b << 22U);
			memcpy(r_pixel, &packed, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_E5B9G9R9_UFLOAT_PACK32: {
			uint32_t packed = p_color.to_rgbe9995();
			memcpy(r_pixel, &packed, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_R16_UINT: {
			uint16_t v = uint16_t(integer.r);
			memcpy(r_pixel, &v, 2);
			r_pixel_size = 2;
			return true;
		}
		case DATA_FORMAT_R16_SINT: {
			int16_t v = int16_t(integer.r);
			memcpy(r_pixel, &v, 2);
			r_pixel_size = 2;
			return true;
		}
		case DATA_FORMAT_R16_SFLOAT: {
			uint16_t v = Math::make_half_float(p_color.r);
			memcpy(r_pixel, &v, 2);
			r_pixel_size = 2;
			return true;
		}
		case DATA_FORMAT_R16G16_UINT: {
			uint16_t v[2] = {
				uint16_t(integer.r),
				uint16_t(integer.g),
			};
			memcpy(r_pixel, v, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_R16G16_SINT: {
			int16_t v[2] = {
				int16_t(integer.r),
				int16_t(integer.g),
			};
			memcpy(r_pixel, v, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_R16G16_SFLOAT: {
			uint16_t v[2] = { Math::make_half_float(p_color.r), Math::make_half_float(p_color.g) };
			memcpy(r_pixel, v, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_R16G16B16A16_UINT: {
			uint16_t v[4] = {
				uint16_t(integer.r),
				uint16_t(integer.g),
				uint16_t(integer.b),
				uint16_t(integer.a),
			};
			memcpy(r_pixel, v, 8);
			r_pixel_size = 8;
			return true;
		}
		case DATA_FORMAT_R16G16B16A16_SINT: {
			int16_t v[4] = {
				int16_t(integer.r),
				int16_t(integer.g),
				int16_t(integer.b),
				int16_t(integer.a),
			};
			memcpy(r_pixel, v, 8);
			r_pixel_size = 8;
			return true;
		}
		case DATA_FORMAT_R16G16B16A16_SFLOAT: {
			uint16_t v[4] = {
				Math::make_half_float(p_color.r),
				Math::make_half_float(p_color.g),
				Math::make_half_float(p_color.b),
				Math::make_half_float(p_color.a),
			};
			memcpy(r_pixel, v, 8);
			r_pixel_size = 8;
			return true;
		}
		case DATA_FORMAT_R32_UINT: {
			uint32_t v = uint32_t(integer.r);
			memcpy(r_pixel, &v, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_R32_SINT: {
			int32_t v = int32_t(integer.r);
			memcpy(r_pixel, &v, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_R32_SFLOAT: {
			float v = p_color.r;
			memcpy(r_pixel, &v, 4);
			r_pixel_size = 4;
			return true;
		}
		case DATA_FORMAT_R32G32_UINT: {
			uint32_t v[2] = { uint32_t(integer.r), uint32_t(integer.g) };
			memcpy(r_pixel, v, 8);
			r_pixel_size = 8;
			return true;
		}
		case DATA_FORMAT_R32G32_SINT: {
			int32_t v[2] = { int32_t(integer.r), int32_t(integer.g) };
			memcpy(r_pixel, v, 8);
			r_pixel_size = 8;
			return true;
		}
		case DATA_FORMAT_R32G32_SFLOAT: {
			float v[2] = { p_color.r, p_color.g };
			memcpy(r_pixel, v, 8);
			r_pixel_size = 8;
			return true;
		}
		case DATA_FORMAT_R32G32B32A32_UINT: {
			uint32_t v[4] = {
				uint32_t(integer.r),
				uint32_t(integer.g),
				uint32_t(integer.b),
				uint32_t(integer.a),
			};
			memcpy(r_pixel, v, 16);
			r_pixel_size = 16;
			return true;
		}
		case DATA_FORMAT_R32G32B32A32_SINT: {
			int32_t v[4] = { int32_t(integer.r), int32_t(integer.g), int32_t(integer.b), int32_t(integer.a) };
			memcpy(r_pixel, v, 16);
			r_pixel_size = 16;
			return true;
		}
		case DATA_FORMAT_R32G32B32A32_SFLOAT: {
			float v[4] = { p_color.r, p_color.g, p_color.b, p_color.a };
			memcpy(r_pixel, v, 16);
			r_pixel_size = 16;
			return true;
		}
		default:
			return false;
	}
}

// WebGPU has no 16-bit normalized and no packed 16-bit formats. Their textures use
// rgba16float (filterable and storage-capable in core WebGPU; the translator declares
// such storage images as rgba16float to match) or rgba8unorm, and transfers are
// converted on the GPU: see _convert_texture_copy.
const RenderingDeviceDriverWebGPU::UnpackedFormat *RenderingDeviceDriverWebGPU::_get_unpacked_format(DataFormat p_format) {
	static const UnpackedFormat formats[] = {
		{ DATA_FORMAT_R16_UNORM, { 16, 0, 0, 0 }, { 0, 0, 0, 0 }, false },
		{ DATA_FORMAT_R16_SNORM, { 16, 0, 0, 0 }, { 0, 0, 0, 0 }, true },
		{ DATA_FORMAT_R16G16_UNORM, { 16, 16, 0, 0 }, { 0, 16, 0, 0 }, false },
		{ DATA_FORMAT_R16G16_SNORM, { 16, 16, 0, 0 }, { 0, 16, 0, 0 }, true },
		{ DATA_FORMAT_R16G16B16A16_UNORM, { 16, 16, 16, 16 }, { 0, 16, 32, 48 }, false },
		{ DATA_FORMAT_R16G16B16A16_SNORM, { 16, 16, 16, 16 }, { 0, 16, 32, 48 }, true },
		{ DATA_FORMAT_R4G4B4A4_UNORM_PACK16, { 4, 4, 4, 4 }, { 12, 8, 4, 0 }, false },
		{ DATA_FORMAT_B4G4R4A4_UNORM_PACK16, { 4, 4, 4, 4 }, { 4, 8, 12, 0 }, false },
		{ DATA_FORMAT_B5G6R5_UNORM_PACK16, { 5, 6, 5, 0 }, { 0, 5, 11, 0 }, false },
	};
	for (const UnpackedFormat &format : formats) {
		if (format.format == p_format) {
			return &format;
		}
	}
	return nullptr;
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

// WebGPU views may only differ from their texture in sRGB-ness, and sRGB formats
// cannot be storage-bound, so a reinterpreting view inherits the texture's usage
// minus StorageBinding (writes go through the linear view).
static void _view_usage_for_format(WGPUTextureViewDescriptor &r_desc, WGPUTexture p_tex, WGPUTextureFormat p_tex_format) {
	if (r_desc.format != WGPUTextureFormat_Undefined && r_desc.format != p_tex_format) {
		r_desc.usage = wgpuTextureGetUsage(p_tex) & ~WGPUTextureUsage_StorageBinding;
	}
}

WGPUTextureView RenderingDeviceDriverWebGPU::Texture::create_sampled_view(WGPUTexture p_texture, const WGPUTextureViewDescriptor &p_desc) const {
	if (!needs_shader_swizzle) {
		return wgpuTextureCreateView(p_texture, &p_desc);
	}
	const auto component = [](char p_char) {
		switch (p_char) {
			case '0':
				return WGPUComponentSwizzle_Zero;
			case '1':
				return WGPUComponentSwizzle_One;
			case 'r':
				return WGPUComponentSwizzle_R;
			case 'g':
				return WGPUComponentSwizzle_G;
			case 'b':
				return WGPUComponentSwizzle_B;
			default:
				return WGPUComponentSwizzle_A;
		}
	};
	WGPUTextureComponentSwizzleDescriptor swizzle_desc = WGPU_TEXTURE_COMPONENT_SWIZZLE_DESCRIPTOR_INIT;
	swizzle_desc.swizzle.r = component(swizzle[0]);
	swizzle_desc.swizzle.g = component(swizzle[1]);
	swizzle_desc.swizzle.b = component(swizzle[2]);
	swizzle_desc.swizzle.a = component(swizzle[3]);
	WGPUTextureViewDescriptor desc = p_desc;
	desc.nextInChain = &swizzle_desc.chain;
	desc.usage = WGPUTextureUsage_TextureBinding; // Other uses don't allow a swizzle.
	return wgpuTextureCreateView(p_texture, &desc);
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

static uint32_t _wgpu_format_channel_count(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_R8Unorm:
		case WGPUTextureFormat_R8Snorm:
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_R16Float:
		case WGPUTextureFormat_R32Float:
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_BC4RUnorm:
		case WGPUTextureFormat_BC4RSnorm:
		case WGPUTextureFormat_EACR11Unorm:
		case WGPUTextureFormat_EACR11Snorm:
			return 1;
		case WGPUTextureFormat_RG8Unorm:
		case WGPUTextureFormat_RG8Snorm:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_RG8Sint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_RG16Sint:
		case WGPUTextureFormat_RG16Float:
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_BC5RGUnorm:
		case WGPUTextureFormat_BC5RGSnorm:
		case WGPUTextureFormat_EACRG11Unorm:
		case WGPUTextureFormat_EACRG11Snorm:
			return 2;
		case WGPUTextureFormat_RG11B10Ufloat:
		case WGPUTextureFormat_RGB9E5Ufloat:
			return 3;
		default:
			return 4;
	}
}

static bool _integer_or_stencil_format(WGPUTextureFormat fmt) {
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
			return true;

		default:
			return false;
	}
}

static bool _is_bc1(WGPUTextureFormat p_format) {
	return p_format == WGPUTextureFormat_BC1RGBAUnorm || p_format == WGPUTextureFormat_BC1RGBAUnormSrgb;
}

// Resolves the view's swizzle. Nothing is needed when it restates the format's defaults
// (missing channels read 0, alpha 1). Otherwise sampled views get it through
// "texture-component-swizzle" (see create_sampled_view()), or shaders read a sampled copy.
void RenderingDeviceDriverWebGPU::_set_view_swizzle(Texture *p_tex, const TextureView &p_view) const {
	TextureSwizzle swizzle[4];
	if (!_resolve_swizzle(p_view, swizzle) || !(p_tex->usage & WGPUTextureUsage_TextureBinding)) {
		return;
	}
	const WGPUTextureFormat format = _format_to_wgpu(p_tex->view_format);
	const uint32_t channels = _wgpu_format_channel_count(format);
	static const char CHARS[] = "?01rgba";
	uint32_t changed = 0;
	for (uint32_t i = 0; i < 4; i++) {
		TextureSwizzle s = swizzle[i];
		if (s >= TEXTURE_SWIZZLE_R && uint32_t(s - TEXTURE_SWIZZLE_R) >= channels) {
			s = s == TEXTURE_SWIZZLE_A ? TEXTURE_SWIZZLE_ONE : TEXTURE_SWIZZLE_ZERO;
		}
		const TextureSwizzle def = (i < channels) ? TextureSwizzle(TEXTURE_SWIZZLE_R + i) : ((i == 3) ? TEXTURE_SWIZZLE_ONE : TEXTURE_SWIZZLE_ZERO);
		if (s != def) {
			changed |= 1U << i;
		}
		p_tex->swizzle[i] = CHARS[s];
	}
	if (!changed) {
		return;
	}
	if (features.component_swizzle) {
		p_tex->needs_shader_swizzle = true;
	} else if (_integer_or_stencil_format(format) || _wgpu_format_has_depth(format) || p_tex->format.samples != TEXTURE_SAMPLES_1 || p_tex->view_dim == WGPUTextureViewDimension_1D) {
		WARN_PRINT_ONCE("WebGPU: without texture-component-swizzle, non-default swizzles on integer, depth/stencil, multisampled or 1D textures are ignored.");
	} else {
		// Only an alpha-to-one swizzle can be redundant for uploaded RGB. What the GPU writes or copies can differ from it, and
		// BC1, which WebGPU always samples with its transparent texels. Those are rare in an RGB
		// texture, and the copy takes eight times its memory, so it waits until an upload has any.
		const bool needed = (changed & 7U) || swizzle[3] != TEXTURE_SWIZZLE_ONE || (p_tex->format.usage_bits & (TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_STORAGE_BIT | TEXTURE_USAGE_CAN_COPY_TO_BIT));
		p_tex->copy_if_transparent = !needed && _is_bc1(format);
		p_tex->swizzled_copy = needed || p_tex->copy_if_transparent;
	}
}

// Whether any texel has the fourth colour of a three-colour block.
static bool _bc1_has_transparent_texels(const uint8_t *p_data, uint64_t p_data_size, uint32_t p_bytes_per_row, uint32_t p_blocks_wide, uint32_t p_rows) {
	for (uint64_t row = 0; row < p_rows; row++) {
		const uint64_t start = row * p_bytes_per_row;
		for (uint64_t offset = start; offset < start + p_blocks_wide * 8ULL && offset + 8 <= p_data_size; offset += 8) {
			const uint8_t *block = p_data + offset;
			if (decode_uint16(block) <= decode_uint16(block + 2)) {
				const uint32_t indices = decode_uint32(block + 4);
				if (indices & (indices >> 1) & 0x55555555U) {
					return true;
				}
			}
		}
	}
	return false;
}

bool RenderingDeviceDriverWebGPU::_upload_has_transparent_texels(const ReplayState &r_state, const Buffer *p_src, const WGPUTexelCopyBufferLayout &p_layout, const WGPUExtent3D &p_size) const {
	const uint8_t *data = nullptr;
	uint64_t size = 0;
	if (r_state.writes) {
		// The worker can already be reusing the buffer.
		for (const StagingWrite &write : *r_state.writes) {
			if (write.buffer == p_src && write.offset <= p_layout.offset && p_layout.offset < write.offset + write.bytes.size()) {
				const uint64_t skip = p_layout.offset - write.offset;
				if (write.bytes.size() - skip > size) {
					data = write.bytes.ptr() + skip;
					size = write.bytes.size() - skip;
				}
			}
		}
	} else if (p_src->cpu && !p_src->is_dynamic() && p_layout.offset < p_src->alloc_size && !gpu_written_buffers.has(const_cast<Buffer *>(p_src))) {
		data = p_src->cpu + p_layout.offset;
		size = p_src->alloc_size - p_layout.offset;
	}
	// Assume the worst of data that only the GPU has.
	return !data || _bc1_has_transparent_texels(data, size, p_layout.bytesPerRow, (p_size.width + 3) / 4, p_layout.rowsPerImage * p_size.depthOrArrayLayers);
}

uint64_t RenderingDeviceDriverWebGPU::_compute_texture_size(const TextureFormat &p_format) const {
	DataFormat size_format = p_format.format;
	if (const UnpackedFormat *unpacked = _get_unpacked_format(p_format.format)) {
		// Unpacked formats are stored wider on the GPU; count the physical size.
		size_format = (unpacked->bits[0] == 16) ? DATA_FORMAT_R16G16B16A16_SFLOAT : DATA_FORMAT_R8G8B8A8_UNORM;
	}
	const uint32_t layers = (p_format.texture_type == TEXTURE_TYPE_3D) ? 1U : MAX(1U, p_format.array_layers);
	const uint32_t depth = (p_format.texture_type == TEXTURE_TYPE_3D) ? MAX(1U, p_format.depth) : 1U;
	const uint64_t mip_chain_size = get_image_format_required_size(size_format, p_format.width, p_format.height, depth, MAX(1U, p_format.mipmaps));
	const uint32_t sample_count = webgpu_sample_count(p_format.samples);
	return mip_chain_size * layers * sample_count;
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create(const TextureFormat &p_format, const TextureView &p_view) {
	ERR_FAIL_NULL_V_MSG(device, TextureID(), "WebGPU: device is not initialized.");

	WGPUTextureFormat wgpu_format = _format_to_wgpu(p_format.format);
	ERR_FAIL_COND_V_MSG(wgpu_format == WGPUTextureFormat_Undefined, TextureID(), vformat("WebGPU: unsupported texture format %d.", int(p_format.format)));
	const bool transferable = wgpu_format != WGPUTextureFormat_Depth24PlusStencil8;
	ERR_FAIL_COND_V_MSG(!transferable && (p_format.usage_bits & (TEXTURE_USAGE_CPU_READ_BIT | TEXTURE_USAGE_CAN_UPDATE_BIT | TEXTURE_USAGE_CAN_COPY_FROM_BIT | TEXTURE_USAGE_CAN_COPY_TO_BIT)),
			TextureID(), "WebGPU: D24S8 textures cannot be updated, copied or read back on this device.");

	const uint32_t sample_count = webgpu_sample_count(p_format.samples);
	if (sample_count > 1) {
		// WebGPU multisampled textures and their views must be single-layer 2D.
		ERR_FAIL_COND_V_MSG(p_format.texture_type != TEXTURE_TYPE_2D || p_format.mipmaps != 1, TextureID(), "WebGPU: multisampling requires a 2D texture with one layer and one mipmap.");
	}

	WGPUTextureDimension dim = WGPUTextureDimension_2D;
	WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_2D;
	uint32_t depth_or_layers = 1;
	uint32_t view_layer_count = 1;
	uint32_t height = p_format.height;

	switch (p_format.texture_type) {
		case TEXTURE_TYPE_1D: {
			ERR_FAIL_COND_V_MSG(p_format.mipmaps > 1, TextureID(), vformat("WebGPU: 1D textures support only 1 mipmap level, got %d.", p_format.mipmaps));
			ERR_FAIL_COND_V_MSG(p_format.usage_bits & (TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT), TextureID(), "WebGPU: 1D textures cannot be render attachments.");
			uint32_t block_width = 1;
			uint32_t block_height = 1;
			get_compressed_image_format_block_dimensions(p_format.format, block_width, block_height);
			ERR_FAIL_COND_V_MSG(_wgpu_format_has_depth(wgpu_format) || _wgpu_format_has_stencil(wgpu_format) || block_width > 1 || block_height > 1,
					TextureID(), "WebGPU: 1D textures require an uncompressed color format.");
			ERR_FAIL_COND_V_MSG(_get_unpacked_format(p_format.format) != nullptr,
					TextureID(), vformat("WebGPU: format %d requires transfer conversion, which is unavailable for 1D textures. Use a native format or a 2D texture.", p_format.format));
			dim = WGPUTextureDimension_1D;
			view_dim = WGPUTextureViewDimension_1D;
			height = 1;
			depth_or_layers = 1;
			view_layer_count = 1;
		} break;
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

	if (dim == WGPUTextureDimension_3D) {
		const WebGPUTextureCompression compression = webgpu_texture_compression(wgpu_format);
		const bool supported = compression == WebGPUTextureCompression::NONE ||
				(compression == WebGPUTextureCompression::BC && features.texture_compression_bc_sliced_3d) ||
				(compression == WebGPUTextureCompression::ASTC && features.texture_compression_astc_sliced_3d);
		ERR_FAIL_COND_V_MSG(!supported, TextureID(), vformat("WebGPU: this device cannot create 3D textures with the compressed format %s. Use an uncompressed format.", FORMAT_NAMES[p_format.format]));
	}

	WGPUTextureUsage wgpu_usage = WGPUTextureUsage_TextureBinding;
	if (transferable) {
		wgpu_usage |= WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;
	}
	if (p_format.usage_bits & (TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
		wgpu_usage |= WGPUTextureUsage_RenderAttachment;
	} else if ((p_format.usage_bits & TEXTURE_USAGE_CAN_COPY_TO_BIT) && p_format.samples == TEXTURE_SAMPLES_1 && dim == WGPUTextureDimension_2D &&
			texture_get_usages_supported_by_format(p_format.format, false).has_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT)) {
		// A multisample resolve may target any copy destination; WebGPU resolves in a render pass.
		wgpu_usage |= WGPUTextureUsage_RenderAttachment;
	}
	if (((p_format.usage_bits & TEXTURE_USAGE_STORAGE_BIT) || (_get_unpacked_format(p_format.format) && p_format.samples == TEXTURE_SAMPLES_1)) &&
			_storage_access_native(wgpu_format, WGPUStorageTextureAccess_WriteOnly)) {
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

	WGPUTextureViewDescriptor view_desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	view_desc.format = view_wgpu_format;
	view_desc.dimension = view_dim;
	view_desc.baseMipLevel = 0;
	view_desc.mipLevelCount = tex_desc.mipLevelCount;
	view_desc.baseArrayLayer = 0;
	view_desc.arrayLayerCount = view_layer_count;
	view_desc.aspect = _default_aspect_for_format(view_rd_format);

	const uint64_t alloc_size = _compute_texture_size(p_format);

	Texture *tex = memnew(Texture);
	tex->owner = nullptr;
	tex->format = p_format;
	tex->wgpu_format = wgpu_format;
	tex->view_format = view_rd_format;
	tex->view_dim = view_dim;
	tex->base_mip = 0;
	tex->mip_count = tex_desc.mipLevelCount;
	tex->base_layer = 0;
	tex->layer_count = view_layer_count;
	tex->usage = wgpu_usage;
	_set_view_swizzle(tex, p_view);
	tex->view_formats = std::move(view_formats);
	tex->alloc_size = alloc_size;

	_on_device([=]() mutable {
		tex_desc.viewFormats = tex->view_formats.is_empty() ? nullptr : tex->view_formats.ptr();
		WGPUTexture wgpu_tex = wgpuDeviceCreateTexture(device, &tex_desc);
		ERR_FAIL_NULL_MSG(wgpu_tex, "WebGPU: failed to create texture.");
		_view_usage_for_format(view_desc, wgpu_tex, wgpu_format);
		WGPUTextureView wgpu_view = tex->create_sampled_view(wgpu_tex, view_desc);
		if (!wgpu_view) {
			wgpuTextureDestroy(wgpu_tex);
			wgpuTextureRelease(wgpu_tex);
			ERR_FAIL_MSG("WebGPU: failed to create default texture view.");
		}
		tex->tex = wgpu_tex;
		tex->view = wgpu_view;
		total_memory_used += alloc_size;
	});
	if (Thread::is_main_thread() && !tex->view) {
		memdelete(tex);
		return TextureID();
	}
	return TextureID(tex);
}

RDD::TextureID RenderingDeviceDriverWebGPU::texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) {
	ERR_FAIL_NULL_V_MSG(device, TextureID(), "WebGPU: device is not initialized.");
	ERR_FAIL_COND_V_MSG(!Thread::is_main_thread(), TextureID(), "WebGPU: browser textures can only be imported on the main thread.");
	ERR_FAIL_COND_V_MSG(p_native_texture == 0 || p_native_texture > UINT32_MAX, TextureID(), "WebGPU: the key of a browser texture must be between 1 and 4294967295.");

	WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_Undefined;
	switch (p_type) {
		case TEXTURE_TYPE_1D:
			view_dim = WGPUTextureViewDimension_1D;
			break;
		case TEXTURE_TYPE_2D:
			view_dim = WGPUTextureViewDimension_2D;
			break;
		case TEXTURE_TYPE_3D:
			view_dim = WGPUTextureViewDimension_3D;
			break;
		case TEXTURE_TYPE_CUBE:
			view_dim = WGPUTextureViewDimension_Cube;
			break;
		case TEXTURE_TYPE_1D_ARRAY:
		case TEXTURE_TYPE_2D_ARRAY:
			view_dim = WGPUTextureViewDimension_2DArray;
			break;
		case TEXTURE_TYPE_CUBE_ARRAY:
			view_dim = WGPUTextureViewDimension_CubeArray;
			break;
		default:
			ERR_FAIL_V_MSG(TextureID(), vformat("WebGPU: invalid texture type %d.", int(p_type)));
	}

	DeviceScope scope(this);
	// The page makes the GPUTexture on the engine's device (Module.preinitializedWebGPUDevice)
	// and registers it in this Map under an integer key.
	WGPUTexture imported = (WGPUTexture)(uintptr_t)EM_ASM_PTR({
		const textures = globalThis["GodotWebGPUExternalTextures"];
		const texture = textures instanceof Map ? textures.get($0 >>> 0) : null;
		return texture ? WebGPU["importJsTexture"](texture) : 0;
	}, uint32_t(p_native_texture));
	ERR_FAIL_NULL_V_MSG(imported, TextureID(), vformat("WebGPU: globalThis.GodotWebGPUExternalTextures has no texture for key %d.", p_native_texture));

	const WGPUTextureFormat wgpu_format = wgpuTextureGetFormat(imported);
	const WGPUTextureDimension dim = wgpuTextureGetDimension(imported);
	const uint32_t depth_or_layers = wgpuTextureGetDepthOrArrayLayers(imported);
	const uint32_t layers = dim == WGPUTextureDimension_3D ? 1 : depth_or_layers;
	const uint32_t mipmaps = wgpuTextureGetMipLevelCount(imported);
	const WGPUTextureDimension expected_dim = p_type == TEXTURE_TYPE_1D ? WGPUTextureDimension_1D : (p_type == TEXTURE_TYPE_3D ? WGPUTextureDimension_3D : WGPUTextureDimension_2D);
	if (wgpu_format != _format_to_wgpu(p_format) || dim != expected_dim || layers != p_array_layers || mipmaps != p_mipmaps) {
		wgpuTextureRelease(imported);
		ERR_FAIL_V_MSG(TextureID(), vformat("WebGPU: the browser texture does not match the request (format %d/%d, dimension %d/%d, layers %d/%d, mipmaps %d/%d).",
				int(wgpu_format), int(_format_to_wgpu(p_format)), int(dim), int(expected_dim), layers, p_array_layers, mipmaps, p_mipmaps));
	}
	if (wgpu_format == WGPUTextureFormat_Depth24PlusStencil8 && (wgpuTextureGetUsage(imported) & (WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst))) {
		wgpuTextureRelease(imported);
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: a depth24plus-stencil8 browser texture must not have copy usages.");
	}

	WGPUTextureViewDescriptor view_desc = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	view_desc.format = wgpu_format;
	view_desc.dimension = view_dim;
	view_desc.mipLevelCount = mipmaps;
	view_desc.arrayLayerCount = layers;
	view_desc.aspect = _default_aspect_for_format(p_format);
	WGPUTextureView view = wgpuTextureCreateView(imported, &view_desc);
	if (!view) {
		wgpuTextureRelease(imported);
		ERR_FAIL_V_MSG(TextureID(), "WebGPU: failed to create a view of the browser texture.");
	}

	const WGPUTextureUsage usage = wgpuTextureGetUsage(imported);
	Texture *tex = memnew(Texture);
	tex->is_external = true;
	tex->tex = imported;
	tex->view = view;
	tex->format.format = p_format;
	tex->format.width = wgpuTextureGetWidth(imported);
	tex->format.height = wgpuTextureGetHeight(imported);
	tex->format.depth = dim == WGPUTextureDimension_3D ? depth_or_layers : 1;
	tex->format.array_layers = layers;
	tex->format.mipmaps = mipmaps;
	tex->format.texture_type = p_type;
	tex->format.samples = wgpuTextureGetSampleCount(imported) > 1 ? TEXTURE_SAMPLES_4 : TEXTURE_SAMPLES_1;
	if (usage & WGPUTextureUsage_TextureBinding) {
		tex->format.usage_bits |= TEXTURE_USAGE_SAMPLING_BIT;
	}
	if (usage & WGPUTextureUsage_RenderAttachment) {
		tex->format.usage_bits |= p_depth_stencil ? TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
	}
	if (usage & WGPUTextureUsage_StorageBinding) {
		tex->format.usage_bits |= TEXTURE_USAGE_STORAGE_BIT;
	}
	if (usage & WGPUTextureUsage_CopySrc) {
		tex->format.usage_bits |= TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	}
	if (usage & WGPUTextureUsage_CopyDst) {
		tex->format.usage_bits |= TEXTURE_USAGE_CAN_COPY_TO_BIT | TEXTURE_USAGE_CAN_UPDATE_BIT;
	}
	tex->wgpu_format = wgpu_format;
	tex->view_format = p_format;
	tex->view_dim = view_dim;
	tex->mip_count = mipmaps;
	tex->layer_count = layers;
	tex->usage = usage;
	// alloc_size stays 0: the memory belongs to the page.
	return TextureID(tex);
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

	Texture *shared = memnew(Texture);
	shared->owner = owner;
	shared->format = owner->format;
	shared->wgpu_format = view_wgpu_format;
	shared->view_format = view_rd_format;
	shared->view_dim = owner->view_dim;
	shared->base_mip = 0;
	shared->mip_count = owner->mip_count;
	shared->base_layer = 0;
	shared->layer_count = owner->layer_count;
	shared->usage = owner->usage;
	_set_view_swizzle(shared, p_view);
	shared->alloc_size = 0;

	return _create_shared_view(shared, view_desc);
}

RDD::TextureID RenderingDeviceDriverWebGPU::_create_shared_view(Texture *p_shared, WGPUTextureViewDescriptor p_desc) {
	Texture *owner = p_shared->owner;
	_on_device([=]() mutable {
		ERR_FAIL_NULL(owner->tex);
		_view_usage_for_format(p_desc, owner->tex, wgpuTextureGetFormat(owner->tex));
		WGPUTextureView wgpu_view = p_shared->create_sampled_view(owner->tex, p_desc);
		ERR_FAIL_NULL_MSG(wgpu_view, "WebGPU: failed to create shared texture view.");
		p_shared->tex = owner->tex;
		p_shared->view = wgpu_view;
	});
	if (Thread::is_main_thread() && !p_shared->view) {
		memdelete(p_shared);
		return TextureID();
	}
	return TextureID(p_shared);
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

	Texture *shared = memnew(Texture);
	shared->owner = owner;
	shared->format = owner->format;
	shared->wgpu_format = view_wgpu_format;
	shared->view_format = view_rd_format;
	shared->view_dim = view_dim;
	shared->base_mip = p_mipmap;
	shared->mip_count = p_mipmaps;
	shared->base_layer = base_layer;
	shared->layer_count = layer_count;
	shared->usage = owner->usage;
	_set_view_swizzle(shared, p_view);
	shared->alloc_size = 0;

	return _create_shared_view(shared, view_desc);
}

void RenderingDeviceDriverWebGPU::texture_free(TextureID p_texture) {
	_on_device([=] { _texture_free(p_texture); });
}

void RenderingDeviceDriverWebGPU::_texture_free(TextureID p_texture) {
	ERR_FAIL_COND(!p_texture);
	Texture *tex = reinterpret_cast<Texture *>(uintptr_t(p_texture.id));
	_free_sampled_copy(tex);
	_free_buffer_image(tex);
	_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, tex->view, tex->last_use_generation);
	_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, tex->depth_view, tex->last_use_generation);
	_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, tex->flat_view, tex->last_use_generation);
	for (WGPUTextureView view : tex->layer_views) {
		_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, view, tex->last_use_generation);
	}
	// A deferred creation may have failed before the allocation was counted.
	if (tex->owner == nullptr && tex->tex) {
		if (total_memory_used >= tex->alloc_size) {
			total_memory_used -= tex->alloc_size;
		} else {
			total_memory_used = 0;
		}
		_retire_resource(tex->is_external ? RetiredResource::KIND_EXTERNAL_TEXTURE : RetiredResource::KIND_TEXTURE, tex->tex, tex->last_use_generation);
	}
	memdelete(tex);
}

RDD::TextureSamples RenderingDeviceDriverWebGPU::texture_get_nearest_supported_samples(const TextureFormat &p_format) {
	if (webgpu_sample_count(p_format.samples) == 1) {
		return TEXTURE_SAMPLES_1;
	}
	// Multisampled textures must be attachments and can't be storage textures.
	const uint64_t attachment_bits = TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	if (!(p_format.usage_bits & attachment_bits) || (p_format.usage_bits & TEXTURE_USAGE_STORAGE_BIT) ||
			!(texture_get_usages_supported_by_format(p_format.format, false) & attachment_bits)) {
		return TEXTURE_SAMPLES_1;
	}
	switch (_format_to_wgpu(p_format.format)) {
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA32Float:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGBA32Sint:
			return TEXTURE_SAMPLES_1;
		default:
			return TEXTURE_SAMPLES_4;
	}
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

	const uint32_t mip = tex->base_mip + p_subresource.mipmap;
	const uint32_t w = MAX(1U, tex->format.width >> mip);
	const uint32_t h = MAX(1U, tex->format.height >> mip);
	const uint32_t d = (tex->format.texture_type == TEXTURE_TYPE_3D) ? MAX(1U, tex->format.depth >> mip) : 1U;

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
	} else if (tex->format.format == DATA_FORMAT_D32_SFLOAT_S8_UINT) {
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
	ERR_FAIL_V_MSG(Vector<uint8_t>(), "Cannot get texture data. CPU readable textures are unsupported on WebGPU.");
}

BitField<RDD::TextureUsageBits> RenderingDeviceDriverWebGPU::texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) {
	if (p_cpu_readable) {
		// WebGPU can't map textures, so CPU readable textures are unsupported, as on D3D12.
		return 0;
	}

	WGPUTextureFormat fmt = _format_to_wgpu(p_format);
	if (fmt == WGPUTextureFormat_Undefined) {
		return 0;
	}

	if (fmt == WGPUTextureFormat_Depth24PlusStencil8) {
		return TEXTURE_USAGE_SAMPLING_BIT | TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	}

	BitField<TextureUsageBits> usage = {};
	usage.set_flag(TEXTURE_USAGE_SAMPLING_BIT);
	// WebGPU copies textures into 32-bit float depth, but not buffers.
	if (fmt != WGPUTextureFormat_Depth32Float && fmt != WGPUTextureFormat_Depth32FloatStencil8) {
		usage.set_flag(TEXTURE_USAGE_CAN_UPDATE_BIT);
	}
	usage.set_flag(TEXTURE_USAGE_CAN_COPY_FROM_BIT);
	usage.set_flag(TEXTURE_USAGE_CAN_COPY_TO_BIT);
	usage.set_flag(TEXTURE_USAGE_INPUT_ATTACHMENT_BIT);
	usage.set_flag(TEXTURE_USAGE_TRANSIENT_BIT);
	if (const UnpackedFormat *unpacked = _get_unpacked_format(p_format)) {
		if (unpacked->bits[0] != 16) {
			return TEXTURE_USAGE_SAMPLING_BIT | TEXTURE_USAGE_CAN_UPDATE_BIT | TEXTURE_USAGE_CAN_COPY_FROM_BIT | TEXTURE_USAGE_CAN_COPY_TO_BIT;
		}
		// Half floats can't hold every 16-bit value. Godot imports such images as 32-bit
		// floats when updates are not offered.
		usage.clear_flag(TEXTURE_USAGE_CAN_UPDATE_BIT);
		usage.clear_flag(TEXTURE_USAGE_CAN_COPY_TO_BIT);
		usage.clear_flag(TEXTURE_USAGE_INPUT_ATTACHMENT_BIT);
	}

	// Every storage format can use the buffer path when native access is missing.
	if (_storage_texel_size(fmt)) {
		usage.set_flag(TEXTURE_USAGE_STORAGE_BIT);
	}
	// Shaders access images with atomic operations as buffers.
	if (fmt == WGPUTextureFormat_R32Uint || fmt == WGPUTextureFormat_R32Sint) {
		usage.set_flag(TEXTURE_USAGE_STORAGE_ATOMIC_BIT);
	}
	switch (fmt) {
		case WGPUTextureFormat_RGBA8UnormSrgb:
		case WGPUTextureFormat_BGRA8UnormSrgb:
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
		case WGPUTextureFormat_RGB10A2Uint:
		case WGPUTextureFormat_RGB10A2Unorm:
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
		case WGPUTextureFormat_BGRA8Unorm:
			usage.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
			break;

		case WGPUTextureFormat_R8Snorm:
		case WGPUTextureFormat_RG8Snorm:
		case WGPUTextureFormat_RGBA8Snorm:
			if (features.formats_tier1) {
				usage.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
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
	// Formats stored in a wider physical format cannot share the GPU texture with another RD format.
	if (_get_unpacked_format(owner->format.format) == _get_unpacked_format(p_format)) {
		if (target == owner->wgpu_format) {
			return true;
		}
		for (uint32_t i = 0; i < owner->view_formats.size(); i++) {
			if (owner->view_formats[i] == target) {
				return true;
			}
		}
	}
	if (owner->wgpu_format == WGPUTextureFormat_Depth24PlusStencil8 || target == WGPUTextureFormat_Depth24PlusStencil8) {
		return false; // No raw copies.
	}
	// RD keeps a second texture in p_format and copies through a buffer sized from the owner's
	// logical pixel size, so raw reinterpretation only works when both formats have matching pixel sizes.
	uint32_t owner_bw = 1;
	uint32_t owner_bh = 1;
	uint32_t target_bw = 1;
	uint32_t target_bh = 1;
	get_compressed_image_format_block_dimensions(owner->format.format, owner_bw, owner_bh);
	get_compressed_image_format_block_dimensions(p_format, target_bw, target_bh);
	if (owner_bw == 1 && owner_bh == 1 && target_bw == 1 && target_bh == 1 &&
			get_image_format_pixel_size(owner->format.format) == get_image_format_pixel_size(p_format)) {
		r_raw_reinterpretation = true;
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

	for (SamplerRepeatMode mode : { p_state.repeat_u, p_state.repeat_v, p_state.repeat_w }) {
		// The stock glow sampler requests a transparent black border.
		if (mode == SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER && p_state.border_color != SAMPLER_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK) {
			WARN_PRINT_ONCE("WebGPU: clamp to border is unsupported. Using clamp to edge.");
		}
		if (mode == SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE) {
			WARN_PRINT_ONCE("WebGPU: mirror clamp to edge is unsupported. Using clamp to edge.");
		}
	}
	if (p_state.lod_bias != 0.0f && p_state.max_lod > p_state.min_lod) {
		WARN_PRINT_ONCE("WebGPU: samplers have no LOD bias. Only texture() calls in the fragment stage of spatial shaders apply the viewport's texture mipmap bias.");
	}
	if (p_state.unnormalized_uvw) {
		WARN_PRINT_ONCE("WebGPU: samplers require normalized coordinates.");
	}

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

	Sampler *samp = memnew(Sampler);
	_on_device([=] {
		samp->sampler = wgpuDeviceCreateSampler(device, &desc);
		ERR_FAIL_NULL_MSG(samp->sampler, "WebGPU: failed to create sampler.");
	});
	if (Thread::is_main_thread() && !samp->sampler) {
		memdelete(samp);
		return SamplerID();
	}
	return SamplerID(samp);
}

void RenderingDeviceDriverWebGPU::sampler_free(SamplerID p_sampler) {
	_on_device([=] {
		ERR_FAIL_COND(!p_sampler);
		Sampler *samp = reinterpret_cast<Sampler *>(uintptr_t(p_sampler.id));
		_retire_resource(RetiredResource::KIND_SAMPLER, samp->sampler, samp->last_use_generation);
		memdelete(samp);
	});
}

bool RenderingDeviceDriverWebGPU::sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) {
	WGPUTextureFormat fmt = _format_to_wgpu(p_format);
	if (fmt == WGPUTextureFormat_Undefined) {
		return false;
	}

	if (_integer_or_stencil_format(fmt)) {
		return false;
	}

	switch (fmt) {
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
	_on_device([=] {
		ERR_FAIL_COND(!p_vertex_format);
		VertexFormat *vf = reinterpret_cast<VertexFormat *>(uintptr_t(p_vertex_format.id));
		memdelete(vf);
	});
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
	// No-op: API_TRAIT_HONORS_PIPELINE_BARRIERS is 0; WebGPU orders passes and dispatches automatically.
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
#ifdef THREADS_ENABLED
	if (!Thread::is_main_thread()) {
		_wait_for_queued_uploads();
		return OK;
	}
#endif
	DeviceScope scope(this);
	const Fence *fence = reinterpret_cast<const Fence *>(uintptr_t(p_fence.id));
	if (fence->detached) {
		return OK;
	}

	_register_work_done(fence->generation);
	if (device_lost) {
		ERR_PRINT_ONCE("WebGPU: fence_wait failed because the device was lost.");
		return FAILED;
	}
	if (completed_generation >= fence->generation) {
		return _resolve_readbacks(fence->generation);
	}

	if (!godot_js_webgpu_can_suspend()) {
		// The driver keeps resources by generation, so RD can go on and the next frame waits.
		// With JSPI, a read-back can't be had below a JavaScript frame: the suspension reports it.
		if (!has_jspi || !_needs_readback(fence->generation)) {
			if (held_generation == 0) {
				godot_js_webgpu_hold();
			}
			held_generation = MAX(held_generation, fence->generation);
			return OK;
		}
	}

	// Wait for this fence only, not for later submissions: RD waits for the frame
	// before the one it just submitted, and the CPU and the GPU must overlap.
	awaited_generation = fence->generation;
	if (!godot_js_webgpu_suspend()) {
		awaited_generation = 0;
		ERR_FAIL_V_MSG(FAILED, "WebGPU: could not wait for the fence.");
	}
	if (device_lost) {
		ERR_FAIL_V_MSG(FAILED, "WebGPU: device was lost while waiting on fence.");
	}
	if (completed_generation < fence->generation) {
		ERR_FAIL_V_MSG(FAILED, "WebGPU: fence generation did not complete after wait.");
	}
	return _resolve_readbacks(fence->generation);
}

void RenderingDeviceDriverWebGPU::_queue_readback(Buffer *p_buffer, uint64_t p_offset, uint64_t p_size) {
	// mapAsync wants an 8-aligned offset and a 4-aligned size.
	uint64_t begin = p_offset & ~7ULL;
	uint64_t end = MIN(STEPIFY(p_offset + p_size, 4ULL), p_buffer->alloc_size);
	if (p_buffer->running_readback) {
		// The new read-back replaces the running one, and the GPU buffer still has the old range.
		begin = MIN(begin, p_buffer->running_readback->begin);
		end = MAX(end, p_buffer->running_readback->end);
	}
	// Copies are replayed during submission, so this range belongs to the next generation.
	const uint64_t generation = submitted_generation + 1;
	for (uint32_t i = encoder_readback_start; i < pending_readbacks.size(); i++) {
		PendingReadback &pr = pending_readbacks[i];
		if (pr.buffer == p_buffer && pr.generation == generation) {
			pr.begin = MIN(pr.begin, begin);
			pr.end = MAX(pr.end, end);
			return;
		}
	}
	pending_readbacks.push_back({ p_buffer, begin, end, generation });
}

// Removes the read-backs of the submissions up to a generation from the pending ones.
LocalVector<RenderingDeviceDriverWebGPU::PendingReadback> RenderingDeviceDriverWebGPU::_take_readbacks(uint64_t p_generation) {
	// One range per buffer: a buffer can only be mapped once at a time.
	LocalVector<PendingReadback> ready;
	uint32_t kept = 0;
	for (uint32_t i = 0; i < pending_readbacks.size(); i++) {
		const PendingReadback &pr = pending_readbacks[i];
		if (pr.generation > p_generation) {
			pending_readbacks[kept++] = pr;
			continue;
		}
		bool merged = false;
		for (PendingReadback &r : ready) {
			if (r.buffer == pr.buffer) {
				r.begin = MIN(r.begin, pr.begin);
				r.end = MAX(r.end, pr.end);
				merged = true;
				break;
			}
		}
		if (!merged) {
			ready.push_back(pr);
		}
	}
	pending_readbacks.resize(kept);
	return ready;
}

// Without JSPI, fence_wait can't wait for the data. A copy of it is mapped right after the submission
// and holds the loop, so the frame whose fence_wait covers the submission finds the data in place.
void RenderingDeviceDriverWebGPU::_start_readbacks() {
	const LocalVector<PendingReadback> ready = _take_readbacks(submitted_generation);
	if (ready.is_empty()) {
		return;
	}
	WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device, nullptr);
	for (const PendingReadback &range : ready) {
		WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
		desc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
		desc.size = range.end - range.begin;
		ReadbackContext *ctx = memnew(ReadbackContext);
		ctx->buffer = range.buffer;
		ctx->begin = range.begin;
		ctx->end = range.end;
		ctx->mapped = wgpuDeviceCreateBuffer(device, &desc);
		wgpuCommandEncoderCopyBufferToBuffer(encoder, range.buffer->gpu, range.begin, ctx->mapped, 0, desc.size);
		_drop_readback(range.buffer);
		range.buffer->running_readback = ctx;
	}
	WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
	wgpuCommandEncoderRelease(encoder);
	wgpuQueueSubmit(context_driver->wgpu_queue(), 1, &commands);
	wgpuCommandBufferRelease(commands);

	for (const PendingReadback &range : ready) {
		WGPUBufferMapCallbackInfo cb = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
		cb.mode = WGPUCallbackMode_AllowSpontaneous;
		cb.callback = [](WGPUMapAsyncStatus p_status, WGPUStringView, void *p_ctx, void *) {
			_on_readback_mapped(p_status, static_cast<ReadbackContext *>(p_ctx));
		};
		cb.userdata1 = range.buffer->running_readback;
		godot_js_webgpu_hold();
		wgpuBufferMapAsync(range.buffer->running_readback->mapped, WGPUMapMode_Read, 0, range.end - range.begin, cb);
	}
}

void RenderingDeviceDriverWebGPU::_on_readback_mapped(WGPUMapAsyncStatus p_status, ReadbackContext *p_ctx) {
	if (Buffer *buffer = p_ctx->buffer) {
		buffer->running_readback = nullptr;
		if (p_status == WGPUMapAsyncStatus_Success) {
			wgpuBufferReadMappedRange(p_ctx->mapped, 0, buffer->cpu + p_ctx->begin, p_ctx->end - p_ctx->begin);
		} else {
			ERR_PRINT(vformat("WebGPU: reading back a download buffer failed with status %d.", int(p_status)));
		}
	}
	_destroy_and_release(RetiredResource::KIND_BUFFER, p_ctx->mapped);
	godot_js_webgpu_release();
	memdelete(p_ctx);
}

// The callback of the map then only cleans up.
void RenderingDeviceDriverWebGPU::_drop_readback(Buffer *p_buffer) {
	if (p_buffer->running_readback) {
		p_buffer->running_readback->buffer = nullptr;
		p_buffer->running_readback = nullptr;
	}
}

// Whether RD relies on data from the submissions up to a generation. Timestamps can come later.
bool RenderingDeviceDriverWebGPU::_needs_readback(uint64_t p_generation) const {
	for (const PendingReadback &pr : pending_readbacks) {
		if (pr.generation <= p_generation && !pr.buffer->readback_optional) {
			return true;
		}
	}
	return false;
}

// RD reads a download buffer only after a fence_wait covering the copy, so
// the copy-back lives here: one JSPI suspension maps every pending buffer of
// the awaited submissions. Later submissions keep theirs: mapping waits for
// all GPU work that uses the buffer, and the CPU and the GPU must overlap.
Error RenderingDeviceDriverWebGPU::_resolve_readbacks(uint64_t p_generation) {
	if (!has_jspi || pending_readbacks.is_empty()) {
		return OK;
	}
	if (!_needs_readback(p_generation) && !godot_js_webgpu_can_suspend()) {
		return OK;
	}
	const LocalVector<PendingReadback> ready = _take_readbacks(p_generation);
	const uint32_t count = ready.size();
	if (count == 0) {
		return OK;
	}
	LocalVector<WGPUBuffer> handles;
	LocalVector<uint32_t> ranges;
	LocalVector<uint8_t *> dsts;
	handles.resize(count);
	ranges.resize(count * 2);
	dsts.resize(count);
	for (uint32_t i = 0; i < count; i++) {
		const PendingReadback &pr = ready[i];
		handles[i] = pr.buffer->gpu;
		ranges[i * 2 + 0] = uint32_t(pr.begin);
		ranges[i * 2 + 1] = uint32_t(pr.end - pr.begin);
		dsts[i] = pr.buffer->cpu + pr.begin;
	}
	ERR_FAIL_COND_V_MSG(!godot_js_webgpu_buffers_read(count, handles.ptr(), ranges.ptr(), dsts.ptr()), FAILED, "WebGPU: reading back download buffers failed.");
	return OK;
}

void RenderingDeviceDriverWebGPU::fence_free(FenceID p_fence) {
	_on_device([=] {
		ERR_FAIL_COND(!p_fence);
		Fence *fence = reinterpret_cast<Fence *>(uintptr_t(p_fence.id));
		memdelete(fence);
	});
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

void RenderingDeviceDriverWebGPU::_mark_texture_used(Texture *p_tex) {
	if (!p_tex) {
		return;
	}
	_mark_used(p_tex);
	if (p_tex->owner) {
		_mark_used(p_tex->owner);
	}
}

void RenderingDeviceDriverWebGPU::_record_texture_used_in_batch(Texture *p_tex) {
	if (!p_tex) {
		return;
	}
	Texture *owner = p_tex->owner ? p_tex->owner : p_tex;
	owner->replay_batch = replay_batch;
}

bool RenderingDeviceDriverWebGPU::_is_texture_used_in_batch(Texture *p_tex) const {
	if (!p_tex) {
		return false;
	}
	const Texture *owner = p_tex->owner ? p_tex->owner : p_tex;
	return owner->replay_batch == replay_batch;
}

Error RenderingDeviceDriverWebGPU::_flush_and_reopen_encoder(ReplayState &r_state) {
	_end_compute_pass(r_state);
	if (r_state.encoder) {
		WGPUCommandBuffer cmd_buf = wgpuCommandEncoderFinish(r_state.encoder, nullptr);
		wgpuCommandEncoderRelease(r_state.encoder);
		r_state.encoder = nullptr;
		ERR_FAIL_NULL_V_MSG(cmd_buf, FAILED, "WebGPU: failed to finish command encoder during submission split.");
		_push_ring_flush(r_state.queue);
		wgpuQueueSubmit(r_state.queue, 1, &cmd_buf);
		encoder_readback_start = pending_readbacks.size();
		wgpuCommandBufferRelease(cmd_buf);
	}
	replay_uploaded_ranges.clear();
	replay_batch++;

	r_state.encoder = wgpuDeviceCreateCommandEncoder(device, nullptr);
	ERR_FAIL_NULL_V_MSG(r_state.encoder, FAILED, "WebGPU: failed to reopen command encoder after submission split.");
	return OK;
}

bool RenderingDeviceDriverWebGPU::_get_upload_range(Buffer *p_buf, uint64_t p_offset, uint64_t p_size, UploadedRange &r_range) {
	if (!p_buf || !p_buf->gpu || !p_buf->cpu || p_buf->is_dynamic() || !p_size || p_offset >= p_buf->alloc_size) {
		return false;
	}
	const uint64_t end = p_offset + MIN(p_size, p_buf->alloc_size - p_offset);
	r_range.buffer = p_buf;
	r_range.start = p_offset & ~3ULL;
	r_range.end = MIN(STEPIFY(end, 4ULL), p_buf->alloc_size);
	return r_range.end > r_range.start;
}

void RenderingDeviceDriverWebGPU::_write_upload_range(WGPUQueue p_queue, const UploadedRange &p_range) {
	Buffer *buf = p_range.buffer;
	wgpuQueueWriteBuffer(p_queue, buf->gpu, p_range.start, buf->cpu + p_range.start, size_t(p_range.end - p_range.start));
}

void RenderingDeviceDriverWebGPU::_prewrite_copy_sources(WGPUQueue p_queue, VectorView<CommandBufferID> p_cmd_buffers) {
	gpu_written_buffers.clear();
	auto exclude = [&](Buffer *p_buf) {
		if (p_buf && p_buf->cpu && !p_buf->is_dynamic() && !gpu_written_buffers.has(p_buf)) {
			gpu_written_buffers.push_back(p_buf);
		}
	};
	auto collect = [&](Buffer *p_buf, uint64_t p_offset, uint64_t p_size) {
		UploadedRange range;
		if (!_get_upload_range(p_buf, p_offset, p_size, range)) {
			return;
		}
		// A new region can bridge several previously separate runs.
		for (uint32_t i = 0; i < prewritten_ranges.size();) {
			const UploadedRange &other = prewritten_ranges[i];
			if (other.buffer != p_buf || other.start > range.end + 4096 || range.start > other.end + 4096) {
				i++;
				continue;
			}
			range.start = MIN(range.start, other.start);
			range.end = MAX(range.end, other.end);
			prewritten_ranges.remove_at_unordered(i);
		}
		prewritten_ranges.push_back(range);
	};

	using CmdType = WebGPUCommandList::CmdType;
	for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
		const WebGPUCommandList *list = reinterpret_cast<const WebGPUCommandList *>(uintptr_t(p_cmd_buffers[i].id));
		if (!list) {
			continue;
		}
		for (const WebGPUCommandList::Cmd &cmd : list->cmds) {
			switch (cmd.type) {
				case CmdType::CLEAR_BUFFER:
					exclude(reinterpret_cast<Buffer *>(uintptr_t(cmd.clear_buffer.buffer.id)));
					break;
				case CmdType::COPY_TEXTURE_TO_BUFFER:
					exclude(reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer_texture.buffer.id)));
					break;
				case CmdType::COPY_BUFFER: {
					exclude(reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer.dst_buffer.id)));
					Buffer *src = reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer.src_buffer.id));
					const BufferCopyRegion *regions = list->get_array<BufferCopyRegion>(cmd.data_offset);
					for (uint32_t r = 0; r < cmd.data_count; r++) {
						collect(src, regions[r].src_offset, regions[r].size);
					}
				} break;
				case CmdType::COPY_BUFFER_TO_TEXTURE: {
					Buffer *src = reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer_texture.buffer.id));
					Texture *tex = reinterpret_cast<Texture *>(uintptr_t(cmd.copy_buffer_texture.texture.id));
					if (!src || !src->cpu || src->is_dynamic() || !tex || !tex->tex) {
						break;
					}
					const BufferTextureCopyRegion *regions = list->get_array<BufferTextureCopyRegion>(cmd.data_offset);
					for (uint32_t r = 0; r < cmd.data_count; r++) {
						const BufferTextureCopyRegion &reg = regions[r];
						WGPUTexelCopyBufferInfo info = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
						WGPUExtent3D size = WGPU_EXTENT_3D_INIT;
						collect(src, reg.buffer_offset, _copy_layout(tex, reg, _aspect_enum_to_wgpu(reg.texture_subresource.aspect), info, size));
					}
				} break;
				case CmdType::BIND_RENDER_UNIFORM_SETS:
				case CmdType::BIND_COMPUTE_UNIFORM_SETS: {
					const UniformSetID *sets = list->get_array<UniformSetID>(cmd.data_offset);
					for (uint32_t s = 0; s < cmd.data_count; s++) {
						const UniformSet *set = reinterpret_cast<const UniformSet *>(uintptr_t(sets[s].id));
						if (set) {
							for (const UniformSet::Binding &binding : set->bindings) {
								if (binding.writable) {
									exclude(binding.buffer);
								}
							}
						}
					}
				} break;
				default:
					break;
			}
		}
	}
	for (uint32_t i = prewritten_ranges.size(); i > 0; i--) {
		const UploadedRange &range = prewritten_ranges[i - 1];
		if (gpu_written_buffers.has(range.buffer)) {
			prewritten_ranges.remove_at_unordered(i - 1);
		} else {
			_write_upload_range(p_queue, range);
			_mark_used(range.buffer);
		}
	}
}

Error RenderingDeviceDriverWebGPU::_upload_cpu_buffer_range(ReplayState &r_state, Buffer *p_buf, uint64_t p_offset, uint64_t p_size) {
	UploadedRange range;
	if (r_state.writes || !_get_upload_range(p_buf, p_offset, p_size, range)) {
		return OK;
	}
	const uint64_t aligned_start = range.start;
	const uint64_t aligned_end = range.end;
	// These sources stay unchanged through synchronous replay, including encoder splits.
	for (const UploadedRange &ur : prewritten_ranges) {
		if (ur.buffer == p_buf && ur.start <= aligned_start && ur.end >= aligned_end) {
			_mark_used(p_buf);
			return OK;
		}
	}

	bool overlaps = false;
	for (uint32_t i = 0; i < replay_uploaded_ranges.size(); i++) {
		const UploadedRange &ur = replay_uploaded_ranges[i];
		if (ur.buffer == p_buf && ur.start < aligned_end && aligned_start < ur.end) {
			overlaps = true;
			break;
		}
	}

	if (overlaps) {
		if (!r_state.pass_encoder) {
			Error err = _flush_and_reopen_encoder(r_state);
			if (err != OK) {
				return err;
			}
		} else {
			// Inside an active render pass during synchronous replay, CPU memory has not changed
			// since the earlier upload in this submission. If the existing upload already covers
			// this range, skip re-uploading; otherwise writeBuffer still runs before the pass.
			for (uint32_t i = 0; i < replay_uploaded_ranges.size(); i++) {
				const UploadedRange &ur = replay_uploaded_ranges[i];
				if (ur.buffer == p_buf && ur.start <= aligned_start && ur.end >= aligned_end) {
					_mark_used(p_buf);
					return OK;
				}
			}
		}
	}

	_write_upload_range(r_state.queue, range);
	replay_uploaded_ranges.push_back(range);
	_mark_used(p_buf);
	return OK;
}

void RenderingDeviceDriverWebGPU::_upload_dirty_persistent_buffers(WGPUQueue p_queue) {
	for (uint32_t i = 0; i < persistent_buffers.size(); i++) {
		Buffer *buf = persistent_buffers[i];
		if (!buf || !buf->cpu) {
			continue;
		}
		for (uint32_t s = 0; s < buf->slice_count; s++) {
			if (buf->dirty_size[s] == 0) {
				continue;
			}
			const uint64_t slice_off = uint64_t(s) * buf->slice_stride;
			wgpuQueueWriteBuffer(p_queue, buf->gpu, slice_off, buf->cpu + slice_off, size_t(STEPIFY(buf->dirty_size[s], 4ULL)));
			buf->dirty_size[s] = 0;
			_mark_used(buf);
		}
	}
}

WGPUTextureView RenderingDeviceDriverWebGPU::_acquire_swap_chain_view(SwapChain *p_swap_chain) {
	if (!p_swap_chain || !p_swap_chain->wgpu_surface) {
		return nullptr;
	}
	for (uint32_t i = 0; i < replay_acquired_swap_chains.size(); i++) {
		if (replay_acquired_swap_chains[i].swap_chain == p_swap_chain) {
			return replay_acquired_swap_chains[i].view;
		}
	}

	replay_acquired_swap_chains.push_back({});
	AcquiredSwapChain &acq = replay_acquired_swap_chains[replay_acquired_swap_chains.size() - 1];
	acq.swap_chain = p_swap_chain;
	if (p_swap_chain->configuration_pending) {
		_swap_chain_configure(p_swap_chain);
	}
	WGPUSurfaceTexture surface_tex = WGPU_SURFACE_TEXTURE_INIT;
	wgpuSurfaceGetCurrentTexture(p_swap_chain->wgpu_surface, &surface_tex);
	const bool ok_status = (surface_tex.status == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
			surface_tex.status == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal);
	if (!ok_status || !surface_tex.texture) {
		if (surface_tex.texture) {
			wgpuTextureRelease(surface_tex.texture);
		}
		if (context_driver) {
			context_driver->surface_set_needs_resize(p_swap_chain->surface_id, true);
		}
		return nullptr;
	}

	WGPUTextureView view = wgpuTextureCreateView(surface_tex.texture, nullptr);
	if (!view) {
		wgpuTextureRelease(surface_tex.texture);
		if (context_driver) {
			context_driver->surface_set_needs_resize(p_swap_chain->surface_id, true);
		}
		return nullptr;
	}

	acq.texture = surface_tex.texture;
	acq.view = view;
	return view;
}

void RenderingDeviceDriverWebGPU::_release_acquired_swap_chains() {
	for (uint32_t i = 0; i < replay_acquired_swap_chains.size(); i++) {
		if (replay_acquired_swap_chains[i].view) {
			wgpuTextureViewRelease(replay_acquired_swap_chains[i].view);
		}
		if (replay_acquired_swap_chains[i].texture) {
			wgpuTextureRelease(replay_acquired_swap_chains[i].texture);
		}
	}
	replay_acquired_swap_chains.clear();
}

static WGPULoadOp _resolve_load_op(RDD::AttachmentLoadOp p_op, bool p_is_first_use, bool p_covers_attachment) {
	// Load operations only apply to the render area, but WebGPU has none: the rest has to be kept.
	if (!p_is_first_use || !p_covers_attachment) {
		return WGPULoadOp_Load;
	}
	switch (p_op) {
		case RDD::ATTACHMENT_LOAD_OP_LOAD:
			return WGPULoadOp_Load;
		case RDD::ATTACHMENT_LOAD_OP_CLEAR:
		case RDD::ATTACHMENT_LOAD_OP_DONT_CARE:
		default:
			return WGPULoadOp_Clear;
	}
}

static WGPUStoreOp _resolve_store_op(RDD::AttachmentStoreOp p_op, bool p_is_last_use) {
	if (!p_is_last_use) {
		return WGPUStoreOp_Store;
	}
	switch (p_op) {
		case RDD::ATTACHMENT_STORE_OP_STORE:
			return WGPUStoreOp_Store;
		case RDD::ATTACHMENT_STORE_OP_DONT_CARE:
		default:
			return WGPUStoreOp_Discard;
	}
}

static void _clamp_rect_to_fb(const Rect2i &p_rect, uint32_t p_fb_width, uint32_t p_fb_height, uint32_t &r_x, uint32_t &r_y, uint32_t &r_w, uint32_t &r_h) {
	const int32_t x0 = CLAMP(p_rect.position.x, 0, int32_t(p_fb_width));
	const int32_t y0 = CLAMP(p_rect.position.y, 0, int32_t(p_fb_height));
	const int32_t x1 = CLAMP(p_rect.position.x + p_rect.size.x, x0, int32_t(p_fb_width));
	const int32_t y1 = CLAMP(p_rect.position.y + p_rect.size.y, y0, int32_t(p_fb_height));
	r_x = uint32_t(x0);
	r_y = uint32_t(y0);
	r_w = uint32_t(x1 - x0);
	r_h = uint32_t(y1 - y0);
}

// An emulated multiview pass draws each view into its own layer of the attachments.
bool RenderingDeviceDriverWebGPU::_subpass_has_attachments(const RenderPass &p_render_pass, const Subpass &p_subpass) {
	const uint32_t attachment_count = p_render_pass.attachments.size();
	for (const AttachmentReference &ref : p_subpass.color_references) {
		if (ref.attachment < attachment_count) {
			return true;
		}
	}
	return p_subpass.depth_stencil_reference.attachment < attachment_count;
}

WGPUTextureView RenderingDeviceDriverWebGPU::_framebuffer_get_unused_target(Framebuffer *p_framebuffer) {
	if (p_framebuffer->unused_target && wgpuTextureGetSampleCount(p_framebuffer->unused_target) != p_framebuffer->unused_target_samples) {
		_framebuffer_free_unused_target(p_framebuffer);
	}
	if (!p_framebuffer->unused_target) {
		WGPUTextureDescriptor desc = WGPU_TEXTURE_DESCRIPTOR_INIT;
		desc.usage = WGPUTextureUsage_RenderAttachment;
		desc.dimension = WGPUTextureDimension_2D;
		desc.size = { MAX(1U, p_framebuffer->width), MAX(1U, p_framebuffer->height), 1 };
		desc.format = UNUSED_TARGET_FORMAT;
		desc.sampleCount = p_framebuffer->unused_target_samples;
		p_framebuffer->unused_target = wgpuDeviceCreateTexture(device, &desc);
		ERR_FAIL_NULL_V(p_framebuffer->unused_target, nullptr);
		p_framebuffer->unused_target_view = wgpuTextureCreateView(p_framebuffer->unused_target, nullptr);
	}
	p_framebuffer->unused_target_last_use_generation = submitted_generation + 1;
	return p_framebuffer->unused_target_view;
}

void RenderingDeviceDriverWebGPU::_framebuffer_free_unused_target(Framebuffer *p_framebuffer) {
	_retire_resource(RetiredResource::KIND_TEXTURE_VIEW, p_framebuffer->unused_target_view, p_framebuffer->unused_target_last_use_generation);
	_retire_resource(RetiredResource::KIND_TEXTURE, p_framebuffer->unused_target, p_framebuffer->unused_target_last_use_generation);
	p_framebuffer->unused_target_view = nullptr;
	p_framebuffer->unused_target = nullptr;
}

// A 2D view of one layer of an array view.
WGPUTextureView RenderingDeviceDriverWebGPU::_create_layer_view(const Texture *p_tex, uint32_t p_layer, uint32_t p_mip_count, bool p_sampled) const {
	WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
	vd.dimension = WGPUTextureViewDimension_2D;
	vd.baseMipLevel = p_tex->base_mip;
	vd.mipLevelCount = p_mip_count;
	vd.baseArrayLayer = p_tex->base_layer + p_layer;
	vd.arrayLayerCount = 1;
	if (p_sampled && _wgpu_format_has_stencil(p_tex->wgpu_format) && _wgpu_format_has_depth(p_tex->wgpu_format)) {
		// Sampling a depth-stencil texture needs a single aspect, and its format follows the aspect.
		vd.aspect = WGPUTextureAspect_DepthOnly;
	} else {
		vd.format = _format_to_wgpu(p_tex->view_format);
		_view_usage_for_format(vd, p_tex->tex, wgpuTextureGetFormat(p_tex->tex));
	}
	return p_sampled ? p_tex->create_sampled_view(p_tex->tex, vd) : wgpuTextureCreateView(p_tex->tex, &vd);
}

WGPUTextureView RenderingDeviceDriverWebGPU::_attachment_view(Texture *p_tex, const ReplayState &p_state) {
	const uint32_t view_count = p_state.render_pass->view_count;
	if (view_count <= 1 && !(features.component_swizzle && p_tex->needs_shader_swizzle)) {
		return p_tex->view;
	}
	ERR_FAIL_COND_V(p_state.view_index >= p_tex->layer_count, p_tex->view);
	if (p_tex->layer_views.is_empty()) {
		p_tex->layer_views.resize(p_tex->layer_count);
		for (WGPUTextureView &v : p_tex->layer_views) {
			v = nullptr;
		}
	}
	WGPUTextureView &view = p_tex->layer_views[p_state.view_index];
	if (!view) {
		view = _create_layer_view(p_tex, p_state.view_index, 1, false);
	}
	return view;
}

static void _write_push_constants(const WebGPUCommandList &p_cmd_list, const WebGPUCommandList::Cmd &p_cmd, LocalVector<uint8_t> &r_data) {
	const uint32_t offset = p_cmd.push_constants.first_index * 4U;
	const uint32_t size = p_cmd.data_count * 4U;
	const uint32_t old_size = r_data.size();
	if (old_size < offset + size) {
		r_data.resize(offset + size);
		memset(r_data.ptr() + old_size, 0, offset + size - old_size);
	}
	memcpy(r_data.ptr() + offset, p_cmd_list.get_array<uint32_t>(p_cmd.data_offset), size);
}

// Looks ahead at the draws of the subpass that is about to begin, for what WebGPU can only do
// before a pass: fill the depth float copies, find the images to move to buffers and choose the
// sample count of a pass without attachments.
void RenderingDeviceDriverWebGPU::_scan_subpass(ReplayState &r_state) {
	uint32_t *sample_count = nullptr;
	if (!_subpass_has_attachments(*r_state.render_pass, r_state.render_pass->subpasses[r_state.subpass_index])) {
		sample_count = &r_state.framebuffer->unused_target_samples;
	}
	r_state.buffer_images.clear();

	const WebGPUCommandList &cmd_list = *r_state.cmd_list;
	const Pipeline *pipeline = r_state.render_pipeline;
	const UniformSet *sets[ReplayState::MAX_BIND_GROUPS];
	for (uint32_t g = 0; g < ReplayState::MAX_BIND_GROUPS; g++) {
		sets[g] = r_state.render_sets[g].set;
	}
	replay_scan_push_constants = r_state.push_constants_data;

	bool changed = true;
	bool subpass_ended = false;
	for (uint32_t i = r_state.cmd_index; i < cmd_list.cmds.size() && !subpass_ended; i++) {
		const WebGPUCommandList::Cmd &cmd = cmd_list.cmds[i];
		switch (cmd.type) {
			case WebGPUCommandList::CmdType::BEGIN_RENDER_PASS:
			case WebGPUCommandList::CmdType::NEXT_RENDER_SUBPASS:
			case WebGPUCommandList::CmdType::END_RENDER_PASS: {
				subpass_ended = i != r_state.cmd_index;
			} break;

			case WebGPUCommandList::CmdType::BIND_RENDER_PIPELINE: {
				pipeline = reinterpret_cast<const Pipeline *>(uintptr_t(cmd.bind_pipeline.pipeline.id));
				changed = true;
			} break;

			case WebGPUCommandList::CmdType::BIND_RENDER_UNIFORM_SETS: {
				const UniformSetID *ids = cmd_list.get_array<UniformSetID>(cmd.data_offset);
				for (uint32_t s = 0; s < cmd.bind_uniform_sets.set_count; s++) {
					const uint32_t group = cmd.bind_uniform_sets.first_set_index + s;
					if (group < ReplayState::MAX_BIND_GROUPS) {
						sets[group] = s < cmd.data_count ? reinterpret_cast<const UniformSet *>(uintptr_t(ids[s].id)) : nullptr;
					}
				}
				changed = true;
			} break;

			case WebGPUCommandList::CmdType::BIND_PUSH_CONSTANTS: {
				if (cmd.data_count > 0) {
					_write_push_constants(cmd_list, cmd, replay_scan_push_constants);
					changed = true;
				}
			} break;

			case WebGPUCommandList::CmdType::DRAW:
			case WebGPUCommandList::CmdType::DRAW_INDEXED:
			case WebGPUCommandList::CmdType::DRAW_INDIRECT:
			case WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT:
			case WebGPUCommandList::CmdType::DRAW_INDIRECT_COUNT:
			case WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT_COUNT: {
				if (changed && pipeline && pipeline->shader) {
					_request_sampled_copies(pipeline, sets, replay_scan_push_constants);
					_buffer_images_collect(r_state, pipeline->shader, sets);
					if (sample_count) {
						*sample_count = pipeline->sample_count;
						sample_count = nullptr; // All pipelines of a subpass have the same.
					}
				}
				changed = false;
			} break;

			default:
				break;
		}
	}
	_fill_sampled_copies(r_state);
}

void RenderingDeviceDriverWebGPU::_begin_subpass(ReplayState &r_state, const AttachmentClear *p_clear_overrides, uint32_t p_clear_override_count) {
	r_state.skip_render_pass = false;
	r_state.subpass_depth_read_only = false;
	r_state.subpass_stencil_read_only = false;
	r_state.active_wgpu_render_pipeline = nullptr;
	r_state.render_pipeline_dirty = true;
	r_state.render_sets_dirty_mask = 0xFFFFFFFFU;
	r_state.push_constants_dirty = true;
	ERR_FAIL_NULL(r_state.encoder);
	ERR_FAIL_NULL(r_state.render_pass);
	ERR_FAIL_NULL(r_state.framebuffer);
	ERR_FAIL_COND(r_state.subpass_index >= r_state.render_pass->subpasses.size());

	const RenderPass *rp = r_state.render_pass;
	Framebuffer *fb = r_state.framebuffer;
	const Subpass &sp = rp->subpasses[r_state.subpass_index];

	uint32_t rx = 0, ry = 0, rw = 0, rh = 0;
	_clamp_rect_to_fb(r_state.render_area, fb->width, fb->height, rx, ry, rw, rh);
	const Rect2i area(rx, ry, rw, rh);
	for (const RenderPass::InitialClear &clear : rp->initial_clears[r_state.subpass_index]) {
		if (clear.resolve_only && rw == fb->width && rh == fb->height) {
			continue;
		}
		_begin_attachment_pass(r_state, clear.target, area, nullptr, 0, true);
		if (r_state.skip_render_pass) {
			return;
		}
		if (r_state.pass_encoder) {
			wgpuRenderPassEncoderEnd(r_state.pass_encoder);
			wgpuRenderPassEncoderRelease(r_state.pass_encoder);
			r_state.pass_encoder = nullptr;
		}
	}
	_begin_attachment_pass(r_state, sp, area, p_clear_overrides, p_clear_override_count, false);
}

void RenderingDeviceDriverWebGPU::_begin_attachment_pass(ReplayState &r_state, const Subpass &p_subpass, const Rect2i &p_area, const AttachmentClear *p_clear_overrides, uint32_t p_clear_override_count, bool p_initial_clear) {
	const Subpass &sp = p_subpass;
	const RenderPass *rp = r_state.render_pass;
	Framebuffer *fb = r_state.framebuffer;
	const uint32_t rw = p_area.size.x;
	const uint32_t rh = p_area.size.y;
	const bool covers_attachments = rw == fb->width && rh == fb->height;
	replay_area_clears.clear();

	replay_color_attachments.clear();
	replay_color_attachments.resize(sp.color_references.size());

	for (uint32_t i = 0; i < sp.color_references.size(); i++) {
		WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
		const AttachmentReference &ref = sp.color_references[i];
		if (ref.attachment == AttachmentReference::UNUSED || ref.attachment >= fb->attachments.size() || ref.attachment >= rp->attachments.size()) {
			// Null view emits `undefined` in emdawnwebgpu for sparse color attachments.
			replay_color_attachments[i] = ca;
			continue;
		}

		Texture *tex = fb->attachments[ref.attachment];
		if (!tex) {
			replay_color_attachments[i] = ca;
			continue;
		}

		if (tex->is_swap_chain_image) {
			ca.view = _acquire_swap_chain_view(tex->swap_chain);
			if (!ca.view) {
				r_state.skip_render_pass = true;
				return;
			}
		} else {
			ca.view = _attachment_view(tex, r_state);
			if (tex->view_dim == WGPUTextureViewDimension_3D) {
				ca.depthSlice = 0;
			}
			_mark_texture_used(tex);
			_record_texture_used_in_batch(tex);
		}

		const Attachment &att = rp->attachments[ref.attachment];
		const bool is_first = (rp->first_use_subpass[ref.attachment] == r_state.subpass_index);
		const bool is_last = !p_initial_clear && (rp->last_use_subpass[ref.attachment] == r_state.subpass_index);
		ca.loadOp = _resolve_load_op(att.load_op, is_first, covers_attachments && (!p_initial_clear || att.load_op == ATTACHMENT_LOAD_OP_CLEAR));
		ca.storeOp = _resolve_store_op(att.store_op, is_last);

		if (ref.attachment < replay_clear_values.size()) {
			const Color &c = replay_clear_values[ref.attachment].color;
			ca.clearValue = _clear_value(att.format, c);
		} else {
			ca.clearValue = { 0.0, 0.0, 0.0, 0.0 };
		}
		for (uint32_t ov = 0; ov < p_clear_override_count; ov++) {
			const AttachmentClear &ac = p_clear_overrides[ov];
			if (ac.aspect.has_flag(TEXTURE_ASPECT_COLOR_BIT) && ac.color_attachment == i) {
				ca.loadOp = WGPULoadOp_Clear;
				ca.clearValue = _clear_value(att.format, ac.value.color);
			}
		}

		if (is_first && !covers_attachments && ca.loadOp == WGPULoadOp_Load && att.load_op == ATTACHMENT_LOAD_OP_CLEAR && ref.attachment < replay_clear_values.size()) {
			AttachmentClear clear;
			clear.aspect = TEXTURE_ASPECT_COLOR_BIT;
			clear.color_attachment = i;
			clear.value = replay_clear_values[ref.attachment];
			replay_area_clears.push_back(clear);
		}

		if (i < sp.resolve_references.size()) {
			const AttachmentReference &res_ref = sp.resolve_references[i];
			if (res_ref.attachment != AttachmentReference::UNUSED && res_ref.attachment < fb->attachments.size()) {
				Texture *res_tex = fb->attachments[res_ref.attachment];
				if (res_tex) {
					if (res_tex->is_swap_chain_image) {
						ca.resolveTarget = _acquire_swap_chain_view(res_tex->swap_chain);
						if (!ca.resolveTarget) {
							r_state.skip_render_pass = true;
							return;
						}
					} else {
						ca.resolveTarget = _attachment_view(res_tex, r_state);
						_mark_texture_used(res_tex);
						_record_texture_used_in_batch(res_tex);
					}
				}
			}
		}

		replay_color_attachments[i] = ca;
	}

	WGPURenderPassDepthStencilAttachment dsa = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
	bool has_ds = false;
	Texture *depth_written = nullptr;
	const AttachmentReference &ds_ref = sp.depth_stencil_reference;
	if (ds_ref.attachment != AttachmentReference::UNUSED && ds_ref.attachment < fb->attachments.size() && ds_ref.attachment < rp->attachments.size()) {
		Texture *ds_tex = fb->attachments[ds_ref.attachment];
		if (ds_tex && ds_tex->view) {
			const Attachment &att = rp->attachments[ds_ref.attachment];
			const bool has_depth = _wgpu_format_has_depth(ds_tex->wgpu_format);
			const bool has_stencil = _wgpu_format_has_stencil(ds_tex->wgpu_format);
			const bool is_read_only = (ds_ref.layout == TEXTURE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
			const bool is_first = (rp->first_use_subpass[ds_ref.attachment] == r_state.subpass_index);
			const bool is_last = !p_initial_clear && (rp->last_use_subpass[ds_ref.attachment] == r_state.subpass_index);

			dsa.view = _attachment_view(ds_tex, r_state);
			if (has_depth) {
				r_state.subpass_depth_read_only = is_read_only;
				if (is_read_only) {
					dsa.depthReadOnly = true;
					dsa.depthLoadOp = WGPULoadOp_Undefined;
					dsa.depthStoreOp = WGPUStoreOp_Undefined;
				} else {
					dsa.depthReadOnly = false;
					dsa.depthLoadOp = _resolve_load_op(att.load_op, is_first, covers_attachments && (!p_initial_clear || att.load_op == ATTACHMENT_LOAD_OP_CLEAR));
					dsa.depthStoreOp = _resolve_store_op(att.store_op, is_last);
					float depth_val = (ds_ref.attachment < replay_clear_values.size()) ? replay_clear_values[ds_ref.attachment].depth : 0.0f;
					dsa.depthClearValue = CLAMP(depth_val, 0.0f, 1.0f);
				}
			}
			if (has_stencil) {
				r_state.subpass_stencil_read_only = is_read_only;
				if (is_read_only) {
					dsa.stencilReadOnly = true;
					dsa.stencilLoadOp = WGPULoadOp_Undefined;
					dsa.stencilStoreOp = WGPUStoreOp_Undefined;
				} else {
					dsa.stencilReadOnly = false;
					dsa.stencilLoadOp = _resolve_load_op(att.stencil_load_op, is_first, covers_attachments && (!p_initial_clear || att.stencil_load_op == ATTACHMENT_LOAD_OP_CLEAR));
					dsa.stencilStoreOp = _resolve_store_op(att.stencil_store_op, is_last);
					dsa.stencilClearValue = (ds_ref.attachment < replay_clear_values.size()) ? replay_clear_values[ds_ref.attachment].stencil : 0U;
				}
			}

			for (uint32_t ov = 0; ov < p_clear_override_count; ov++) {
				const AttachmentClear &ac = p_clear_overrides[ov];
				if (ac.aspect.has_flag(TEXTURE_ASPECT_DEPTH_BIT) && has_depth && !dsa.depthReadOnly) {
					dsa.depthLoadOp = WGPULoadOp_Clear;
					dsa.depthClearValue = CLAMP(ac.value.depth, 0.0f, 1.0f);
				}
				if (ac.aspect.has_flag(TEXTURE_ASPECT_STENCIL_BIT) && has_stencil && !dsa.stencilReadOnly) {
					dsa.stencilLoadOp = WGPULoadOp_Clear;
					dsa.stencilClearValue = ac.value.stencil;
				}
			}

			if (is_first && !covers_attachments && ds_ref.attachment < replay_clear_values.size()) {
				AttachmentClear clear;
				if (has_depth && dsa.depthLoadOp == WGPULoadOp_Load && att.load_op == ATTACHMENT_LOAD_OP_CLEAR) {
					clear.aspect.set_flag(TEXTURE_ASPECT_DEPTH_BIT);
				}
				if (has_stencil && dsa.stencilLoadOp == WGPULoadOp_Load && att.stencil_load_op == ATTACHMENT_LOAD_OP_CLEAR) {
					clear.aspect.set_flag(TEXTURE_ASPECT_STENCIL_BIT);
				}
				if (!clear.aspect.is_empty()) {
					clear.value = replay_clear_values[ds_ref.attachment];
					replay_area_clears.push_back(clear);
				}
			}

			_mark_texture_used(ds_tex);
			_record_texture_used_in_batch(ds_tex);
			has_ds = true;
			if (has_depth && !dsa.depthReadOnly) {
				depth_written = ds_tex;
			}
		}
	}

	if (!p_initial_clear) {
		_scan_subpass(r_state);
	}

	if (!_subpass_has_attachments(*rp, sp)) {
		WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
		ca.view = _framebuffer_get_unused_target(fb);
		ERR_FAIL_NULL(ca.view);
		ca.loadOp = WGPULoadOp_Clear;
		ca.storeOp = WGPUStoreOp_Discard;
		replay_color_attachments.clear();
		replay_color_attachments.push_back(ca);
	}

	WGPURenderPassDescriptor rp_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
	rp_desc.colorAttachmentCount = replay_color_attachments.size();
	rp_desc.colorAttachments = replay_color_attachments.is_empty() ? nullptr : replay_color_attachments.ptr();
	rp_desc.depthStencilAttachment = has_ds ? &dsa : nullptr;

	if ((!features.component_swizzle || !features.float32_filterable) && !sampled_copies.is_empty()) {
		auto mark_written = [&](const AttachmentReference &p_ref) {
			if (p_ref.attachment < fb->attachments.size() && fb->attachments[p_ref.attachment]) {
				_mark_sampled_copies_dirty(fb->attachments[p_ref.attachment]);
			}
		};
		for (const AttachmentReference &ref : sp.color_references) {
			mark_written(ref);
		}
		for (const AttachmentReference &ref : sp.resolve_references) {
			mark_written(ref);
		}
	}
	if (depth_written) {
		_mark_sampled_copies_dirty(depth_written);
	}
	if (!p_initial_clear) {
		_buffer_images_copy(r_state, true);
	}
	r_state.bound_blend_constant = {};
	r_state.bound_stencil_reference = 0;
	for (ReplayState::BoundGroup &bound : r_state.render_groups) {
		bound.group = nullptr;
	}
	r_state.pass_encoder = wgpuCommandEncoderBeginRenderPass(r_state.encoder, &rp_desc);
	ERR_FAIL_NULL_MSG(r_state.pass_encoder, "WebGPU: wgpuCommandEncoderBeginRenderPass failed.");

	const Rect2i &area = p_area;
	if (p_initial_clear) {
		_replay_clear_attachments(r_state, replay_area_clears.ptr(), replay_area_clears.size(), &area, rw && rh ? 1 : 0, &sp);
		return;
	}
	if (!r_state.has_viewport && rw && rh) {
		r_state.current_viewport = area;
		r_state.has_viewport = true;
	}
	if (!r_state.has_scissor && rw && rh) {
		r_state.current_scissor = area;
		r_state.has_scissor = true;
	}
	if (r_state.has_viewport) {
		_apply_viewport(r_state);
	}
	if (r_state.has_scissor) {
		_apply_scissor(r_state);
	}
	if (r_state.has_blend_constants && r_state.render_pipeline && !r_state.render_pipeline->has_static_blend_constant && r_state.render_pipeline->uses_blend_constant) {
		_set_blend_constant(r_state, r_state.blend_constant);
	}
	if (r_state.has_stencil_reference) {
		_set_stencil_reference(r_state, r_state.stencil_reference);
	}
	for (uint32_t b = 0; b < r_state.vertex_count; b++) {
		_apply_vertex_buffer(r_state, b);
	}
	if (r_state.index.buffer) {
		_apply_index_buffer(r_state);
	}
	_replay_clear_attachments(r_state, replay_area_clears.ptr(), replay_area_clears.size(), &area, rw && rh ? 1 : 0);
}

void RenderingDeviceDriverWebGPU::_end_subpass(ReplayState &r_state) {
	if (r_state.pass_encoder) {
		wgpuRenderPassEncoderEnd(r_state.pass_encoder);
		wgpuRenderPassEncoderRelease(r_state.pass_encoder);
		r_state.pass_encoder = nullptr;
		_buffer_images_copy(r_state, false);
	}
	r_state.active_wgpu_render_pipeline = nullptr;
	r_state.render_pipeline_dirty = true;
	r_state.render_sets_dirty_mask = 0xFFFFFFFFU;
	r_state.push_constants_dirty = true;
}

void RenderingDeviceDriverWebGPU::_end_compute_pass(ReplayState &r_state) {
	if (r_state.compute_encoder) {
		wgpuComputePassEncoderEnd(r_state.compute_encoder);
		wgpuComputePassEncoderRelease(r_state.compute_encoder);
		r_state.compute_encoder = nullptr;
		_buffer_images_copy(r_state, false);
	}
	r_state.active_wgpu_compute_pipeline = nullptr;
	r_state.compute_pipeline_dirty = true;
	r_state.compute_sets_dirty_mask = 0xFFFFFFFFU;
	r_state.push_constants_dirty = true;
}

Error RenderingDeviceDriverWebGPU::_upload_uniform_set_buffers(ReplayState &r_state, UniformSet *p_set) {
	if (!p_set) {
		return OK;
	}
	for (uint32_t i = 0; i < p_set->bindings.size(); i++) {
		const UniformSet::Binding &b = p_set->bindings[i];
		if (b.buffer && b.buffer->cpu && !b.buffer->is_dynamic()) {
			Error err = _upload_cpu_buffer_range(r_state, b.buffer, 0, b.buffer->alloc_size);
			if (err != OK) {
				return err;
			}
		}
	}
	return OK;
}

bool RenderingDeviceDriverWebGPU::ReplayState::BoundGroup::update(WGPUBindGroup p_group, uint32_t p_count, const uint32_t *p_offsets) {
	if (p_count > std::size(offsets)) {
		group = nullptr;
		return true;
	}
	if (group && group == p_group && count == p_count && (!count || memcmp(offsets, p_offsets, count * sizeof(uint32_t)) == 0)) {
		return false;
	}
	group = p_group;
	count = p_count;
	if (count) {
		memcpy(offsets, p_offsets, count * sizeof(uint32_t));
	}
	return true;
}

void RenderingDeviceDriverWebGPU::_apply_viewport(ReplayState &r_state) {
	if (r_state.pass_encoder) {
		const Rect2i &rect = r_state.current_viewport;
		wgpuRenderPassEncoderSetViewport(r_state.pass_encoder, rect.position.x, rect.position.y, rect.size.x, rect.size.y, 0.0f, 1.0f);
	}
}

void RenderingDeviceDriverWebGPU::_apply_scissor(ReplayState &r_state) {
	if (r_state.pass_encoder) {
		const Rect2i &rect = r_state.current_scissor;
		wgpuRenderPassEncoderSetScissorRect(r_state.pass_encoder, rect.position.x, rect.position.y, rect.size.x, rect.size.y);
	}
}

void RenderingDeviceDriverWebGPU::_apply_vertex_buffer(ReplayState &r_state, uint32_t p_slot) {
	if (r_state.pass_encoder) {
		const ReplayState::BufferBinding &binding = r_state.vertices[p_slot];
		wgpuRenderPassEncoderSetVertexBuffer(r_state.pass_encoder, p_slot, binding.buffer, binding.offset, binding.size);
	}
}

void RenderingDeviceDriverWebGPU::_apply_index_buffer(ReplayState &r_state) {
	if (r_state.pass_encoder) {
		const ReplayState::BufferBinding &binding = r_state.index;
		wgpuRenderPassEncoderSetIndexBuffer(r_state.pass_encoder, binding.buffer, r_state.index_format, binding.offset, binding.size);
	}
}

void RenderingDeviceDriverWebGPU::_set_blend_constant(ReplayState &r_state, const WGPUColor &p_color) {
	// WebGPU has only one constant factor; broadcast A when colours use constant alpha.
	const WGPUColor color = (r_state.render_pipeline && r_state.render_pipeline->blend_constant_is_alpha)
			? WGPUColor{ p_color.a, p_color.a, p_color.a, p_color.a }
			: p_color;
	const WGPUColor &bound = r_state.bound_blend_constant;
	if (bound.r != color.r || bound.g != color.g || bound.b != color.b || bound.a != color.a) {
		wgpuRenderPassEncoderSetBlendConstant(r_state.pass_encoder, &color);
		r_state.bound_blend_constant = color;
	}
}

void RenderingDeviceDriverWebGPU::_set_stencil_reference(ReplayState &r_state, uint32_t p_reference) {
	if (r_state.bound_stencil_reference != p_reference) {
		wgpuRenderPassEncoderSetStencilReference(r_state.pass_encoder, p_reference);
		r_state.bound_stencil_reference = p_reference;
	}
}

void RenderingDeviceDriverWebGPU::_set_render_bind_group(ReplayState &r_state, uint32_t p_group, WGPUBindGroup p_bind_group, uint32_t p_count, const uint32_t *p_offsets) {
	if (p_group >= ReplayState::MAX_BIND_GROUPS || r_state.render_groups[p_group].update(p_bind_group, p_count, p_offsets)) {
		wgpuRenderPassEncoderSetBindGroup(r_state.pass_encoder, p_group, p_bind_group, p_count, p_offsets);
	}
}

void RenderingDeviceDriverWebGPU::_set_compute_bind_group(ReplayState &r_state, uint32_t p_group, WGPUBindGroup p_bind_group, uint32_t p_count, const uint32_t *p_offsets) {
	if (p_group >= ReplayState::MAX_BIND_GROUPS || r_state.compute_groups[p_group].update(p_bind_group, p_count, p_offsets)) {
		wgpuComputePassEncoderSetBindGroup(r_state.compute_encoder, p_group, p_bind_group, p_count, p_offsets);
	}
}

bool RenderingDeviceDriverWebGPU::_prepare_render_draw(ReplayState &r_state, bool p_indexed) {
	if (r_state.skip_render_pass || !r_state.pass_encoder) {
		return false;
	}
	Pipeline *pipe = r_state.render_pipeline;
	// Emulated multiview: use the pipeline built for the view being replayed.
	for (uint32_t v = 0; pipe && v < r_state.view_index; v++) {
		pipe = pipe->next_view ? pipe->next_view : pipe;
	}
	if (!pipe || !pipe->shader) {
		return false;
	}
	Shader *shader = pipe->shader;

	const WGPUIndexFormat strip_fmt = (pipe->is_strip && p_indexed) ? r_state.index_format : WGPUIndexFormat_Undefined;
	WGPURenderPipeline wgpu_pipe = _render_pipeline_get_variant(pipe, strip_fmt);
	if (!wgpu_pipe) {
		return false;
	}

	const uint32_t shader_set_count = MIN(uint32_t(shader->manifest.uniform_sets.size()), ReplayState::MAX_BIND_GROUPS);

	// Bind render pipeline if changed.
	if (r_state.render_pipeline_dirty || r_state.active_wgpu_render_pipeline != wgpu_pipe) {
		wgpuRenderPassEncoderSetPipeline(r_state.pass_encoder, wgpu_pipe);
		r_state.active_wgpu_render_pipeline = wgpu_pipe;
		r_state.render_pipeline_dirty = false;

		if (pipe->enable_stencil) {
			_set_stencil_reference(r_state, pipe->stencil_reference);
			r_state.stencil_reference = pipe->stencil_reference;
			r_state.has_stencil_reference = true;
		}
		if (pipe->has_static_blend_constant) {
			// As in Vulkan and D3D12, this replaces a constant set earlier in the pass.
			r_state.blend_constant = { double(pipe->blend_constant.r), double(pipe->blend_constant.g), double(pipe->blend_constant.b), double(pipe->blend_constant.a) };
			r_state.has_blend_constants = true;
			if (pipe->uses_blend_constant) {
				_set_blend_constant(r_state, r_state.blend_constant);
			}
		} else if (pipe->uses_blend_constant && r_state.has_blend_constants) {
			_set_blend_constant(r_state, r_state.blend_constant);
		}
	}

	_mark_used(pipe);
	_mark_used(shader);

	const uint32_t total_groups = MIN(uint32_t(shader->bind_group_layouts.size()), ReplayState::MAX_BIND_GROUPS);
	const bool has_push_constants = shader->push_constant_size > 0 && shader->push_constant_group != UINT32_MAX;
	const bool push_shared_with_set = has_push_constants && shader->push_constant_shared_with_set;

	// Allocate push constants first so group 3 (whether shared with set 3 or synthesised) has an up-to-date ring slice.
	if (has_push_constants) {
		if (r_state.push_constants_dirty || r_state.last_push_shader != shader || !r_state.last_push_buffer) {
			WGPUBuffer ring_buf = nullptr;
			uint64_t ring_id = 0;
			uint32_t ring_offset = 0;
			const uint32_t copy_bytes = MIN(shader->push_constant_size, uint32_t(r_state.push_constants_data.size()));
			if (!_push_ring_allocate(r_state, shader->push_constant_size, copy_bytes > 0 ? r_state.push_constants_data.ptr() : nullptr, copy_bytes, ring_buf, ring_id, ring_offset)) {
				return false;
			}
			r_state.last_push_buffer = ring_buf;
			r_state.last_push_ring_id = ring_id;
			r_state.last_push_offset = ring_offset;
			r_state.push_constants_dirty = false;
			r_state.last_push_shader = shader;

			if (push_shared_with_set) {
				if (shader->push_constant_group < ReplayState::MAX_BIND_GROUPS) {
					r_state.render_sets_dirty_mask |= (1U << shader->push_constant_group);
				}
			} else {
				bool retire_bg = false;
				WGPUBindGroup pc_bg = _shader_get_push_bind_group(shader, ring_buf, ring_id, ring_offset, retire_bg);
				if (!pc_bg) {
					return false;
				}
				if (shader->push_constant_dynamic_offset) {
					_set_render_bind_group(r_state, shader->push_constant_group, pc_bg, 1, &ring_offset);
				} else {
					_set_render_bind_group(r_state, shader->push_constant_group, pc_bg, 0, nullptr);
				}
				if (retire_bg) {
					_retire_resource(RetiredResource::KIND_BIND_GROUP, pc_bg, submitted_generation + 1);
				}
				if (shader->push_constant_group < ReplayState::MAX_BIND_GROUPS) {
					r_state.render_sets_dirty_mask &= ~(1U << shader->push_constant_group);
				}
			}
		}
	}

	// Bind dirty uniform sets and empty gap layouts lazily.
	LocalVector<uint32_t> &dyn_offsets = dynamic_offset_scratch;
	for (uint32_t g = 0; g < total_groups; g++) {
		if (has_push_constants && !push_shared_with_set && g == shader->push_constant_group) {
			continue;
		}
		if ((r_state.render_sets_dirty_mask & (1U << g)) == 0) {
			continue;
		}
		if ((shader->empty_bind_group_mask & (1U << g)) != 0) {
			WGPUBindGroup empty_bg = _get_empty_bind_group();
			if (!empty_bg) {
				return false;
			}
			_set_render_bind_group(r_state, g, empty_bg, 0, nullptr);
			r_state.render_sets_dirty_mask &= ~(1U << g);
			continue;
		}

		ReplayState::BoundUniformSetSlot &slot = r_state.render_sets[g];
		UniformSet *uset = slot.set;
		if (!uset) {
			if (push_shared_with_set && g == shader->push_constant_group && g < shader_set_count && shader->manifest.uniform_sets[g].is_empty()) {
				bool retire_bg = false;
				WGPUBindGroup pc_bg = _shader_get_push_bind_group(shader, r_state.last_push_buffer, r_state.last_push_ring_id, r_state.last_push_offset, retire_bg);
				if (!pc_bg) {
					return false;
				}
				if (shader->push_constant_dynamic_offset) {
					_set_render_bind_group(r_state, g, pc_bg, 1, &r_state.last_push_offset);
				} else {
					_set_render_bind_group(r_state, g, pc_bg, 0, nullptr);
				}
				if (retire_bg) {
					_retire_resource(RetiredResource::KIND_BIND_GROUP, pc_bg, submitted_generation + 1);
				}
				r_state.render_sets_dirty_mask &= ~(1U << g);
			}
			continue;
		}

		_upload_uniform_set_buffers(r_state, uset);

		dyn_offsets.clear();
		uint32_t dyn_idx = 0;
		for (uint32_t b_idx = 0; b_idx < uset->bindings.size(); b_idx++) {
			const UniformSet::Binding &b = uset->bindings[b_idx];
			const bool is_dyn = (b.type == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC || b.type == UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC);
			if (!is_dyn || !b.buffer) {
				continue;
			}
			const uint32_t slice = (dyn_idx < slot.dynamic_slices.size()) ? slot.dynamic_slices[dyn_idx] : b.buffer->slice;
			dyn_idx++;
			if (shader->has_dynamic_offset(g, b_idx)) {
				dyn_offsets.push_back(uint32_t(uint64_t(slice) * b.buffer->slice_stride));
			}
		}

		PushBindingInfo push_info;
		const PushBindingInfo *push_ptr = nullptr;
		if (push_shared_with_set && g == shader->push_constant_group) {
			push_info.enabled = true;
			push_info.binding = shader->manifest.header.push_constant_binding;
			push_info.buffer = r_state.last_push_buffer;
			push_info.ring_id = r_state.last_push_ring_id;
			push_info.offset = r_state.last_push_offset;
			push_info.size = shader->push_constant_size;
			push_info.dynamic_offset = shader->push_constant_dynamic_offset;
			push_ptr = &push_info;
			if (shader->push_constant_dynamic_offset) {
				dyn_offsets.push_back(r_state.last_push_offset);
			}
		}

		bool retire_bg = false;
		WGPUBindGroup bg = _uniform_set_get_bind_group(uset, shader, g, slot.dynamic_slices, push_ptr, &retire_bg);
		if (!bg) {
			return false;
		}
		_set_render_bind_group(
				r_state,
				g,
				bg,
				dyn_offsets.size(),
				dyn_offsets.is_empty() ? nullptr : dyn_offsets.ptr());
		if (retire_bg) {
			_retire_resource(RetiredResource::KIND_BIND_GROUP, bg, submitted_generation + 1);
		}
		r_state.render_sets_dirty_mask &= ~(1U << g);
	}

	return true;
}

bool RenderingDeviceDriverWebGPU::_prepare_compute_dispatch(ReplayState &r_state) {
	ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, false, "WebGPU: compute dispatch replayed inside an open render pass.");
	Pipeline *pipe = _compute_pipeline_for_sets(r_state.compute_pipeline, r_state.compute_sets);
	if (!pipe || !pipe->shader || !pipe->compute_pipeline) {
		return false;
	}
	Shader *shader = pipe->shader;

	const uint32_t shader_set_count = MIN(uint32_t(shader->manifest.uniform_sets.size()), ReplayState::MAX_BIND_GROUPS);

	// Upload any CPU-visible buffers referenced by dirty compute sets before opening the pass.
	for (uint32_t g = 0; g < shader_set_count; g++) {
		if ((r_state.compute_sets_dirty_mask & (1U << g)) != 0 && r_state.compute_sets[g].set) {
			_upload_uniform_set_buffers(r_state, r_state.compute_sets[g].set);
		}
	}

	const UniformSet *sets[ReplayState::MAX_BIND_GROUPS];
	for (uint32_t g = 0; g < ReplayState::MAX_BIND_GROUPS; g++) {
		sets[g] = r_state.compute_sets[g].set;
	}

	if (!r_state.buffer_images.is_empty() || shader->buffer_image_group_mask != 0) {
		// The dispatch may read what an earlier one wrote to a buffer, so each gets its own pass.
		_end_compute_pass(r_state);
		r_state.buffer_images.clear();
		_buffer_images_collect(r_state, shader, sets);
	}

	_request_sampled_copies(pipe, sets, r_state.push_constants_data);
	if (!pending_sampled_copies.is_empty()) {
		_end_compute_pass(r_state);
		_fill_sampled_copies(r_state);
	}

	if (!r_state.compute_encoder) {
		_buffer_images_copy(r_state, true);
		for (ReplayState::BoundGroup &bound : r_state.compute_groups) {
			bound.group = nullptr;
		}
		r_state.compute_encoder = wgpuCommandEncoderBeginComputePass(r_state.encoder, nullptr);
		ERR_FAIL_NULL_V_MSG(r_state.compute_encoder, false, "WebGPU: wgpuCommandEncoderBeginComputePass failed.");
		r_state.active_wgpu_compute_pipeline = nullptr;
		r_state.compute_pipeline_dirty = true;
		r_state.compute_sets_dirty_mask = 0xFFFFFFFFU;
		r_state.push_constants_dirty = true;
	}

	if (r_state.compute_pipeline_dirty || r_state.active_wgpu_compute_pipeline != pipe->compute_pipeline) {
		wgpuComputePassEncoderSetPipeline(r_state.compute_encoder, pipe->compute_pipeline);
		if (r_state.active_wgpu_compute_pipeline != pipe->compute_pipeline) {
			r_state.compute_sets_dirty_mask = 0xFFFFFFFFU; // A storage format variant has its own layouts.
		}
		r_state.active_wgpu_compute_pipeline = pipe->compute_pipeline;
		r_state.compute_pipeline_dirty = false;
	}

	_mark_used(pipe);
	_mark_used(shader);

	const uint32_t total_groups = MIN(uint32_t(shader->bind_group_layouts.size()), ReplayState::MAX_BIND_GROUPS);
	const bool has_push_constants = shader->push_constant_size > 0 && shader->push_constant_group != UINT32_MAX;
	const bool push_shared_with_set = has_push_constants && shader->push_constant_shared_with_set;

	if (has_push_constants) {
		if (r_state.push_constants_dirty || r_state.last_push_shader != shader || !r_state.last_push_buffer) {
			WGPUBuffer ring_buf = nullptr;
			uint64_t ring_id = 0;
			uint32_t ring_offset = 0;
			const uint32_t copy_bytes = MIN(shader->push_constant_size, uint32_t(r_state.push_constants_data.size()));
			if (!_push_ring_allocate(r_state, shader->push_constant_size, copy_bytes > 0 ? r_state.push_constants_data.ptr() : nullptr, copy_bytes, ring_buf, ring_id, ring_offset)) {
				return false;
			}
			r_state.last_push_buffer = ring_buf;
			r_state.last_push_ring_id = ring_id;
			r_state.last_push_offset = ring_offset;
			r_state.push_constants_dirty = false;
			r_state.last_push_shader = shader;

			if (push_shared_with_set) {
				if (shader->push_constant_group < ReplayState::MAX_BIND_GROUPS) {
					r_state.compute_sets_dirty_mask |= (1U << shader->push_constant_group);
				}
			} else {
				bool retire_bg = false;
				WGPUBindGroup pc_bg = _shader_get_push_bind_group(shader, ring_buf, ring_id, ring_offset, retire_bg);
				if (!pc_bg) {
					return false;
				}
				if (shader->push_constant_dynamic_offset) {
					_set_compute_bind_group(r_state, shader->push_constant_group, pc_bg, 1, &ring_offset);
				} else {
					_set_compute_bind_group(r_state, shader->push_constant_group, pc_bg, 0, nullptr);
				}
				if (retire_bg) {
					_retire_resource(RetiredResource::KIND_BIND_GROUP, pc_bg, submitted_generation + 1);
				}
				if (shader->push_constant_group < ReplayState::MAX_BIND_GROUPS) {
					r_state.compute_sets_dirty_mask &= ~(1U << shader->push_constant_group);
				}
			}
		}
	}

	LocalVector<uint32_t> &dyn_offsets = dynamic_offset_scratch;
	for (uint32_t g = 0; g < total_groups; g++) {
		if (has_push_constants && !push_shared_with_set && g == shader->push_constant_group) {
			continue;
		}
		if ((r_state.compute_sets_dirty_mask & (1U << g)) == 0) {
			continue;
		}
		if ((shader->empty_bind_group_mask & (1U << g)) != 0) {
			WGPUBindGroup empty_bg = _get_empty_bind_group();
			if (!empty_bg) {
				return false;
			}
			_set_compute_bind_group(r_state, g, empty_bg, 0, nullptr);
			r_state.compute_sets_dirty_mask &= ~(1U << g);
			continue;
		}

		ReplayState::BoundUniformSetSlot &slot = r_state.compute_sets[g];
		UniformSet *uset = slot.set;
		if (!uset) {
			if (push_shared_with_set && g == shader->push_constant_group && g < shader_set_count && shader->manifest.uniform_sets[g].is_empty()) {
				bool retire_bg = false;
				WGPUBindGroup pc_bg = _shader_get_push_bind_group(shader, r_state.last_push_buffer, r_state.last_push_ring_id, r_state.last_push_offset, retire_bg);
				if (!pc_bg) {
					return false;
				}
				if (shader->push_constant_dynamic_offset) {
					_set_compute_bind_group(r_state, g, pc_bg, 1, &r_state.last_push_offset);
				} else {
					_set_compute_bind_group(r_state, g, pc_bg, 0, nullptr);
				}
				if (retire_bg) {
					_retire_resource(RetiredResource::KIND_BIND_GROUP, pc_bg, submitted_generation + 1);
				}
				r_state.compute_sets_dirty_mask &= ~(1U << g);
			}
			continue;
		}

		dyn_offsets.clear();
		uint32_t dyn_idx = 0;
		for (uint32_t b_idx = 0; b_idx < uset->bindings.size(); b_idx++) {
			const UniformSet::Binding &b = uset->bindings[b_idx];
			const bool is_dyn = (b.type == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC || b.type == UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC);
			if (!is_dyn || !b.buffer) {
				continue;
			}
			const uint32_t slice = (dyn_idx < slot.dynamic_slices.size()) ? slot.dynamic_slices[dyn_idx] : b.buffer->slice;
			dyn_idx++;
			if (shader->has_dynamic_offset(g, b_idx)) {
				dyn_offsets.push_back(uint32_t(uint64_t(slice) * b.buffer->slice_stride));
			}
		}

		PushBindingInfo push_info;
		const PushBindingInfo *push_ptr = nullptr;
		if (push_shared_with_set && g == shader->push_constant_group) {
			push_info.enabled = true;
			push_info.binding = shader->manifest.header.push_constant_binding;
			push_info.buffer = r_state.last_push_buffer;
			push_info.ring_id = r_state.last_push_ring_id;
			push_info.offset = r_state.last_push_offset;
			push_info.size = shader->push_constant_size;
			push_info.dynamic_offset = shader->push_constant_dynamic_offset;
			push_ptr = &push_info;
			if (shader->push_constant_dynamic_offset) {
				dyn_offsets.push_back(r_state.last_push_offset);
			}
		}

		bool retire_bg = false;
		WGPUBindGroup bg = _uniform_set_get_bind_group(uset, shader, g, slot.dynamic_slices, push_ptr, &retire_bg);
		if (!bg) {
			return false;
		}
		_set_compute_bind_group(
				r_state,
				g,
				bg,
				dyn_offsets.size(),
				dyn_offsets.is_empty() ? nullptr : dyn_offsets.ptr());
		if (retire_bg) {
			_retire_resource(RetiredResource::KIND_BIND_GROUP, bg, submitted_generation + 1);
		}
		r_state.compute_sets_dirty_mask &= ~(1U << g);
	}

	return true;
}

uint64_t RenderingDeviceDriverWebGPU::_copy_layout(const Texture *p_tex, const BufferTextureCopyRegion &p_region, WGPUTextureAspect p_aspect, WGPUTexelCopyBufferInfo &r_info, WGPUExtent3D &r_size) const {
	uint32_t bw = 1;
	uint32_t bh = 1;
	get_compressed_image_format_block_dimensions(p_tex->format.format, bw, bh);
	const uint32_t block_byte_size = get_compressed_image_format_block_byte_size(p_tex->format.format);
	const uint32_t reg_w = uint32_t(MAX(1, p_region.texture_region_size.x));
	const uint32_t reg_h = uint32_t(MAX(1, p_region.texture_region_size.y));
	const uint32_t reg_d = uint32_t(MAX(1, p_region.texture_region_size.z));
	const uint32_t copy_w = STEPIFY(reg_w, bw);
	const uint32_t copy_h = STEPIFY(reg_h, bh);
	const uint32_t blocks_w = (reg_w + bw - 1U) / bw;
	const uint32_t blocks_h = (reg_h + bh - 1U) / bh;

	uint32_t bytes_per_row = uint32_t(p_region.row_pitch);
	if (bytes_per_row == 0) {
		uint64_t unaligned = 0;
		if (bw > 1 || bh > 1) {
			unaligned = uint64_t(blocks_w) * block_byte_size;
		} else if (p_aspect == WGPUTextureAspect_StencilOnly) {
			unaligned = uint64_t(reg_w);
		} else if (p_tex->format.format == DATA_FORMAT_D32_SFLOAT_S8_UINT) {
			unaligned = uint64_t(reg_w) * 4ULL;
		} else {
			unaligned = uint64_t(reg_w) * get_image_format_pixel_size(p_tex->format.format);
		}
		bytes_per_row = uint32_t(STEPIFY(unaligned, 256ULL));
	}

	r_info.layout.offset = p_region.buffer_offset;
	r_info.layout.bytesPerRow = bytes_per_row;
	r_info.layout.rowsPerImage = blocks_h;
	r_size.width = copy_w;
	r_size.height = copy_h;
	r_size.depthOrArrayLayers = reg_d;
	return uint64_t(bytes_per_row) * blocks_h * reg_d;
}

Error RenderingDeviceDriverWebGPU::_replay_command_buffer(ReplayState &r_state, const WebGPUCommandList &p_cmd_list) {
	uint32_t multiview_pass_begin = 0;
	LocalVector<uint8_t> initial_push_constants;
	WGPUIndexFormat initial_index_format = WGPUIndexFormat_Undefined;
	r_state.cmd_list = &p_cmd_list;
	for (uint32_t i = 0; i < p_cmd_list.cmds.size(); i++) {
		r_state.cmd_index = i;
		const WebGPUCommandList::Cmd &cmd = p_cmd_list.cmds[i];
		switch (cmd.type) {
			case WebGPUCommandList::CmdType::CLEAR_BUFFER: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: command_clear_buffer replayed inside an open render pass.");
				Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(cmd.clear_buffer.buffer.id));
				ERR_CONTINUE(!buf || !buf->gpu);
				_mark_used(buf);
				const uint64_t offset = cmd.clear_buffer.offset;
				const uint64_t size = cmd.clear_buffer.size;
				if ((offset | size) & 3) {
					Error err = _copy_buffer_bytes(r_state, nullptr, 0, buf, offset, size);
					if (err != OK) {
						return err;
					}
				} else {
					wgpuCommandEncoderClearBuffer(r_state.encoder, buf->gpu, offset, size);
					if (buf->readback && size) {
						_queue_readback(buf, offset, size);
					}
				}
			} break;

			case WebGPUCommandList::CmdType::COPY_BUFFER: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: command_copy_buffer replayed inside an open render pass.");
				Buffer *src = reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer.src_buffer.id));
				Buffer *dst = reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer.dst_buffer.id));
				ERR_CONTINUE(!src || !src->gpu || !dst || !dst->gpu);
				const BufferCopyRegion *regions = p_cmd_list.get_array<BufferCopyRegion>(cmd.data_offset);
				_mark_used(src);
				_mark_used(dst);
				for (uint32_t r = 0; r < cmd.data_count; r++) {
					const BufferCopyRegion &reg = regions[r];
					if (reg.size == 0) {
						continue;
					}
					uint64_t src_off = reg.src_offset;
					uint64_t dst_off = reg.dst_offset;
					uint64_t copy_size = reg.size;
					if ((src_off % 4ULL) != 0 || (dst_off % 4ULL) != 0 || (copy_size % 4ULL) != 0) {
						// Widen to 4-byte alignment only when offsets are aligned and the extra bytes
						// are tail padding past the logical destination buffer size.
						const uint64_t padded_size = STEPIFY(copy_size, 4ULL);
						if ((src_off % 4ULL) == 0 && (dst_off % 4ULL) == 0 &&
								(dst_off + copy_size) == dst->size &&
								(dst_off + padded_size) <= dst->alloc_size &&
								(src_off + padded_size) <= src->alloc_size) {
							copy_size = padded_size;
						} else {
							Error err = _copy_buffer_bytes(r_state, src, src_off, dst, dst_off, copy_size);
							if (err != OK) {
								return err;
							}
							continue;
						}
					}
					Error err = _upload_cpu_buffer_range(r_state, src, src_off, copy_size);
					if (err != OK) {
						return err;
					}
					if (src == dst) {
						// WebGPU rejects copies within one buffer, also between separate ranges.
						const bool copied = copy_scratch.copy(device, r_state.encoder, src->gpu, src_off, dst_off, copy_size, submitted_generation + 1, [this](WGPUBuffer p_buffer, uint64_t p_generation) {
							_retire_resource(RetiredResource::KIND_BUFFER, p_buffer, p_generation);
						});
						ERR_FAIL_COND_V_MSG(!copied, FAILED, "WebGPU: could not allocate a scratch buffer for a same-buffer copy.");
					} else {
						wgpuCommandEncoderCopyBufferToBuffer(r_state.encoder, src->gpu, src_off, dst->gpu, dst_off, copy_size);
					}
					if (dst->readback) {
						_queue_readback(dst, dst_off, copy_size);
					}
				}
			} break;

			case WebGPUCommandList::CmdType::COPY_TEXTURE: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: command_copy_texture replayed inside an open render pass.");
				Texture *src = reinterpret_cast<Texture *>(uintptr_t(cmd.copy_texture.src_texture.id));
				Texture *dst = reinterpret_cast<Texture *>(uintptr_t(cmd.copy_texture.dst_texture.id));
				ERR_CONTINUE(!src || !src->tex || !dst || !dst->tex);
				const TextureCopyRegion *regions = p_cmd_list.get_array<TextureCopyRegion>(cmd.data_offset);
				_mark_texture_used(src);
				_mark_texture_used(dst);
				_record_texture_used_in_batch(src);
				_record_texture_used_in_batch(dst);
				_mark_sampled_copies_dirty(dst);

				const bool src_is_3d = (src->format.texture_type == TEXTURE_TYPE_3D);
				const bool dst_is_3d = (dst->format.texture_type == TEXTURE_TYPE_3D);

				// WebGPU copies directly only between formats that differ in nothing but sRGB.
				// Vulkan copies the bits between all formats with texels of the same size, which
				// takes a buffer here. An invalid copy would lose every command of the encoder.
				const bool compatible = _are_formats_view_compatible(src->wgpu_format, dst->wgpu_format);
				auto bit_copy_texel_size = [](const Texture *p_texture) -> uint32_t {
					uint32_t bw = 1;
					uint32_t bh = 1;
					get_compressed_image_format_block_dimensions(p_texture->format.format, bw, bh);
					if (bw > 1 || bh > 1 || p_texture->format.samples != TEXTURE_SAMPLES_1 || _get_unpacked_format(p_texture->format.format) ||
							_wgpu_format_has_depth(p_texture->wgpu_format) || _wgpu_format_has_stencil(p_texture->wgpu_format)) {
						return 0;
					}
					return get_image_format_pixel_size(p_texture->format.format);
				};
				const uint32_t texel_size = compatible ? 0 : bit_copy_texel_size(src);

				for (uint32_t r = 0; r < cmd.data_count; r++) {
					const TextureCopyRegion &reg = regions[r];
					WGPUTexelCopyTextureInfo src_info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
					src_info.texture = src->tex;
					src_info.mipLevel = src->base_mip + reg.src_subresources.mipmap;
					src_info.origin.x = uint32_t(reg.src_offset.x);
					src_info.origin.y = uint32_t(reg.src_offset.y);
					src_info.origin.z = src_is_3d ? uint32_t(reg.src_offset.z) : (src->base_layer + reg.src_subresources.base_layer);
					src_info.aspect = _aspect_bits_to_wgpu(reg.src_subresources.aspect);

					WGPUTexelCopyTextureInfo dst_info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
					dst_info.texture = dst->tex;
					dst_info.mipLevel = dst->base_mip + reg.dst_subresources.mipmap;
					dst_info.origin.x = uint32_t(reg.dst_offset.x);
					dst_info.origin.y = uint32_t(reg.dst_offset.y);
					dst_info.origin.z = dst_is_3d ? uint32_t(reg.dst_offset.z) : (dst->base_layer + reg.dst_subresources.base_layer);
					dst_info.aspect = _aspect_bits_to_wgpu(reg.dst_subresources.aspect);

					WGPUExtent3D copy_size = WGPU_EXTENT_3D_INIT;
					copy_size.width = uint32_t(reg.size.x);
					copy_size.height = uint32_t(reg.size.y);
					copy_size.depthOrArrayLayers = (src_is_3d || dst_is_3d) ? uint32_t(MAX(1, reg.size.z)) : MAX(1U, reg.src_subresources.layer_count);

					if (!compatible) {
						WGPUTexelCopyBufferInfo buf_info = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
						buf_info.layout.offset = 0;
						buf_info.layout.bytesPerRow = STEPIFY(copy_size.width * texel_size, 256U);
						buf_info.layout.rowsPerImage = copy_size.height;
						WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
						desc.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
						desc.size = uint64_t(buf_info.layout.bytesPerRow) * copy_size.height * copy_size.depthOrArrayLayers;
						if (!texel_size || texel_size != bit_copy_texel_size(dst) || desc.size > limits.maxBufferSize) {
							ERR_PRINT_ONCE(vformat("WebGPU: can't copy a texture of format %s to a texture of format %s.", FORMAT_NAMES[src->format.format], FORMAT_NAMES[dst->format.format]));
							continue;
						}
						buf_info.buffer = wgpuDeviceCreateBuffer(device, &desc);
						ERR_FAIL_NULL_V(buf_info.buffer, FAILED);
						wgpuCommandEncoderCopyTextureToBuffer(r_state.encoder, &src_info, &buf_info, &copy_size);
						wgpuCommandEncoderCopyBufferToTexture(r_state.encoder, &buf_info, &dst_info, &copy_size);
						_retire_resource(RetiredResource::KIND_BUFFER, buf_info.buffer, submitted_generation + 1);
						continue;
					}

					const bool depth = _wgpu_format_has_depth(src->wgpu_format);
					const bool stencil = _wgpu_format_has_stencil(src->wgpu_format);
					if (depth || stencil) {
						// RenderingDevice asks for the depth of a depth-stencil texture, but
						// WebGPU only copies both aspects, so the stencil comes along.
						if (depth && (src_info.aspect == WGPUTextureAspect_StencilOnly || dst_info.aspect == WGPUTextureAspect_StencilOnly)) {
							ERR_PRINT_ONCE("WebGPU: the stencil of a depth-stencil texture can't be copied alone.");
							continue;
						}
						auto whole_mip = [&](const WGPUTexelCopyTextureInfo &p_info) {
							return !p_info.origin.x && !p_info.origin.y &&
									copy_size.width == MAX(1U, wgpuTextureGetWidth(p_info.texture) >> p_info.mipLevel) &&
									copy_size.height == MAX(1U, wgpuTextureGetHeight(p_info.texture) >> p_info.mipLevel);
						};
						if (!whole_mip(src_info) || !whole_mip(dst_info)) {
							ERR_PRINT_ONCE("WebGPU: a depth or stencil copy requires whole subresources.");
							continue;
						}
						src_info.aspect = dst_info.aspect = WGPUTextureAspect_All;
					} else {
						uint32_t bw = 1;
						uint32_t bh = 1;
						get_compressed_image_format_block_dimensions(src->format.format, bw, bh);
						copy_size.width = STEPIFY(copy_size.width, bw);
						copy_size.height = STEPIFY(copy_size.height, bh);
					}
					wgpuCommandEncoderCopyTextureToTexture(r_state.encoder, &src_info, &dst_info, &copy_size);
				}
			} break;

			case WebGPUCommandList::CmdType::COPY_BUFFER_TO_TEXTURE:
			case WebGPUCommandList::CmdType::COPY_TEXTURE_TO_BUFFER: {
				_end_compute_pass(r_state);
				const bool is_b2t = (cmd.type == WebGPUCommandList::CmdType::COPY_BUFFER_TO_TEXTURE);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: buffer/texture copy replayed inside an open render pass.");
				Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer_texture.buffer.id));
				Texture *tex = reinterpret_cast<Texture *>(uintptr_t(cmd.copy_buffer_texture.texture.id));
				ERR_CONTINUE(!buf || !buf->gpu || !tex || !tex->tex);
				const BufferTextureCopyRegion *regions = p_cmd_list.get_array<BufferTextureCopyRegion>(cmd.data_offset);

				_mark_used(buf);
				_mark_texture_used(tex);
				_record_texture_used_in_batch(tex);
				if (is_b2t) {
					_mark_sampled_copies_dirty(tex);
				}

				const bool is_3d = (tex->format.texture_type == TEXTURE_TYPE_3D);

				for (uint32_t r = 0; r < cmd.data_count; r++) {
					const BufferTextureCopyRegion &reg = regions[r];
					WGPUTextureAspect aspect = _aspect_enum_to_wgpu(reg.texture_subresource.aspect);

					// Validate WebGPU depth/stencil copy restrictions (one aspect per copy;
					// buffer -> depth32float is disallowed by WebGPU).
					const bool has_depth = _wgpu_format_has_depth(tex->wgpu_format);
					const bool has_stencil = _wgpu_format_has_stencil(tex->wgpu_format);
					if (has_depth || has_stencil) {
						if (aspect == WGPUTextureAspect_All) {
							aspect = has_depth ? WGPUTextureAspect_DepthOnly : WGPUTextureAspect_StencilOnly;
						}
						if (is_b2t && aspect == WGPUTextureAspect_DepthOnly &&
								(tex->wgpu_format == WGPUTextureFormat_Depth32Float || tex->wgpu_format == WGPUTextureFormat_Depth32FloatStencil8)) {
							ERR_PRINT_ONCE("WebGPU: buffer-to-texture copy into depth32float is unsupported by WebGPU; skipping.");
							continue;
						}
					}

					WGPUTexelCopyBufferInfo buf_info = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
					buf_info.buffer = buf->gpu;
					WGPUExtent3D copy_size = WGPU_EXTENT_3D_INIT;
					const uint64_t copy_bytes = _copy_layout(tex, reg, aspect, buf_info, copy_size);

					WGPUTexelCopyTextureInfo tex_info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
					tex_info.texture = tex->tex;
					tex_info.mipLevel = tex->base_mip + reg.texture_subresource.mipmap;
					tex_info.origin.x = uint32_t(reg.texture_offset.x);
					tex_info.origin.y = uint32_t(reg.texture_offset.y);
					tex_info.origin.z = is_3d ? uint32_t(reg.texture_offset.z) : (tex->base_layer + reg.texture_subresource.layer);
					tex_info.aspect = aspect;

					if (is_b2t) {
						Error err = _upload_cpu_buffer_range(r_state, buf, reg.buffer_offset, copy_bytes);
						if (err != OK) {
							return err;
						}
						Texture *owner = tex->owner ? tex->owner : tex;
						if (!features.component_swizzle && !owner->transparent_texels && _is_bc1(tex->wgpu_format)) {
							owner->transparent_texels = _upload_has_transparent_texels(r_state, buf, buf_info.layout, copy_size);
						}
					}
					if (_get_unpacked_format(tex->format.format)) {
						ERR_CONTINUE_MSG(tex->view_dim == WGPUTextureViewDimension_1D || tex->format.samples != TEXTURE_SAMPLES_1, "WebGPU: format conversion requires a single-sampled 2D or 3D texture.");
						ERR_CONTINUE_MSG(!is_b2t && (buf_info.layout.bytesPerRow % 4 || buf_info.layout.offset % 4), "WebGPU: converted readback requires a 4-byte aligned row pitch and buffer offset.");
						_convert_texture_copy(r_state.encoder, buf_info, tex, tex_info, copy_size, !is_b2t, copy_bytes);
					} else if (is_b2t) {
						wgpuCommandEncoderCopyBufferToTexture(r_state.encoder, &buf_info, &tex_info, &copy_size);
					} else {
						wgpuCommandEncoderCopyTextureToBuffer(r_state.encoder, &tex_info, &buf_info, &copy_size);
					}
					if (!is_b2t && buf->readback) {
						_queue_readback(buf, reg.buffer_offset, copy_bytes);
					}
				}
			} break;

			case WebGPUCommandList::CmdType::RESOLVE_TEXTURE: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: command_resolve_texture replayed inside an open render pass.");
				Texture *src = reinterpret_cast<Texture *>(uintptr_t(cmd.resolve_texture.src_texture.id));
				Texture *dst = reinterpret_cast<Texture *>(uintptr_t(cmd.resolve_texture.dst_texture.id));
				ERR_CONTINUE(!src || !src->tex || !dst || !dst->tex);

				// RenderingDevice lets textures of different sizes through. The invalid pass would
				// lose every command of the encoder.
				auto mip_size = [](const Texture *p_texture, uint32_t p_mip) {
					return Size2i(MAX(1U, wgpuTextureGetWidth(p_texture->tex) >> p_mip), MAX(1U, wgpuTextureGetHeight(p_texture->tex) >> p_mip));
				};
				if (mip_size(src, cmd.resolve_texture.src_mipmap) != mip_size(dst, cmd.resolve_texture.dst_mipmap) || src->wgpu_format != dst->wgpu_format ||
						src->format.samples == TEXTURE_SAMPLES_1 || dst->format.samples != TEXTURE_SAMPLES_1) {
					ERR_PRINT_ONCE("WebGPU: a resolve requires a multisampled source and a single-sampled target of the same size and format.");
					continue;
				}

				// As for clears, the levels and layers count from the original texture.
				WGPUTextureViewDescriptor src_vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
				src_vd.format = src->wgpu_format;
				src_vd.usage = WGPUTextureUsage_RenderAttachment;
				src_vd.dimension = WGPUTextureViewDimension_2D;
				src_vd.baseMipLevel = cmd.resolve_texture.src_mipmap;
				src_vd.mipLevelCount = 1;
				src_vd.baseArrayLayer = cmd.resolve_texture.src_layer;
				src_vd.arrayLayerCount = 1;
				src_vd.aspect = WGPUTextureAspect_All;

				WGPUTextureViewDescriptor dst_vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
				dst_vd.format = dst->wgpu_format;
				dst_vd.usage = WGPUTextureUsage_RenderAttachment;
				dst_vd.dimension = WGPUTextureViewDimension_2D;
				dst_vd.baseMipLevel = cmd.resolve_texture.dst_mipmap;
				dst_vd.mipLevelCount = 1;
				dst_vd.baseArrayLayer = cmd.resolve_texture.dst_layer;
				dst_vd.arrayLayerCount = 1;
				dst_vd.aspect = WGPUTextureAspect_All;

				WGPUTextureView src_view = wgpuTextureCreateView(src->tex, &src_vd);
				WGPUTextureView dst_view = wgpuTextureCreateView(dst->tex, &dst_vd);
				if (!src_view || !dst_view) {
					if (src_view) {
						wgpuTextureViewRelease(src_view);
					}
					if (dst_view) {
						wgpuTextureViewRelease(dst_view);
					}
					ERR_CONTINUE_MSG(true, "WebGPU: failed to create views for command_resolve_texture.");
				}

				WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
				ca.view = src_view;
				ca.resolveTarget = dst_view;
				ca.loadOp = WGPULoadOp_Load;
				ca.storeOp = WGPUStoreOp_Store;

				WGPURenderPassDescriptor rp_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
				rp_desc.colorAttachmentCount = 1;
				rp_desc.colorAttachments = &ca;

				WGPURenderPassEncoder rp_enc = wgpuCommandEncoderBeginRenderPass(r_state.encoder, &rp_desc);
				if (rp_enc) {
					wgpuRenderPassEncoderEnd(rp_enc);
					wgpuRenderPassEncoderRelease(rp_enc);
				}
				wgpuTextureViewRelease(src_view);
				wgpuTextureViewRelease(dst_view);

				_mark_texture_used(src);
				_mark_texture_used(dst);
				_record_texture_used_in_batch(src);
				_record_texture_used_in_batch(dst);
				_mark_sampled_copies_dirty(dst);
			} break;

			case WebGPUCommandList::CmdType::CLEAR_COLOR_TEXTURE: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: command_clear_color_texture replayed inside an open render pass.");
				Texture *tex = reinterpret_cast<Texture *>(uintptr_t(cmd.clear_color_texture.texture.id));
				ERR_CONTINUE(!tex || !tex->tex);
				_mark_sampled_copies_dirty(tex);

				const TextureSubresourceRange &sr = cmd.clear_color_texture.subresources;
				// RenderingDevice has already added the slice's base level and layer.
				const uint32_t base_mip = sr.base_mipmap;
				const uint32_t mip_count = sr.mipmap_count;
				const uint32_t base_layer = sr.base_layer;
				const uint32_t layer_count = sr.layer_count;

				const Color &color = cmd.clear_color_texture.color;
				const bool is_render_attachment = (wgpuTextureGetUsage(tex->tex) & WGPUTextureUsage_RenderAttachment) != 0 &&
						tex->format.texture_type != TEXTURE_TYPE_1D &&
						texture_get_usages_supported_by_format(tex->format.format, false).has_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);

				if (is_render_attachment) {
					const bool is_3d = (tex->format.texture_type == TEXTURE_TYPE_3D);
					for (uint32_t m = 0; m < mip_count; m++) {
						const uint32_t mip = base_mip + m;
						if (is_3d) {
							WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
							vd.format = tex->wgpu_format;
							vd.usage = WGPUTextureUsage_RenderAttachment;
							vd.dimension = WGPUTextureViewDimension_3D;
							vd.baseMipLevel = mip;
							vd.mipLevelCount = 1;
							vd.baseArrayLayer = 0;
							vd.arrayLayerCount = 1;
							vd.aspect = WGPUTextureAspect_All;
							WGPUTextureView view = wgpuTextureCreateView(tex->tex, &vd);
							ERR_CONTINUE(!view);

							const uint32_t depth = MAX(1U, tex->format.depth >> mip);
							for (uint32_t z = 0; z < depth; z++) {
								WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
								ca.view = view;
								ca.depthSlice = z;
								ca.loadOp = WGPULoadOp_Clear;
								ca.storeOp = WGPUStoreOp_Store;
								ca.clearValue = _clear_value(tex->format.format, color);

								WGPURenderPassDescriptor rp_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
								rp_desc.colorAttachmentCount = 1;
								rp_desc.colorAttachments = &ca;
								WGPURenderPassEncoder rp_enc = wgpuCommandEncoderBeginRenderPass(r_state.encoder, &rp_desc);
								if (rp_enc) {
									wgpuRenderPassEncoderEnd(rp_enc);
									wgpuRenderPassEncoderRelease(rp_enc);
								}
							}
							wgpuTextureViewRelease(view);
						} else {
							for (uint32_t l = 0; l < layer_count; l++) {
								WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
								vd.format = tex->wgpu_format;
								vd.usage = WGPUTextureUsage_RenderAttachment;
								vd.dimension = WGPUTextureViewDimension_2D;
								vd.baseMipLevel = mip;
								vd.mipLevelCount = 1;
								vd.baseArrayLayer = base_layer + l;
								vd.arrayLayerCount = 1;
								vd.aspect = WGPUTextureAspect_All;
								WGPUTextureView view = wgpuTextureCreateView(tex->tex, &vd);
								ERR_CONTINUE(!view);

								WGPURenderPassColorAttachment ca = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
								ca.view = view;
								ca.loadOp = WGPULoadOp_Clear;
								ca.storeOp = WGPUStoreOp_Store;
								ca.clearValue = _clear_value(tex->format.format, color);

								WGPURenderPassDescriptor rp_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
								rp_desc.colorAttachmentCount = 1;
								rp_desc.colorAttachments = &ca;
								WGPURenderPassEncoder rp_enc = wgpuCommandEncoderBeginRenderPass(r_state.encoder, &rp_desc);
								if (rp_enc) {
									wgpuRenderPassEncoderEnd(rp_enc);
									wgpuRenderPassEncoderRelease(rp_enc);
								}
								wgpuTextureViewRelease(view);
							}
						}
					}
					_mark_texture_used(tex);
					_record_texture_used_in_batch(tex);
				} else {
					uint8_t pixel[16];
					uint32_t pixel_size = 0;
					ERR_CONTINUE_MSG(!_encode_clear_color_pixel(tex->format.format, color, pixel, pixel_size),
							vformat("WebGPU: command_clear_color_texture non-attachment clear unsupported for format %d.", int(tex->format.format)));

					// writeTexture executes before the command buffer; split if an earlier command in
					// this encoder already touched this texture.
					if (_is_texture_used_in_batch(tex)) {
						Error err = _flush_and_reopen_encoder(r_state);
						if (err != OK) {
							return err;
						}
					}

					const bool is_3d = (tex->format.texture_type == TEXTURE_TYPE_3D);
					const bool is_1d = (tex->format.texture_type == TEXTURE_TYPE_1D);
					for (uint32_t m = 0; m < mip_count; m++) {
						const uint32_t mip = base_mip + m;
						const uint32_t w = MAX(1U, tex->format.width >> mip);
						const uint32_t h = is_1d ? 1U : MAX(1U, tex->format.height >> mip);
						const uint32_t slices = is_3d ? MAX(1U, tex->format.depth >> mip) : layer_count;
						const uint32_t bytes_per_row = w * pixel_size;
						const uint32_t slice_bytes = bytes_per_row * h;

						replay_clear_scratch.resize(slice_bytes);
						uint8_t *dst_ptr = replay_clear_scratch.ptr();
						const uint32_t pixel_count = w * h;
						for (uint32_t p = 0; p < pixel_count; p++) {
							memcpy(dst_ptr + p * pixel_size, pixel, pixel_size);
						}

						WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
						layout.offset = 0;
						layout.bytesPerRow = bytes_per_row;
						layout.rowsPerImage = h;

						WGPUExtent3D write_size = WGPU_EXTENT_3D_INIT;
						write_size.width = w;
						write_size.height = h;
						write_size.depthOrArrayLayers = 1;

						for (uint32_t s = 0; s < slices; s++) {
							WGPUTexelCopyTextureInfo dst_info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
							dst_info.texture = tex->tex;
							dst_info.mipLevel = mip;
							dst_info.origin.x = 0;
							dst_info.origin.y = 0;
							dst_info.origin.z = is_3d ? s : (base_layer + s);
							dst_info.aspect = WGPUTextureAspect_All;

							wgpuQueueWriteTexture(r_state.queue, &dst_info, replay_clear_scratch.ptr(), slice_bytes, &layout, &write_size);
						}
					}
					_mark_texture_used(tex);
					_record_texture_used_in_batch(tex);
				}
			} break;

			case WebGPUCommandList::CmdType::CLEAR_DEPTH_STENCIL_TEXTURE: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: command_clear_depth_stencil_texture replayed inside an open render pass.");
				Texture *tex = reinterpret_cast<Texture *>(uintptr_t(cmd.clear_depth_stencil_texture.texture.id));
				ERR_CONTINUE(!tex || !tex->tex);
				_mark_sampled_copies_dirty(tex);

				const TextureSubresourceRange &sr = cmd.clear_depth_stencil_texture.subresources;
				// RenderingDevice has already added the slice's base level and layer.
				const uint32_t base_mip = sr.base_mipmap;
				const uint32_t mip_count = sr.mipmap_count;
				const uint32_t base_layer = sr.base_layer;
				const uint32_t layer_count = sr.layer_count;

				const bool has_depth = _wgpu_format_has_depth(tex->wgpu_format);
				const bool has_stencil = _wgpu_format_has_stencil(tex->wgpu_format);
				ERR_CONTINUE(!has_depth && !has_stencil);

				const bool clear_depth = has_depth && (sr.aspect.is_empty() || sr.aspect.has_flag(TEXTURE_ASPECT_DEPTH_BIT));
				const bool clear_stencil = has_stencil && (sr.aspect.is_empty() || sr.aspect.has_flag(TEXTURE_ASPECT_STENCIL_BIT));

				for (uint32_t m = 0; m < mip_count; m++) {
					const uint32_t mip = base_mip + m;
					for (uint32_t l = 0; l < layer_count; l++) {
						WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
						vd.format = tex->wgpu_format;
						vd.usage = WGPUTextureUsage_RenderAttachment;
						vd.dimension = WGPUTextureViewDimension_2D;
						vd.baseMipLevel = mip;
						vd.mipLevelCount = 1;
						vd.baseArrayLayer = base_layer + l;
						vd.arrayLayerCount = 1;
						vd.aspect = WGPUTextureAspect_All;
						WGPUTextureView view = wgpuTextureCreateView(tex->tex, &vd);
						ERR_CONTINUE(!view);

						WGPURenderPassDepthStencilAttachment dsa = WGPU_RENDER_PASS_DEPTH_STENCIL_ATTACHMENT_INIT;
						dsa.view = view;
						if (has_depth) {
							dsa.depthLoadOp = clear_depth ? WGPULoadOp_Clear : WGPULoadOp_Load;
							dsa.depthStoreOp = WGPUStoreOp_Store;
							dsa.depthClearValue = CLAMP(cmd.clear_depth_stencil_texture.depth, 0.0f, 1.0f);
						}
						if (has_stencil) {
							dsa.stencilLoadOp = clear_stencil ? WGPULoadOp_Clear : WGPULoadOp_Load;
							dsa.stencilStoreOp = WGPUStoreOp_Store;
							dsa.stencilClearValue = cmd.clear_depth_stencil_texture.stencil;
						}

						WGPURenderPassDescriptor rp_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
						rp_desc.colorAttachmentCount = 0;
						rp_desc.colorAttachments = nullptr;
						rp_desc.depthStencilAttachment = &dsa;

						WGPURenderPassEncoder rp_enc = wgpuCommandEncoderBeginRenderPass(r_state.encoder, &rp_desc);
						if (rp_enc) {
							wgpuRenderPassEncoderEnd(rp_enc);
							wgpuRenderPassEncoderRelease(rp_enc);
						}
						wgpuTextureViewRelease(view);
					}
				}
				_mark_texture_used(tex);
				_record_texture_used_in_batch(tex);
			} break;

			case WebGPUCommandList::CmdType::BEGIN_RENDER_PASS: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: nested command_begin_render_pass.");
				r_state.render_pass = reinterpret_cast<const RenderPass *>(uintptr_t(cmd.begin_render_pass.render_pass.id));
				r_state.framebuffer = reinterpret_cast<Framebuffer *>(uintptr_t(cmd.begin_render_pass.framebuffer.id));
				r_state.subpass_index = 0;
				multiview_pass_begin = i;
				if (r_state.render_pass && r_state.view_index == 0 && r_state.render_pass->view_count > 1) {
					initial_push_constants = r_state.push_constants_data;
					initial_index_format = r_state.index_format;
				}
				r_state.render_area = cmd.begin_render_pass.rect;
				r_state.has_viewport = false;
				r_state.has_scissor = false;
				r_state.vertex_count = 0;
				r_state.index = {};
				r_state.has_blend_constants = false;
				r_state.has_stencil_reference = false;
				r_state.render_pipeline = nullptr;
				for (uint32_t g = 0; g < ReplayState::MAX_BIND_GROUPS; g++) {
					r_state.render_sets[g].set = nullptr;
					r_state.render_sets[g].dynamic_slices.clear();
				}

				replay_clear_values.resize(cmd.data_count);
				if (cmd.data_count > 0) {
					memcpy(replay_clear_values.ptr(), p_cmd_list.get_array<RenderPassClearValue>(cmd.data_offset), cmd.data_count * sizeof(RenderPassClearValue));
				}

				const AttachmentClear *overrides = cmd.aux_count > 0 ? p_cmd_list.get_array<AttachmentClear>(cmd.aux_offset) : nullptr;
				_begin_subpass(r_state, overrides, cmd.aux_count);
			} break;

			case WebGPUCommandList::CmdType::NEXT_RENDER_SUBPASS: {
				_end_subpass(r_state);
				r_state.subpass_index++;
				const AttachmentClear *overrides = cmd.aux_count > 0 ? p_cmd_list.get_array<AttachmentClear>(cmd.aux_offset) : nullptr;
				_begin_subpass(r_state, overrides, cmd.aux_count);
			} break;

			case WebGPUCommandList::CmdType::END_RENDER_PASS: {
				_end_subpass(r_state);
				if (r_state.render_pass && r_state.view_index + 1 < r_state.render_pass->view_count) {
					// Emulated multiview: replay the pass for the next view.
					r_state.view_index++;
					r_state.push_constants_data = initial_push_constants;
					r_state.index_format = initial_index_format;
					r_state.skip_render_pass = false;
					i = multiview_pass_begin - 1;
					break;
				}
				r_state.view_index = 0;
				r_state.render_pass = nullptr;
				r_state.framebuffer = nullptr;
				r_state.subpass_index = 0;
				r_state.skip_render_pass = false;
				r_state.has_viewport = false;
				r_state.has_scissor = false;
			} break;

			case WebGPUCommandList::CmdType::SET_VIEWPORT: {
				if (!r_state.framebuffer) {
					break;
				}
				Rect2i rect = cmd.viewport_scissor.rect;
				if (rect.size.x <= 0 || rect.size.y <= 0) {
					uint32_t x = 0, y = 0, w = 0, h = 0;
					_clamp_rect_to_fb(rect, r_state.framebuffer->width, r_state.framebuffer->height, x, y, w, h);
					rect = Rect2i(x, y, w, h);
				} else {
					const int32_t limit = limits.maxTextureDimension2D;
					for (int axis = 0; axis < 2; axis++) {
						rect.size[axis] = MIN(rect.size[axis], limit);
						rect.position[axis] = CLAMP(rect.position[axis], -2 * limit, 2 * limit - 1 - rect.size[axis]);
					}
				}
				r_state.current_viewport = rect;
				_apply_viewport(r_state);
				r_state.has_viewport = true;
			} break;

			case WebGPUCommandList::CmdType::SET_SCISSOR: {
				if (!r_state.framebuffer) {
					break;
				}
				uint32_t x = 0, y = 0, w = 0, h = 0;
				_clamp_rect_to_fb(cmd.viewport_scissor.rect, r_state.framebuffer->width, r_state.framebuffer->height, x, y, w, h);
				r_state.current_scissor = Rect2i(int32_t(x), int32_t(y), int32_t(w), int32_t(h));
				r_state.has_scissor = true;
				_apply_scissor(r_state);
			} break;

			case WebGPUCommandList::CmdType::CLEAR_ATTACHMENTS: {
				const AttachmentClear *clears = p_cmd_list.get_array<AttachmentClear>(cmd.data_offset);
				const Rect2i *rects = p_cmd_list.get_array<Rect2i>(cmd.aux_offset);
				_replay_clear_attachments(r_state, clears, cmd.data_count, rects, cmd.aux_count);
			} break;

			case WebGPUCommandList::CmdType::BIND_VERTEX_BUFFERS: {
				if (cmd.data_count > MIN(limits.maxVertexBuffers, ReplayState::MAX_VERTEX_BUFFERS)) {
					// No pipeline exists for so many either, so only these draws are left out.
					ERR_PRINT_ONCE(vformat("WebGPU: a draw needs %d vertex buffers, but this device has %d.", cmd.data_count, limits.maxVertexBuffers));
					break;
				}
				r_state.vertex_count = MAX(r_state.vertex_count, cmd.data_count);
				const WebGPUCommandList::VertexBufferBinding *bindings = p_cmd_list.get_array<WebGPUCommandList::VertexBufferBinding>(cmd.data_offset);
				for (uint32_t b = 0; b < cmd.data_count; b++) {
					if (!bindings[b].buffer.id) {
						r_state.vertices[b] = {};
						_apply_vertex_buffer(r_state, b);
						continue;
					}
					Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(bindings[b].buffer.id));
					ERR_CONTINUE(!buf || !buf->gpu);
					const uint64_t off = bindings[b].offset;
					if (off < buf->alloc_size) {
						Error err = _upload_cpu_buffer_range(r_state, buf, off, buf->alloc_size - off);
						if (err != OK) {
							return err;
						}
					}
					_mark_used(buf);
					r_state.vertices[b] = { buf->gpu, off, WGPU_WHOLE_SIZE };
					_apply_vertex_buffer(r_state, b);
				}
			} break;

			case WebGPUCommandList::CmdType::BIND_INDEX_BUFFER: {
				Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(cmd.bind_index_buffer.buffer.id));
				ERR_CONTINUE(!buf || !buf->gpu);
				const uint64_t off = cmd.bind_index_buffer.offset;
				if (off < buf->alloc_size) {
					Error err = _upload_cpu_buffer_range(r_state, buf, off, buf->alloc_size - off);
					if (err != OK) {
						return err;
					}
				}
				_mark_used(buf);
				const WGPUIndexFormat idx_fmt = (cmd.bind_index_buffer.format == INDEX_BUFFER_FORMAT_UINT16) ? WGPUIndexFormat_Uint16 : WGPUIndexFormat_Uint32;
				r_state.index = { buf->gpu, off, WGPU_WHOLE_SIZE };
				r_state.index_format = idx_fmt;
				_apply_index_buffer(r_state);
			} break;

			case WebGPUCommandList::CmdType::SET_BLEND_CONSTANTS: {
				const Color &c = cmd.blend_constants.constants;
				WGPUColor wgpu_c = { double(c.r), double(c.g), double(c.b), double(c.a) };
				r_state.blend_constant = wgpu_c;
				if (r_state.pass_encoder && r_state.render_pipeline && !r_state.render_pipeline->has_static_blend_constant && r_state.render_pipeline->uses_blend_constant) {
					_set_blend_constant(r_state, wgpu_c);
				}
				r_state.has_blend_constants = true;
			} break;

			case WebGPUCommandList::CmdType::SET_LINE_WIDTH: {
				if (cmd.line_width.width != 1.0f) {
					ERR_PRINT_ONCE("WebGPU: line width other than 1.0 is not supported.");
				}
			} break;

			case WebGPUCommandList::CmdType::BIND_RENDER_PIPELINE: {
				Pipeline *pipe = cmd.bind_pipeline.pipeline.id ? reinterpret_cast<Pipeline *>(uintptr_t(cmd.bind_pipeline.pipeline.id)) : nullptr;
				if (r_state.render_pipeline != pipe) {
					r_state.render_pipeline = pipe;
					r_state.render_pipeline_dirty = true;
					r_state.render_sets_dirty_mask = 0xFFFFFFFFU;
					r_state.push_constants_dirty = true;
				}
			} break;

			case WebGPUCommandList::CmdType::BIND_RENDER_UNIFORM_SETS: {
				const UniformSetID *sets = p_cmd_list.get_array<UniformSetID>(cmd.data_offset);
				const uint32_t *slices = cmd.aux_count > 0 ? p_cmd_list.get_array<uint32_t>(cmd.aux_offset) : nullptr;
				uint32_t slice_cursor = 0;
				for (uint32_t s = 0; s < cmd.bind_uniform_sets.set_count; s++) {
					const uint32_t group_idx = cmd.bind_uniform_sets.first_set_index + s;
					UniformSet *uset = (s < cmd.data_count && sets[s].id) ? reinterpret_cast<UniformSet *>(uintptr_t(sets[s].id)) : nullptr;
					const uint32_t dyn_count = uset ? uset->dynamic_buffers.size() : 0U;
					if (group_idx < ReplayState::MAX_BIND_GROUPS) {
						ReplayState::BoundUniformSetSlot &slot = r_state.render_sets[group_idx];
						slot.set = uset;
						slot.dynamic_slices.resize(dyn_count);
						for (uint32_t d = 0; d < dyn_count; d++) {
							slot.dynamic_slices[d] = (slices && slice_cursor < cmd.aux_count) ? slices[slice_cursor] : uset->dynamic_buffers[d]->slice;
							slice_cursor++;
						}
						r_state.render_sets_dirty_mask |= (1U << group_idx);
					} else {
						slice_cursor += dyn_count;
					}
				}
			} break;

			case WebGPUCommandList::CmdType::BIND_PUSH_CONSTANTS: {
				if (cmd.data_count == 0) {
					break;
				}
				_write_push_constants(p_cmd_list, cmd, r_state.push_constants_data);
				r_state.push_constants_dirty = true;
			} break;

			case WebGPUCommandList::CmdType::DRAW: {
				if (!_prepare_render_draw(r_state, false)) {
					break;
				}
				wgpuRenderPassEncoderDraw(
						r_state.pass_encoder,
						cmd.draw.vertex_count,
						cmd.draw.instance_count,
						cmd.draw.base_vertex,
						cmd.draw.first_instance);
			} break;

			case WebGPUCommandList::CmdType::DRAW_INDEXED: {
				if (!_prepare_render_draw(r_state, true)) {
					break;
				}
				wgpuRenderPassEncoderDrawIndexed(
						r_state.pass_encoder,
						cmd.draw_indexed.index_count,
						cmd.draw_indexed.instance_count,
						cmd.draw_indexed.first_index,
						cmd.draw_indexed.vertex_offset,
						cmd.draw_indexed.first_instance);
			} break;

			case WebGPUCommandList::CmdType::DRAW_INDIRECT:
			case WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT: {
				const bool indexed = (cmd.type == WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT);
				if (cmd.draw_indirect.draw_count == 0) {
					break;
				}
				Buffer *ind_buf = reinterpret_cast<Buffer *>(uintptr_t(cmd.draw_indirect.indirect_buffer.id));
				ERR_CONTINUE(!ind_buf || !ind_buf->gpu);
				const uint32_t min_stride = indexed ? 20U : 16U;
				const uint32_t stride = cmd.draw_indirect.stride > 0 ? cmd.draw_indirect.stride : min_stride;
				const uint64_t total_bytes = uint64_t(cmd.draw_indirect.draw_count - 1U) * stride + min_stride;
				Error err = _upload_cpu_buffer_range(r_state, ind_buf, cmd.draw_indirect.offset, total_bytes);
				if (err != OK) {
					return err;
				}
				_mark_used(ind_buf);
				if (!_prepare_render_draw(r_state, indexed)) {
					break;
				}
				for (uint32_t d = 0; d < cmd.draw_indirect.draw_count; d++) {
					const uint64_t draw_off = cmd.draw_indirect.offset + uint64_t(d) * stride;
					if (indexed) {
						wgpuRenderPassEncoderDrawIndexedIndirect(r_state.pass_encoder, ind_buf->gpu, draw_off);
					} else {
						wgpuRenderPassEncoderDrawIndirect(r_state.pass_encoder, ind_buf->gpu, draw_off);
					}
				}
			} break;

			case WebGPUCommandList::CmdType::DRAW_INDIRECT_COUNT:
			case WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT_COUNT: {
				const bool indexed = (cmd.type == WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT_COUNT);
				if (cmd.draw_indirect.draw_count == 0) {
					break;
				}
				Buffer *ind_buf = reinterpret_cast<Buffer *>(uintptr_t(cmd.draw_indirect.indirect_buffer.id));
				Buffer *cnt_buf = cmd.draw_indirect.count_buffer.id ? reinterpret_cast<Buffer *>(uintptr_t(cmd.draw_indirect.count_buffer.id)) : nullptr;
				ERR_CONTINUE(!ind_buf || !ind_buf->gpu);

				uint32_t draw_count = cmd.draw_indirect.draw_count;
				if (cnt_buf) {
					_mark_used(cnt_buf);
					if (cnt_buf->cpu && cmd.draw_indirect.count_buffer_offset + sizeof(uint32_t) <= cnt_buf->alloc_size) {
						uint32_t cpu_count = 0;
						memcpy(&cpu_count, cnt_buf->cpu + cmd.draw_indirect.count_buffer_offset, sizeof(uint32_t));
						draw_count = MIN(draw_count, cpu_count);
					} else {
						WARN_PRINT_ONCE("WebGPU: multi-draw-indirect count buffer is unavailable; issuing max_draw_count draws without modifying user buffer.");
					}
				}
				if (draw_count == 0) {
					break;
				}

				const uint32_t min_stride = indexed ? 20U : 16U;
				const uint32_t stride = cmd.draw_indirect.stride > 0 ? cmd.draw_indirect.stride : min_stride;
				const uint64_t total_bytes = uint64_t(draw_count - 1U) * stride + min_stride;
				Error err = _upload_cpu_buffer_range(r_state, ind_buf, cmd.draw_indirect.offset, total_bytes);
				if (err != OK) {
					return err;
				}
				_mark_used(ind_buf);
				if (!_prepare_render_draw(r_state, indexed)) {
					break;
				}
				for (uint32_t d = 0; d < draw_count; d++) {
					const uint64_t draw_off = cmd.draw_indirect.offset + uint64_t(d) * stride;
					if (indexed) {
						wgpuRenderPassEncoderDrawIndexedIndirect(r_state.pass_encoder, ind_buf->gpu, draw_off);
					} else {
						wgpuRenderPassEncoderDrawIndirect(r_state.pass_encoder, ind_buf->gpu, draw_off);
					}
				}
			} break;

			case WebGPUCommandList::CmdType::BIND_COMPUTE_PIPELINE: {
				Pipeline *pipe = cmd.bind_pipeline.pipeline.id ? reinterpret_cast<Pipeline *>(uintptr_t(cmd.bind_pipeline.pipeline.id)) : nullptr;
				if (r_state.compute_pipeline != pipe) {
					r_state.compute_pipeline = pipe;
					r_state.compute_pipeline_dirty = true;
					r_state.compute_sets_dirty_mask = 0xFFFFFFFFU;
					r_state.push_constants_dirty = true;
				}
			} break;

			case WebGPUCommandList::CmdType::BIND_COMPUTE_UNIFORM_SETS: {
				const UniformSetID *sets = p_cmd_list.get_array<UniformSetID>(cmd.data_offset);
				const uint32_t *slices = cmd.aux_count > 0 ? p_cmd_list.get_array<uint32_t>(cmd.aux_offset) : nullptr;
				uint32_t slice_cursor = 0;
				for (uint32_t s = 0; s < cmd.bind_uniform_sets.set_count; s++) {
					const uint32_t group_idx = cmd.bind_uniform_sets.first_set_index + s;
					UniformSet *uset = (s < cmd.data_count && sets[s].id) ? reinterpret_cast<UniformSet *>(uintptr_t(sets[s].id)) : nullptr;
					const uint32_t dyn_count = uset ? uset->dynamic_buffers.size() : 0U;
					if (group_idx < ReplayState::MAX_BIND_GROUPS) {
						ReplayState::BoundUniformSetSlot &slot = r_state.compute_sets[group_idx];
						slot.set = uset;
						slot.dynamic_slices.resize(dyn_count);
						for (uint32_t d = 0; d < dyn_count; d++) {
							slot.dynamic_slices[d] = (slices && slice_cursor < cmd.aux_count) ? slices[slice_cursor] : uset->dynamic_buffers[d]->slice;
							slice_cursor++;
						}
						r_state.compute_sets_dirty_mask |= (1U << group_idx);
					} else {
						slice_cursor += dyn_count;
					}
				}
			} break;

			case WebGPUCommandList::CmdType::DISPATCH: {
				if (!_prepare_compute_dispatch(r_state)) {
					break;
				}
				wgpuComputePassEncoderDispatchWorkgroups(
						r_state.compute_encoder,
						cmd.dispatch.x_groups,
						cmd.dispatch.y_groups,
						cmd.dispatch.z_groups);
			} break;

			case WebGPUCommandList::CmdType::DISPATCH_INDIRECT: {
				Buffer *ind_buf = reinterpret_cast<Buffer *>(uintptr_t(cmd.dispatch_indirect.indirect_buffer.id));
				ERR_CONTINUE(!ind_buf || !ind_buf->gpu);
				Error err = _upload_cpu_buffer_range(r_state, ind_buf, cmd.dispatch_indirect.offset, 12ULL);
				if (err != OK) {
					return err;
				}
				_mark_used(ind_buf);
				if (!_prepare_compute_dispatch(r_state)) {
					break;
				}
				wgpuComputePassEncoderDispatchWorkgroupsIndirect(
						r_state.compute_encoder,
						ind_buf->gpu,
						cmd.dispatch_indirect.offset);
			} break;

			case WebGPUCommandList::CmdType::WRITE_TIMESTAMP: {
				_end_compute_pass(r_state);
				ERR_FAIL_COND_V_MSG(r_state.pass_encoder != nullptr, ERR_INVALID_DATA, "WebGPU: command_timestamp_write replayed inside an open render pass.");
				_write_timestamp(r_state, reinterpret_cast<QueryPool *>(uintptr_t(cmd.write_timestamp.pool.id)), cmd.write_timestamp.index);
			} break;
		}
	}
	_resolve_timestamps(r_state);
	return OK;
}

Error RenderingDeviceDriverWebGPU::command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) {
	ERR_FAIL_COND_V(!p_cmd_queue.id, ERR_INVALID_PARAMETER);
	Fence *fence = p_cmd_fence.id ? reinterpret_cast<Fence *>(uintptr_t(p_cmd_fence.id)) : nullptr;
#ifdef THREADS_ENABLED
	if (!Thread::is_main_thread()) {
		ERR_FAIL_COND_V_MSG(p_swap_chains.size(), ERR_INVALID_PARAMETER, "WebGPU: workers cannot present.");
		LocalVector<StagingWrite> writes;
		auto snapshot = [&](Buffer *p_src, uint64_t p_offset, uint64_t p_size) {
			if (!p_src->cpu || p_src->is_dynamic() || !p_size || p_offset >= p_src->alloc_size) {
				return;
			}
			// Include the padding required by writeBuffer and tail copies.
			StagingWrite write;
			write.buffer = p_src;
			write.offset = p_offset & ~3ULL;
			const uint64_t end = STEPIFY(MIN(p_src->alloc_size, p_offset + p_size), 4ULL);
			write.bytes.resize(end - write.offset);
			memcpy(write.bytes.ptr(), p_src->cpu + write.offset, write.bytes.size());
			writes.push_back(std::move(write));
		};

		LocalVector<WebGPUCommandList> lists;
		lists.resize(p_cmd_buffers.size());
		for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
			WebGPUCommandList *list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffers[i].id));
			ERR_FAIL_NULL_V(list, ERR_INVALID_PARAMETER);
			for (const WebGPUCommandList::Cmd &cmd : list->cmds) {
				if (cmd.type == WebGPUCommandList::CmdType::COPY_BUFFER) {
					Buffer *src = reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer.src_buffer.id));
					const BufferCopyRegion *regions = list->get_array<BufferCopyRegion>(cmd.data_offset);
					for (uint32_t r = 0; r < cmd.data_count; r++) {
						snapshot(src, regions[r].src_offset, regions[r].size);
					}
				} else if (cmd.type == WebGPUCommandList::CmdType::COPY_BUFFER_TO_TEXTURE) {
					Buffer *src = reinterpret_cast<Buffer *>(uintptr_t(cmd.copy_buffer_texture.buffer.id));
					Texture *tex = reinterpret_cast<Texture *>(uintptr_t(cmd.copy_buffer_texture.texture.id));
					const BufferTextureCopyRegion *regions = list->get_array<BufferTextureCopyRegion>(cmd.data_offset);
					for (uint32_t r = 0; r < cmd.data_count; r++) {
						const BufferTextureCopyRegion &reg = regions[r];
						WGPUTexelCopyBufferInfo info = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
						WGPUExtent3D size = WGPU_EXTENT_3D_INIT;
						snapshot(src, reg.buffer_offset, _copy_layout(tex, reg, _aspect_enum_to_wgpu(reg.texture_subresource.aspect), info, size));
					}
				} else {
					ERR_FAIL_V_MSG(ERR_INVALID_DATA, "WebGPU: transfer workers may only submit buffer copies and barriers.");
				}
			}
			lists[i].cmds = std::move(list->cmds);
			lists[i].arena = std::move(list->arena);
		}
		if (fence) {
			fence->generation = 0;
			fence->detached = true;
		}
		uint64_t upload_bytes = 0;
		for (const StagingWrite &write : writes) {
			upload_bytes += write.bytes.size();
		}
		queued_upload_bytes.add(upload_bytes);
		_on_device([this, upload_bytes, lists = std::move(lists), writes = std::move(writes)]() mutable {
			queued_upload_bytes.sub(upload_bytes);
			LocalVector<CommandBufferID> ids;
			for (WebGPUCommandList &list : lists) {
				ids.push_back(CommandBufferID(&list));
			}
			ERR_FAIL_COND_MSG(_execute(ids, nullptr, false, &writes) != OK && !device_lost, "WebGPU: transfer submission failed.");
		});
		return OK;
	}
#endif
	DeviceScope scope(this);
	return _execute(p_cmd_buffers, fence, p_swap_chains.size() != 0, nullptr);
}

Error RenderingDeviceDriverWebGPU::_execute(VectorView<CommandBufferID> p_cmd_buffers, Fence *p_fence, bool p_present, const LocalVector<StagingWrite> *p_writes) {
	if (device_lost) {
		ERR_PRINT_ONCE("WebGPU: cannot execute commands because the device was lost.");
		return FAILED;
	}
	WGPUQueue queue = context_driver ? context_driver->wgpu_queue() : nullptr;
	ERR_FAIL_NULL_V_MSG(queue, FAILED, "WebGPU: cannot execute commands without a valid queue.");

	if (!p_writes) {
		_wait_for_used_pipelines(p_cmd_buffers);
		if (device_lost) {
			ERR_FAIL_V_MSG(FAILED, "WebGPU: device was lost while waiting for pipelines.");
		}
	}

	replay_uploaded_ranges.clear();
	replay_batch++;
	replay_acquired_swap_chains.clear();

	prewritten_ranges.clear();
	if (p_writes) {
		for (const StagingWrite &write : *p_writes) {
			// A worker may have queued a transfer before its GPU allocation failed.
			// Replay skips copies involving missing handles; preserve unrelated uploads.
			ERR_CONTINUE_MSG(!write.buffer->gpu, "WebGPU: skipping a staged upload because its GPU buffer could not be created.");
			wgpuQueueWriteBuffer(queue, write.buffer->gpu, write.offset, write.bytes.ptr(), write.bytes.size());
		}
	} else {
		_upload_dirty_persistent_buffers(queue);
		_prewrite_copy_sources(queue, p_cmd_buffers);
	}

	WGPUCommandBuffer final_cmd_buf = nullptr;
	if (p_cmd_buffers.size() != 0) {
		encoder_readback_start = pending_readbacks.size();
		auto discard_encoder = [&]() {
			// A split may already have submitted earlier copies in this generation.
			pending_readbacks.resize(encoder_readback_start);
			for (PushConstantRing &ring : push_rings) {
				ring.staging.clear();
				ring.cursor = ring.submit_start;
			}
			_release_acquired_swap_chains();
			_submit_and_signal(p_fence, nullptr);
		};

		ReplayState state;
		state.writes = p_writes;
		state.queue = queue;
		state.encoder = wgpuDeviceCreateCommandEncoder(device, nullptr);
		if (!state.encoder) {
			discard_encoder();
			ERR_FAIL_V_MSG(FAILED, "WebGPU: failed to create command encoder.");
		}

		Error replay_err = OK;
		for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
			if (!p_cmd_buffers[i].id) {
				continue;
			}
			const WebGPUCommandList *cmd_list = reinterpret_cast<const WebGPUCommandList *>(uintptr_t(p_cmd_buffers[i].id));
			replay_err = _replay_command_buffer(state, *cmd_list);
			if (replay_err != OK) {
				break;
			}
		}

		if (state.pass_encoder) {
			_end_subpass(state);
		}
		if (state.compute_encoder) {
			_end_compute_pass(state);
		}

		if (replay_err != OK) {
			if (state.encoder) {
				wgpuCommandEncoderRelease(state.encoder);
			}
			discard_encoder();
			return replay_err;
		}

		final_cmd_buf = wgpuCommandEncoderFinish(state.encoder, nullptr);
		wgpuCommandEncoderRelease(state.encoder);
		state.encoder = nullptr;
		if (!final_cmd_buf) {
			discard_encoder();
			ERR_FAIL_V_MSG(FAILED, "WebGPU: failed to finish command encoder.");
		}
		_push_ring_flush(queue);
	}

	if (final_cmd_buf || p_fence || p_present) {
		Error err = _submit_and_signal(p_fence, final_cmd_buf);
		_release_acquired_swap_chains();
		if (err != OK) {
			return err;
		}
	} else {
		_release_acquired_swap_chains();
	}
	if (!has_jspi) {
		_start_readbacks();
	}

	// emdawnwebgpu does not support wgpuSurfacePresent (it aborts); the browser
	// composites the canvas texture automatically when the task returns to the event loop.
	return OK;
}

void RenderingDeviceDriverWebGPU::command_queue_free(CommandQueueID p_cmd_queue) {
}

// ----- POOL -----

RDD::CommandPoolID RenderingDeviceDriverWebGPU::command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) {
	ERR_FAIL_COND_V(!p_cmd_queue_family.id, CommandPoolID());
	CommandPool *pool = memnew(CommandPool);
	pool->type = p_cmd_buffer_type;
	return CommandPoolID(pool);
}

bool RenderingDeviceDriverWebGPU::command_pool_reset(CommandPoolID p_cmd_pool) {
	ERR_FAIL_COND_V(!p_cmd_pool.id, false);
	CommandPool *pool = reinterpret_cast<CommandPool *>(uintptr_t(p_cmd_pool.id));
	for (uint32_t i = 0; i < pool->buffers.size(); i++) {
		pool->buffers[i]->clear();
	}
	return true;
}

void RenderingDeviceDriverWebGPU::command_pool_free(CommandPoolID p_cmd_pool) {
	_on_device([=] {
		ERR_FAIL_COND(!p_cmd_pool.id);
		CommandPool *pool = reinterpret_cast<CommandPool *>(uintptr_t(p_cmd_pool.id));
		for (uint32_t i = 0; i < pool->buffers.size(); i++) {
			memdelete(pool->buffers[i]);
		}
		pool->buffers.clear();
		memdelete(pool);
	});
}

// ----- BUFFER -----

RDD::CommandBufferID RenderingDeviceDriverWebGPU::command_buffer_create(CommandPoolID p_cmd_pool) {
	ERR_FAIL_COND_V(!p_cmd_pool.id, CommandBufferID());
	CommandPool *pool = reinterpret_cast<CommandPool *>(uintptr_t(p_cmd_pool.id));
	WebGPUCommandList *cmd_list = memnew(WebGPUCommandList);
	cmd_list->is_secondary = (pool->type == COMMAND_BUFFER_TYPE_SECONDARY);
	pool->buffers.push_back(cmd_list);
	return CommandBufferID(cmd_list);
}

bool RenderingDeviceDriverWebGPU::command_buffer_begin(CommandBufferID p_cmd_buffer) {
	ERR_FAIL_COND_V(!p_cmd_buffer.id, false);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	cmd_list->clear();
	cmd_list->is_secondary = false;
	return true;
}

bool RenderingDeviceDriverWebGPU::command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) {
	ERR_FAIL_COND_V(!p_cmd_buffer.id, false);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	cmd_list->clear();
	cmd_list->is_secondary = true;
	cmd_list->secondary_render_pass = p_render_pass;
	cmd_list->secondary_subpass = p_subpass;
	cmd_list->secondary_framebuffer = p_framebuffer;
	return true;
}

void RenderingDeviceDriverWebGPU::command_buffer_end(CommandBufferID p_cmd_buffer) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
}

void RenderingDeviceDriverWebGPU::command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *primary = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	for (uint32_t i = 0; i < p_secondary_cmd_buffers.size(); i++) {
		if (!p_secondary_cmd_buffers[i].id) {
			continue;
		}
		const WebGPUCommandList *secondary = reinterpret_cast<const WebGPUCommandList *>(uintptr_t(p_secondary_cmd_buffers[i].id));
		primary->append_secondary(*secondary);
	}
}

/********************/
/**** SWAP CHAIN ****/
/********************/

WGPUTextureFormat RenderingDeviceDriverWebGPU::_swap_chain_wanted_format(const SwapChain *p_swap_chain) const {
	const bool hdr = context_driver->surface_get_hdr_output_enabled(p_swap_chain->surface_id);
	return hdr ? WGPUTextureFormat_RGBA16Float : p_swap_chain->sdr_format;
}

void RenderingDeviceDriverWebGPU::_swap_chain_free_targets(SwapChain *p_swap_chain) {
	if (p_swap_chain->framebuffer.id) {
		framebuffer_free(p_swap_chain->framebuffer);
		p_swap_chain->framebuffer = FramebufferID();
	}
	if (p_swap_chain->render_pass.id) {
		render_pass_free(p_swap_chain->render_pass);
		p_swap_chain->render_pass = RenderPassID();
	}
}

// Clears the canvas, so this waits until the picture is ready to be drawn.
void RenderingDeviceDriverWebGPU::_swap_chain_configure(SwapChain *p_swap_chain) {
	WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
	config.device = device;
	config.format = p_swap_chain->wgpu_format;
	config.usage = WGPUTextureUsage_RenderAttachment;
	config.width = p_swap_chain->width;
	config.height = p_swap_chain->height;
	// With per-pixel transparency the page shows through, as the desktop does on Windows.
	config.alphaMode = OS::get_singleton()->is_layered_allowed() ? WGPUCompositeAlphaMode_Premultiplied : WGPUCompositeAlphaMode_Opaque;
	config.presentMode = WGPUPresentMode_Fifo;
	WGPUSurfaceColorManagement color_management = WGPU_SURFACE_COLOR_MANAGEMENT_INIT;
	if (p_swap_chain->wgpu_format != p_swap_chain->sdr_format) { // HDR.
		// The values stay sRGB encoded, but those above 1 are brighter than SDR white.
		color_management.colorSpace = WGPUPredefinedColorSpace_SRGB;
		color_management.toneMappingMode = WGPUToneMappingMode_Extended;
		config.nextInChain = &color_management.chain;
	}
	wgpuSurfaceConfigure(p_swap_chain->wgpu_surface, &config);
	p_swap_chain->configuration_pending = false;
}

// No recorded command may use the old render pass and framebuffer any more.
Error RenderingDeviceDriverWebGPU::_swap_chain_set_format(SwapChain *p_swap_chain, WGPUTextureFormat p_format) {
	const DataFormat rd_fmt = _wgpu_format_to_rd(p_format);
	ERR_FAIL_COND_V_MSG(rd_fmt == DATA_FORMAT_MAX, ERR_CANT_CREATE, vformat("WebGPU: unsupported swap chain format %d.", int(p_format)));
	_swap_chain_free_targets(p_swap_chain);

	Attachment att;
	att.format = rd_fmt;
	att.samples = TEXTURE_SAMPLES_1;
	att.load_op = ATTACHMENT_LOAD_OP_DONT_CARE;
	att.store_op = ATTACHMENT_STORE_OP_STORE;

	Subpass subpass;
	AttachmentReference color_ref;
	color_ref.attachment = 0;
	color_ref.aspect.set_flag(TEXTURE_ASPECT_COLOR_BIT);
	subpass.color_references.push_back(color_ref);

	p_swap_chain->render_pass = render_pass_create(att, subpass, {}, 1, AttachmentReference());
	ERR_FAIL_COND_V_MSG(!p_swap_chain->render_pass.id, ERR_CANT_CREATE, "WebGPU: failed to create swap chain render pass.");

	Texture *placeholder = p_swap_chain->placeholder_texture;
	placeholder->format.format = rd_fmt;
	placeholder->wgpu_format = p_format;
	placeholder->view_format = rd_fmt;
	p_swap_chain->framebuffer = framebuffer_create(p_swap_chain->render_pass, TextureID(placeholder), 0, 0);
	ERR_FAIL_COND_V_MSG(!p_swap_chain->framebuffer.id, ERR_CANT_CREATE, "WebGPU: failed to create swap chain framebuffer.");

	p_swap_chain->wgpu_format = p_format;
	p_swap_chain->data_format = rd_fmt;
	return OK;
}

RDD::SwapChainID RenderingDeviceDriverWebGPU::swap_chain_create(RenderingContextDriver::SurfaceID p_surface) {
	DeviceScope scope(this);
	ERR_FAIL_NULL_V_MSG(context_driver, SwapChainID(), "WebGPU: context driver is null.");
	WGPUSurface wgpu_surf = context_driver->surface_get_wgpu(p_surface);
	ERR_FAIL_NULL_V_MSG(wgpu_surf, SwapChainID(), "WebGPU: invalid surface for swap chain.");

	WGPUSurfaceCapabilities caps = WGPU_SURFACE_CAPABILITIES_INIT;
	WGPUStatus status = wgpuSurfaceGetCapabilities(wgpu_surf, adapter, &caps);
	ERR_FAIL_COND_V_MSG(status != WGPUStatus_Success || caps.formatCount == 0 || !caps.formats, SwapChainID(), "WebGPU: failed to query surface capabilities.");

	WGPUTextureFormat chosen_wgpu_fmt = WGPUTextureFormat_Undefined;
	bool hdr_supported = false;
	for (size_t i = 0; i < caps.formatCount; i++) {
		if (caps.formats[i] == WGPUTextureFormat_RGBA16Float) {
			hdr_supported = true;
		} else if (chosen_wgpu_fmt == WGPUTextureFormat_Undefined && (caps.formats[i] == WGPUTextureFormat_BGRA8Unorm || caps.formats[i] == WGPUTextureFormat_RGBA8Unorm)) {
			chosen_wgpu_fmt = caps.formats[i];
		}
	}
	if (chosen_wgpu_fmt == WGPUTextureFormat_Undefined) {
		chosen_wgpu_fmt = caps.formats[0];
	}
	wgpuSurfaceCapabilitiesFreeMembers(caps);

	SwapChain *sc = memnew(SwapChain);
	sc->surface_id = p_surface;
	sc->wgpu_surface = wgpu_surf;
	sc->sdr_format = chosen_wgpu_fmt;
	sc->hdr_supported = hdr_supported;

	Texture *placeholder = memnew(Texture);
	placeholder->format.samples = TEXTURE_SAMPLES_1;
	placeholder->format.texture_type = TEXTURE_TYPE_2D;
	placeholder->format.usage_bits = TEXTURE_USAGE_COLOR_ATTACHMENT_BIT;
	placeholder->format.mipmaps = 1;
	placeholder->format.array_layers = 1;
	placeholder->format.depth = 1;
	placeholder->view_dim = WGPUTextureViewDimension_2D;
	placeholder->mip_count = 1;
	placeholder->layer_count = 1;
	placeholder->is_swap_chain_image = true;
	placeholder->swap_chain = sc;
	sc->placeholder_texture = placeholder;

	if (_swap_chain_set_format(sc, chosen_wgpu_fmt) != OK) {
		swap_chain_free(SwapChainID(sc));
		return SwapChainID();
	}

	context_driver->surface_set_needs_resize(p_surface, true);
	return SwapChainID(sc);
}

Error RenderingDeviceDriverWebGPU::swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) {
	DeviceScope scope(this);
	ERR_FAIL_COND_V(!p_cmd_queue.id, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(!p_swap_chain.id, ERR_INVALID_PARAMETER);
	ERR_FAIL_NULL_V_MSG(device, ERR_UNCONFIGURED, "WebGPU: device is not initialized.");
	ERR_FAIL_NULL_V_MSG(context_driver, ERR_UNCONFIGURED, "WebGPU: context driver is null.");

	SwapChain *sc = reinterpret_cast<SwapChain *>(uintptr_t(p_swap_chain.id));
	const uint32_t width = context_driver->surface_get_width(sc->surface_id);
	const uint32_t height = context_driver->surface_get_height(sc->surface_id);
	if (width == 0 || height == 0) {
		return ERR_CANT_CREATE;
	}

	const WGPUTextureFormat format = _swap_chain_wanted_format(sc);
	if (format != sc->wgpu_format) {
		Error err = _swap_chain_set_format(sc, format);
		if (err != OK) {
			return err;
		}
	}

	sc->width = width;
	sc->height = height;
	sc->configured = true;
	sc->configuration_pending = true;

	if (sc->placeholder_texture) {
		sc->placeholder_texture->format.width = width;
		sc->placeholder_texture->format.height = height;
	}
	if (sc->framebuffer.id) {
		Framebuffer *fb = reinterpret_cast<Framebuffer *>(uintptr_t(sc->framebuffer.id));
		fb->width = width;
		fb->height = height;
	}

	context_driver->surface_set_needs_resize(sc->surface_id, false);
	return OK;
}

RDD::FramebufferID RenderingDeviceDriverWebGPU::swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) {
	DeviceScope scope(this);
	r_resize_required = false;
	ERR_FAIL_COND_V(!p_cmd_queue.id, FramebufferID());
	ERR_FAIL_COND_V(!p_swap_chain.id, FramebufferID());
	ERR_FAIL_NULL_V(context_driver, FramebufferID());

	SwapChain *sc = reinterpret_cast<SwapChain *>(uintptr_t(p_swap_chain.id));
	if (_swap_chain_wanted_format(sc) != sc->wgpu_format) {
		// Commands of this frame can use the old render pass: let RD flush them before the resize.
		r_resize_required = true;
		return FramebufferID();
	}
	if (!sc->configured || context_driver->surface_get_needs_resize(sc->surface_id)) {
		Error err = swap_chain_resize(p_cmd_queue, p_swap_chain, frame_queue_size);
		if (err != OK) {
			return FramebufferID();
		}
	}

	// Do not call wgpuSurfaceGetCurrentTexture here: RD may wait between acquire and submit,
	// and the canvas texture must not be held across a wait. Replay acquires it at submit time.
	return sc->framebuffer;
}

RDD::RenderPassID RenderingDeviceDriverWebGPU::swap_chain_get_render_pass(SwapChainID p_swap_chain) {
	ERR_FAIL_COND_V(!p_swap_chain.id, RenderPassID());
	const SwapChain *sc = reinterpret_cast<const SwapChain *>(uintptr_t(p_swap_chain.id));
	return sc->render_pass;
}

RDD::DataFormat RenderingDeviceDriverWebGPU::swap_chain_get_format(SwapChainID p_swap_chain) {
	ERR_FAIL_COND_V(!p_swap_chain.id, DATA_FORMAT_MAX);
	const SwapChain *sc = reinterpret_cast<const SwapChain *>(uintptr_t(p_swap_chain.id));
	return sc->data_format;
}

RDD::ColorSpace RenderingDeviceDriverWebGPU::swap_chain_get_color_space(SwapChainID p_swap_chain) {
	return COLOR_SPACE_REC709_NONLINEAR_SRGB;
}

bool RenderingDeviceDriverWebGPU::swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) {
	ERR_FAIL_COND_V(!p_swap_chain.id, false);
	const SwapChain *sc = reinterpret_cast<const SwapChain *>(uintptr_t(p_swap_chain.id));
	return sc->hdr_supported;
}

void RenderingDeviceDriverWebGPU::swap_chain_free(SwapChainID p_swap_chain) {
	DeviceScope scope(this);
	ERR_FAIL_COND(!p_swap_chain.id);
	SwapChain *sc = reinterpret_cast<SwapChain *>(uintptr_t(p_swap_chain.id));
	if (sc->configured && sc->wgpu_surface) {
		wgpuSurfaceUnconfigure(sc->wgpu_surface);
		sc->configured = false;
	}
	_swap_chain_free_targets(sc);
	if (sc->placeholder_texture) {
		memdelete(sc->placeholder_texture);
		sc->placeholder_texture = nullptr;
	}
	memdelete(sc);
}

/*********************/
/**** FRAMEBUFFER ****/
/*********************/

RDD::FramebufferID RenderingDeviceDriverWebGPU::framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) {
	ERR_FAIL_COND_V(!p_render_pass.id, FramebufferID());
	Framebuffer *fb = memnew(Framebuffer);
	fb->width = p_width;
	fb->height = p_height;
	fb->layers = 1;
	fb->attachments.resize(p_attachments.size());
	for (uint32_t i = 0; i < p_attachments.size(); i++) {
		Texture *tex = p_attachments[i].id ? reinterpret_cast<Texture *>(uintptr_t(p_attachments[i].id)) : nullptr;
		fb->attachments[i] = tex;
		if (tex && tex->layer_count > fb->layers) {
			fb->layers = tex->layer_count;
		}
	}
	return FramebufferID(fb);
}

void RenderingDeviceDriverWebGPU::framebuffer_free(FramebufferID p_framebuffer) {
	_on_device([=] {
		ERR_FAIL_COND(!p_framebuffer.id);
		Framebuffer *fb = reinterpret_cast<Framebuffer *>(uintptr_t(p_framebuffer.id));
		_framebuffer_free_unused_target(fb);
		memdelete(fb);
	});
}

/****************/
/**** SHADER ****/
/****************/
// Implemented in rendering_device_driver_webgpu_shader.cpp.

/*********************/
/**** UNIFORM SET ****/
/*********************/
// uniform_set_create, uniform_set_free, uniform_sets_have_linear_pools,
// uniform_sets_get_dynamic_offsets are implemented in rendering_device_driver_webgpu_shader.cpp.

// ----- COMMANDS -----

void RenderingDeviceDriverWebGPU::command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {
	// Bind groups and CPU buffer uploads are prepared lazily before draw/dispatch.
}

/******************/
/**** TRANSFER ****/
/******************/

void RenderingDeviceDriverWebGPU::command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::CLEAR_BUFFER;
	cmd.clear_buffer.buffer = p_buffer;
	cmd.clear_buffer.offset = p_offset;
	cmd.clear_buffer.size = p_size;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_src_buffer.id);
	ERR_FAIL_COND(!p_dst_buffer.id);
	if (p_regions.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::COPY_BUFFER;
	cmd.copy_buffer.src_buffer = p_src_buffer;
	cmd.copy_buffer.dst_buffer = p_dst_buffer;
	cmd.data_offset = cmd_list->push_array(p_regions.ptr(), p_regions.size());
	cmd.data_count = p_regions.size();
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_src_texture.id);
	ERR_FAIL_COND(!p_dst_texture.id);
	ERR_FAIL_COND_MSG(reinterpret_cast<const Texture *>(uintptr_t(p_src_texture.id))->wgpu_format == WGPUTextureFormat_Depth24PlusStencil8, "WebGPU: D24S8 textures cannot be copied on this device.");
	ERR_FAIL_COND_MSG(reinterpret_cast<const Texture *>(uintptr_t(p_dst_texture.id))->wgpu_format == WGPUTextureFormat_Depth24PlusStencil8, "WebGPU: D24S8 textures cannot be copied on this device.");
	if (p_regions.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::COPY_TEXTURE;
	cmd.copy_texture.src_texture = p_src_texture;
	cmd.copy_texture.dst_texture = p_dst_texture;
	cmd.data_offset = cmd_list->push_array(p_regions.ptr(), p_regions.size());
	cmd.data_count = p_regions.size();
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_src_texture.id);
	ERR_FAIL_COND(!p_dst_texture.id);
	ERR_FAIL_COND_MSG(reinterpret_cast<const Texture *>(uintptr_t(p_src_texture.id))->wgpu_format == WGPUTextureFormat_Depth24PlusStencil8, "WebGPU: D24S8 textures cannot be copied on this device.");
	ERR_FAIL_COND_MSG(reinterpret_cast<const Texture *>(uintptr_t(p_dst_texture.id))->wgpu_format == WGPUTextureFormat_Depth24PlusStencil8, "WebGPU: D24S8 textures cannot be copied on this device.");
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::RESOLVE_TEXTURE;
	cmd.resolve_texture.src_texture = p_src_texture;
	cmd.resolve_texture.dst_texture = p_dst_texture;
	cmd.resolve_texture.src_layer = p_src_layer;
	cmd.resolve_texture.src_mipmap = p_src_mipmap;
	cmd.resolve_texture.dst_layer = p_dst_layer;
	cmd.resolve_texture.dst_mipmap = p_dst_mipmap;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_texture.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::CLEAR_COLOR_TEXTURE;
	cmd.clear_color_texture.texture = p_texture;
	cmd.clear_color_texture.color = p_color;
	cmd.clear_color_texture.subresources = p_subresources;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_texture.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::CLEAR_DEPTH_STENCIL_TEXTURE;
	cmd.clear_depth_stencil_texture.texture = p_texture;
	cmd.clear_depth_stencil_texture.depth = p_depth;
	cmd.clear_depth_stencil_texture.stencil = p_stencil;
	cmd.clear_depth_stencil_texture.subresources = p_subresources;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_src_buffer.id);
	ERR_FAIL_COND(!p_dst_texture.id);
	ERR_FAIL_COND_MSG(reinterpret_cast<const Texture *>(uintptr_t(p_dst_texture.id))->wgpu_format == WGPUTextureFormat_Depth24PlusStencil8, "WebGPU: D24S8 textures cannot be copied on this device.");
	if (p_regions.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::COPY_BUFFER_TO_TEXTURE;
	cmd.copy_buffer_texture.buffer = p_src_buffer;
	cmd.copy_buffer_texture.texture = p_dst_texture;
	cmd.data_offset = cmd_list->push_array(p_regions.ptr(), p_regions.size());
	cmd.data_count = p_regions.size();
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_src_texture.id);
	ERR_FAIL_COND(!p_dst_buffer.id);
	ERR_FAIL_COND_MSG(reinterpret_cast<const Texture *>(uintptr_t(p_src_texture.id))->wgpu_format == WGPUTextureFormat_Depth24PlusStencil8, "WebGPU: D24S8 textures cannot be copied on this device.");
	if (p_regions.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::COPY_TEXTURE_TO_BUFFER;
	cmd.copy_buffer_texture.buffer = p_dst_buffer;
	cmd.copy_buffer_texture.texture = p_src_texture;
	cmd.data_offset = cmd_list->push_array(p_regions.ptr(), p_regions.size());
	cmd.data_count = p_regions.size();
	cmd_list->cmds.push_back(cmd);
}

/******************/
/**** PIPELINE ****/
/******************/
// pipeline_free, render_pipeline_create, compute_pipeline_create are implemented
// in rendering_device_driver_webgpu_pipeline.cpp.

// ----- BINDING -----

void RenderingDeviceDriverWebGPU::command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	if (p_data.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BIND_PUSH_CONSTANTS;
	cmd.push_constants.shader = p_shader;
	cmd.push_constants.first_index = p_first_index;
	cmd.data_offset = cmd_list->push_array(p_data.ptr(), p_data.size());
	cmd.data_count = p_data.size();
	cmd_list->cmds.push_back(cmd);
}

// ----- CACHE -----

bool RenderingDeviceDriverWebGPU::pipeline_cache_create(const Vector<uint8_t> &p_data) {
	return false;
}

void RenderingDeviceDriverWebGPU::pipeline_cache_free() {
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
	ERR_FAIL_COND_V(p_view_count > MAX_EMULATED_VIEWS, RenderPassID());
	RenderPass *rp = memnew(RenderPass);
	rp->view_count = MAX(1U, p_view_count);
	rp->attachments.resize(p_attachments.size());
	for (uint32_t i = 0; i < p_attachments.size(); i++) {
		rp->attachments[i] = p_attachments[i];
	}

	rp->subpasses.resize(p_subpasses.size());
	for (uint32_t i = 0; i < p_subpasses.size(); i++) {
		rp->subpasses[i] = p_subpasses[i];
	}

	// Precompute the first and last subpass that touches each attachment so replay knows
	// when to force Store (used by a later subpass) and Load (used by an earlier subpass).
	rp->first_use_subpass.resize(p_attachments.size());
	rp->last_use_subpass.resize(p_attachments.size());
	for (uint32_t i = 0; i < p_attachments.size(); i++) {
		rp->first_use_subpass[i] = UINT32_MAX;
		rp->last_use_subpass[i] = 0;
	}

	auto mark_attachment = [&](uint32_t p_att_idx, uint32_t p_subpass_idx) {
		if (p_att_idx == AttachmentReference::UNUSED || p_att_idx >= rp->attachments.size()) {
			return;
		}
		if (rp->first_use_subpass[p_att_idx] == UINT32_MAX) {
			rp->first_use_subpass[p_att_idx] = p_subpass_idx;
		}
		rp->last_use_subpass[p_att_idx] = p_subpass_idx;
	};

	for (uint32_t s = 0; s < rp->subpasses.size(); s++) {
		const Subpass &sp = rp->subpasses[s];
		for (uint32_t i = 0; i < sp.color_references.size(); i++) {
			mark_attachment(sp.color_references[i].attachment, s);
		}
		for (uint32_t i = 0; i < sp.resolve_references.size(); i++) {
			mark_attachment(sp.resolve_references[i].attachment, s);
		}
		for (uint32_t i = 0; i < sp.input_references.size(); i++) {
			mark_attachment(sp.input_references[i].attachment, s);
		}
		mark_attachment(sp.depth_stencil_reference.attachment, s);
		mark_attachment(sp.depth_resolve_reference.attachment, s);
	}

	// First reads have no writable attachment on which to express a load clear.
	rp->initial_clears.resize(rp->subpasses.size());
	for (uint32_t i = 0; i < rp->attachments.size(); i++) {
		const uint32_t s = rp->first_use_subpass[i];
		const Attachment &att = rp->attachments[i];
		if (s == UINT32_MAX || (att.load_op != ATTACHMENT_LOAD_OP_CLEAR && att.stencil_load_op != ATTACHMENT_LOAD_OP_CLEAR)) {
			continue;
		}
		const Subpass &sp = rp->subpasses[s];
		const AttachmentReference &ds = sp.depth_stencil_reference;
		bool writable = ds.attachment == i && ds.layout != TEXTURE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
		for (const AttachmentReference &ref : sp.color_references) {
			writable |= ref.attachment == i;
		}
		if (writable) {
			continue;
		}
		RenderPass::InitialClear clear;
		const WGPUTextureFormat format = _format_to_wgpu(att.format);
		if (_wgpu_format_has_depth(format) || _wgpu_format_has_stencil(format)) {
			clear.target.depth_stencil_reference.attachment = i;
		} else {
			AttachmentReference ref;
			ref.attachment = i;
			clear.target.color_references.push_back(ref);
		}
		clear.resolve_only = ds.attachment != i;
		for (const AttachmentReference &ref : sp.input_references) {
			if (ref.attachment == i) {
				clear.resolve_only = false;
			}
		}
		rp->initial_clears[s].push_back(clear);
	}

	return RenderPassID(rp);
}

void RenderingDeviceDriverWebGPU::render_pass_free(RenderPassID p_render_pass) {
	_on_device([=] {
		ERR_FAIL_COND(!p_render_pass.id);
		RenderPass *rp = reinterpret_cast<RenderPass *>(uintptr_t(p_render_pass.id));
		memdelete(rp);
	});
}

// ----- COMMANDS -----

void RenderingDeviceDriverWebGPU::command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_render_pass.id);
	ERR_FAIL_COND(!p_framebuffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BEGIN_RENDER_PASS;
	cmd.begin_render_pass.render_pass = p_render_pass;
	cmd.begin_render_pass.framebuffer = p_framebuffer;
	cmd.begin_render_pass.rect = p_rect;
	cmd.data_offset = cmd_list->push_array(p_clear_values.ptr(), p_clear_values.size());
	cmd.data_count = p_clear_values.size();

	cmd_list->in_render_pass = true;
	cmd_list->current_pass_cmd_idx = cmd_list->cmds.size();
	cmd_list->current_subpass = 0;
	cmd_list->subpass_has_draw = false;
	cmd_list->current_render_pass = p_render_pass;
	cmd_list->current_framebuffer = p_framebuffer;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_end_render_pass(CommandBufferID p_cmd_buffer) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::END_RENDER_PASS;
	cmd_list->cmds.push_back(cmd);

	cmd_list->in_render_pass = false;
	cmd_list->current_pass_cmd_idx = UINT32_MAX;
	cmd_list->current_subpass = 0;
	cmd_list->subpass_has_draw = false;
	cmd_list->current_render_pass = RenderPassID();
	cmd_list->current_framebuffer = FramebufferID();
}

void RenderingDeviceDriverWebGPU::command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::NEXT_RENDER_SUBPASS;
	cmd_list->current_pass_cmd_idx = cmd_list->cmds.size();
	cmd_list->current_subpass++;
	cmd_list->subpass_has_draw = false;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	if (p_viewports.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::SET_VIEWPORT;
	cmd.viewport_scissor.rect = p_viewports[0];
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	if (p_scissors.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::SET_SCISSOR;
	cmd.viewport_scissor.rect = p_scissors[0];
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	if (p_attachment_clears.size() == 0 || p_rects.size() == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));

	// If no draw has been recorded in the current subpass and the single clear rect covers
	// the entire framebuffer, fold it into the subpass's load op clear overrides.
	if (cmd_list->in_render_pass && !cmd_list->subpass_has_draw &&
			cmd_list->current_pass_cmd_idx < cmd_list->cmds.size() &&
			cmd_list->current_framebuffer.id && p_rects.size() == 1) {
		const Framebuffer *fb = reinterpret_cast<const Framebuffer *>(uintptr_t(cmd_list->current_framebuffer.id));
		const Rect2i &r = p_rects[0];
		if (r.position.x <= 0 && r.position.y <= 0 &&
				(r.position.x + r.size.x) >= int32_t(fb->width) &&
				(r.position.y + r.size.y) >= int32_t(fb->height)) {
			WebGPUCommandList::Cmd &pass_cmd = cmd_list->cmds[cmd_list->current_pass_cmd_idx];
			if (pass_cmd.aux_count == 0) {
				pass_cmd.aux_offset = cmd_list->push_array(p_attachment_clears.ptr(), p_attachment_clears.size());
				pass_cmd.aux_count = p_attachment_clears.size();
			} else {
				const uint32_t old_offset = pass_cmd.aux_offset;
				const uint32_t old_count = pass_cmd.aux_count;
				const uint32_t total_count = old_count + p_attachment_clears.size();
				const uint32_t new_offset = cmd_list->alloc_arena(total_count * uint32_t(sizeof(AttachmentClear)));
				memcpy(cmd_list->arena.ptr() + new_offset, cmd_list->arena.ptr() + old_offset, old_count * sizeof(AttachmentClear));
				memcpy(cmd_list->arena.ptr() + new_offset + old_count * sizeof(AttachmentClear), p_attachment_clears.ptr(), p_attachment_clears.size() * sizeof(AttachmentClear));
				pass_cmd.aux_offset = new_offset;
				pass_cmd.aux_count = total_count;
			}
			return;
		}
	}

	WebGPUCommandList::Cmd cmd;
	// Later clears must not move ahead of this draw.
	cmd_list->subpass_has_draw = true;
	cmd.type = WebGPUCommandList::CmdType::CLEAR_ATTACHMENTS;
	cmd.data_offset = cmd_list->push_array(p_attachment_clears.ptr(), p_attachment_clears.size());
	cmd.data_count = p_attachment_clears.size();
	cmd.aux_offset = cmd_list->push_array(p_rects.ptr(), p_rects.size());
	cmd.aux_count = p_rects.size();
	cmd_list->cmds.push_back(cmd);
}

// Binding.

void RenderingDeviceDriverWebGPU::command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BIND_RENDER_PIPELINE;
	cmd.bind_pipeline.pipeline = p_pipeline;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	if (p_set_count == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));

	// Unpack per-dynamic-buffer slice indices at record time so replay uses exact slices.
	LocalVector<uint32_t> slices;
	uint32_t shift = 0;
	for (uint32_t i = 0; i < p_set_count; i++) {
		if (!p_uniform_sets[i].id) {
			continue;
		}
		const UniformSet *uset = reinterpret_cast<const UniformSet *>(uintptr_t(p_uniform_sets[i].id));
		for (uint32_t j = 0; j < uset->dynamic_buffers.size(); j++) {
			uint32_t slice = uset->dynamic_buffers[j]->slice;
			if (shift < 32U) {
				slice = (p_dynamic_offsets >> shift) & 0xFU;
				shift += 4U;
			}
			slices.push_back(slice);
		}
	}

	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BIND_RENDER_UNIFORM_SETS;
	cmd.bind_uniform_sets.shader = p_shader;
	cmd.bind_uniform_sets.first_set_index = p_first_set_index;
	cmd.bind_uniform_sets.set_count = p_set_count;
	cmd.data_offset = cmd_list->push_array(p_uniform_sets.ptr(), p_set_count);
	cmd.data_count = p_set_count;
	if (!slices.is_empty()) {
		cmd.aux_offset = cmd_list->push_array(slices.ptr(), slices.size());
		cmd.aux_count = slices.size();
	}
	cmd_list->cmds.push_back(cmd);
}

// Drawing.

void RenderingDeviceDriverWebGPU::command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DRAW;
	cmd.draw.vertex_count = p_vertex_count;
	cmd.draw.instance_count = p_instance_count;
	cmd.draw.base_vertex = p_base_vertex;
	cmd.draw.first_instance = p_first_instance;
	cmd_list->subpass_has_draw = true;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DRAW_INDEXED;
	cmd.draw_indexed.index_count = p_index_count;
	cmd.draw_indexed.instance_count = p_instance_count;
	cmd.draw_indexed.first_index = p_first_index;
	cmd.draw_indexed.vertex_offset = p_vertex_offset;
	cmd.draw_indexed.first_instance = p_first_instance;
	cmd_list->subpass_has_draw = true;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::_warn_indirect_first_instance() const {
	if (!features.indirect_first_instance) {
		WARN_PRINT_ONCE("WebGPU: indirect-first-instance is unavailable. Indirect draws with a nonzero first instance will be skipped.");
	}
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_indirect_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT;
	_warn_indirect_first_instance();
	cmd.draw_indirect.indirect_buffer = p_indirect_buffer;
	cmd.draw_indirect.offset = p_offset;
	cmd.draw_indirect.draw_count = p_draw_count;
	cmd.draw_indirect.stride = p_stride;
	cmd_list->subpass_has_draw = true;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_indirect_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT_COUNT;
	_warn_indirect_first_instance();
	cmd.draw_indirect.indirect_buffer = p_indirect_buffer;
	cmd.draw_indirect.offset = p_offset;
	cmd.draw_indirect.count_buffer = p_count_buffer;
	cmd.draw_indirect.count_buffer_offset = p_count_buffer_offset;
	cmd.draw_indirect.draw_count = p_max_draw_count;
	cmd.draw_indirect.stride = p_stride;
	cmd_list->subpass_has_draw = true;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_indirect_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DRAW_INDIRECT;
	_warn_indirect_first_instance();
	cmd.draw_indirect.indirect_buffer = p_indirect_buffer;
	cmd.draw_indirect.offset = p_offset;
	cmd.draw_indirect.draw_count = p_draw_count;
	cmd.draw_indirect.stride = p_stride;
	cmd_list->subpass_has_draw = true;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_indirect_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DRAW_INDIRECT_COUNT;
	_warn_indirect_first_instance();
	cmd.draw_indirect.indirect_buffer = p_indirect_buffer;
	cmd.draw_indirect.offset = p_offset;
	cmd.draw_indirect.count_buffer = p_count_buffer;
	cmd.draw_indirect.count_buffer_offset = p_count_buffer_offset;
	cmd.draw_indirect.draw_count = p_max_draw_count;
	cmd.draw_indirect.stride = p_stride;
	cmd_list->subpass_has_draw = true;
	cmd_list->cmds.push_back(cmd);
}

// Buffer binding.

void RenderingDeviceDriverWebGPU::command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	if (p_binding_count == 0) {
		return;
	}
	ERR_FAIL_NULL(p_buffers);
	ERR_FAIL_NULL(p_offsets);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	const uint32_t offset = cmd_list->alloc_arena(p_binding_count * uint32_t(sizeof(WebGPUCommandList::VertexBufferBinding)));
	WebGPUCommandList::VertexBufferBinding *dst = reinterpret_cast<WebGPUCommandList::VertexBufferBinding *>(cmd_list->arena.ptr() + offset);
	uint64_t dyn_mask = p_dynamic_offsets;
	for (uint32_t i = 0; i < p_binding_count; i++) {
		uint64_t buf_offset = p_offsets[i];
		if (p_buffers[i].id) {
			const Buffer *buf = reinterpret_cast<const Buffer *>(uintptr_t(p_buffers[i].id));
			if (buf->is_dynamic()) {
				const uint64_t slice_idx = dyn_mask & 0x3ULL;
				dyn_mask >>= 2ULL;
				buf_offset += slice_idx * buf->slice_stride;
			}
		}
		dst[i].buffer = p_buffers[i];
		dst[i].offset = buf_offset;
	}

	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BIND_VERTEX_BUFFERS;
	cmd.data_offset = offset;
	cmd.data_count = p_binding_count;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BIND_INDEX_BUFFER;
	cmd.bind_index_buffer.buffer = p_buffer;
	cmd.bind_index_buffer.format = p_format;
	cmd.bind_index_buffer.offset = p_offset;
	cmd_list->cmds.push_back(cmd);
}

// Dynamic state.

void RenderingDeviceDriverWebGPU::command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::SET_BLEND_CONSTANTS;
	cmd.blend_constants.constants = p_constants;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::SET_LINE_WIDTH;
	cmd.line_width.width = p_width;
	cmd_list->cmds.push_back(cmd);
}

// ----- PIPELINE -----
// render_pipeline_create is implemented in rendering_device_driver_webgpu_pipeline.cpp.

/*****************/
/**** COMPUTE ****/
/*****************/

// ----- COMMANDS -----

// Binding.

void RenderingDeviceDriverWebGPU::command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BIND_COMPUTE_PIPELINE;
	cmd.bind_pipeline.pipeline = p_pipeline;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	if (p_set_count == 0) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));

	LocalVector<uint32_t> slices;
	uint32_t shift = 0;
	for (uint32_t i = 0; i < p_set_count; i++) {
		if (!p_uniform_sets[i].id) {
			continue;
		}
		const UniformSet *uset = reinterpret_cast<const UniformSet *>(uintptr_t(p_uniform_sets[i].id));
		for (uint32_t j = 0; j < uset->dynamic_buffers.size(); j++) {
			uint32_t slice = uset->dynamic_buffers[j]->slice;
			if (shift < 32U) {
				slice = (p_dynamic_offsets >> shift) & 0xFU;
				shift += 4U;
			}
			slices.push_back(slice);
		}
	}

	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::BIND_COMPUTE_UNIFORM_SETS;
	cmd.bind_uniform_sets.shader = p_shader;
	cmd.bind_uniform_sets.first_set_index = p_first_set_index;
	cmd.bind_uniform_sets.set_count = p_set_count;
	cmd.data_offset = cmd_list->push_array(p_uniform_sets.ptr(), p_set_count);
	cmd.data_count = p_set_count;
	if (!slices.is_empty()) {
		cmd.aux_offset = cmd_list->push_array(slices.ptr(), slices.size());
		cmd.aux_count = slices.size();
	}
	cmd_list->cmds.push_back(cmd);
}

// Dispatching.

void RenderingDeviceDriverWebGPU::command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DISPATCH;
	cmd.dispatch.x_groups = p_x_groups;
	cmd.dispatch.y_groups = p_y_groups;
	cmd.dispatch.z_groups = p_z_groups;
	cmd_list->cmds.push_back(cmd);
}

void RenderingDeviceDriverWebGPU::command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	ERR_FAIL_COND(!p_indirect_buffer.id);
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::DISPATCH_INDIRECT;
	cmd.dispatch_indirect.indirect_buffer = p_indirect_buffer;
	cmd.dispatch_indirect.offset = p_offset;
	cmd_list->cmds.push_back(cmd);
}

// ----- PIPELINE -----
// compute_pipeline_create is implemented in rendering_device_driver_webgpu_pipeline.cpp.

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
	if (!features.timestamp_query) {
		// Return a non-null sentinel; timestamps read zero (matching Metal without timestamp queries).
		return QueryPoolID(uint64_t(1));
	}
	const uint32_t count = CLAMP(p_query_count, 1U, MAX_QUERY_SET_SIZE - 1);
	const uint64_t size = count * sizeof(uint64_t);
	const BufferID results = buffer_create(size, BUFFER_USAGE_TRANSFER_TO_BIT, MEMORY_ALLOCATION_TYPE_CPU, 0);
	ERR_FAIL_COND_V(!results, QueryPoolID());

	QueryPool *pool = memnew(QueryPool);
	pool->count = count;
	pool->results = reinterpret_cast<Buffer *>(uintptr_t(results.id));
	pool->results->readback_optional = true;
	_on_device([=] {
		WGPUQuerySetDescriptor set_desc = WGPU_QUERY_SET_DESCRIPTOR_INIT;
		set_desc.type = WGPUQueryType_Timestamp;
		set_desc.count = count + 1;
		pool->query_set = wgpuDeviceCreateQuerySet(device, &set_desc);
		WGPUBufferDescriptor buffer_desc = WGPU_BUFFER_DESCRIPTOR_INIT;
		buffer_desc.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc;
		buffer_desc.size = size;
		pool->resolve_buffer = wgpuDeviceCreateBuffer(device, &buffer_desc);
	});
	return QueryPoolID(pool);
}

// Null without the feature.
RenderingDeviceDriverWebGPU::QueryPool *RenderingDeviceDriverWebGPU::_query_pool_get(QueryPoolID p_pool_id) const {
	return features.timestamp_query ? reinterpret_cast<QueryPool *>(uintptr_t(p_pool_id.id)) : nullptr;
}

void RenderingDeviceDriverWebGPU::timestamp_query_pool_free(QueryPoolID p_pool_id) {
	QueryPool *pool = _query_pool_get(p_pool_id);
	if (!pool) {
		return;
	}
	_on_device([=] {
		_retire_resource(RetiredResource::KIND_QUERY_SET, pool->query_set, pool->last_use_generation);
		_retire_resource(RetiredResource::KIND_BUFFER, pool->resolve_buffer, pool->last_use_generation);
		_buffer_free(BufferID(pool->results));
		memdelete(pool);
	});
}

void RenderingDeviceDriverWebGPU::timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) {
	const QueryPool *pool = _query_pool_get(p_pool_id);
	const uint64_t *values = pool ? reinterpret_cast<const uint64_t *>(pool->results->cpu) : nullptr;
	const uint32_t count = pool ? MIN(p_query_count, pool->count) : 0;
	// RD's users subtract earlier results as unsigned numbers, but a browser can return 0 or a lower
	// value. So a result is at least the one before it, and leading zeros become the first real one.
	uint64_t last = 0;
	for (uint32_t i = 0; i < count && last == 0; i++) {
		last = values[i];
	}
	for (uint32_t i = 0; i < p_query_count; i++) {
		if (i < count) {
			last = MAX(last, values[i]);
		}
		r_results[i] = last;
	}
}

uint64_t RenderingDeviceDriverWebGPU::timestamp_query_result_to_time(uint64_t p_result) {
	return p_result; // Already in nanoseconds.
}

// Browsers only write timestamps at the start and the end of a pass, so this makes an empty one.
// The end counts, because Firefox writes the start on Vulkan before earlier work has finished.
// emdawnwebgpu can't leave the start out, so it goes to a spare query. That has to be the last one
// of the set: Firefox resets the queries between the two.
void RenderingDeviceDriverWebGPU::_write_timestamp(ReplayState &r_state, QueryPool *p_pool, uint32_t p_index) {
	ERR_FAIL_COND(!p_pool->query_set || !p_pool->resolve_buffer || !p_pool->results->gpu);
	WGPUPassTimestampWrites writes = WGPU_PASS_TIMESTAMP_WRITES_INIT;
	writes.querySet = p_pool->query_set;
	writes.beginningOfPassWriteIndex = p_pool->count;
	writes.endOfPassWriteIndex = p_index;
	WGPUComputePassDescriptor desc = WGPU_COMPUTE_PASS_DESCRIPTOR_INIT;
	desc.timestampWrites = &writes;
	WGPUComputePassEncoder pass = wgpuCommandEncoderBeginComputePass(r_state.encoder, &desc);
	wgpuComputePassEncoderEnd(pass);
	wgpuComputePassEncoderRelease(pass);
	_mark_used(p_pool);
	_mark_used(p_pool->results);

	if (r_state.query_pool != p_pool) {
		_resolve_timestamps(r_state);
		r_state.query_pool = p_pool;
		r_state.first_query = p_index;
		r_state.last_query = p_index;
	}
	r_state.first_query = MIN(r_state.first_query, p_index);
	r_state.last_query = MAX(r_state.last_query, p_index);
}

void RenderingDeviceDriverWebGPU::_resolve_timestamps(ReplayState &r_state) {
	QueryPool *pool = r_state.query_pool;
	if (!pool) {
		return;
	}
	r_state.query_pool = nullptr;
	_end_compute_pass(r_state);
	const uint32_t count = r_state.last_query - r_state.first_query + 1;
	const uint64_t offset = r_state.first_query * sizeof(uint64_t);
	const uint64_t size = count * sizeof(uint64_t);
	// Resolves to the start of the buffer: WebGPU wants a multiple of 256 there.
	wgpuCommandEncoderResolveQuerySet(r_state.encoder, pool->query_set, r_state.first_query, count, pool->resolve_buffer, 0);
	wgpuCommandEncoderCopyBufferToBuffer(r_state.encoder, pool->resolve_buffer, 0, pool->results->gpu, offset, size);
	_queue_readback(pool->results, offset, size);
}

// Commands.

void RenderingDeviceDriverWebGPU::command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) {
}

void RenderingDeviceDriverWebGPU::command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) {
	ERR_FAIL_COND(!p_cmd_buffer.id);
	const QueryPool *pool = _query_pool_get(p_pool_id);
	if (!pool || p_index >= pool->count) {
		return;
	}
	WebGPUCommandList *cmd_list = reinterpret_cast<WebGPUCommandList *>(uintptr_t(p_cmd_buffer.id));
	WebGPUCommandList::Cmd cmd;
	cmd.type = WebGPUCommandList::CmdType::WRITE_TIMESTAMP;
	cmd.write_timestamp.pool = p_pool_id;
	cmd.write_timestamp.index = p_index;
	cmd_list->cmds.push_back(cmd);
}

/****************/
/**** LABELS ****/
/****************/

void RenderingDeviceDriverWebGPU::command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) {
}

void RenderingDeviceDriverWebGPU::command_end_label(CommandBufferID p_cmd_buffer) {
}

/****************/
/**** DEBUG *****/
/****************/

void RenderingDeviceDriverWebGPU::command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) {
}

/********************/
/**** SUBMISSION ****/
/********************/

void RenderingDeviceDriverWebGPU::begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) {
	DeviceScope scope(this);
	if (!push_rings.is_empty()) {
		current_frame_slot = p_frame_index % push_rings.size();
		push_rings[current_frame_slot].cursor = 0;
		push_rings[current_frame_slot].submit_start = 0;
		// Bytes left by a failed replay would shift this frame's data off its offsets.
		push_rings[current_frame_slot].staging.clear();
	}
}

void RenderingDeviceDriverWebGPU::end_segment() {
}

/**************/
/**** MISC ****/
/**************/

void RenderingDeviceDriverWebGPU::set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) {
	_on_device([=] { _set_object_name(p_type, p_driver_id, p_name); });
}

void RenderingDeviceDriverWebGPU::_set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) {
	if (!p_driver_id.id) {
		return;
	}
	const CharString utf8 = p_name.utf8();
	const WGPUStringView label = WGPUStringView{ utf8.get_data(), size_t(utf8.length()) };
	switch (p_type) {
		case OBJECT_TYPE_BUFFER: {
			Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(p_driver_id.id));
			if (buf->gpu) {
				wgpuBufferSetLabel(buf->gpu, label);
			}
		} break;
		case OBJECT_TYPE_TEXTURE: {
			Texture *tex = reinterpret_cast<Texture *>(uintptr_t(p_driver_id.id));
			if (!tex->owner && tex->tex) {
				wgpuTextureSetLabel(tex->tex, label);
			}
			if (tex->view) {
				wgpuTextureViewSetLabel(tex->view, label);
			}
		} break;
		case OBJECT_TYPE_SAMPLER: {
			Sampler *samp = reinterpret_cast<Sampler *>(uintptr_t(p_driver_id.id));
			if (samp->sampler) {
				wgpuSamplerSetLabel(samp->sampler, label);
			}
		} break;
		case OBJECT_TYPE_SHADER: {
			Shader *shader = reinterpret_cast<Shader *>(uintptr_t(p_driver_id.id));
			shader->name = p_name;
		} break;
		case OBJECT_TYPE_PIPELINE: {
			Pipeline *pipe = reinterpret_cast<Pipeline *>(uintptr_t(p_driver_id.id));
			if (pipe->compute_pipeline) {
				wgpuComputePipelineSetLabel(pipe->compute_pipeline, label);
			}
			if (pipe->render_pipeline_undefined) {
				wgpuRenderPipelineSetLabel(pipe->render_pipeline_undefined, label);
			}
			if (pipe->render_pipeline_u16) {
				wgpuRenderPipelineSetLabel(pipe->render_pipeline_u16, label);
			}
			if (pipe->render_pipeline_u32) {
				wgpuRenderPipelineSetLabel(pipe->render_pipeline_u32, label);
			}
		} break;
		case OBJECT_TYPE_UNIFORM_SET:
		case OBJECT_TYPE_ACCELERATION_STRUCTURE:
		case OBJECT_TYPE_RAYTRACING_PIPELINE:
		default:
			break;
	}
}

uint64_t RenderingDeviceDriverWebGPU::get_resource_native_handle(DriverResource p_type, ID p_driver_id) {
	DeviceScope scope(this);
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
		case DRIVER_RESOURCE_RENDER_PIPELINE: {
			if (!p_driver_id.id) {
				return 0;
			}
			const Pipeline *pipe = reinterpret_cast<const Pipeline *>(uintptr_t(p_driver_id.id));
			return (uint64_t)(uintptr_t)pipe->render_pipeline_undefined;
		}
		case DRIVER_RESOURCE_COMPUTE_PIPELINE: {
			if (!p_driver_id.id) {
				return 0;
			}
			const Pipeline *pipe = reinterpret_cast<const Pipeline *>(uintptr_t(p_driver_id.id));
			return (uint64_t)(uintptr_t)pipe->compute_pipeline;
		}
		default: {
			return 0;
		}
	}
}

uint64_t RenderingDeviceDriverWebGPU::get_total_memory_used() {
	DeviceScope scope(this);
	return total_memory_used;
}

uint64_t RenderingDeviceDriverWebGPU::get_lazily_memory_used() {
	return 0;
}

uint64_t RenderingDeviceDriverWebGPU::limit_get(Limit p_limit) {
	switch (p_limit) {
		case LIMIT_MAX_BOUND_UNIFORM_SETS:
			// Push constants share group 3 with set 3 (see _shader_create_layouts()), so set 3 stays
			// bindable. Shaders can use at most four sets.
			return MIN(limits.maxBindGroups, 4U);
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
			return MIN(limits.maxVertexBuffers, ReplayState::MAX_VERTEX_BUFFERS);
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
		case SUPPORTS_HDR_OUTPUT:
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

RenderingDeviceDriverWebGPU::RenderingDeviceDriverWebGPU(RenderingContextDriverWebGPU *p_context_driver) :
		context_driver(p_context_driver) {
	frame_queue_size = MAX(2U, uint32_t(GLOBAL_GET("rendering/rendering_device/vsync/frame_queue_size")));
#ifdef THREADS_ENABLED
	MutexLock lock(live_drivers_mutex);
	live_drivers.push_back(this);
#endif
}

RenderingDeviceDriverWebGPU::~RenderingDeviceDriverWebGPU() {
#ifdef THREADS_ENABLED
	{
		MutexLock lock(live_drivers_mutex);
		live_drivers.erase(this);
	}
#endif
	DeviceScope scope(this);
	if (!device_lost && submitted_generation > completed_generation) {
		Fence idle_fence;
		idle_fence.generation = submitted_generation;
		fence_wait(FenceID(&idle_fence));
	}
	for (const auto &entry : shared_pipeline_layouts) {
		_retire_resource(RetiredResource::KIND_PIPELINE_LAYOUT, entry.value.layout, submitted_generation);
	}
	shared_pipeline_layouts.clear();
	for (const auto &entry : shared_layouts) {
		_retire_resource(RetiredResource::KIND_BIND_GROUP_LAYOUT, entry.value.layout, submitted_generation);
	}
	shared_layouts.clear();
	_clear_pipelines_shutdown();
	_sampled_copies_shutdown();
	while (!buffer_images.is_empty()) {
		_free_buffer_image(buffer_images[0]->source);
	}
	copy_scratch.release([this](WGPUBuffer p_buffer, uint64_t p_generation) {
		_retire_resource(RetiredResource::KIND_BUFFER, p_buffer, p_generation);
	});
	_push_ring_shutdown();
	if (empty_bind_group) {
		_retire_resource(RetiredResource::KIND_BIND_GROUP, empty_bind_group, submitted_generation);
		empty_bind_group = nullptr;
	}
	if (empty_bind_group_layout) {
		_retire_resource(RetiredResource::KIND_BIND_GROUP_LAYOUT, empty_bind_group_layout, submitted_generation);
		empty_bind_group_layout = nullptr;
	}
	_drain_retire_list(true);
	for (uint32_t i = 0; i < pending_submissions.size(); i++) {
		if (pending_submissions[i].context) {
			pending_submissions[i].context->driver = nullptr;
		}
	}
	pending_submissions.clear();
	if (device_lost_context) {
		device_lost_context->driver = nullptr;
	}
	// Other rendering devices share the loop, so leave no hold behind.
	if (held_generation != 0) {
		godot_js_webgpu_release();
	}
	for (SyncPipelineScope *scope : sync_pipeline_scopes) {
		scope->driver = nullptr;
		scope->pipeline = nullptr;
	}
	sync_pipeline_scopes.clear();
	for (PipelineJob *job : pipeline_jobs) {
		if (job->started) {
			job->driver = nullptr;
			job->pipeline = nullptr;
		} else {
			memdelete(job);
		}
	}
	pipeline_jobs.clear();
}
