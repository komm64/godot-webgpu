// Mock of the backend and of the driver parts that the checked methods call. check.py
// replaces the two markers with code from the source tree before compiling.
#include <webgpu/webgpu.h>

#include "drivers/webgpu/webgpu_texture_compression.h"

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

// Engine.

static int errors = 0;
#define ERR_FAIL_COND_V_MSG(m_cond, m_ret, m_msg) \
	if (m_cond) {                                 \
		(void)(m_msg);                            \
		errors++;                                 \
		return m_ret;                             \
	} else                                        \
		((void)0)
#define ERR_FAIL_COND_MSG(m_cond, m_msg) ERR_FAIL_COND_V_MSG(m_cond, , m_msg)
#define ERR_FAIL_COND_V(m_cond, m_ret) ERR_FAIL_COND_V_MSG(m_cond, m_ret, "")
#define ERR_FAIL_COND(m_cond) ERR_FAIL_COND_V_MSG(m_cond, , "")
#define ERR_FAIL_NULL_V_MSG(m_ptr, m_ret, m_msg) ERR_FAIL_COND_V_MSG(!(m_ptr), m_ret, m_msg)
#define ERR_FAIL_NULL_MSG(m_ptr, m_msg) ERR_FAIL_COND_V_MSG(!(m_ptr), , m_msg)
#define ERR_FAIL_V_MSG(m_ret, m_msg) ERR_FAIL_COND_V_MSG(true, m_ret, m_msg)
#define ERR_FAIL_MSG(m_msg) ERR_FAIL_COND_V_MSG(true, , m_msg)
#define memnew(m_class) (new m_class)
#define memdelete(m_ptr) delete m_ptr

template <typename... Args>
static const char *vformat(const char *p_text, Args...) {
	return p_text;
}

template <typename T, typename U>
static constexpr auto MAX(T p_a, U p_b) {
	return p_a > p_b ? p_a : p_b;
}

template <typename T>
struct LocalVector : std::vector<T> {
	using std::vector<T>::vector;
	bool is_empty() const { return this->empty(); }
	const T *ptr() const { return this->data(); }
};
template <typename T>
using Vector = LocalVector<T>;
template <typename T>
using VectorView = LocalVector<T>;

template <typename T>
struct BitField {
	int64_t value = 0;
	BitField() {}
	BitField(int64_t p_value) :
			value(p_value) {}
	bool has_flag(T p_flag) const { return value & int64_t(p_flag); }
	void set_flag(T p_flag) { value |= int64_t(p_flag); }
	void clear_flag(T p_flag) { value &= ~int64_t(p_flag); }
};

struct Thread {
	static bool is_main_thread() { return true; }
};

struct RenderingDeviceDriver {
// RD_ENUMS

	struct TextureFormat {
		DataFormat format = DATA_FORMAT_R8_UNORM;
		uint32_t width = 1;
		uint32_t height = 1;
		uint32_t depth = 1;
		uint32_t array_layers = 1;
		uint32_t mipmaps = 1;
		TextureType texture_type = TEXTURE_TYPE_2D;
		TextureSamples samples = TEXTURE_SAMPLES_1;
		uint32_t usage_bits = 0;
		Vector<DataFormat> shareable_formats;
	};
	struct TextureView {
		DataFormat format = DATA_FORMAT_MAX;
	};
	struct ID {
		uint64_t id = 0;
		ID() {}
		explicit ID(const void *p_ptr) :
				id(uint64_t(uintptr_t(p_ptr))) {}
		explicit operator bool() const { return id != 0; }
	};
	using TextureID = ID;
	using BufferID = ID;
	using CommandBufferID = ID;
	enum TextureLayout {
		TEXTURE_LAYOUT_UNDEFINED,
	};
	struct TextureCopyRegion {};
	struct BufferTextureCopyRegion {};

	static void get_compressed_image_format_block_dimensions(DataFormat, uint32_t &r_w, uint32_t &r_h) { r_w = r_h = 1; }
	static uint32_t get_image_format_pixel_size(DataFormat) { return 4; } // True of D24S8 and R32.
};
using RDD = RenderingDeviceDriver;

