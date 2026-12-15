// SPDX-License-Identifier: MIT
// Single-threaded sidecar: no SPIRV-Cross symbols or exception ABI in the engine.
#include "spirv_wgsl.hpp"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <unordered_set>

// Godot's unhandled GLSL switch option returns OpUndef in SPIR-V.
// The WGSL emitter drops that return entirely. Materialize a legal typed
// return value for that otherwise undefined value. Do not change control flow
// or defined returns. This adapter is currently limited to scalar numerics.
class MiniCompiler : public spirv_cross::CompilerWGSL {
public:
	using CompilerWGSL::CompilerWGSL;
	static constexpr uint32_t sampler_binding_base = 256;
	void allow_split_combined_samplers() { split_combined_samplers = true; }

	void materialize_undefined_returns() {
		using namespace spirv_cross;
		std::vector<std::pair<BlockID, TypeID>> sites;
		ir.for_each_typed_id<SPIRFunction>([&](uint32_t, const SPIRFunction &fn) {
			const auto &type = get<SPIRType>(fn.return_type);
			if (type.pointer || type.vecsize != 1 || type.columns != 1 || !type.array.empty() ||
					(type.basetype != SPIRType::Int && type.basetype != SPIRType::UInt &&
							type.basetype != SPIRType::Float)) {
				return;
			}
			for (BlockID id : fn.blocks) {
				const SPIRBlock &block = get<SPIRBlock>(id);
				if (block.terminator == SPIRBlock::Return && block.return_value &&
						maybe_get<SPIRUndef>(block.return_value)) {
					sites.emplace_back(id, fn.return_type);
				}
			}
		});
		for (const auto &[block, type] : sites) {
			const uint32_t id = ir.increase_bound_by(1);
			ir.make_constant_null(id, type, false);
			get<SPIRBlock>(block).return_value = id;
		}
	}
	// Stock Mobile's non-comparison depth lookup uses the shadow atlas and
	// SAMPLER_LINEAR_CLAMP. This is not a general sampler remapper.
	void select_raster_vertex_inputs() {
		using namespace spirv_cross;
		using namespace spv;
		if (get_entry_point().model != ExecutionModelVertex) {
			return;
		}
		const auto active = get_active_interface_variables();
		const auto reflected = get_shader_resources(active);
		for (const auto &input : reflected.stage_inputs) {
			const auto &type = get_variable_data_type(get<SPIRVariable>(input.id));
			if (!has_decoration(input.id, DecorationLocation) ||
					has_decoration(input.id, DecorationComponent) || has_decoration(input.id, DecorationIndex) ||
					type.width != 32 || type.columns != 1 || type.vecsize < 1 || type.vecsize > 4 ||
					!type.array.empty() || (type.basetype != SPIRType::Float &&
							type.basetype != SPIRType::Int && type.basetype != SPIRType::UInt)) {
				throw std::runtime_error("Mobile: unsupported packed or non-scalar/vector vertex input");
			}
			vertex_locations.push_back(get_decoration(input.id, DecorationLocation));
		}
		std::sort(vertex_locations.begin(), vertex_locations.end());
		if (std::adjacent_find(vertex_locations.begin(), vertex_locations.end()) != vertex_locations.end()) {
			throw std::runtime_error("Mobile: duplicate vertex input location");
		}
		// The WGSL wrapper walks the entire entry-point interface for ordinary
		// inputs, even inputs that were declared but unused. Keep its actual
		// requirements consistent with the active locations above.
		auto &vars = get_entry_point().interface_variables;
		SmallVector<VariableID> kept;
		for (const auto id : vars) {
			const auto &var = get<SPIRVariable>(id);
			if (var.storage != StorageClassInput || !has_decoration(id, DecorationLocation) || active.count(id)) {
				kept.push_back(id);
			}
		}
		vars = std::move(kept);
	}

