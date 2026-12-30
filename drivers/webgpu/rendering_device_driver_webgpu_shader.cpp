/**************************************************************************/
/*  rendering_device_driver_webgpu_shader.cpp                             */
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

#include "rendering_context_driver_webgpu.h"
#include "rendering_device_driver_webgpu.h"
#include "rendering_shader_container_webgpu.h"
#include "spirv_to_wgsl.h"
#include "wgsl_storage_images.h"

#include <webgpu/webgpu.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace {

static WGPUShaderStage _rd_stages_to_wgpu(uint32_t p_stages_mask) {
	WGPUShaderStage vis = WGPUShaderStage_None;
	if (p_stages_mask & RDD::SHADER_STAGE_VERTEX_BIT) {
		vis |= WGPUShaderStage_Vertex;
	}
	if (p_stages_mask & RDD::SHADER_STAGE_FRAGMENT_BIT) {
		vis |= WGPUShaderStage_Fragment;
	}
	if (p_stages_mask & RDD::SHADER_STAGE_COMPUTE_BIT) {
		vis |= WGPUShaderStage_Compute;
	}
	return vis;
}

static WGPUTextureViewDimension _view_dim_to_wgpu(WebGPUTextureViewDim p_dim) {
	switch (p_dim) {
		case WEBGPU_VIEW_DIM_1D:
			return WGPUTextureViewDimension_1D;
		case WEBGPU_VIEW_DIM_2D:
			return WGPUTextureViewDimension_2D;
		case WEBGPU_VIEW_DIM_2D_ARRAY:
			return WGPUTextureViewDimension_2DArray;
		case WEBGPU_VIEW_DIM_CUBE:
			return WGPUTextureViewDimension_Cube;
		case WEBGPU_VIEW_DIM_CUBE_ARRAY:
			return WGPUTextureViewDimension_CubeArray;
		case WEBGPU_VIEW_DIM_3D:
			return WGPUTextureViewDimension_3D;
		default:
			return WGPUTextureViewDimension_2D;
	}
}

static WGPUTextureSampleType _sample_kind_to_wgpu(WebGPUTextureSampleKind p_kind) {
	switch (p_kind) {
		case WEBGPU_SAMPLE_KIND_FLOAT:
			return WGPUTextureSampleType_Float;
		case WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT:
			return WGPUTextureSampleType_UnfilterableFloat;
		case WEBGPU_SAMPLE_KIND_DEPTH:
			return WGPUTextureSampleType_Depth;
		case WEBGPU_SAMPLE_KIND_SINT:
			return WGPUTextureSampleType_Sint;
		case WEBGPU_SAMPLE_KIND_UINT:
			return WGPUTextureSampleType_Uint;
		default:
			return WGPUTextureSampleType_Float;
	}
}

static WGPUSamplerBindingType _sampler_kind_to_wgpu(WebGPUSamplerKind p_kind) {
	switch (p_kind) {
		case WEBGPU_SAMPLER_KIND_COMPARISON:
			return WGPUSamplerBindingType_Comparison;
		case WEBGPU_SAMPLER_KIND_NON_FILTERING:
			return WGPUSamplerBindingType_NonFiltering;
		case WEBGPU_SAMPLER_KIND_FILTERING:
		default:
			return WGPUSamplerBindingType_Filtering;
	}
}

static WGPUStorageTextureAccess _storage_access_to_wgpu(WebGPUStorageAccess p_access) {
	switch (p_access) {
		case WEBGPU_STORAGE_ACCESS_READ_ONLY:
			return WGPUStorageTextureAccess_ReadOnly;
		case WEBGPU_STORAGE_ACCESS_READ_WRITE:
			return WGPUStorageTextureAccess_ReadWrite;
		case WEBGPU_STORAGE_ACCESS_WRITE_ONLY:
		default:
			return WGPUStorageTextureAccess_WriteOnly;
	}
}

static void _bitset_set(LocalVector<uint64_t> &r_bits, uint32_t p_bit) {
	while (r_bits.size() <= (p_bit >> 6)) {
		r_bits.push_back(0);
	}
	r_bits[p_bit >> 6] |= 1ULL << (p_bit & 63);
}

static bool _resource_keys_equal(const LocalVector<uint64_t> &p_a, const LocalVector<uint64_t> &p_b) {
	if (p_a.size() != p_b.size()) {
		return false;
	}
	for (uint32_t i = 0; i < p_a.size(); i++) {
		if (p_a[i] != p_b[i]) {
			return false;
		}
	}
	return true;
}

} // namespace

/****************/
/**** SHADER ****/
/****************/

// The storage texture formats of WGSL, with the channel type (f32, u32 or i32) of their texels.
struct WGSLStorageFormat {
	WGPUTextureFormat format;
	const char *name;
	char channel_type;
	uint32_t bytes;
};

#define STORAGE_FORMAT(m_enum, m_name, m_channel, m_bytes) { WGPUTextureFormat_##m_enum, m_name, m_channel, m_bytes }
static constexpr WGSLStorageFormat WGSL_STORAGE_FORMATS[] = {
	WEBGPU_WGSL_STORAGE_FORMATS(STORAGE_FORMAT)
};
#undef STORAGE_FORMAT

static const WGSLStorageFormat *_wgsl_storage_format(WGPUTextureFormat p_format) {
	for (const WGSLStorageFormat &format : WGSL_STORAGE_FORMATS) {
		if (format.format == p_format) {
			return &format;
		}
	}
	return nullptr;
}

uint32_t RenderingDeviceDriverWebGPU::_storage_texel_size(WGPUTextureFormat p_format) {
	const WGSLStorageFormat *format = _wgsl_storage_format(p_format);
	return format ? format->bytes : 0;
}

bool RenderingDeviceDriverWebGPU::_storage_access_native(WGPUTextureFormat p_format, WGPUStorageTextureAccess p_access) const {
	const bool read_write = p_access == WGPUStorageTextureAccess_ReadWrite;
	switch (p_format) {
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_R32Float:
			return true;
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RGBA8Snorm:
			return !read_write;
		case WGPUTextureFormat_RGBA8Unorm:
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_RGBA16Float:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGBA32Sint:
		case WGPUTextureFormat_RGBA32Float:
			return !read_write || features.formats_tier2;
		case WGPUTextureFormat_BGRA8Unorm:
			return !read_write && features.bgra8unorm_storage;
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_R8Unorm:
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_R16Float:
			return read_write ? features.formats_tier2 : features.formats_tier1;
		default:
			return !read_write && features.formats_tier1 && _storage_texel_size(p_format) != 0;
	}
}

// Changes the format in "@group(G) @binding(B) var name : texture_storage_2d<format, access>;".
static void _wgsl_set_storage_format(std::string &r_wgsl, uint32_t p_group, uint32_t p_binding, const char *p_format) {
	const size_t declaration = r_wgsl.find("@group(" + std::to_string(p_group) + ") @binding(" + std::to_string(p_binding) + ") ");
	if (declaration == std::string::npos) {
		return; // The shader doesn't use the binding.
	}
	const size_t begin = r_wgsl.find('<', declaration) + 1;
	r_wgsl.replace(begin, r_wgsl.find(',', begin) - begin, p_format);
}

// Points r_wgsl at the code of a stage, which is decompressed to r_buffer if needed.
static bool _container_get_wgsl(const Ref<RenderingShaderContainerWebGPU> &p_container, int64_t p_index, Vector<uint8_t> &r_buffer, std::string_view &r_wgsl) {
	const RenderingShaderContainer::Shader &shader = p_container->shaders[p_index];
	r_buffer = shader.code_compressed_bytes;
	if (shader.code_compression_flags != 0) {
		r_buffer.resize(shader.code_decompressed_size);
		if (!p_container->decompress_code(shader.code_compressed_bytes.ptr(), shader.code_compressed_bytes.size(), shader.code_compression_flags, r_buffer.ptrw(), shader.code_decompressed_size)) {
			return false;
		}
	}
	r_wgsl = std::string_view(reinterpret_cast<const char *>(r_buffer.ptr()), r_buffer.size());
	return !r_wgsl.empty();
}

RDD::ShaderID RenderingDeviceDriverWebGPU::shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) {
	ERR_FAIL_NULL_V_MSG(device, ShaderID(), "WebGPU: device is not initialized.");
	ERR_FAIL_COND_V_MSG(p_shader_container.is_null(), ShaderID(), "WebGPU: shader container is null.");

	Ref<RenderingShaderContainerWebGPU> wgpu_container = p_shader_container;
	ERR_FAIL_COND_V_MSG(wgpu_container.is_null(), ShaderID(), "WebGPU: shader container is not a RenderingShaderContainerWebGPU.");

	const ShaderReflection refl = wgpu_container->get_shader_reflection();
	const String shader_name = String::utf8(wgpu_container->shader_name.get_data(), wgpu_container->shader_name.length());
	RenderingShaderContainerWebGPU::WebGPUShaderManifest manifest;
	ERR_FAIL_COND_V_MSG(!wgpu_container->get_webgpu_manifest(manifest), ShaderID(), vformat("WebGPU: the data of shader '%s' is damaged.", shader_name));

	Shader *shader = memnew(Shader);
	shader->source_name = shader_name;
	shader->name = shader_name;
	shader->manifest = manifest;
	shader->push_constant_size = manifest.header.push_constant_size;
	shader->push_constant_group = manifest.header.push_constant_group;
	shader->compute_local_size[0] = refl.compute_local_size[0];
	shader->compute_local_size[1] = refl.compute_local_size[1];
	shader->compute_local_size[2] = refl.compute_local_size[2];
	shader->vertex_input_mask = refl.vertex_input_mask;
	shader->fragment_output_mask = refl.fragment_output_mask;
	shader->stages_bits = refl.stages_bits;
	shader->is_compute = (refl.pipeline_type == PIPELINE_TYPE_COMPUTE);
	shader->immutable_samplers = p_immutable_samplers;

	shader->specialization_constants.resize(refl.specialization_constants.size());
	for (int64_t i = 0; i < refl.specialization_constants.size(); i++) {
		shader->specialization_constants[uint32_t(i)] = refl.specialization_constants[i];
	}

	BitField<ShaderStage> seen_stages = {};
	for (int64_t i = 0; i < wgpu_container->shaders.size(); i++) {
		const ShaderStage stage = wgpu_container->shaders[i].shader_stage;
		if (stage >= SHADER_STAGE_MAX || seen_stages.has_flag(ShaderStage(1 << stage))) {
			shader_free(ShaderID(shader));
			ERR_FAIL_V_MSG(ShaderID(), vformat("WebGPU: invalid or duplicate shader stage %d in shader '%s'.", int(stage), shader_name));
		}
		seen_stages.set_flag(ShaderStage(1 << stage));
		if (wgpu_container->shaders[i].code_compressed_bytes.is_empty()) {
			shader_free(ShaderID(shader));
			ERR_FAIL_V_MSG(ShaderID(), vformat("WebGPU: no WGSL for shader '%s' stage %s.", shader_name, SHADER_STAGE_NAMES[stage]));
		}
		// The translator turns gl_ViewIndex into an override; declare it so pipelines can set it per view.
		Vector<uint8_t> buffer;
		std::string_view wgsl;
		if (refl.has_multiview && !shader->is_compute && _container_get_wgsl(wgpu_container, i, buffer, wgsl) && wgsl.find("@id(65535)") != std::string_view::npos) {
			ShaderSpecializationConstant *view_index = nullptr;
			for (ShaderSpecializationConstant &sc : shader->specialization_constants) {
				if (sc.constant_id == VIEW_INDEX_CONSTANT_ID) {
					view_index = &sc;
				}
			}
			if (!view_index) {
				shader->specialization_constants.push_back(ShaderSpecializationConstant());
				view_index = &shader->specialization_constants[shader->specialization_constants.size() - 1];
				view_index->type = PIPELINE_SPECIALIZATION_CONSTANT_TYPE_INT;
				view_index->constant_id = VIEW_INDEX_CONSTANT_ID;
			}
			view_index->stages.set_flag(ShaderStage(1 << stage));
		}
	}
	shader->source = wgpu_container;
	if (!_shader_create_layouts(shader)) {
		shader_free(ShaderID(shader));
		return ShaderID();
	}
	return ShaderID(shader);
}

