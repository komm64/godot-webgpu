// Fakes for the renderer types used by the octmap path. The production methods
// are pasted verbatim by test_octmap_raster_fallback.py before compiling.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <vector>

#define ERR_FAIL_NULL_MSG(m_ptr, m_msg) \
	if (!(m_ptr)) \
	return

template <typename T>
struct Vector : std::vector<T> {};
template <typename T>
struct LocalVector : std::vector<T> {};

template <typename T>
struct BitField {
	int64_t value = 0;
	void set_flag(T p_flag) { value |= p_flag; }
	bool has_flag(T p_flag) const { return value & p_flag; }
};

struct RID {};
struct Size2i {
	int x = 1;
};

struct RD {
	enum Limit { LIMIT_MAX_STORAGE_IMAGES_PER_SHADER_STAGE };
	enum DataFormat { DATA_FORMAT_TEST };
	enum {
		TEXTURE_USAGE_COLOR_ATTACHMENT_BIT = 1,
		TEXTURE_USAGE_SAMPLING_BIT = 2,
		TEXTURE_USAGE_STORAGE_BIT = 4,
	};
	uint64_t storage_images = 0;
	bool format_storage = true;

	static RD *get_singleton() {
		static RD rd;
		return &rd;
	}
	uint64_t limit_get(Limit) const { return storage_images; }
	bool texture_is_format_supported_for_usage(DataFormat, int p_usage) const { return format_storage || !(p_usage & TEXTURE_USAGE_STORAGE_BIT); }
	void draw_command_begin_label(const char *) {}
	void draw_command_end_label() {}
};

namespace RendererRD {
struct CopyEffects {
	enum RasterEffects {
		RASTER_EFFECT_COPY = 1,
		RASTER_EFFECT_GAUSSIAN_BLUR = 2,
		RASTER_EFFECT_OCTMAP = 4,
	};
	BitField<RasterEffects> raster_effects;
	int raster_calls = 0;
	int compute_calls = 0;
	size_t most_storage_images = 0;

	static CopyEffects *get_singleton() {
		static CopyEffects effects;
		return &effects;
	}
	BitField<RasterEffects> get_raster_effects() const { return raster_effects; }

	void compute(size_t p_storage_images) {
		compute_calls++;
		most_storage_images = std::max(most_storage_images, p_storage_images);
	}
	void octmap_downsample(RID, RID, Size2i, float) { compute(1); }
	void octmap_filter(RID, const Vector<RID> &p_dest, bool, float) { compute(p_dest.size()); }
	void octmap_roughness(RID, RID, uint32_t, float, uint32_t, uint32_t, float) { compute(1); }
	void octmap_downsample_raster(RID, RID, Size2i, float) { raster_calls++; }
	void octmap_filter_raster(RID, RID, uint32_t, float) { raster_calls++; }
	void octmap_roughness_raster(RID, RID, uint32_t, float, uint32_t, uint32_t, float) { raster_calls++; }
};
} // namespace RendererRD

struct RendererSceneRenderRD {
	bool can_be_storage = true;
	bool _render_buffers_can_be_storage() { return can_be_storage; }
	RD::DataFormat _render_buffers_get_preferred_color_format() { return RD::DATA_FORMAT_TEST; }
	BitField<RendererRD::CopyEffects::RasterEffects> _get_raster_effects();
};

struct SkyRD {
	struct ReflectionData {
		struct Mipmap {
			RID framebuffer;
			RID view;
			Size2i size;
		};
		struct Layer {
			LocalVector<Mipmap> mipmaps;
		};
		RID radiance_base_octmap;
		RID downsampled_radiance_octmap;
		Layer downsampled_layer;
		float uv_border_size = 0.0;
		LocalVector<Layer> layers;

		void create_reflection_fast_filter(bool p_use_arrays);
		void create_reflection_importance_sample(bool p_use_arrays, int p_base_layer, uint32_t p_sky_ggx_samples_quality);
		void update_reflection_mipmaps(int p_start, int p_end);
	};
};

// PRODUCTION_METHODS

static bool check(bool p_clustered, uint64_t p_storage_images, bool p_format_storage, bool p_expect_raster) {
	using CopyEffects = RendererRD::CopyEffects;
	RD::get_singleton()->storage_images = p_storage_images;
	RD::get_singleton()->format_storage = p_format_storage;
	RendererSceneRenderRD scene;
	scene.can_be_storage = p_clustered;
	const auto flags = scene._get_raster_effects();

	// Only the octmap effects depend on the storage image limit.
	bool ok = flags.has_flag(CopyEffects::RASTER_EFFECT_OCTMAP) == p_expect_raster &&
			flags.has_flag(CopyEffects::RASTER_EFFECT_COPY) == !p_clustered &&
			flags.has_flag(CopyEffects::RASTER_EFFECT_GAUSSIAN_BLUR) == !p_clustered;

	// Each dispatch path must follow the selection and stay within the limit.
	for (int path = 0; path < 5; path++) {
		const bool use_array = path & 1;
		SkyRD::ReflectionData data;
		data.downsampled_layer.mipmaps.resize(5);
		data.layers.resize(use_array ? 7 : 1); // Sky::REAL_TIME_ROUGHNESS_LAYERS.
		for (auto &layer : data.layers) {
			layer.mipmaps.resize(7);
		}
		CopyEffects &effects = *CopyEffects::get_singleton();
		effects = CopyEffects();
		effects.raster_effects = flags;
		if (path < 2) {
			data.create_reflection_fast_filter(use_array);
			ok &= p_expect_raster || effects.most_storage_images == 6;
		} else if (path < 4) {
			data.create_reflection_importance_sample(use_array, 1, 16);
		} else {
			data.update_reflection_mipmaps(0, 1);
		}
		ok &= (effects.raster_calls > 0) == p_expect_raster && (effects.compute_calls > 0) == !p_expect_raster;
		ok &= effects.most_storage_images <= p_storage_images;
	}

	if (!ok) {
		std::cerr << (p_clustered ? "Forward+" : "Mobile") << ", " << p_storage_images << " storage images, format storage " << p_format_storage << ": expected " << (p_expect_raster ? "raster" : "compute") << '\n';
	}
	return ok;
}

int main() {
	bool ok = true;
	for (bool clustered : { false, true }) {
		for (uint64_t limit : { 4, 5 }) { // 4 is the WebGPU minimum.
			ok &= check(clustered, limit, true, true);
		}
		for (uint64_t limit : { 6, 8, 1 << 30 }) {
			ok &= check(clustered, limit, true, false);
		}
	}
	// The existing format fallback still applies, on Mobile only.
	ok &= check(false, 8, false, true);
	ok &= check(true, 8, false, false);
	return ok ? 0 : 1;
}
