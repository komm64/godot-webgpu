/**************************************************************************/
/*  tint_wrapper.cpp                                                      */
/**************************************************************************/
/*                       This file is part of:                            */
/*                           GODOT ENGINE                                 */
/*                      https://godotengine.org                           */
/**************************************************************************/
/* Compiled with C++20 in the Tint build environment.  Wraps Tint's       */
/* SPIR-V reader + WGSL writer behind a simple C-compatible interface     */
/* so that the main Godot driver code (C++17) never includes Tint headers.*/
/**************************************************************************/

#include "tint_wrapper.h"

#include "src/tint/api/tint.h"
#include "src/tint/lang/core/ir/builder.h"
#include "src/tint/lang/core/ir/control_instruction.h"
#include "src/tint/lang/core/ir/core_builtin_call.h"
#include "src/tint/lang/core/ir/function.h"
#include "src/tint/lang/core/ir/load.h"
#include "src/tint/lang/core/ir/module.h"
#include "src/tint/lang/core/ir/store.h"
#include "src/tint/lang/core/ir/user_call.h"
#include "src/tint/lang/core/ir/var.h"
#include "src/tint/lang/core/type/pointer.h"
#include "src/tint/lang/spirv/reader/reader.h"
#include "src/tint/lang/wgsl/writer/common/options.h"
#include "src/tint/lang/wgsl/writer/writer.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// Wrap uniform loads of scalar workgroup variables in workgroupBarrier() pairs
// so Tint's WGSL writer raises them into workgroupUniformLoad(&var) (see
// wgsl/writer/raise/raise.cc:ReplaceWorkgroupBarrier). This lets WGSL's static
// uniformity analysis accept subsequent workgroupBarrier() calls after
// branching on a workgroup-broadcast counter (e.g. SPD's last-workgroup check).
static void promote_workgroup_uniform_loads(tint::core::ir::Module &mod) {
	using namespace tint::core;

	auto is_barrier_call = [](ir::Instruction *inst) -> bool {
		if (auto *call = inst->As<ir::CoreBuiltinCall>()) {
			return call->Func() == BuiltinFn::kWorkgroupBarrier;
		}
		return false;
	};

	auto fn_calls_barrier = [&](ir::Function *fn) -> bool {
		if (!fn || !fn->Block()) {
			return false;
		}
		for (auto *inst : *fn->Block()) {
			if (is_barrier_call(inst)) {
				return true;
			}
		}
		return false;
	};

	bool has_barrier = false;
	for (auto *inst : mod.Instructions()) {
		if (is_barrier_call(inst)) {
			has_barrier = true;
			break;
		}
	}
	if (!has_barrier) {
		return;
	}

	auto is_scalar_workgroup_load = [](ir::Instruction *inst) -> ir::Load * {
		auto *load = inst->As<ir::Load>();
		if (!load) {
			return nullptr;
		}
		// Only match direct loads from a scalar module-scope workgroup Var
		// (not indexed Access into a workgroup array, which may be non-uniform).
		auto *from_res = load->From()->As<ir::InstructionResult>();
		if (!from_res || !from_res->Instruction() || !from_res->Instruction()->Is<ir::Var>()) {
			return nullptr;
		}
		auto *ptr = load->From()->Type()->As<type::Pointer>();
		if (!ptr || ptr->AddressSpace() != AddressSpace::kWorkgroup || !ptr->StoreType()->IsScalar()) {
			return nullptr;
		}
		return load;
	};

	ir::Builder b{ mod };
	for (ir::Function *fn : mod.functions) {
		if (!fn || !fn->Block()) {
			continue;
		}
		bool has_control_flow = false;
		bool has_workgroup_store = false;
		tint::Vector<ir::Load *, 4> pure_loads;
		tint::Vector<ir::Load *, 4> post_barrier_loads;

		ir::Instruction *prev = nullptr;
		for (auto *inst : *fn->Block()) {
			if (inst->Is<ir::ControlInstruction>()) {
				has_control_flow = true;
			}
			if (auto *store = inst->As<ir::Store>()) {
				if (auto *ptr = store->To()->Type()->As<type::Pointer>();
						ptr && ptr->AddressSpace() == AddressSpace::kWorkgroup) {
					has_workgroup_store = true;
				}
			}
			if (auto *load = is_scalar_workgroup_load(inst)) {
				pure_loads.Push(load);
				if (prev) {
					bool after_barrier = is_barrier_call(prev);
					if (!after_barrier) {
						if (auto *uc = prev->As<ir::UserCall>()) {
							after_barrier = fn_calls_barrier(uc->Target());
						}
					}
					if (after_barrier) {
						post_barrier_loads.Push(load);
					}
				}
			}
			prev = inst;
		}

		auto &targets = (!has_control_flow && !has_workgroup_store) ? pure_loads : post_barrier_loads;
		for (auto *load : targets) {
			if (!load->prev || !is_barrier_call(load->prev)) {
				b.InsertBefore(load, [&] { b.Call(mod.Types().void_(), BuiltinFn::kWorkgroupBarrier); });
			}
			if (!load->next || !is_barrier_call(load->next)) {
				b.InsertAfter(load, [&] { b.Call(mod.Types().void_(), BuiltinFn::kWorkgroupBarrier); });
			}
		}
	}
}

void tint_wrapper_initialize() {
	tint::Initialize();
}

char *tint_wrapper_spirv_to_wgsl(const uint32_t *p_spirv_words, size_t p_word_count, char **r_error) {
	std::vector<uint32_t> words(p_spirv_words, p_spirv_words + p_word_count);

	auto set_error = [&](const std::string &reason) {
		if (r_error) {
			char *err = (char *)malloc(reason.size() + 1);
			if (err) {
				memcpy(err, reason.c_str(), reason.size() + 1);
			}
			*r_error = err;
		}
	};

	auto ir_res = tint::spirv::reader::ReadIR(words);
	if (ir_res != tint::Success) {
		set_error(ir_res.Failure().reason);
		return nullptr;
	}
	promote_workgroup_uniform_loads(ir_res.Get());

	// Allow all WGSL extensions and language features so Tint can emit
	// constructs like readonly storage textures without validation errors.
	tint::wgsl::writer::Options wgsl_options;
	wgsl_options.allowed_features = tint::wgsl::AllowedFeatures::Everything();
	// Godot's GLSL shaders use textureSample/dpdx in non-uniform control flow
	// (valid in Vulkan, but WGSL requires uniform control flow for derivatives).
	// This inserts `diagnostic(off, derivative_uniformity)` in the output.
	wgsl_options.allow_non_uniform_derivatives = true;

	auto result = tint::wgsl::writer::WgslFromIR(ir_res.Get(), wgsl_options);
	if (result != tint::Success) {
		set_error(result.Failure().reason);
		return nullptr;
	}

	const std::string &wgsl = result.Get().wgsl;
	char *out = (char *)malloc(wgsl.size() + 1);
	if (!out) {
		return nullptr;
	}
	memcpy(out, wgsl.c_str(), wgsl.size() + 1);
	return out;
}