// Creates the module of a stage when the first pipeline needs it, because most of the shader
// variants that the renderer creates never get a pipeline. Null if the shader lacks the stage.
WGPUShaderModule RenderingDeviceDriverWebGPU::_shader_get_module(Shader *p_shader, ShaderStage p_stage) {
	if (p_shader->modules[p_stage] || p_shader->source.is_null()) {
		return p_shader->modules[p_stage];
	}
	for (int64_t i = 0; i < p_shader->source->shaders.size(); i++) {
		if (p_shader->source->shaders[i].shader_stage != p_stage) {
			continue;
		}
		Vector<uint8_t> buffer;
		std::string_view wgsl;
		ERR_FAIL_COND_V_MSG(!_container_get_wgsl(p_shader->source, i, buffer, wgsl), nullptr,
				vformat("WebGPU: no usable WGSL for shader '%s' stage %s.", p_shader->name, SHADER_STAGE_NAMES[p_stage]));
		std::string rewritten;
		if (!_shader_create_module(p_shader, p_stage, wgsl, rewritten)) {
			return nullptr;
		}
	}
	return p_shader->modules[p_stage];
}

// Adds the IDs of the overrides that the translator declares as `@id(N) override name : u32`.
static void _add_unsigned_override_ids(std::string_view p_wgsl, LocalVector<uint32_t> &r_ids) {
	static constexpr std::string_view ID_PREFIX = "@id(";
	size_t pos = p_wgsl.find(ID_PREFIX);
	while (pos != std::string_view::npos) {
		size_t cursor = pos + ID_PREFIX.size();
		uint64_t id = 0;
		const size_t digits_start = cursor;
		while (cursor < p_wgsl.size() && cursor - digits_start < 10 && p_wgsl[cursor] >= '0' && p_wgsl[cursor] <= '9') {
			id = id * 10 + uint64_t(p_wgsl[cursor] - '0');
			cursor++;
		}
		const size_t line_end = p_wgsl.find('\n', cursor);
		const std::string_view line = p_wgsl.substr(cursor, line_end == std::string_view::npos ? std::string_view::npos : line_end - cursor);
		const size_t colon = line.find(':');
		if (cursor > digits_start && id <= UINT32_MAX && colon != std::string_view::npos && line.substr(0, colon).find("override") != std::string_view::npos) {
			size_t type_start = colon + 1;
			while (type_start < line.size() && line[type_start] == ' ') {
				type_start++;
			}
			const size_t type_end = type_start + 3;
			const bool is_u32 = line.substr(type_start, 3) == "u32" && (type_end == line.size() || line[type_end] == ' ' || line[type_end] == '=' || line[type_end] == ';');
			if (is_u32 && !r_ids.has(uint32_t(id))) {
				r_ids.push_back(uint32_t(id));
			}
		}
		pos = p_wgsl.find(ID_PREFIX, cursor);
	}
}

bool RenderingDeviceDriverWebGPU::_shader_create_module(Shader *p_shader, ShaderStage p_stage, std::string_view p_wgsl, std::string &r_code) {
	// Layouts already reflect the bound format of a compute variant.
	const auto &sets = p_shader->manifest.uniform_sets;
	for (uint32_t g = 0; (p_shader->buffer_image_group_mask >> g) != 0; g++) {
		for (const auto &ud : sets[g]) {
			if (ud.rd_type != UNIFORM_TYPE_IMAGE || ud.storage_access == WEBGPU_STORAGE_ACCESS_BUFFER || !(ud.stages & (1u << p_stage))) {
				continue;
			}
			for (uint32_t j = 0; j < MAX(1U, ud.binding_count); j++) {
				const uint32_t binding = ud.wgpu_binding + j;
				if (!_bitset_test(p_shader->buffer_image_bindings[g], binding)) {
					continue;
				}
				if (r_code.empty()) {
					r_code = p_wgsl;
				}
				std::string error;
				ERR_FAIL_COND_V_MSG(!webgpu_wgsl_storage_texture_to_buffer(r_code, g, binding, error), false,
						vformat("WebGPU: shader '%s' stage %s: %s", p_shader->name, SHADER_STAGE_NAMES[p_stage], String::utf8(error.c_str())));
				p_wgsl = r_code;
			}
		}
	}
	const CharString label_utf8 = (p_shader->name + " (" + String(SHADER_STAGE_NAMES[p_stage]) + ")").utf8();

	WGPUShaderSourceWGSL wgsl_source = WGPU_SHADER_SOURCE_WGSL_INIT;
	wgsl_source.code = WGPUStringView{ p_wgsl.data(), p_wgsl.size() };

	WGPUShaderModuleDescriptor mod_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
	mod_desc.nextInChain = &wgsl_source.chain;
	mod_desc.label = WGPUStringView{ label_utf8.get_data(), size_t(label_utf8.length()) };

	// Compile errors come from a validation error scope, not from
	// wgpuShaderModuleGetCompilationInfo: emdawnwebgpu (Emscripten 4.0.10) frees
	// a garbage pointer when the info has no messages, corrupting the heap.
	wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
	WGPUShaderModule mod = wgpuDeviceCreateShaderModule(device, &mod_desc);
	webgpu_pop_error_scope(device, vformat("shader '%s' (%s)", p_shader->name, SHADER_STAGE_NAMES[p_stage]));
	ERR_FAIL_NULL_V_MSG(mod, false, vformat("WebGPU: wgpuDeviceCreateShaderModule failed for shader '%s' stage %s.", p_shader->name, SHADER_STAGE_NAMES[p_stage]));

	p_shader->modules[p_stage] = mod;
	_add_unsigned_override_ids(p_wgsl, p_shader->unsigned_constant_ids);
	return true;
}

static Vector<uint64_t> _pipeline_layout_key(const LocalVector<WGPUBindGroupLayout> &p_layouts) {
	Vector<uint64_t> key;
	for (WGPUBindGroupLayout layout : p_layouts) {
		key.push_back(uint64_t(uintptr_t(layout)));
	}
	return key;
}