	void select_mobile_depth_linear_clamp() {
		using namespace spirv_cross;
		using namespace spv;
		mobile_fragment = get_entry_point().model == ExecutionModelFragment;
		if (!mobile_fragment) {
			return;
		}
		const auto reflected = get_shader_resources(get_active_interface_variables());
		for (const auto &res : reflected.separate_images) {
			if (has_slot(res.id, shadow_texture_binding)) {
				depth_image = res.id;
			}
		}
		for (const auto &res : reflected.separate_samplers) {
			if (has_slot(res.id, shadow_sampler_binding)) {
				depth_sampler = res.id;
			}
		}
		if (!depth_image || !depth_sampler) {
			return;
		}

		std::unordered_set<uint32_t> texture_loads, sampler_loads;
		for_each_instruction([&](const Instruction &i, const uint32_t *words) {
			if (i.op == OpLoad && i.length == 3) {
				if (words[2] == depth_image) {
					texture_loads.insert(words[1]);
				} else if (words[2] == depth_sampler) {
					sampler_loads.insert(words[1]);
				}
			}
		});
		std::unordered_set<uint32_t> images;
		for_each_instruction([&](const Instruction &i, const uint32_t *words) {
			if (i.op == OpSampledImage && i.length == 4 &&
					texture_loads.count(words[2]) && sampler_loads.count(words[3])) {
				images.insert(words[1]);
			}
		});
		if (images.empty()) {
			return; // E.g. an ordinary color material using linear clamp.
		}

		// The common case uses the separate sampler only for these reads. If a
		// sampler is also needed by some other texture, keep it in the layout.
		// Fail closed on aliases/users that we cannot prove consume the chosen
		// paired image solely through supported explicit LOD-zero operations.
		// This deliberately conservative pass also checks instruction literals;
		// a coincidental SPIR-V ID/literal match can reject an unfamiliar module.
		bool sampler_needed = false;
		for_each_instruction([&](const Instruction &i, const uint32_t *words) {
			for (uint32_t n = 0; n < i.length; ++n) {
				const uint32_t word = words[n];
				if (images.count(word)) {
					const bool defines_image = i.op == OpSampledImage && n == 1;
					if (!defines_image) {
						if (n != 2 || !is_explicit_lod_zero(i, words)) {
							throw std::runtime_error("Mobile depth: unsupported use of raw depth sampled image");
						}
						raw_depth_samples.insert(words[1]);
					}
				}
				if (word == depth_sampler && !(i.op == OpLoad && i.length == 3 && n == 2)) {
					throw std::runtime_error("Mobile depth: unsupported alias of regular sampler");
				}
				if (sampler_loads.count(word) &&
						!(i.op == OpLoad && n == 1) &&
						!(i.op == OpSampledImage && i.length == 4 && n == 3 && images.count(words[1]))) {
					if (i.op != OpSampledImage || i.length != 4 || n != 3) {
						throw std::runtime_error("Mobile depth: unsupported alias of loaded regular sampler");
					}
					sampler_needed = true;
				}
			}
		});
		for_each_block([&](const SPIRBlock &block) {
			auto check = [&](uint32_t id) {
				if (id == depth_sampler || images.count(id) || sampler_loads.count(id)) {
					throw std::runtime_error("Mobile depth: opaque sampler/image cannot escape the direct lookup");
				}
			};
			check(block.return_value);
			for (const auto &phi : block.phi_variables) {
				check(phi.local_variable);
			}
		});
		if (raw_depth_samples.empty()) {
			throw std::runtime_error("Mobile depth: no supported LOD-zero use found");
		}
		omit_depth_sampler = !sampler_needed;
	}

