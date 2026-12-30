/**************************************************************************/
/*  rendering_shader_container_webgpu.cpp                                 */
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

#include "rendering_shader_container_webgpu.h"

#include "spirv_to_wgsl.h"

#include "core/templates/hash_map.h"

#include <thirdparty/spirv-reflect/spirv_reflect.h>

#include <cstring>
#include <string>

static WebGPUTextureViewDim _spv_reflect_view_dim(const SpvReflectImageTraits &p_image) {
	switch (p_image.dim) {
		case SpvDim1D:
			return p_image.arrayed ? WEBGPU_VIEW_DIM_2D_ARRAY : WEBGPU_VIEW_DIM_1D;
		case SpvDim2D:
		case SpvDimSubpassData:
			return p_image.arrayed ? WEBGPU_VIEW_DIM_2D_ARRAY : WEBGPU_VIEW_DIM_2D;
		case SpvDim3D:
			return WEBGPU_VIEW_DIM_3D;
		case SpvDimCube:
			return p_image.arrayed ? WEBGPU_VIEW_DIM_CUBE_ARRAY : WEBGPU_VIEW_DIM_CUBE;
		default:
			return WEBGPU_VIEW_DIM_UNDEFINED;
	}
}

static WebGPUTextureSampleKind _spv_reflect_sample_kind(const SpvReflectDescriptorBinding &p_binding) {
	if (p_binding.type_description != nullptr) {
		const uint32_t flags = p_binding.type_description->type_flags;
		if (flags & SPV_REFLECT_TYPE_FLAG_INT) {
			return p_binding.type_description->traits.numeric.scalar.signedness ? WEBGPU_SAMPLE_KIND_SINT : WEBGPU_SAMPLE_KIND_UINT;
		}
	}
	return WEBGPU_SAMPLE_KIND_FLOAT;
}

static uint64_t _set_binding_key(uint32_t p_set, uint32_t p_binding) {
	return (uint64_t(p_set) << 32) | uint64_t(p_binding);
}

// RenderingShaderContainerWebGPU

uint32_t RenderingShaderContainerWebGPU::_format() const {
	return FORMAT_MAGIC;
}

uint32_t RenderingShaderContainerWebGPU::_format_version() const {
	return FORMAT_VERSION;
}

