// SPDX-License-Identifier: MIT
// Single-threaded sidecar: no SPIRV-Cross symbols or exception ABI in the engine.
#include "spirv_wgsl.hpp"

#include <algorithm>
#include <stdexcept>

// Godot's unhandled GLSL switch option returns OpUndef in SPIR-V.
// The WGSL emitter drops that return entirely. Materialize a legal typed
// return value for that otherwise undefined value. Do not change control flow
// or defined returns. This adapter is currently limited to scalar numerics.
class MiniCompiler : public spirv_cross::CompilerWGSL {
public:
	using CompilerWGSL::CompilerWGSL;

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
		return json + "]}";
	}

protected:
	struct Entry {
		uint32_t group, binding;
		std::string kind;
	};
	std::vector<Entry> entries;

	void emit_header() override {
		// CompilerWGSL can repeat code generation (e.g. f16 discovery).
		entries.clear();
		CompilerWGSL::emit_header();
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
		const auto &type = get<spirv_cross::SPIRType>(var.basetype);
		if (type.basetype == spirv_cross::SPIRType::SampledImage) {
			throw std::runtime_error("combined samplers outside Mini's supported manifest");
		}
		CompilerWGSL::emit_uniform(var);
		add(var, type_to_glsl(type, var.self));
	}

	void add(const spirv_cross::SPIRVariable &var, std::string kind) {
		const auto &opts = get_wgsl_options();
		const uint32_t group = get_decoration(var.self, spv::DecorationDescriptorSet);
		const uint32_t binding = get_decoration(var.self, spv::DecorationBinding);
		if (opts.resolve_binding_conflicts || (group == opts.push_constant_group && binding == opts.push_constant_binding)) {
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

extern "C" const char *translate(const uint32_t *words, uint32_t count) {
	manifest.clear();
	try {
		MiniCompiler compiler(words, count);
		compiler.materialize_undefined_returns();
		compiler.set_enabled_interface_variables(compiler.get_active_interface_variables());
		auto mini = compiler.get_wgsl_options();
		mini.push_constant_group = 3;
		mini.push_constant_binding = 120;
		compiler.set_wgsl_options(mini);
		auto options = compiler.get_common_options();
		options.vertex.flip_vert_y = true;
		compiler.set_common_options(options);
		result = compiler.compile();
		if (!compiler.get_warnings().empty()) {
			result = compiler.get_warnings().front().message;
			return nullptr;
		}
		manifest = compiler.binding_manifest();
		return result.c_str();
	} catch (const std::exception &e) {
		result = e.what();
		return nullptr;
	}
}
