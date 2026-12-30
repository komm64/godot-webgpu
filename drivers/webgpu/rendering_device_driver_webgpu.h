/**************************************************************************/
/*  rendering_device_driver_webgpu.h                                      */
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

#pragma once

#include "core/os/mutex.h"
#include "core/os/thread.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"
#include "drivers/webgpu/rendering_shader_container_webgpu.h"
#include "drivers/webgpu/webgpu_command_list.h"
#include "drivers/webgpu/webgpu_copy_scratch.h"
#include "servers/rendering/rendering_device_driver.h"

#include <webgpu/webgpu.h>

#include <string>
#include <string_view>

class RenderingContextDriverWebGPU;

// Pops the innermost error scope and prints its error, if any, once the
// browser reports it.
void webgpu_pop_error_scope(WGPUDevice p_device, const String &p_context_name);

// WebGPU only has 1x and 4x multisampling. Every other MSAA count (2x, 8x, ...)
// becomes 4x, so textures, render passes and pipelines always agree and RD's
// resolve attachments stay valid.
inline uint32_t webgpu_sample_count(RenderingDeviceCommons::TextureSamples p_samples) {
	return p_samples == RenderingDeviceCommons::TEXTURE_SAMPLES_1 ? 1U : 4U;
}

class RenderingDeviceDriverWebGPU : public RenderingDeviceDriver {
public:
	struct WorkDoneContext {
		RenderingDeviceDriverWebGPU *driver = nullptr;
		uint64_t generation = 0;
	};

	static void _on_work_done(WGPUQueueWorkDoneStatus p_status, WorkDoneContext *p_ctx);

private:
	void _pipeline_free(PipelineID p_pipeline);
	void _uniform_set_free(UniformSetID p_uniform_set);
	void _shader_free(ShaderID p_shader);
	void _set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name);
	void _texture_free(TextureID p_texture);
	void _buffer_free(BufferID p_buffer);

#ifdef THREADS_ENABLED
	struct DeviceOp {
		virtual void run() = 0;
		virtual ~DeviceOp() = default;
	};
	BinaryMutex device_ops_mutex;
	LocalVector<DeviceOp *> device_ops;
	SafeFlag device_ops_pending;
	uint32_t device_scopes = 0; // Main thread only.
	static void _flush_all_device_ops();
	void _queue_device_op(DeviceOp *p_op);
	void _device_ops_flush();

	// Workers that queue uploads faster than the main thread sends them wait in fence_wait(),
	// or loading while the main thread is busy could fill the heap with staging data.
	static constexpr uint64_t MAX_QUEUED_UPLOAD_BYTES = 64 * 1024 * 1024;
	// The wait ends anyway after this time: the main thread may be unable to help. Then no
	// upload waits until the queue is drained, or each would lose this time.
	static constexpr uint64_t MAX_UPLOAD_WAIT_USEC = 1000 * 1000;
	SafeNumeric<uint64_t> queued_upload_bytes;
	SafeFlag upload_wait_timed_out;
	void _wait_for_queued_uploads();
	static void _upload_flush_requested(void *);