bool RenderingShaderContainerWebGPU::_set_code_from_spirv(const ReflectShader &p_shader) {
	const String name_str = String::utf8(shader_name.get_data(), shader_name.length());

	wgpu_header = HeaderData();
	wgpu_uniforms_data.clear();
	wgpu_uniforms_data.resize(reflection_binding_set_uniforms_data.size());
	wgpu_binding_stages.clear();

	WebGPUSpirvToWgslOptions options;

	struct UniformAccum {
		bool any_sampled = false;
		bool any_loaded = false;
		bool any_int = false;
		bool any_comparison_sampler = false;
		bool any_filtering_sampler = false;
		bool vertex_used = false;
		uint32_t depth_stages = 0;
		uint32_t non_depth_stages = 0;
		WebGPUTextureViewDim view_dim = WEBGPU_VIEW_DIM_UNDEFINED;
		WebGPUTextureSampleKind sample_kind = WEBGPU_SAMPLE_KIND_NONE;
		WebGPUStorageAccess storage_access = WEBGPU_STORAGE_ACCESS_NONE;
		bool multisampled = false;
		bool any_stage = false; // Set for storage images only.
	};
	LocalVector<UniformAccum> accums;
	accums.resize(reflection_binding_set_uniforms_data.size());

	HashMap<uint64_t, uint32_t> key_to_flat_index;

	if (p_shader.uniform_sets.size() > MAX_BIND_GROUPS) {
		ERR_FAIL_V_MSG(false, vformat("WebGPU: Shader '%s' uses %d uniform sets, exceeding the maximum of %d bind groups.", name_str, p_shader.uniform_sets.size(), MAX_BIND_GROUPS));
	}
	if (p_shader.has_multiview) {
		for (const ReflectSpecializationConstant &sc : p_shader.specialization_constants) {
			if (sc.constant_id == VIEW_INDEX_CONSTANT_ID) {
				ERR_FAIL_V_MSG(false, vformat("WebGPU: Shader '%s' uses gl_ViewIndex together with specialization constant %d, which is reserved for the view index.", name_str, VIEW_INDEX_CONSTANT_ID));
			}
		}
	}

	// Step 1: Dense binding allocation across all sets (union across stages).
	uint32_t flat_idx = 0;
	uint32_t set3_dense_binding_count = 0;
	uint32_t total_binding_stages = 0;
	LocalVector<uint32_t> group_binding_end;
	group_binding_end.resize(p_shader.uniform_sets.size());
	for (uint32_t set_idx = 0; set_idx < p_shader.uniform_sets.size(); set_idx++) {
		const ReflectDescriptorSet &set_uniforms = p_shader.uniform_sets[set_idx];
		uint32_t next_wgpu_binding = 0;

		for (uint32_t u_idx = 0; u_idx < set_uniforms.size(); u_idx++, flat_idx++) {
			const ReflectUniform &u = set_uniforms[u_idx];
			const SpvReflectDescriptorBinding &spv_b = u.get_spv_reflect();
			const String uname = (spv_b.name && spv_b.name[0] != '\0')
					? String::utf8(spv_b.name)
					: vformat("set %d binding %d", set_idx, u.binding);

			uint32_t array_length = 1;
			uint32_t binding_count = 0;

			switch (u.type) {
				case RDC::UNIFORM_TYPE_UNIFORM_BUFFER:
				case RDC::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
				case RDC::UNIFORM_TYPE_STORAGE_BUFFER:
				case RDC::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC:
					array_length = 1;
					binding_count = 1;
					break;
				case RDC::UNIFORM_TYPE_TEXTURE:
				case RDC::UNIFORM_TYPE_IMAGE:
				case RDC::UNIFORM_TYPE_SAMPLER:
				case RDC::UNIFORM_TYPE_INPUT_ATTACHMENT:
					array_length = MAX(1U, u.length);
					binding_count = array_length;
					break;
				case RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE:
					array_length = MAX(1U, u.length);
					binding_count = array_length * 2U;
					break;
				case RDC::UNIFORM_TYPE_TEXTURE_BUFFER:
				case RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE_BUFFER:
				case RDC::UNIFORM_TYPE_IMAGE_BUFFER:
					ERR_FAIL_V_MSG(false, vformat("WebGPU: Shader '%s' uniform '%s' (set %d, binding %d) uses texel/image buffer type %d, which is not supported yet.", name_str, uname, set_idx, u.binding, int(u.type)));
				default:
					ERR_FAIL_V_MSG(false, vformat("WebGPU: Shader '%s' uniform '%s' (set %d, binding %d) uses unsupported uniform type %d.", name_str, uname, set_idx, u.binding, int(u.type)));
			}

			UniformData &ud = wgpu_uniforms_data.ptrw()[flat_idx];
			ud = UniformData();
			ud.rd_type = uint32_t(u.type);
			ud.rd_binding = u.binding;
			ud.wgpu_binding = next_wgpu_binding;
			ud.binding_count = binding_count;
			ud.binding_stages_offset = total_binding_stages;
			ud.stages = uint32_t(u.stages);
			ud.writable = u.writable ? 1U : 0U;
			// WebGPU needs the format of storage images in the layout. The renderer leaves it out only for the output
			// of effects that write to a colour buffer.
			const RDC::DataFormat image_format = u.texture_format == RDC::DATA_FORMAT_MAX ? RDC::DATA_FORMAT_R16G16B16A16_SFLOAT : u.texture_format;
			ud.storage_format = uint32_t(image_format);

			// Seed fallback image traits from SPIRV-Reflect in case a binding is not referenced in WGSL.
			if (u.type == RDC::UNIFORM_TYPE_TEXTURE || u.type == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE ||
					u.type == RDC::UNIFORM_TYPE_IMAGE || u.type == RDC::UNIFORM_TYPE_INPUT_ATTACHMENT) {
				ud.view_dimension = uint32_t(_spv_reflect_view_dim(spv_b.image));
				ud.multisampled = spv_b.image.ms ? 1U : 0U;
				const bool non_readable = (spv_b.decoration_flags & SPV_REFLECT_DECORATION_NON_READABLE) != 0;
				const bool non_writable = (spv_b.decoration_flags & SPV_REFLECT_DECORATION_NON_WRITABLE) != 0;
				if (u.type != RDC::UNIFORM_TYPE_IMAGE || (non_writable && !non_readable)) {
					// The translator emits storage images that are only read as sampled textures.
					ud.sample_kind = uint32_t(_spv_reflect_sample_kind(spv_b));
				} else {
					ud.storage_access = uint32_t(non_readable && !non_writable ? WEBGPU_STORAGE_ACCESS_WRITE_ONLY : WEBGPU_STORAGE_ACCESS_READ_WRITE);
				}
			}
			if (u.type == RDC::UNIFORM_TYPE_SAMPLER || u.type == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
				ud.sampler_kind = uint32_t(WEBGPU_SAMPLER_KIND_FILTERING);
			}

			WebGPUBindingRemap rm;
			rm.rd_set = set_idx;
			rm.rd_binding = u.binding;
			rm.wgpu_group = set_idx;
			rm.wgpu_binding = next_wgpu_binding;
			rm.wgpu_sampler_binding = (u.type == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) ? (next_wgpu_binding + array_length) : UINT32_MAX;
			rm.array_length = array_length;
			options.remaps.push_back(rm);

			key_to_flat_index[_set_binding_key(set_idx, u.binding)] = flat_idx;
			next_wgpu_binding += binding_count;
			total_binding_stages += binding_count;
		}
		group_binding_end[set_idx] = next_wgpu_binding;
		if (set_idx == PUSH_CONSTANT_GROUP) {
			set3_dense_binding_count = next_wgpu_binding;
		}
	}

	wgpu_binding_stages.resize(total_binding_stages);
	if (total_binding_stages > 0) {
		memset(wgpu_binding_stages.ptrw(), 0, total_binding_stages * sizeof(uint32_t));
	}
	wgpu_header.total_binding_stages_count = total_binding_stages;

	// Step 2: Push constants share the last bind group (group 3).
	// If the shader has set 3, the push binding is appended after set 3's dense bindings;
	// otherwise group 3 is synthesised with the push binding at binding 0.
	if (p_shader.push_constant_size > 0) {
		wgpu_header.push_constant_group = PUSH_CONSTANT_GROUP;
		wgpu_header.push_constant_binding = (p_shader.uniform_sets.size() > PUSH_CONSTANT_GROUP) ? set3_dense_binding_count : 0U;
		wgpu_header.push_constant_size = STEPIFY(p_shader.push_constant_size, 16U);
		wgpu_header.push_constant_stages = uint32_t(p_shader.push_constant_stages);
		options.push_constant_group = wgpu_header.push_constant_group;
		options.push_constant_binding = wgpu_header.push_constant_binding;
	} else {
		wgpu_header.push_constant_group = UINT32_MAX;
		wgpu_header.push_constant_binding = 0;
		wgpu_header.push_constant_size = 0;
		wgpu_header.push_constant_stages = 0;
	}

	// Step 2b: Reserve a float alias binding after the group's other bindings for every single separate
	// texture. The translator uses it only for a depth texture that is also sampled without a comparison.
	for (uint32_t i = 0; i < options.remaps.size(); i++) {
		WebGPUBindingRemap &rm = options.remaps[i];
		if (RDC::UniformType(wgpu_uniforms_data[i].rd_type) != RDC::UNIFORM_TYPE_TEXTURE || rm.array_length != 1) {
			continue;
		}
		uint32_t &end = group_binding_end[rm.wgpu_group];
		if (rm.wgpu_group == PUSH_CONSTANT_GROUP && end == set3_dense_binding_count) {
			end++; // Kept for push constants even without any, so that sets work with shaders that have them.
		}
		rm.wgpu_depth_alias_binding = end++;
		// Recorded for every shader, so sets stay compatible; unused aliases have no stages and are omitted.
		wgpu_uniforms_data.ptrw()[i].depth_alias_binding = rm.wgpu_depth_alias_binding;
	}

	// Step 3: Translate each stage to WGSL and merge translator-observed resource usage.
	// Translate vertex stages first so storage buffers only become read-only in other stages
	// when the vertex stage actually uses them.
	const LocalVector<ReflectShaderStage> &stages = p_shader.shader_stages;
	shaders.resize(stages.size());
	uint32_t actual_push_constant_stages = 0;

	// Determine inter-stage varying locations packed in either vertex outputs or fragment inputs,
	// so both stages declare the same vec4 type for them.
	for (uint32_t i = 0; i < stages.size(); i++) {
		const RDC::ShaderStage stage = stages[i].shader_stage;
		if (stage != RDC::SHADER_STAGE_VERTEX && stage != RDC::SHADER_STAGE_FRAGMENT) {
			continue;
		}
		const Span<uint32_t> spirv = stages[i].spirv();
		LocalVector<uint32_t> stage_packed;
		String error;
		const Error err = webgpu_spirv_packed_locations(spirv.ptr(), spirv.size(), stage_packed, error);
		if (err != OK) {
			ERR_PRINT(vformat("WebGPU: Failed to inspect SPIR-V varyings for shader '%s' stage %s: %s", name_str, RDC::SHADER_STAGE_NAMES[stage], error));
			return false;
		}
		for (uint32_t j = 0; j < stage_packed.size(); j++) {
			const uint32_t loc = stage_packed[j];
			if (options.packed_locations.find(loc) == -1) {
				options.packed_locations.push_back(loc);
			}
		}
	}

	LocalVector<uint32_t> stage_order;
	stage_order.reserve(stages.size());
	for (uint32_t i = 0; i < stages.size(); i++) {
		if (stages[i].shader_stage == RDC::SHADER_STAGE_VERTEX) {
			stage_order.push_back(i);
		}
	}
	for (uint32_t i = 0; i < stages.size(); i++) {
		if (stages[i].shader_stage != RDC::SHADER_STAGE_VERTEX) {
			stage_order.push_back(i);
		}
	}

	for (uint32_t order_idx = 0; order_idx < stage_order.size(); order_idx++) {
		const uint32_t i = stage_order[order_idx];
		const ReflectShaderStage &stage_data = stages[i];
		const RDC::ShaderStage stage = stage_data.shader_stage;
		const uint32_t stage_bit = 1U << uint32_t(stage);
		const Span<uint32_t> spirv = stage_data.spirv();

		// WebGPU has no writable storage buffers in the vertex stage.
		const bool is_vertex_stage = (stage == RDC::SHADER_STAGE_VERTEX);
		for (uint32_t r = 0; r < options.remaps.size(); r++) {
			const RDC::UniformType rtype = RDC::UniformType(wgpu_uniforms_data[r].rd_type);
			if (rtype == RDC::UNIFORM_TYPE_STORAGE_BUFFER || rtype == RDC::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC) {
				options.remaps[r].read_only = is_vertex_stage || accums[r].vertex_used;
			}
		}

		String wgsl;
		LocalVector<WebGPUResourceUsage> stage_usages;
		String error;
		bool stage_uses_push_constants = false;
		const Error err = webgpu_spirv_to_wgsl(spirv.ptr(), spirv.size(), options, wgsl, stage_usages, error, &stage_uses_push_constants);
		if (err != OK) {
			ERR_PRINT(vformat("WebGPU: Failed to translate SPIR-V to WGSL for shader '%s' stage %s: %s", name_str, RDC::SHADER_STAGE_NAMES[stage], error));
			return false;
		}

		if (stage_uses_push_constants) {
			actual_push_constant_stages |= stage_bit;
		}

		for (uint32_t u_i = 0; u_i < stage_usages.size(); u_i++) {
			const WebGPUResourceUsage &usage = stage_usages[u_i];
			const uint32_t *idx_ptr = key_to_flat_index.getptr(_set_binding_key(usage.rd_set, usage.rd_binding));
			if (!idx_ptr) {
				continue;
			}
			const uint32_t u_flat_idx = *idx_ptr;
			const UniformData &ud = wgpu_uniforms_data[u_flat_idx];
			const RDC::UniformType rtype = RDC::UniformType(ud.rd_type);
			uint32_t *stages_w = wgpu_binding_stages.ptrw();

			for (uint32_t e_i = 0; e_i < usage.used_elements.size(); e_i++) {
				const uint32_t elem = usage.used_elements[e_i];
				if (rtype == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
					const uint32_t array_len = MAX(1U, ud.binding_count / 2U);
					if (elem < array_len) {
						stages_w[ud.binding_stages_offset + elem] |= stage_bit;
						stages_w[ud.binding_stages_offset + array_len + elem] |= stage_bit;
					}
				} else if (elem < ud.binding_count) {
					stages_w[ud.binding_stages_offset + elem] |= stage_bit;
				}
			}

			if (usage.depth_alias_used) {
				UniformData &ud_w = wgpu_uniforms_data.ptrw()[u_flat_idx];
				WebGPUCondition &condition = ud_w.depth_alias_condition;
				if (ud_w.depth_alias_stages == 0) {
					condition = usage.depth_alias_condition;
				} else if (condition.source == usage.depth_alias_condition.source && condition.index == usage.depth_alias_condition.index) {
					condition.mask |= usage.depth_alias_condition.mask;
				} else {
					condition = WebGPUCondition();
				}
				ud_w.depth_alias_stages |= stage_bit;
			}

			UniformAccum &acc = accums[u_flat_idx];
			acc.any_sampled |= usage.sampled;
			acc.any_loaded |= usage.loaded;
			if (!usage.used_elements.is_empty()) {
				acc.vertex_used |= is_vertex_stage;
				if (rtype == RDC::UNIFORM_TYPE_TEXTURE || rtype == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE || rtype == RDC::UNIFORM_TYPE_INPUT_ATTACHMENT) {
					if (usage.is_depth) {
						acc.depth_stages |= stage_bit;
					} else {
						acc.non_depth_stages |= stage_bit;
					}
					if (usage.sample_kind == WEBGPU_SAMPLE_KIND_SINT || usage.sample_kind == WEBGPU_SAMPLE_KIND_UINT) {
						acc.any_int = true;
					}
				}
				if (rtype == RDC::UNIFORM_TYPE_SAMPLER || rtype == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
					if (usage.sampler_kind == WEBGPU_SAMPLER_KIND_COMPARISON) {
						acc.any_comparison_sampler = true;
					} else if (usage.sampler_kind != WEBGPU_SAMPLER_KIND_NONE) {
						acc.any_filtering_sampler = true;
					}
					if (acc.any_comparison_sampler && acc.any_filtering_sampler) {
						ERR_PRINT(vformat("WebGPU: shader '%s' uses the sampler at set %d binding %d for comparison in only some of its stages, which is not supported.", name_str, usage.rd_set, usage.rd_binding));
						return false;
					}
				}
				if (rtype == RDC::UNIFORM_TYPE_IMAGE) {
					// A binding has one layout type and access mode for all stages.
					if (acc.any_stage && usage.storage_access != acc.storage_access) {
						const bool as_buffer = usage.storage_access == WEBGPU_STORAGE_ACCESS_BUFFER;
						if (as_buffer != (acc.storage_access == WEBGPU_STORAGE_ACCESS_BUFFER)) {
							ERR_PRINT(vformat("WebGPU: shader '%s' uses the storage image at set %d binding %d as a buffer (for atomics or reads and writes) in only some of its stages, which is not supported.", name_str, usage.rd_set, usage.rd_binding));
						} else {
							ERR_PRINT(vformat("WebGPU: shader '%s' uses the storage image at set %d binding %d with different access modes across stages, which is not supported.", name_str, usage.rd_set, usage.rd_binding));
						}
						return false;
					}
					acc.storage_access = usage.storage_access;
					acc.any_stage = true;
				}
			}
			if (usage.view_dim != WEBGPU_VIEW_DIM_UNDEFINED) {
				acc.view_dim = usage.view_dim;
			}
			if (usage.sample_kind != WEBGPU_SAMPLE_KIND_NONE) {
				acc.sample_kind = usage.sample_kind;
			}
			acc.multisampled |= usage.multisampled;
		}

		const CharString wgsl_utf8 = wgsl.utf8();
		const uint32_t wgsl_size = wgsl_utf8.length();

		Shader &shader = shaders.ptrw()[i];
		shader.shader_stage = stage;
		shader.code_compressed_bytes.resize(wgsl_size);
		if (wgsl_size > 0) {
			memcpy(shader.code_compressed_bytes.ptrw(), wgsl_utf8.get_data(), wgsl_size);
		}
		shader.code_compression_flags = 0;
		shader.code_decompressed_size = wgsl_size;
	}

	// Step 4: Finalize manifest entries from merged per-stage usage.
	if (p_shader.push_constant_size > 0) {
		wgpu_header.push_constant_stages = actual_push_constant_stages;
	}
	for (uint32_t i = 0; i < uint32_t(wgpu_uniforms_data.size()); i++) {
		UniformData &ud = wgpu_uniforms_data.ptrw()[i];
		const UniformAccum &acc = accums[i];
		const RDC::UniformType rtype = RDC::UniformType(ud.rd_type);

		if (acc.view_dim != WEBGPU_VIEW_DIM_UNDEFINED) {
			ud.view_dimension = uint32_t(acc.view_dim);
		}
		if (acc.multisampled) {
			ud.multisampled = 1U;
		}

		if (rtype == RDC::UNIFORM_TYPE_TEXTURE || rtype == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE || rtype == RDC::UNIFORM_TYPE_INPUT_ATTACHMENT) {
			if (acc.depth_stages != 0 && acc.non_depth_stages != 0) {
				// One binding cannot be both texture_depth_* and texture_*<f32> in the same layout;
				// route non-depth stages to the reserved float alias binding when one exists.
				bool redirected = ud.depth_alias_binding != UINT32_MAX && ud.multisampled == 0 && !acc.any_int;
				if (redirected) {
					const std::string old_attr = "@group(" + std::to_string(options.remaps[i].wgpu_group) + ") @binding(" + std::to_string(ud.wgpu_binding) + ") var ";
					const std::string new_attr = "@group(" + std::to_string(options.remaps[i].wgpu_group) + ") @binding(" + std::to_string(ud.depth_alias_binding) + ") var ";
					for (int64_t s = 0; s < shaders.size(); s++) {
						const uint32_t stage_bit = 1U << uint32_t(shaders[s].shader_stage);
						if ((acc.non_depth_stages & stage_bit) == 0) {
							continue;
						}
						Shader &shader = shaders.ptrw()[s];
						std::string wgsl(reinterpret_cast<const char *>(shader.code_compressed_bytes.ptr()), shader.code_compressed_bytes.size());
						const size_t pos = wgsl.find(old_attr);
						if (pos == std::string::npos) {
							redirected = false;
							break;
						}
						wgsl.replace(pos, old_attr.size(), new_attr);
						shader.code_compressed_bytes.resize(wgsl.size());
						memcpy(shader.code_compressed_bytes.ptrw(), wgsl.data(), wgsl.size());
						shader.code_decompressed_size = uint32_t(wgsl.size());
						wgpu_binding_stages.ptrw()[ud.binding_stages_offset] &= ~stage_bit;
						ud.depth_alias_stages |= stage_bit;
						ud.depth_alias_condition = WebGPUCondition();
					}
				}
				if (!redirected) {
					ERR_PRINT(vformat("WebGPU: shader '%s' uses the texture at set %d binding %d as depth in only some of its stages, which is not supported.", name_str, options.remaps[i].rd_set, ud.rd_binding));
					return false;
				}
			}

			const WebGPUTextureSampleKind base_kind = (acc.sample_kind != WEBGPU_SAMPLE_KIND_NONE)
					? acc.sample_kind
					: WebGPUTextureSampleKind(ud.sample_kind);

			if (base_kind == WEBGPU_SAMPLE_KIND_SINT || base_kind == WEBGPU_SAMPLE_KIND_UINT) {
				ud.sample_kind = uint32_t(base_kind);
			} else if (acc.depth_stages != 0) {
				ud.sample_kind = uint32_t(WEBGPU_SAMPLE_KIND_DEPTH);
			} else if (ud.multisampled != 0) {
				ud.sample_kind = uint32_t(WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT);
			} else if (rtype == RDC::UNIFORM_TYPE_INPUT_ATTACHMENT) {
				ud.sample_kind = uint32_t(WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT);
			} else if (acc.any_loaded && !acc.any_sampled) {
				ud.sample_kind = uint32_t(WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT);
			} else {
				ud.sample_kind = uint32_t(WEBGPU_SAMPLE_KIND_FLOAT);
			}
		}

		if (rtype == RDC::UNIFORM_TYPE_SAMPLER || rtype == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
			ud.sampler_kind = acc.any_comparison_sampler
					? uint32_t(WEBGPU_SAMPLER_KIND_COMPARISON)
					: uint32_t(WEBGPU_SAMPLER_KIND_FILTERING);
		}

		if ((rtype == RDC::UNIFORM_TYPE_STORAGE_BUFFER || rtype == RDC::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC) && !acc.vertex_used) {
			ud.layout_writable = ud.writable;
		}

		if (rtype == RDC::UNIFORM_TYPE_IMAGE) {
			if (acc.any_stage) {
				ud.storage_access = uint32_t(acc.storage_access);
				if (acc.storage_access == WEBGPU_STORAGE_ACCESS_NONE) {
					if (acc.sample_kind == WEBGPU_SAMPLE_KIND_SINT || acc.sample_kind == WEBGPU_SAMPLE_KIND_UINT) {
						ud.sample_kind = uint32_t(acc.sample_kind);
					} else {
						ud.sample_kind = uint32_t(WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT); // Only ever loaded.
					}
				}
			} else if (ud.storage_access == uint32_t(WEBGPU_STORAGE_ACCESS_NONE) && ud.sample_kind != uint32_t(WEBGPU_SAMPLE_KIND_SINT) && ud.sample_kind != uint32_t(WEBGPU_SAMPLE_KIND_UINT)) {
				ud.sample_kind = uint32_t(WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT); // Only ever loaded.
			}
		}
	}

	return true;
}