bool RenderingDeviceDriverWebGPU::_shader_create_layouts(Shader *p_shader) {
	const RenderingShaderContainerWebGPU::WebGPUShaderManifest &manifest = p_shader->manifest;
	const String &shader_name = p_shader->name;

	// Build one WGPUBindGroupLayout per set (including empty sets in between).
	//    When push constants are used, they live in group 3: appended to set 3 if
	//    the shader has set 3, or in a synthesised group 3 with empty layouts for gaps.
	const bool has_push_constants = manifest.header.push_constant_size > 0 && manifest.header.push_constant_group != UINT32_MAX;
	const uint32_t set_count = uint32_t(manifest.uniform_sets.size());
	if (set_count > 4U) {
		ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' uses %d uniform sets, exceeding the maximum of 4.", shader_name, set_count));
	}
	const bool push_shared_with_set = has_push_constants && (manifest.header.push_constant_group < set_count);
	const uint32_t total_groups = has_push_constants ? MAX(set_count, manifest.header.push_constant_group + 1U) : set_count;

	if (limits.maxBindGroups != WGPU_LIMIT_U32_UNDEFINED && total_groups > limits.maxBindGroups) {
		ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' requires %d bind groups, exceeding maxBindGroups (%d).", shader_name, total_groups, limits.maxBindGroups));
	}

	const uint32_t max_dyn_ubo = (limits.maxDynamicUniformBuffersPerPipelineLayout != WGPU_LIMIT_U32_UNDEFINED)
			? limits.maxDynamicUniformBuffersPerPipelineLayout
			: 8U;
	const uint32_t max_dyn_ssbo = (limits.maxDynamicStorageBuffersPerPipelineLayout != WGPU_LIMIT_U32_UNDEFINED)
			? limits.maxDynamicStorageBuffersPerPipelineLayout
			: 4U;

	// Reserve one dynamic UBO slot for push constants when present.
	p_shader->push_constant_dynamic_offset = has_push_constants && (max_dyn_ubo >= 1U);
	p_shader->push_constant_shared_with_set = push_shared_with_set;
	p_shader->empty_bind_group_mask = 0;
	const uint32_t dyn_ubo_budget = p_shader->push_constant_dynamic_offset ? (max_dyn_ubo - 1U) : max_dyn_ubo;
	uint32_t dyn_ubo_used = 0;
	uint32_t dyn_ssbo_used = 0;

	auto make_push_constant_entry = [&]() -> WGPUBindGroupLayoutEntry {
		WGPUBindGroupLayoutEntry pc_entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
		pc_entry.binding = manifest.header.push_constant_binding;
		pc_entry.visibility = _rd_stages_to_wgpu(manifest.header.push_constant_stages);
		pc_entry.buffer.type = WGPUBufferBindingType_Uniform;
		pc_entry.buffer.hasDynamicOffset = p_shader->push_constant_dynamic_offset;
		pc_entry.buffer.minBindingSize = manifest.header.push_constant_size;
		return pc_entry;
	};

	auto get_binding_vis = [&](const RenderingShaderContainerWebGPU::UniformData &p_ud, uint32_t p_local_offset) -> WGPUShaderStage {
		const uint32_t idx = p_ud.binding_stages_offset + p_local_offset;
		if (idx < uint32_t(manifest.binding_stages.size())) {
			return _rd_stages_to_wgpu(manifest.binding_stages[idx]);
		}
		return _rd_stages_to_wgpu(p_ud.stages);
	};

	p_shader->binding_has_dynamic_offset.resize(set_count);
	p_shader->bind_group_layouts.resize(total_groups);
	for (uint32_t g = 0; g < total_groups; g++) {
		p_shader->bind_group_layouts[g] = nullptr;
	}

	LocalVector<LocalVector<WGPUBindGroupLayoutEntry>> group_entries;
	group_entries.resize(total_groups);
	p_shader->omitted_bindings.resize(total_groups);
	p_shader->float_texture_bindings.resize(total_groups);
	p_shader->flat_texture_bindings.resize(total_groups);
	p_shader->swizzled_texture_bindings.resize(total_groups);
	p_shader->writable_image_bindings.resize(total_groups);
	p_shader->buffer_image_bindings.resize(total_groups);

	// Bindings that no stage uses stay out of the layout: the declared type can't match every
	// resource the engine binds there (depth textures, comparison samplers), and a buffer in an
	// unused binding would still clash with its other uses in the pass.
	// Kept float texture slots are recorded so a depth texture bound there reads its float copy.
	auto push_or_omit = [&](uint32_t p_group, const WGPUBindGroupLayoutEntry &p_entry) {
		if (p_entry.visibility == WGPUShaderStage_None) {
			_bitset_set(p_shader->omitted_bindings[p_group], p_entry.binding);
			return;
		}
		group_entries[p_group].push_back(p_entry);
		if (!features.component_swizzle && (p_entry.texture.sampleType == WGPUTextureSampleType_Float || p_entry.texture.sampleType == WGPUTextureSampleType_UnfilterableFloat)) {
			_bitset_set(p_shader->swizzled_texture_bindings[p_group], p_entry.binding);
		}
		// Depth binds directly to unfilterable-float slots (also multisampled ones, which a copy can't serve).
		if (p_entry.texture.sampleType == WGPUTextureSampleType_Float) {
			_bitset_set(p_shader->float_texture_bindings[p_group], p_entry.binding);
		}
		if (p_entry.texture.viewDimension == WGPUTextureViewDimension_2D) {
			_bitset_set(p_shader->flat_texture_bindings[p_group], p_entry.binding);
		}
	};

	for (uint32_t set_idx = 0; set_idx < set_count; set_idx++) {
		const Vector<RenderingShaderContainerWebGPU::UniformData> &set_uniforms = manifest.uniform_sets[set_idx];
		p_shader->binding_has_dynamic_offset[set_idx].resize(set_uniforms.size());

		LocalVector<WGPUBindGroupLayoutEntry> &entries = group_entries[set_idx];
		for (int64_t u_idx = 0; u_idx < set_uniforms.size(); u_idx++) {
			const RenderingShaderContainerWebGPU::UniformData &ud = set_uniforms[u_idx];
			const UniformType rtype = UniformType(ud.rd_type);
			p_shader->binding_has_dynamic_offset[set_idx][uint32_t(u_idx)] = false;

			switch (rtype) {
				case UNIFORM_TYPE_UNIFORM_BUFFER:
				case UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC: {
					bool use_dyn = false;
					if (rtype == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC && get_binding_vis(ud, 0) && dyn_ubo_used < dyn_ubo_budget) {
						use_dyn = true;
						dyn_ubo_used++;
					}
					p_shader->binding_has_dynamic_offset[set_idx][uint32_t(u_idx)] = use_dyn;

					WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
					entry.binding = ud.wgpu_binding;
					entry.visibility = get_binding_vis(ud, 0);
					entry.buffer.type = WGPUBufferBindingType_Uniform;
					entry.buffer.hasDynamicOffset = use_dyn;
					entry.buffer.minBindingSize = 0;
					push_or_omit(set_idx, entry);
				} break;

				case UNIFORM_TYPE_STORAGE_BUFFER:
				case UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC: {
					bool use_dyn = false;
					if (rtype == UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC && get_binding_vis(ud, 0) && dyn_ssbo_used < max_dyn_ssbo) {
						use_dyn = true;
						dyn_ssbo_used++;
					}
					p_shader->binding_has_dynamic_offset[set_idx][uint32_t(u_idx)] = use_dyn;

					WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
					entry.binding = ud.wgpu_binding;
					entry.visibility = get_binding_vis(ud, 0);
					entry.buffer.type = (ud.layout_writable != 0) ? WGPUBufferBindingType_Storage : WGPUBufferBindingType_ReadOnlyStorage;
					entry.buffer.hasDynamicOffset = use_dyn;
					entry.buffer.minBindingSize = 0;
					push_or_omit(set_idx, entry);
				} break;

				case UNIFORM_TYPE_SAMPLER: {
					const uint32_t count = MAX(1U, ud.binding_count);
					for (uint32_t j = 0; j < count; j++) {
						WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
						entry.binding = ud.wgpu_binding + j;
						entry.visibility = get_binding_vis(ud, j);
						entry.sampler.type = _sampler_kind_to_wgpu(WebGPUSamplerKind(ud.sampler_kind));
						push_or_omit(set_idx, entry);
					}
				} break;

				case UNIFORM_TYPE_TEXTURE:
				case UNIFORM_TYPE_INPUT_ATTACHMENT: {
					const uint32_t count = MAX(1U, ud.binding_count);
					for (uint32_t j = 0; j < count; j++) {
						WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
						entry.binding = ud.wgpu_binding + j;
						entry.visibility = get_binding_vis(ud, j);
						entry.texture.sampleType = _sample_kind_to_wgpu(WebGPUTextureSampleKind(ud.sample_kind));
						entry.texture.viewDimension = _view_dim_to_wgpu(WebGPUTextureViewDim(ud.view_dimension));
						entry.texture.multisampled = (ud.multisampled != 0);
						push_or_omit(set_idx, entry);
					}
					// A depth texture also sampled without comparison gets a float alias slot,
					// which reads the texture's float copy.
					if (ud.depth_alias_binding != UINT32_MAX) {
						WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
						entry.binding = ud.depth_alias_binding;
						entry.visibility = _rd_stages_to_wgpu(ud.depth_alias_stages);
						entry.texture.sampleType = WGPUTextureSampleType_Float;
						entry.texture.viewDimension = _view_dim_to_wgpu(WebGPUTextureViewDim(ud.view_dimension));
						push_or_omit(set_idx, entry);
						if (ud.depth_alias_condition.source != WEBGPU_CONDITION_ALWAYS && p_shader->conditional_aliases.size() < 32) {
							p_shader->conditional_aliases.push_back({ set_idx, ud.depth_alias_binding, ud.depth_alias_condition });
						}
					}
				} break;

				case UNIFORM_TYPE_SAMPLER_WITH_TEXTURE: {
					const uint32_t count = MAX(1U, ud.binding_count / 2U);
					for (uint32_t j = 0; j < count; j++) {
						WGPUBindGroupLayoutEntry tex_entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
						tex_entry.binding = ud.wgpu_binding + j;
						tex_entry.visibility = get_binding_vis(ud, j);
						tex_entry.texture.sampleType = _sample_kind_to_wgpu(WebGPUTextureSampleKind(ud.sample_kind));
						tex_entry.texture.viewDimension = _view_dim_to_wgpu(WebGPUTextureViewDim(ud.view_dimension));
						tex_entry.texture.multisampled = (ud.multisampled != 0);
						push_or_omit(set_idx, tex_entry);
					}

					for (uint32_t j = 0; j < count; j++) {
						WGPUBindGroupLayoutEntry samp_entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
						samp_entry.binding = ud.wgpu_binding + count + j;
						samp_entry.visibility = get_binding_vis(ud, count + j);
						samp_entry.sampler.type = _sampler_kind_to_wgpu(WebGPUSamplerKind(ud.sampler_kind));
						push_or_omit(set_idx, samp_entry);
					}
				} break;

				case UNIFORM_TYPE_IMAGE: {
					const bool as_sampled = WebGPUStorageAccess(ud.storage_access) == WEBGPU_STORAGE_ACCESS_NONE;
					const bool as_buffer = WebGPUStorageAccess(ud.storage_access) == WEBGPU_STORAGE_ACCESS_BUFFER;
					const WGPUTextureFormat storage_fmt = _format_to_wgpu(DataFormat(ud.storage_format));
					const uint32_t count = MAX(1U, ud.binding_count);
					bool is_used = false;
					for (uint32_t j = 0; j < count; j++) {
						WGPUBindGroupLayoutEntry entry = WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT;
						entry.binding = ud.wgpu_binding + j;
						entry.visibility = get_binding_vis(ud, j);
						if (entry.visibility == WGPUShaderStage_None) {
							push_or_omit(set_idx, entry);
							continue;
						}
						is_used = true;
						if (!as_sampled && !as_buffer && storage_fmt == WGPUTextureFormat_Undefined) {
							ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' set %d binding %d uses unsupported storage image format %d.", shader_name, set_idx, ud.rd_binding, ud.storage_format));
						}
						if ((!features.component_swizzle || !features.float32_filterable) && !as_sampled && ud.storage_access != WEBGPU_STORAGE_ACCESS_READ_ONLY) {
							_bitset_set(p_shader->writable_image_bindings[set_idx], entry.binding);
						}
						if (as_sampled) {
							entry.texture.sampleType = _sample_kind_to_wgpu(WebGPUTextureSampleKind(ud.sample_kind));
							entry.texture.viewDimension = _view_dim_to_wgpu(WebGPUTextureViewDim(ud.view_dimension));
						} else if (as_buffer || !_storage_access_native(storage_fmt, _storage_access_to_wgpu(WebGPUStorageAccess(ud.storage_access)))) {
							entry.buffer.type = WGPUBufferBindingType_Storage;
							_bitset_set(p_shader->buffer_image_bindings[set_idx], entry.binding);
							p_shader->buffer_image_group_mask |= 1U << set_idx;
						} else {
							entry.storageTexture.access = _storage_access_to_wgpu(WebGPUStorageAccess(ud.storage_access));
							entry.storageTexture.format = storage_fmt;
							entry.storageTexture.viewDimension = _view_dim_to_wgpu(WebGPUTextureViewDim(ud.view_dimension));
						}
						push_or_omit(set_idx, entry);
					}
					if (p_shader->is_compute && is_used && !as_sampled && !as_buffer) {
						p_shader->storage_textures.push_back({ set_idx, uint32_t(u_idx), ud.wgpu_binding, count, DataFormat(ud.storage_format), _storage_access_to_wgpu(WebGPUStorageAccess(ud.storage_access)) });
					}
				} break;

				default: {
					ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' set %d binding %d has unsupported uniform type %d.", shader_name, set_idx, ud.rd_binding, int(rtype)));
				}
			}
		}

		if (push_shared_with_set && set_idx == manifest.header.push_constant_group) {
			entries.push_back(make_push_constant_entry());
		}
	}

	if (has_push_constants && !push_shared_with_set) {
		group_entries[manifest.header.push_constant_group].push_back(make_push_constant_entry());
	}

	// Check per-stage resource counts from real visibility against device limits before calling WebGPU.
	struct StageCounts {
		WGPUShaderStage bit = WGPUShaderStage_None;
		const char *name = "";
		uint32_t samplers = 0;
		uint32_t sampled_textures = 0;
		uint32_t storage_buffers = 0;
		uint32_t storage_textures = 0;
		uint32_t uniform_buffers = 0;
	};
	StageCounts stage_counts[3] = {
		{ WGPUShaderStage_Vertex, "vertex" },
		{ WGPUShaderStage_Fragment, "fragment" },
		{ WGPUShaderStage_Compute, "compute" },
	};

	for (uint32_t g = 0; g < total_groups; g++) {
		const LocalVector<WGPUBindGroupLayoutEntry> &entries = group_entries[g];
		for (uint32_t e = 0; e < entries.size(); e++) {
			const WGPUBindGroupLayoutEntry &entry = entries[e];
			if (entry.visibility == WGPUShaderStage_None) {
				continue;
			}
			for (uint32_t s = 0; s < 3; s++) {
				if ((entry.visibility & stage_counts[s].bit) == 0) {
					continue;
				}
				if (entry.sampler.type != WGPUSamplerBindingType_BindingNotUsed) {
					stage_counts[s].samplers++;
				}
				if (entry.texture.sampleType != WGPUTextureSampleType_BindingNotUsed) {
					stage_counts[s].sampled_textures++;
				}
				if (entry.storageTexture.access != WGPUStorageTextureAccess_BindingNotUsed) {
					stage_counts[s].storage_textures++;
				}
				if (entry.buffer.type == WGPUBufferBindingType_Uniform) {
					stage_counts[s].uniform_buffers++;
				} else if (entry.buffer.type == WGPUBufferBindingType_Storage || entry.buffer.type == WGPUBufferBindingType_ReadOnlyStorage) {
					stage_counts[s].storage_buffers++;
				}
			}
		}
	}

	for (uint32_t s = 0; s < 3; s++) {
		const StageCounts &sc = stage_counts[s];
		if (limits.maxSamplersPerShaderStage != WGPU_LIMIT_U32_UNDEFINED && sc.samplers > limits.maxSamplersPerShaderStage) {
			ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' uses %d samplers in the %s stage, exceeding maxSamplersPerShaderStage (%d).", shader_name, sc.samplers, sc.name, limits.maxSamplersPerShaderStage));
		}
		if (limits.maxSampledTexturesPerShaderStage != WGPU_LIMIT_U32_UNDEFINED && sc.sampled_textures > limits.maxSampledTexturesPerShaderStage) {
			ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' uses %d sampled textures in the %s stage, exceeding maxSampledTexturesPerShaderStage (%d).", shader_name, sc.sampled_textures, sc.name, limits.maxSampledTexturesPerShaderStage));
		}
		if (limits.maxStorageBuffersPerShaderStage != WGPU_LIMIT_U32_UNDEFINED && sc.storage_buffers > limits.maxStorageBuffersPerShaderStage) {
			String message = vformat("WebGPU: shader '%s' uses %d storage buffers in the %s stage, exceeding maxStorageBuffersPerShaderStage (%d).", shader_name, sc.storage_buffers, sc.name, limits.maxStorageBuffersPerShaderStage);
			if (sc.bit == WGPUShaderStage_Fragment && sc.storage_buffers - limits.maxStorageBuffersPerShaderStage == 1) {
				message += " For Mobile materials using LightmapGI and texture streaming, try disabling rendering/textures/streaming/enabled to free the feedback buffer slot.";
			}
			ERR_FAIL_V_MSG(false, message);
		}
		if (limits.maxStorageTexturesPerShaderStage != WGPU_LIMIT_U32_UNDEFINED && sc.storage_textures > limits.maxStorageTexturesPerShaderStage) {
			ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' uses %d storage textures in the %s stage, exceeding maxStorageTexturesPerShaderStage (%d).", shader_name, sc.storage_textures, sc.name, limits.maxStorageTexturesPerShaderStage));
		}
		if (limits.maxUniformBuffersPerShaderStage != WGPU_LIMIT_U32_UNDEFINED && sc.uniform_buffers > limits.maxUniformBuffersPerShaderStage) {
			ERR_FAIL_V_MSG(false, vformat("WebGPU: shader '%s' uses %d uniform buffers in the %s stage, exceeding maxUniformBuffersPerShaderStage (%d).", shader_name, sc.uniform_buffers, sc.name, limits.maxUniformBuffersPerShaderStage));
		}
	}

	for (uint32_t g = 0; g < total_groups; g++) {
		const LocalVector<WGPUBindGroupLayoutEntry> &entries = group_entries[g];
		if (entries.is_empty() && g < 32U) {
			p_shader->empty_bind_group_mask |= (1U << g);
		}
	}

	p_shader->layout_keys.resize(total_groups);
	_on_device([=, group_entries = std::move(group_entries)] {
		for (uint32_t g = 0; g < total_groups; g++) {
			const LocalVector<WGPUBindGroupLayoutEntry> &entries = group_entries[g];
			Vector<uint64_t> &key = p_shader->layout_keys[g];
			for (const WGPUBindGroupLayoutEntry &e : entries) {
				key.push_back(e.binding);
				key.push_back(e.visibility);
				key.push_back(e.buffer.type);
				key.push_back(e.buffer.hasDynamicOffset);
				key.push_back(e.buffer.minBindingSize);
				key.push_back(e.sampler.type);
				key.push_back(e.texture.sampleType);
				key.push_back(e.texture.viewDimension);
				key.push_back(e.texture.multisampled);
				key.push_back(e.storageTexture.access);
				key.push_back(e.storageTexture.format);
				key.push_back(e.storageTexture.viewDimension);
			}
			if (SharedLayout *shared = shared_layouts.getptr(key)) {
				shared->users++;
				p_shader->bind_group_layouts[g] = shared->layout;
				continue;
			}

			WGPUBindGroupLayoutDescriptor bgl_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
			bgl_desc.entryCount = entries.size();
			bgl_desc.entries = entries.is_empty() ? nullptr : entries.ptr();

			WGPUBindGroupLayout bgl = wgpuDeviceCreateBindGroupLayout(device, &bgl_desc);
			if (!bgl) {
				_shader_release_layouts(p_shader);
				ERR_FAIL_MSG(vformat("WebGPU: failed to create bind group layout for shader '%s' group %d.", shader_name, g));
			}
			shared_layouts.insert(key, SharedLayout{ bgl, 1 });
			p_shader->bind_group_layouts[g] = bgl;
		}
	});
	return !Thread::is_main_thread() || !p_shader->bind_group_layouts.has(nullptr);
}