	// The Mini render driver ends the producer pass and supplies its resolved
	// color texture. A Vulkan input attachment read then maps to an unfiltered
	// load at this fragment's integer framebuffer coordinate, not a UV sample.
	void select_subpass_color() {
		using namespace spirv_cross;
		using namespace spv;
		const auto active = get_active_interface_variables();
		const auto reflected = get_shader_resources(active);
		if (get_entry_point().model != ExecutionModelFragment ||
				!get_execution_mode_bitset().get(ExecutionModeOriginUpperLeft) ||
				reflected.subpass_inputs.size() != 1) {
			throw std::runtime_error("Mobile subpass: expected one fragment color input");
		}
		const auto &res = reflected.subpass_inputs.front();
		const auto &type = get_variable_data_type(get<SPIRVariable>(res.id));
		const auto &sample = get<SPIRType>(type.image.type);
		if (!has_decoration(res.id, DecorationInputAttachmentIndex) ||
				get_decoration(res.id, DecorationInputAttachmentIndex) != 0 ||
				!has_decoration(res.id, DecorationDescriptorSet) || get_decoration(res.id, DecorationDescriptorSet) != 0 ||
				!has_decoration(res.id, DecorationBinding) || get_decoration(res.id, DecorationBinding) != 0 ||
				type.basetype != SPIRType::Image || type.image.dim != DimSubpassData ||
				type.image.ms || type.image.arrayed || !type.array.empty() ||
				sample.basetype != SPIRType::Float || sample.width != 32) {
			throw std::runtime_error("Mobile subpass: unsupported color attachment interface");
		}
		bool frag_position = false;
		for (const auto id : active) {
			if (has_decoration(id, DecorationBuiltIn)) {
				const auto builtin = get_decoration(id, DecorationBuiltIn);
				if (builtin == BuiltInViewIndex || builtin == BuiltInSampleId) {
					throw std::runtime_error("Mobile subpass: multiview or per-sample input is unsupported");
				}
				frag_position |= builtin == BuiltInFragCoord;
			}
		}
		if (!frag_position) {
			throw std::runtime_error("Mobile subpass: fragment coordinate is not available");
		}

		std::unordered_set<uint32_t> loads;
		for_each_instruction([&](const Instruction &i, const uint32_t *words) {
			if (i.op == OpLoad && i.length == 3 && words[2] == res.id) {
				loads.insert(words[1]);
			}
		});
		for_each_instruction([&](const Instruction &i, const uint32_t *words) {
			for (uint32_t n = 0; n < i.length; ++n) {
				if (words[n] == res.id && !(i.op == OpLoad && i.length == 3 && n == 2)) {
					throw std::runtime_error("Mobile subpass: unsupported attachment alias");
				}
				if (!loads.count(words[n]) || (i.op == OpLoad && n == 1)) {
					continue;
				}
				if (i.op != OpImageRead || i.length != 4 || n != 2) {
					throw std::runtime_error("Mobile subpass: expected a direct single-sample attachment read");
				}
				const auto &output = get<SPIRType>(words[0]);
				if (output.basetype != SPIRType::Float || output.width != 32 || output.vecsize != 4 ||
						output.columns != 1 || !output.array.empty()) {
					throw std::runtime_error("Mobile subpass: expected a vec4f color result");
				}
				subpass_reads.insert(words[1]);
			}
		});
		if (subpass_reads.empty()) {
			throw std::runtime_error("Mobile subpass: no attachment reads found");
		}
		subpass_color = res.id;
	}