#endif

	// Held while the main thread works with the device, also when it suspends there. A blocked main
	// thread can run the operations of a waiting worker at any lock, even one inside the allocator,
	// and they must not run in the middle of other device work. Does nothing on workers.
	struct DeviceScope {
#ifdef THREADS_ENABLED
		RenderingDeviceDriverWebGPU *driver;
		explicit DeviceScope(RenderingDeviceDriverWebGPU *p_driver, bool p_flush = true) :
				driver(Thread::is_main_thread() ? p_driver : nullptr) {
			if (driver) {
				if (p_flush) {
					driver->_device_ops_flush();
				}
				driver->device_scopes++;
			}
		}
		~DeviceScope() {
			if (driver) {
				driver->device_scopes--;
			}
		}
#else
		explicit DeviceScope(RenderingDeviceDriverWebGPU *, bool = true) {}
#endif
	};

	template <typename F>
	void _on_device(F &&p_op) {
#ifdef THREADS_ENABLED
		if (!Thread::is_main_thread()) {
			struct Op final : DeviceOp {
				F op;
				explicit Op(F &&p_func) : op(std::move(p_func)) {}
				void run() override { op(); }
			};
			_queue_device_op(memnew(Op(std::move(p_op))));
			return;
		}
#endif
		DeviceScope scope(this);
		p_op();
	}

	struct Fence {
		bool detached = false;
		uint64_t generation = 0;
	};

	struct PendingSubmission {
		uint64_t generation = 0;
		WGPUFuture future = {};
		WorkDoneContext *context = nullptr;
	};

	struct DeviceFeatures {
		bool shader_f16 = false;
		bool float32_filterable = false;
		bool float32_blendable = false;
		bool rg11b10ufloat_renderable = false;
		bool bgra8unorm_storage = false;
		bool depth32float_stencil8 = false;
		bool texture_compression_bc = false;
		bool texture_compression_bc_sliced_3d = false; // 3D textures. ETC2 has no such feature.
		bool texture_compression_etc2 = false;
		bool texture_compression_astc = false;
		bool texture_compression_astc_sliced_3d = false;
		bool timestamp_query = false;
		bool indirect_first_instance = false;
		bool depth_clip_control = false;
		bool subgroups = false;
		bool component_swizzle = false; // "texture-component-swizzle".
		bool formats_tier1 = false; // "texture-formats-tier1": storage for 8/16-bit one- and two-channel formats.
		bool formats_tier2 = false; // "texture-formats-tier2": reads and writes in one shader for more formats.
	};

	struct RetiredResource {
		enum Kind {
			KIND_BUFFER,
			KIND_TEXTURE,
			KIND_EXTERNAL_TEXTURE, // Belongs to the page, so it is released but not destroyed.
			KIND_TEXTURE_VIEW,
			KIND_SAMPLER,
			KIND_SHADER_MODULE,
			KIND_BIND_GROUP_LAYOUT,
			KIND_PIPELINE_LAYOUT,
			KIND_BIND_GROUP,
			KIND_RENDER_PIPELINE,
			KIND_COMPUTE_PIPELINE,
			KIND_QUERY_SET,
		};

		uint64_t generation = 0;
		Kind kind = KIND_BUFFER;
		void *handle = nullptr;
	};

	struct SwapChain;

	static constexpr uint32_t MAX_BUFFER_SLICES = 4; // buffer_get_dynamic_offsets() has 2 bits per buffer.

	struct ReadbackContext;
	struct Buffer {
		WGPUBuffer gpu = nullptr;
		uint64_t size = 0;
		uint64_t alloc_size = 0;
		BitField<BufferUsageBits> usage = {};
		uint8_t *cpu = nullptr;
		uint32_t slice_count = 1;
		uint32_t slice = 0;
		uint64_t slice_stride = 0;
		// Bytes to upload from the start of each slice. WebGPU buffers start zeroed, so only mapped slices need it.
		uint64_t dirty_size[MAX_BUFFER_SLICES] = {};
		bool slice_flushed = false; // The current slice was flushed since it was mapped.
		DataFormat texel_format = DATA_FORMAT_MAX;
		uint64_t last_use_generation = 0;
		// Download buffer: what the GPU wrote is copied back into `cpu`, see _resolve_readbacks()
		// and, without JSPI, _start_readbacks().
		bool readback = false;
		bool readback_optional = false; // RD can go on without the data, see _needs_readback().
		ReadbackContext *running_readback = nullptr; // Only without JSPI.
#ifdef DEBUG_ENABLED
		uint64_t last_frame_mapped = UINT64_MAX;
#endif

		_FORCE_INLINE_ bool is_dynamic() const {
			return usage.has_flag(BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT);
		}
	};

	struct SampledCopy;
	struct Texture {
		SampledCopy *sampled_copy = nullptr;
		SampledCopy *filterable_copy = nullptr; // A float16 copy only for Float layout slots.
		WGPUTexture tex = nullptr;
		WGPUTextureView view = nullptr;
		WGPUTextureView depth_view = nullptr; // Depth aspect of a depth-stencil view, for sampling.
		WGPUTextureView flat_view = nullptr; // First layer of a 2D array view, for shaders that declare a 2D texture.
		LocalVector<WGPUTextureView> layer_views; // Single-layer attachment views for emulated multiview, made on first use.
		Texture *owner = nullptr;
		TextureFormat format;
		WGPUTextureFormat wgpu_format = WGPUTextureFormat_Undefined;
		DataFormat view_format = DATA_FORMAT_MAX;
		WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_Undefined;
		uint32_t base_mip = 0;
		uint32_t mip_count = 1;
		uint32_t base_layer = 0;
		uint32_t layer_count = 1;
		char swizzle[5] = {};
		WGPUTextureUsage usage = WGPUTextureUsage_None;
		bool swizzled_copy = false; // Shaders read a sampled copy with the swizzle applied.
		bool copy_if_transparent = false; // They do so only if the owner has transparent texels.
		bool transparent_texels = false; // Owners only, see _bc1_has_transparent_texels().
		bool needs_shader_swizzle = false;
		bool is_swap_chain_image = false;
		bool is_external = false; // See texture_create_from_extension().
		SwapChain *swap_chain = nullptr;
		LocalVector<WGPUTextureFormat> view_formats;
		uint64_t alloc_size = 0;
		uint64_t last_use_generation = 0;
		uint64_t replay_batch = 0; // See _record_texture_used_in_batch().

		WGPUTextureView create_sampled_view(WGPUTexture p_texture, const WGPUTextureViewDescriptor &p_desc) const;

		_FORCE_INLINE_ bool reads_swizzled_copy() const {
			return swizzled_copy && (!copy_if_transparent || (owner ? owner : this)->transparent_texels);
		}
	};

	struct Sampler {
		WGPUSampler sampler = nullptr;
		uint64_t last_use_generation = 0;
	};

	struct LayoutHasher {
		static uint32_t hash(const Vector<uint64_t> &p_key) {
			return hash_murmur3_buffer(p_key.ptr(), p_key.size() * sizeof(uint64_t));
		}
	};
	struct SharedLayout {
		WGPUBindGroupLayout layout = nullptr;
		uint32_t users = 0;
	};
	HashMap<Vector<uint64_t>, SharedLayout, LayoutHasher> shared_layouts;
	struct SharedPipelineLayout {
		WGPUPipelineLayout layout = nullptr;
		uint32_t users = 0;
	};
	HashMap<Vector<uint64_t>, SharedPipelineLayout, LayoutHasher> shared_pipeline_layouts; // By bind group layouts.

	struct Shader {
		String source_name;
		String name;
		WGPUShaderModule modules[SHADER_STAGE_MAX] = {}; // See _shader_get_module().
		Ref<RenderingShaderContainerWebGPU> source;
		LocalVector<WGPUBindGroupLayout> bind_group_layouts;
		LocalVector<Vector<uint64_t>> layout_keys;
		WGPUPipelineLayout pipeline_layout = nullptr; // See _shader_get_pipeline_layout().
		RenderingShaderContainerWebGPU::WebGPUShaderManifest manifest;
		LocalVector<LocalVector<bool>> binding_has_dynamic_offset; // See has_dynamic_offset().
		// Per group, a bitset of texture and sampler bindings that no stage uses. They are
		// left out of the layout, so bind groups for it must leave them out too.
		LocalVector<LocalVector<uint64_t>> omitted_bindings;
		// Per group, a bitset of texture bindings whose layout entry requires filterable float.
		// A depth texture or an unsupported float32 texture reads a filterable copy there.
		LocalVector<LocalVector<uint64_t>> float_texture_bindings;
		// Float aliases of depth textures that are only read under a condition.
		struct ConditionalAlias {
			uint32_t group = 0;
			uint32_t binding = 0;
			WebGPUCondition condition;
		};
		LocalVector<ConditionalAlias> conditional_aliases; // At most 32. Others count as always read.
		// Per group, a bitset of texture bindings declared 2D. Other APIs read the first layer of a
		// 2D array view bound there; WebGPU rejects it, so the driver binds a view of that layer.
		LocalVector<LocalVector<uint64_t>> flat_texture_bindings;
		// Without native swizzles: per group, bitsets of the texture bindings that can read a swizzled
		// copy and of the storage images whose writes outdate one.
		LocalVector<LocalVector<uint64_t>> swizzled_texture_bindings;
		LocalVector<LocalVector<uint64_t>> writable_image_bindings;
		// Per group, a bitset of storage images that are buffers in the shader, and a mask of the
		// groups that have any. Their layout entry is a storage buffer (see BufferImage).
		LocalVector<LocalVector<uint64_t>> buffer_image_bindings;
		uint32_t buffer_image_group_mask = 0;
		// Storage images of a compute shader. Other APIs write them with the format of the bound
		// view; WebGPU wants the declared format, so a pipeline has a variant per set of formats
		// (see Pipeline::StorageVariant).
		struct StorageTexture {
			uint32_t group = 0;
			uint32_t uniform = 0; // Index in the group's list in the manifest.
			uint32_t binding = 0;
			uint32_t count = 0;
			DataFormat format = DATA_FORMAT_MAX;
			WGPUStorageTextureAccess access = WGPUStorageTextureAccess_WriteOnly;
		};
		LocalVector<StorageTexture> storage_textures;
		bool push_constant_dynamic_offset = false;
		bool push_constant_shared_with_set = false;
		uint32_t push_constant_size = 0;
		uint32_t push_constant_group = UINT32_MAX;
		uint32_t empty_bind_group_mask = 0;
		uint32_t compute_local_size[3] = {};
		uint64_t vertex_input_mask = 0;
		uint32_t fragment_output_mask = 0;
		BitField<ShaderStage> stages_bits = {};
		bool is_compute = false;
		LocalVector<ShaderSpecializationConstant> specialization_constants;
		// IDs of the specialization constants that the WGSL declares as u32 overrides. RD's INT
		// type covers both int and uint, and WebGPU rejects a negative value for a u32 override.
		LocalVector<uint32_t> unsigned_constant_ids;
		Vector<ImmutableSampler> immutable_samplers;

		struct PushBindGroupEntry {
			uint64_t ring_id = 0;
			WGPUBindGroup bind_group = nullptr;
			uint64_t last_use_generation = 0;
		};
		LocalVector<PushBindGroupEntry> push_bind_groups;

		uint64_t last_use_generation = 0;

		// Depends on what the shader uses, so a set made with a compatible shader can't store it.
		_FORCE_INLINE_ bool has_dynamic_offset(uint32_t p_group, uint32_t p_uniform) const {
			return p_group < binding_has_dynamic_offset.size() && p_uniform < binding_has_dynamic_offset[p_group].size() && binding_has_dynamic_offset[p_group][p_uniform];
		}
	};

	struct UniformSet {
		struct Binding {
			UniformType type = UNIFORM_TYPE_MAX;
			uint32_t rd_binding = 0;
			uint32_t wgpu_binding = 0;
			uint32_t binding_count = 0;
			uint32_t depth_alias_binding = UINT32_MAX; // Float alias of a depth texture (see the README).
			bool writable = false;
			Buffer *buffer = nullptr;
			Buffer *stand_in = nullptr; // Replaces the buffer if the layout has it in two writable slots.
			uint32_t texture_offset = 0;
			uint32_t texture_count = 0;
			uint32_t sampler_offset = 0;
			uint32_t sampler_count = 0;
		};

		struct CachedBindGroup {
			WGPUBindGroup bind_group = nullptr;
			WGPUBindGroupLayout layout = nullptr; // Referenced: its address must not be reused while it is the key.
			uint32_t frame_slice = 0;
			LocalVector<uint64_t> resource_key;
			uint64_t last_use_generation = 0;
			uint64_t lru_stamp = 0;
		};

		// A binding that may need a sampled copy, float aliases included.
		struct CopiedBinding {
			uint32_t binding = 0;
			Texture *texture = nullptr;
		};

		Shader *shader = nullptr;
		uint32_t set_index = 0;
		LocalVector<Binding> bindings; // One per uniform, in the order of the manifest.
		LocalVector<CopiedBinding> copied_bindings;
		LocalVector<Texture *> textures;
		LocalVector<Sampler *> samplers;
		LocalVector<Buffer *> dynamic_buffers;
		LocalVector<Buffer *> owned_buffers; // See Binding::stand_in.
		LocalVector<CachedBindGroup> cached_groups;
		uint64_t cache_lru_counter = 0;
		uint64_t resources_marked_batch = 0;
		uint64_t last_use_generation = 0;
	};

	struct PushBindingInfo {
		bool enabled = false;
		uint32_t binding = 0;
		WGPUBuffer buffer = nullptr;
		uint64_t ring_id = 0;
		uint32_t offset = 0;
		uint32_t size = 0;
		bool dynamic_offset = true;
	};

	WGPUBindGroup _uniform_set_get_bind_group(UniformSet *p_set, const Shader *p_shader, uint32_t p_group, const LocalVector<uint32_t> &p_dynamic_slices, const PushBindingInfo *p_push = nullptr, bool *r_retire_after_submit = nullptr);
	WGPUBindGroup _get_empty_bind_group();

	struct VertexFormat {
		struct Binding {
			uint32_t binding = 0;
			uint64_t stride = 0;
			WGPUVertexStepMode step_mode = WGPUVertexStepMode_Vertex;
			LocalVector<WGPUVertexAttribute> attributes;
		};
		LocalVector<Binding> bindings;
	};

	// WebGPU has no multiview: the translator reads gl_ViewIndex from this override and
	// the driver replays a multiview pass once per view.
	static constexpr uint32_t VIEW_INDEX_CONSTANT_ID = RenderingShaderContainerWebGPU::VIEW_INDEX_CONSTANT_ID;
	static constexpr uint32_t MAX_EMULATED_VIEWS = 4;

	struct Pipeline {
		bool is_compute = false;
		bool is_strip = false;
		bool enable_stencil = false;
		bool has_static_blend_constant = false;
		bool uses_blend_constant = false;
		bool blend_constant_is_alpha = false;
		uint32_t stencil_reference = 0;
		uint32_t sample_count = 1;
		Color blend_constant;
		Shader *shader = nullptr;
		uint32_t unread_alias_mask = 0; // Shader::conditional_aliases that the specialization constants turn off.
		WGPUComputePipeline compute_pipeline = nullptr;
		bool compute_requested = false;
		WGPURenderPipeline render_pipeline_undefined = nullptr;
		bool render_pipeline_failed = false; // Only for render_pipeline_undefined, not for the strip variants.
		WGPURenderPipeline render_pipeline_u16 = nullptr;
		WGPURenderPipeline render_pipeline_u32 = nullptr;
		bool u16_requested = false;
		bool u32_requested = false;

		// Immutable inputs, kept until the pipeline exists: a frame that can't wait creates it again.
		// Strips keep them for their index format variants, created on first use.
		struct RenderDesc {
			WGPUShaderModule vert_module = nullptr;
			WGPUShaderModule frag_module = nullptr;
			WGPUPipelineLayout pipeline_layout = nullptr;
			WGPUPrimitiveTopology topology = WGPUPrimitiveTopology_TriangleList;
			WGPUFrontFace front_face = WGPUFrontFace_CW;
			WGPUCullMode cull_mode = WGPUCullMode_None;
			bool unclipped_depth = false;
			uint32_t sample_count = 1;
			uint32_t sample_mask = 0xFFFFFFFFU;
			bool alpha_to_coverage = false;
			bool has_depth_stencil = false;
			WGPUDepthStencilState depth_stencil = WGPU_DEPTH_STENCIL_STATE_INIT;
			LocalVector<VertexFormat::Binding> vertex_bindings;
			LocalVector<WGPUColorTargetState> color_targets;
			LocalVector<WGPUBlendState> blend_states;
			LocalVector<bool> color_target_has_blend;
			LocalVector<PipelineSpecializationConstant> spec_constants;
			LocalVector<ShaderSpecializationConstant> shader_spec_constants;
			LocalVector<uint32_t> unsigned_constant_ids;
		};
		RenderDesc *render_desc = nullptr;
		// Multiview emulation: the same pipeline with the view index override set to 1, 2, ...
		Pipeline *next_view = nullptr;

		// Compute only: the same pipeline for bound storage image formats other than the declared
		// ones, one per Shader::StorageTexture. A failed variant is kept without a pipeline.
		struct StorageVariant {
			LocalVector<DataFormat> formats;
			Pipeline *pipeline = nullptr;
		};
		LocalVector<StorageVariant> storage_variants;
		LocalVector<PipelineSpecializationConstant> specialization_constants;

		uint64_t last_use_generation = 0;
	};

	// One create*PipelineAsync call, queued or in flight. Once started it is owned by
	// its callback, which publishes the handle unless the pipeline or driver is gone.
	struct PipelineJob {
		RenderingDeviceDriverWebGPU *driver = nullptr;
		Pipeline *pipeline = nullptr;
		WGPURenderPipeline *render_slot = nullptr;
		WGPUIndexFormat strip_index_format = WGPUIndexFormat_Undefined;
		String label;
		uint32_t program_hash = 0; // Render only: the shader modules and their constants.
		bool started = false;
		bool awaited = false;
	};

	// Tracks a synchronous pipeline creation's validation error scope so a failed
	// handle is dropped from the pipeline cache once the browser reports the error.
	struct SyncPipelineScope {
		RenderingDeviceDriverWebGPU *driver = nullptr;
		Pipeline *pipeline = nullptr;
		WGPURenderPipeline *render_slot = nullptr;
		WGPURenderPipeline render_handle = nullptr;
		WGPUComputePipeline compute_handle = nullptr;
	};

	struct PushConstantRing {
		WGPUBuffer gpu = nullptr;
		uint64_t ring_id = 0;
		uint64_t capacity = 0;
		uint64_t submit_start = 0;
		uint64_t cursor = 0;
		uint64_t last_use_generation = 0;
		LocalVector<uint8_t> staging;
	};

	struct ClearPipelineKey {
		static constexpr uint32_t MAX_COLOR_TARGETS = 8;
		uint32_t color_count = 0;
		WGPUTextureFormat color_formats[MAX_COLOR_TARGETS] = {};
		uint8_t color_write_mask = 0;
		WGPUTextureFormat depth_stencil_format = WGPUTextureFormat_Undefined;
		uint32_t sample_count = 1;
		bool clear_depth = false;
		bool clear_stencil = false;

		bool operator==(const ClearPipelineKey &p_other) const {
			if (color_count != p_other.color_count ||
					color_write_mask != p_other.color_write_mask ||
					depth_stencil_format != p_other.depth_stencil_format ||
					sample_count != p_other.sample_count ||
					clear_depth != p_other.clear_depth ||
					clear_stencil != p_other.clear_stencil) {
				return false;
			}
			for (uint32_t i = 0; i < color_count; i++) {
				if (color_formats[i] != p_other.color_formats[i]) {
					return false;
				}
			}
			return true;
		}
	};

	struct ClearPipelineEntry {
		ClearPipelineKey key;
		WGPURenderPipeline pipeline = nullptr;
	};

	struct ClearBindGroupEntry {
		uint64_t ring_id = 0;
		WGPUBindGroup bind_group = nullptr;
		uint64_t last_use_generation = 0;
	};

	struct CommandPool {
		CommandBufferType type = COMMAND_BUFFER_TYPE_PRIMARY;
		LocalVector<WebGPUCommandList *> buffers;
	};

	struct RenderPass {
		struct InitialClear {
			Subpass target;
			bool resolve_only = false;
		};
		LocalVector<LocalVector<InitialClear>> initial_clears;
		LocalVector<Attachment> attachments;
		LocalVector<Subpass> subpasses;
		LocalVector<uint32_t> first_use_subpass;
		LocalVector<uint32_t> last_use_subpass;
		uint32_t view_count = 1;
	};

	struct Framebuffer {
		LocalVector<Texture *> attachments;
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t layers = 1;
		// WebGPU requires an attachment. A subpass without any draws into this target,
		// which nothing writes. Its sample count has to match the pipelines used.
		WGPUTexture unused_target = nullptr;
		WGPUTextureView unused_target_view = nullptr;
		uint32_t unused_target_samples = 1;
		uint64_t unused_target_last_use_generation = 0;
	};
	static constexpr WGPUTextureFormat UNUSED_TARGET_FORMAT = WGPUTextureFormat_R8Unorm;

	struct SwapChain {
		RenderingContextDriver::SurfaceID surface_id = 0;
		WGPUSurface wgpu_surface = nullptr;
		WGPUTextureFormat sdr_format = WGPUTextureFormat_Undefined;
		bool hdr_supported = false;
		WGPUTextureFormat wgpu_format = WGPUTextureFormat_Undefined;
		DataFormat data_format = DATA_FORMAT_MAX;
		uint32_t width = 0;
		uint32_t height = 0;
		bool configured = false;
		bool configuration_pending = false;
		RenderPassID render_pass;
		FramebufferID framebuffer;
		Texture *placeholder_texture = nullptr;
	};

	struct UploadedRange {
		Buffer *buffer = nullptr;
		uint64_t start = 0;
		uint64_t end = 0;
	};

	struct AcquiredSwapChain {
		SwapChain *swap_chain = nullptr;
		WGPUTexture texture = nullptr;
		WGPUTextureView view = nullptr;
	};

	// The buffer that stands in for a storage image (see README, section 6).
	struct BufferImage {
		Texture *source = nullptr;
		WGPUBuffer buffer = nullptr;
		uint64_t size = 0;
		uint32_t bytes_per_row = 0;
		WGPUExtent3D extent = {};
		bool in_buffer = false; // The buffer holds the current contents, not the texture.
	};

	// Timestamps. The shadow of the download buffer keeps the last results that arrived.
	struct QueryPool {
		uint32_t count = 0; // Without the spare query, see _write_timestamp().
		WGPUQuerySet query_set = nullptr;
		WGPUBuffer resolve_buffer = nullptr;
		Buffer *results = nullptr;
		uint64_t last_use_generation = 0;
	};
	static constexpr uint32_t MAX_QUERY_SET_SIZE = 4096; // In the WebGPU specification.

	struct StagingWrite {
		Buffer *buffer = nullptr;
		uint64_t offset = 0;
		LocalVector<uint8_t> bytes;
	};
	uint64_t _copy_layout(const Texture *p_tex, const BufferTextureCopyRegion &p_region, WGPUTextureAspect p_aspect, WGPUTexelCopyBufferInfo &r_info, WGPUExtent3D &r_size) const;
	Error _execute(VectorView<CommandBufferID> p_cmd_buffers, Fence *p_fence, bool p_present, const LocalVector<StagingWrite> *p_writes);

	// Device-thread draw and dispatch preparation is synchronous and non-recursive.
	LocalVector<uint64_t> resource_key_scratch;
	LocalVector<uint32_t> dynamic_offset_scratch;

	struct ReplayState {
		const LocalVector<StagingWrite> *writes = nullptr; // A worker's transfer, which already uploaded its sources.
		static constexpr uint32_t MAX_BIND_GROUPS = 4;

		struct BoundGroup {
			WGPUBindGroup group = nullptr;
			uint32_t count = 0;
			uint32_t offsets[8] = {};

			bool update(WGPUBindGroup p_group, uint32_t p_count, const uint32_t *p_offsets);
		};
		WGPUColor bound_blend_constant = {};
		uint32_t bound_stencil_reference = 0;
		BoundGroup render_groups[MAX_BIND_GROUPS];
		BoundGroup compute_groups[MAX_BIND_GROUPS];

		struct BoundUniformSetSlot {
			UniformSet *set = nullptr;
			LocalVector<uint32_t> dynamic_slices;
		};

		const WebGPUCommandList *cmd_list = nullptr;
		uint32_t cmd_index = 0; // The command being replayed.
		WGPUQueue queue = nullptr;
		WGPUCommandEncoder encoder = nullptr;
		WGPURenderPassEncoder pass_encoder = nullptr;
		WGPUComputePassEncoder compute_encoder = nullptr;
		const RenderPass *render_pass = nullptr;
		Framebuffer *framebuffer = nullptr;
		uint32_t subpass_index = 0;
		uint32_t view_index = 0;
		Rect2i render_area;
		struct BufferBinding {
			WGPUBuffer buffer = nullptr;
			uint64_t offset = 0;
			uint64_t size = 0;
		};
		static constexpr uint32_t MAX_VERTEX_BUFFERS = 32;
		BufferBinding vertices[MAX_VERTEX_BUFFERS];
		uint32_t vertex_count = 0;
		BufferBinding index;
		WGPUColor blend_constant = {};
		Rect2i current_viewport;
		Rect2i current_scissor;
		bool has_viewport = false;
		bool has_scissor = false;
		bool has_blend_constants = false;
		uint32_t stencil_reference = 0;
		bool has_stencil_reference = false;
		bool skip_render_pass = false;
		bool subpass_depth_read_only = false;
		bool subpass_stencil_read_only = false;

		Pipeline *render_pipeline = nullptr;
		WGPURenderPipeline active_wgpu_render_pipeline = nullptr;
		bool render_pipeline_dirty = false;

		Pipeline *compute_pipeline = nullptr;
		WGPUComputePipeline active_wgpu_compute_pipeline = nullptr;
		bool compute_pipeline_dirty = false;

		WGPUIndexFormat index_format = WGPUIndexFormat_Undefined;

		BoundUniformSetSlot render_sets[MAX_BIND_GROUPS];
		uint32_t render_sets_dirty_mask = 0xFFFFFFFFU;

		BoundUniformSetSlot compute_sets[MAX_BIND_GROUPS];
		uint32_t compute_sets_dirty_mask = 0xFFFFFFFFU;

		LocalVector<BufferImage *> buffer_images; // In use by the current render or compute pass.

		QueryPool *query_pool = nullptr; // Set while written timestamps are not resolved.
		uint32_t first_query = 0;
		uint32_t last_query = 0;

		LocalVector<uint8_t> push_constants_data;
		bool push_constants_dirty = false;
		Shader *last_push_shader = nullptr;
		WGPUBuffer last_push_buffer = nullptr;
		uint64_t last_push_ring_id = 0;
		uint32_t last_push_offset = 0;
	};

	RenderingContextDriverWebGPU *context_driver = nullptr;
	WGPUInstance instance = nullptr;
	WGPUAdapter adapter = nullptr;
	WGPUDevice device = nullptr;
	WGPUSurface surface = nullptr;
	WebGPUCopyScratch copy_scratch;

	WGPULimits limits = WGPU_LIMITS_INIT;
	DeviceFeatures features;
	uint32_t frame_count = 2;
	uint64_t total_memory_used = 0;

	uint64_t submitted_generation = 0;
	uint64_t registered_generation = 0;
	uint64_t completed_generation = 0;
	uint64_t awaited_generation = 0; // The fence_wait() in progress, 0 if none.
	uint64_t held_generation = 0; // The next frame starts after this one, 0 if it need not wait.
	bool has_jspi = true;
	bool device_lost = false;
	WorkDoneContext *device_lost_context = nullptr; // Owned by the callback, which can outlive the driver.
	LocalVector<PendingSubmission> pending_submissions;
	LocalVector<PipelineJob *> pipeline_jobs;
	LocalVector<SyncPipelineScope *> sync_pipeline_scopes;
	uint32_t awaited_pipeline_jobs = 0;
	uint32_t started_pipeline_jobs = 0;
	uint32_t max_background_pipeline_jobs = 0;
	LocalVector<RetiredResource> retire_list;
	LocalVector<Buffer *> persistent_buffers;

	// GPU writes into download buffers, recorded at replay and copied back to
	// their CPU shadows by the next fence_wait.
	struct PendingReadback {
		Buffer *buffer = nullptr;
		uint64_t begin = 0;
		uint64_t end = 0;
		uint64_t generation = 0; // Of the submission that writes the range.
	};
	LocalVector<PendingReadback> pending_readbacks;
	uint32_t encoder_readback_start = 0;
	// A read-back in progress, owned by the callback of its map.
	struct ReadbackContext {
		Buffer *buffer = nullptr; // Null once nobody wants the data.
		uint64_t begin = 0;
		uint64_t end = 0;
		WGPUBuffer mapped = nullptr; // Holds a copy of the range.
	};
	LocalVector<PendingReadback> _take_readbacks(uint64_t p_generation);
	void _start_readbacks();
	static void _drop_readback(Buffer *p_buffer);
	static void _on_readback_mapped(WGPUMapAsyncStatus p_status, ReadbackContext *p_ctx);
	void _warn_indirect_first_instance() const;
	void _queue_readback(Buffer *p_buffer, uint64_t p_offset, uint64_t p_size);
	bool _needs_readback(uint64_t p_generation) const;
	Error _resolve_readbacks(uint64_t p_generation);

	// Reusable per-submission scratch storage (no per-frame heap allocation beyond growth).
	LocalVector<UploadedRange> replay_uploaded_ranges;
	LocalVector<UploadedRange> prewritten_ranges;
	LocalVector<Buffer *> gpu_written_buffers;
	// Commands of the current encoder that touched a texture set its replay_batch to this; a new
	// encoder starts a new batch.
	uint64_t replay_batch = 1;
	LocalVector<AcquiredSwapChain> replay_acquired_swap_chains;
	LocalVector<RenderPassClearValue> replay_clear_values;
	LocalVector<WGPURenderPassColorAttachment> replay_color_attachments;
	LocalVector<AttachmentClear> replay_area_clears; // Clears of a pass whose render area is smaller than its attachments.
	LocalVector<uint8_t> replay_clear_scratch;

	uint32_t frame_queue_size = 2;

	// Push constant uniform rings (one per frame slot).
	LocalVector<PushConstantRing> push_rings;
	uint32_t current_frame_slot = 0;
	uint64_t next_push_ring_id = 1;

	// Shared empty bind group for gap/empty bind group layouts.
	WGPUBindGroupLayout empty_bind_group_layout = nullptr;
	WGPUBindGroup empty_bind_group = nullptr;

	// Internal CLEAR_ATTACHMENTS draw pipeline cache.
	WGPUBindGroupLayout clear_bind_group_layout = nullptr;
	WGPUShaderModule empty_fragment = nullptr;
	WGPUPipelineLayout clear_pipeline_layout = nullptr;
	LocalVector<ClearPipelineEntry> clear_pipelines;
	LocalVector<ClearBindGroupEntry> clear_bind_groups;

	// Copies that shaders sample instead of a depth texture in a float slot, or of a texture whose
	// swizzle the device can't apply (see README, section 6).
	struct CopyPipeline { // An empty swizzle copies depth.
		WGPUTextureFormat format;
		bool is_3d;
		char swizzle[5];
		WGPUBindGroupLayout layout;
		WGPURenderPipeline pipeline;
	};
	LocalVector<CopyPipeline> copy_pipelines;
	uint32_t storage_copy_count = 0; // Copies whose source a storage image may write.
	struct SampledCopy {
		Texture *source = nullptr;
		WGPUTexture tex = nullptr;
		WGPUTextureView view = nullptr;
		WGPUTextureView flat_view = nullptr;
		WGPURenderPipeline pipeline = nullptr;
		LocalVector<WGPUTextureView> layer_targets;
		LocalVector<WGPUBindGroup> layer_bind_groups;
		uint64_t refresh_generation = 0;
		bool dirty = true;
	};
	LocalVector<SampledCopy *> sampled_copies;
	LocalVector<SampledCopy *> pending_sampled_copies; // To fill before the next pass.
	LocalVector<uint8_t> replay_scan_push_constants;
	struct SampledPlaceholderView {
		WGPUTextureViewDimension dimension;
		WGPUTextureView view;
	};
	WGPUTexture sampled_placeholder[2] = {}; // 2D and 3D.
	LocalVector<SampledPlaceholderView> sampled_placeholder_views;
	LocalVector<BufferImage *> buffer_images;
	CopyPipeline *_copy_pipeline_get(WGPUTextureFormat p_format, bool p_is_3d, const char *p_swizzle);
	struct UnpackPipeline {
		DataFormat format;
		bool is_3d;
		bool pack;
		WGPUComputePipeline pipeline;
	};
	LocalVector<UnpackPipeline> unpack_pipelines;
	WGPUComputePipeline byte_copy_pipeline = nullptr;

	Error _submit_and_signal(Fence *p_fence, WGPUCommandBuffer p_cmd_buf = nullptr);
	void _register_work_done(uint64_t p_generation);
	void _release_waits();
	static void _on_device_lost(void *p_ctx);
	void _ensure_retirement_progress();
	void _prune_completed_submissions(WorkDoneContext *p_fired_ctx);

	template <typename T>
	_FORCE_INLINE_ void _mark_used(T *p_obj) {
		if (p_obj) {
			p_obj->last_use_generation = submitted_generation + 1;
		}
	}

	void _mark_texture_used(Texture *p_tex);
	void _record_texture_used_in_batch(Texture *p_tex);
	bool _is_texture_used_in_batch(Texture *p_tex) const;
	Error _flush_and_reopen_encoder(ReplayState &r_state);
	static bool _get_upload_range(Buffer *p_buf, uint64_t p_offset, uint64_t p_size, UploadedRange &r_range);
	static void _write_upload_range(WGPUQueue p_queue, const UploadedRange &p_range);
	void _prewrite_copy_sources(WGPUQueue p_queue, VectorView<CommandBufferID> p_cmd_buffers);
	Error _upload_cpu_buffer_range(ReplayState &r_state, Buffer *p_buf, uint64_t p_offset, uint64_t p_size);
	void _upload_dirty_persistent_buffers(WGPUQueue p_queue);
	WGPUTextureView _acquire_swap_chain_view(SwapChain *p_swap_chain);
	void _release_acquired_swap_chains();
	WGPUTextureFormat _swap_chain_wanted_format(const SwapChain *p_swap_chain) const;
	void _swap_chain_configure(SwapChain *p_swap_chain);
	Error _swap_chain_set_format(SwapChain *p_swap_chain, WGPUTextureFormat p_format);
	void _swap_chain_free_targets(SwapChain *p_swap_chain);
	WGPUTextureView _create_layer_view(const Texture *p_tex, uint32_t p_layer, uint32_t p_mip_count, bool p_sampled) const;
	WGPUTextureView _attachment_view(Texture *p_tex, const ReplayState &p_state);
	static bool _subpass_has_attachments(const RenderPass &p_render_pass, const Subpass &p_subpass);
	WGPUTextureView _framebuffer_get_unused_target(Framebuffer *p_framebuffer);
	void _framebuffer_free_unused_target(Framebuffer *p_framebuffer);
	void _begin_attachment_pass(ReplayState &r_state, const Subpass &p_subpass, const Rect2i &p_area, const AttachmentClear *p_clear_overrides, uint32_t p_clear_override_count, bool p_initial_clear);
	void _begin_subpass(ReplayState &r_state, const AttachmentClear *p_clear_overrides, uint32_t p_clear_override_count);
	void _end_subpass(ReplayState &r_state);
	void _end_compute_pass(ReplayState &r_state);
	static void _pipeline_job_finish(PipelineJob *p_job, WGPURenderPipeline p_render, WGPUComputePipeline p_compute, WGPUCreatePipelineAsyncStatus p_status, WGPUStringView p_message);
	static void _sync_pipeline_scope_done(bool p_failed, void *p_userdata);
	void _pipeline_job_queue(Pipeline *p_pipeline, const String &p_label, WGPURenderPipeline *p_render_slot = nullptr, WGPUIndexFormat p_strip_index_format = WGPUIndexFormat_Undefined);
	void _pipeline_job_start(PipelineJob *p_job);
	void _render_pipeline_job_start(PipelineJob *p_job, bool p_synchronous = false);
	void _compute_pipeline_job_start(PipelineJob *p_job, bool p_synchronous = false);
	bool _pipeline_job_program_in_flight(const PipelineJob *p_job) const;
	void _pipeline_jobs_pump();
	void _pipeline_requests_flush();
	static void _render_desc_free(Pipeline *p_pipeline);
	static bool _bitset_test(const LocalVector<uint64_t> &p_bits, uint32_t p_bit) {
		return (p_bit >> 6) < p_bits.size() && ((p_bits[p_bit >> 6] >> (p_bit & 63)) & 1) != 0;
	}
	static uint32_t _storage_texel_size(WGPUTextureFormat p_format);
	bool _storage_access_native(WGPUTextureFormat p_format, WGPUStorageTextureAccess p_access) const;
	bool _shader_create_module(Shader *p_shader, ShaderStage p_stage, std::string_view p_wgsl, std::string &r_code);
	WGPUShaderModule _shader_get_module(Shader *p_shader, ShaderStage p_stage);
	void _shader_release_layouts(Shader *p_shader);
	bool _shader_create_layouts(Shader *p_shader);
	WGPUPipelineLayout _shader_get_pipeline_layout(Shader *p_shader);
	Shader *_shader_create_storage_variant(const Shader *p_shader, VectorView<DataFormat> p_formats);
	Pipeline *_compute_pipeline_for_sets(Pipeline *p_pipeline, const ReplayState::BoundUniformSetSlot *p_sets);
	void _pipeline_await(const Pipeline *p_pipeline);
	void _wait_for_used_pipelines(VectorView<CommandBufferID> p_cmd_buffers);
	WGPURenderPipeline _render_pipeline_get_variant(Pipeline *p_pipeline, WGPUIndexFormat p_strip_index_format);
	void _push_ring_init();
	void _push_ring_shutdown();
	bool _push_ring_allocate(ReplayState &r_state, uint32_t p_slice_bytes, const uint8_t *p_data, uint32_t p_data_bytes, WGPUBuffer &r_buffer, uint64_t &r_ring_id, uint32_t &r_offset);
	void _push_ring_flush(WGPUQueue p_queue);
	WGPUBindGroup _shader_get_push_bind_group(Shader *p_shader, WGPUBuffer p_buffer, uint64_t p_ring_id, uint32_t p_offset, bool &r_retire_after_submit);
	Error _upload_uniform_set_buffers(ReplayState &r_state, UniformSet *p_set);
	void _apply_viewport(ReplayState &r_state);
	void _apply_scissor(ReplayState &r_state);
	void _apply_vertex_buffer(ReplayState &r_state, uint32_t p_slot);
	void _apply_index_buffer(ReplayState &r_state);
	void _set_blend_constant(ReplayState &r_state, const WGPUColor &p_color);
	void _set_stencil_reference(ReplayState &r_state, uint32_t p_reference);
	void _set_render_bind_group(ReplayState &r_state, uint32_t p_group, WGPUBindGroup p_bind_group, uint32_t p_count, const uint32_t *p_offsets);
	void _set_compute_bind_group(ReplayState &r_state, uint32_t p_group, WGPUBindGroup p_bind_group, uint32_t p_count, const uint32_t *p_offsets);
	bool _prepare_render_draw(ReplayState &r_state, bool p_indexed);
	bool _prepare_compute_dispatch(ReplayState &r_state);
	void _replay_clear_attachments(ReplayState &r_state, const AttachmentClear *p_clears, uint32_t p_clear_count, const Rect2i *p_rects, uint32_t p_rect_count, const Subpass *p_target = nullptr);
	void _clear_pipelines_shutdown();
	bool _needs_filterable_float_copy(const Texture *p_tex) const;
	bool _binding_uses_filterable_float_copy(const Shader *p_shader, uint32_t p_group, uint32_t p_binding, const Texture *p_tex) const;
	bool _binding_uses_sampled_copy(const Shader *p_shader, uint32_t p_group, uint32_t p_binding, const Texture *p_tex) const;
	SampledCopy *_sampled_copy_get(Texture *p_tex, bool p_filterable_float);
	WGPUTextureView _sampled_placeholder_view(WGPUTextureViewDimension p_dimension);
	static uint32_t _unread_alias_mask(const Shader *p_shader, VectorView<PipelineSpecializationConstant> p_constants);
	void _request_sampled_copies(const Pipeline *p_pipeline, const UniformSet *const *p_sets, const LocalVector<uint8_t> &p_push_constants);
	Error _copy_buffer_bytes(ReplayState &r_state, Buffer *p_src, uint64_t p_src_offset, Buffer *p_dst, uint64_t p_dst_offset, uint64_t p_size);
	void _convert_texture_copy(WGPUCommandEncoder p_encoder, const WGPUTexelCopyBufferInfo &p_buffer, const Texture *p_texture, const WGPUTexelCopyTextureInfo &p_info, const WGPUExtent3D &p_size, bool p_pack, uint64_t p_copy_bytes);
	void _mark_sampled_copies_dirty(const Texture *p_tex);
	void _fill_sampled_copies(ReplayState &r_state);
	void _scan_subpass(ReplayState &r_state);
	void _free_sampled_copy(Texture *p_tex);
	void _sampled_copies_shutdown();
	BufferImage *_buffer_image_get(Texture *p_tex);
	void _buffer_images_collect(ReplayState &r_state, const Shader *p_shader, const UniformSet *const *p_sets);
	void _buffer_images_copy(ReplayState &r_state, bool p_to_buffer);
	void _free_buffer_image(Texture *p_tex);
	QueryPool *_query_pool_get(QueryPoolID p_pool_id) const;
	void _write_timestamp(ReplayState &r_state, QueryPool *p_pool, uint32_t p_index);
	void _resolve_timestamps(ReplayState &r_state);
	Error _replay_command_buffer(ReplayState &r_state, const WebGPUCommandList &p_cmd_list);

	static void _destroy_and_release(RetiredResource::Kind p_kind, void *p_handle);
	void _retire_resource(RetiredResource::Kind p_kind, void *p_handle, uint64_t p_last_use_generation);
	void _drain_retire_list(bool p_force = false);

	WGPUTextureFormat _format_to_wgpu(DataFormat p_format) const;
	static DataFormat _wgpu_format_to_rd(WGPUTextureFormat p_format);
	static bool _wgpu_format_has_depth(WGPUTextureFormat p_format);
	static bool _wgpu_format_has_stencil(WGPUTextureFormat p_format);
	static bool _encode_clear_color_pixel(DataFormat p_format, const Color &p_color, uint8_t r_pixel[16], uint32_t &r_pixel_size);
	// Channel layout of a texel whose RD format has no WebGPU equivalent.
	struct UnpackedFormat {
		DataFormat format;
		uint32_t bits[4];
		uint32_t shift[4];
		bool is_signed;
	};
	static const UnpackedFormat *_get_unpacked_format(DataFormat p_format);
	bool _is_format_supported(DataFormat p_format) const;
	static bool _are_formats_view_compatible(WGPUTextureFormat p_a, WGPUTextureFormat p_b);
	static WGPUTextureAspect _default_aspect_for_format(DataFormat p_format);
	static bool _resolve_swizzle(const TextureView &p_view, TextureSwizzle r_swizzle[4]);
	TextureID _create_shared_view(Texture *p_shared, WGPUTextureViewDescriptor p_desc);
	void _set_view_swizzle(Texture *p_tex, const TextureView &p_view) const;
	bool _upload_has_transparent_texels(const ReplayState &r_state, const Buffer *p_src, const WGPUTexelCopyBufferLayout &p_layout, const WGPUExtent3D &p_size) const;
	uint64_t _compute_texture_size(const TextureFormat &p_format) const;

	RenderingShaderContainerFormatWebGPU shader_container_format;

	MultiviewCapabilities multiview_capabilities;
	FragmentShadingRateCapabilities fsr_capabilities;
	FragmentDensityMapCapabilities fdm_capabilities;
	Capabilities capabilities;

