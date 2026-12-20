// Experimental WebGPU backend. A single in-order queue; narrow Mobile mesh and custom RD paths.
// Shader metadata uses stock Godot glslang + its SPIR-V container, not a Vulkan device.
#include "drivers/vulkan/rendering_shader_container_vulkan.h"
#include "servers/rendering/rendering_context_driver.h"
#include "servers/rendering/rendering_device_driver.h"

#include <emscripten.h>
#include <thirdparty/misc/smolv.h>
#include <thirdparty/spirv-headers/include/spirv/unified1/spirv.h>

namespace {

class MiniDriver final : public RenderingDeviceDriver {
	// A vertex stream that WebGPU cannot read in place, packed in a GPU buffer.
	struct PackedStream {
		uint64_t offset = 0;
		uint32_t source_stride = 0;
		uint32_t stride = 0;
		uint32_t target_offset = 0;
		uint32_t width = 0;
		uint32_t version = 0;
		uint32_t serial = 0;
	};
	// The libc memcmp() compares four bytes at a time, which shows on megabytes.
	static bool same_bytes(const uint8_t *p_a, const uint8_t *p_b, uint64_t p_size) {
		constexpr uint64_t WORDS = 8;
		while (p_size >= WORDS * 8) {
			uint64_t a[WORDS], b[WORDS], difference = 0;
			memcpy(a, p_a, sizeof(a));
			memcpy(b, p_b, sizeof(b));
			for (uint64_t i = 0; i < WORDS; i++) {
				difference |= a[i] ^ b[i];
			}
			if (difference) {
				return false;
			}
			p_a += sizeof(a);
			p_b += sizeof(b);
			p_size -= sizeof(a);
		}
		return !memcmp(p_a, p_b, p_size);
	}
	struct Bytes {
		LocalVector<uint8_t> data;
		uint32_t serial = 0;
		bool storage_vertex = false;
		bool gpu_geometry = false;
		bool storage = false;
		bool gpu_storage = false;
		bool cpu_read_failed = false;
		bool downloading = false; // The GPU may still owe it texture data.
		// Inputs keep one GPU copy. Only the bytes that changed are sent to it.
		bool shared_created = false;
		bool mapped = false; // May have changed anywhere since "seen".
		uint64_t dirty_begin = 0;
		uint64_t dirty_end = 0;
		uint32_t version = 0;
		LocalVector<uint8_t> seen; // For buffers that RD writes through a mapping.
		LocalVector<PackedStream> packed;

		void changed(uint64_t p_begin, uint64_t p_end) {
			if (p_begin >= p_end) {
				return;
			}
			if (seen.size()) {
				memcpy(seen.ptr() + p_begin, data.ptr() + p_begin, p_end - p_begin);
			}
			dirty_begin = dirty_begin < dirty_end ? MIN(dirty_begin, p_begin) : p_begin;
			dirty_end = MAX(dirty_end, p_end);
			version++;
		}
		// Find the range that was written through a mapping.
		void settle() {
			if (!mapped) {
				return;
			}
			mapped = false;
			const uint64_t size = data.size();
			if (!seen.size()) {
				seen.resize(size);
				changed(0, size);
				return;
			}
			constexpr uint64_t BLOCK = 256;
			uint64_t begin = 0;
			uint64_t end = size;
			while (begin < end && same_bytes(seen.ptr() + begin, data.ptr() + begin, MIN(BLOCK, end - begin))) {
				begin += MIN(BLOCK, end - begin);
			}
			while (end > begin && same_bytes(seen.ptr() + end - MIN(BLOCK, end - begin), data.ptr() + end - MIN(BLOCK, end - begin), MIN(BLOCK, end - begin))) {
				end -= MIN(BLOCK, end - begin);
			}
			changed(begin, end);
		}
	};
	struct Slice {
		uint32_t id = 0;
		uint32_t layer = 0;
		uint32_t layers = 0;
		uint32_t mip = 0;
		uint32_t mips = 0;
	};
	struct Surface {
		TextureFormat desc;
		uint32_t serial = 0;
		uint32_t refs = 1;
		Surface *view_of = nullptr;
		Slice slice;
		bool srgb_view = false;
		uint32_t swizzle = 0;
		bool is_base_2d() const {
			return desc.texture_type == TEXTURE_TYPE_2D && desc.array_layers == 1 && desc.depth == 1 &&
					(!slice.id || (!slice.layer && !slice.mip && slice.layers == 1 && slice.mips == 1)) &&
					!srgb_view && !swizzle;
		}
		bool is_writable_color_slice(uint32_t width, uint32_t height) const {
			return slice.id && slice.layers == 1 && slice.mips == 1 &&
					MAX(1u, desc.width >> slice.mip) == width &&
					MAX(1u, desc.height >> slice.mip) == height && !srgb_view && !swizzle;
		}
		uint32_t texture_binding() const { return slice.id ? slice.id : serial; }
	};
	// Forward Mobile 4.7.2: material textures are separate from pass samplers.
	static constexpr uint32_t sampler_first = 13;
	static constexpr uint32_t sampler_count = 12;
	struct Resources {
		uint32_t serial = 0; // Keys the WebGPU bind groups of this set.
		LocalVector<BoundUniform> reflected;
		Bytes *uniform = nullptr;
		Bytes *instance = nullptr;
		Bytes *directional = nullptr;
		Surface *image = nullptr;
		Surface *sampled_zero = nullptr;
		Surface *shadow = nullptr;
		uint32_t shadow_sampler = 0;
		uint32_t samplers[sampler_count] = {};
	};
	struct Shader {
		String name;
		uint32_t serial = 0; // Keys the translated stages that its pipelines share.
		uint32_t sampler_binding = UINT32_MAX;
		bool samples_depth = false;
		uint32_t translated = 0;
		bool canvas = false;
		bool tonemap = false;
		bool subpass_tonemap = false;
		bool viewport_sky = false;
		bool radiance_seed = false;
		bool octmap_effect = false;
		bool single_source_copy = false;
		bool cube_octmap = false;
		bool color_only_raster() const { return canvas || tonemap || octmap_effect || single_source_copy || cube_octmap; }
		PackedByteArray raster_vertex;
		PackedByteArray raster_fragment;
		PackedByteArray skeleton_compute;
		PackedByteArray particle_compute;
		bool particle_copy = false;
	};
	struct Layout {
		VertexAttribute position;
		VertexAttribute normal;
		VertexAttribute uv;
		LocalVector<VertexAttribute> attributes;
	};
	struct Program : Shader, Layout {
		RenderPrimitive primitive = RENDER_PRIMITIVE_MAX;
		CompareOperator depth_compare = COMPARE_OP_ALWAYS;
		bool depth_write = false;
		float luminance = 2.0f;
		uint32_t raster_id = 0;
		uint32_t raster_locations = 0;
		bool raster_linked = false;
		bool raster_ready = true;
		uint32_t raster_samples = 1;
		bool mobile_color = false;
		bool color_only_pipeline = false;
		PipelineColorBlendState::Attachment color_blend;
		uint32_t raster_flags = 0;
		bool mini_depth_raster = false;
		LocalVector<uint32_t> constants;
		// What the translated shader reads, asked once per binding.
		struct Slot {
			int8_t needed = -1;
			int32_t sampler = -2;
		};
		LocalVector<Slot> slots[4];
		Slot &slot(uint32_t p_set, uint32_t p_binding) {
			if (slots[p_set].size() <= p_binding) {
				slots[p_set].resize_initialized(p_binding + 1);
			}
			return slots[p_set][p_binding];
		}
		bool needs(uint32_t p_set, uint32_t p_binding) {
			Slot &s = slot(p_set, p_binding);
			if (s.needed < 0) {
				s.needed = EM_ASM_INT({ return !!Module["wgMini"]["spatial"]["needs"]($0, $1, $2); }, raster_id, p_set, p_binding);
			}
			return s.needed;
		}
		int32_t combined_sampler(uint32_t p_set, uint32_t p_binding) {
			Slot &s = slot(p_set, p_binding);
			if (s.sampler == -2) {
				s.sampler = EM_ASM_INT({ return Module["wgMini"]["spatial"]["combinedSampler"]($0, $1, $2); }, raster_id, p_set, p_binding);
			}
			return s.sampler;
		}
		// Index into the topology list in spatial.js, or -1. WebGPU draws points
		// one pixel wide and always honors the strip restart index.
		int32_t topology() const {
			switch (primitive) {
				case RENDER_PRIMITIVE_TRIANGLES:
					return 0;
				case RENDER_PRIMITIVE_TRIANGLE_STRIPS:
				case RENDER_PRIMITIVE_TRIANGLE_STRIPS_WITH_RESTART_INDEX:
					return 1;
				case RENDER_PRIMITIVE_LINES:
					return 2;
				case RENDER_PRIMITIVE_LINESTRIPS:
					return 3;
				case RENDER_PRIMITIVE_POINTS:
					return 4;
				default:
					return -1;
			}
		}
		void color_words(uint32_t (&r_words)[8]) const {
			const auto &b = color_blend;
			const uint32_t words[] = {
				uint32_t(b.write_r) | (uint32_t(b.write_g) << 1) | (uint32_t(b.write_b) << 2) | (uint32_t(b.write_a) << 3),
				uint32_t(b.enable_blend),
				uint32_t(b.color_blend_op), uint32_t(b.src_color_blend_factor), uint32_t(b.dst_color_blend_factor),
				uint32_t(b.alpha_blend_op), uint32_t(b.src_alpha_blend_factor), uint32_t(b.dst_alpha_blend_factor),
			};
			memcpy(r_words, words, sizeof(words));
		}
	};
	// How WebGPU reads an RD vertex attribute. It follows from the vertex format
	// alone, so a pipeline can be made before a draw binds its buffers.
	struct VertexRecord {
		const char *format = nullptr;
		uint32_t width = 0;
		uint32_t stride = 0;
		uint32_t offset = 0;
		bool copy = false; // Pack the attribute in a stream of its own.
		bool rebase = false; // Add the attribute offset to the buffer offset.
		explicit VertexRecord(const VertexAttribute &p_attr) {
			format = webgpu_vertex_format(p_attr.format);
			width = format ? get_format_vertex_size(p_attr.format) : 0;
			if (!width) {
				return;
			}
			copy = p_attr.stride % 4 || (p_attr.stride && width > p_attr.stride);
			rebase = !copy && (p_attr.offset % MIN(width, 4u) ||
					uint64_t(p_attr.offset) + width > (p_attr.stride ? p_attr.stride : 2048));
			// Stock Mobile can request an 8-byte normal at stride 4. Keep
			// all lanes from the padded source, not an inferred two-lane format.
			stride = copy ? (width + 3) & ~3u : p_attr.stride;
			offset = copy || rebase ? 0 : p_attr.offset;
		}
	};
	struct Route {
		uint32_t input = UINT32_MAX;
		uint32_t color = UINT32_MAX;
		uint32_t depth = UINT32_MAX;
		uint32_t resolve = UINT32_MAX;
		uint32_t samples = 1;
		bool can_resolve = false;
		bool color_only = false;
		bool color_input = false;
		bool scene_color_depth = false;
		DataFormat color_format = DATA_FORMAT_MAX;
		DataFormat depth_format = DATA_FORMAT_MAX;
	};
	struct Pass {
		LocalVector<Route> routes;
		LocalVector<AttachmentLoadOp> load;
	};
	struct Target {
		uint32_t width = 0;
		uint32_t height = 0;
		bool swap = false;
		LocalVector<uint32_t> images;
		LocalVector<uint8_t> base_2d_images;
		LocalVector<Surface *> surfaces;
		bool base_2d(uint32_t attachment) const {
			return attachment < images.size() && base_2d_images[attachment];
		}
	};
	struct State {
		Program *program = nullptr;
		Resources *sets[4] = {};
		struct Stream {
			Bytes *buffer = nullptr;
			uint64_t offset = 0;
		} vertex[32];
		uint32_t vertex_bindings = 0;
		Bytes *ib = nullptr;
		uint64_t index_offset = 0;
		bool wide = false;
		Target *target = nullptr;
		Rect2i render_area;
		Rect2i viewport;
		Rect2i scissor;
		Color clear;
		Color blend_constant = Color(0, 0, 0, 0);
		float clear_depth = 0.0f;
		uint32_t drawn = 0;
		bool rejected_scene = false;
		float luminance = 0.0f;
		float exposure = 1.0f;
		Pass *pass = nullptr;
		uint32_t subpass = 0;
		uint32_t instance = 0;
		uint32_t raster_push[32] = {};
	} state;

	struct ComputeState {
		Program *program = nullptr;
		Resources *sets[4] = {};
		uint32_t push[32] = {};
		uint32_t push_words = 0;
		bool valid_push = false;
	} compute;

	uint32_t serial = 1;
	bool supports_bc3 = false;
	bool spatial_enabled = false;
	bool spatial_depth_enabled = false;
	bool spatial_canvas_enabled = false;
	bool spatial_scene_color_enabled = false;
	bool spatial_subpass_color_enabled = false;
	bool spatial_slices_enabled = false;
	bool spatial_scene_depth_views = false;
	bool spatial_msaa_enabled = false;
	bool spatial_geometry_enabled = false;
	bool particles_enabled = false;
	bool spatial_layouts_enabled = false;
	Target screen{ 0, 0, true, {} };
	RenderingShaderContainerFormatVulkan format;
	Capabilities capabilities;
	MultiviewCapabilities multiview;
	FragmentShadingRateCapabilities shading;
	FragmentDensityMapCapabilities density;

	static Bytes *bytes(BufferID id) { return reinterpret_cast<Bytes *>(id.id); }
	// Bring the GPU copy up to date. Submits commands that read the old contents.
	static void sync(Bytes *p_buffer) {
		p_buffer->settle();
		if (!p_buffer->data.size() || (p_buffer->shared_created && p_buffer->dirty_begin >= p_buffer->dirty_end)) {
			return;
		}
		EM_ASM({ Module["wgMini"].syncShared($0, $1, $2, $3, $4); }, p_buffer->serial, p_buffer->data.ptr(), uint32_t(p_buffer->data.size()),
				uint32_t(p_buffer->dirty_begin), uint32_t(p_buffer->dirty_end));
		p_buffer->shared_created = true;
		p_buffer->dirty_begin = 0;
		p_buffer->dirty_end = 0;
	}
	// Return the serial of a packed copy of one vertex attribute, or 0.
	uint32_t pack_stream(Bytes *p_buffer, uint64_t p_offset, uint32_t p_source_stride, uint32_t p_stride, uint32_t p_target_offset, uint32_t p_width) {
		p_buffer->settle();
		PackedStream *stream = nullptr;
		for (PackedStream &s : p_buffer->packed) {
			if (s.offset == p_offset && s.source_stride == p_source_stride && s.stride == p_stride && s.target_offset == p_target_offset && s.width == p_width) {
				if (s.version == p_buffer->version) {
					return s.serial;
				}
				stream = &s;
				break;
			}
		}
		const uint64_t available = p_buffer->data.size();
		ERR_FAIL_COND_V(p_offset > available || p_width > available - p_offset, 0);
		const uint64_t last = p_source_stride ? (available - p_offset - p_width) / p_source_stride : 0;
		const uint64_t size = last * p_stride + p_target_offset + p_width;
		ERR_FAIL_COND_V_MSG(size > (64u << 20), 0, "Mini vertex packing exceeds 64 MiB per stream.");
		LocalVector<uint8_t> target;
		target.resize(size);
		memset(target.ptr(), 0, size);
		const uint8_t *source = p_buffer->data.ptr() + p_offset;
		for (uint64_t i = 0; i <= last; i++) {
			memcpy(target.ptr() + i * p_stride + p_target_offset, source + i * p_source_stride, p_width);
		}
		if (!stream) {
			p_buffer->packed.push_back({ p_offset, p_source_stride, p_stride, p_target_offset, p_width, 0, serial++ });
			stream = &p_buffer->packed[p_buffer->packed.size() - 1];
		}
		stream->version = p_buffer->version;
		EM_ASM({ Module["wgMini"].syncShared($0, $1, $2, 0, $2); }, stream->serial, target.ptr(), uint32_t(size));
		return stream->serial;
	}
	static Surface *surface(TextureID id) { return reinterpret_cast<Surface *>(id.id); }
	static void unsupported(const char *name) {
		EM_ASM({ Module["wgMini"].unsupported(UTF8ToString($0)); }, name);
	}