	std::string binding_manifest() const {
		// Names are intentionally excluded. Only backend resource-type tokens and
		// numeric fields cross the ABI. Host cannot see user-defined identifiers.
		std::string json = "{\"bindings\":[";
		bool first = true;
		for (const auto &e : entries) {
			if (!first) {
				json += ',';
			}
			first = false;
			json += '[' + std::to_string(e.group) + ',' + std::to_string(e.binding) + ",\"" + e.kind + "\"]";
		}
		json += "],\"combined_samplers\":[";
		first = true;
		for (const auto &[group, texture, sampler] : combined_samplers) {
			if (!first) {
				json += ',';
			}
			first = false;
			json += '[' + std::to_string(group) + ',' + std::to_string(texture) + ',' + std::to_string(sampler) + ']';
		}
		json += "],\"overrides\":[";
		first = true;
		std::vector<uint32_t> ids;
		for (const auto &sp : get_specialization_constants()) {
			const auto &type = get_type(get_constant(sp.id).constant_type);
			if (type.vecsize != 1 || type.columns != 1 || !type.array.empty() ||
					type.basetype == spirv_cross::SPIRType::Struct ||
					std::find(ids.begin(), ids.end(), sp.constant_id) != ids.end()) {
				continue;
			}
			ids.push_back(sp.constant_id);
			if (!first) {
				json += ',';
			}
			first = false;
			json += std::to_string(sp.constant_id);
		}
		json += "],\"depth_linear_clamp\":[";
		if (!raw_depth_samples.empty()) {
			json += '[' + std::to_string(shadow_group) + ',' + std::to_string(shadow_texture_binding) +
					',' + std::to_string(shadow_group) + ',' + std::to_string(shadow_sampler_binding) + ']';
		}
		json += "],\"vertex_locations\":[";
		first = true;
		for (const uint32_t loc : vertex_locations) {
			if (!first) {
				json += ',';
			}
			first = false;
			json += std::to_string(loc);
		}
		return json + "]}";
	}

protected:
	static constexpr uint32_t shadow_group = 1;
	static constexpr uint32_t shadow_texture_binding = 4;
	static constexpr uint32_t shadow_sampler_binding = 14;
	static constexpr const char *depth_helper = "spvMiniDepthLinearClampLodZero";
	uint32_t depth_image = 0;
	uint32_t depth_sampler = 0;
	uint32_t subpass_color = 0;
	std::unordered_set<uint32_t> subpass_reads;
	std::unordered_set<uint32_t> raw_depth_samples;
	std::vector<uint32_t> vertex_locations;
	bool omit_depth_sampler = false;
	bool mobile_fragment = false;
	bool split_combined_samplers = false;
	std::vector<std::array<uint32_t, 3>> combined_samplers;

	bool has_slot(uint32_t id, uint32_t binding) const {
		return has_decoration(id, spv::DecorationDescriptorSet) && has_decoration(id, spv::DecorationBinding) &&
				get_decoration(id, spv::DecorationDescriptorSet) == shadow_group &&
				get_decoration(id, spv::DecorationBinding) == binding;
	}

	template <class Callback>
	void for_each_block(Callback callback) const {
		using namespace spirv_cross;
		ir.for_each_typed_id<SPIRFunction>([&](uint32_t, const SPIRFunction &fn) {
			for (BlockID id : fn.blocks) {
				callback(get<SPIRBlock>(id));
			}
		});
	}

	template <class Callback>
	void for_each_instruction(Callback callback) const {
		for_each_block([&](const spirv_cross::SPIRBlock &block) {
			for (const auto &i : block.ops) {
				callback(i, stream(i));
			}
		});
	}

	std::string type_to_glsl(const spirv_cross::SPIRType &type, uint32_t id = 0) override {
		if (subpass_color && type.basetype == spirv_cross::SPIRType::Image && type.image.dim == spv::DimSubpassData) {
			return "texture_2d<f32>";
		}
		return CompilerWGSL::type_to_glsl(type, id);
	}

	void emit_instruction(const spirv_cross::Instruction &i) override {
		if (subpass_color && i.op == spv::OpImageRead && i.length == 4) {
			const uint32_t *words = stream(i);
			if (subpass_reads.count(words[1])) {
				emit_op(words[0], words[1], "textureLoad(" + to_name(subpass_color) + ", vec2i(" +
						builtin_to_glsl(spv::BuiltInFragCoord, spv::StorageClassInput) + ".xy), 0)", false);
				return;
			}
		}
		CompilerWGSL::emit_instruction(i);
	}

