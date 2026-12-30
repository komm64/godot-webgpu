// Mock only the backend and the other driver paths. The selected functions are
// pasted verbatim by test_deferred_sampler.py before compiling.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

static uint32_t errors = 0;
#define ERR_PRINT_ONCE(m) \
	if (true) { \
		static bool shown = false; \
		if (!shown) { \
			shown = true; \
			errors++; \
		} \
	} else \
		((void)0)
#define ERR_FAIL_COND_V(c, r) \
	if (c) { \
		errors++; \
		return r; \
	} else \
		((void)0)
#define ERR_FAIL_NULL_V(p, r) ERR_FAIL_COND_V(!(p), r)
#define ERR_FAIL_NULL_V_MSG(p, r, m) ERR_FAIL_COND_V(!(p), r)
#define ERR_FAIL_V(r) ERR_FAIL_COND_V(true, r)
#define MAX(a, b) ((a) > (b) ? (a) : (b))

template <typename T>
struct LocalVector : std::vector<T> {
	using std::vector<T>::vector;
	const T *ptr() const { return this->data(); }
	bool is_empty() const { return this->empty(); }
};
template <typename T>
using Vector = LocalVector<T>;

struct FakeObject {};
using WGPUBuffer = FakeObject *;
using WGPUSampler = FakeObject *;
using WGPUTexture = FakeObject *;
using WGPUTextureView = FakeObject *;
using WGPUBindGroup = FakeObject *;
using WGPUBindGroupLayout = FakeObject *;
enum WGPUTextureViewDimension { WGPUTextureViewDimension_2D, WGPUTextureViewDimension_2DArray };
enum WGPUTextureAspect { WGPUTextureAspect_All, WGPUTextureAspect_DepthOnly };
enum WGPUTextureFormat { WGPUTextureFormat_RGBA8Unorm };
struct WGPUTextureViewDescriptor {
	WGPUTextureViewDimension dimension;
	WGPUTextureAspect aspect;
	uint32_t baseMipLevel, mipLevelCount, baseArrayLayer, arrayLayerCount;
};
struct WGPUBindGroupEntry {
	uint32_t binding;
	WGPUBuffer buffer;
	uint64_t offset, size;
	WGPUSampler sampler;
	WGPUTextureView textureView;
};
struct WGPUBindGroupDescriptor {
	WGPUBindGroupLayout layout;
	size_t entryCount;
	const WGPUBindGroupEntry *entries;
};
#define WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT {}
#define WGPU_BIND_GROUP_ENTRY_INIT {}
#define WGPU_BIND_GROUP_DESCRIPTOR_INIT {}

static FakeObject objects[64];
static uint32_t groups_created = 0;
static uint32_t invalid_groups = 0;
static std::vector<WGPUBindGroupEntry> last_entries;
static WGPUBindGroup wgpuDeviceCreateBindGroup(void *, const WGPUBindGroupDescriptor *p_desc) {
	last_entries.assign(p_desc->entries, p_desc->entries + p_desc->entryCount);
	for (const WGPUBindGroupEntry &e : last_entries) {
		invalid_groups += !e.buffer && !e.sampler && !e.textureView;
	}
	return &objects[32 + groups_created++];
}
static WGPUTextureView wgpuTextureCreateView(WGPUTexture, const WGPUTextureViewDescriptor *) { return nullptr; }
static void wgpuBindGroupLayoutAddRef(WGPUBindGroupLayout) {}
static void wgpuBindGroupLayoutRelease(WGPUBindGroupLayout) {}
static bool _wgpu_format_has_depth(WGPUTextureFormat) { return false; }
static bool _wgpu_format_has_stencil(WGPUTextureFormat) { return false; }

struct RenderingShaderContainerWebGPU {
	struct UniformData {
		bool layout_writable = false;
	};
};

enum UniformType {
	UNIFORM_TYPE_SAMPLER,
	UNIFORM_TYPE_SAMPLER_WITH_TEXTURE,
	UNIFORM_TYPE_TEXTURE,
	UNIFORM_TYPE_IMAGE,
	UNIFORM_TYPE_INPUT_ATTACHMENT,
	UNIFORM_TYPE_UNIFORM_BUFFER,
	UNIFORM_TYPE_STORAGE_BUFFER,
	UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC,
	UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC,
};