public:
	/*****************/
	/**** GENERIC ****/
	/*****************/

	virtual Error initialize(uint32_t p_device_index, uint32_t p_frame_count) override final;

	/*****************/
	/**** BUFFERS ****/
	/*****************/

	virtual BufferID buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) override final;
	virtual bool buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) override final;
	virtual void buffer_free(BufferID p_buffer) override final;
	virtual uint64_t buffer_get_allocation_size(BufferID p_buffer) override final;
	virtual uint8_t *buffer_map(BufferID p_buffer) override final;
	virtual void buffer_unmap(BufferID p_buffer) override final;
	virtual uint8_t *buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) override final;
	virtual uint64_t buffer_get_dynamic_offsets(Span<BufferID> p_buffers) override final;
	virtual void buffer_flush(BufferID p_buffer, uint32_t p_used_size) override final;
	virtual uint64_t buffer_get_device_address(BufferID p_buffer) override final;

	/*****************/
	/**** TEXTURE ****/
	/*****************/

	virtual TextureID texture_create(const TextureFormat &p_format, const TextureView &p_view) override final;
	virtual TextureID texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) override final;
	virtual TextureID texture_create_shared(TextureID p_original_texture, const TextureView &p_view) override final;
	virtual TextureID texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) override final;
	virtual void texture_free(TextureID p_texture) override final;
	virtual TextureSamples texture_get_nearest_supported_samples(const TextureFormat &p_format) override final;
	virtual uint64_t texture_get_allocation_size(TextureID p_texture) override final;
	virtual void texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) override final;
	virtual Vector<uint8_t> texture_get_data(TextureID p_texture, uint32_t p_layer) override final;
	virtual BitField<TextureUsageBits> texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) override final;
	virtual bool texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) override final;

	/*****************/
	/**** SAMPLER ****/
	/*****************/

	virtual SamplerID sampler_create(const SamplerState &p_state) override final;
	virtual void sampler_free(SamplerID p_sampler) override final;
	virtual bool sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) override final;

	/**********************/
	/**** VERTEX ARRAY ****/
	/**********************/

	virtual VertexFormatID vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) override final;
	virtual void vertex_format_free(VertexFormatID p_vertex_format) override final;

	/******************/
	/**** BARRIERS ****/
	/******************/

	virtual void command_pipeline_barrier(
			CommandBufferID p_cmd_buffer,
			BitField<PipelineStageBits> p_src_stages,
			BitField<PipelineStageBits> p_dst_stages,
			VectorView<MemoryAccessBarrier> p_memory_barriers,
			VectorView<BufferBarrier> p_buffer_barriers,
			VectorView<TextureBarrier> p_texture_barriers,
			VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) override final;

	/****************/
	/**** FENCES ****/
	/****************/

	virtual FenceID fence_create() override final;
	virtual Error fence_wait(FenceID p_fence) override final;
	virtual void fence_free(FenceID p_fence) override final;

	/********************/
	/**** SEMAPHORES ****/
	/********************/

	virtual SemaphoreID semaphore_create() override final;
	virtual void semaphore_free(SemaphoreID p_semaphore) override final;

	/*************************/
	/**** COMMAND BUFFERS ****/
	/*************************/

	// ----- QUEUE FAMILY -----

	virtual CommandQueueFamilyID command_queue_family_get(BitField<CommandQueueFamilyBits> p_cmd_queue_family_bits, RenderingContextDriver::SurfaceID p_surface) override final;

	// ----- QUEUE -----

	virtual CommandQueueID command_queue_create(CommandQueueFamilyID p_cmd_queue_family, bool p_identify_as_main_queue) override final;
	virtual Error command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) override final;
	virtual void command_queue_free(CommandQueueID p_cmd_queue) override final;

	// ----- POOL -----

	virtual CommandPoolID command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) override final;
	virtual bool command_pool_reset(CommandPoolID p_cmd_pool) override final;
	virtual void command_pool_free(CommandPoolID p_cmd_pool) override final;

	// ----- BUFFER -----

	virtual CommandBufferID command_buffer_create(CommandPoolID p_cmd_pool) override final;
	virtual bool command_buffer_begin(CommandBufferID p_cmd_buffer) override final;
	virtual bool command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) override final;
	virtual void command_buffer_end(CommandBufferID p_cmd_buffer) override final;
	virtual void command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) override final;

	/********************/
	/**** SWAP CHAIN ****/
	/********************/

	virtual SwapChainID swap_chain_create(RenderingContextDriver::SurfaceID p_surface) override final;
	virtual Error swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) override final;
	virtual FramebufferID swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) override final;
	virtual RenderPassID swap_chain_get_render_pass(SwapChainID p_swap_chain) override final;
	virtual DataFormat swap_chain_get_format(SwapChainID p_swap_chain) override final;
	virtual ColorSpace swap_chain_get_color_space(SwapChainID p_swap_chain) override final;
	virtual bool swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) override final;
	virtual void swap_chain_free(SwapChainID p_swap_chain) override final;

	/*********************/
	/**** FRAMEBUFFER ****/
	/*********************/

	virtual FramebufferID framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) override final;
	virtual void framebuffer_free(FramebufferID p_framebuffer) override final;

	/****************/
	/**** SHADER ****/
	/****************/

	virtual ShaderID shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) override final;
	virtual void shader_free(ShaderID p_shader) override final;
	virtual void shader_destroy_modules(ShaderID p_shader) override final;

	/*********************/
	/**** UNIFORM SET ****/
	/*********************/

	virtual UniformSetID uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) override final;
	virtual void uniform_set_free(UniformSetID p_uniform_set) override final;
	virtual bool uniform_sets_have_linear_pools() const override final;
	virtual uint32_t uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const override final;

	// ----- COMMANDS -----

	virtual void command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override final;

	/******************/
	/**** TRANSFER ****/
	/******************/

	virtual void command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) override final;
	virtual void command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) override final;
	virtual void command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) override final;
	virtual void command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) override final;
	virtual void command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) override final;
	virtual void command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) override final;
	virtual void command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) override final;
	virtual void command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) override final;

	/******************/
	/**** PIPELINE ****/
	/******************/

	virtual void pipeline_free(PipelineID p_pipeline) override final;

	// ----- BINDING -----

	virtual void command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) override final;

	// ----- CACHE -----

	virtual bool pipeline_cache_create(const Vector<uint8_t> &p_data) override final;
	virtual void pipeline_cache_free() override final;
	virtual size_t pipeline_cache_query_size() override final;
	virtual Vector<uint8_t> pipeline_cache_serialize() override final;

	/*******************/
	/**** RENDERING ****/
	/*******************/

	// ----- SUBPASS -----

	virtual RenderPassID render_pass_create(VectorView<Attachment> p_attachments, VectorView<Subpass> p_subpasses, VectorView<SubpassDependency> p_subpass_dependencies, uint32_t p_view_count, AttachmentReference p_fragment_density_map_attachment) override final;
	virtual void render_pass_free(RenderPassID p_render_pass) override final;

	// ----- COMMANDS -----

	virtual void command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) override final;
	virtual void command_end_render_pass(CommandBufferID p_cmd_buffer) override final;
	virtual void command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) override final;
	virtual void command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) override final;
	virtual void command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) override final;
	virtual void command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) override final;

	// Binding.
	virtual void command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override final;
	virtual void command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override final;

	// Drawing.
	virtual void command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) override final;
	virtual void command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) override final;
	virtual void command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override final;
	virtual void command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override final;
	virtual void command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override final;
	virtual void command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override final;

	// Buffer binding.
	virtual void command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) override final;
	virtual void command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) override final;

	// Dynamic state.
	virtual void command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) override final;
	virtual void command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) override final;

	// ----- PIPELINE -----

	virtual PipelineID render_pipeline_create(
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
			VectorView<PipelineSpecializationConstant> p_specialization_constants) override final;
	virtual bool render_pipeline_is_ready(PipelineID p_pipeline) override final;
	virtual RenderPipelineStatus render_pipeline_get_status(PipelineID p_pipeline) override final;

	/*****************/
	/**** COMPUTE ****/
	/*****************/

	// ----- COMMANDS -----

	// Binding.
	virtual void command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override final;
	virtual void command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override final;

	// Dispatching.
	virtual void command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) override final;
	virtual void command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) override final;

	// ----- PIPELINE -----

	virtual PipelineID compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) override final;

	/********************/
	/**** RAYTRACING ****/
	/********************/

	// ----- ACCELERATION STRUCTURE -----

	virtual AccelerationStructureID blas_create(VectorView<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags) override final;
	virtual AccelerationStructureID tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags) override final;
	virtual void acceleration_structure_instance_write(uint8_t *r_driver_instance, const AccelerationStructureInstance &p_instance) override final;
	virtual void acceleration_structure_free(AccelerationStructureID p_acceleration_structure) override final;
	virtual uint32_t acceleration_structure_get_scratch_size_bytes(AccelerationStructureID p_acceleration_structure) override final;

	// ----- PIPELINE -----

	virtual RaytracingPipelineID raytracing_pipeline_create(VectorView<PipelineShader> p_shaders, VectorView<uint32_t> p_raygen_shader_indices, VectorView<uint32_t> p_miss_shader_indices, VectorView<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth, ShaderID p_layout_defining_shader) override final;
	virtual void raytracing_pipeline_free(RaytracingPipelineID p_pipeline) override final;
	virtual bool raytracing_pipeline_get_shader_group_handles(RaytracingPipelineID p_pipeline, uint32_t p_group_index_offset, VectorView<uint32_t> p_group_indices, uint8_t *r_data, uint32_t p_data_stride_bytes) override final;

	// ----- COMMANDS -----

	virtual void command_build_blas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer) override final;
	virtual void command_build_tlas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer, BufferID p_instance_buffer, uint32_t p_instance_offset, uint32_t p_instance_count) override final;
	virtual void command_bind_raytracing_pipeline(CommandBufferID p_cmd_buffer, RaytracingPipelineID p_pipeline) override final;
	virtual void command_bind_raytracing_uniform_set(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override final;
	virtual void command_trace_rays(CommandBufferID p_cmd_buffer, const ShaderBindingTable &p_raygen_sbt, const ShaderBindingTable &p_miss_sbt, const ShaderBindingTable &p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth) override final;

	/*****************/
	/**** QUERIES ****/
	/*****************/

	// ----- TIMESTAMP -----

	// Basic.
	virtual QueryPoolID timestamp_query_pool_create(uint32_t p_query_count) override final;
	virtual void timestamp_query_pool_free(QueryPoolID p_pool_id) override final;
	virtual void timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) override final;
	virtual uint64_t timestamp_query_result_to_time(uint64_t p_result) override final;

	// Commands.
	virtual void command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) override final;
	virtual void command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) override final;

	/****************/
	/**** LABELS ****/
	/****************/

	virtual void command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) override final;
	virtual void command_end_label(CommandBufferID p_cmd_buffer) override final;

	/****************/
	/**** DEBUG *****/
	/****************/

	virtual void command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) override final;

	/********************/
	/**** SUBMISSION ****/
	/********************/

	virtual void begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) override final;
	virtual void end_segment() override final;

	/**************/
	/**** MISC ****/
	/**************/

	virtual void set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) override final;
	virtual uint64_t get_resource_native_handle(DriverResource p_type, ID p_driver_id) override final;
	virtual uint64_t get_total_memory_used() override final;
	virtual uint64_t get_lazily_memory_used() override final;
	virtual uint64_t limit_get(Limit p_limit) override final;
	virtual uint64_t api_trait_get(ApiTrait p_trait) override final;
	virtual bool has_feature(Features p_feature) override final;
	virtual const MultiviewCapabilities &get_multiview_capabilities() override final;
	virtual const FragmentShadingRateCapabilities &get_fragment_shading_rate_capabilities() override final;
	virtual const FragmentDensityMapCapabilities &get_fragment_density_map_capabilities() override final;
	virtual String get_api_name() const override final;
	virtual String get_api_version() const override final;
	virtual String get_pipeline_cache_uuid() const override final;
	virtual const Capabilities &get_capabilities() const override final;
	virtual const RenderingShaderContainerFormat &get_shader_container_format() const override final;

	/******************/

	RenderingDeviceDriverWebGPU(RenderingContextDriverWebGPU *p_context_driver);
	virtual ~RenderingDeviceDriverWebGPU() override;
};