	void emit_sampled_image_op(uint32_t result_type, uint32_t result_id, uint32_t image_id, uint32_t sampler_id) override {
		if (!raw_depth_samples.empty()) {
			auto *image = maybe_get_backing_variable(image_id);
			auto *sampler = maybe_get_backing_variable(sampler_id);
			if (sampler && sampler->self == depth_sampler &&
					(!image || (image->self != depth_image && is_depth_image(image->self)))) {
				throw std::runtime_error("Mobile depth: regular sampler also targets an unknown or unsupported depth image");
			}
		}
		CompilerWGSL::emit_sampled_image_op(result_type, result_id, image_id, sampler_id);
	}

	bool is_explicit_lod_zero(const spirv_cross::Instruction &i, const uint32_t *words) const {
		using namespace spirv_cross;
		if (i.op != spv::OpImageSampleExplicitLod || i.length != 6 || words[4] != spv::ImageOperandsLodMask) {
			return false;
		}
		const auto *lod = maybe_get<SPIRConstant>(words[5]);
		if (!lod || lod->specialization) {
			return false;
		}
		const auto &type = get<SPIRType>(lod->constant_type);
		return type.basetype == SPIRType::Float && type.width == 32 && type.vecsize == 1 &&
				type.columns == 1 && type.array.empty() && lod->scalar_f32() == 0.0f;
	}

	static bool is_raw_sampler_op(spv::Op op) {
		using namespace spv;
		switch (op) {
			case OpImageSampleImplicitLod:
			case OpImageSampleExplicitLod:
			case OpImageSampleProjImplicitLod:
			case OpImageSampleProjExplicitLod:
			case OpImageGather:
			case OpImageSparseSampleImplicitLod:
			case OpImageSparseSampleExplicitLod:
			case OpImageSparseSampleProjImplicitLod:
			case OpImageSparseSampleProjExplicitLod:
			case OpImageSparseGather:
				return true;
			default:
				return false;
		}
	}

	std::string to_texture_op(const spirv_cross::Instruction &i, bool sparse, bool *forward,
			spirv_cross::SmallVector<uint32_t> &inherited_expressions) override {
		using namespace spirv_cross;
		const uint32_t *words = stream(i);
		if (i.length < 4 || !raw_depth_samples.count(words[1])) {
			if (mobile_fragment && i.length >= 4 && is_raw_sampler_op(spv::Op(i.op))) {
				const auto *pair = maybe_get<SPIRCombinedImageSampler>(words[2]);
				const uint32_t img = pair ? uint32_t(pair->image) : words[2];
				const auto *backing = maybe_get_backing_variable(img);
				if (is_depth_image(words[2]) || is_depth_image(img) || (backing && is_depth_image(backing->self))) {
					throw std::runtime_error("Mobile depth: raw depth sample outside the supported depth/sampler pair or operation");
				}
			}
			return CompilerWGSL::to_texture_op(i, sparse, forward, inherited_expressions);
		}
		const auto *combined = maybe_get<SPIRCombinedImageSampler>(words[2]);
		auto *image = combined ? maybe_get_backing_variable(combined->image) : nullptr;
		auto *sampler = combined ? maybe_get_backing_variable(combined->sampler) : nullptr;
		const auto &result_type = get<SPIRType>(words[0]);
		const auto &coord_type = expression_type(words[3]);
		if (sparse || !image || image->self != depth_image || !sampler || sampler->self != depth_sampler ||
				!is_depth_image(depth_image) || is_depth_image(depth_sampler) ||
				!is_explicit_lod_zero(i, words) ||
				result_type.basetype != SPIRType::Float || result_type.width != 32 ||
				result_type.vecsize != 4 || result_type.columns != 1 || !result_type.array.empty() ||
				coord_type.basetype != SPIRType::Float || coord_type.width != 32 ||
				coord_type.vecsize != 2 || coord_type.columns != 1 || !coord_type.array.empty()) {
			throw std::runtime_error("Mobile depth: expected direct 2D depth sample, regular sampler, and f32 LOD 0");
		}
		const auto &type = expression_type(combined->image);
		if (type.image.dim != spv::Dim2D || type.image.arrayed || type.image.ms || type.image.sampled != 1) {
			throw std::runtime_error("Mobile depth: only a single-sampled 2D depth atlas is supported");
		}
		inherited_expressions.push_back(words[3]);
		*forward = false;
		return remap_swizzle(result_type, 1,
				std::string(depth_helper) + '(' + to_expression(combined->image) +
				", " + to_unpacked_expression(words[3]) + ')');
	}