uint32_t RenderingShaderContainerWebGPU::_to_bytes_reflection_extra_data(uint8_t *p_bytes) const {
	const uint32_t stages_bytes = uint32_t(wgpu_binding_stages.size()) * uint32_t(sizeof(uint32_t));
	if (p_bytes != nullptr) {
		memcpy(p_bytes, &wgpu_header, sizeof(HeaderData));
		if (stages_bytes > 0) {
			memcpy(p_bytes + sizeof(HeaderData), wgpu_binding_stages.ptr(), stages_bytes);
		}
	}
	return uint32_t(sizeof(HeaderData)) + stages_bytes;
}

uint32_t RenderingShaderContainerWebGPU::_to_bytes_reflection_binding_uniform_extra_data(uint8_t *p_bytes, uint32_t p_index) const {
	if (p_bytes != nullptr) {
		memcpy(p_bytes, &wgpu_uniforms_data[p_index], sizeof(UniformData));
	}
	return sizeof(UniformData);
}

bool RenderingShaderContainerWebGPU::_from_bytes_check_reflection_extra_data(const uint8_t *p_bytes, uint64_t p_size) const {
	ERR_FAIL_COND_V(p_size < sizeof(HeaderData), false);
	HeaderData header;
	memcpy(&header, p_bytes, sizeof(HeaderData));
	ERR_FAIL_COND_V(header.total_binding_stages_count > MAX_BINDING_STAGES, false);
	return uint64_t(header.total_binding_stages_count) * sizeof(uint32_t) <= p_size - sizeof(HeaderData);
}