// The first pipeline of a shader creates the pipeline layout, and shaders with the same bind group
// layouts share it. Firefox takes 0.1 to 0.3 s for each one on Direct3D 12, and the renderer creates
// hundreds of shaders at startup, most of them for effects that a project never uses.
WGPUPipelineLayout RenderingDeviceDriverWebGPU::_shader_get_pipeline_layout(Shader *p_shader) {
	if (p_shader->pipeline_layout) {
		return p_shader->pipeline_layout;
	}
	ERR_FAIL_COND_V(p_shader->bind_group_layouts.has(nullptr), nullptr);

	const Vector<uint64_t> key = _pipeline_layout_key(p_shader->bind_group_layouts);
	SharedPipelineLayout *shared = shared_pipeline_layouts.getptr(key);
	if (!shared) {
		WGPUPipelineLayoutDescriptor desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
		desc.bindGroupLayoutCount = p_shader->bind_group_layouts.size();
		desc.bindGroupLayouts = p_shader->bind_group_layouts.ptr();
		WGPUPipelineLayout layout = wgpuDeviceCreatePipelineLayout(device, &desc);
		ERR_FAIL_NULL_V_MSG(layout, nullptr, vformat("WebGPU: failed to create pipeline layout for shader '%s'.", p_shader->name));
		shared = &shared_pipeline_layouts.insert(key, SharedPipelineLayout{ layout, 0 })->value;
	}
	shared->users++;
	p_shader->pipeline_layout = shared->layout;
	return p_shader->pipeline_layout;
}

// Makes a copy of a compute shader that declares its storage images with other formats.
RenderingDeviceDriverWebGPU::Shader *RenderingDeviceDriverWebGPU::_shader_create_storage_variant(const Shader *p_shader, VectorView<DataFormat> p_formats) {
	std::string wgsl;
	for (int64_t i = 0; i < p_shader->source->shaders.size(); i++) {
		if (p_shader->source->shaders[i].shader_stage == SHADER_STAGE_COMPUTE) {
			Vector<uint8_t> buffer;
			std::string_view code;
			ERR_FAIL_COND_V(!_container_get_wgsl(p_shader->source, i, buffer, code), nullptr);
			wgsl = code;
		}
	}

	Shader *variant = memnew(Shader);
	variant->name = p_shader->name;
	variant->manifest = p_shader->manifest;
	variant->push_constant_size = p_shader->push_constant_size;
	variant->push_constant_group = p_shader->push_constant_group;
	for (uint32_t i = 0; i < 3; i++) {
		variant->compute_local_size[i] = p_shader->compute_local_size[i];
	}
	variant->stages_bits = p_shader->stages_bits;
	variant->is_compute = true;
	variant->specialization_constants = p_shader->specialization_constants;
	variant->immutable_samplers = p_shader->immutable_samplers;

	for (uint32_t i = 0; i < p_shader->storage_textures.size(); i++) {
		const Shader::StorageTexture &st = p_shader->storage_textures[i];
		if (p_formats[i] == st.format) {
			continue;
		}
		const WGSLStorageFormat *declared = _wgsl_storage_format(_format_to_wgpu(st.format));
		const WGSLStorageFormat *bound = _wgsl_storage_format(_format_to_wgpu(p_formats[i]));
		if (!declared || !bound || declared->channel_type != bound->channel_type) {
			shader_free(ShaderID(variant));
			ERR_FAIL_V_MSG(nullptr, vformat("WebGPU: shader '%s' declares the storage image at set %d binding %d as %s, which cannot access a texture of format %s.", p_shader->name, st.group, st.binding, FORMAT_NAMES[st.format], FORMAT_NAMES[p_formats[i]]));
		}
		variant->manifest.uniform_sets.write[st.group].write[st.uniform].storage_format = p_formats[i];
		for (uint32_t j = 0; j < st.count; j++) {
			_wgsl_set_storage_format(wgsl, st.group, st.binding + j, bound->name);
		}
	}

	if (!_shader_create_layouts(variant) || !_shader_create_module(variant, SHADER_STAGE_COMPUTE, wgsl, wgsl)) {
		shader_free(ShaderID(variant));
		return nullptr;
	}
	return variant;
}

