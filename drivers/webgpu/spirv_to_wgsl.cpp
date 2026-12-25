/**************************************************************************/
/*  spirv_to_wgsl.cpp                                                     */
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

#include "spirv_to_wgsl.h"

#include "thirdparty/spirv-cross-wgsl/spirv_wgsl.hpp"

#include "core/string/print_string.h"
#include "core/variant/variant.h"

#include <cctype>
#include <exception>
#include <string>
#include <unordered_map>
#include <unordered_set>

static_assert(WEBGPU_BUFFER_IMAGE_TEXEL_OFFSET == SPIRV_CROSS_NAMESPACE::CompilerWGSL::buffer_image_texel_offset);

namespace {

static bool _is_ident_char(char p_c) {
	return std::isalnum(static_cast<unsigned char>(p_c)) != 0 || p_c == '_';
}

// Finds `@group(G) @binding(B) var NAME : TYPE;` in the emitted WGSL.
static bool _find_wgsl_var_decl(
		const std::string &p_wgsl,
		uint32_t p_group,
		uint32_t p_binding,
		std::string &r_name,
		std::string &r_type,
		size_t &r_decl_end) {
	const std::string prefix = "@group(" + std::to_string(p_group) + ") @binding(" + std::to_string(p_binding) + ") var ";
	const size_t pos = p_wgsl.find(prefix);
	if (pos == std::string::npos) {
		return false;
	}

	size_t i = pos + prefix.size();
	while (i < p_wgsl.size() && p_wgsl[i] == ' ') {
		i++;
	}
	const size_t name_start = i;
	while (i < p_wgsl.size() && _is_ident_char(p_wgsl[i])) {
		i++;
	}
	if (i == name_start) {
		return false;
	}
	r_name = p_wgsl.substr(name_start, i - name_start);

	const size_t colon = p_wgsl.find(':', i);
	const size_t semi = p_wgsl.find(';', i);
	if (colon == std::string::npos || semi == std::string::npos || colon > semi) {
		return false;
	}

	size_t type_start = colon + 1;
	while (type_start < semi && std::isspace(static_cast<unsigned char>(p_wgsl[type_start]))) {
		type_start++;
	}
	size_t type_end = semi;
	while (type_end > type_start && std::isspace(static_cast<unsigned char>(p_wgsl[type_end - 1]))) {
		type_end--;
	}
	r_type = p_wgsl.substr(type_start, type_end - type_start);
	r_decl_end = semi + 1;
	return true;
}

static WebGPUTextureViewDim _parse_wgsl_dim(const std::string &p_dim) {
	if (p_dim == "1d") {
		return WEBGPU_VIEW_DIM_1D;
	}
	if (p_dim == "2d") {
		return WEBGPU_VIEW_DIM_2D;
	}
	if (p_dim == "2d_array") {
		return WEBGPU_VIEW_DIM_2D_ARRAY;
	}
	if (p_dim == "cube") {
		return WEBGPU_VIEW_DIM_CUBE;
	}
	if (p_dim == "cube_array") {
		return WEBGPU_VIEW_DIM_CUBE_ARRAY;
	}
	if (p_dim == "3d") {
		return WEBGPU_VIEW_DIM_3D;
	}
	return WEBGPU_VIEW_DIM_UNDEFINED;
}

static WebGPUTextureSampleKind _parse_scalar_sample_kind(const std::string &p_scalar) {
	if (p_scalar == "i32") {
		return WEBGPU_SAMPLE_KIND_SINT;
	}
	if (p_scalar == "u32") {
		return WEBGPU_SAMPLE_KIND_UINT;
	}
	return WEBGPU_SAMPLE_KIND_FLOAT;
}

static void _parse_wgsl_texture_type(const std::string &p_type, WebGPUResourceUsage &r_usage) {
	if (p_type.compare(0, 14, "texture_depth_") == 0) {
		r_usage.is_depth = true;
		r_usage.sample_kind = WEBGPU_SAMPLE_KIND_DEPTH;
		std::string rest = p_type.substr(14);
		if (rest == "multisampled_2d") {
			r_usage.multisampled = true;
			r_usage.view_dim = WEBGPU_VIEW_DIM_2D;
		} else {
			r_usage.view_dim = _parse_wgsl_dim(rest);
		}
		return;
	}

	if (p_type.compare(0, 24, "texture_multisampled_2d<") == 0) {
		r_usage.multisampled = true;
		r_usage.view_dim = WEBGPU_VIEW_DIM_2D;
		const size_t gt = p_type.find('>', 24);
		if (gt != std::string::npos) {
			const std::string scalar = p_type.substr(24, gt - 24);
			r_usage.sample_kind = _parse_scalar_sample_kind(scalar);
			if (r_usage.sample_kind == WEBGPU_SAMPLE_KIND_FLOAT) {
				r_usage.sample_kind = WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT;
			}
		}
		return;
	}

	if (p_type.compare(0, 16, "texture_storage_") == 0) {
		const size_t lt = p_type.find('<', 16);
		const size_t gt = p_type.find('>', lt == std::string::npos ? 16 : lt);
		if (lt != std::string::npos && gt != std::string::npos) {
			r_usage.view_dim = _parse_wgsl_dim(p_type.substr(16, lt - 16));
			const size_t comma = p_type.find(',', lt + 1);
			if (comma != std::string::npos && comma < gt) {
				size_t a_start = comma + 1;
				while (a_start < gt && std::isspace(static_cast<unsigned char>(p_type[a_start]))) {
					a_start++;
				}
				size_t a_end = gt;
				while (a_end > a_start && std::isspace(static_cast<unsigned char>(p_type[a_end - 1]))) {
					a_end--;
				}
				const std::string access = p_type.substr(a_start, a_end - a_start);
				if (access == "write") {
					r_usage.storage_access = WEBGPU_STORAGE_ACCESS_WRITE_ONLY;
				} else if (access == "read") {
					r_usage.storage_access = WEBGPU_STORAGE_ACCESS_READ_ONLY;
				} else if (access == "read_write") {
					r_usage.storage_access = WEBGPU_STORAGE_ACCESS_READ_WRITE;
				}
			}
		}
		return;
	}

	if (p_type.compare(0, 8, "texture_") == 0) {
		const size_t lt = p_type.find('<', 8);
		const size_t gt = p_type.find('>', lt == std::string::npos ? 8 : lt);
		if (lt != std::string::npos && gt != std::string::npos) {
			r_usage.view_dim = _parse_wgsl_dim(p_type.substr(8, lt - 8));
			r_usage.sample_kind = _parse_scalar_sample_kind(p_type.substr(lt + 1, gt - lt - 1));
		}
	}
}

// Scans emitted WGSL after the texture declaration to classify whether the texture
// is used with textureLoad vs sampling (or passed to another function).
static void _scan_wgsl_texture_usage(const std::string &p_wgsl, size_t p_search_start, const std::string &p_name, bool &r_sampled, bool &r_loaded) {
	size_t pos = p_search_start;
	while ((pos = p_wgsl.find(p_name, pos)) != std::string::npos) {
		const size_t end = pos + p_name.size();
		const bool left_ok = (pos == 0) || !_is_ident_char(p_wgsl[pos - 1]);
		const bool right_ok = (end >= p_wgsl.size()) || !_is_ident_char(p_wgsl[end]);
		if (left_ok && right_ok) {
			// Walk backwards past whitespace to find the enclosing call's '(' and function name.
			size_t k = pos;
			int depth = 0;
			while (k > 0) {
				k--;
				const char c = p_wgsl[k];
				if (c == ')') {
					depth++;
				} else if (c == '(') {
					if (depth == 0) {
						break;
					}
					depth--;
				}
			}
			if (p_wgsl[k] == '(') {
				size_t fn_end = k;
				while (fn_end > 0 && std::isspace(static_cast<unsigned char>(p_wgsl[fn_end - 1]))) {
					fn_end--;
				}
				size_t fn_start = fn_end;
				while (fn_start > 0 && _is_ident_char(p_wgsl[fn_start - 1])) {
					fn_start--;
				}
				const std::string fn = p_wgsl.substr(fn_start, fn_end - fn_start);
				if (fn == "textureLoad") {
					r_loaded = true;
				} else if (fn == "textureDimensions" || fn == "textureNumLevels" || fn == "textureNumLayers" || fn == "textureNumSamples") {
					// Metadata query only; does not require filtering.
				} else {
					// textureSample*, textureGather*, or a helper function call.
					r_sampled = true;
				}
			} else {
				r_sampled = true;
			}
		}
		pos = end;
	}
}

static uint64_t _binding_key(uint32_t p_set, uint32_t p_binding) {
	return (uint64_t(p_set) << 32) | uint64_t(p_binding);
}

} // namespace