uint32_t RenderingShaderContainerWebGPU::_from_bytes_reflection_binding_uniform_extra_data_min_size() const {
	return sizeof(UniformData);
}

bool RenderingShaderContainerWebGPU::_from_bytes_check_finished() const {
	return _is_manifest_valid();
}

// from_bytes() has already checked that the data read below is there.
uint32_t RenderingShaderContainerWebGPU::_from_bytes_reflection_extra_data(const uint8_t *p_bytes) {
	wgpu_uniforms_data.clear();
	wgpu_binding_stages.clear();
	memcpy(&wgpu_header, p_bytes, sizeof(HeaderData));
	const uint32_t stages_count = wgpu_header.total_binding_stages_count;
	if (wgpu_binding_stages.resize(stages_count) != OK) {
		return sizeof(HeaderData); // _is_manifest_valid() refuses the wrong size.
	}
	const uint32_t stages_bytes = stages_count * uint32_t(sizeof(uint32_t));
	if (stages_bytes > 0) {
		memcpy(wgpu_binding_stages.ptrw(), p_bytes + sizeof(HeaderData), stages_bytes);
	}
	return uint32_t(sizeof(HeaderData)) + stages_bytes;
}

uint32_t RenderingShaderContainerWebGPU::_from_bytes_reflection_binding_uniform_extra_data_start(const uint8_t *p_bytes) {
	wgpu_uniforms_data.resize(reflection_binding_set_uniforms_data.size());
	return 0;
}