	static uint32_t view_swizzle(const TextureView &view, DataFormat format) {
		// RD's component enum occupies three bits. Normalize explicit identity
		// and absent UNORM lanes to zero so common views need no GPU feature.
		const TextureSwizzle component[] = { view.swizzle_r, view.swizzle_g, view.swizzle_b, view.swizzle_a };
		TextureSwizzle identity[] = { TEXTURE_SWIZZLE_R, TEXTURE_SWIZZLE_G, TEXTURE_SWIZZLE_B, TEXTURE_SWIZZLE_A };
		if (format == DATA_FORMAT_R8_UNORM) {
			identity[1] = TEXTURE_SWIZZLE_ZERO;
		}
		if (format == DATA_FORMAT_R8_UNORM || format == DATA_FORMAT_R8G8_UNORM) {
			identity[2] = TEXTURE_SWIZZLE_ZERO;
			identity[3] = TEXTURE_SWIZZLE_ONE;
		}
		uint32_t packed = 0;
		for (uint32_t i = 0; i < 4; ++i) {
			if (component[i] != identity[i] && component[i] != TEXTURE_SWIZZLE_R + i) {
				packed |= uint32_t(component[i]) << (3 * i);
			}
		}
		return packed;
	}

	uint32_t view_flags(const Surface &surface) const {
		return uint32_t(surface.srgb_view) | (spatial_canvas_enabled ? surface.swizzle << 1 : 0);
	}

	static bool is_bc3(DataFormat p_format) {
		return p_format == DATA_FORMAT_BC3_UNORM_BLOCK || p_format == DATA_FORMAT_BC3_SRGB_BLOCK;
	}

	static DataFormat srgb_alias(DataFormat p_format) {
		switch (p_format) {
			case DATA_FORMAT_R8G8B8A8_UNORM: return DATA_FORMAT_R8G8B8A8_SRGB;
			case DATA_FORMAT_BC3_UNORM_BLOCK: return DATA_FORMAT_BC3_SRGB_BLOCK;
			default: return DATA_FORMAT_MAX;
		}
	}

	// Only realize textures that are actually transferred, cleared or rendered.
	// Other storage/attachment declarations in stock Mobile remain metadata.
	bool realize(Surface *s) {
		const TextureFormat &d = s->desc;
		const char *name = nullptr;
		switch (d.format) {
			case DATA_FORMAT_R8_UINT:
				name = "r8uint";
				break;
			case DATA_FORMAT_D16_UNORM:
				name = "depth16unorm";
				break;
			case DATA_FORMAT_D32_SFLOAT:
				if (spatial_enabled) {
					name = "depth32float";
				}
				break;
			case DATA_FORMAT_R8_UNORM:
				name = "r8unorm";
				break;
			case DATA_FORMAT_R8G8_UNORM:
				name = "rg8unorm";
				break;
			case DATA_FORMAT_R8G8B8A8_UNORM:
				name = "rgba8unorm";
				break;
			case DATA_FORMAT_R8G8B8A8_SRGB:
				name = "rgba8unorm-srgb";
				break;
			case DATA_FORMAT_R8G8B8A8_UINT:
				name = "rgba8uint";
				break;
			case DATA_FORMAT_BC3_UNORM_BLOCK:
			case DATA_FORMAT_BC3_SRGB_BLOCK:
				if (supports_bc3 && d.samples == TEXTURE_SAMPLES_1 && d.texture_type != TEXTURE_TYPE_3D &&
						d.width % 4 == 0 && d.height % 4 == 0) {
					name = d.format == DATA_FORMAT_BC3_UNORM_BLOCK ? "bc3-rgba-unorm" : "bc3-rgba-unorm-srgb";
				}
				break;
			case DATA_FORMAT_R32_SFLOAT:
				name = "r32float";
				break;
			case DATA_FORMAT_R16G16B16A16_SFLOAT:
				name = "rgba16float";
				break;
			case DATA_FORMAT_R32G32B32A32_SFLOAT:
				name = "rgba32float";
				break;
			case DATA_FORMAT_A2B10G10R10_UNORM_PACK32:
				name = "rgb10a2unorm";
				break;
			default:
				break;
		}
		if (!name) {
			unsupported(FORMAT_NAMES[d.format]);
			return false;
		}
		const bool volume = d.texture_type == TEXTURE_TYPE_3D;
		EM_ASM({ Module["wgMini"].realize($0, $1, $2, $3, UTF8ToString($4), $5, $6); }, s->serial, d.width, d.height, d.mipmaps, name, volume ? d.depth : d.array_layers, volume);
		if (s->slice.id) {
			const auto &v = s->slice;
			return EM_ASM_INT({
				return Module["wgMini"].defineSlice($0, $1, $2, $3, $4, $5);
			}, v.id, s->serial, v.layer, v.layers, v.mip, v.mips);
		}
		return true;
	}

	void transfer(TextureID texture, BufferID buffer, VectorView<BufferTextureCopyRegion> regions, bool download) {
		ERR_FAIL_COND_MSG(bytes(buffer)->gpu_geometry || bytes(buffer)->gpu_storage || bytes(buffer)->cpu_read_failed,
				"Mini cannot transfer GPU-owned data through a CPU texture staging buffer.");
		Surface *s = surface(texture);
		if (!realize(s)) {
			return;
		}
		const DataFormat format = s->desc.format;
		uint32_t block_w, block_h;
		get_compressed_image_format_block_dimensions(format, block_w, block_h);
		const uint32_t block_bytes = block_w == 1 && block_h == 1 ? get_image_format_pixel_size(format) : get_compressed_image_format_block_byte_size(format);
		const uint64_t capacity = bytes(buffer)->data.size();
		bytes(buffer)->downloading |= download;
		for (uint32_t i = 0; i < regions.size(); ++i) {
			const auto &r = regions[i];
			const auto &size = r.texture_region_size;
			ERR_FAIL_COND(size.x <= 0 || size.y <= 0 || size.z <= 0);
			ERR_FAIL_COND(r.texture_offset.x % block_w || r.texture_offset.y % block_h);
			const uint64_t columns = (uint64_t(size.x) + block_w - 1) / block_w;
			const uint64_t block_rows = (uint64_t(size.y) + block_h - 1) / block_h;
			const uint64_t rows = block_rows * size.z;
			const uint64_t row_bytes = columns * block_bytes;
			ERR_FAIL_COND(r.buffer_offset > capacity || row_bytes > capacity - r.buffer_offset ||
					r.row_pitch < row_bytes || r.row_pitch > UINT32_MAX ||
					(rows - 1) > (capacity - r.buffer_offset - row_bytes) / r.row_pitch);
			// A logical edge mip smaller than a block still transfers a full
			// physical block. WebGPU's copy extent is in texels, layout in blocks.
			EM_ASM({ Module["wgMini"].transfer($0, $1, [$2, $3, $4], [$5, $6, $7], $8, $9, $10, $11, $12, $13); },
					s->serial, r.texture_subresource.mipmap, r.texture_offset.x, r.texture_offset.y, r.texture_offset.z + r.texture_subresource.layer,
					uint32_t(columns * block_w), uint32_t(block_rows * block_h), size.z, bytes(buffer)->data.ptr() + r.buffer_offset,
					uint32_t(r.row_pitch), uint32_t(row_bytes), uint32_t(block_rows), download, uint32_t(buffer.id));
		}
	}

	// Use the stock Vulkan container only as a transport for glslang's output.
	static PackedByteArray spirv(const RenderingShaderContainer &container, const RenderingShaderContainer::Shader &stage) {
		PackedByteArray bytes = stage.code_compressed_bytes;
		if (stage.code_decompressed_size) {
			bytes.resize(stage.code_decompressed_size);
			ERR_FAIL_COND_V(!container.decompress_code(stage.code_compressed_bytes.ptr(), stage.code_compressed_bytes.size(), stage.code_compression_flags, bytes.ptrw(), bytes.size()), PackedByteArray());
		}
		if (stage.code_compression_flags & RenderingShaderContainerVulkan::COMPRESSION_FLAG_SMOLV) {
			PackedByteArray unpacked;
			unpacked.resize(smolv::GetDecodedBufferSize(bytes.ptr(), bytes.size()));
			ERR_FAIL_COND_V(unpacked.is_empty() || !smolv::Decode(bytes.ptr(), bytes.size(), unpacked.ptrw(), unpacked.size()), PackedByteArray());
			return unpacked;
		}
		return bytes;
	}

	// All twelve samplers exist in set 1. Follow the direct OpLoad pair at
	// OpSampledImage for texture_albedo (set 3, binding 1), not the first
	// sampler declared in the module. Reject unknown patterns.
	static uint32_t albedo_sampler(const PackedByteArray &code, bool &r_samples_depth) {
		uint32_t binding = UINT32_MAX;
		struct Descriptor {
			uint32_t set = UINT32_MAX;
			uint32_t binding = UINT32_MAX;
		};
		HashMap<uint32_t, Descriptor> ids;
		const uint32_t *words = reinterpret_cast<const uint32_t *>(code.ptr());
		const uint32_t count = code.size() / sizeof(uint32_t);
		if (count < 5 || words[0] != SpvMagicNumber) {
			return UINT32_MAX;
		}
		for (uint32_t i = 5; i < count;) {
			const uint32_t *op = words + i;
			const uint32_t length = op[0] >> 16;
			if (!length || length > count - i) {
				return UINT32_MAX;
			}
			switch (op[0] & 0xffff) {
				case SpvOpDecorate:
					if (length == 4 && op[2] == SpvDecorationDescriptorSet) {
						ids[op[1]].set = op[3];
					} else if (length == 4 && op[2] == SpvDecorationBinding) {
						ids[op[1]].binding = op[3];
					}
					break;
				case SpvOpLoad:
					if (length >= 4 && ids.has(op[3])) {
						const Descriptor desc = ids[op[3]];
						ids[op[2]] = desc;
					}
					break;
				case SpvOpImageSampleDrefImplicitLod:
				case SpvOpImageSampleDrefExplicitLod:
				case SpvOpImageSampleProjDrefImplicitLod:
				case SpvOpImageSampleProjDrefExplicitLod:
					r_samples_depth = true;
					break;
				case SpvOpSampledImage:
					if (length == 5 && ids.has(op[3]) && ids.has(op[4])) {
						const auto &image = ids[op[3]];
						const auto &sampler = ids[op[4]];
						if (image.set == 3 && image.binding == 1 && sampler.set == 1) {
							binding = sampler.binding;
						}
					}
					break;
			}
			i += length;
		}
		return binding;
	}

	// One format boundary, independent of shader location and mesh type.
	static const char *webgpu_vertex_format(DataFormat format) {
		switch (format) {
			case DATA_FORMAT_R32_SFLOAT: return "float32";
			case DATA_FORMAT_R32G32_SFLOAT: return "float32x2";
			case DATA_FORMAT_R32G32B32_SFLOAT: return "float32x3";
			case DATA_FORMAT_R32G32B32A32_SFLOAT: return "float32x4";
			case DATA_FORMAT_R32_UINT: return "uint32";
			case DATA_FORMAT_R32G32_UINT: return "uint32x2";
			case DATA_FORMAT_R32G32B32_UINT: return "uint32x3";
			case DATA_FORMAT_R32G32B32A32_UINT: return "uint32x4";
			case DATA_FORMAT_R32_SINT: return "sint32";
			case DATA_FORMAT_R32G32_SINT: return "sint32x2";
			case DATA_FORMAT_R32G32B32_SINT: return "sint32x3";
			case DATA_FORMAT_R32G32B32A32_SINT: return "sint32x4";
			case DATA_FORMAT_R8G8_UNORM: return "unorm8x2";
			case DATA_FORMAT_R8G8B8A8_UNORM: return "unorm8x4";
			case DATA_FORMAT_R8G8_SNORM: return "snorm8x2";
			case DATA_FORMAT_R8G8B8A8_SNORM: return "snorm8x4";
			case DATA_FORMAT_R8G8_UINT: return "uint8x2";
			case DATA_FORMAT_R8G8B8A8_UINT: return "uint8x4";
			case DATA_FORMAT_R8G8_SINT: return "sint8x2";
			case DATA_FORMAT_R8G8B8A8_SINT: return "sint8x4";
			case DATA_FORMAT_R16G16_SFLOAT: return "float16x2";
			case DATA_FORMAT_R16G16B16A16_SFLOAT: return "float16x4";
			case DATA_FORMAT_R16G16_UNORM: return "unorm16x2";
			case DATA_FORMAT_R16G16B16A16_UNORM: return "unorm16x4";
			case DATA_FORMAT_R16G16_SNORM: return "snorm16x2";
			case DATA_FORMAT_R16G16B16A16_SNORM: return "snorm16x4";
			case DATA_FORMAT_R16G16_UINT: return "uint16x2";
			case DATA_FORMAT_R16G16B16A16_UINT: return "uint16x4";
			case DATA_FORMAT_R16G16_SINT: return "sint16x2";
			case DATA_FORMAT_R16G16B16A16_SINT: return "sint16x4";
			default: return nullptr;
		}
	}

	// RD depth-only attachments preserve the surrounding atlas across draw lists.
	const Route *current_depth_only_route() const {
		if (!state.pass || state.subpass >= state.pass->routes.size()) {
			return nullptr;
		}
		const Route &route = state.pass->routes[state.subpass];
		if (route.samples != 1 || route.color != UINT32_MAX || route.depth >= state.target->images.size() ||
				(route.depth_format != DATA_FORMAT_D16_UNORM && route.depth_format != DATA_FORMAT_D32_SFLOAT)) {
			return nullptr;
		}
		return &route;
	}

	void clear_depth_rect(const Route &route, const Rect2i &rect, float value) {
		if (rect.size.x <= 0 || rect.size.y <= 0) {
			return;
		}
		const Target &target = *state.target;
		EM_ASM({
			Module["wgMini"].clearAtlas($0, $1, $2, $3, $4, $5, $6, $7, $8);
		}, target.images[route.depth], target.width, target.height, route.depth_format == DATA_FORMAT_D16_UNORM, value,
				rect.position.x, rect.position.y, rect.size.x, rect.size.y);
	}

	bool draw_rects(int32_t (&r_rects)[8]) const {
		const Rect2i &viewport = state.viewport;
		const Rect2i bounds(Point2i(), Size2i(state.target->width, state.target->height));
		const Rect2i scissor = bounds.intersection(state.render_area).intersection(state.scissor);
		if (viewport.size.x <= 0 || viewport.size.y <= 0 || scissor.size.x <= 0 || scissor.size.y <= 0) {
			return false;
		}
		// Keep the viewport independent of the clipped scissor: clamping the
		// viewport would move the projection instead of cropping rasterization.
		ERR_FAIL_COND_V(!bounds.encloses(viewport), false);
		r_rects[0] = viewport.position.x;
		r_rects[1] = viewport.position.y;
		r_rects[2] = viewport.size.x;
		r_rects[3] = viewport.size.y;
		r_rects[4] = scissor.position.x;
		r_rects[5] = scissor.position.y;
		r_rects[6] = scissor.size.x;
		r_rects[7] = scissor.size.y;
		return true;
	}

	static const char *color_only_target_format(DataFormat format) {
		switch (format) {
			case DATA_FORMAT_R8G8B8A8_UNORM: return "rgba8unorm";
			case DATA_FORMAT_R8G8B8A8_SRGB: return "rgba8unorm-srgb";
			case DATA_FORMAT_R16G16B16A16_SFLOAT: return "rgba16float";
			case DATA_FORMAT_A2B10G10R10_UNORM_PACK32: return "rgb10a2unorm";
			default: return nullptr;
		}
	}

	// Color-only raster can bind an actual subresource. Other legacy paths
	// retain their physical base-image identity.
	uint32_t color_target(const Target &target, const Route &route) {
		Surface *color = route.color < target.surfaces.size() ? target.surfaces[route.color] : nullptr;
		if (!color) {
			return 0;
		}
		if (color->slice.id && (!color->is_writable_color_slice(target.width, target.height) || !realize(color))) {
			unsupported("color-only raster attachment view");
			return 0;
		}
		return color->texture_binding();
	}