Error webgpu_spirv_to_wgsl(
		const uint32_t *p_spirv_words,
		size_t p_word_count,
		const WebGPUSpirvToWgslOptions &p_options,
		String &r_wgsl,
		LocalVector<WebGPUResourceUsage> &r_usages,
		String &r_error,
		bool *r_push_constants_used) {
	r_wgsl = String();
	r_usages.clear();
	r_error = String();
	if (r_push_constants_used) {
		*r_push_constants_used = false;
	}

	if (p_spirv_words == nullptr || p_word_count < 5) {
		r_error = "Invalid SPIR-V input: fewer than 5 words.";
		return ERR_INVALID_PARAMETER;
	}

	try {
		SPIRV_CROSS_NAMESPACE::CompilerWGSL compiler(p_spirv_words, p_word_count);

		SPIRV_CROSS_NAMESPACE::CompilerWGSL::Options wgsl_opts = compiler.get_wgsl_options();
		wgsl_opts.resolve_binding_conflicts = false;
		wgsl_opts.omit_unused_resources = true;
		wgsl_opts.emulate_subgroups = true; // The output must not depend on the device.
		wgsl_opts.default_float_storage_image_format = spv::ImageFormatRgba16f; // As in the shader container.
		wgsl_opts.read_only_storage_images_as_sampled = true;
		wgsl_opts.unsupported_images_as_buffers = true;
		wgsl_opts.push_constant_group = p_options.push_constant_group;
		wgsl_opts.push_constant_binding = p_options.push_constant_binding;
		for (uint32_t i = 0; i < p_options.packed_locations.size(); i++) {
			wgsl_opts.packed_locations.insert(p_options.packed_locations[i]);
		}
		compiler.set_wgsl_options(wgsl_opts);

		// RD shaders target Vulkan clip space (+Y down); WebGPU's is +Y up.
		// Flipping in the vertex stage keeps framebuffer winding, gl_FragCoord
		// and scissor rects identical to Vulkan (Metal does the same).
		SPIRV_CROSS_NAMESPACE::CompilerGLSL::Options common_opts = compiler.get_common_options();
		common_opts.vertex.flip_vert_y = true;
		compiler.set_common_options(common_opts);

		std::unordered_map<uint64_t, const WebGPUBindingRemap *> remap_map;
		remap_map.reserve(p_options.remaps.size());
		for (uint32_t i = 0; i < p_options.remaps.size(); i++) {
			const WebGPUBindingRemap &rm = p_options.remaps[i];
			remap_map[_binding_key(rm.rd_set, rm.rd_binding)] = &rm;
		}

		struct TrackedResource {
			SPIRV_CROSS_NAMESPACE::VariableID var_id = 0;
			uint32_t rd_set = 0;
			uint32_t rd_binding = 0;
			uint32_t wgpu_group = 0;
			uint32_t wgpu_binding = 0;
			uint32_t wgpu_sampler_binding = UINT32_MAX;
			uint32_t array_length = 1;
			bool has_texture = false;
			bool has_sampler = false;
			bool is_storage_image = false;
		};
		LocalVector<TrackedResource> tracked;

		const SPIRV_CROSS_NAMESPACE::ShaderResources resources = compiler.get_shader_resources();

		auto apply_remap = [&](const SPIRV_CROSS_NAMESPACE::SmallVector<SPIRV_CROSS_NAMESPACE::Resource> &p_list,
								   bool p_is_combined, bool p_has_texture, bool p_has_sampler, bool p_is_storage_image) {
			for (const auto &res : p_list) {
				const uint32_t orig_set = compiler.get_decoration(res.id, spv::DecorationDescriptorSet);
				const uint32_t orig_binding = compiler.get_decoration(res.id, spv::DecorationBinding);
				auto itr = remap_map.find(_binding_key(orig_set, orig_binding));
				if (itr != remap_map.end()) {
					const WebGPUBindingRemap &rm = *itr->second;
					compiler.set_decoration(res.id, spv::DecorationDescriptorSet, rm.wgpu_group);
					compiler.set_decoration(res.id, spv::DecorationBinding, rm.wgpu_binding);
					if (p_is_combined && rm.wgpu_sampler_binding != UINT32_MAX) {
						compiler.set_sampler_part_binding(res.id, rm.wgpu_sampler_binding);
					}
					if (rm.wgpu_depth_alias_binding != UINT32_MAX) {
						compiler.set_depth_alias_binding(res.id, rm.wgpu_depth_alias_binding);
					}
					if (rm.read_only) {
						compiler.set_decoration(res.id, spv::DecorationNonWritable);
					}
					TrackedResource tr;
					tr.var_id = res.id;
					tr.rd_set = orig_set;
					tr.rd_binding = orig_binding;
					tr.wgpu_group = rm.wgpu_group;
					tr.wgpu_binding = rm.wgpu_binding;
					tr.wgpu_sampler_binding = p_is_combined ? rm.wgpu_sampler_binding : (p_has_sampler ? rm.wgpu_binding : UINT32_MAX);
					tr.array_length = rm.array_length > 0 ? rm.array_length : 1U;
					tr.has_texture = p_has_texture;
					tr.has_sampler = p_has_sampler;
					tr.is_storage_image = p_is_storage_image;
					tracked.push_back(tr);
				} else {
					r_error = String::utf8(SPIRV_CROSS_NAMESPACE::join("Missing WebGPU remap for set ", orig_set, ", binding ", orig_binding, ".").c_str());
					return;
				}
			}
		};

		apply_remap(resources.uniform_buffers, false, false, false, false);
		apply_remap(resources.storage_buffers, false, false, false, false);
		apply_remap(resources.sampled_images, true, true, true, false);
		apply_remap(resources.separate_images, false, true, false, false);
		apply_remap(resources.separate_samplers, false, false, true, false);
		apply_remap(resources.storage_images, false, true, false, true);
		apply_remap(resources.subpass_inputs, false, true, false, false);

		if (!r_error.is_empty()) {
			return FAILED;
		}

		std::string wgsl = compiler.compile();

		if (r_push_constants_used) {
			for (const auto &res : resources.push_constant_buffers) {
				if (compiler.is_resource_active(res.id)) {
					*r_push_constants_used = true;
					break;
				}
			}
		}

		// Warnings mark lossy but valid output (e.g. gl_PointSize dropped, non-finite constants
		// emitted through a helper); they are logged, not fatal.
		for (const auto &warning : compiler.get_warnings()) {
			const char *name = SPIRV_CROSS_NAMESPACE::CompilerWGSL::get_warning_name(warning.kind);
			print_verbose(String("WebGPU: SPIR-V to WGSL [") + name + "] " + String::utf8(warning.message.c_str(), static_cast<int>(warning.message.size())));
		}

		// Inspect active usage and emitted WGSL declarations for each tracked resource.
		for (uint32_t i = 0; i < tracked.size(); i++) {
			const TrackedResource &tr = tracked[i];
			WebGPUResourceUsage usage;
			usage.rd_set = tr.rd_set;
			usage.rd_binding = tr.rd_binding;
			usage.depth_alias_used = compiler.is_depth_alias_used(tr.var_id);
			const SPIRV_CROSS_NAMESPACE::CompilerWGSL::DepthAliasCondition condition = compiler.get_depth_alias_condition(tr.var_id);
			switch (condition.source) {
				case SPIRV_CROSS_NAMESPACE::CompilerWGSL::DepthAliasCondition::Always:
					break;
				case SPIRV_CROSS_NAMESPACE::CompilerWGSL::DepthAliasCondition::SpecConstant:
					usage.depth_alias_condition = { WEBGPU_CONDITION_SPECIALIZATION_CONSTANT, condition.index, condition.mask };
					break;
				case SPIRV_CROSS_NAMESPACE::CompilerWGSL::DepthAliasCondition::PushConstant:
					usage.depth_alias_condition = { WEBGPU_CONDITION_PUSH_CONSTANT, condition.index, condition.mask };
					break;
			}

			if (tr.array_length <= 1U) {
				if (compiler.is_resource_active(tr.var_id)) {
					usage.used_elements.push_back(0U);
				}
			} else {
				for (uint32_t elem = 0; elem < tr.array_length; elem++) {
					if (compiler.is_resource_array_element_active(tr.var_id, elem)) {
						usage.used_elements.push_back(elem);
					}
				}
			}

			if (tr.is_storage_image && compiler.is_buffer_image(tr.var_id)) {
				if (!usage.used_elements.is_empty()) {
					usage.storage_access = WEBGPU_STORAGE_ACCESS_BUFFER;
				}
			} else if (tr.has_texture && !usage.used_elements.is_empty()) {
				bool parsed_type = false;
				for (uint32_t u_i = 0; u_i < usage.used_elements.size(); u_i++) {
					const uint32_t elem = usage.used_elements[u_i];
					std::string var_name;
					std::string var_type;
					size_t decl_end = 0;
					if (_find_wgsl_var_decl(wgsl, tr.wgpu_group, tr.wgpu_binding + elem, var_name, var_type, decl_end)) {
						if (!parsed_type) {
							_parse_wgsl_texture_type(var_type, usage);
							parsed_type = true;
						}
						if (!tr.is_storage_image && !usage.is_depth && !usage.multisampled && usage.sample_kind == WEBGPU_SAMPLE_KIND_FLOAT) {
							_scan_wgsl_texture_usage(wgsl, decl_end, var_name, usage.sampled, usage.loaded);
						}
					}
				}
			}

			if (tr.has_sampler && tr.wgpu_sampler_binding != UINT32_MAX && !usage.used_elements.is_empty()) {
				for (uint32_t u_i = 0; u_i < usage.used_elements.size(); u_i++) {
					const uint32_t elem = usage.used_elements[u_i];
					std::string samp_name;
					std::string samp_type;
					size_t decl_end = 0;
					if (_find_wgsl_var_decl(wgsl, tr.wgpu_group, tr.wgpu_sampler_binding + elem, samp_name, samp_type, decl_end)) {
						if (samp_type == "sampler_comparison") {
							usage.is_comparison_sampler = true;
							usage.sampler_kind = WEBGPU_SAMPLER_KIND_COMPARISON;
						} else if (usage.sampler_kind == WEBGPU_SAMPLER_KIND_NONE) {
							usage.sampler_kind = WEBGPU_SAMPLER_KIND_FILTERING;
						}
					}
				}
			}

			r_usages.push_back(usage);
		}

		r_wgsl = String::utf8(wgsl.c_str(), static_cast<int>(wgsl.size()));
		return OK;
	} catch (const std::exception &e) {
		r_error = String::utf8(e.what());
		return FAILED;
	} catch (...) {
		r_error = "Unknown SPIRV-Cross WGSL translator exception.";
		return FAILED;
	}
}