	struct Entry {
		uint32_t group, binding;
		std::string kind;
	};
	std::vector<Entry> entries;

	void emit_header() override {
		// CompilerWGSL can repeat code generation (e.g. f16 discovery).
		entries.clear();
		combined_samplers.clear();
		CompilerWGSL::emit_header();
		if (!raw_depth_samples.empty()) {
			// Clamp normalized coordinates to avoid overflow on conversion and to
			// emulate edge replication. texel-center accounting uses -0.5.
			statement("fn ", depth_helper, "(atlas: texture_depth_2d, uv: vec2f) -> f32 {");
			statement("  let dims = vec2f(textureDimensions(atlas, 0));");
			statement("  let p = clamp(uv, vec2f(0), vec2f(1)) * dims - vec2f(0.5);");
			statement("  let lo = vec2i(floor(p));");
			statement("  let w = fract(p);");
			statement("  let edge = vec2i(dims) - vec2i(1);");
			statement("  let a = clamp(lo, vec2i(0), edge);");
			statement("  let b = clamp(lo + vec2i(1), vec2i(0), edge);");
			statement("  let x0 = mix(textureLoad(atlas, a, 0), textureLoad(atlas, vec2i(b.x, a.y), 0), w.x);");
			statement("  let x1 = mix(textureLoad(atlas, vec2i(a.x, b.y), 0), textureLoad(atlas, b, 0), w.x);");
			statement("  return mix(x0, x1, w.y);");
			statement("}");
			statement("");
		}
	}

	void emit_buffer_block(const spirv_cross::SPIRVariable &var) override {
		CompilerWGSL::emit_buffer_block(var);
		const auto &type = get<spirv_cross::SPIRType>(var.basetype);
		const bool storage = var.storage == spv::StorageClassStorageBuffer ||
			has_decoration(type.self, spv::DecorationBufferBlock);
		const char *kind = storage
			? (get_buffer_block_flags(var.self).get(spv::DecorationNonWritable) ? "storage, read" : "storage, read_write")
			: "uniform";
		add(var, kind);
	}

	void emit_push_constant_block(const spirv_cross::SPIRVariable &var) override {
		const auto &opts = get_wgsl_options();
		if (has_decoration(var.self, spv::DecorationDescriptorSet) ||
				has_decoration(var.self, spv::DecorationBinding)) {
			throw std::runtime_error("unsupported decorated push constant");
		}
		CompilerWGSL::emit_push_constant_block(var);
		put(opts.push_constant_group, opts.push_constant_binding, "push");
	}

	void emit_uniform(const spirv_cross::SPIRVariable &var) override {
		if (omit_depth_sampler && var.self == depth_sampler) {
			return;
		}
		const auto &type = get<spirv_cross::SPIRType>(var.basetype);
		if (type.basetype == spirv_cross::SPIRType::SampledImage) {
			if (!split_combined_samplers || !type.array.empty()) {
				throw std::runtime_error("only single Mobile combined samplers are supported");
			}
			const auto image_kind = type_to_glsl(type, var.self);
			if (image_kind.find("texture_depth") == 0) {
				throw std::runtime_error("combined depth-comparison samplers are not supported");
			}
			// The WGSL backend already splits this SPIR-V resource. Reflect the
			// same original slot and its reserved synthetic sampler slot.
			const uint32_t group = get_decoration(var.self, spv::DecorationDescriptorSet);
			const uint32_t binding = get_decoration(var.self, spv::DecorationBinding);
			const uint32_t sampler = binding + sampler_binding_base;
			add(var, image_kind);
			put(group, sampler, "sampler");
			combined_samplers.push_back({group, binding, sampler});
			CompilerWGSL::emit_uniform(var);
			return;
		}
		CompilerWGSL::emit_uniform(var);
		add(var, type_to_glsl(type, var.self));
	}