	bool scene_attachment_views(const Target &target, const Route &route) const {
		if (!target.base_2d(route.depth)) {
			return false;
		}
		if (route.depth_format == DATA_FORMAT_D32_SFLOAT) {
			const Surface *color = target.surfaces[route.color];
			return spatial_scene_depth_views && route.samples == 1 && color &&
					(target.base_2d(route.color) || color->is_writable_color_slice(target.width, target.height)) &&
					state.render_area == Rect2i(Point2i(), Size2i(target.width, target.height));
		}
		return target.base_2d(route.color) && (route.samples == 1 || supports_msaa_route(route));
	}

	bool supports_msaa_route(const Route &route) const {
		const Target &target = *state.target;
		return spatial_msaa_enabled && route.can_resolve && target.base_2d(route.resolve) &&
				state.render_area == Rect2i(Point2i(), Size2i(target.width, target.height));
	}

	bool dispatch_particles(Program &program, uint32_t groups);
	void draw(uint32_t count, uint32_t first, int32_t base, bool indexed, uint32_t instance_count, uint32_t first_instance);
	bool draw_spatial(Program &program, uint32_t dst, uint32_t depth, bool clear_color, bool clear_depth, uint32_t count, uint32_t first, int32_t base, bool indexed, uint32_t instance_count, uint32_t first_instance);

public:
	Error initialize(uint32_t p_device_index, uint32_t p_frame_count) override {
		supports_bc3 = EM_ASM_INT({ return Module["wgMini"]["supportsBC"] === true; });
		spatial_enabled = EM_ASM_INT({ return !!Module["wgMini"]["spatial"]; });
		spatial_layouts_enabled = EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["vertexLayoutABI"] === 4; });
		spatial_depth_enabled = spatial_layouts_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsDepthOnly"] === true; });
		spatial_canvas_enabled = spatial_layouts_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsCanvas"] === true; });
		spatial_scene_color_enabled = spatial_layouts_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsSceneColor"] === true; });
		spatial_subpass_color_enabled = spatial_canvas_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsSubpassColor"] === true; });
		spatial_slices_enabled = spatial_canvas_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsTextureSlices"] === true; });
		spatial_scene_depth_views = spatial_slices_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsSceneDepthViews"] === true; });
		spatial_geometry_enabled = spatial_layouts_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsGeometryCompute"] === true; });
		particles_enabled = spatial_scene_color_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsParticles"] === true; });
		spatial_msaa_enabled = spatial_layouts_enabled &&
				EM_ASM_INT({ return Module["wgMini"]["spatial"]?.["supportsColorMSAA4"] === true; });
		if (spatial_enabled && !spatial_layouts_enabled) {
			unsupported("update the translated Mobile sidecar to vertex layout ABI 4");
		}
		return OK;
	}
	BufferID buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) override {
		ERR_FAIL_COND_V(p_size > UINT32_MAX, BufferID());
		Bytes *b = memnew(Bytes);
		b->serial = serial++;
		b->storage = p_usage.has_flag(BUFFER_USAGE_STORAGE_BIT);
		b->storage_vertex = b->storage && p_usage.has_flag(BUFFER_USAGE_VERTEX_BIT);
		b->data.resize(p_size);
		memset(b->data.ptr(), 0, p_size);
		return BufferID(b);
	}
	bool buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) override { return true; }
	void buffer_free(BufferID p_buffer) override {
		EM_ASM({ Module["wgMini"].dropDownloads($0); }, uint32_t(p_buffer.id));
		if (bytes(p_buffer)->gpu_storage || (spatial_geometry_enabled && bytes(p_buffer)->storage_vertex)) {
			EM_ASM({ Module["wgMini"].freeGeometry($0); }, bytes(p_buffer)->serial);
		}
		if (bytes(p_buffer)->shared_created) {
			EM_ASM({ Module["wgMini"].freeShared($0); }, bytes(p_buffer)->serial);
		}
		for (const PackedStream &stream : bytes(p_buffer)->packed) {
			EM_ASM({ Module["wgMini"].freeShared($0); }, stream.serial);
		}
		memdelete(bytes(p_buffer));
	}
	uint64_t buffer_get_allocation_size(BufferID p_buffer) override { return bytes(p_buffer)->data.size(); }
	uint8_t *buffer_map(BufferID p_buffer) override {
		ERR_FAIL_COND_V_MSG(bytes(p_buffer)->gpu_geometry || bytes(p_buffer)->gpu_storage || bytes(p_buffer)->cpu_read_failed, nullptr,
				"Mini cannot map GPU-owned geometry or particle storage on the CPU.");
		if (bytes(p_buffer)->downloading) {
			ERR_FAIL_COND_V_MSG(!EM_ASM_INT({ return Module["wgMini"].finishDownloads($0); }, uint32_t(p_buffer.id)), nullptr,
					"This browser cannot read GPU data back immediately. Use an asynchronous request instead.");
			bytes(p_buffer)->downloading = false;
		}
		bytes(p_buffer)->mapped = true;
		return bytes(p_buffer)->data.ptr();
	}
	void buffer_unmap(BufferID p_buffer) override { bytes(p_buffer)->mapped = true; }
	void buffer_flush(BufferID p_buffer) override { bytes(p_buffer)->mapped = true; }
	uint8_t *buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) override { return buffer_map(p_buffer); }
	uint64_t buffer_get_dynamic_offsets(Span<BufferID> p_buffers) override { return 0; }
	uint64_t buffer_get_device_address(BufferID p_buffer) override {
		unsupported(__func__);
		return {};
	}
	TextureID texture_create(const TextureFormat &p_format, const TextureView &p_view) override {
		Surface *s = memnew(Surface);
		s->desc = p_format;
		const DataFormat srgb = srgb_alias(p_format.format);
		s->srgb_view = spatial_enabled && srgb != DATA_FORMAT_MAX && p_view.format == srgb;
		s->swizzle = view_swizzle(p_view, p_format.format);
		s->serial = serial++;
		return TextureID(s);
	}
	TextureID texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) override {
		unsupported(__func__);
		return {};
	}
	TextureID texture_create_shared(TextureID p_original_texture, const TextureView &p_view) override {
		Surface *parent = surface(p_original_texture);
		const DataFormat srgb_format = srgb_alias(parent->desc.format);
		const bool srgb = srgb_format != DATA_FORMAT_MAX && p_view.format == srgb_format;
		const uint32_t swizzle = view_swizzle(p_view, parent->desc.format);
		if (spatial_enabled && (parent->srgb_view != srgb || parent->swizzle != swizzle)) {
			Surface *base = parent->view_of ? parent->view_of : parent;
			Surface *view = memnew(Surface);
			view->desc = base->desc;
			view->serial = base->serial;
			view->view_of = base;
			view->slice = parent->slice;
			if (view->slice.id) {
				view->slice.id = serial++;
			}
			view->srgb_view = srgb;
			view->swizzle = swizzle;
			base->refs++;
			return TextureID(view);
		}
		parent->refs++;
		return p_original_texture;
	}
	TextureID texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) override {
		if (!spatial_slices_enabled || p_slice_type == TEXTURE_SLICE_3D) {
			return texture_create_shared(p_original_texture, p_view);
		}
		Surface *base = surface(p_original_texture);
		const auto &d = base->desc;
		ERR_FAIL_COND_V(base->slice.id || d.depth != 1 || p_layer >= d.array_layers || !p_layers ||
				p_layers > d.array_layers - p_layer || p_mipmap >= d.mipmaps || !p_mipmaps ||
				p_mipmaps > d.mipmaps - p_mipmap, TextureID());
		Surface *view = memnew(Surface);
		view->desc = d; // Preserve the real backing allocation.
		view->serial = base->serial;
		view->slice = { serial++, p_layer, p_layers, p_mipmap, p_mipmaps };
		view->view_of = base;
		const DataFormat srgb = srgb_alias(d.format);
		view->srgb_view = srgb != DATA_FORMAT_MAX && p_view.format == srgb;
		view->swizzle = view_swizzle(p_view, d.format);
		base->refs++;
		return TextureID(view);
	}
	void texture_free(TextureID p_texture) override {
		Surface *s = surface(p_texture);
		if (!--s->refs) {
			if (s->slice.id) {
				EM_ASM({ Module["wgMini"].freeSlice($0); }, s->slice.id);
			}
			if (s->view_of) {
				texture_free(TextureID(s->view_of));
			} else {
				EM_ASM({ Module["wgMini"].freeTexture($0); }, s->serial);
			}
			memdelete(s);
		}
	}
	uint64_t texture_get_allocation_size(TextureID p_texture) override {
		const TextureFormat &d = surface(p_texture)->desc;
		return get_image_format_required_size(d.format, d.width, d.height, d.depth, d.mipmaps) * d.array_layers;
	}
	void texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) override {
		const TextureFormat &d = surface(p_texture)->desc;
		uint32_t w = MAX(1u, d.width >> p_subresource.mipmap);
		uint32_t h = MAX(1u, d.height >> p_subresource.mipmap);
		uint32_t block_w, block_h;
		get_compressed_image_format_block_dimensions(d.format, block_w, block_h);
		const uint32_t block_bytes = block_w == 1 && block_h == 1 ? get_image_format_pixel_size(d.format) : get_compressed_image_format_block_byte_size(d.format);
		r_layout->row_pitch = (((w + block_w - 1) / block_w) * block_bytes + 255u) & ~255u;
		r_layout->size = r_layout->row_pitch * ((h + block_h - 1) / block_h);
	}
	Vector<uint8_t> texture_get_data(TextureID p_texture, uint32_t p_layer) override {
		unsupported(__func__);
		return {};
	}
	BitField<TextureUsageBits> texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) override {
		// WebGPU has no RGB32Float sampled texture. TextureStorage already
		// converts RGBF images to RGBAF exactly when the backend reports this.
		if (p_format == DATA_FORMAT_R32G32B32_SFLOAT) {
			return {};
		}
		if (is_bc3(p_format)) {
			return supports_bc3 ? BitField<TextureUsageBits>(TEXTURE_USAGE_SAMPLING_BIT | TEXTURE_USAGE_CAN_UPDATE_BIT |
					TEXTURE_USAGE_CAN_COPY_FROM_BIT | TEXTURE_USAGE_CAN_COPY_TO_BIT) : BitField<TextureUsageBits>();
		}
			// Bits accepted for virtual Mobile resources, not a general device capability query.
		BitField<TextureUsageBits> usages(TEXTURE_USAGE_SAMPLING_BIT | TEXTURE_USAGE_CAN_UPDATE_BIT |
				TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
				TEXTURE_USAGE_INPUT_ATTACHMENT_BIT | TEXTURE_USAGE_TRANSIENT_BIT |
				TEXTURE_USAGE_CAN_COPY_FROM_BIT | TEXTURE_USAGE_CAN_COPY_TO_BIT);
		// RGB10A2 is renderable but is not a WebGPU storage texture format.
		// Stock Mobile already chooses its raster octmap effects in this case.
		if (p_format != DATA_FORMAT_A2B10G10R10_UNORM_PACK32) {
			usages.set_flag(TEXTURE_USAGE_STORAGE_BIT);
		}
		return usages;
	}
	bool texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) override {
		r_raw_reinterpretation = false;
		return true;
	}
	SamplerID sampler_create(const SamplerState &p_state) override {
		const uint32_t id = serial++;
		if (p_state.repeat_u <= SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE && p_state.repeat_v <= SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE) {
			// The Mobile depth lowering implements only normalized, clamped, single-mip bilinear sampling.
			const bool depth_linear_clamp = spatial_enabled && !p_state.enable_compare && !p_state.unnormalized_uvw &&
					!p_state.use_anisotropy && p_state.lod_bias == 0.0f && p_state.min_lod == 0.0f && p_state.max_lod == 0.0f &&
					p_state.repeat_u == SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE && p_state.repeat_v == SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE &&
					p_state.mag_filter == SAMPLER_FILTER_LINEAR && p_state.min_filter == SAMPLER_FILTER_LINEAR;
			EM_ASM({ Module["wgMini"].sampler($0, $1, $2, $3, $4, $5, $6, $7, $8, $9); }, id, p_state.repeat_u, p_state.repeat_v, p_state.mag_filter, p_state.min_filter, p_state.mip_filter, p_state.min_lod, p_state.max_lod, p_state.enable_compare ? int(p_state.compare_op) : -1, depth_linear_clamp);
		}
		return SamplerID(id);
	}
	void sampler_free(SamplerID p_sampler) override {
		EM_ASM({ Module["wgMini"].freeSampler($0); }, uint32_t(p_sampler.id));
	}
	bool sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) override { return true; }
	VertexFormatID vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) override {
		Layout *layout = memnew(Layout);
		for (VertexAttribute a : p_vertex_attribs) {
			if (const VertexAttributeBinding *binding = p_vertex_bindings.getptr(a.binding)) {
				a.stride = binding->stride;
				a.frequency = binding->frequency;
			}
			if (spatial_layouts_enabled) {
				layout->attributes.push_back(a);
			}
			if (a.location == 0) {
				layout->position = a;
			} else if (a.location == 1) {
				layout->normal = a;
			} else if (a.location == 4) {
				layout->uv = a;
			}
		}
		return VertexFormatID(layout);
	}
	void vertex_format_free(VertexFormatID p_vertex_format) override { memdelete(reinterpret_cast<Layout *>(p_vertex_format.id)); }
	void command_pipeline_barrier(CommandBufferID p_cmd_buffer, BitField<PipelineStageBits> p_src_stages, BitField<PipelineStageBits> p_dst_stages, VectorView<MemoryAccessBarrier> p_memory_barriers, VectorView<BufferBarrier> p_buffer_barriers, VectorView<TextureBarrier> p_texture_barriers, VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) override {}
	// Single stream: upload, draw and download operations submit to the same queue
	// as they are encountered. No secondary buffers or cross-queue dependencies.
	// The frame pump yields for pending maps, and buffer_map() completes downloads
	// that are needed sooner; this is not a blocking GPU fence.
	FenceID fence_create() override { return FenceID(serial++); }
	Error fence_wait(FenceID p_fence) override { return OK; }
	void fence_free(FenceID p_fence) override {}
	SemaphoreID semaphore_create() override { return SemaphoreID(serial++); }
	void semaphore_free(SemaphoreID p_semaphore) override {}
	CommandQueueFamilyID command_queue_family_get(BitField<CommandQueueFamilyBits> p_cmd_queue_family_bits, RenderingContextDriver::SurfaceID p_surface) override { return CommandQueueFamilyID(uint64_t(1)); }
	CommandQueueID command_queue_create(CommandQueueFamilyID p_cmd_queue_family, bool p_identify_as_main_queue) override { return CommandQueueID(serial++); }
	Error command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) override {
		EM_ASM({ Module["wgMini"].flushRaster(); });
		return OK;
	}
	void command_queue_free(CommandQueueID p_cmd_queue) override {}
	CommandPoolID command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) override { return CommandPoolID(serial++); }
	bool command_pool_reset(CommandPoolID p_cmd_pool) override { return true; }
	void command_pool_free(CommandPoolID p_cmd_pool) override {}
	CommandBufferID command_buffer_create(CommandPoolID p_cmd_pool) override { return CommandBufferID(serial++); }
	bool command_buffer_begin(CommandBufferID p_cmd_buffer) override { return true; }
	bool command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) override {
		unsupported(__func__);
		return {};
	}
	void command_buffer_end(CommandBufferID p_cmd_buffer) override {
		EM_ASM({ Module["wgMini"].flushRaster(); });
	}
	void command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) override { unsupported(__func__); }
	SwapChainID swap_chain_create(RenderingContextDriver::SurfaceID p_surface) override { return SwapChainID(serial++); }
	Error swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) override { return OK; }
	FramebufferID swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) override {
		r_resize_required = false;
		return FramebufferID(&screen);
	}
	RenderPassID swap_chain_get_render_pass(SwapChainID p_swap_chain) override { return RenderPassID(uint64_t(1)); }
	DataFormat swap_chain_get_format(SwapChainID p_swap_chain) override {
		return EM_ASM_INT({ return navigator.gpu.getPreferredCanvasFormat() == "rgba8unorm"; }) ? DATA_FORMAT_R8G8B8A8_UNORM : DATA_FORMAT_B8G8R8A8_UNORM;
	}
	ColorSpace swap_chain_get_color_space(SwapChainID p_swap_chain) override { return COLOR_SPACE_REC709_NONLINEAR_SRGB; }
	bool swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) override { return false; }
	void swap_chain_free(SwapChainID p_swap_chain) override {}
	FramebufferID framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) override {
		Target *t = memnew(Target);
		t->width = p_width;
		t->height = p_height;
		for (uint32_t i = 0; i < p_attachments.size(); i++) {
			Surface *image = p_attachments[i] ? surface(p_attachments[i]) : nullptr;
			t->images.push_back(image ? image->serial : 0);
			t->surfaces.push_back(image);
			// Mobile's combined color/depth route uses the physical base 2D view,
			// including equivalent RD aliases but not arbitrary slices.
			t->base_2d_images.push_back(image && image->is_base_2d() &&
					image->desc.width == p_width && image->desc.height == p_height);
		}
		return FramebufferID(t);
	}
	void framebuffer_free(FramebufferID p_framebuffer) override { memdelete(reinterpret_cast<Target *>(p_framebuffer.id)); }
	ShaderID shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) override {
		Shader *shader = memnew(Shader);
		shader->serial = serial++;
		shader->name = String::utf8(p_shader_container->shader_name.get_data());
		// GDScript's shader_create_from_spirv creates an anonymous shader. Named
		// engine shader families stay on their own path, even with the sidecar.
		if (shader->name.is_empty() && EM_ASM_INT({ return !!Module["wgMini"]["translated"]; })) {
			const auto info = p_shader_container->get_shader_reflection();
			if (info.pipeline_type == PIPELINE_TYPE_RASTERIZATION && info.vertex_input_mask == 1 && info.fragment_output_mask == 1 &&
					!info.has_multiview && !info.push_constant_size && info.specialization_constants.is_empty() &&
					info.uniform_sets.size() == 1 && info.uniform_sets[0].size() == 1 && info.uniform_sets[0][0].type == UNIFORM_TYPE_UNIFORM_BUFFER &&
					p_shader_container->shaders.size() == 2) {
				PackedByteArray vert;
				PackedByteArray frag;
				for (const auto &stage : p_shader_container->shaders) {
					if (stage.shader_stage == SHADER_STAGE_VERTEX) {
						vert = spirv(*p_shader_container.ptr(), stage);
					} else if (stage.shader_stage == SHADER_STAGE_FRAGMENT) {
						frag = spirv(*p_shader_container.ptr(), stage);
					}
				}
				shader->translated = EM_ASM_INT({
					return Module["wgMini"]["translated"]["compile"](HEAPU8.subarray($0, $0 + $1), HEAPU8.subarray($2, $2 + $3), $4);
				}, vert.ptr(), uint32_t(vert.size()), frag.ptr(), uint32_t(frag.size()), info.uniform_sets[0][0].binding);
				if (!shader->translated) {
					memdelete(shader);
					return ShaderID();
				}
			}
		}
		if (spatial_geometry_enabled && (shader->name == "SkeletonShaderRD:0" || shader->name == "SkeletonShaderRD:1")) {
			for (const auto &stage : p_shader_container->shaders) {
				if (stage.shader_stage == SHADER_STAGE_COMPUTE) {
					shader->skeleton_compute = spirv(*p_shader_container.ptr(), stage);
				}
			}
		}
		if (particles_enabled && shader->name.begins_with("ParticlesCopyShaderRD:")) {
			// Stock declares three copy variants for every userdata count
			// from zero through six. The first of each triple is unsorted.
			const String variant_name = shader->name.get_slice(":", 1);
			const int64_t variant = variant_name.to_int();
			shader->particle_copy = variant_name.is_valid_int() && variant >= 0 && variant <= 18 && variant % 3 == 0;
		}
		if (shader->particle_copy || (particles_enabled && shader->name == "ParticlesShaderRD:0")) {
			for (const auto &stage : p_shader_container->shaders) {
				if (stage.shader_stage == SHADER_STAGE_COMPUTE) {
					shader->particle_compute = spirv(*p_shader_container.ptr(), stage);
				}
			}
		}
		shader->canvas = shader->name.begins_with("CanvasShaderRD:");
		shader->subpass_tonemap = spatial_subpass_color_enabled &&
				(shader->name == "TonemapMobileShaderRD:2" || shader->name == "TonemapMobileShaderRD:3");
		// Stock tonemap push blocks require packed float arrays in uniform storage.
		shader->tonemap = (shader->subpass_tonemap || shader->name.begins_with("TonemapShaderRD:") ||
				shader->name == "TonemapMobileShaderRD:0" || shader->name == "TonemapMobileShaderRD:1") &&
				EM_ASM_INT({ return navigator.gpu.wgslLanguageFeatures?.has("uniform_buffer_standard_layout") === true; });
		shader->subpass_tonemap &= shader->tonemap;
		// Variant zero is the single-view background. The render route,
		// not the shader name, distinguishes a viewport from a cube face.
		shader->viewport_sky = spatial_enabled && shader->name == "SkyShaderRD:0";
		shader->radiance_seed = spatial_slices_enabled && shader->name == "SkyShaderRD:3";
		shader->octmap_effect = spatial_slices_enabled && (shader->radiance_seed ||
				shader->name.begins_with("OctmapDownsamplerRasterShaderRD:") ||
				shader->name.begins_with("OctmapRoughnessRasterShaderRD:") ||
				shader->name.begins_with("OctmapFilterRasterShaderRD:"));
		shader->single_source_copy = spatial_slices_enabled && shader->name == "CopyToFbShaderRD:0";
		shader->cube_octmap = spatial_scene_depth_views && shader->name == "CubeToOctmapShaderRD:0";
		const bool mobile_scene = shader->name.begins_with("SceneForwardMobileShaderRD:");
		if (mobile_scene || shader->viewport_sky || (spatial_canvas_enabled && shader->color_only_raster())) {
			for (const auto &stage : p_shader_container->shaders) {
				if (stage.shader_stage == SHADER_STAGE_FRAGMENT) {
					const PackedByteArray code = spirv(*p_shader_container.ptr(), stage);
					if (mobile_scene) {
						shader->sampler_binding = albedo_sampler(code, shader->samples_depth);
					}
					if (spatial_enabled) {
						shader->raster_fragment = code;
					}
				} else if (stage.shader_stage == SHADER_STAGE_VERTEX && spatial_enabled) {
					shader->raster_vertex = spirv(*p_shader_container.ptr(), stage);
				}
			}
		}
		return ShaderID(shader);
	}
	void shader_free(ShaderID p_shader) override {
		Shader *shader = reinterpret_cast<Shader *>(p_shader.id);
		if (shader->translated) {
			EM_ASM({ Module["wgMini"]["translated"]["free"]($0); }, shader->translated);
		}
		memdelete(shader);
	}
	void shader_destroy_modules(ShaderID p_shader) override {}
	UniformSetID uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) override {
		Resources *set = memnew(Resources);
		set->serial = serial++;
		for (uint32_t i = 0; i < p_uniforms.size(); i++) {
			auto &u = p_uniforms[i];
			if (!u.ids.size()) {
				continue;
			}
			auto resource = u.ids[u.ids.size() - 1].id;
			if (spatial_enabled) {
				set->reflected.push_back(u);
			}
			switch (u.type) {
				case UNIFORM_TYPE_UNIFORM_BUFFER:
				case UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
					if (p_set_index == 0 && u.binding == 7) {
						set->directional = reinterpret_cast<Bytes *>(resource);
					}
					if (!set->uniform || u.binding == 0) {
						set->uniform = reinterpret_cast<Bytes *>(resource);
					}
					break;
				case UNIFORM_TYPE_STORAGE_BUFFER:
				case UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC:
					if (!set->instance) {
						set->instance = reinterpret_cast<Bytes *>(resource);
					}
					break;
				case UNIFORM_TYPE_SAMPLER:
					if (p_set_index == 0 && u.binding == 2) {
						set->shadow_sampler = uint32_t(resource);
					}
					if (p_set_index == 1 && u.binding >= sampler_first && u.binding < sampler_first + sampler_count) {
						set->samplers[u.binding - sampler_first] = uint32_t(resource);
					}
					break;
				case UNIFORM_TYPE_TEXTURE:
				case UNIFORM_TYPE_SAMPLER_WITH_TEXTURE:
					if (p_set_index == 0 && u.binding == 0 &&
							(u.type == UNIFORM_TYPE_TEXTURE ? u.ids.size() == 1 : u.ids.size() == 2)) {
						set->sampled_zero = reinterpret_cast<Surface *>(resource);
					}
					if (p_set_index == 1 && u.binding == 5) {
						set->shadow = reinterpret_cast<Surface *>(resource);
					}
					if (p_set_index == 3 ? u.binding == 1 : !set->image) {
						set->image = reinterpret_cast<Surface *>(resource);
					}
					break;
				default:
					break;
			}
		}
		return UniformSetID(set);
	}
	void uniform_set_free(UniformSetID p_uniform_set) override {
		Resources *set = reinterpret_cast<Resources *>(p_uniform_set.id);
		if (spatial_enabled) {
			EM_ASM({ Module["wgMini"]["spatial"]["freeSet"]($0); }, set->serial);
		}
		memdelete(set);
	}
	uint32_t uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const override { return 0; }
	void command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override {}
	void command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) override {
		ERR_FAIL_COND_MSG(bytes(p_buffer)->gpu_geometry, "Mini cannot clear GPU-owned geometry through CPU memory.");
		ERR_FAIL_COND(p_offset > buffer_get_allocation_size(p_buffer));
		const uint64_t available = buffer_get_allocation_size(p_buffer) - p_offset;
		if (p_size == BUFFER_WHOLE_SIZE) {
			p_size = available;
		}
		ERR_FAIL_COND(p_size > available);
		if (bytes(p_buffer)->gpu_storage) {
			ERR_FAIL_COND((p_offset | p_size) & 3u);
			EM_ASM({ Module["wgMini"].clearParticleStorage($0, $1, $2); }, bytes(p_buffer)->serial, uint32_t(p_offset), uint32_t(p_size));
		} else {
			memset(bytes(p_buffer)->data.ptr() + p_offset, 0, p_size);
			bytes(p_buffer)->changed(p_offset, p_offset + p_size);
		}
	}
	void command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) override {
		Bytes *src = bytes(p_src_buffer);
		Bytes *dst = bytes(p_dst_buffer);
		ERR_FAIL_COND_MSG(src->gpu_geometry || dst->gpu_geometry, "Mini cannot copy GPU-owned geometry through CPU memory.");
		if (src->gpu_storage && !dst->gpu_storage) {
			// Never present backing CPU bytes as if they were a successful
			// synchronous readback of data produced by the WebGPU queue.
			dst->cpu_read_failed = true;
			unsupported("CPU readback of GPU particle storage");
			return;
		}
		ERR_FAIL_COND(src->cpu_read_failed);
		for (uint32_t i = 0; i < p_regions.size(); i++) {
			const auto &r = p_regions[i];
			ERR_FAIL_COND(r.src_offset > src->data.size() || r.size > src->data.size() - r.src_offset ||
					r.dst_offset > dst->data.size() || r.size > dst->data.size() - r.dst_offset);
			if (dst->gpu_storage) {
				ERR_FAIL_COND(((r.src_offset | r.dst_offset | r.size) & 3u) || src == dst);
				const uint32_t from = src->gpu_storage ? uint32_t(r.src_offset) : uint32_t(uintptr_t(src->data.ptr() + r.src_offset));
				EM_ASM({ Module["wgMini"].copyParticleStorage($0, $1, $2, $3, $4); },
						dst->serial, uint32_t(r.dst_offset), src->gpu_storage ? src->serial : 0, from, uint32_t(r.size));
			} else {
				memmove(dst->data.ptr() + r.dst_offset, src->data.ptr() + r.src_offset, r.size);
				dst->changed(r.dst_offset, r.dst_offset + r.size);
			}
		}
	}
	void command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) override { unsupported(__func__); }
	void command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) override { unsupported(__func__); }
	void command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) override {
		Surface *s = surface(p_texture);
		if (s->desc.texture_type != TEXTURE_TYPE_2D) {
			unsupported("non-2D clear");
		} else if (realize(s)) {
			EM_ASM({ Module["wgMini"].clear($0, $1, $2, $3); }, s->serial, &p_color, p_subresources.base_mipmap, p_subresources.mipmap_count);
		}
	}
	void command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) override { unsupported(__func__); }
	void command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) override { transfer(p_dst_texture, p_src_buffer, p_regions, false); }
	void command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) override { transfer(p_src_texture, p_dst_buffer, p_regions, true); }
	void pipeline_free(PipelineID p_pipeline) override {
		Program *program = reinterpret_cast<Program *>(p_pipeline.id);
		if (program->raster_id && program->raster_id != UINT32_MAX) {
			EM_ASM({ Module["wgMini"]["spatial"]["free"]($0); }, program->raster_id);
		}
		memdelete(program);
	}
	void command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) override {
		if (p_shader.id) {
			const auto &shader = *reinterpret_cast<Shader *>(p_shader.id);
			if (!shader.skeleton_compute.is_empty() || !shader.particle_compute.is_empty()) {
				const uint32_t count = shader.particle_compute.is_empty() ? 24 : shader.particle_copy ? 32 : 8;
				compute.valid_push = p_first_index == 0 && p_data.size() == count;
				compute.push_words = compute.valid_push ? count : 0;
				if (compute.valid_push) {
					for (uint32_t i = 0; i < count; i++) {
						compute.push[i] = p_data[i];
					}
				}
				return;
			}
		}
		if (p_first_index < 32 && p_data.size() <= 32 - p_first_index) {
			if (!p_first_index) {
				memset(state.raster_push, 0, sizeof(state.raster_push));
			}
			for (uint32_t i = 0; i < p_data.size(); i++) {
				state.raster_push[p_first_index + i] = p_data[i];
			}
		}
		if (p_first_index == 0 && p_data.size() > 1) {
			state.instance = p_data[1];
			// Ubershader embeds sc_packed_2 after the ordinary DrawCall.
			state.luminance = 0.0f;
			if (p_data.size() == 8) {
				memcpy(&state.luminance, &p_data[6], sizeof(float));
			} else if (p_data.size() >= 11) {
				// TonemapMobile push constants: multiplier and exposure.
				memcpy(&state.luminance, &p_data[3], sizeof(float));
				memcpy(&state.exposure, &p_data[10], sizeof(float));
			}
		}
	}
	bool pipeline_cache_create(const Vector<uint8_t> &p_data) override { return false; }
	void pipeline_cache_free() override {}
	size_t pipeline_cache_query_size() override { return 0; }
	Vector<uint8_t> pipeline_cache_serialize() override { return {}; }
	RenderPassID render_pass_create(VectorView<Attachment> p_attachments, VectorView<Subpass> p_subpasses, VectorView<SubpassDependency> p_subpass_dependencies, uint32_t p_view_count, AttachmentReference p_fragment_density_map_attachment) override {
		Pass *pass = memnew(Pass);
		for (uint32_t i = 0; i < p_attachments.size(); i++) {
			pass->load.push_back(p_attachments[i].load_op);
		}
		for (uint32_t i = 0; i < p_subpasses.size(); i++) {
			auto &sp = p_subpasses[i];
			Route route;
			route.depth = sp.depth_stencil_reference.attachment;
			if (route.depth < p_attachments.size()) {
				route.depth_format = p_attachments[route.depth].format;
				route.samples = p_attachments[route.depth].samples < TEXTURE_SAMPLES_MAX ? TEXTURE_SAMPLES_COUNT[p_attachments[route.depth].samples] : 0;
			}
			if (sp.input_references.size()) {
				route.input = sp.input_references[0].attachment;
			}
			if (sp.color_references.size()) {
				route.color = sp.color_references[0].attachment;
				if (route.color < p_attachments.size()) {
					route.color_format = p_attachments[route.color].format;
				const bool single_color = p_view_count == 1 && route.depth == AttachmentReference::UNUSED &&
						sp.color_references.size() == 1 && sp.resolve_references.is_empty();
				route.color_only = single_color && sp.input_references.is_empty();
				route.color_input = single_color && sp.input_references.size() == 1 && route.input < p_attachments.size() &&
						route.input != route.color && p_attachments[route.input].samples == TEXTURE_SAMPLES_1 &&
						p_attachments[route.input].format == DATA_FORMAT_A2B10G10R10_UNORM_PACK32;
				route.samples = p_attachments[route.color].samples < TEXTURE_SAMPLES_MAX ? TEXTURE_SAMPLES_COUNT[p_attachments[route.color].samples] : 0;
				if (sp.resolve_references.size() == 1) {
					route.resolve = sp.resolve_references[0].attachment;
				}
				route.scene_color_depth = p_view_count == 1 && sp.color_references.size() == 1 &&
						sp.input_references.is_empty() && route.depth < p_attachments.size() &&
						p_attachments[route.color].samples == p_attachments[route.depth].samples &&
						route.color_format == DATA_FORMAT_A2B10G10R10_UNORM_PACK32 &&
						(route.depth_format == DATA_FORMAT_D24_UNORM_S8_UINT ||
								(spatial_scene_depth_views && route.samples == 1 && route.depth_format == DATA_FORMAT_D32_SFLOAT)) &&
						sp.depth_resolve_reference.attachment == AttachmentReference::UNUSED;
				route.can_resolve = route.scene_color_depth && route.samples == 4 && route.resolve < p_attachments.size() &&
						p_attachments[route.resolve].samples == TEXTURE_SAMPLES_1 && p_attachments[route.resolve].format == route.color_format;
				route.scene_color_depth &= route.samples == 1 ?
						sp.resolve_references.is_empty() || (sp.resolve_references.size() == 1 && route.resolve == AttachmentReference::UNUSED) : route.can_resolve;
				}
			}
			pass->routes.push_back(route);
		}
		return RenderPassID(pass);
	}
	void render_pass_free(RenderPassID p_render_pass) override { memdelete(reinterpret_cast<Pass *>(p_render_pass.id)); }
	void command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) override {
		state = State();
		state.target = reinterpret_cast<Target *>(p_framebuffer.id);
		state.render_area = p_rect;
		state.viewport = p_rect;
		state.scissor = p_rect;
		if (!state.target->swap) {
			state.pass = reinterpret_cast<Pass *>(p_render_pass.id);
		}
		if (state.pass && !state.pass->routes.is_empty()) {
			const auto &route = state.pass->routes[0];
			const Target &target = *state.target;
			if (route.color < target.images.size() && route.depth < target.images.size()) {
				// Do not materialize an approximate color/depth attachment,
				// clear it in the empty-pass fallback, or sample its unwritten
				// contents in another subpass of this render pass.
				if (!route.scene_color_depth) {
					state.rejected_scene = true;
					unsupported(vformat("Mobile color/depth attachment route: %s + %s", FORMAT_NAMES[route.color_format], FORMAT_NAMES[route.depth_format]).utf8().get_data());
				} else if (!scene_attachment_views(target, route)) {
					state.rejected_scene = true;
					unsupported("Mobile color/depth attachment view, resolve or render area");
				}
			}
			if (route.color < p_clear_values.size()) {
				state.clear = p_clear_values[route.color].color;
			}
			if (route.depth < p_clear_values.size()) {
				state.clear_depth = p_clear_values[route.depth].depth;
				// A render-pass load clear is scoped to the RD render area, not
				// the dynamic viewport/scissor. It also applies to empty lists.
				if (state.pass->load[route.depth] == ATTACHMENT_LOAD_OP_CLEAR && current_depth_only_route()) {
					clear_depth_rect(route, state.render_area, state.clear_depth);
				}
			}
		}
	}
	// A clear normally rides on the first draw. A completely culled frame
	// still needs its attachments initialized before a later subpass reads them.
	void finish_scene_subpass() {
		if (state.rejected_scene || state.subpass || !state.pass || state.pass->routes.is_empty()) {
			return;
		}
		const Route &route = state.pass->routes[0];
		const Target &target = *state.target;
		const bool msaa = supports_msaa_route(route);
		if (!state.drawn && spatial_canvas_enabled && route.color_only && route.samples == 1 && route.color < target.images.size() &&
				state.pass->load[route.color] == ATTACHMENT_LOAD_OP_CLEAR &&
				state.render_area == Rect2i(Point2i(), Size2i(target.width, target.height))) {
			if (const char *format = color_only_target_format(route.color_format)) {
				if (const uint32_t dst = color_target(target, route)) {
					EM_ASM({
						Module["wgMini"].clearColor($0, $1, $2, UTF8ToString($3), $4);
					}, dst, target.width, target.height, format, &state.clear);
				}
			}
		}
		if (!state.drawn && (route.samples == 1 || msaa) && route.color < target.images.size() && route.depth < target.images.size()) {
			const bool color = state.pass->load[route.color] == ATTACHMENT_LOAD_OP_CLEAR;
			const bool depth = state.pass->load[route.depth] == ATTACHMENT_LOAD_OP_CLEAR;
			if (color || depth) {
				const bool depth32 = route.depth_format == DATA_FORMAT_D32_SFLOAT;
				const uint32_t dst = depth32 ? color_target(target, route) : target.images[route.color];
				if (dst) {
					EM_ASM({
						Module["wgMini"].clearScene($0, $1, $2, $3, $4, $5, $6, !!$7);
					}, dst, target.width, target.height, target.images[route.depth], color ? &state.clear : nullptr, depth ? &state.clear_depth : nullptr, route.samples, depth32);
				}
			}
		}
		// WebGPU resolves when a pass ends. Issue one load-and-resolve pass
		// after the final draw, before the next RD subpass samples its result.
		if (msaa) {
			EM_ASM({
				Module["wgMini"].resolveScene($0, $1, $2, $3);
			}, target.images[route.color], target.images[route.resolve], target.width, target.height);
		}
	}
	void command_end_render_pass(CommandBufferID p_cmd_buffer) override {
		EM_ASM({ Module["wgMini"].endRasterPass(); });
		finish_scene_subpass();
		state = State();
	}
	void command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) override {
		EM_ASM({ Module["wgMini"].endRasterPass(); });
		finish_scene_subpass();
		state.subpass++;
		state.drawn = 0;
	}
	void command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) override {
		ERR_FAIL_COND(p_viewports.size() != 1);
		state.viewport = p_viewports[0];
	}
	void command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) override {
		ERR_FAIL_COND(p_scissors.size() != 1);
		state.scissor = p_scissors[0];
	}
	void command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) override {
		if (state.rejected_scene) {
			return;
		}
		const Route *route = current_depth_only_route();
		if (!route) {
			unsupported(__func__);
			return;
		}
		for (uint32_t i = 0; i < p_attachment_clears.size(); i++) {
			const auto &attachment = p_attachment_clears[i];
			if (attachment.aspect != TEXTURE_ASPECT_DEPTH_BIT) {
				unsupported("depth-only attachment clear aspect");
				continue;
			}
			for (uint32_t j = 0; j < p_rects.size(); j++) {
				// Attachment clears ignore dynamic scissor and viewport.
				clear_depth_rect(*route, state.render_area.intersection(p_rects[j]), attachment.value.depth);
			}
		}
	}
	void command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override { state.program = reinterpret_cast<Program *>(p_pipeline.id); }
	void command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override {
		for (uint32_t i = 0; i < p_set_count; i++) {
			ERR_FAIL_COND(i + p_first_set_index >= 4);
			state.sets[i + p_first_set_index] = reinterpret_cast<Resources *>(p_uniform_sets[i].id);
		}
	}
	void command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) override {
		draw(p_vertex_count, p_base_vertex, 0, false, p_instance_count, p_first_instance);
	}
	void command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) override {
		draw(p_index_count, p_first_index, p_vertex_offset, true, p_instance_count, p_first_instance);
	}
	void command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override { unsupported(__func__); }
	void command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override { unsupported(__func__); }
	void command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override { unsupported(__func__); }
	void command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override { unsupported(__func__); }
	void command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) override {
		ERR_FAIL_COND(p_binding_count > 32);
		state.vertex_bindings = p_binding_count;
		for (uint32_t i = 0; i < p_binding_count; i++) {
			state.vertex[i] = { bytes(p_buffers[i]), p_offsets[i] };
		}
	}
	void command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) override {
		state.ib = bytes(p_buffer);
		state.index_offset = p_offset;
		state.wide = p_format == INDEX_BUFFER_FORMAT_UINT32;
	}
	void command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) override {
		state.blend_constant = p_constants;
	}
	void command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) override {}
	PipelineID render_pipeline_create(ShaderID p_shader, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, PipelineRasterizationState p_rasterization_state, PipelineMultisampleState p_multisample_state, PipelineDepthStencilState p_depth_stencil_state, PipelineColorBlendState p_blend_state, VectorView<int32_t> p_color_attachments, BitField<PipelineDynamicStateFlags> p_dynamic_state, RenderPassID p_render_pass, uint32_t p_render_subpass, VectorView<PipelineSpecializationConstant> p_specialization_constants) override {
		if (reinterpret_cast<Shader *>(p_shader.id)->translated) {
			ERR_FAIL_COND_V(!p_vertex_format || p_render_primitive != RENDER_PRIMITIVE_TRIANGLES || p_render_subpass ||
							p_rasterization_state.cull_mode != POLYGON_CULL_DISABLED || p_rasterization_state.wireframe || p_rasterization_state.discard_primitives ||
							p_multisample_state.sample_count != TEXTURE_SAMPLES_1 || p_depth_stencil_state.enable_depth_test || p_depth_stencil_state.enable_depth_write ||
							p_depth_stencil_state.enable_stencil || p_blend_state.enable_logic_op || p_blend_state.attachments.size() != 1 ||
							p_blend_state.attachments[0].enable_blend,
					PipelineID());
		}
		Program *program = memnew(Program);
		static_cast<Shader &>(*program) = *reinterpret_cast<Shader *>(p_shader.id);
		if (p_vertex_format) {
			static_cast<Layout &>(*program) = *reinterpret_cast<Layout *>(p_vertex_format.id);
		}
		program->primitive = p_render_primitive;
		program->raster_samples = p_multisample_state.sample_count < TEXTURE_SAMPLES_MAX ? TEXTURE_SAMPLES_COUNT[p_multisample_state.sample_count] : 0;
		const bool scene_layout = program->viewport_sky ?
				!p_vertex_format && p_depth_stencil_state.enable_depth_test && !p_depth_stencil_state.enable_depth_write &&
						p_depth_stencil_state.depth_compare_operator == COMPARE_OP_GREATER_OR_EQUAL &&
						!p_rasterization_state.enable_depth_clamp && !p_rasterization_state.depth_bias_enabled : bool(p_vertex_format);
		program->mobile_color = spatial_enabled && !program->color_only_raster() && scene_layout && !p_render_subpass &&
				p_rasterization_state.cull_mode < POLYGON_CULL_MAX && !p_rasterization_state.wireframe &&
				!p_rasterization_state.discard_primitives &&
				(program->raster_samples == 1 || (spatial_msaa_enabled && program->raster_samples == 4)) &&
				!p_multisample_state.enable_sample_shading && p_multisample_state.sample_mask.is_empty() &&
				!p_multisample_state.enable_alpha_to_coverage && !p_multisample_state.enable_alpha_to_one &&
				(p_depth_stencil_state.enable_depth_test || spatial_scene_color_enabled) &&
				!p_depth_stencil_state.enable_stencil &&
				!p_blend_state.enable_logic_op && p_blend_state.attachments.size() == 1 &&
				(!p_blend_state.attachments[0].enable_blend || spatial_scene_color_enabled);
		program->raster_flags = uint32_t(p_rasterization_state.cull_mode) | (uint32_t(p_rasterization_state.front_face) << 2) |
				(uint32_t(MAX(program->topology(), 0)) << 3);
		const bool color_subpass = program->subpass_tonemap ? p_render_subpass == 1 : !p_render_subpass;
		program->color_only_pipeline = spatial_canvas_enabled && program->color_only_raster() && color_subpass &&
				program->topology() >= 0 &&
				p_rasterization_state.cull_mode < POLYGON_CULL_MAX &&
				!p_rasterization_state.enable_depth_clamp && !p_rasterization_state.depth_bias_enabled &&
				!p_rasterization_state.discard_primitives && !p_rasterization_state.wireframe &&
				p_rasterization_state.line_width == 1.0f &&
				program->raster_samples == 1 && !p_multisample_state.enable_sample_shading &&
				p_multisample_state.sample_mask.is_empty() && !p_multisample_state.enable_alpha_to_coverage &&
				!p_multisample_state.enable_alpha_to_one && (!p_depth_stencil_state.enable_depth_test || program->radiance_seed) &&
				!p_depth_stencil_state.enable_depth_write && !p_depth_stencil_state.enable_stencil &&
				!p_blend_state.enable_logic_op && p_blend_state.attachments.size() == 1;
		if (program->color_only_pipeline || program->mobile_color) {
			program->color_blend = p_blend_state.attachments[0];
		}
		program->mini_depth_raster = p_rasterization_state.cull_mode < POLYGON_CULL_MAX &&
				!p_rasterization_state.wireframe && !p_rasterization_state.discard_primitives &&
				!p_rasterization_state.enable_depth_clamp && !p_rasterization_state.depth_bias_enabled &&
				p_multisample_state.sample_count == TEXTURE_SAMPLES_1 && !p_depth_stencil_state.enable_stencil;
		// A disabled depth test leaves the shared depth attachment untouched.
		// WebGPU expresses that RD pipeline as compare=always, no writes.
		program->depth_write = p_depth_stencil_state.enable_depth_test && p_depth_stencil_state.enable_depth_write;
		if (p_depth_stencil_state.enable_depth_test) {
			program->depth_compare = p_depth_stencil_state.depth_compare_operator;
		}
		for (uint32_t i = 0; i < p_specialization_constants.size(); i++) {
			const auto &sc = p_specialization_constants[i];
			if (spatial_enabled && !program->raster_vertex.is_empty()) {
				program->constants.push_back(sc.constant_id);
				program->constants.push_back(sc.type == PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT);
				uint32_t raw;
				memcpy(&raw, &sc.int_value, sizeof(raw));
				program->constants.push_back(raw);
			}
			if (sc.constant_id == 2 && sc.type == PIPELINE_SPECIALIZATION_CONSTANT_TYPE_FLOAT && sc.float_value > 0.0f) {
				program->luminance = sc.float_value;
			}
		}
		if (p_render_pass && !p_render_subpass) {
			const auto &routes = reinterpret_cast<Pass *>(p_render_pass.id)->routes;
			if (!routes.is_empty()) {
				prepare_spatial(*program, routes[0]);
			}
		}
		return PipelineID(program);
	}
	// Translate and compile a Mobile scene pipeline before its first draw.
	void prepare_spatial(Program &program, const Route &route) {
		const bool color = route.scene_color_depth;
		const bool caster = route.color == UINT32_MAX && route.samples == 1 &&
				(route.depth_format == DATA_FORMAT_D16_UNORM || route.depth_format == DATA_FORMAT_D32_SFLOAT);
		if (program.raster_vertex.is_empty() || program.color_only_raster() || program.topology() < 0 ||
				(color ? !spatial_scene_color_enabled || !program.mobile_color || program.raster_samples != route.samples || program.raster_fragment.is_empty() :
						 !caster || !spatial_depth_enabled || !program.mini_depth_raster || program.viewport_sky)) {
			return;
		}
		uint32_t color_pipeline[8];
		program.color_words(color_pipeline);
		LocalVector<uint32_t> attributes;
		for (const VertexAttribute &attr : program.attributes) {
			const VertexRecord record(attr);
			if (record.format) {
				attributes.push_back(attr.location);
				attributes.push_back(attr.binding);
				attributes.push_back(record.stride);
				attributes.push_back(attr.frequency == VERTEX_FREQUENCY_INSTANCE);
				attributes.push_back(record.offset);
				attributes.push_back(uint32_t(uintptr_t(record.format)));
			}
		}
		const auto &vert = program.raster_vertex;
		const auto &frag = program.raster_fragment;
		const char *depth_format = route.depth_format == DATA_FORMAT_D16_UNORM ? "depth16unorm" :
				route.depth_format == DATA_FORMAT_D32_SFLOAT				   ? "depth32float" :
																				 "depth24plus-stencil8";
		program.raster_id = EM_ASM_INT({
			const attributes = [];
			for (let i = $7 / 4; i < $7 / 4 + $8; i += 6) {
				attributes.push({
					location: HEAPU32[i], binding: HEAPU32[i + 1], stride: HEAPU32[i + 2],
					instanced: !!HEAPU32[i + 3], offset: HEAPU32[i + 4], format: UTF8ToString(HEAPU32[i + 5]),
				});
			}
			return Module["wgMini"]["spatial"]["prepare"]($0, HEAPU8.subarray($1, $1 + $2),
					HEAPU8.subarray($3, $3 + $4), HEAPU32.subarray($5 / 4, $5 / 4 + $6),
					$9 ? HEAPU32.subarray($9 / 4, $9 / 4 + 8) : null, false, {
						colorFormat: $9 ? "rgb10a2unorm" : null, depthFormat: UTF8ToString($10), samples: $11,
						compare: $12, write: $13, raster: $14, attributes: attributes,
					});
		}, program.serial, vert.ptr(), uint32_t(vert.size()), frag.ptr(), uint32_t(frag.size()), program.constants.ptr(), program.constants.size(),
				attributes.ptr(), attributes.size(), color ? color_pipeline : nullptr, depth_format, route.samples,
				program.depth_compare, program.depth_write, program.raster_flags);
		program.raster_ready = !program.raster_id;
	}
	bool render_pipeline_is_ready(PipelineID p_pipeline) override {
		Program *program = reinterpret_cast<Program *>(p_pipeline.id);
		if (!program->raster_ready && program->raster_id != UINT32_MAX) {
			program->raster_ready = EM_ASM_INT({ return Module["wgMini"]["spatial"]["ready"]($0); }, program->raster_id);
		}
		return program->raster_ready;
	}
	void command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override {
		compute.program = reinterpret_cast<Program *>(p_pipeline.id);
	}
	void command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override {
		if (!p_shader.id) {
			return;
		}
		const auto &shader = *reinterpret_cast<Shader *>(p_shader.id);
		if (shader.skeleton_compute.is_empty() && shader.particle_compute.is_empty()) {
			return;
		}
		ERR_FAIL_COND(p_first_set_index > 4 || p_set_count > 4 - p_first_set_index || p_set_count > p_uniform_sets.size() || p_dynamic_offsets);
		for (uint32_t i = 0; i < p_set_count; ++i) {
			compute.sets[p_first_set_index + i] = reinterpret_cast<Resources *>(p_uniform_sets[i].id);
		}
	}
	void command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) override {
		Program *program = compute.program;
		if (program && !program->particle_compute.is_empty()) {
			ERR_FAIL_COND(p_y_groups != 1 || p_z_groups != 1);
			dispatch_particles(*program, p_x_groups);
			return;
		}
		if (!program || program->skeleton_compute.is_empty()) {
			unsupported(__func__);
			return;
		}
		const uint32_t vertex_count = compute.push[4];
		const uint64_t stride_words = uint64_t(compute.push[5]) + compute.push[10];
		ERR_FAIL_COND(!compute.valid_push || !vertex_count || !stride_words || stride_words > 6 || compute.push[10] > 2 ||
				p_x_groups != (uint64_t(vertex_count) + 63) / 64 || p_y_groups != 1 || p_z_groups != 1);
		if (program->raster_id == UINT32_MAX) {
			return;
		}
		if (!program->raster_id) {
			const auto &code = program->skeleton_compute;
			program->raster_id = EM_ASM_INT({
				return Module["wgMini"]["spatial"]["compileGeometry"](HEAPU8.subarray($0, $0 + $1));
			}, code.ptr(), uint32_t(code.size()));
			if (!program->raster_id) {
				program->raster_id = UINT32_MAX;
				return;
			}
		}

		// Only the stock skeleton manifest's single writable buffer may become
		// GPU-owned. The other five storage inputs are immutable per dispatch.
		const uint32_t expected[][2] = { { 0, 1 }, { 0, 2 }, { 1, 0 }, { 1, 1 }, { 1, 2 }, { 2, 0 } };
		Bytes *buffers[6] = {};
		for (uint32_t i = 0; i < 6; ++i) {
			const auto *set = compute.sets[expected[i][0]];
			ERR_FAIL_NULL(set);
			for (const BoundUniform &u : set->reflected) {
				if (u.binding == expected[i][1] && u.type == UNIFORM_TYPE_STORAGE_BUFFER && u.ids.size() == 1) {
					buffers[i] = reinterpret_cast<Bytes *>(u.ids[0].id);
					break;
				}
			}
			ERR_FAIL_NULL(buffers[i]);
		}
		const uint64_t vertex_bytes = uint64_t(vertex_count) * stride_words * sizeof(uint32_t);
		Bytes *dst = buffers[0];
		ERR_FAIL_COND(!dst->storage_vertex || vertex_bytes > dst->data.size() || vertex_bytes > buffers[2]->data.size());
		uint32_t input[10];
		for (uint32_t i = 1; i < 6; ++i) {
			ERR_FAIL_COND(buffers[i] == dst || buffers[i]->gpu_geometry || buffers[i]->gpu_storage || buffers[i]->cpu_read_failed ||
					!buffers[i]->data.size() || buffers[i]->data.size() % 4);
			sync(buffers[i]);
			input[(i - 1) * 2] = buffers[i]->serial;
			input[(i - 1) * 2 + 1] = buffers[i]->data.size();
		}
		if (EM_ASM_INT({
				return Module["wgMini"]["spatial"]["dispatchGeometry"]($0, $1, $2, $3, $4,
						HEAPU32.subarray($5 / 4, $5 / 4 + 10));
			}, program->raster_id, p_x_groups, dst->serial, uint32_t(dst->data.size()), compute.push, input)) {
			dst->gpu_geometry = true;
		}
	}
	void command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) override { unsupported(__func__); }
	PipelineID compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) override {
		Program *program = memnew(Program);
		static_cast<Shader &>(*program) = *reinterpret_cast<Shader *>(p_shader.id);
		return PipelineID(program);
	}
	AccelerationStructureID blas_create(VectorView<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags) override {
		unsupported(__func__);
		return {};
	}
	AccelerationStructureID tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags) override {
		unsupported(__func__);
		return {};
	}
	void acceleration_structure_instance_write(uint8_t *r_driver_instance, const AccelerationStructureInstance &p_instance) override { unsupported(__func__); }
	void acceleration_structure_free(AccelerationStructureID p_acceleration_structure) override { unsupported(__func__); }
	uint32_t acceleration_structure_get_scratch_size_bytes(AccelerationStructureID p_acceleration_structure) override {
		unsupported(__func__);
		return {};
	}
	RaytracingPipelineID raytracing_pipeline_create(VectorView<PipelineShader> p_shaders, VectorView<uint32_t> p_raygen_shader_indices, VectorView<uint32_t> p_miss_shader_indices, VectorView<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth, ShaderID p_layout_defining_shader) override {
		unsupported(__func__);
		return {};
	}
	void raytracing_pipeline_free(RaytracingPipelineID p_pipeline) override { unsupported(__func__); }
	bool raytracing_pipeline_get_shader_group_handles(RaytracingPipelineID p_pipeline, uint32_t p_group_index_offset, VectorView<uint32_t> p_group_indices, uint8_t *r_data, uint32_t p_data_stride_bytes) override {
		unsupported(__func__);
		return {};
	}
	void command_build_blas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer) override { unsupported(__func__); }
	void command_build_tlas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer, BufferID p_instance_buffer, uint32_t p_instance_offset, uint32_t p_instance_count) override { unsupported(__func__); }
	void command_bind_raytracing_pipeline(CommandBufferID p_cmd_buffer, RaytracingPipelineID p_pipeline) override { unsupported(__func__); }
	void command_bind_raytracing_uniform_set(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override { unsupported(__func__); }
	void command_trace_rays(CommandBufferID p_cmd_buffer, const ShaderBindingTable &p_raygen_sbt, const ShaderBindingTable &p_miss_sbt, const ShaderBindingTable &p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth) override { unsupported(__func__); }
	QueryPoolID timestamp_query_pool_create(uint32_t p_query_count) override { return QueryPoolID(serial++); }
	void timestamp_query_pool_free(QueryPoolID p_pool_id) override {}
	void timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) override { memset(r_results, 0, p_query_count * sizeof(uint64_t)); }
	uint64_t timestamp_query_result_to_time(uint64_t p_result) override { return 0; }
	void command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) override {}
	void command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) override {}
	void command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) override {}
	void command_end_label(CommandBufferID p_cmd_buffer) override {}
	void command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) override {}
	void begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) override {}
	void end_segment() override {}
	void set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) override {}
	uint64_t get_resource_native_handle(DriverResource p_type, ID p_driver_id) override { return 0; }
	uint64_t get_total_memory_used() override { return 0; }
	uint64_t get_lazily_memory_used() override { return 0; }
	uint64_t limit_get(Limit p_limit) override {
		switch (p_limit) {
			case LIMIT_MAX_BOUND_UNIFORM_SETS:
				return 4;
			case LIMIT_MAX_FRAMEBUFFER_COLOR_ATTACHMENTS:
				return 8;
			case LIMIT_MAX_UNIFORM_BUFFER_SIZE:
				return 65536;
			case LIMIT_MAX_PUSH_CONSTANT_SIZE:
				return 128;
			case LIMIT_MIN_UNIFORM_BUFFER_OFFSET_ALIGNMENT:
				return 256;
			case LIMIT_MAX_DRAW_INDEXED_INDEX:
				return UINT32_MAX;
			case LIMIT_MAX_TEXTURE_SIZE_1D:
			case LIMIT_MAX_TEXTURE_SIZE_2D:
			case LIMIT_MAX_TEXTURE_SIZE_CUBE:
			case LIMIT_MAX_FRAMEBUFFER_WIDTH:
			case LIMIT_MAX_FRAMEBUFFER_HEIGHT:
			case LIMIT_MAX_VIEWPORT_DIMENSIONS_X:
			case LIMIT_MAX_VIEWPORT_DIMENSIONS_Y:
				return 8192;
			case LIMIT_MAX_TEXTURE_SIZE_3D:
				return 2048;
			case LIMIT_MAX_TEXTURE_ARRAY_LAYERS:
				return 256;
			case LIMIT_SUBGROUP_SIZE:
			case LIMIT_SUBGROUP_MIN_SIZE:
			case LIMIT_SUBGROUP_MAX_SIZE:
			case LIMIT_SUBGROUP_IN_SHADERS:
			case LIMIT_SUBGROUP_OPERATIONS:
				return 0;
			default:
				return 32;
		}
	}
	bool has_feature(Features p_feature) override { return false; }
	const MultiviewCapabilities &get_multiview_capabilities() override { return multiview; }
	const FragmentShadingRateCapabilities &get_fragment_shading_rate_capabilities() override { return shading; }
	const FragmentDensityMapCapabilities &get_fragment_density_map_capabilities() override { return density; }
	String get_api_name() const override { return "WebGPU"; }
	String get_api_version() const override { return "mini"; }
	String get_pipeline_cache_uuid() const override { return String(); }
	const Capabilities &get_capabilities() const override { return capabilities; }
	const RenderingShaderContainerFormat &get_shader_container_format() const override { return format; }
	uint64_t api_trait_get(ApiTrait trait) override {
		switch (trait) {
			case API_TRAIT_HONORS_PIPELINE_BARRIERS:
				return 0;
			case API_TRAIT_TEXTURE_TRANSFER_ALIGNMENT:
				return 4;
			case API_TRAIT_TEXTURE_DATA_ROW_PITCH_STEP:
				return 256;
			default:
				return RDD::api_trait_get(trait);
		}
	}
};