static const char *FORMAT_NAMES[RDD::DATA_FORMAT_MAX] = {};

static uint32_t webgpu_sample_count(RDD::TextureSamples p_samples) {
	return p_samples == RDD::TEXTURE_SAMPLES_1 ? 1 : 4;
}

// WebGPU.

typedef uint64_t WGPUTextureUsage;
static const WGPUTextureUsage WGPUTextureUsage_None = 0;
static const WGPUTextureUsage WGPUTextureUsage_CopySrc = 1;
static const WGPUTextureUsage WGPUTextureUsage_CopyDst = 2;
static const WGPUTextureUsage WGPUTextureUsage_TextureBinding = 4;
static const WGPUTextureUsage WGPUTextureUsage_StorageBinding = 8;
static const WGPUTextureUsage WGPUTextureUsage_RenderAttachment = 16;
static const WGPUTextureUsage COPY_USAGES = WGPUTextureUsage_CopySrc | WGPUTextureUsage_CopyDst;

struct WGPUExtent3D {
	uint32_t width = 1;
	uint32_t height = 1;
	uint32_t depthOrArrayLayers = 1;
};
struct WGPUTextureDescriptor {
	WGPUTextureUsage usage = 0;
	WGPUTextureDimension dimension = WGPUTextureDimension_2D;
	WGPUExtent3D size;
	WGPUTextureFormat format = WGPUTextureFormat_Undefined;
	uint32_t mipLevelCount = 1;
	uint32_t sampleCount = 1;
	size_t viewFormatCount = 0;
	const WGPUTextureFormat *viewFormats = nullptr;
};
struct WGPUTextureViewDescriptor {
	WGPUTextureFormat format = WGPUTextureFormat_Undefined;
	WGPUTextureViewDimension dimension = WGPUTextureViewDimension_Undefined;
	uint32_t baseMipLevel = 0;
	uint32_t mipLevelCount = 1;
	uint32_t baseArrayLayer = 0;
	uint32_t arrayLayerCount = 1;
	WGPUTextureAspect aspect = WGPUTextureAspect_All;
};
#define WGPU_TEXTURE_DESCRIPTOR_INIT \
	{}
#define WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT \
	{}

typedef WGPUTextureDescriptor *WGPUTexture;
typedef void *WGPUTextureView;
typedef void *WGPUDevice;

static int object;
static WGPUTextureDescriptor gpu_texture; // The last one made.
static int textures_created = 0;
static int textures_released = 0;
static WGPUTextureDescriptor browser_texture;

static WGPUTexture wgpuDeviceCreateTexture(WGPUDevice, const WGPUTextureDescriptor *p_desc) {
	gpu_texture = *p_desc;
	textures_created++;
	return &gpu_texture;
}
static WGPUTextureView wgpuTextureCreateView(WGPUTexture, const WGPUTextureViewDescriptor *) { return &object; }
static void wgpuTextureDestroy(WGPUTexture) {}
static void wgpuTextureRelease(WGPUTexture) { textures_released++; }
static WGPUTextureFormat wgpuTextureGetFormat(WGPUTexture p_tex) { return p_tex->format; }
static WGPUTextureDimension wgpuTextureGetDimension(WGPUTexture p_tex) { return p_tex->dimension; }
static WGPUTextureUsage wgpuTextureGetUsage(WGPUTexture p_tex) { return p_tex->usage; }
static uint32_t wgpuTextureGetWidth(WGPUTexture p_tex) { return p_tex->size.width; }
static uint32_t wgpuTextureGetHeight(WGPUTexture p_tex) { return p_tex->size.height; }
static uint32_t wgpuTextureGetDepthOrArrayLayers(WGPUTexture p_tex) { return p_tex->size.depthOrArrayLayers; }
static uint32_t wgpuTextureGetMipLevelCount(WGPUTexture p_tex) { return p_tex->mipLevelCount; }
static uint32_t wgpuTextureGetSampleCount(WGPUTexture p_tex) { return p_tex->sampleCount; }