struct RetiredResource {
	enum Kind { KIND_BIND_GROUP };
};

struct RenderingDeviceDriverWebGPU {
	struct Buffer {
		WGPUBuffer gpu = nullptr;
		uint64_t alloc_size = 0, slice_stride = 0;
		uint32_t slice = 0, slice_count = 1;
	};
	struct SampledCopy {
		WGPUTexture tex = nullptr;
		WGPUTextureView view = nullptr, flat_view = nullptr;
	};
	struct Texture {
		SampledCopy *sampled_copy = nullptr, *filterable_copy = nullptr;
		WGPUTexture tex = nullptr;
		WGPUTextureView view = nullptr, depth_view = nullptr, flat_view = nullptr;
		Texture *owner = nullptr;
		WGPUTextureFormat wgpu_format = WGPUTextureFormat_RGBA8Unorm;
		WGPUTextureViewDimension view_dim = WGPUTextureViewDimension_2D;
		uint32_t base_mip = 0, mip_count = 1, base_layer = 0, layer_count = 1;
		WGPUTextureView create_sampled_view(WGPUTexture, const WGPUTextureViewDescriptor &) const { return nullptr; }
	};
	struct Sampler {
		WGPUSampler sampler = nullptr;
	};
	struct BufferImage {
		WGPUBuffer buffer = nullptr;
		uint64_t size = 0;
	};
	struct Shader {
		struct {
			LocalVector<Vector<RenderingShaderContainerWebGPU::UniformData>> uniform_sets;
		} manifest;
		LocalVector<WGPUBindGroupLayout> bind_group_layouts;
		LocalVector<LocalVector<uint64_t>> omitted_bindings, flat_texture_bindings, buffer_image_bindings;
		bool has_dynamic_offset(uint32_t, uint32_t) const { return false; }
	};
	struct UniformSet {
		struct Binding {
			UniformType type = UNIFORM_TYPE_SAMPLER;
			uint32_t wgpu_binding = 0;
			uint32_t depth_alias_binding = UINT32_MAX;
			Buffer *buffer = nullptr, *stand_in = nullptr;
			uint32_t texture_offset = 0, texture_count = 0, sampler_offset = 0, sampler_count = 0;
		};
		struct CachedBindGroup {
			WGPUBindGroup bind_group = nullptr;
			WGPUBindGroupLayout layout = nullptr;
			uint32_t frame_slice = 0;
			LocalVector<uint64_t> resource_key;
			uint64_t last_use_generation = 0, lru_stamp = 0;
		};
		struct CopiedBinding {
			uint32_t binding = 0;
			Texture *texture = nullptr;
		};
		Shader *shader = nullptr;
		LocalVector<Binding> bindings;
		LocalVector<CopiedBinding> copied_bindings;
		LocalVector<Texture *> textures;
		LocalVector<Sampler *> samplers;
		LocalVector<CachedBindGroup> cached_groups;
		uint64_t cache_lru_counter = 0, resources_marked_batch = 0;
	};
	struct PushBindingInfo {
		bool enabled = false;
		uint32_t binding = 0;
		WGPUBuffer buffer = nullptr;
		uint64_t ring_id = 0;
		uint32_t offset = 0, size = 0;
		bool dynamic_offset = true;
	};

	void *device = &objects[0];
	LocalVector<uint64_t> resource_key_scratch;
	uint32_t frame_count = 2, current_frame_slot = 0;
	uint64_t replay_batch = 1, submitted_generation = 0;

	WGPUBindGroup _uniform_set_get_bind_group(UniformSet *p_set, const Shader *p_shader, uint32_t p_group, const LocalVector<uint32_t> &p_dynamic_slices, const PushBindingInfo *p_push = nullptr, bool *r_retire_after_submit = nullptr);

	bool _binding_uses_sampled_copy(const Shader *, uint32_t, uint32_t, const Texture *) const { return false; }
	bool _binding_uses_filterable_float_copy(const Shader *, uint32_t, uint32_t, const Texture *) const { return false; }
	WGPUTextureView _sampled_placeholder_view(WGPUTextureViewDimension) { return nullptr; }
	WGPUTextureView _create_layer_view(Texture *, uint32_t, uint32_t, bool) { return nullptr; }
	BufferImage *_buffer_image_get(Texture *) { return nullptr; }
	void _record_texture_used_in_batch(Texture *) {}
	void _retire_resource(RetiredResource::Kind, void *, uint64_t) {}
	template <typename T>
	void _mark_used(T *) {}
};