class MiniContext final : public RenderingContextDriver {
	Device device;
	uint32_t width = 0;
	uint32_t height = 0;
	bool resize = true;

public:
	Error initialize() override {
		device.name = "Browser WebGPU (experimental Mobile subset)";
		return OK;
	}
	const Device &device_get(uint32_t p_device_index) const override { return device; }
	uint32_t device_get_count() const override { return 1; }
	bool device_supports_present(uint32_t p_device_index, SurfaceID p_surface) const override { return true; }
	RenderingDeviceDriver *driver_create() override { return memnew(MiniDriver); }
	void driver_free(RenderingDeviceDriver *p_driver) override { memdelete(p_driver); }
	SurfaceID surface_create(const void *p_platform_data) override {
		return EM_ASM_INT({ return Module["wgMini"].configure(UTF8ToString($0)); }, p_platform_data);
	}
	void surface_set_size(SurfaceID p_surface, uint32_t p_width, uint32_t p_height) override {
		width = p_width;
		height = p_height;
		resize = true;
	}
	void surface_set_vsync_mode(SurfaceID p_surface, DisplayServerEnums::VSyncMode p_vsync_mode) override {}
	DisplayServerEnums::VSyncMode surface_get_vsync_mode(SurfaceID p_surface) const override { return DisplayServerEnums::VSYNC_ENABLED; }
	void surface_set_hdr_output_enabled(SurfaceID p_surface, bool p_enabled) override {}
	bool surface_get_hdr_output_enabled(SurfaceID p_surface) const override { return false; }
	void surface_set_hdr_output_reference_luminance(SurfaceID p_surface, float p_reference_luminance) override {}
	float surface_get_hdr_output_reference_luminance(SurfaceID p_surface) const override { return 1.0f; }
	void surface_set_hdr_output_max_luminance(SurfaceID p_surface, float p_max_luminance) override {}
	float surface_get_hdr_output_max_luminance(SurfaceID p_surface) const override { return 1.0f; }
	void surface_set_hdr_output_linear_luminance_scale(SurfaceID p_surface, float p_linear_luminance_scale) override {}
	float surface_get_hdr_output_linear_luminance_scale(SurfaceID p_surface) const override { return 1.0f; }
	float surface_get_hdr_output_max_value(SurfaceID p_surface) const override { return 1.0f; }
	uint32_t surface_get_width(SurfaceID p_surface) const override { return width; }
	uint32_t surface_get_height(SurfaceID p_surface) const override { return height; }
	void surface_set_needs_resize(SurfaceID p_surface, bool p_needs_resize) override { resize = p_needs_resize; }
	bool surface_get_needs_resize(SurfaceID p_surface) const override { return resize; }
	void surface_destroy(SurfaceID p_surface) override {
		EM_ASM({ Module["wgMini"].dispose(); });
	}
	bool is_debug_utils_enabled() const override { return false; }
};

} // namespace