// The lookup in the page's Map. Its JavaScript is dropped.
#define EM_ASM_PTR(...) (&browser_texture)

// Driver.

static uint32_t _storage_texel_size(WGPUTextureFormat) { return 0; }
static void _view_usage_for_format(WGPUTextureViewDescriptor &, WGPUTexture, WGPUTextureFormat) {}

struct WebGPUCommandList {
	enum class CmdType {
		NONE,
		COPY_TEXTURE,
		RESOLVE_TEXTURE,
		COPY_BUFFER_TO_TEXTURE,
		COPY_TEXTURE_TO_BUFFER,
	};
	struct Cmd {
		CmdType type = CmdType::NONE;
		struct {
			RDD::TextureID src_texture, dst_texture;
		} copy_texture;
		struct {
			RDD::TextureID src_texture, dst_texture;
			uint32_t src_layer, src_mipmap, dst_layer, dst_mipmap;
		} resolve_texture;
		struct {
			RDD::BufferID buffer;
			RDD::TextureID texture;
		} copy_buffer_texture;
		uint32_t data_offset = 0;
		uint32_t data_count = 0;
	};
	LocalVector<Cmd> cmds;
	template <typename T>
	uint32_t push_array(const T *, uint32_t) { return 0; }
};

struct RenderingDeviceDriverWebGPU : RenderingDeviceDriver {
	struct Texture {
		WGPUTexture tex = nullptr;
		WGPUTextureView view = nullptr;
		Texture *owner = nullptr;
		TextureFormat format;
		WGPUTextureFormat wgpu_format = WGPUTextureFormat_Undefined;
		DataFormat view_format = DATA_FORMAT_MAX;
		WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_Undefined;
		uint32_t base_mip = 0;
		uint32_t mip_count = 1;
		uint32_t base_layer = 0;
		uint32_t layer_count = 1;
		WGPUTextureUsage usage = WGPUTextureUsage_None;
		bool is_external = false;
		LocalVector<WGPUTextureFormat> view_formats;
		uint64_t alloc_size = 0;

		WGPUTextureView create_sampled_view(WGPUTexture, const WGPUTextureViewDescriptor &) const { return &object; }
	};
	struct UnpackedFormat {
		uint32_t bits[4];
	};
	struct DeviceScope {
		explicit DeviceScope(RenderingDeviceDriverWebGPU *) {}
	};
	struct Features {
		bool depth32float_stencil8 = false;
		bool texture_compression_bc = false;
		bool texture_compression_bc_sliced_3d = false;
		bool texture_compression_etc2 = false;
		bool texture_compression_astc = false;
		bool texture_compression_astc_sliced_3d = false;
		bool formats_tier1 = false;
		bool rg11b10ufloat_renderable = false;
	} features;
	WGPUDevice device = &object;
	uint64_t total_memory_used = 0;

	template <typename F>
	void _on_device(F &&p_op) { p_op(); }
	static const UnpackedFormat *_get_unpacked_format(DataFormat) { return nullptr; }
	static WGPUTextureAspect _default_aspect_for_format(DataFormat) { return WGPUTextureAspect_All; }
	bool _storage_access_native(WGPUTextureFormat, WGPUStorageTextureAccess) const { return false; }
	uint64_t _compute_texture_size(const TextureFormat &) const { return 0; }
	void _set_view_swizzle(Texture *, const TextureView &) const {}

	WGPUTextureFormat _format_to_wgpu(DataFormat p_format) const;
	static bool _wgpu_format_has_depth(WGPUTextureFormat p_format);
	static bool _wgpu_format_has_stencil(WGPUTextureFormat p_format);
	static bool _are_formats_view_compatible(WGPUTextureFormat p_a, WGPUTextureFormat p_b);
	TextureID texture_create(const TextureFormat &p_format, const TextureView &p_view);
	TextureID texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps);
	BitField<TextureUsageBits> texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable);
	bool texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation);
	void command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions);
	void command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap);
	void command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions);
	void command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions);
};