Error webgpu_spirv_packed_locations(
		const uint32_t *p_spirv_words,
		size_t p_word_count,
		LocalVector<uint32_t> &r_locations,
		String &r_error) {
	r_locations.clear();
	r_error = String();

	if (p_spirv_words == nullptr || p_word_count < 5) {
		r_error = "Invalid SPIR-V input: fewer than 5 words.";
		return ERR_INVALID_PARAMETER;
	}

	// Variables can only share a location with a Component decoration. Most shaders have none,
	// so look for it before parsing the module once more.
	bool has_component = false;
	for (size_t i = 5; i < p_word_count && !has_component;) {
		const uint32_t op = p_spirv_words[i] & 0xFFFF;
		const uint32_t length = p_spirv_words[i] >> 16;
		if (length == 0 || op == spv::OpFunction) {
			break; // Decorations come before the first function.
		}
		const size_t decoration = i + (op == spv::OpMemberDecorate ? 3 : 2);
		if ((op == spv::OpDecorate || op == spv::OpMemberDecorate) && decoration < p_word_count) {
			has_component = p_spirv_words[decoration] == spv::DecorationComponent;
		}
		i += length;
	}
	if (!has_component) {
		return OK;
	}

	try {
		SPIRV_CROSS_NAMESPACE::CompilerWGSL compiler(p_spirv_words, p_word_count);
		const std::unordered_set<uint32_t> packed = compiler.get_packed_locations();
		r_locations.reserve(static_cast<uint32_t>(packed.size()));
		for (uint32_t loc : packed) {
			r_locations.push_back(loc);
		}
		return OK;
	} catch (const std::exception &e) {
		r_error = String::utf8(e.what());
		return FAILED;
	} catch (...) {
		r_error = "Unknown SPIRV-Cross WGSL translator exception.";
		return FAILED;
	}
}

Error webgpu_spirv_to_wgsl(const uint32_t *p_spirv_words, size_t p_word_count, String &r_wgsl, String &r_error) {
	WebGPUSpirvToWgslOptions default_opts;
	LocalVector<WebGPUResourceUsage> usages;
	return webgpu_spirv_to_wgsl(p_spirv_words, p_word_count, default_opts, r_wgsl, usages, r_error);
}