RenderingContextDriver *create_webgpu_mini() {
	return memnew(MiniContext);
}


bool MiniDriver::dispatch_particles(Program &program, uint32_t groups) {
	const uint32_t push_words = program.particle_copy ? 32 : 8;
	ERR_FAIL_COND_V(!groups || !compute.valid_push || compute.push_words != push_words, false);
	if (program.particle_copy && !(compute.push[15] & 2u)) {
		unsupported("3D particle instance copy");
		return false;
	}
	if (program.raster_id == UINT32_MAX) {
		return false;
	}
	if (!program.raster_id) {
		const auto &code = program.particle_compute;
		program.raster_id = EM_ASM_INT({
			return Module["wgMini"]["spatial"]["compileParticle"](HEAPU8.subarray($0, $0 + $1), !!$2);
		}, code.ptr(), uint32_t(code.size()), program.particle_copy);
		if (!program.raster_id) {
			program.raster_id = UINT32_MAX;
			return false;
		}
	}

	LocalVector<uint32_t> bindings;
	LocalVector<Bytes *> written;
	auto access = [&](uint32_t set, uint32_t slot) -> uint32_t {
		return EM_ASM_INT({ return Module["wgMini"]["spatial"]["particleAccess"]($0, $1, $2); },
				program.raster_id, set, slot);
	};
	auto record = [&](uint32_t set, uint32_t slot, uint32_t kind, uint32_t resource, uint32_t size, uint32_t data = 0) {
		bindings.push_back(set);
		bindings.push_back(slot);
		bindings.push_back(kind);
		bindings.push_back(resource);
		bindings.push_back(size);
		bindings.push_back(data);
	};
	auto texture = [&](uint32_t set, uint32_t slot, ID id) -> bool {
		auto *tex = reinterpret_cast<Surface *>(id.id);
		if (!tex || !realize(tex)) {
			return false;
		}
		record(set, slot, 3, tex->texture_binding(), view_flags(*tex));
		return true;
	};
	for (uint32_t set = 0; set < 4; ++set) {
		if (!compute.sets[set]) {
			continue;
		}
		for (const BoundUniform &u : compute.sets[set]->reflected) {
			// The compiler relocates only the stock collision descriptor
			// array; all material resources use their original reflection.
			if (!program.particle_copy && set == 2 && !u.binding) {
				ERR_FAIL_COND_V(u.type != UNIFORM_TYPE_TEXTURE || u.ids.size() != 7, false);
				for (uint32_t layer = 0; layer < 7; ++layer) {
					ERR_FAIL_COND_V(access(set, 8 + layer) && !texture(set, 8 + layer, u.ids[layer]), false);
				}
				continue;
			}
			const uint32_t slot_access = access(set, u.binding);
			if (!slot_access) {
				continue;
			}
			if (u.type == UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
				ERR_FAIL_COND_V(u.ids.size() != 2 || !texture(set, u.binding, u.ids[1]), false);
				const int32_t sampler = EM_ASM_INT({
					return Module["wgMini"]["spatial"]["combinedSampler"]($0, $1, $2);
				}, program.raster_id, set, u.binding);
				ERR_FAIL_COND_V(sampler < 0, false);
				if (access(set, sampler)) {
					record(set, sampler, 4, uint32_t(u.ids[0].id), 0);
				}
				continue;
			}
			ERR_FAIL_COND_V(u.ids.size() != 1, false);
			switch (u.type) {
				case UNIFORM_TYPE_TEXTURE:
					ERR_FAIL_COND_V(!texture(set, u.binding, u.ids[0]), false);
					break;
				case UNIFORM_TYPE_SAMPLER:
					record(set, u.binding, 4, uint32_t(u.ids[0].id), 0);
					break;
				case UNIFORM_TYPE_UNIFORM_BUFFER:
				case UNIFORM_TYPE_STORAGE_BUFFER: {
					auto *buffer = reinterpret_cast<Bytes *>(u.ids[0].id);
					ERR_FAIL_COND_V(!buffer || !buffer->data.size() || buffer->data.size() % 4 ||
							buffer->gpu_geometry || buffer->cpu_read_failed, false);
					const uint32_t size = buffer->data.size();
					const uint32_t ptr = uint32_t(uintptr_t(buffer->data.ptr()));
					if (buffer->gpu_storage || slot_access == 2) {
						ERR_FAIL_COND_V(!buffer->storage || u.type != UNIFORM_TYPE_STORAGE_BUFFER, false);
						record(set, u.binding, 5, buffer->serial, size, buffer->gpu_storage ? 0 : ptr);
						if (slot_access == 2) {
							written.push_back(buffer);
						}
					} else {
						sync(buffer);
						record(set, u.binding, 6, buffer->serial, size);
					}
				} break;
				default:
					unsupported("particle compute uniform type");
					return false;
			}
		}
	}
	if (!EM_ASM_INT({
			return Module["wgMini"]["spatial"]["dispatchParticle"]($0, $1, $2, $3, HEAPU32.subarray($4 / 4, $4 / 4 + $5));
		}, program.raster_id, groups, compute.push, push_words * sizeof(uint32_t), bindings.ptr(), bindings.size())) {
		return false;
	}
	for (Bytes *buffer : written) {
		buffer->gpu_storage = true;
	}
	return true;
}