// DRIVER_METHODS

// Checks.

using Driver = RenderingDeviceDriverWebGPU;
static const RDD::DataFormat D24S8 = RDD::DATA_FORMAT_D24_UNORM_S8_UINT;
static const RDD::DataFormat D32S8 = RDD::DATA_FORMAT_D32_SFLOAT_S8_UINT;
static const uint32_t ATTACHMENT = RDD::TEXTURE_USAGE_SAMPLING_BIT | RDD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
static const RDD::TextureUsageBits TRANSFERS[] = {
	RDD::TEXTURE_USAGE_CPU_READ_BIT,
	RDD::TEXTURE_USAGE_CAN_UPDATE_BIT,
	RDD::TEXTURE_USAGE_CAN_COPY_FROM_BIT,
	RDD::TEXTURE_USAGE_CAN_COPY_TO_BIT,
};

static int failures = 0;
static void check(bool p_ok, const char *p_what) {
	printf("%s: %s\n", p_ok ? "ok" : "FAIL", p_what);
	failures += !p_ok;
}

static bool create(Driver &p_driver, RDD::DataFormat p_format, uint32_t p_usage) {
	RDD::TextureFormat format;
	format.format = p_format;
	format.usage_bits = p_usage;
	return bool(p_driver.texture_create(format, RDD::TextureView()));
}

static bool import(Driver &p_driver, RDD::DataFormat p_format, WGPUTextureFormat p_browser_format, WGPUTextureUsage p_usage) {
	browser_texture = WGPUTextureDescriptor();
	browser_texture.format = p_browser_format;
	browser_texture.usage = p_usage | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment;
	return bool(p_driver.texture_create_from_extension(1, RDD::TEXTURE_TYPE_2D, p_format, 1, true, 1));
}

// How many of the six commands that move texels record anything for this texture format.
static size_t recorded_transfers(Driver &p_driver, WGPUTextureFormat p_format) {
	Driver::Texture texture;
	texture.wgpu_format = p_format;
	Driver::Texture other;
	other.wgpu_format = WGPUTextureFormat_R32Float;
	WebGPUCommandList list;
	const RDD::ID cmd(&list);
	const RDD::ID buffer(&object);
	const RDD::ID tex(&texture);
	const RDD::ID color(&other);
	const RDD::TextureLayout layout = RDD::TEXTURE_LAYOUT_UNDEFINED;
	const VectorView<RDD::TextureCopyRegion> regions(1);
	const VectorView<RDD::BufferTextureCopyRegion> buffer_regions(1);
	p_driver.command_copy_texture(cmd, tex, layout, color, layout, regions);
	p_driver.command_copy_texture(cmd, color, layout, tex, layout, regions);
	p_driver.command_resolve_texture(cmd, tex, layout, 0, 0, color, layout, 0, 0);
	p_driver.command_resolve_texture(cmd, color, layout, 0, 0, tex, layout, 0, 0);
	p_driver.command_copy_buffer_to_texture(cmd, buffer, tex, layout, buffer_regions);
	p_driver.command_copy_texture_to_buffer(cmd, tex, layout, buffer, buffer_regions);
	return list.cmds.size();
}

static bool raw_reinterpretation(Driver &p_driver, RDD::DataFormat p_owner, WGPUTextureFormat p_owner_wgpu, RDD::DataFormat p_target) {
	Driver::Texture owner;
	owner.format.format = p_owner;
	owner.wgpu_format = p_owner_wgpu;
	bool raw = false;
	return p_driver.texture_can_make_shared_with_format(RDD::ID(&owner), p_target, raw) || raw;
}