void RenderingDeviceDriverWebGPU::_shader_release_layouts(Shader *p_shader) {
	if (p_shader->pipeline_layout) {
		const Vector<uint64_t> key = _pipeline_layout_key(p_shader->bind_group_layouts);
		if (--shared_pipeline_layouts[key].users == 0) {
			shared_pipeline_layouts.erase(key);
			_retire_resource(RetiredResource::KIND_PIPELINE_LAYOUT, p_shader->pipeline_layout, submitted_generation + 1);
		}
		p_shader->pipeline_layout = nullptr;
	}
	for (uint32_t i = 0; i < p_shader->bind_group_layouts.size(); i++) {
		WGPUBindGroupLayout &layout = p_shader->bind_group_layouts[i];
		if (layout) {
			const Vector<uint64_t> &key = p_shader->layout_keys[i];
			if (--shared_layouts[key].users == 0) {
				shared_layouts.erase(key);
				// Another shader may have used this layout in the pending submission.
				_retire_resource(RetiredResource::KIND_BIND_GROUP_LAYOUT, layout, submitted_generation + 1);
			}
			layout = nullptr;
		}
	}
}

void RenderingDeviceDriverWebGPU::shader_free(ShaderID p_shader) {
	_on_device([=] { _shader_free(p_shader); });
}

void RenderingDeviceDriverWebGPU::_shader_free(ShaderID p_shader) {
	ERR_FAIL_COND(!p_shader);
	Shader *shader = reinterpret_cast<Shader *>(uintptr_t(p_shader.id));

	for (uint32_t i = 0; i < SHADER_STAGE_MAX; i++) {
		if (shader->modules[i]) {
			_retire_resource(RetiredResource::KIND_SHADER_MODULE, shader->modules[i], shader->last_use_generation);
			shader->modules[i] = nullptr;
		}
	}
	_shader_release_layouts(shader);

	for (uint32_t i = 0; i < shader->push_bind_groups.size(); i++) {
		const Shader::PushBindGroupEntry &entry = shader->push_bind_groups[i];
		if (entry.bind_group) {
			_retire_resource(RetiredResource::KIND_BIND_GROUP, entry.bind_group, MAX(shader->last_use_generation, entry.last_use_generation));
		}
	}
	shader->push_bind_groups.clear();

	memdelete(shader);
}

void RenderingDeviceDriverWebGPU::shader_destroy_modules(ShaderID p_shader) {
	_on_device([=] {
		ERR_FAIL_COND(!p_shader);
		Shader *shader = reinterpret_cast<Shader *>(uintptr_t(p_shader.id));
		if (shader->is_compute) {
			return; // The first dispatch of each pipeline still needs the code.
		}

		for (uint32_t i = 0; i < SHADER_STAGE_MAX; i++) {
			if (shader->modules[i]) {
				// WebGPU pipelines keep their own reference to the compiled shader module.
				wgpuShaderModuleRelease(shader->modules[i]);
				shader->modules[i] = nullptr;
			}
		}
		shader->source.unref();
	});
}

/*********************/
/**** UNIFORM SET ****/
/*********************/

RDD::UniformSetID RenderingDeviceDriverWebGPU::uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) {
	ERR_FAIL_NULL_V_MSG(device, UniformSetID(), "WebGPU: device is not initialized.");
	ERR_FAIL_COND_V(!p_shader, UniformSetID());

	Shader *shader = reinterpret_cast<Shader *>(uintptr_t(p_shader.id));
	ERR_FAIL_COND_V_MSG(p_set_index >= uint32_t(shader->manifest.uniform_sets.size()), UniformSetID(),
			vformat("WebGPU: uniform set index %d out of range for shader '%s' (set count %d).", p_set_index, shader->source_name, shader->manifest.uniform_sets.size()));

	const Vector<RenderingShaderContainerWebGPU::UniformData> &manifest_set = shader->manifest.uniform_sets[p_set_index];

	UniformSet *uset = memnew(UniformSet);
	uset->shader = shader;
	uset->set_index = p_set_index;

	for (int64_t m_idx = 0; m_idx < manifest_set.size(); m_idx++) {
		const RenderingShaderContainerWebGPU::UniformData &ud = manifest_set[m_idx];
		const UniformType expected_type = UniformType(ud.rd_type);

		// Find matching BoundUniform by RD binding.
		const BoundUniform *bound = nullptr;
		for (uint32_t i = 0; i < p_uniforms.size(); i++) {
			if (p_uniforms[i].binding == ud.rd_binding) {
				bound = &p_uniforms[i];
				break;
			}
		}

		// Handle immutable samplers embedded on the shader if not passed in p_uniforms.
		const ImmutableSampler *imm_sampler = nullptr;
		if ((!bound || bound->immutable_sampler) && expected_type == UNIFORM_TYPE_SAMPLER) {
			for (int64_t k = 0; k < shader->immutable_samplers.size(); k++) {
				if (shader->immutable_samplers[k].binding == ud.rd_binding) {
					imm_sampler = &shader->immutable_samplers[k];
					break;
				}
			}
		}

		if (!bound && !imm_sampler) {
			uniform_set_free(UniformSetID(uset));
			ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: missing binding %d in uniform set %d for shader '%s'.", ud.rd_binding, p_set_index, shader->source_name));
		}

		UniformSet::Binding b;
		b.type = expected_type;
		b.rd_binding = ud.rd_binding;
		b.wgpu_binding = ud.wgpu_binding;
		b.binding_count = ud.binding_count;
		b.depth_alias_binding = ud.depth_alias_binding;

		switch (expected_type) {
			case UNIFORM_TYPE_UNIFORM_BUFFER:
			case UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
			case UNIFORM_TYPE_STORAGE_BUFFER:
			case UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC: {
				if (bound->ids.is_empty() || !bound->ids[0].id) {
					uniform_set_free(UniformSetID(uset));
					ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: null buffer for set %d binding %d in shader '%s'.", p_set_index, ud.rd_binding, shader->source_name));
				}
				Buffer *buf = reinterpret_cast<Buffer *>(uintptr_t(bound->ids[0].id));
				const bool is_dyn_uniform = (expected_type == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC || expected_type == UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC);
				if (is_dyn_uniform && !buf->is_dynamic()) {
					uniform_set_free(UniformSetID(uset));
					ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: buffer without BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT bound to dynamic binding %d in set %d.", ud.rd_binding, p_set_index));
				}
				if (!is_dyn_uniform && buf->is_dynamic()) {
					uniform_set_free(UniformSetID(uset));
					ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: persistent dynamic buffer bound to non-dynamic binding %d in set %d.", ud.rd_binding, p_set_index));
				}
				if (ud.writable && !is_dyn_uniform) {
					// WebGPU forbids one buffer in two writable slots of a group (Godot does it with
					// placeholders, e.g. particles' unused emission buffer), so later slots get a stand-in
					// for shaders that write both.
					for (const UniformSet::Binding &prev : uset->bindings) {
						if (prev.type == UNIFORM_TYPE_STORAGE_BUFFER && prev.writable && prev.buffer == buf) {
							b.stand_in = reinterpret_cast<Buffer *>(buffer_create(buf->size, BUFFER_USAGE_STORAGE_BIT, MEMORY_ALLOCATION_TYPE_GPU, 0).id);
							if (!b.stand_in) {
								uniform_set_free(UniformSetID(uset));
								return UniformSetID();
							}
							uset->owned_buffers.push_back(b.stand_in);
							break;
						}
					}
				}
				b.writable = ud.writable;
				b.buffer = buf;
				if (is_dyn_uniform) {
					uset->dynamic_buffers.push_back(buf);
				}
			} break;

			case UNIFORM_TYPE_SAMPLER: {
				const LocalVector<ID> &ids = imm_sampler ? imm_sampler->ids : bound->ids;
				if (ids.is_empty() || !ids[0].id) {
					uniform_set_free(UniformSetID(uset));
					ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: null sampler for set %d binding %d in shader '%s'.", p_set_index, ud.rd_binding, shader->source_name));
				}
				const uint32_t count = MAX(1U, ud.binding_count);
				b.sampler_offset = uset->samplers.size();
				b.sampler_count = count;
				Sampler *first_sampler = reinterpret_cast<Sampler *>(uintptr_t(ids[0].id));
				for (uint32_t j = 0; j < count; j++) {
					Sampler *samp = first_sampler;
					if (j < ids.size() && ids[j].id) {
						samp = reinterpret_cast<Sampler *>(uintptr_t(ids[j].id));
					}
					uset->samplers.push_back(samp);
				}
			} break;

			case UNIFORM_TYPE_TEXTURE:
			case UNIFORM_TYPE_IMAGE:
			case UNIFORM_TYPE_INPUT_ATTACHMENT: {
				if (bound->ids.is_empty() || !bound->ids[0].id) {
					uniform_set_free(UniformSetID(uset));
					ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: null texture for set %d binding %d in shader '%s'.", p_set_index, ud.rd_binding, shader->source_name));
				}
				const uint32_t count = MAX(1U, ud.binding_count);
				b.texture_offset = uset->textures.size();
				b.texture_count = count;
				Texture *first_texture = reinterpret_cast<Texture *>(uintptr_t(bound->ids[0].id));
				for (uint32_t j = 0; j < count; j++) {
					Texture *tex = first_texture;
					if (j < bound->ids.size() && bound->ids[j].id) {
						tex = reinterpret_cast<Texture *>(uintptr_t(bound->ids[j].id));
					}
					uset->textures.push_back(tex);
				}
			} break;

			case UNIFORM_TYPE_SAMPLER_WITH_TEXTURE: {
				if (bound->ids.size() < 2 || !bound->ids[0].id || !bound->ids[1].id) {
					uniform_set_free(UniformSetID(uset));
					ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: invalid sampler+texture pair for set %d binding %d in shader '%s'.", p_set_index, ud.rd_binding, shader->source_name));
				}
				// RD packs SAMPLER_WITH_TEXTURE as alternating [sampler_0, texture_0, sampler_1, texture_1, ...].
				const uint32_t count = MAX(1U, ud.binding_count / 2U);
				const uint32_t provided_pairs = bound->ids.size() / 2U;
				b.sampler_offset = uset->samplers.size();
				b.sampler_count = count;
				b.texture_offset = uset->textures.size();
				b.texture_count = count;
				Sampler *first_sampler = reinterpret_cast<Sampler *>(uintptr_t(bound->ids[0].id));
				Texture *first_texture = reinterpret_cast<Texture *>(uintptr_t(bound->ids[1].id));
				for (uint32_t j = 0; j < count; j++) {
					Sampler *samp = first_sampler;
					Texture *tex = first_texture;
					if (j < provided_pairs) {
						if (bound->ids[j * 2U + 0U].id) {
							samp = reinterpret_cast<Sampler *>(uintptr_t(bound->ids[j * 2U + 0U].id));
						}
						if (bound->ids[j * 2U + 1U].id) {
							tex = reinterpret_cast<Texture *>(uintptr_t(bound->ids[j * 2U + 1U].id));
						}
					}
					uset->samplers.push_back(samp);
					uset->textures.push_back(tex);
				}
			} break;

			default: {
				uniform_set_free(UniformSetID(uset));
				ERR_FAIL_V_MSG(UniformSetID(), vformat("WebGPU: unsupported uniform type %d in uniform_set_create.", int(expected_type)));
			}
		}

		for (uint32_t j = 0; j < b.texture_count; j++) {
			Texture *tex = uset->textures[b.texture_offset + j];
			if (_binding_uses_filterable_float_copy(shader, p_set_index, b.wgpu_binding + j, tex) &&
					(tex->view_dim == WGPUTextureViewDimension_1D || tex->format.samples != TEXTURE_SAMPLES_1)) {
				uniform_set_free(UniformSetID(uset));
				ERR_FAIL_V_MSG(UniformSetID(), "WebGPU: filtering a 1D or multisampled float32 texture requires float32-filterable.");
			}
			if (tex->swizzled_copy || _wgpu_format_has_depth(tex->wgpu_format) || _needs_filterable_float_copy(tex)) {
				uset->copied_bindings.push_back({ b.wgpu_binding + j, tex });
				if (b.depth_alias_binding != UINT32_MAX) {
					uset->copied_bindings.push_back({ b.depth_alias_binding, tex });
				}
			}
		}
		uset->bindings.push_back(b);
	}

	return UniformSetID(uset);
}