bool MiniDriver::draw_spatial(Program &program, uint32_t dst, uint32_t depth, bool clear_color, bool clear_depth, uint32_t count, uint32_t first, int32_t base, bool indexed, uint32_t instance_count, uint32_t first_instance) {
	// Use the same reflected resources and vertex ABI for three attachment
	// routes: Canvas color, Mobile scene color+depth, and Mobile caster depth.
	const auto &target = *state.target;
	const Route *depth_only = dst ? nullptr : current_depth_only_route();
	const Route &route = state.pass->routes[state.subpass];
	const bool msaa = supports_msaa_route(route);
	bool subpass_color = false;
	if (program.subpass_tonemap && state.subpass == 1 && route.color_input) {
		const Route &producer = state.pass->routes[0];
		const Rect2i full(Point2i(), Size2i(target.width, target.height));
		subpass_color = producer.scene_color_depth && target.base_2d(route.input) && target.base_2d(route.color) &&
				route.input == (producer.samples == 4 ? producer.resolve : producer.color) &&
				state.render_area == full && state.viewport == full && state.scissor.encloses(full);
	}
	const bool color_only = program.subpass_tonemap ? subpass_color : route.color_only;
	if (program.octmap_effect) {
		const Rect2i full(Point2i(), Size2i(target.width, target.height));
		Surface *color = route.color < target.surfaces.size() ? target.surfaces[route.color] : nullptr;
		if (!color_only || !color || !color->slice.id || depth || indexed || count != 3 || first ||
				instance_count != 1 || first_instance || state.render_area != full || state.viewport != full ||
				!state.scissor.encloses(full)) {
			unsupported("octmap raster pass state");
			return false;
		}
	}
	if (program.color_only_raster() && color_only && !depth && route.samples == 1) {
		dst = color_target(target, route);
	}
	const bool depth32 = dst && depth && route.depth_format == DATA_FORMAT_D32_SFLOAT && route.scene_color_depth;
	if (depth32) {
		dst = color_target(target, route);
		if (!dst) {
			return false;
		}
	}
	const char *color_format = program.color_only_raster() && color_only && dst && !depth && route.samples == 1 ?
			color_only_target_format(route.color_format) : nullptr;
	const bool supported = program.color_only_raster() ?
			program.color_only_pipeline && color_format && target.width && target.height &&
					(!clear_color || state.render_area == Rect2i(Point2i(), Size2i(target.width, target.height))) :
			program.topology() >= 0 && (dst ? program.mobile_color &&
					route.samples == program.raster_samples && (route.samples == 1 || msaa) : depth_only && program.mini_depth_raster);
	if (program.viewport_sky) {
		const Rect2i full(Point2i(), Size2i(target.width, target.height));
		if (!dst || !depth || indexed || count != 3 || first || instance_count != 1 || first_instance ||
				state.render_area != full || state.viewport != full || !state.scissor.encloses(full)) {
			unsupported("viewport sky raster state");
			return false;
		}
	}
	if (!supported || !count || !instance_count || (state.subpass != 0 && !subpass_color)) {
		unsupported(program.color_only_raster() ? "translated color-only render pass" : "translated Mobile render pass");
		return false;
	}
	int32_t rects[8];
	if ((depth_only || program.color_only_raster()) && !draw_rects(rects)) {
		return false;
	}
	if (program.raster_id == UINT32_MAX) {
		return false;
	}
	if (!program.raster_id) {
		const auto &vert = program.raster_vertex;
		const auto &frag = program.raster_fragment;
		uint32_t color_pipeline[8];
		program.color_words(color_pipeline);
		program.raster_id = EM_ASM_INT({
			return Module["wgMini"]["spatial"]["compile"]($9, HEAPU8.subarray($0, $0 + $1),
					HEAPU8.subarray($2, $2 + $3), HEAPU32.subarray($4 / 4, $4 / 4 + $5),
					$6 ? HEAPU32.subarray($6 / 4, $6 / 4 + 8) : null,
					$7 ? HEAPU32.subarray($7 / 4, $7 / 4 + 8) : null, !!$8);
		}, vert.ptr(), uint32_t(vert.size()), frag.ptr(), uint32_t(frag.size()), program.constants.ptr(), program.constants.size(),
				program.color_only_raster() ? color_pipeline : nullptr,
				dst && program.mobile_color && spatial_scene_color_enabled ? color_pipeline : nullptr, subpass_color, program.serial);
		if (!program.raster_id) {
			program.raster_id = UINT32_MAX;
			return false;
		}
	}
	if (!program.raster_linked) {
		// Finishes the translation if it still runs in the background.
		if (!EM_ASM_INT({ return Module["wgMini"]["spatial"]["link"]($0); }, program.raster_id)) {
			EM_ASM({ Module["wgMini"]["spatial"]["free"]($0); }, program.raster_id);
			program.raster_id = UINT32_MAX;
			return false;
		}
		program.raster_linked = true;
		program.raster_locations = EM_ASM_INT({ return Module["wgMini"]["spatial"]["streams"]($0); }, program.raster_id);
	}
	// Prevent a seed from reading its own output and reject dependent sky
	// variants until Mini implements their half/quarter-resolution inputs.
	// A sampled user sky material texture is a separate resource.
	if ((program.viewport_sky || program.radiance_seed) && (program.needs(2, 0) || program.needs(2, 1) || program.needs(2, 2))) {
		unsupported("viewport sky requires an auxiliary sky pass");
		return false;
	}
	// Serial, first word and end of each set, then records of binding, kind,
	// resource and size (or view flags).
	LocalVector<uint32_t> bind;
	bind.resize_initialized(12);
	auto resource_record = [&](uint32_t binding, uint32_t kind, uint32_t resource, uint32_t size) {
		bind.push_back(binding);
		bind.push_back(kind);
		bind.push_back(resource);
		bind.push_back(size);
	};
	for (uint32_t set = 0; set < 4; set++) {
		bind[set * 3 + 1] = bind.size();
		bind[set * 3 + 2] = bind.size();
		if (!state.sets[set]) {
			continue;
		}
		bind[set * 3] = state.sets[set]->serial;
		for (const BoundUniform &u : state.sets[set]->reflected) {
			if (!program.needs(set, u.binding)) {
				continue;
			}
			if (u.type == UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
				ERR_FAIL_COND_V_MSG(u.ids.size() != 2, false, "Mini supports single sampler/texture pairs, not arrays.");
				const int32_t sampler_binding = program.combined_sampler(set, u.binding);
				ERR_FAIL_COND_V_MSG(sampler_binding < 0, false, "Missing sidecar manifest entry for a combined sampler.");
				Surface *tex = reinterpret_cast<Surface *>(u.ids[1].id);
				ERR_FAIL_NULL_V(tex, false);
				ERR_FAIL_COND_V(!realize(tex), false);
				resource_record(u.binding, 3, tex->texture_binding(), view_flags(*tex));
				resource_record(uint32_t(sampler_binding), 4, uint32_t(u.ids[0].id), 0);
				continue;
			}
			if (u.ids.size() != 1) {
				continue;
			}
			const uint64_t id = u.ids[0].id;
			uint32_t kind = 0, resource = 0, size = 0;
			switch (u.type) {
				case UNIFORM_TYPE_UNIFORM_BUFFER:
				case UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
				case UNIFORM_TYPE_STORAGE_BUFFER:
				case UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC: {
					Bytes *buffer = reinterpret_cast<Bytes *>(id);
					ERR_FAIL_NULL_V(buffer, false);
					const bool uniform = u.type == UNIFORM_TYPE_UNIFORM_BUFFER || u.type == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC;
					ERR_FAIL_COND_V(buffer->cpu_read_failed || (buffer->gpu_storage && uniform), false);
					kind = buffer->gpu_storage ? 5 : 6;
					resource = buffer->serial;
					size = (uint32_t(buffer->data.size()) + 3) & ~3u;
					if (kind == 6) {
						sync(buffer);
					}
				} break;
				case UNIFORM_TYPE_INPUT_ATTACHMENT: {
					const Surface *tex = reinterpret_cast<Surface *>(id);
					ERR_FAIL_COND_V(!subpass_color || set || u.binding || !tex ||
							!tex->is_base_2d() || tex->serial != target.images[route.input], false);
					// The preceding color subpass has already realized the
					// source and, for 4x MSAA, flushed the native resolve.
					kind = 3;
					resource = tex->serial;
				} break;
				case UNIFORM_TYPE_TEXTURE: {
					Surface *tex = reinterpret_cast<Surface *>(id);
					ERR_FAIL_NULL_V(tex, false);
					ERR_FAIL_COND_V(!realize(tex), false);
					kind = 3;
					resource = tex->texture_binding();
					size = view_flags(*tex); // For a texture binding this word selects view, not size.
				} break;
				case UNIFORM_TYPE_SAMPLER: {
					kind = 4;
					resource = uint32_t(id);
				} break;
				default:
					unsupported(vformat("translated raster binding type %s at set %s binding %s", int(u.type), set, u.binding).utf8().get_data());
					return false;
			}
			resource_record(u.binding, kind, resource, size);
		}
		bind[set * 3 + 2] = bind.size();
	}
	// WebGPU checks the indices against the bound vertex buffers itself.
	const uint64_t max_vertex = uint64_t(first) + count - 1;
	if (indexed) {
		ERR_FAIL_NULL_V(state.ib, false);
		ERR_FAIL_COND_V(state.ib->gpu_geometry || state.ib->gpu_storage || state.ib->cpu_read_failed, false);
		const uint32_t index_size = state.wide ? 4 : 2;
		const uint64_t size = state.ib->data.size();
		const uint64_t needed = (uint64_t(first) + count) * index_size;
		ERR_FAIL_COND_V(state.index_offset > size || needed > size - state.index_offset ||
				state.index_offset % index_size, false);
		sync(state.ib);
	}
	const uint64_t max_instance = uint64_t(first_instance) + instance_count - 1;
	ERR_FAIL_COND_V(max_vertex > UINT32_MAX || max_instance > UINT32_MAX, false);
	// WASM layout ABI v4. Header, then records of location, binding, stride,
	// frequency, offset, WebGPU format, buffer offset and buffer serial.
	LocalVector<uint32_t> streams;
	streams.push_back(0); // Filled with total word count below.
	streams.push_back(indexed ? state.ib->serial : 0);
	streams.push_back(uint32_t(state.index_offset));
	streams.push_back(state.wide);
	streams.push_back(count);
	streams.push_back(first);
	streams.push_back(uint32_t(base));
	streams.push_back(instance_count);
	streams.push_back(first_instance);
	streams.push_back(route.samples);
	streams.push_back(uint32_t(uintptr_t(color_format)));
	streams.push_back(uint32_t(uintptr_t(&state.blend_constant)));
	streams.push_back(uint32_t(depth32));
	uint32_t matched = 0;
	for (const VertexAttribute &attr : program.attributes) {
		if (attr.location >= 32 || !(program.raster_locations & (1u << attr.location))) {
			continue;
		}
		const VertexRecord record(attr);
		if (!record.format) {
			unsupported(vformat("translated raster vertex format at location %s (%s)", attr.location,
					attr.format < DATA_FORMAT_MAX ? FORMAT_NAMES[attr.format] : "unknown").utf8().get_data());
			return false;
		}
		const uint32_t width = record.width;
		ERR_FAIL_COND_V(!width || attr.binding >= state.vertex_bindings, false);
		const auto &stream = state.vertex[attr.binding];
		ERR_FAIL_NULL_V(stream.buffer, false);
		ERR_FAIL_COND_V(stream.buffer->gpu_storage || stream.buffer->cpu_read_failed, false);
		const uint64_t available = stream.buffer->data.size();
		const bool instanced = attr.frequency == VERTEX_FREQUENCY_INSTANCE;
		const uint64_t last = instanced ? max_instance : indexed ? 0 : max_vertex;
		const uint64_t needed = last * attr.stride + attr.offset + width;
		ERR_FAIL_COND_V(stream.offset > available || needed > available - stream.offset, false);
		uint64_t offset = stream.offset + (record.rebase ? attr.offset : 0);
		uint32_t buffer = stream.buffer->serial;
		if (record.copy || offset % 4) {
			if (stream.buffer->gpu_geometry) {
				unsupported("GPU-owned geometry vertex layout needs repacking");
				return false;
			}
			offset = 0;
			buffer = pack_stream(stream.buffer, stream.offset + attr.offset, attr.stride, record.stride, record.offset, width);
			ERR_FAIL_COND_V(!buffer, false);
		} else if (!stream.buffer->gpu_geometry) {
			sync(stream.buffer);
		}
		streams.push_back(attr.location);
		streams.push_back(attr.binding);
		streams.push_back(record.stride);
		streams.push_back(uint32_t(instanced) | (uint32_t(record.copy || record.rebase) << 1));
		streams.push_back(record.offset);
		streams.push_back(uint32_t(uintptr_t(record.format)));
		streams.push_back(uint32_t(offset));
		streams.push_back(buffer);
		matched |= 1u << attr.location;
	}
	if (matched != program.raster_locations) {
		unsupported("translated raster vertex input is absent from the RD vertex layout");
		return false;
	}
	streams[0] = streams.size();
	return EM_ASM_INT({
		const a = $11 >>> 2;
		const words = HEAPU32.subarray(a, a + HEAPU32[a]);
		return Module["wgMini"]["spatial"]["draw"]($0, $1, $2, $3, $4, $5 ? HEAPF32.subarray($5 / 4, $5 / 4 + 4) : null, $6, $7, $8,
				HEAPU32.subarray($9 / 4, $9 / 4 + $10), words, $12, $13,
				$14, $15 ? HEAP32.subarray($15 / 4, $15 / 4 + 8) : null,
				HEAPF32.subarray(words[11] / 4, words[11] / 4 + 4), UTF8ToString);
	}, program.raster_id, dst, depth, target.width, target.height, clear_color ? &state.clear : nullptr,
			clear_depth ? &state.clear_depth : nullptr, program.depth_compare, program.depth_write,
			bind.ptr(), bind.size(), streams.ptr(), state.raster_push, program.raster_flags,
			depth_only && depth_only->depth_format == DATA_FORMAT_D16_UNORM, (depth_only || program.color_only_raster()) ? rects : nullptr);
}