	void add(const spirv_cross::SPIRVariable &var, std::string kind) {
		const auto &opts = get_wgsl_options();
		const uint32_t group = get_decoration(var.self, spv::DecorationDescriptorSet);
		const uint32_t binding = get_decoration(var.self, spv::DecorationBinding);
		if (opts.resolve_binding_conflicts || (split_combined_samplers && binding >= sampler_binding_base) ||
				(group == opts.push_constant_group && binding == opts.push_constant_binding)) {
			throw std::runtime_error("binding map is not identity or uses reserved push constant slot");
		}
		put(group, binding, std::move(kind));
	}

	void put(uint32_t group, uint32_t binding, std::string kind) {
		for (const auto &e : entries) {
			if (e.group == group && e.binding == binding) {
				throw std::runtime_error("duplicate translated resource slot");
			}
		}
		entries.push_back({group, binding, std::move(kind)});
	}

};

static std::string result;
static std::string manifest;

extern "C" const char *translation_error() {
	return result.c_str();
}

extern "C" const char *translation_manifest() {
	return manifest.c_str();
}

static const char *translate_impl(const uint32_t *words, uint32_t count, bool raster, bool canvas = false, bool subpass = false, bool particle_copy = false) {
	manifest.clear();
	try {
		if (raster && (count < 5 || words[1] < 0x00010400)) {
			throw std::runtime_error("Mobile: SPIR-V 1.4 or later is required for the explicit entry-point interface");
		}
		MiniCompiler compiler(words, count);
		compiler.materialize_undefined_returns();
		if (raster) {
			compiler.allow_split_combined_samplers();
			compiler.select_raster_vertex_inputs();
			if (subpass) {
				compiler.select_subpass_color();
			} else if (!canvas) {
				compiler.select_mobile_depth_linear_clamp();
			}
		}
		compiler.set_enabled_interface_variables(compiler.get_active_interface_variables());
		auto mini = compiler.get_wgsl_options();
		mini.combined_sampler_binding_offset = MiniCompiler::sampler_binding_base;
		mini.push_constant_group = 3;
		mini.push_constant_binding = 120;
		compiler.set_wgsl_options(mini);
		auto options = compiler.get_common_options();
		options.vertex.flip_vert_y = true;
		compiler.set_common_options(options);
		result = compiler.compile();
		for (const auto &warning : compiler.get_warnings()) {
			// Stock copy deliberately bitcasts -INF for inactive particles.
			// Keep unrelated/non-run-time nonfinite and all other diagnostics fatal.
			if (particle_copy && warning.kind == spirv_cross::WGSL_WARNING_NON_FINITE_CONSTANT &&
					warning.message.find("in function '") != std::string::npos &&
					result.find("spvNonFinite(0xff800000u") != std::string::npos) {
				continue;
			}
			result = warning.message;
			return nullptr;
		}
		manifest = compiler.binding_manifest();
		return result.c_str();
	} catch (const std::exception &e) {
		result = e.what();
		return nullptr;
	}
}


extern "C" const char *translate(const uint32_t *words, uint32_t count) {
	return translate_impl(words, count, false);
}

extern "C" const char *translate_mobile(const uint32_t *words, uint32_t count, uint32_t flags) {
	return translate_impl(words, count, true, (flags & 1) != 0, (flags & 2) != 0, (flags & 4) != 0);
}