WGPUBindGroup RenderingDeviceDriverWebGPU::_get_empty_bind_group() {
	ERR_FAIL_NULL_V(device, nullptr);
	if (empty_bind_group) {
		return empty_bind_group;
	}

	WGPUBindGroupLayoutDescriptor bgl_desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
	bgl_desc.entryCount = 0;
	bgl_desc.entries = nullptr;
	empty_bind_group_layout = wgpuDeviceCreateBindGroupLayout(device, &bgl_desc);
	ERR_FAIL_NULL_V_MSG(empty_bind_group_layout, nullptr, "WebGPU: failed to create shared empty bind group layout.");

	WGPUBindGroupDescriptor bg_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
	bg_desc.layout = empty_bind_group_layout;
	bg_desc.entryCount = 0;
	bg_desc.entries = nullptr;
	empty_bind_group = wgpuDeviceCreateBindGroup(device, &bg_desc);
	ERR_FAIL_NULL_V_MSG(empty_bind_group, nullptr, "WebGPU: failed to create shared empty bind group.");
	return empty_bind_group;
}

/***********************/
/**** BUFFER IMAGES ****/
/***********************/

// WebGPU has no atomic operations on textures, and reads and writes in one shader only in some
// formats. The translator emits the other storage images as storage buffers, so the contents move
// there for the pass and back after it.

RenderingDeviceDriverWebGPU::BufferImage *RenderingDeviceDriverWebGPU::_buffer_image_get(Texture *p_tex) {
	// Pass collection runs before bind-group validation can reject a failed deferred texture.
	ERR_FAIL_NULL_V(p_tex->tex, nullptr);

	for (BufferImage *image : buffer_images) {
		if (image->source == p_tex) {
			return image;
		}
	}
	const uint32_t texel_size = _storage_texel_size(p_tex->wgpu_format);
	ERR_FAIL_COND_V_MSG(!texel_size, nullptr, vformat("WebGPU: unsupported storage image format %d.", p_tex->format.format));

	const bool is_3d = p_tex->view_dim == WGPUTextureViewDimension_3D;
	BufferImage *image = memnew(BufferImage);
	image->source = p_tex;
	image->extent.width = MAX(1U, wgpuTextureGetWidth(p_tex->tex) >> p_tex->base_mip);
	image->extent.height = MAX(1U, wgpuTextureGetHeight(p_tex->tex) >> p_tex->base_mip);
	image->extent.depthOrArrayLayers = is_3d ? MAX(1U, wgpuTextureGetDepthOrArrayLayers(p_tex->tex) >> p_tex->base_mip) : p_tex->layer_count;
	image->bytes_per_row = STEPIFY(image->extent.width * texel_size, 256U);
	image->size = WEBGPU_BUFFER_IMAGE_TEXEL_OFFSET + uint64_t(image->bytes_per_row) * image->extent.height * image->extent.depthOrArrayLayers;

	WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
	desc.usage = WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
	desc.size = image->size;
	image->buffer = wgpuDeviceCreateBuffer(device, &desc);
	if (!image->buffer) {
		memdelete(image);
		ERR_FAIL_V_MSG(nullptr, "WebGPU: could not create the buffer for a storage image.");
	}
	const uint32_t header[4] = { image->extent.width, image->extent.height, image->extent.depthOrArrayLayers, image->bytes_per_row / texel_size };
	wgpuQueueWriteBuffer(context_driver->wgpu_queue(), image->buffer, 0, header, sizeof(header));
	buffer_images.push_back(image);
	return image;
}

// Adds the images that the shader uses as buffers to the pass.
void RenderingDeviceDriverWebGPU::_buffer_images_collect(ReplayState &r_state, const Shader *p_shader, const UniformSet *const *p_sets) {
	for (uint32_t g = 0; (p_shader->buffer_image_group_mask >> g) != 0; g++) {
		const UniformSet *uset = p_sets[g];
		if ((p_shader->buffer_image_group_mask & (1U << g)) == 0 || !uset) {
			continue;
		}
		for (const UniformSet::Binding &b : uset->bindings) {
			for (uint32_t i = 0; b.type == UNIFORM_TYPE_IMAGE && i < b.texture_count; i++) {
				if (!_bitset_test(p_shader->buffer_image_bindings[g], b.wgpu_binding + i)) {
					continue;
				}
				Texture *texture = uset->textures[b.texture_offset + i];
				bool matches = true;
				for (const auto &ud : p_shader->manifest.uniform_sets[g]) {
					// The shader packs the texels itself, in the declared format.
					if (ud.wgpu_binding == b.wgpu_binding && _format_to_wgpu(DataFormat(ud.storage_format)) != _format_to_wgpu(texture->view_format)) {
						ERR_PRINT(vformat("WebGPU: shader '%s' declares the storage image at set %d binding %d as %s, which cannot access a texture of format %s.", p_shader->name, g, ud.rd_binding, FORMAT_NAMES[ud.storage_format], FORMAT_NAMES[texture->view_format]));
						matches = false;
					}
				}
				if (!matches) {
					continue;
				}
				BufferImage *image = _buffer_image_get(texture);
				if (image && !r_state.buffer_images.has(image)) {
					r_state.buffer_images.push_back(image);
				}
			}
		}
	}
}

bool RenderingDeviceDriverWebGPU::_needs_filterable_float_copy(const Texture *p_tex) const {
	if (features.float32_filterable) {
		return false;
	}
	return p_tex->wgpu_format == WGPUTextureFormat_R32Float ||
			p_tex->wgpu_format == WGPUTextureFormat_RG32Float ||
			p_tex->wgpu_format == WGPUTextureFormat_RGBA32Float;
}

bool RenderingDeviceDriverWebGPU::_binding_uses_filterable_float_copy(const Shader *p_shader, uint32_t p_group, uint32_t p_binding, const Texture *p_tex) const {
	return _needs_filterable_float_copy(p_tex) && _bitset_test(p_shader->float_texture_bindings[p_group], p_binding);
}

bool RenderingDeviceDriverWebGPU::_binding_uses_sampled_copy(const Shader *p_shader, uint32_t p_group, uint32_t p_binding, const Texture *p_tex) const {
	if (_binding_uses_filterable_float_copy(p_shader, p_group, p_binding, p_tex)) {
		return true;
	}
	if (p_tex->swizzled_copy) {
		return p_tex->reads_swizzled_copy() && _bitset_test(p_shader->swizzled_texture_bindings[p_group], p_binding);
	}
	return _wgpu_format_has_depth(p_tex->wgpu_format) && _bitset_test(p_shader->float_texture_bindings[p_group], p_binding);
}

// Collects the outdated sampled copies that a draw or dispatch with this state can read.
void RenderingDeviceDriverWebGPU::_request_sampled_copies(const Pipeline *p_pipeline, const UniformSet *const *p_sets, const LocalVector<uint8_t> &p_push_constants) {
	const Shader *shader = p_pipeline->shader;
	auto is_read = [&](uint32_t p_group, const UniformSet::CopiedBinding &p_copy) {
		const uint32_t p_binding = p_copy.binding;
		if (!_binding_uses_sampled_copy(shader, p_group, p_binding, p_copy.texture)) {
			return false;
		}
		for (uint32_t i = 0; i < shader->conditional_aliases.size(); i++) {
			const Shader::ConditionalAlias &alias = shader->conditional_aliases[i];
			if (alias.group != p_group || alias.binding != p_binding) {
				continue;
			}
			if (alias.condition.source == WEBGPU_CONDITION_PUSH_CONSTANT && alias.condition.index + sizeof(uint32_t) <= p_push_constants.size()) {
				uint32_t word;
				memcpy(&word, p_push_constants.ptr() + alias.condition.index, sizeof(uint32_t));
				return (word & alias.condition.mask) != 0;
			}
			return (p_pipeline->unread_alias_mask & (1U << i)) == 0;
		}
		return true;
	};

	const uint32_t set_count = MIN(uint32_t(shader->manifest.uniform_sets.size()), ReplayState::MAX_BIND_GROUPS);
	for (uint32_t g = 0; g < set_count; g++) {
		if (!p_sets[g]) {
			continue;
		}
		for (const UniformSet::CopiedBinding &binding : p_sets[g]->copied_bindings) {
			if (!is_read(g, binding)) {
				continue;
			}
			SampledCopy *copy = _sampled_copy_get(binding.texture, _binding_uses_filterable_float_copy(shader, g, binding.binding, binding.texture));
			if (!copy) {
				continue;
			}
			// External producers can write between submissions without notifying RD.
			const Texture *owner = copy->source->owner ? copy->source->owner : copy->source;
			if (copy->dirty || (owner->is_external && copy->refresh_generation != submitted_generation + 1)) {
				copy->refresh_generation = submitted_generation + 1;
				copy->dirty = false;
				pending_sampled_copies.push_back(copy);
			}
		}
		if (storage_copy_count && !shader->writable_image_bindings[g].is_empty()) {
			for (const UniformSet::Binding &b : p_sets[g]->bindings) {
				for (uint32_t i = 0; b.type == UNIFORM_TYPE_IMAGE && i < b.texture_count; i++) {
					if (_bitset_test(shader->writable_image_bindings[g], b.wgpu_binding + i)) {
						_mark_sampled_copies_dirty(p_sets[g]->textures[b.texture_offset + i]);
					}
				}
			}
		}
	}
}