// DRIVER_METHODS

#define CHECK(c) \
	if (!(c)) { \
		std::cerr << "line " << __LINE__ << ": " #c "\n"; \
		return 1; \
	} else \
		((void)0)

int main(int argc, char **argv) {
	if (argc != 3) {
		return 2;
	}
	using Driver = RenderingDeviceDriverWebGPU;
	const bool combined = std::string(argv[1]) == "combined";
	const std::string test = argv[2];

	Driver driver;
	Driver::Sampler valid{ &objects[1] };
	Driver::Sampler failed; // What sampler_create() leaves behind on another thread.
	Driver::Texture texture;
	texture.view = &objects[2];

	// An array of two samplers. Textures of combined pairs come first.
	const uint32_t first_slot = combined ? 2 : 0;
	auto make_set = [&](Driver::Sampler *p_first, Driver::Sampler *p_second) {
		Driver::UniformSet set;
		Driver::UniformSet::Binding b;
		b.type = combined ? UNIFORM_TYPE_SAMPLER_WITH_TEXTURE : UNIFORM_TYPE_SAMPLER;
		b.sampler_count = 2;
		set.samplers = { p_first, p_second };
		if (combined) {
			b.texture_count = 2;
			set.textures = { &texture, &texture };
		}
		set.bindings.push_back(b);
		return set;
	};
	auto make_shader = [&](uint64_t p_omitted) {
		Driver::Shader shader;
		shader.manifest.uniform_sets.resize(1);
		shader.bind_group_layouts = { &objects[3] };
		shader.omitted_bindings.resize(1);
		shader.omitted_bindings[0].push_back(p_omitted);
		shader.flat_texture_bindings.resize(1);
		shader.buffer_image_bindings.resize(1);
		return shader;
	};
	auto get = [&](Driver::UniformSet &p_set, const Driver::Shader &p_shader) {
		return driver._uniform_set_get_bind_group(&p_set, &p_shader, 0, {});
	};
	const Driver::Shader uses_both = make_shader(0);
	const Driver::Shader omits_second = make_shader(1ULL << (first_slot + 1));

	if (test == "active") {
		for (int slot = 0; slot < 2; slot++) {
			Driver::UniformSet set = make_set(slot == 0 ? &failed : &valid, slot == 1 ? &failed : &valid);
			CHECK(!get(set, uses_both));
			CHECK(set.cached_groups.is_empty());
		}
		CHECK(groups_created == 0 && errors > 0);
	} else if (test == "error_once") {
		Driver::UniformSet set = make_set(&failed, &valid);
		for (int frame = 0; frame < 10; frame++) {
			CHECK(!get(set, uses_both));
		}
		CHECK(errors == 1);
	} else if (test == "omitted") {
		Driver::UniformSet set = make_set(&valid, &failed);
		WGPUBindGroup group = get(set, omits_second);
		CHECK(group && invalid_groups == 0 && errors == 0);
		CHECK(last_entries.size() == first_slot + 1 && last_entries.back().binding == first_slot);
		CHECK(get(set, omits_second) == group && groups_created == 1); // Cached.
	} else if (test == "shared_layout") {
		// The cached group of a shader that omits the slot must not serve one that uses it.
		Driver::UniformSet set = make_set(&valid, &failed);
		WGPUBindGroup group = get(set, omits_second);
		CHECK(group);
		CHECK(!get(set, uses_both));
		CHECK(set.cached_groups.size() == 1 && get(set, omits_second) == group);
		CHECK(groups_created == 1 && invalid_groups == 0);
	} else if (test == "valid_after_failure") {
		Driver::UniformSet bad = make_set(&failed, &failed);
		CHECK(!get(bad, uses_both));
		Driver::UniformSet good = make_set(&valid, &valid);
		WGPUBindGroup group = get(good, uses_both);
		CHECK(group && last_entries.size() == first_slot + 2 && invalid_groups == 0);
		CHECK(get(good, uses_both) == group && groups_created == 1);
	} else {
		return 2;
	}
	return 0;
}