uint32_t RenderingShaderContainerWebGPU::_from_bytes_reflection_binding_uniform_extra_data(const uint8_t *p_bytes, uint32_t p_index) {
	if (p_index < uint32_t(wgpu_uniforms_data.size())) {
		memcpy(&wgpu_uniforms_data.ptrw()[p_index], p_bytes, sizeof(UniformData));
	}
	return sizeof(UniformData);
}

bool RenderingShaderContainerWebGPU::_is_manifest_valid() const {
	ERR_FAIL_COND_V(wgpu_uniforms_data.size() != reflection_binding_set_uniforms_data.size(), false);
	const uint32_t stages_count = wgpu_binding_stages.size();
	ERR_FAIL_COND_V(stages_count != wgpu_header.total_binding_stages_count, false);
	if (wgpu_header.push_constant_size > 0) {
		ERR_FAIL_COND_V(wgpu_header.push_constant_group != PUSH_CONSTANT_GROUP || wgpu_header.push_constant_binding >= MAX_BINDING, false);
	}
	// The uniforms split binding_stages into consecutive ranges, in order and without gaps.
	uint32_t stages_offset = 0;
	for (const UniformData &ud : wgpu_uniforms_data) {
		ERR_FAIL_COND_V(ud.wgpu_binding >= MAX_BINDING || ud.binding_count == 0 || ud.binding_count > MAX_BINDING - ud.wgpu_binding, false);
		ERR_FAIL_COND_V(ud.binding_stages_offset != stages_offset || ud.binding_count > stages_count - stages_offset, false);
		stages_offset += ud.binding_count;
		ERR_FAIL_COND_V(ud.depth_alias_binding != UINT32_MAX && ud.depth_alias_binding >= MAX_BINDING, false);
		ERR_FAIL_COND_V(ud.storage_format >= RDC::DATA_FORMAT_MAX, false);
		ERR_FAIL_COND_V(RDC::UniformType(ud.rd_type) == RDC::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE && (ud.binding_count % 2) != 0, false);
	}
	ERR_FAIL_COND_V(stages_offset != stages_count, false);
	return true;
}