void RenderingDeviceDriverWebGPU::_buffer_images_copy(ReplayState &r_state, bool p_to_buffer) {
	for (BufferImage *image : r_state.buffer_images) {
		if (image->in_buffer == p_to_buffer) {
			continue;
		}
		image->in_buffer = p_to_buffer;
		Texture *source = image->source;
		_mark_texture_used(source);

		WGPUTexelCopyBufferInfo buf_info = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
		buf_info.buffer = image->buffer;
		buf_info.layout.offset = WEBGPU_BUFFER_IMAGE_TEXEL_OFFSET;
		buf_info.layout.bytesPerRow = image->bytes_per_row;
		buf_info.layout.rowsPerImage = image->extent.height;
		WGPUTexelCopyTextureInfo tex_info = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
		tex_info.texture = source->tex;
		tex_info.mipLevel = source->base_mip;
		tex_info.origin.z = source->view_dim == WGPUTextureViewDimension_3D ? 0 : source->base_layer;
		if (p_to_buffer) {
			wgpuCommandEncoderCopyTextureToBuffer(r_state.encoder, &tex_info, &buf_info, &image->extent);
		} else {
			wgpuCommandEncoderCopyBufferToTexture(r_state.encoder, &buf_info, &tex_info, &image->extent);
		}
	}
}

void RenderingDeviceDriverWebGPU::_free_buffer_image(Texture *p_tex) {
	// Freeing an owner also frees the buffers of its views.
	for (uint32_t i = 0; i < buffer_images.size();) {
		BufferImage *image = buffer_images[i];
		if (image->source != p_tex && (p_tex->owner || image->source->tex != p_tex->tex)) {
			i++;
			continue;
		}
		_retire_resource(RetiredResource::KIND_BUFFER, image->buffer, MAX(p_tex->last_use_generation, image->source->last_use_generation));
		memdelete(image);
		buffer_images.remove_at_unordered(i);
	}
}

WGPUBindGroup RenderingDeviceDriverWebGPU::_uniform_set_get_bind_group(UniformSet *p_set, const Shader *p_shader, uint32_t p_group, const LocalVector<uint32_t> &p_dynamic_slices, const PushBindingInfo *p_push, bool *r_retire_after_submit) {
	if (r_retire_after_submit) {
		*r_retire_after_submit = false;
	}
	ERR_FAIL_NULL_V(p_set, nullptr);
	ERR_FAIL_NULL_V(p_shader, nullptr);
	ERR_FAIL_NULL_V(device, nullptr);
	ERR_FAIL_COND_V(p_group >= p_shader->bind_group_layouts.size(), nullptr);

	WGPUBindGroupLayout layout = p_shader->bind_group_layouts[p_group];
	ERR_FAIL_NULL_V(layout, nullptr);
	const LocalVector<uint64_t> &omitted = p_shader->omitted_bindings[p_group];
	auto in_layout = [&](uint32_t p_binding) {
		return !_bitset_test(omitted, p_binding);
	};
	// A filterable float slot may read a copy instead of the underlying texture.
	const LocalVector<uint64_t> &flat_slots = p_shader->flat_texture_bindings[p_group];
	auto uses_copy = [&](const Texture *p_tex, uint32_t p_binding) {
		return _binding_uses_sampled_copy(p_shader, p_group, p_binding, p_tex);
	};
	auto texture_view_for = [&](Texture *p_tex, uint32_t p_binding) {
		const bool flat = p_tex->view_dim == WGPUTextureViewDimension_2DArray && _bitset_test(flat_slots, p_binding);
		if (uses_copy(p_tex, p_binding)) {
			SampledCopy *copy = _binding_uses_filterable_float_copy(p_shader, p_group, p_binding, p_tex) ? p_tex->filterable_copy : p_tex->sampled_copy;
			if (!copy) {
				return _sampled_placeholder_view(flat ? WGPUTextureViewDimension_2D : p_tex->view_dim);
			}
			if (!flat) {
				return copy->view;
			}
			if (!copy->flat_view) {
				WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
				vd.dimension = WGPUTextureViewDimension_2D;
				vd.arrayLayerCount = 1;
				copy->flat_view = wgpuTextureCreateView(copy->tex, &vd);
			}
			return copy->flat_view;
		}
		if (flat) {
			if (!p_tex->flat_view) {
				p_tex->flat_view = _create_layer_view(p_tex, 0, p_tex->mip_count, true);
			}
			return p_tex->flat_view;
		}
		if (_wgpu_format_has_stencil(p_tex->wgpu_format) && _wgpu_format_has_depth(p_tex->wgpu_format)) {
			// Sampling sees one aspect; attachments keep the all-aspect view.
			if (!p_tex->depth_view) {
				WGPUTextureViewDescriptor vd = WGPU_TEXTURE_VIEW_DESCRIPTOR_INIT;
				vd.dimension = p_tex->view_dim;
				vd.aspect = WGPUTextureAspect_DepthOnly;
				vd.baseMipLevel = p_tex->base_mip;
				vd.mipLevelCount = p_tex->mip_count;
				vd.baseArrayLayer = p_tex->base_layer;
				vd.arrayLayerCount = p_tex->layer_count;
				p_tex->depth_view = p_tex->create_sampled_view(p_tex->tex, vd);
			}
			return p_tex->depth_view;
		}
		return p_tex->view;
	};

	const bool with_push = (p_push != nullptr && p_push->enabled);
	if (with_push) {
		ERR_FAIL_NULL_V(p_push->buffer, nullptr);
	}

	// Build the physical resource key and WGPUBindGroupEntry list.
	// If any dynamic buffer fell back to static (Shader::has_dynamic_offset() is false),
	// its per-frame slice offset is baked into the bind group and included in the key.
	auto get_static_slice = [&](uint32_t p_index, uint32_t p_dynamic_index) {
		if (p_shader->has_dynamic_offset(p_group, p_index)) {
			return 0U;
		}
		const Buffer *buffer = p_set->bindings[p_index].buffer;
		const uint32_t slice = p_dynamic_index < p_dynamic_slices.size() ? p_dynamic_slices[p_dynamic_index] : buffer->slice;
		return slice % MAX(1U, buffer->slice_count);
	};
	LocalVector<uint64_t> &key = resource_key_scratch;
	key.clear();
	key.reserve(p_set->bindings.size() * 3U + (with_push ? 4U : 0U));

	// Layouts contain only visible entries. Distinguish omitted slots from undeclared ones.
	key.push_back(omitted.size());
	for (uint64_t word : omitted) {
		key.push_back(word);
	}
	key.push_back(with_push);

	const uint32_t slot_count = MAX(1U, frame_count);
	uint32_t cache_slice = with_push ? (current_frame_slot % slot_count) : 0U;
	uint32_t dynamic_index = 0;
	for (uint32_t i = 0; i < p_set->bindings.size(); i++) {
		const UniformSet::Binding &b = p_set->bindings[i];

		switch (b.type) {
			case UNIFORM_TYPE_UNIFORM_BUFFER:
			case UNIFORM_TYPE_STORAGE_BUFFER: {
				ERR_FAIL_NULL_V(b.buffer, nullptr);
				ERR_FAIL_NULL_V(b.buffer->gpu, nullptr);
				key.push_back(uint64_t(uintptr_t(b.buffer->gpu)));
				key.push_back(0ULL);
				key.push_back(b.buffer->alloc_size);
			} break;

			case UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
			case UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC: {
				ERR_FAIL_NULL_V(b.buffer, nullptr);
				ERR_FAIL_NULL_V(b.buffer->gpu, nullptr);
				const uint32_t slice = get_static_slice(i, dynamic_index++);
				cache_slice = cache_slice * slot_count + slice;
				const uint64_t offset = uint64_t(slice) * b.buffer->slice_stride;
				const uint64_t size = b.buffer->slice_stride;
				key.push_back(uint64_t(uintptr_t(b.buffer->gpu)));
				key.push_back(offset);
				key.push_back(size);
				key.push_back(p_shader->has_dynamic_offset(p_group, i)); // Slice 0 has the same offset either way.
			} break;

			case UNIFORM_TYPE_SAMPLER: {
				for (uint32_t j = 0; j < b.sampler_count; j++) {
					Sampler *samp = p_set->samplers[b.sampler_offset + j];
					ERR_FAIL_NULL_V(samp, nullptr);
					key.push_back(uint64_t(uintptr_t(samp->sampler)));
				}
			} break;

			case UNIFORM_TYPE_TEXTURE:
			case UNIFORM_TYPE_IMAGE:
			case UNIFORM_TYPE_INPUT_ATTACHMENT: {
				for (uint32_t j = 0; j < b.texture_count; j++) {
					Texture *tex = p_set->textures[b.texture_offset + j];
					ERR_FAIL_NULL_V(tex, nullptr);
					ERR_FAIL_NULL_V(tex->view, nullptr);
					key.push_back(uint64_t(uintptr_t(tex->view)));
				}
			} break;

			case UNIFORM_TYPE_SAMPLER_WITH_TEXTURE: {
				for (uint32_t j = 0; j < b.texture_count; j++) {
					Texture *tex = p_set->textures[b.texture_offset + j];
					ERR_FAIL_NULL_V(tex, nullptr);
					ERR_FAIL_NULL_V(tex->view, nullptr);
					key.push_back(uint64_t(uintptr_t(tex->view)));
				}
				for (uint32_t j = 0; j < b.sampler_count; j++) {
					Sampler *samp = p_set->samplers[b.sampler_offset + j];
					ERR_FAIL_NULL_V(samp, nullptr);
					key.push_back(uint64_t(uintptr_t(samp->sampler)));
				}
			} break;

			default:
				ERR_FAIL_V(nullptr);
		}
	}

	for (const UniformSet::CopiedBinding &binding : p_set->copied_bindings) {
		if (uses_copy(binding.texture, binding.binding)) {
			key.push_back(uint64_t(uintptr_t(texture_view_for(binding.texture, binding.binding))));
		}
	}

	if (with_push) {
		key.push_back(p_push->ring_id);
		key.push_back(uint64_t(uintptr_t(p_push->buffer)));
		key.push_back((uint64_t(p_push->binding) << 32) | uint64_t(p_push->size));
		key.push_back(p_push->dynamic_offset ? 0ULL : uint64_t(p_push->offset));
	}

	const bool is_transient = with_push && !p_push->dynamic_offset;

	// Mark referenced resources as used by the upcoming submission.
	auto mark_all_used = [&]() {
		if (p_set->resources_marked_batch == replay_batch) {
			return;
		}
		p_set->resources_marked_batch = replay_batch;
		_mark_used(p_set);
		if (p_set->shader) {
			_mark_used(p_set->shader);
		}
		for (uint32_t i = 0; i < p_set->bindings.size(); i++) {
			const UniformSet::Binding &b = p_set->bindings[i];
			if (b.buffer) {
				_mark_used(b.buffer);
			}
			if (b.stand_in) {
				_mark_used(b.stand_in);
			}
		}
		for (uint32_t i = 0; i < p_set->textures.size(); i++) {
			Texture *tex = p_set->textures[i];
			if (tex) {
				_mark_used(tex);
				if (tex->owner) {
					_mark_used(tex->owner);
				}
				// A queue write that clears this texture later in the submission must not run
				// before this draw or dispatch.
				_record_texture_used_in_batch(tex);
			}
		}
		for (uint32_t i = 0; i < p_set->samplers.size(); i++) {
			if (p_set->samplers[i]) {
				_mark_used(p_set->samplers[i]);
			}
		}
	};

	// Fast path: cache hit.
	int stale_slot = -1;
	if (!is_transient) {
		for (uint32_t i = 0; i < p_set->cached_groups.size(); i++) {
			UniformSet::CachedBindGroup &entry = p_set->cached_groups[i];
			if (entry.layout == layout && entry.frame_slice == cache_slice) {
				if (_resource_keys_equal(entry.resource_key, key)) {
					entry.last_use_generation = submitted_generation + 1;
					entry.lru_stamp = ++p_set->cache_lru_counter;
					mark_all_used();
					return entry.bind_group;
				}
				stale_slot = int(i);
			}
		}
	}

	// Cache miss: build the WGPUBindGroup.
	LocalVector<WGPUBindGroupEntry> bg_entries;
	bg_entries.reserve(p_set->bindings.size() * 2U + (with_push ? 1U : 0U));
	// A sampler made on another thread has a wrapper even if its creation failed. That only matters in
	// a slot of the layout. Checked here because a group without the sampler never enters the cache.
	auto add_sampler = [&](uint32_t p_binding, const Sampler *p_sampler) {
		if (!in_layout(p_binding)) {
			return true;
		}
		if (!p_sampler->sampler) {
			ERR_PRINT_ONCE("WebGPU: skipping draws and dispatches that use a sampler that could not be created."); // Not in every frame.
			return false;
		}
		WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
		e.binding = p_binding;
		e.sampler = p_sampler->sampler;
		bg_entries.push_back(e);
		return true;
	};

	dynamic_index = 0;
	for (uint32_t i = 0; i < p_set->bindings.size(); i++) {
		const UniformSet::Binding &b = p_set->bindings[i];
		switch (b.type) {
			case UNIFORM_TYPE_UNIFORM_BUFFER:
			case UNIFORM_TYPE_STORAGE_BUFFER: {
				const Buffer *buffer = b.buffer;
				const Vector<RenderingShaderContainerWebGPU::UniformData> &uniforms = p_shader->manifest.uniform_sets[p_group];
				if (b.stand_in && uniforms[i].layout_writable) {
					for (uint32_t j = 0; j < i; j++) {
						const UniformSet::Binding &prev = p_set->bindings[j];
						if (prev.type == UNIFORM_TYPE_STORAGE_BUFFER && prev.buffer == buffer && uniforms[j].layout_writable && in_layout(prev.wgpu_binding)) {
							buffer = b.stand_in;
							break;
						}
					}
				}
				WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
				e.binding = b.wgpu_binding;
				e.buffer = buffer->gpu;
				e.offset = 0;
				e.size = buffer->alloc_size;
				if (in_layout(e.binding)) {
					bg_entries.push_back(e);
				}
			} break;

			case UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
			case UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC: {
				const uint32_t slice = get_static_slice(i, dynamic_index++);
				WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
				e.binding = b.wgpu_binding;
				e.buffer = b.buffer->gpu;
				e.offset = uint64_t(slice) * b.buffer->slice_stride;
				e.size = b.buffer->slice_stride;
				if (in_layout(e.binding)) {
					bg_entries.push_back(e);
				}
			} break;

			case UNIFORM_TYPE_SAMPLER: {
				for (uint32_t j = 0; j < b.sampler_count; j++) {
					if (!add_sampler(b.wgpu_binding + j, p_set->samplers[b.sampler_offset + j])) {
						return nullptr;
					}
				}
			} break;

			case UNIFORM_TYPE_TEXTURE:
			case UNIFORM_TYPE_IMAGE:
			case UNIFORM_TYPE_INPUT_ATTACHMENT: {
				for (uint32_t j = 0; j < b.texture_count; j++) {
					WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
					e.binding = b.wgpu_binding + j;
					if (_bitset_test(p_shader->buffer_image_bindings[p_group], e.binding)) {
						const BufferImage *image = _buffer_image_get(p_set->textures[b.texture_offset + j]);
						ERR_FAIL_NULL_V(image, nullptr);
						e.buffer = image->buffer;
						e.size = image->size;
					} else {
						e.textureView = texture_view_for(p_set->textures[b.texture_offset + j], e.binding);
					}
					if (in_layout(e.binding)) {
						bg_entries.push_back(e);
					}
				}
				if (b.depth_alias_binding != UINT32_MAX && b.texture_count == 1 && in_layout(b.depth_alias_binding)) {
					WGPUBindGroupEntry e = WGPU_BIND_GROUP_ENTRY_INIT;
					e.binding = b.depth_alias_binding;
					e.textureView = texture_view_for(p_set->textures[b.texture_offset], e.binding);
					bg_entries.push_back(e);
				}
			} break;

			case UNIFORM_TYPE_SAMPLER_WITH_TEXTURE: {
				for (uint32_t j = 0; j < b.texture_count; j++) {
					WGPUBindGroupEntry tex_e = WGPU_BIND_GROUP_ENTRY_INIT;
					tex_e.binding = b.wgpu_binding + j;
					tex_e.textureView = texture_view_for(p_set->textures[b.texture_offset + j], tex_e.binding);
					if (in_layout(tex_e.binding)) {
						bg_entries.push_back(tex_e);
					}
				}
				for (uint32_t j = 0; j < b.sampler_count; j++) {
					if (!add_sampler(b.wgpu_binding + b.texture_count + j, p_set->samplers[b.sampler_offset + j])) {
						return nullptr;
					}
				}
			} break;

			default:
				ERR_FAIL_V(nullptr);
		}
	}

	if (with_push) {
		WGPUBindGroupEntry pc_e = WGPU_BIND_GROUP_ENTRY_INIT;
		pc_e.binding = p_push->binding;
		pc_e.buffer = p_push->buffer;
		pc_e.offset = p_push->dynamic_offset ? 0ULL : uint64_t(p_push->offset);
		pc_e.size = p_push->size;
		bg_entries.push_back(pc_e);
	}

	WGPUBindGroupDescriptor bg_desc = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
	bg_desc.layout = layout;
	bg_desc.entryCount = bg_entries.size();
	bg_desc.entries = bg_entries.is_empty() ? nullptr : bg_entries.ptr();

	WGPUBindGroup bg = wgpuDeviceCreateBindGroup(device, &bg_desc);
	ERR_FAIL_NULL_V_MSG(bg, nullptr, "WebGPU: wgpuDeviceCreateBindGroup failed.");

	if (is_transient) {
		if (r_retire_after_submit) {
			*r_retire_after_submit = true;
		}
		mark_all_used();
		return bg;
	}

	static constexpr uint32_t MAX_CACHED_BIND_GROUPS = 16;
	const uint64_t stamp = ++p_set->cache_lru_counter;

	if (stale_slot >= 0) {
		UniformSet::CachedBindGroup &entry = p_set->cached_groups[stale_slot];
		_retire_resource(RetiredResource::KIND_BIND_GROUP, entry.bind_group, entry.last_use_generation);
		entry.bind_group = bg;
		entry.layout = layout;
		entry.frame_slice = cache_slice;
		entry.resource_key = key;
		entry.last_use_generation = submitted_generation + 1;
		entry.lru_stamp = stamp;
	} else if (p_set->cached_groups.size() >= MAX_CACHED_BIND_GROUPS) {
		uint32_t lru_idx = 0;
		uint64_t min_stamp = p_set->cached_groups[0].lru_stamp;
		for (uint32_t i = 1; i < p_set->cached_groups.size(); i++) {
			if (p_set->cached_groups[i].lru_stamp < min_stamp) {
				min_stamp = p_set->cached_groups[i].lru_stamp;
				lru_idx = i;
			}
		}
		UniformSet::CachedBindGroup &entry = p_set->cached_groups[lru_idx];
		_retire_resource(RetiredResource::KIND_BIND_GROUP, entry.bind_group, entry.last_use_generation);
		wgpuBindGroupLayoutAddRef(layout);
		wgpuBindGroupLayoutRelease(entry.layout);
		entry.bind_group = bg;
		entry.layout = layout;
		entry.frame_slice = cache_slice;
		entry.resource_key = key;
		entry.last_use_generation = submitted_generation + 1;
		entry.lru_stamp = stamp;
	} else {
		UniformSet::CachedBindGroup entry;
		entry.bind_group = bg;
		wgpuBindGroupLayoutAddRef(layout);
		entry.layout = layout;
		entry.frame_slice = cache_slice;
		entry.resource_key = key;
		entry.last_use_generation = submitted_generation + 1;
		entry.lru_stamp = stamp;
		p_set->cached_groups.push_back(std::move(entry));
	}

	mark_all_used();
	return bg;
}