int main() {
	printf("-- With depth32float-stencil8 (passes before and after the change)\n");
	{
		Driver driver;
		driver.features.depth32float_stencil8 = true;
		check(driver._format_to_wgpu(D24S8) == WGPUTextureFormat_Undefined, "D24S8 has no format");
		check(driver.texture_get_usages_supported_by_format(D24S8, false).value == 0, "D24S8 has no usages");
		check(!create(driver, D24S8, ATTACHMENT) && textures_created == 0, "D24S8 cannot be created");
		check(!import(driver, D24S8, WGPUTextureFormat_Depth24PlusStencil8, 0), "D24S8 cannot be imported");
		check(driver._format_to_wgpu(D32S8) == WGPUTextureFormat_Depth32FloatStencil8, "D32S8 has its own format");
		const int64_t copies = RDD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RDD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
		check((driver.texture_get_usages_supported_by_format(D32S8, false).value & (ATTACHMENT | copies)) == (ATTACHMENT | copies), "D32S8 offers attachments, sampling and copies");
		check(create(driver, D32S8, uint32_t(ATTACHMENT | copies)) && (gpu_texture.usage & COPY_USAGES) == COPY_USAGES, "D32S8 is created with copy usages");
		check(import(driver, D32S8, WGPUTextureFormat_Depth32FloatStencil8, COPY_USAGES), "D32S8 is imported with copy usages");
		check(recorded_transfers(driver, WGPUTextureFormat_Depth32FloatStencil8) == 6, "D32S8 transfers are recorded");
		check(raw_reinterpretation(driver, RDD::DATA_FORMAT_R32_UINT, WGPUTextureFormat_R32Uint, RDD::DATA_FORMAT_R32_SFLOAT), "R32 formats are reinterpreted through a buffer");
	}

	printf("-- Without depth32float-stencil8 (needs the change)\n");
	{
		Driver driver;
		check(driver._format_to_wgpu(D32S8) == WGPUTextureFormat_Undefined, "D32S8 has no format");
		check(driver._format_to_wgpu(D24S8) == WGPUTextureFormat_Depth24PlusStencil8, "D24S8 is depth24plus-stencil8");
		check(driver.texture_get_usages_supported_by_format(D24S8, false).value == ATTACHMENT, "D24S8 offers sampling and depth-stencil attachments only");
		check(driver.texture_get_usages_supported_by_format(D24S8, true).value == 0, "D24S8 is not CPU readable");

		textures_created = 0;
		check(create(driver, D24S8, ATTACHMENT) && textures_created == 1 && gpu_texture.format == WGPUTextureFormat_Depth24PlusStencil8 &&
						gpu_texture.usage == (WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment),
				"D24S8 is created without copy usages");
		textures_created = 0;
		errors = 0;
		bool refused = true;
		for (RDD::TextureUsageBits transfer : TRANSFERS) {
			refused = !create(driver, D24S8, ATTACHMENT | transfer) && refused;
		}
		check(refused && textures_created == 0 && errors == 4, "D24S8 is not created for transfers");

		check(import(driver, D24S8, WGPUTextureFormat_Depth24PlusStencil8, 0), "D24S8 is imported without copy usages");
		textures_released = 0;
		refused = !import(driver, D24S8, WGPUTextureFormat_Depth24PlusStencil8, WGPUTextureUsage_CopySrc);
		refused = !import(driver, D24S8, WGPUTextureFormat_Depth24PlusStencil8, WGPUTextureUsage_CopyDst) && refused;
		check(refused && textures_released == 2, "D24S8 is not imported with copy usages");

		check(recorded_transfers(driver, WGPUTextureFormat_Depth24PlusStencil8) == 0, "D24S8 transfers are not recorded");
		check(!raw_reinterpretation(driver, D24S8, WGPUTextureFormat_Depth24PlusStencil8, RDD::DATA_FORMAT_R32_SFLOAT) &&
						!raw_reinterpretation(driver, RDD::DATA_FORMAT_R32_SFLOAT, WGPUTextureFormat_R32Float, D24S8),
				"D24S8 is not reinterpreted through a buffer");
	}

	printf("%d failed\n", failures);
	return failures ? 1 : 0;
}