bool RenderingShaderContainerWebGPU::get_webgpu_manifest(WebGPUShaderManifest &r_manifest) const {
	ERR_FAIL_COND_V(!_is_manifest_valid(), false);

	r_manifest.header = wgpu_header;
	r_manifest.binding_stages = wgpu_binding_stages;
	const uint32_t set_count = reflection_binding_set_uniforms_count.size();
	r_manifest.uniform_sets.resize(set_count);
	uint32_t start = 0;
	for (uint32_t i = 0; i < set_count; i++) {
		const uint32_t count = reflection_binding_set_uniforms_count[i];
		ERR_FAIL_COND_V(count > uint32_t(wgpu_uniforms_data.size()) - start, false);
		Vector<UniformData> &set_vec = r_manifest.uniform_sets.ptrw()[i];
		set_vec.resize(count);
		if (count > 0) {
			memcpy(set_vec.ptrw(), &wgpu_uniforms_data.ptr()[start], count * sizeof(UniformData));
		}
		start += count;
	}
	return true;
}

// RenderingShaderContainerFormatWebGPU

Ref<RenderingShaderContainer> RenderingShaderContainerFormatWebGPU::create_container() const {
	return memnew(RenderingShaderContainerWebGPU);
}

RenderingDeviceCommons::ShaderLanguageVersion RenderingShaderContainerFormatWebGPU::get_shader_language_version() const {
	return SHADER_LANGUAGE_VULKAN_VERSION_1_1;
}

RenderingDeviceCommons::ShaderSpirvVersion RenderingShaderContainerFormatWebGPU::get_shader_spirv_version(ShaderStage p_stage) const {
	return SHADER_SPIRV_VERSION_1_4;
}