void RenderingDeviceDriverWebGPU::uniform_set_free(UniformSetID p_uniform_set) {
	_on_device([=] { _uniform_set_free(p_uniform_set); });
}

void RenderingDeviceDriverWebGPU::_uniform_set_free(UniformSetID p_uniform_set) {
	ERR_FAIL_COND(!p_uniform_set);
	UniformSet *uset = reinterpret_cast<UniformSet *>(uintptr_t(p_uniform_set.id));

	for (uint32_t i = 0; i < uset->cached_groups.size(); i++) {
		const UniformSet::CachedBindGroup &entry = uset->cached_groups[i];
		if (entry.bind_group) {
			_retire_resource(RetiredResource::KIND_BIND_GROUP, entry.bind_group, MAX(uset->last_use_generation, entry.last_use_generation));
		}
		wgpuBindGroupLayoutRelease(entry.layout);
	}
	uset->cached_groups.clear();
	for (Buffer *buf : uset->owned_buffers) {
		_buffer_free(BufferID(buf));
	}

	memdelete(uset);
}

bool RenderingDeviceDriverWebGPU::uniform_sets_have_linear_pools() const {
	return false;
}

uint32_t RenderingDeviceDriverWebGPU::uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const {
	uint32_t mask = 0U;
	uint32_t shift = 0U;

	for (uint32_t i = 0; i < p_set_count; i++) {
		if (!p_uniform_sets[i]) {
			continue;
		}
		const UniformSet *uset = reinterpret_cast<const UniformSet *>(uintptr_t(p_uniform_sets[i].id));
		for (uint32_t j = 0; j < uset->dynamic_buffers.size(); j++) {
			const Buffer *buf = uset->dynamic_buffers[j];
			if (shift < 32U) {
				mask |= uint32_t(buf->slice & 0xFU) << shift;
				shift += 4U;
			}
		}
	}

	return mask;
}