void MiniDriver::draw(uint32_t count, uint32_t first, int32_t base, bool indexed, uint32_t instance_count, uint32_t first_instance) {
	ERR_FAIL_NULL(state.program);
	ERR_FAIL_NULL(state.target);
	if (state.rejected_scene) {
		return;
	}
	auto &t = *state.target;
	auto &shader = state.program->name;
	uint32_t dst = 0;
	uint32_t src = 0;
	uint32_t depth = 0;
	bool clear_color = false;
	bool clear_depth = false;
	if (!t.swap) {
		ERR_FAIL_NULL(state.pass);
		ERR_FAIL_INDEX(state.subpass, state.pass->routes.size());
		const auto &route = state.pass->routes[state.subpass];
		if (route.color < t.images.size()) {
			dst = t.images[route.color];
			clear_color = !state.drawn && state.pass->load[route.color] != ATTACHMENT_LOAD_OP_LOAD;
		}
		if (route.depth < t.images.size()) {
			depth = t.images[route.depth];
			clear_depth = !state.drawn && state.pass->load[route.depth] != ATTACHMENT_LOAD_OP_LOAD;
		}
		if (route.input < t.images.size()) {
			src = t.images[route.input];
		}
	}
	const Surface *sampled = state.sets[0] ? state.sets[0]->sampled_zero : nullptr;
	if (shader == "ResolveRasterShaderRD:0") {
		// The stock Mobile effect reads the bound MSAA depth and writes the
		// arithmetic mean to an R32F color attachment, not to another depth texture.
		const Rect2i full(Point2i(), Size2i(t.width, t.height));
		const uint32_t samples = state.raster_push[2]; // ResolvePushConstant.samples.
		if (!dst || !sampled || sampled->serial == dst || sampled->desc.texture_type != TEXTURE_TYPE_2D ||
				sampled->desc.width != t.width || sampled->desc.height != t.height ||
				samples != 4 || sampled->desc.samples != TEXTURE_SAMPLES_4 ||
				!state.pass->routes[state.subpass].color_only || state.pass->routes[state.subpass].samples != 1 ||
				state.pass->routes[state.subpass].color_format != DATA_FORMAT_R32_SFLOAT ||
				state.render_area != full || state.viewport != full || !state.scissor.encloses(full) ||
				state.program->primitive != RENDER_PRIMITIVE_TRIANGLES || indexed || count != 3 || first || instance_count != 1 || first_instance) {
			unsupported("raster depth resolve state");
			return;
		}
		if (EM_ASM_INT({ return Module["wgMini"].resolveDepth($0, $1, $2, $3, $4); },
					sampled->serial, dst, t.width, t.height, samples)) {
			state.drawn++;
		}
		return;
	}
	if (state.program->single_source_copy || state.program->cube_octmap) {
		// Reuse the stock indexed copy and its push constants, irrespective
		// of whether the source is one 2D slice or a full sampled cube.
		const bool cube = state.program->cube_octmap;
		const DataFormat target_format = cube ? DATA_FORMAT_A2B10G10R10_UNORM_PACK32 : DATA_FORMAT_R8G8B8A8_UNORM;
		if (t.swap || !dst || depth || !indexed || count != 6 || base || first ||
				instance_count != 1 || first_instance ||
				state.pass->routes[state.subpass].color_format != target_format ||
				state.program->raster_vertex.is_empty() || state.program->raster_fragment.is_empty()) {
			unsupported(cube ? "cube-to-octmap raster copy state" : "single-source RGBA8 raster copy state");
		} else if (draw_spatial(*state.program, dst, depth, clear_color, clear_depth, count, first, base, indexed, instance_count, first_instance)) {
			state.drawn++;
		}
		return;
	}
	// Standalone tonemap is a stock color-only draw with sampled inputs.
	// Reuse the translated raster path rather than approximating its curve.
	if (!t.swap && (state.program->tonemap || state.program->octmap_effect) && !state.program->raster_vertex.is_empty() &&
			!state.program->raster_fragment.is_empty() && !indexed && count == 3 &&
			!first && instance_count == 1 && !first_instance &&
			draw_spatial(*state.program, dst, depth, clear_color, clear_depth, count, first, base, indexed, instance_count, first_instance)) {
		state.drawn++;
		return;
	}
	const bool mobile_tonemap = shader.begins_with("TonemapMobileShaderRD:");
	if (shader.begins_with("BlitShaderRD:") || mobile_tonemap || shader.begins_with("TonemapShaderRD:")) {
		// Input-attachment Mobile passes identify their source in the route.
		// The ordinary tonemap and blit shaders use sampled set 0, binding 0.
		const uint32_t source = mobile_tonemap && src ? src : sampled ? sampled->serial : 0;
		if (!source || (!t.swap && (!dst || source == dst))) {
			unsupported("fullscreen color source or destination");
			return;
		}
		const float scale = mobile_tonemap ? state.luminance * state.exposure : 0.0f;
		EM_ASM({ Module["wgMini"].blit($0, $1, $2, $3, $4); }, source, dst, t.width, t.height, scale);
		return;
	}
	Program &program = *state.program;
	const bool translate_caster = !dst && spatial_depth_enabled && current_depth_only_route() &&
			shader.begins_with("SceneForwardMobileShaderRD:");
	const bool translated_color = dst && !program.raster_vertex.is_empty() && !program.raster_fragment.is_empty();
	if ((depth && (translate_caster || translated_color)) || (program.canvas && spatial_canvas_enabled && translated_color)) {
		if (!spatial_layouts_enabled) {
			return;
		}
		if (program.raster_vertex.is_empty()) {
			unsupported("missing generated Mobile caster vertex stage");
			return;
		}
		if (draw_spatial(program, dst, depth, clear_color, clear_depth, count, first, base, indexed, instance_count, first_instance)) {
			state.drawn++;
		}
		return;
	}
	if (instance_count != 1 || first_instance) {
		unsupported("instanced draw outside the translated Mobile renderer");
		return;
	}
	if (program.translated) {
		const auto &attr = program.position;
		ERR_FAIL_COND(!dst || state.pass->routes[state.subpass].color_format != DATA_FORMAT_R8G8B8A8_UNORM ||
				depth || indexed || !count || !state.sets[0] || !state.sets[0]->uniform || attr.binding >= 32 ||
				attr.format != DATA_FORMAT_R32G32B32_SFLOAT || attr.frequency != VERTEX_FREQUENCY_VERTEX || attr.stride < 12 || attr.stride % 4);
		const auto &stream = state.vertex[attr.binding];
		ERR_FAIL_COND(!stream.buffer || stream.buffer->gpu_geometry || stream.offset >= stream.buffer->data.size());
		const uint64_t offset = stream.offset + attr.offset;
		const uint64_t end = (uint64_t(first) + count - 1) * attr.stride + 12;
		ERR_FAIL_COND(offset >= stream.buffer->data.size() || end > stream.buffer->data.size() - offset);
		const auto &ubo = state.sets[0]->uniform->data;
		EM_ASM({
			Module["wgMini"]["translated"]["draw"]($0, $1, $2, $3, $4 ? HEAPF32.subarray($4 / 4, $4 / 4 + 4) : null, $5, $6, $7, $8, $9, $10, $11);
		}, program.translated, dst, t.width, t.height, clear_color ? &state.clear : nullptr, ubo.ptr(), uint32_t(ubo.size()),
				stream.buffer->data.ptr() + offset, uint32_t(end), attr.stride, count, first);
		state.drawn++;
		return;
	}
	if (!shader.begins_with("SceneForwardMobileShaderRD:") || !depth || program.primitive != RENDER_PRIMITIVE_TRIANGLES ||
			program.position.format != DATA_FORMAT_R32G32B32_SFLOAT || program.position.binding >= 32) {
		unsupported(shader.utf8().get_data());
		return;
	}
	ERR_FAIL_COND(!state.sets[1] || (indexed && !state.ib));
	const auto &pass = *state.sets[1];
	ERR_FAIL_COND(!pass.uniform || !pass.instance);
	const auto &position = state.vertex[program.position.binding];
	ERR_FAIL_NULL(position.buffer);
	ERR_FAIL_COND(position.buffer->gpu_geometry);
	const uint64_t pos_offset = position.offset + program.position.offset;
	ERR_FAIL_COND(pos_offset + 12 > position.buffer->data.size());
	ERR_FAIL_COND(indexed && (state.index_offset + (uint64_t(first) + count) * (state.wide ? 4 : 2) > state.ib->data.size()));
	// 4.7.2 single-precision ABI. Both the caster and the receiver have
	// their own SceneData (projection, inverse projection, inverse view, view)
	// and 224-byte InstanceData records, starting with the object transform.
	const uint64_t instance_offset = uint64_t(state.instance) * 224;
	ERR_FAIL_COND(pass.uniform->data.size() < 224 || pass.instance->data.size() < instance_offset + 112);
	float data[48] = {};
	memcpy(data, pass.uniform->data.ptr(), 64);
	memcpy(data + 16, pass.uniform->data.ptr() + 176, 48);
	memcpy(data + 28, pass.instance->data.ptr() + instance_offset, 48);
	if (!dst) {
		const Route *route = current_depth_only_route();
		if (!route || !program.mini_depth_raster) {
			unsupported("depth-only Mobile draw state");
			return;
		}
		int32_t rects[8];
		if (!draw_rects(rects)) {
			return;
		}
		// Reuse the tail of the caster-only Scene constants for the stock
		// orthographic shadow pancake flag (RenderSceneDataRD::UBO, 4.7.2).
		constexpr uint32_t flags_offset = 2700;
		ERR_FAIL_COND(pass.uniform->data.size() < flags_offset + 4);
		uint32_t scene_flags;
		memcpy(&scene_flags, pass.uniform->data.ptr() + flags_offset, 4);
		data[43] = (scene_flags & (1u << 6)) ? 1.0f : 0.0f;
		const uint32_t target[] = { depth, t.width, t.height, route->depth_format == DATA_FORMAT_D16_UNORM };
		EM_ASM({
			Module["wgMini"].cast(...HEAPU32.subarray($0 / 4, $0 / 4 + 4), $1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11,
					$12, HEAP32.subarray($13 / 4, $13 / 4 + 8), $14);
		}, target, program.depth_compare, program.depth_write, data, position.buffer->data.ptr() + pos_offset,
				uint32_t(position.buffer->data.size() - pos_offset), program.position.stride,
				indexed ? state.ib->data.ptr() + state.index_offset : nullptr, indexed ? uint32_t(state.ib->data.size() - state.index_offset) : 0,
				state.wide, count, first, base, rects, program.raster_flags);
		state.drawn++;
		return;
	}
	if (program.uv.format != DATA_FORMAT_R32G32_SFLOAT || program.uv.binding >= 32 ||
			program.sampler_binding < sampler_first || program.sampler_binding >= sampler_first + sampler_count) {
		unsupported("material UV or sampler");
		return;
	}
	ERR_FAIL_NULL(state.sets[3]);
	const auto &material = *state.sets[3];
	const uint32_t sampler = pass.samplers[program.sampler_binding - sampler_first];
	ERR_FAIL_COND(!material.uniform || !material.image || !sampler || material.uniform->data.size() != 128);
	memcpy(data + 40, material.uniform->data.ptr(), 16);
	data[43] = state.luminance > 0.0f ? state.luminance : program.luminance;
	memcpy(data + 44, material.uniform->data.ptr() + 64, 8); // uv1_scale.xy
	memcpy(data + 46, material.uniform->data.ptr() + 80, 8); // uv1_offset.xy

	const auto &uv = state.vertex[program.uv.binding];
	ERR_FAIL_NULL(uv.buffer);
	const uint64_t uv_offset = uv.offset + program.uv.offset;
	ERR_FAIL_COND(uv_offset + 8 > uv.buffer->data.size());

	// This lowering covers a Lambert material with one directional light.
	// Inspect the actual fragment module, not just the scene light count:
	// depth comparisons are absent in the stock unshaded variant.
	const uint8_t *light = nullptr;
	const uint8_t *normals = nullptr;
	uint32_t normal_bytes = 0;
	uint32_t atlas = 0;
	uint32_t compare_sampler = 0;
	if (program.samples_depth) {
		constexpr uint32_t light_count_offset = 2672; // RenderSceneDataRD::UBO, two render views.
		ERR_FAIL_COND(pass.uniform->data.size() < light_count_offset + 4);
		uint32_t light_count = 0;
		memcpy(&light_count, pass.uniform->data.ptr() + light_count_offset, 4);
		ERR_FAIL_COND(light_count != 1 || !state.sets[0] || !state.sets[0]->directional);
		const auto &lights = state.sets[0]->directional->data;
		ERR_FAIL_COND(lights.size() < 240); // DirectionalLightData through shadow_matrices[0].
		light = lights.ptr();
		float opacity = 0.0f;
		memcpy(&opacity, light + 52, 4);
		if (opacity > 0.001f) {
			float splits[4];
			memcpy(splits, light + 160, sizeof(splits));
			ERR_FAIL_COND_MSG(splits[0] != splits[3], "Only one orthogonal shadow split is supported.");
			ERR_FAIL_COND(!pass.shadow || !state.sets[0]->shadow_sampler);
			atlas = pass.shadow->serial;
			compare_sampler = state.sets[0]->shadow_sampler;
		}
		ERR_FAIL_COND(program.normal.format != DATA_FORMAT_R16G16B16A16_UNORM || program.normal.binding >= 32);
		const auto &stream = state.vertex[program.normal.binding];
		const uint64_t offset = stream.offset + program.normal.offset;
		ERR_FAIL_COND(!stream.buffer || offset + 4 > stream.buffer->data.size());
		normals = stream.buffer->data.ptr() + offset;
		normal_bytes = uint32_t(stream.buffer->data.size() - offset);
	}
	// Emscripten 4.0.11 limits individual EM_ASM calls to 16 parameters.
	const uint32_t streams[] = {
		uint32_t(uintptr_t(position.buffer->data.ptr() + pos_offset)), uint32_t(position.buffer->data.size() - pos_offset), program.position.stride,
		uint32_t(uintptr_t(uv.buffer->data.ptr() + uv_offset)), uint32_t(uv.buffer->data.size() - uv_offset), program.uv.stride,
		indexed ? uint32_t(uintptr_t(state.ib->data.ptr() + state.index_offset)) : 0, indexed ? uint32_t(state.ib->data.size() - state.index_offset) : 0,
		state.wide, count, first,
		uint32_t(uintptr_t(light)), uint32_t(uintptr_t(normals)), normal_bytes, program.normal.stride, atlas, compare_sampler,
	};
	EM_ASM({
		Module["wgMini"].mesh($0, $1, $2, $3, $4, $5, $6, $7, $8, $9, $10, ...HEAPU32.subarray($11 / 4, $11 / 4 + 17), $12);
	}, dst, t.width, t.height, depth, clear_color ? &state.clear : nullptr, clear_depth ? &state.clear_depth : nullptr,
			program.depth_compare, program.depth_write, data, material.image->serial, sampler, streams, base);
	state.drawn++;
}
