/*
 * Copyright 2026 Ludicon LLC
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * At your option, you may choose to accept this material under either:
 *  1. The Apache License, Version 2.0, found at <http://www.apache.org/licenses/LICENSE-2.0>, or
 *  2. The MIT License, found at <http://opensource.org/licenses/MIT>.
 */

#include "spirv_wgsl.hpp"
#include "GLSL.std.450.h"
#include <algorithm>
#include <assert.h>
#include <functional>
#include <cmath>
#include <set>
#include <stdio.h>
#include <string.h>

using namespace SPIRV_CROSS_SPV_HEADER_NAMESPACE;
using namespace SPIRV_CROSS_NAMESPACE;
using namespace std;

static inline uint32_t round_up(uint32_t value, uint32_t alignment)
{
	return (value + alignment - 1) / alignment * alignment;
}

static const char *const swizzle_components = "xyzw";

// The storage buffers which stand in for images, see CompilerWGSL::is_buffer_image().
static const struct
{
	const char *name;
	const char *texel;
	uint32_t texel_size;
} buffer_image_layouts[] = {
	{ "spvAtomicImageU32", "atomic<u32>", 4 },
	{ "spvAtomicImageI32", "atomic<i32>", 4 },
	{ "spvBufferImageU32", "u32", 4 },
	{ "spvBufferImageVec2U", "vec2u", 8 },
};

string CompilerWGSL::compile()
{
	ir.fixup_reserved_names();

	// WGSL is close enough to modern Vulkan GLSL that we can reuse most of the GLSL code paths.
	options.es = false;
	options.version = 450;
	options.vulkan_semantics = true;
	options.flatten_multidimensional_arrays = false;
	options.force_zero_initialized_variables = false;

	backend.float_literal_suffix = true;
	backend.double_literal_suffix = false;
	backend.long_long_literal_suffix = false;
	backend.uint32_t_literal_suffix = true;
	backend.int16_t_literal_suffix = "";
	backend.uint16_t_literal_suffix = "u";
	backend.basic_int_type = "i32";
	backend.basic_uint_type = "u32";
	backend.discard_literal = "discard";
	backend.demote_literal = "discard";
	backend.boolean_mix_function = "";
	backend.nonuniform_qualifier = "";
	backend.swizzle_is_function = false;
	backend.shared_is_implied = false;
	backend.unsized_array_supported = true;
	backend.explicit_struct_type = false;
	backend.use_initializer_list = false;
	backend.use_typed_initializer_list = false;
	backend.can_declare_struct_inline = true;
	backend.can_declare_arrays_inline = true;
	backend.native_row_major_matrix = false;
	backend.use_constructor_splatting = true;
	backend.allow_precision_qualifiers = false;
	backend.can_swizzle_scalar = false;
	backend.can_return_array = true;
	backend.array_is_value_type = true;
	backend.array_is_value_type_in_buffer_blocks = true;
	backend.comparison_image_samples_scalar = true;
	backend.support_case_fallthrough = false;
	backend.use_array_constructor = false;
	backend.support_precise_qualifier = false;
	backend.supports_extensions = false;
	backend.supports_empty_struct = false;
	backend.support_64bit_switch = false;
	control_flow.infinite_loop_header = "loop";
	control_flow.support_do_while = false;
	control_flow.merge_case_labels = true;
	control_flow.switch_requires_default = true;
	control_flow.support_complex_for_loop = false;
	control_flow.strip_condition_parentheses = true;
	// Switch cases never fall through in WGSL, reaching the end of a case exits the switch.
	control_flow.unreachable_requires_switch_break = false;
	// A function must not reach its end without returning a value, even when that end is unreachable.
	control_flow.unreachable_requires_return = true;
	control_flow.bounded_loops = true;

	auto &execution = get_entry_point();
	if (execution.model != ExecutionModelVertex && execution.model != ExecutionModelFragment &&
	    execution.model != ExecutionModelGLCompute)
	{
		SPIRV_CROSS_THROW("WGSL only supports vertex, fragment and compute shaders.");
	}

	// WGSL does not support function overloading, so make sure all function names are unique.
	// In library modules, exported functions claim their names first so that they are preserved.
	{
		unordered_set<string> function_names;
		if (ir.is_library_module)
			for (auto export_id : ir.library_exported_functions)
				function_names.insert(to_name(export_id));

		ir.for_each_typed_id<SPIRFunction>(
		    [&](uint32_t id, SPIRFunction &)
		    {
			    if (ir.is_library_module ? is_library_export(id) : id == ir.default_entry_point)
				    return;
			    auto name = to_name(id);
			    if (function_names.count(name))
			    {
				    name = join(name, "_", id);
				    set_name(id, name);
			    }
			    function_names.insert(name);
		    });
	}

	// Unlike GLSL, struct declarations carry the buffer layout in WGSL, so structurally identical structs
	// with different layouts (e.g. a std140 struct and its function-local copy) cannot be merged.
	// The parser aliases such structs, undo that here, and do not call fixup_type_alias().
	ir.for_each_typed_id<SPIRType>([&](uint32_t, SPIRType &type) { type.type_alias = 0; });
	fixup_anonymous_struct_names();
	build_function_control_flow_graphs_and_analyze();
	update_active_builtins();
	analyze_image_and_sampler_usage();
	analyze_atomics();
	analyze_unread_images();
	analyze_read_write_images();
	if (wgsl_options.resolve_binding_conflicts)
		resolve_binding_conflicts();
	analyze_mutable_temporaries();
	analyze_single_store_variables();
	analyze_16bit_integers();
	analyze_workgroup_uniform_loads();
	prepare_buffer_layouts();
	find_scalar_uniform_layouts();
	analyze_active_resources();
	analyze_texture_usage();
	if (!depth_alias_bindings.empty())
		analyze_definitions();
	ir.for_each_typed_id<SPIRFunction>([&](uint32_t id, SPIRFunction &func) {
		// The hooks belong to the parsed function and survive subsequent compile() calls.
		if (uniform_copy_hooks.insert(id).second)
			func.fixup_hooks_in.push_back([this, id]() { emit_uniform_copies(get<SPIRFunction>(id)); });
	});

	uint32_t pass_count = 0;
	do
	{
		reset(pass_count);

		// Move constructor for this type is broken on GCC 4.9 ...
		buffer.reset();

		pointer_parameters.clear();
		resource_array_accesses.clear();
		active_resource_override.clear();
		depth_alias_conditions.clear();
		private_arrays.clear();
		private_types.clear();
		used_local_names.clear();
		local_variable_names.clear();
		warnings.clear();

		emit_header();
		emit_resources();

		if (ir.is_library_module)
		{
			// Emit each exported function as a free function. emit_function recursively emits callees,
			// so internal helpers are picked up too.
			for (auto export_id : ir.library_exported_functions)
				emit_function(get<SPIRFunction>(export_id), Bitset());
			emit_private_arrays();
		}
		else
		{
			emit_function(get<SPIRFunction>(ir.default_entry_point), Bitset());
			emit_private_arrays();
			emit_entry_point_wrapper();
		}

		pass_count++;
	} while (is_forcing_recompilation());

	return buffer.str();
}

void CompilerWGSL::require_enable(bool &flag)
{
	if (!flag)
	{
		flag = true;
		force_recompile();
	}
}

bool CompilerWGSL::is_library_export(uint32_t func_id) const
{
	auto &exports = ir.library_exported_functions;
	return find(exports.begin(), exports.end(), FunctionID(func_id)) != exports.end();
}

bool CompilerWGSL::implicit_lod_allowed() const
{
	// Library functions may be called from any stage. WGSL only enforces the fragment stage restriction of
	// implicit LOD sampling for functions reachable from an entry point, so keep the source semantics.
	return ir.is_library_module || get_entry_point().model == ExecutionModelFragment;
}

string CompilerWGSL::get_entry_point_wrapper_name() const
{
	auto &name = get_entry_point().name;
	bool valid =
	    !name.empty() && !isdigit(static_cast<unsigned char>(name[0])) && name != "_" && name.compare(0, 2, "__") != 0;
	for (auto c : name)
		if (!isalnum(static_cast<unsigned char>(c)) && c != '_')
			valid = false;
	return valid ? name : "main";
}

static const char *const warning_names[WGSL_WARNING_COUNT] = {
	"non-finite-constant",
	"depth-compare-lod",
	"ignored-bias",
	"weak-compare-exchange",
	"ignored-builtin",
	"atomic-min-max-emulation",
};

const char *CompilerWGSL::get_warning_name(WGSLWarning kind)
{
	return kind < WGSL_WARNING_COUNT ? warning_names[kind] : "unknown";
}

bool CompilerWGSL::get_warning_from_name(const string &name, WGSLWarning &kind)
{
	for (uint32_t i = 0; i < WGSL_WARNING_COUNT; i++)
	{
		if (name == warning_names[i])
		{
			kind = WGSLWarning(i);
			return true;
		}
	}
	return false;
}

void CompilerWGSL::set_warning_enabled(WGSLWarning kind, bool enabled)
{
	if (enabled)
		disabled_warnings &= ~(1u << kind);
	else
		disabled_warnings |= 1u << kind;
}

bool CompilerWGSL::is_warning_enabled(WGSLWarning kind) const
{
	return (disabled_warnings & (1u << kind)) == 0;
}

string CompilerWGSL::warning_location()
{
	if (!current_function)
		return "at module scope";
	if (!ir.is_library_module && current_function->self == ir.default_entry_point)
		return join("in function '", get_inner_entry_point_name(), "'");
	return join("in function '", to_name(current_function->self), "'");
}

void CompilerWGSL::warn(WGSLWarning kind, const string &message)
{
	if (!is_warning_enabled(kind))
		return;

	// The same construct may be visited several times, e.g. once for every use of a constant.
	for (auto &w : warnings)
		if (w.kind == kind && w.message == message)
			return;

	warnings.push_back({ kind, message });
}

string CompilerWGSL::get_inner_entry_point_name() const
{
	auto &execution = get_entry_point();
	switch (execution.model)
	{
	case ExecutionModelVertex:
		return "vert_main";
	case ExecutionModelFragment:
		return "frag_main";
	default:
		return "comp_main";
	}
}

void CompilerWGSL::emit_header()
{
	bool emitted = false;
	if (requires_f16)
	{
		statement("enable f16;");
		emitted = true;
	}
	if (requires_clip_distances)
	{
		statement("enable clip_distances;");
		emitted = true;
	}
	if (requires_dual_source_blending)
	{
		statement("enable dual_source_blending;");
		emitted = true;
	}
	if (requires_subgroups)
	{
		statement("enable subgroups;");
		emitted = true;
	}
	if (uses_implicit_derivatives && wgsl_options.allow_non_uniform_derivatives)
	{
		statement("diagnostic(off, derivative_uniformity);");
		emitted = true;
	}
	if (emitted)
		statement("");

	emit_helper_functions();
}

static const char *const umul_hi_names[4] = {
	"spvUMulHigh",
	"spvUMulHigh2",
	"spvUMulHigh3",
	"spvUMulHigh4",
};

static const char *const umul_hi_types[4] = {
	"u32",
	"vec2u",
	"vec3u",
	"vec4u",
};

void CompilerWGSL::emit_helper_functions()
{
	for (auto &function : bitcast_16bit_functions)
		statement(function.second);
	if (!bitcast_16bit_functions.empty())
		statement("");

	std::set<uint32_t> buffer_layouts;
	for (auto *images : { &atomic_images, &read_write_images })
		for (auto &id : *images)
			if (is_resource_active(id))
				buffer_layouts.insert(buffer_image_layout(id));
	for (uint32_t layout : buffer_layouts)
	{
		statement("struct ", buffer_image_layouts[layout].name);
		begin_scope();
		statement("size : vec4u,");
		statement("texels : array<", buffer_image_layouts[layout].texel, ">,");
		end_scope();
		statement("");
	}
	if (!buffer_layouts.empty())
	{
		// Out of bounds writes are discarded, and reads return zero.
		statement("fn spvBufferImageTexel(size : vec4u, coord : vec3u, first_texel : u32, read_only : bool) -> u32");
		begin_scope();
		statement("if (any(coord >= size.xyz))");
		begin_scope();
		statement("return select(0u, 1u, read_only);");
		end_scope();
		statement("return first_texel + (coord.z * size.y + coord.y) * size.w + coord.x;");
		end_scope();
		statement("");
	}

	if (requires_non_finite_helper)
	{
		// WGSL rejects infinity and NaN in constant expressions, but function calls are evaluated at runtime.
		statement("fn spvNonFinite(bits : u32) -> f32");
		begin_scope();
		statement("return bitcast<f32>(bits);");
		end_scope();
		statement("");
	}

	if (requires_inverse_2x2)
	{
		statement("fn spvInverse2x2(m : mat2x2f) -> mat2x2f");
		begin_scope();
		statement("let det = m[0][0] * m[1][1] - m[0][1] * m[1][0];");
		statement("return mat2x2f(m[1][1], -m[0][1], -m[1][0], m[0][0]) * (1.0f / det);");
		end_scope();
		statement("");
	}

	if (requires_inverse_3x3)
	{
		statement("fn spvInverse3x3(m : mat3x3f) -> mat3x3f");
		begin_scope();
		statement("let c0 = cross(m[1], m[2]);");
		statement("let c1 = cross(m[2], m[0]);");
		statement("let c2 = cross(m[0], m[1]);");
		statement("let det = dot(m[0], c0);");
		statement("return transpose(mat3x3f(c0, c1, c2)) * (1.0f / det);");
		end_scope();
		statement("");
	}

	if (requires_inverse_4x4)
	{
		statement("fn spvInverse4x4(m : mat4x4f) -> mat4x4f");
		begin_scope();
		statement("let a00 = m[0][0]; let a01 = m[0][1]; let a02 = m[0][2]; let a03 = m[0][3];");
		statement("let a10 = m[1][0]; let a11 = m[1][1]; let a12 = m[1][2]; let a13 = m[1][3];");
		statement("let a20 = m[2][0]; let a21 = m[2][1]; let a22 = m[2][2]; let a23 = m[2][3];");
		statement("let a30 = m[3][0]; let a31 = m[3][1]; let a32 = m[3][2]; let a33 = m[3][3];");
		statement("let b00 = a00 * a11 - a01 * a10;");
		statement("let b01 = a00 * a12 - a02 * a10;");
		statement("let b02 = a00 * a13 - a03 * a10;");
		statement("let b03 = a01 * a12 - a02 * a11;");
		statement("let b04 = a01 * a13 - a03 * a11;");
		statement("let b05 = a02 * a13 - a03 * a12;");
		statement("let b06 = a20 * a31 - a21 * a30;");
		statement("let b07 = a20 * a32 - a22 * a30;");
		statement("let b08 = a20 * a33 - a23 * a30;");
		statement("let b09 = a21 * a32 - a22 * a31;");
		statement("let b10 = a21 * a33 - a23 * a31;");
		statement("let b11 = a22 * a33 - a23 * a32;");
		statement("let det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;");
		statement("return mat4x4f(");
		statement("    a11 * b11 - a12 * b10 + a13 * b09, a02 * b10 - a01 * b11 - a03 * b09, "
		          "a31 * b05 - a32 * b04 + a33 * b03, a22 * b04 - a21 * b05 - a23 * b03,");
		statement("    a12 * b08 - a10 * b11 - a13 * b07, a00 * b11 - a02 * b08 + a03 * b07, "
		          "a32 * b02 - a30 * b05 - a33 * b01, a20 * b05 - a22 * b02 + a23 * b01,");
		statement("    a10 * b10 - a11 * b08 + a13 * b06, a01 * b08 - a00 * b10 - a03 * b06, "
		          "a30 * b04 - a31 * b02 + a33 * b00, a21 * b02 - a20 * b04 - a23 * b00,");
		statement("    a11 * b07 - a10 * b09 - a12 * b06, a00 * b09 - a01 * b07 + a02 * b06, "
		          "a31 * b01 - a30 * b03 - a32 * b00, a20 * b03 - a21 * b01 + a22 * b00) * (1.0f / det);");
		end_scope();
		statement("");
	}

	for (uint32_t i = 0; i < 4; i++)
	{
		if (!requires_umul_hi[i])
			continue;
		const char *type = umul_hi_types[i];
		string mask = i == 0 ? "0xffffu" : join(type, "(0xffffu)");
		string shift = i == 0 ? "16u" : join(type, "(16u)");
		statement("fn ", umul_hi_names[i], "(a : ", type, ", b : ", type, ") -> ", type);
		begin_scope();
		statement("let al = a & ", mask, ";");
		statement("let ah = a >> ", shift, ";");
		statement("let bl = b & ", mask, ";");
		statement("let bh = b >> ", shift, ";");
		statement("let p0 = al * bl;");
		statement("let p1 = ah * bl;");
		statement("let p2 = al * bh;");
		statement("let p3 = ah * bh;");
		statement("let mid = (p0 >> ", shift, ") + (p1 & ", mask, ") + (p2 & ", mask, ");");
		statement("return p3 + (p1 >> ", shift, ") + (p2 >> ", shift, ") + (mid >> ", shift, ");");
		end_scope();
		statement("");
	}
}

void CompilerWGSL::replace_illegal_names()
{
	static const unordered_set<string> keywords = {
		// Keywords
		"alias",
		"break",
		"case",
		"const",
		"const_assert",
		"continue",
		"continuing",
		"default",
		"diagnostic",
		"discard",
		"else",
		"enable",
		"false",
		"fn",
		"for",
		"if",
		"let",
		"loop",
		"override",
		"requires",
		"return",
		"struct",
		"switch",
		"true",
		"var",
		"while",
		// Reserved words
		"NULL",
		"Self",
		"abstract",
		"active",
		"alignas",
		"alignof",
		"as",
		"asm",
		"asm_fragment",
		"async",
		"attribute",
		"auto",
		"await",
		"become",
		"cast",
		"catch",
		"class",
		"co_await",
		"co_return",
		"co_yield",
		"coherent",
		"column_major",
		"common",
		"compile",
		"compile_fragment",
		"concept",
		"const_cast",
		"consteval",
		"constexpr",
		"constinit",
		"crate",
		"debugger",
		"decltype",
		"delete",
		"demote",
		"demote_to_helper",
		"do",
		"dynamic_cast",
		"enum",
		"explicit",
		"export",
		"extends",
		"extern",
		"external",
		"fallthrough",
		"filter",
		"final",
		"finally",
		"friend",
		"from",
		"fxgroup",
		"get",
		"goto",
		"groupshared",
		"highp",
		"impl",
		"implements",
		"import",
		"inline",
		"instanceof",
		"interface",
		"layout",
		"lowp",
		"macro",
		"macro_rules",
		"match",
		"mediump",
		"meta",
		"mod",
		"module",
		"move",
		"mut",
		"mutable",
		"namespace",
		"new",
		"nil",
		"noexcept",
		"noinline",
		"nointerpolation",
		"non_coherent",
		"noncoherent",
		"noperspective",
		"null",
		"nullptr",
		"of",
		"operator",
		"package",
		"packoffset",
		"partition",
		"pass",
		"patch",
		"pixelfragment",
		"precise",
		"precision",
		"premerge",
		"priv",
		"protected",
		"pub",
		"public",
		"readonly",
		"ref",
		"regardless",
		"register",
		"reinterpret_cast",
		"require",
		"resource",
		"restrict",
		"self",
		"set",
		"shared",
		"sizeof",
		"smooth",
		"snorm",
		"static",
		"static_assert",
		"static_cast",
		"std",
		"subroutine",
		"super",
		"target",
		"template",
		"this",
		"thread_local",
		"throw",
		"trait",
		"try",
		"type",
		"typedef",
		"typeid",
		"typename",
		"typeof",
		"union",
		"unless",
		"unorm",
		"unsafe",
		"unsized",
		"use",
		"using",
		"varying",
		"virtual",
		"volatile",
		"wgsl",
		"where",
		"with",
		"writeonly",
		"yield",
		// Predeclared types and enumerants. These can be shadowed, but it is confusing and it breaks the generated code.
		"bool",
		"f16",
		"f32",
		"i32",
		"u32",
		"vec2",
		"vec3",
		"vec4",
		"vec2f",
		"vec3f",
		"vec4f",
		"vec2i",
		"vec3i",
		"vec4i",
		"vec2u",
		"vec3u",
		"vec4u",
		"vec2h",
		"vec3h",
		"vec4h",
		"mat2x2",
		"mat2x3",
		"mat2x4",
		"mat3x2",
		"mat3x3",
		"mat3x4",
		"mat4x2",
		"mat4x3",
		"mat4x4",
		"mat2x2f",
		"mat2x3f",
		"mat2x4f",
		"mat3x2f",
		"mat3x3f",
		"mat3x4f",
		"mat4x2f",
		"mat4x3f",
		"mat4x4f",
		"mat2x2h",
		"mat2x3h",
		"mat2x4h",
		"mat3x2h",
		"mat3x3h",
		"mat3x4h",
		"mat4x2h",
		"mat4x3h",
		"mat4x4h",
		"array",
		"atomic",
		"ptr",
		"sampler",
		"sampler_comparison",
		"texture_1d",
		"texture_2d",
		"texture_2d_array",
		"texture_3d",
		"texture_cube",
		"texture_cube_array",
		"texture_multisampled_2d",
		"texture_depth_2d",
		"texture_depth_2d_array",
		"texture_depth_cube",
		"texture_depth_cube_array",
		"texture_depth_multisampled_2d",
		"texture_storage_1d",
		"texture_storage_2d",
		"texture_storage_2d_array",
		"texture_storage_3d",
		"texture_external",
		"function",
		"private",
		"workgroup",
		"uniform",
		"storage",
		"read",
		"write",
		"read_write",
		// Builtin functions.
		"all",
		"any",
		"select",
		"arrayLength",
		"abs",
		"acos",
		"acosh",
		"asin",
		"asinh",
		"atan",
		"atanh",
		"atan2",
		"ceil",
		"clamp",
		"cos",
		"cosh",
		"countLeadingZeros",
		"countOneBits",
		"countTrailingZeros",
		"cross",
		"degrees",
		"determinant",
		"distance",
		"dot",
		"exp",
		"exp2",
		"extractBits",
		"faceForward",
		"firstLeadingBit",
		"firstTrailingBit",
		"floor",
		"fma",
		"fract",
		"frexp",
		"insertBits",
		"inverseSqrt",
		"ldexp",
		"length",
		"log",
		"log2",
		"max",
		"min",
		"mix",
		"modf",
		"normalize",
		"pow",
		"quantizeToF16",
		"radians",
		"reflect",
		"refract",
		"reverseBits",
		"round",
		"saturate",
		"sign",
		"sin",
		"sinh",
		"smoothstep",
		"sqrt",
		"step",
		"tan",
		"tanh",
		"transpose",
		"trunc",
		"dpdx",
		"dpdxCoarse",
		"dpdxFine",
		"dpdy",
		"dpdyCoarse",
		"dpdyFine",
		"fwidth",
		"fwidthCoarse",
		"fwidthFine",
		"textureDimensions",
		"textureGather",
		"textureGatherCompare",
		"textureLoad",
		"textureNumLayers",
		"textureNumLevels",
		"textureNumSamples",
		"textureSample",
		"textureSampleBias",
		"textureSampleCompare",
		"textureSampleCompareLevel",
		"textureSampleGrad",
		"textureSampleLevel",
		"textureSampleBaseClampToEdge",
		"textureStore",
		"atomicLoad",
		"atomicStore",
		"atomicAdd",
		"atomicSub",
		"atomicMax",
		"atomicMin",
		"atomicAnd",
		"atomicOr",
		"atomicXor",
		"atomicExchange",
		"atomicCompareExchangeWeak",
		"pack4x8snorm",
		"pack4x8unorm",
		"pack2x16snorm",
		"pack2x16unorm",
		"pack2x16float",
		"unpack4x8snorm",
		"unpack4x8unorm",
		"unpack2x16snorm",
		"unpack2x16unorm",
		"unpack2x16float",
		"storageBarrier",
		"textureBarrier",
		"workgroupBarrier",
		"workgroupUniformLoad",
		"bitcast",
		// Names used by the backend.
		"stage_input",
		"stage_output",
		"SPIRV_Cross_Input",
		"SPIRV_Cross_Output",
		"vert_main",
		"frag_main",
		"comp_main",
	};

	CompilerGLSL::replace_illegal_names(keywords);
	CompilerGLSL::replace_illegal_names();

	// WGSL does not allow "_" as an identifier, or identifiers starting with "__".
	auto fixup = [](string &name)
	{
		if (name == "_")
			name.clear();
		else if (name.compare(0, 2, "__") == 0)
			name = "u" + name;
	};

	ir.for_each_typed_id<SPIRVariable>([&](uint32_t id, SPIRVariable &) { fixup(ir.meta[id].decoration.alias); });
	ir.for_each_typed_id<SPIRFunction>([&](uint32_t id, SPIRFunction &) { fixup(ir.meta[id].decoration.alias); });
	ir.for_each_typed_id<SPIRType>(
	    [&](uint32_t id, SPIRType &type)
	    {
		    fixup(ir.meta[id].decoration.alias);
		    for (auto &member : ir.meta[type.self].members)
		    {
			    fixup(member.alias);
		    }
	    });
}

void CompilerWGSL::emit_block_hints(const SPIRBlock &)
{
	// WGSL has no control flow attributes.
}

string CompilerWGSL::to_name(uint32_t id, bool allow_alias) const
{
	if (pointer_parameters.count(id))
		return join("(*", CompilerGLSL::to_name(id, allow_alias), ")");
	return CompilerGLSL::to_name(id, allow_alias);
}

string CompilerWGSL::to_qualifiers_glsl(uint32_t)
{
	return "";
}

string CompilerWGSL::scalar_type_name(const SPIRType &type) const
{
	switch (type.basetype)
	{
	case SPIRType::Boolean:
		return "bool";
	case SPIRType::Int:
		return "i32";
	case SPIRType::UInt:
		return "u32";
	case SPIRType::Float:
		return "f32";
	case SPIRType::Half:
		return "f16";
	default:
		SPIRV_CROSS_THROW(join("Scalar type ", base_type_name(type), " is not supported in WGSL."));
	}
}

string CompilerWGSL::base_type_name(const SPIRType &type)
{
	switch (type.basetype)
	{
	case SPIRType::SByte:
		return "int8";
	case SPIRType::UByte:
		return "uint8";
	case SPIRType::Short:
		return "int16";
	case SPIRType::UShort:
		return "uint16";
	case SPIRType::Int64:
		return "int64";
	case SPIRType::UInt64:
		return "uint64";
	case SPIRType::Double:
		return "double";
	case SPIRType::BFloat16:
		return "bfloat16";
	case SPIRType::AtomicCounter:
		return "atomic counter";
	case SPIRType::AccelerationStructure:
		return "acceleration structure";
	case SPIRType::RayQuery:
		return "ray query";
	default:
		break;
	}

	if (type.op == OpTypeCooperativeMatrixKHR)
		return "cooperative matrix";
	return join("(base type ", uint32_t(type.basetype), ")");
}

static const char *const override_sized_array_error =
    "An array sized by a specialization constant, other than as a workgroup variable, is not supported in WGSL.";

static bool is_override_sized_array(const SPIRType &type)
{
	return !type.array.empty() && !type.array_size_literal.back();
}

string CompilerWGSL::type_to_glsl(const SPIRType &type, uint32_t id)
{
	if (is_physical_pointer(type))
		SPIRV_CROSS_THROW("Buffer device addresses are not supported in WGSL.");

	if (type.pointer && type.parent_type)
		return type_to_glsl(get<SPIRType>(type.parent_type), id);

	if (!type.array.empty())
	{
		auto &element = get<SPIRType>(type.parent_type);
		// WGSL only allows an array sized by an override as the store type of a workgroup variable. Its element
		// type cannot be sized by one.
		bool allowed = allow_override_sized_array;
		allow_override_sized_array = false;
		if (!type.array_size_literal.back() && !allowed)
			SPIRV_CROSS_THROW(override_sized_array_error);
		string elem = type_to_glsl(element, id);
		if (!type.array_size_literal.back())
			return join("array<", elem, ", ", to_expression(type.array.back()), ">");
		else if (type.array.back() == 0)
			return join("array<", elem, ">");
		else
			return join("array<", elem, ", ", type.array.back(), ">");
	}

	switch (type.basetype)
	{
	case SPIRType::Struct:
		return to_name(type.self);

	case SPIRType::Image:
	case SPIRType::SampledImage:
		return image_type_glsl(type, id);

	case SPIRType::Sampler:
		return is_comparison_sampler(id) ? "sampler_comparison" : "sampler";

	case SPIRType::Void:
		return "void";

	case SPIRType::Half:
		if (!requires_f16)
		{
			requires_f16 = true;
			force_recompile();
		}
		break;

	case SPIRType::Boolean:
	case SPIRType::Int:
	case SPIRType::UInt:
	case SPIRType::Float:
		break;

	case SPIRType::Short:
	case SPIRType::UShort:
		if (lower_16bit_integers)
		{
			auto wide_type = type;
			wide_type.basetype = type.basetype == SPIRType::Short ? SPIRType::Int : SPIRType::UInt;
			wide_type.width = 32;
			return type_to_glsl(wide_type, id);
		}
		SPIRV_CROSS_THROW(join("Type ", base_type_name(type), " is not supported in WGSL."));

	default:
		SPIRV_CROSS_THROW(join("Type ", base_type_name(type), " is not supported in WGSL."));
	}

	string scalar = scalar_type_name(type);
	const char *suffix = nullptr;
	switch (type.basetype)
	{
	case SPIRType::Int:
		suffix = "i";
		break;
	case SPIRType::UInt:
		suffix = "u";
		break;
	case SPIRType::Float:
		suffix = "f";
		break;
	case SPIRType::Half:
		suffix = "h";
		break;
	default:
		break;
	}

	if (type.vecsize > 4 || type.columns > 4)
		SPIRV_CROSS_THROW("Vectors and matrices with more than 4 components are not supported in WGSL.");

	if (type.columns > 1)
	{
		if (suffix)
			return join("mat", type.columns, "x", type.vecsize, suffix);
		else
			return join("mat", type.columns, "x", type.vecsize, "<", scalar, ">");
	}
	else if (type.vecsize > 1)
	{
		if (suffix)
			return join("vec", type.vecsize, suffix);
		else
			return join("vec", type.vecsize, "<", scalar, ">");
	}
	else
		return scalar;
}

string CompilerWGSL::type_to_array_glsl(const SPIRType &, uint32_t)
{
	// Arrays are part of the type in WGSL.
	return "";
}

bool CompilerWGSL::is_depth_texture(uint32_t id)
{
	if (auto *combined = maybe_get<SPIRCombinedImageSampler>(id))
		id = combined->image;

	if (is_depth_image(id))
		return true;

	if (auto *var = maybe_get_backing_variable(id))
		return is_depth_image(var->self);

	return false;
}

bool CompilerWGSL::is_comparison_sampler(uint32_t id) const
{
	return id != 0 && comparison_ids.count(id) != 0;
}

string CompilerWGSL::image_format_to_wgsl(ImageFormat fmt) const
{
	switch (fmt)
	{
	case ImageFormatRgba8:
		return "rgba8unorm";
	case ImageFormatRgba8Snorm:
		return "rgba8snorm";
	case ImageFormatRgba8ui:
		return "rgba8uint";
	case ImageFormatRgba8i:
		return "rgba8sint";
	case ImageFormatRgba16ui:
		return "rgba16uint";
	case ImageFormatRgba16i:
		return "rgba16sint";
	case ImageFormatRgba16f:
		return "rgba16float";
	case ImageFormatR32ui:
		return "r32uint";
	case ImageFormatR32i:
		return "r32sint";
	case ImageFormatR32f:
		return "r32float";
	case ImageFormatRg32ui:
		return "rg32uint";
	case ImageFormatRg32i:
		return "rg32sint";
	case ImageFormatRg32f:
		return "rg32float";
	case ImageFormatRgba32ui:
		return "rgba32uint";
	case ImageFormatRgba32i:
		return "rgba32sint";
	case ImageFormatRgba32f:
		return "rgba32float";
	case ImageFormatR8:
		return "r8unorm";
	case ImageFormatR8Snorm:
		return "r8snorm";
	case ImageFormatR8ui:
		return "r8uint";
	case ImageFormatR8i:
		return "r8sint";
	case ImageFormatRg8:
		return "rg8unorm";
	case ImageFormatRg8Snorm:
		return "rg8snorm";
	case ImageFormatRg8ui:
		return "rg8uint";
	case ImageFormatRg8i:
		return "rg8sint";
	case ImageFormatR16ui:
		return "r16uint";
	case ImageFormatR16i:
		return "r16sint";
	case ImageFormatR16f:
		return "r16float";
	case ImageFormatRg16ui:
		return "rg16uint";
	case ImageFormatRg16i:
		return "rg16sint";
	case ImageFormatRg16f:
		return "rg16float";
	// WebGPU has no 16-bit normalized storage formats; the Godot driver backs
	// these images with rgba16float textures.
	case ImageFormatR16:
	case ImageFormatR16Snorm:
	case ImageFormatRg16:
	case ImageFormatRg16Snorm:
	case ImageFormatRgba16:
	case ImageFormatRgba16Snorm:
		return "rgba16float";
	case ImageFormatRgb10A2:
		return "rgb10a2unorm";
	case ImageFormatRgb10a2ui:
		return "rgb10a2uint";
	case ImageFormatR11fG11fB10f:
		return "rg11b10ufloat";
	default:
		SPIRV_CROSS_THROW("Storage image format is not supported in WGSL.");
	}
}

string CompilerWGSL::image_access_to_wgsl(const SPIRType &, uint32_t id)
{
	auto *var = maybe_get_backing_variable(id);
	uint32_t var_id = var ? uint32_t(var->self) : id;
	bool non_readable = has_decoration(var_id, DecorationNonReadable);
	bool non_writable = has_decoration(var_id, DecorationNonWritable);
	if (!non_writable && unread_images.count(var_id))
		return "write"; // Only few formats support read_write.
	if (non_readable && !non_writable)
		return "write";
	else if (non_writable && !non_readable)
		return "read";
	else
		return "read_write";
}

bool CompilerWGSL::is_storage_image_type(const SPIRType &type, uint32_t id)
{
	if (type.image.sampled != 2 || type.image.dim == DimSubpassData)
		return false;
	return type.image.ms || type.image.dim == DimCube || !wgsl_options.read_only_storage_images_as_sampled ||
	       image_access_to_wgsl(type, id) != "read";
}

string CompilerWGSL::image_type_glsl(const SPIRType &type, uint32_t id, bool)
{
	auto &imagetype = get<SPIRType>(type.image.type);
	string dim;
	switch (type.image.dim)
	{
	case Dim1D:
		dim = "1d";
		break;
	case Dim2D:
		dim = "2d";
		break;
	case Dim3D:
		dim = "3d";
		break;
	case DimCube:
		dim = "cube";
		break;
	case DimSubpassData:
		dim = "2d";
		break;
	default:
		SPIRV_CROSS_THROW("Image dimension is not supported in WGSL.");
	}

	if (type.image.arrayed)
	{
		if (type.image.dim != Dim2D && type.image.dim != DimCube)
			SPIRV_CROSS_THROW("Only 2D and cube textures can be arrayed in WGSL.");
		dim += "_array";
	}

	if (is_storage_image_type(type, id))
	{
		if (type.image.ms)
			SPIRV_CROSS_THROW("Multisampled storage textures are not supported in WGSL.");
		if (type.image.dim == DimCube)
			SPIRV_CROSS_THROW("Cube storage textures are not supported in WGSL.");
		ImageFormat format = type.image.format;
		if (format == ImageFormatUnknown && imagetype.basetype == SPIRType::Float)
			format = wgsl_options.default_float_storage_image_format;
		return join("texture_storage_", dim, "<", image_format_to_wgsl(format), ", ", image_access_to_wgsl(type, id),
		            ">");
	}

	bool depth = is_depth_image(id);
	if (type.image.ms)
	{
		if ((type.image.dim != Dim2D && type.image.dim != DimSubpassData) || type.image.arrayed)
			SPIRV_CROSS_THROW("Only non-arrayed 2D multisampled textures are supported in WGSL.");
		return depth ? "texture_depth_multisampled_2d" :
		               join("texture_multisampled_2d<", scalar_type_name(imagetype), ">");
	}

	if (depth)
	{
		if (type.image.dim != Dim2D && type.image.dim != DimCube)
			SPIRV_CROSS_THROW("Only 2D and cube depth textures are supported in WGSL.");
		return join("texture_depth_", dim);
	}

	return join("texture_", dim, "<", scalar_type_name(imagetype), ">");
}

// Keys for the struct members and variables accessed with atomic operations.
static inline uint64_t atomic_member_key(uint32_t type_id, uint32_t index)
{
	return (uint64_t(type_id) << 32) | index;
}

static inline uint64_t atomic_variable_key(uint32_t var_id)
{
	return (uint64_t(~0u) << 32) | var_id;
}

enum
{
	ATOMIC_MIN_MAX_SIGNED = 1,
	ATOMIC_MIN_MAX_UNSIGNED = 2
};

string CompilerWGSL::wrap_atomic(const SPIRType &type, const string &base, uint64_t key)
{
	if (!type.array.empty())
	{
		string elem = wrap_atomic(get<SPIRType>(type.parent_type), base, key);
		if (!type.array_size_literal.back())
			return join("array<", elem, ", ", to_expression(type.array.back()), ">");
		else if (type.array.back() == 0)
			return join("array<", elem, ">");
		else
			return join("array<", elem, ", ", type.array.back(), ">");
	}

	if (type.basetype != SPIRType::Int && type.basetype != SPIRType::UInt)
		return base;
	if (type.vecsize != 1)
		SPIRV_CROSS_THROW("Atomics are only supported on scalar types in WGSL.");
	auto atomic_type = type;
	atomic_type.basetype = atomic_target_basetype(key, type.basetype);
	return join("atomic<", scalar_type_name(atomic_type), ">");
}

string CompilerWGSL::address_space(StorageClass storage) const
{
	switch (storage)
	{
	case StorageClassFunction:
		return "function";
	case StorageClassPrivate:
	case StorageClassInput:
	case StorageClassOutput:
		return "private";
	case StorageClassWorkgroup:
		return "workgroup";
	case StorageClassUniform:
	case StorageClassPushConstant:
		return "uniform";
	case StorageClassStorageBuffer:
		return "storage";
	default:
		SPIRV_CROSS_THROW("Address space is not supported in WGSL.");
	}
}

string CompilerWGSL::ptr_type(const SPIRType &pointee, StorageClass storage, uint32_t id)
{
	string space = address_space(storage);
	allow_override_sized_array = storage == StorageClassWorkgroup;
	string base = type_to_glsl(pointee, id);
	allow_override_sized_array = false;
	if (space == "storage")
		return join("ptr<storage, ", base, ", read_write>");
	return join("ptr<", space, ", ", base, ">");
}

string CompilerWGSL::variable_decl(const SPIRType &type, const string &name, uint32_t id)
{
	return join("var ", name, " : ", type_to_glsl(type, id));
}

string CompilerWGSL::variable_decl(const SPIRVariable &variable)
{
	auto &type = get_variable_data_type(variable);
	string space;
	switch (variable.storage)
	{
	case StorageClassPrivate:
	case StorageClassInput:
	case StorageClassOutput:
		space = "<private>";
		break;
	case StorageClassWorkgroup:
		space = "<workgroup>";
		break;
	default:
		break;
	}

	allow_override_sized_array = variable.storage == StorageClassWorkgroup;
	string type_name = type_to_glsl(type, variable.self);
	allow_override_sized_array = false;
	if (variable_is_atomic(variable.self))
		type_name = wrap_atomic(type, type_name, atomic_variable_key(variable.self));
	string initializer;
	if (variable.loop_variable && variable.static_expression)
	{
		uint32_t expr = variable.static_expression;
		if (ir.ids[expr].get_type() != TypeUndef)
			initializer = to_unpacked_expression(variable.static_expression);
	}
	else if (variable.initializer && variable.storage != StorageClassWorkgroup)
	{
		uint32_t expr = variable.initializer;
		if (ir.ids[expr].get_type() != TypeUndef)
			initializer = to_initializer_expression(variable);
	}

	// Function local variables infer their type from the initializer. Module scope declarations keep it.
	if (!initializer.empty() && variable.storage == StorageClassFunction)
		return join("var ", to_name(variable.self), " = ", initializer);

	auto res = join("var", space, " ", to_name(variable.self), " : ", type_name);
	if (!initializer.empty())
		res += join(" = ", initializer);
	return res;
}

string CompilerWGSL::to_initializer_expression(const SPIRVariable &var)
{
	return to_unpacked_expression(var.initializer);
}

string CompilerWGSL::builtin_to_glsl(BuiltIn builtin, StorageClass storage)
{
	switch (builtin)
	{
	case BuiltInPosition:
		return "gl_Position";
	case BuiltInPointSize:
		return "gl_PointSize";
	case BuiltInClipDistance:
		return "gl_ClipDistance";
	case BuiltInFragCoord:
		return "gl_FragCoord";
	case BuiltInFragDepth:
		return "gl_FragDepth";
	case BuiltInFrontFacing:
		return "gl_FrontFacing";
	case BuiltInVertexIndex:
		return "gl_VertexIndex";
	case BuiltInInstanceIndex:
		return "gl_InstanceIndex";
	case BuiltInSampleId:
		return "gl_SampleID";
	case BuiltInSampleMask:
		return storage == StorageClassInput ? "gl_SampleMaskIn" : "gl_SampleMask";
	case BuiltInLocalInvocationId:
		return "gl_LocalInvocationID";
	case BuiltInLocalInvocationIndex:
		return "gl_LocalInvocationIndex";
	case BuiltInGlobalInvocationId:
		return "gl_GlobalInvocationID";
	case BuiltInWorkgroupId:
		return "gl_WorkGroupID";
	case BuiltInNumWorkgroups:
		return "gl_NumWorkGroups";
	case BuiltInWorkgroupSize:
	{
		SpecializationConstant wg_x, wg_y, wg_z;
		ID workgroup_size_id = get_work_group_size_specialization_constants(wg_x, wg_y, wg_z);
		if (workgroup_size_id)
		{
			auto &c = get<SPIRConstant>(workgroup_size_id);
			if (c.specialization)
				return constant_expression(c);
		}
		require_enable(uses_workgroup_size_constant);
		return "gl_WorkGroupSize";
	}
	case BuiltInSubgroupSize:
		return "gl_SubgroupSize";
	case BuiltInSubgroupLocalInvocationId:
		return "gl_SubgroupInvocationID";
	default:
		return CompilerGLSL::builtin_to_glsl(builtin, storage);
	}
}

string CompilerWGSL::wgsl_builtin_name(BuiltIn builtin, StorageClass storage) const
{
	auto &execution = get_entry_point();
	switch (builtin)
	{
	case BuiltInPosition:
		if (execution.model != ExecutionModelVertex || storage != StorageClassOutput)
			return "";
		return "position";
	case BuiltInFragCoord:
		return "position";
	case BuiltInFragDepth:
		return "frag_depth";
	case BuiltInFrontFacing:
		return "front_facing";
	case BuiltInVertexIndex:
		return "vertex_index";
	case BuiltInInstanceIndex:
		return "instance_index";
	case BuiltInSampleId:
		return "sample_index";
	case BuiltInSampleMask:
		return "sample_mask";
	case BuiltInLocalInvocationId:
		return "local_invocation_id";
	case BuiltInLocalInvocationIndex:
		return "local_invocation_index";
	case BuiltInGlobalInvocationId:
		return "global_invocation_id";
	case BuiltInWorkgroupId:
		return "workgroup_id";
	case BuiltInNumWorkgroups:
		return "num_workgroups";
	case BuiltInSubgroupSize:
		return "subgroup_size";
	case BuiltInSubgroupLocalInvocationId:
		return "subgroup_invocation_id";
	case BuiltInClipDistance:
		if (execution.model != ExecutionModelVertex || storage != StorageClassOutput)
			return "";
		return "clip_distances";
	default:
		return "";
	}
}

string CompilerWGSL::wgsl_builtin_type(BuiltIn builtin) const
{
	switch (builtin)
	{
	case BuiltInPosition:
	case BuiltInFragCoord:
		return "vec4f";
	case BuiltInFragDepth:
		return "f32";
	case BuiltInFrontFacing:
		return "bool";
	case BuiltInLocalInvocationId:
	case BuiltInGlobalInvocationId:
	case BuiltInWorkgroupId:
	case BuiltInNumWorkgroups:
		return "vec3u";
	case BuiltInClipDistance:
		return join("array<f32, ", clip_distance_count, ">");
	default:
		return "u32";
	}
}

string CompilerWGSL::bitcast_glsl_op(const SPIRType &out_type, const SPIRType &in_type)
{
	if (out_type.basetype == in_type.basetype && out_type.width == in_type.width)
		return "";
	if (out_type.basetype == SPIRType::Short || out_type.basetype == SPIRType::UShort ||
	    in_type.basetype == SPIRType::Short || in_type.basetype == SPIRType::UShort ||
	    (out_type.vecsize != in_type.vecsize &&
	     (out_type.basetype == SPIRType::Half || in_type.basetype == SPIRType::Half)))
		return bitcast_16bit_function(out_type, in_type);
	return join("bitcast<", type_to_glsl(out_type), ">");
}

string CompilerWGSL::non_finite_float_expression(uint32_t bits)
{
	require_enable(requires_non_finite_helper);

	const char *description = "nan";
	if (bits == 0x7f800000u)
		description = "inf";
	else if (bits == 0xff800000u)
		description = "-inf";

	warn(WGSL_WARNING_NON_FINITE_CONSTANT,
	     join("Constant ", description, " ", warning_location(),
	          " is computed at runtime with spvNonFinite(), since WGSL does not allow infinity or NaN in "
	          "constant expressions.",
	          current_function ? "" : " Module scope constants cannot call functions, so the output will not validate."));

	char print_buffer[32];
	snprintf(print_buffer, sizeof(print_buffer), "0x%xu", bits);
	return join("spvNonFinite(", print_buffer, " /* ", description, " */)");
}

string CompilerWGSL::convert_float_to_string(const SPIRConstant &c, uint32_t col, uint32_t row)
{
	float value = c.scalar_f32(col, row);
	if (get<SPIRType>(c.constant_type).basetype == SPIRType::Float && (std::isnan(value) || std::isinf(value)))
		return non_finite_float_expression(c.scalar(col, row));
	return CompilerGLSL::convert_float_to_string(c, col, row);
}

string CompilerWGSL::constant_expression_vector(const SPIRConstant &c, uint32_t vector)
{
	// The GLSL backend emits INT32_MIN as int(0x80000000), since negating a decimal literal may promote it to a
	// wider type. In WGSL the literal is an AbstractInt, so i32(-2147483648) is exact.
	auto expr = CompilerGLSL::constant_expression_vector(c, vector);
	static const string glsl_int_min = "int(0x80000000)";
	for (size_t pos = expr.find(glsl_int_min); pos != string::npos; pos = expr.find(glsl_int_min, pos))
		expr.replace(pos, glsl_int_min.size(), "i32(-2147483648)");
	return expr;
}

string CompilerWGSL::convert_half_to_string(const SPIRConstant &c, uint32_t col, uint32_t row)
{
	if (get<SPIRType>(c.constant_type).basetype != SPIRType::Half)
		return CompilerGLSL::convert_half_to_string(c, col, row);

	float value = c.scalar_f16(col, row);
	if (std::isinf(value))
		return join("f16(", non_finite_float_expression(value > 0.0f ? 0x7f800000u : 0xff800000u), ")");
	else if (std::isnan(value))
		return join("f16(", non_finite_float_expression(0x7fc00000u), ")");
	return join(format_float(value), "h");
}

string CompilerWGSL::to_ternary_expression(const SPIRType &, uint32_t select, uint32_t true_value, uint32_t false_value)
{
	return join("select(", to_unpacked_expression(false_value), ", ", to_unpacked_expression(true_value), ", ",
	            to_unpacked_expression(select), ")");
}

bool CompilerWGSL::is_pointer_parameter(const SPIRFunction::Parameter &arg) const
{
	auto &type = expression_type(arg.id);
	if (!type.pointer || arg.write_count == 0)
		return false;

	auto &pointee = get_pointee_type(type);
	if (pointee.basetype == SPIRType::Image || pointee.basetype == SPIRType::SampledImage ||
	    pointee.basetype == SPIRType::Sampler)
		return false;

	switch (type.storage)
	{
	case StorageClassFunction:
	case StorageClassPrivate:
	case StorageClassInput:
	case StorageClassOutput:
	case StorageClassWorkgroup:
	case StorageClassStorageBuffer:
		return true;
	default:
		return false;
	}
}

bool CompilerWGSL::skip_argument(uint32_t) const
{
	return false;
}

void CompilerWGSL::emit_function_prototype(SPIRFunction &func, const Bitset &)
{
	const bool is_entry_point = !ir.is_library_module && func.self == ir.default_entry_point;
	if (!is_entry_point)
		add_function_overload(func);

	// Avoid shadow declarations.
	used_local_names.insert(begin(local_variable_names), end(local_variable_names));
	local_variable_names = resource_names;

	string decl = "fn ";
	if (is_entry_point)
	{
		decl += get_inner_entry_point_name();
		processing_entry_point = true;
	}
	else
		decl += to_name(func.self);

	decl += "(";
	SmallVector<string> arglist;
	for (auto &arg : func.arguments)
	{
		add_local_variable_name(arg.id);

		auto &type = expression_type(arg.id);
		string name = CompilerGLSL::to_name(arg.id);

		const SPIRType &param_type = type.pointer ? get_pointee_type(type) : type;
		if (!param_type.array.empty() &&
		    (param_type.basetype == SPIRType::Image || param_type.basetype == SPIRType::SampledImage ||
		     param_type.basetype == SPIRType::Sampler))
		{
			SPIRV_CROSS_THROW(join("Passing a texture/sampler array ('", name, "') as a function parameter in '",
			                       to_name(func.self), "' is not supported in WGSL."));
		}

		if (is_pointer_parameter(arg))
		{
			pointer_parameters.insert(arg.id);
			arglist.push_back(join(name, " : ", ptr_type(get_pointee_type(type), type.storage, arg.id)));
		}
		else if (type.basetype == SPIRType::SampledImage)
		{
			arglist.push_back(join(name, " : ", type_to_glsl(type, arg.id)));
			arglist.push_back(
			    join(name, "_sampler : ", is_comparison_sampler(arg.id) ? "sampler_comparison" : "sampler"));
		}
		else
			arglist.push_back(join(name, " : ", type_to_glsl(type, arg.id)));

		if (depth_aliases_used.count(arg.id))
		{
			string alias_name = join(name, "_float");
			local_variable_names.insert(alias_name);
			arglist.push_back(join(alias_name, " : ", depth_alias_type(type)));
		}

		// Hold a pointer to the parameter so we can invalidate the readonly field if needed.
		auto *var = maybe_get<SPIRVariable>(arg.id);
		if (var)
			var->parameter = &arg;
	}

	if (is_entry_point && get_entry_point().model == ExecutionModelGLCompute)
	{
		// These parameters hide the private variables of the same name, see take_workgroup_inputs().
		SmallVector<StageIOMember> inputs;
		collect_stage_io(StorageClassInput, inputs);
		for (auto &m : take_workgroup_inputs(inputs))
			arglist.push_back(join(m.lhs, " : ", type_to_glsl(get<SPIRType>(m.type_id))));
	}

	decl += merge(arglist);
	decl += ")";

	auto &return_type = get<SPIRType>(func.return_type);
	if (return_type.basetype != SPIRType::Void)
		decl += join(" -> ", type_to_glsl(return_type));

	statement(decl);
}

string CompilerWGSL::to_func_call_arg(const SPIRFunction::Parameter &arg, uint32_t id)
{
	if (is_pointer_parameter(arg))
		return address_of_expression(to_expression(id));

	auto &type = expression_type(id);
	if (type.basetype == SPIRType::SampledImage)
		return join(to_image_expression(id), ", ", to_sampler_expression(id));

	auto *backing_var = maybe_get_backing_variable(id);
	if (backing_var && is_buffer_image(backing_var->self))
		SPIRV_CROSS_THROW("An image that is emitted as a buffer cannot be passed to a function.");

	// A function which samples a depth image parameter without a comparison also takes its float alias.
	string alias;
	if (depth_aliases_used.count(arg.id))
	{
		uint32_t alias_var = depth_alias_variable(id);
		if (!alias_var)
			SPIRV_CROSS_THROW("A depth image without a float alias is passed to a function which samples it without a comparison.");
		alias = join(", ", use_depth_alias(alias_var, depth_alias_conditions[arg.id]));
	}

	auto override_itr = active_resource_override.find(id);
	if (override_itr != active_resource_override.end())
		return override_itr->second + alias;

	// Make sure that we use the name of the original variable, and not the parameter alias.
	uint32_t name_id = id;
	auto *var = maybe_get<SPIRVariable>(id);
	if (var && var->basevariable)
		name_id = var->basevariable;
	return to_unpacked_expression(name_id) + alias;
}

string CompilerWGSL::to_image_expression(uint32_t id)
{
	auto *combined = maybe_get<SPIRCombinedImageSampler>(id);
	uint32_t img_id = combined ? uint32_t(combined->image) : id;
	auto itr = active_resource_override.find(img_id);
	if (itr != active_resource_override.end())
		return itr->second;
	return to_expression(img_id);
}

string CompilerWGSL::to_sampler_expression(uint32_t id)
{
	auto *combined = maybe_get<SPIRCombinedImageSampler>(id);
	if (combined && combined->sampler)
	{
		auto itr = active_resource_override.find(uint32_t(combined->sampler));
		if (itr != active_resource_override.end())
			return itr->second;
		return to_expression(combined->sampler);
	}

	uint32_t expr_id = combined ? uint32_t(combined->image) : id;
	auto itr = active_resource_override.find(expr_id);
	if (itr != active_resource_override.end())
		return itr->second + "_sampler";

	auto img_expr = to_expression(expr_id);
	auto index = img_expr.find_first_of('[');
	if (index == string::npos)
		return img_expr + "_sampler";
	else
		return img_expr.substr(0, index) + "_sampler" + img_expr.substr(index);
}

void CompilerWGSL::emit_sampled_image_op(uint32_t result_type, uint32_t result_id, uint32_t image_id, uint32_t samp_id)
{
	set<SPIRCombinedImageSampler>(result_id, result_type, image_id, samp_id);
}

// Atomics analysis. WGSL requires atomic types for any memory accessed with atomic operations.

void CompilerWGSL::analyze_mutable_temporaries()
{
	// SPIR-V values are immutable, so temporaries can be declared with let, except when the GLSL backend
	// implements a composite insert by copying the composite to a temporary and modifying it, or by
	// modifying the inserted-into composite in place.
	mutable_temporaries.clear();
	for (auto &id : ir.ids)
	{
		if (id.get_type() != TypeFunction)
			continue;
		auto &func = id.get<SPIRFunction>();
		for (auto block_id : func.blocks)
		{
			for (auto &i : get<SPIRBlock>(block_id).ops)
			{
				auto *ops = stream(i);
				auto op = static_cast<Op>(i.op);
				if (op == OpCompositeInsert)
				{
					mutable_temporaries.insert(ops[1]);
					mutable_temporaries.insert(ops[3]);
				}
				else if (op == OpVectorInsertDynamic)
				{
					mutable_temporaries.insert(ops[1]);
					mutable_temporaries.insert(ops[2]);
				}
			}
		}
	}
}

void CompilerWGSL::analyze_single_store_variables()
{
	// A function local variable can be declared with let at its first store if that store is the only write,
	// and the variable never escapes, i.e. it is only read with OpLoad, either directly or through access chains.
	single_store_variables.clear();
	variable_call_arguments.clear();
	uses_barriers = false;
	for (auto &id : ir.ids)
	{
		if (id.get_type() != TypeFunction)
			continue;
		auto &func = id.get<SPIRFunction>();

		unordered_map<uint32_t, uint32_t> store_counts;
		unordered_set<uint32_t> escaped;
		for (auto var_id : func.local_variables)
			store_counts[var_id] = 0;

		// Pointers derived from a local variable through access chains.
		unordered_map<uint32_t, uint32_t> derived;
		auto base_variable = [&](uint32_t ptr) -> uint32_t {
			if (store_counts.count(ptr))
				return ptr;
			auto itr = derived.find(ptr);
			return itr != derived.end() ? itr->second : 0;
		};

		for (auto block_id : func.blocks)
		{
			for (auto &i : get<SPIRBlock>(block_id).ops)
			{
				auto *ops = stream(i);
				auto op = static_cast<Op>(i.op);
				switch (op)
				{
				case OpLoad:
					break;

				case OpControlBarrier:
				case OpMemoryBarrier:
					uses_barriers = true;
					break;

				case OpAccessChain:
				case OpInBoundsAccessChain:
					if (uint32_t base = base_variable(ops[2]))
						derived[ops[1]] = base;
					// Indices may reference variables too, e.g. by mistake, so check them conservatively.
					for (uint32_t j = 3; j < i.length; j++)
						if (uint32_t base = base_variable(ops[j]))
							escaped.insert(base);
					break;

				case OpFunctionCall:
					for (uint32_t j = 3; j < i.length; j++)
					{
						uint32_t base = base_variable(ops[j]);
						if (!base)
							continue;
						variable_call_arguments[base].push_back({ ops[2], j - 3 });
						// Only whole variables can be passed by value, see to_func_call_arg().
						if (base != ops[j])
							escaped.insert(base);
					}
					break;

				case OpStore:
					if (store_counts.count(ops[0]))
						store_counts[ops[0]]++;
					else if (uint32_t base = base_variable(ops[0]))
						escaped.insert(base); // Partial writes through an access chain.
					if (uint32_t base = base_variable(ops[1]))
						escaped.insert(base);
					break;

				default:
					// Any other use (function calls, atomics, OpCopyMemory, extended instructions with
					// pointer arguments, ...) may write to the variable. Literals which happen to alias
					// a variable ID only make this conservative.
					for (uint32_t j = 0; j < i.length; j++)
						if (uint32_t base = base_variable(ops[j]))
							escaped.insert(base);
					break;
				}
			}
		}

		for (auto &count : store_counts)
		{
			auto &var = get<SPIRVariable>(count.first);
			if (count.second == 1 && !escaped.count(count.first) && !var.phi_variable && !var.loop_variable &&
			    !var.initializer)
				single_store_variables.insert(count.first);
		}
	}
}

bool CompilerWGSL::variable_can_be_let(uint32_t var_id) const
{
	return single_store_variables.count(var_id) && !variable_is_passed_by_pointer(var_id);
}

bool CompilerWGSL::variable_is_passed_by_pointer(uint32_t var_id) const
{
	auto itr = variable_call_arguments.find(var_id);
	if (itr == variable_call_arguments.end())
		return false;

	// Callees are emitted before their callers, so parameter write counts are known here.
	for (auto &call : itr->second)
	{
		auto &callee = get<SPIRFunction>(call.first);
		if (call.second >= callee.arguments.size() || is_pointer_parameter(callee.arguments[call.second]))
			return true;
	}
	return false;
}

bool CompilerWGSL::type_contains_array(const SPIRType &type) const
{
	if (!type.array.empty())
		return true;
	for (auto &member : type.member_types)
		if (type_contains_array(get<SPIRType>(member)))
			return true;
	return false;
}

uint64_t CompilerWGSL::private_memory_size()
{
	uint64_t total = uses_subpass_input ? 16 : 0; // gl_FragCoord may be declared without a SPIR-V variable.
	for (uint32_t type_id : private_types)
	{
		// The elements are packed whatever stride the array type is decorated with.
		uint64_t count = 1;
		while (!get<SPIRType>(type_id).array.empty())
		{
			auto &type = get<SPIRType>(type_id);
			count *= to_array_size_literal(type);
			type_id = type.parent_type;
		}
		uint32_t align, size;
		wgsl_layout(type_id, false, align, size);
		if (lower_16bit_integers)
		{
			// At most twice as large, because 16-bit integers are carried in 32 bits.
			align = max(align, 4u);
			size *= 2;
		}
		total = (total + align - 1) / align * align + count * round_up(size, align);
	}
	return total;
}

// Whether the function local variable is, or can be, emitted as a private variable. The value it keeps between
// calls is never read, since a variable without initializer is undefined until it is written.
bool CompilerWGSL::make_array_private(const SPIRVariable &var)
{
	if (private_arrays.count(var.self))
		return true;

	// Private variables count as different in every invocation, so barriers and subgroup operations could not
	// depend on them. Function parameters are pointers to the function address space.
	uint32_t type_id = get_variable_data_type_id(var);
	if (var.storage != StorageClassFunction || !type_contains_array(get<SPIRType>(type_id)) || uses_barriers ||
	    requires_subgroups || variable_is_passed_by_pointer(var.self))
		return false;

	// All private variables of a shader together are limited to 8192 bytes.
	private_types.push_back(type_id);
	if (private_memory_size() > 8192)
	{
		private_types.pop_back();
		return false;
	}

	// The name is unique in this function and at module scope, but functions emitted earlier may use it.
	string name = to_name(var.self);
	if (used_local_names.count(name))
	{
		update_name_cache(local_variable_names, used_local_names, name);
		set_name(var.self, name);
	}
	resource_names.insert(name);
	private_arrays.insert(var.self);
	return true;
}

void CompilerWGSL::emit_private_arrays()
{
	// Declarations at module scope can follow their uses.
	std::set<uint32_t> sorted(begin(private_arrays), end(private_arrays));
	for (uint32_t id : sorted)
		statement("var<private> ", to_name(id), " : ",
		          type_to_glsl(get_variable_data_type(get<SPIRVariable>(id)), id), ";");
	if (!sorted.empty())
		statement("");
}

void CompilerWGSL::flush_variable_declaration(uint32_t id)
{
	auto *var = maybe_get<SPIRVariable>(id);
	if (var && var->deferred_declaration && make_array_private(*var))
		var->deferred_declaration = false;
	CompilerGLSL::flush_variable_declaration(id);
}

string CompilerWGSL::declare_temporary(uint32_t result_type, uint32_t result_id)
{
	// Temporaries declared in continue blocks are hoisted to the loop header, and hoisted temporaries
	// are assigned rather than declared. The base class handles both.
	bool hoisted = (!block_temporary_hoisting && current_continue_block && !hoisted_temporaries.count(result_id)) ||
	               hoisted_temporaries.count(result_id);
	if (hoisted)
		return CompilerGLSL::declare_temporary(result_type, result_id);

	// The type is inferred from the initializer, but make sure it is representable in WGSL.
	type_to_glsl(get<SPIRType>(result_type));
	add_local_variable_name(result_id);
	return join(mutable_temporaries.count(result_id) ? "var " : "let ", to_name(result_id), " = ");
}

bool CompilerWGSL::is_16bit_integer_type(uint32_t type_id) const
{
	if (ir.ids[type_id].get_type() != TypeType)
		return false;
	auto *type = &get<SPIRType>(type_id);
	while (type->pointer && type->parent_type)
		type = &get<SPIRType>(type->parent_type);
	return type->basetype == SPIRType::Short || type->basetype == SPIRType::UShort;
}

void CompilerWGSL::analyze_16bit_integers()
{
	// WGSL has no 16-bit integers. They are carried in 32-bit integers which always hold the zero- or
	// sign-extended value: operations which can leave the 16-bit range are followed by an extension, see
	// emit_instruction(), and bitcasts go through helper functions, see bitcast_16bit_function().
	//
	// Memory which is visible outside the shader has a fixed layout, so 16-bit integers are rejected there.
	lower_16bit_integers = false;
	ir.for_each_typed_id<SPIRType>([&](uint32_t, SPIRType &type) {
		if (type.basetype == SPIRType::Short || type.basetype == SPIRType::UShort)
			lower_16bit_integers = true;
	});
	if (!lower_16bit_integers)
		return;

	ir.for_each_typed_id<SPIRConstantOp>([&](uint32_t id, SPIRConstantOp &cop) {
		if (is_16bit_integer_type(cop.basetype))
			SPIRV_CROSS_THROW(join("16-bit integers are not supported in WGSL: specialization constant operation %", id,
			                       " has a 16-bit integer type."));
	});

	function<bool(const SPIRType &)> contains_16bit_integer = [&](const SPIRType &type) {
		if (type.basetype == SPIRType::Short || type.basetype == SPIRType::UShort)
			return true;
		for (auto &member : type.member_types)
			if (contains_16bit_integer(this->get<SPIRType>(member)))
				return true;
		return false;
	};
	ir.for_each_typed_id<SPIRVariable>([&](uint32_t id, SPIRVariable &var) {
		if (var.storage != StorageClassFunction && var.storage != StorageClassPrivate &&
		    var.storage != StorageClassWorkgroup && contains_16bit_integer(get_variable_data_type(var)))
			SPIRV_CROSS_THROW(join("16-bit integers are not supported in WGSL: buffer or interface variable '",
			                       to_name(id), "' contains them."));
	});
}

void CompilerWGSL::analyze_workgroup_uniform_loads()
{
	workgroup_uniform_loads.clear();
	if (get_execution_model() != ExecutionModelGLCompute)
		return;

	// The instructions a condition is traced through. The others make the condition different in every invocation, or
	// do not depend on workgroup variables.
	unordered_map<uint32_t, const Instruction *> definitions;
	unordered_map<uint32_t, uint32_t> variable_values;
	SmallVector<uint32_t> functions;
	for (auto &id : ir.ids)
	{
		if (id.get_type() != TypeFunction)
			continue;
		functions.push_back(id.get<SPIRFunction>().self);
		for (auto block_id : id.get<SPIRFunction>().blocks)
		{
			for (auto &i : get<SPIRBlock>(block_id).ops)
			{
				auto *ops = stream(i);
				switch (static_cast<Op>(i.op))
				{
				case OpStore:
					if (single_store_variables.count(ops[0]))
						variable_values[ops[0]] = ops[1];
					break;

				case OpLoad:
				case OpAccessChain:
				case OpInBoundsAccessChain:
				case OpFunctionCall:
				case OpCompositeExtract:
				case OpCopyObject:
				case OpBitcast:
				case OpUConvert:
				case OpSConvert:
				case OpSNegate:
				case OpIAdd:
				case OpISub:
				case OpIMul:
				case OpUDiv:
				case OpSDiv:
				case OpUMod:
				case OpSRem:
				case OpSMod:
				case OpShiftRightLogical:
				case OpShiftRightArithmetic:
				case OpShiftLeftLogical:
				case OpBitwiseOr:
				case OpBitwiseXor:
				case OpBitwiseAnd:
				case OpNot:
				case OpAny:
				case OpAll:
				case OpLogicalEqual:
				case OpLogicalNotEqual:
				case OpLogicalOr:
				case OpLogicalAnd:
				case OpLogicalNot:
				case OpSelect:
				case OpIEqual:
				case OpINotEqual:
				case OpUGreaterThan:
				case OpSGreaterThan:
				case OpUGreaterThanEqual:
				case OpSGreaterThanEqual:
				case OpULessThan:
				case OpSLessThan:
				case OpULessThanEqual:
				case OpSLessThanEqual:
				case OpFOrdEqual:
				case OpFOrdLessThan:
				case OpFOrdGreaterThan:
				case OpFOrdLessThanEqual:
				case OpFOrdGreaterThanEqual:
					definitions[ops[1]] = &i;
					break;

				default:
					break;
				}
			}
		}
	}

	// Whether the pointer refers to a workgroup variable, or to a part of it which is known at compile time.
	auto is_workgroup_pointer = [&](uint32_t ptr) {
		auto itr = definitions.find(ptr);
		while (itr != end(definitions))
		{
			auto op = static_cast<Op>(itr->second->op);
			if (op != OpAccessChain && op != OpInBoundsAccessChain)
				return false;
			auto *ops = stream(*itr->second);
			for (uint32_t i = 3; i < itr->second->length; i++)
				if (ir.ids[ops[i]].get_type() != TypeConstant)
					return false;
			ptr = ops[2];
			itr = definitions.find(ptr);
		}
		auto *var = this->maybe_get<SPIRVariable>(ptr);
		return var && var->storage == StorageClassWorkgroup;
	};

	auto trace_condition = [&](uint32_t condition) {
		unordered_set<uint32_t> visited;
		SmallVector<uint32_t> pending = { condition };
		while (!pending.empty())
		{
			uint32_t id = pending.back();
			pending.pop_back();
			auto itr = definitions.find(id);
			if (!visited.insert(id).second || itr == end(definitions))
				continue;

			auto *ops = stream(*itr->second);
			switch (static_cast<Op>(itr->second->op))
			{
			case OpLoad:
				if (is_workgroup_pointer(ops[2]))
					workgroup_uniform_loads.insert(id);
				else if (variable_values.count(ops[2]))
					pending.push_back(variable_values[ops[2]]);
				break;

			case OpAccessChain:
			case OpInBoundsAccessChain:
				break;

			case OpFunctionCall:
				for (auto block_id : this->get<SPIRFunction>(ops[2]).blocks)
				{
					auto &block = this->get<SPIRBlock>(block_id);
					if (block.terminator == SPIRBlock::Return)
						pending.push_back(block.return_value);
				}
				break;

			case OpCompositeExtract:
				pending.push_back(ops[2]);
				break;

			default:
				for (uint32_t i = 2; i < itr->second->length; i++)
					pending.push_back(ops[i]);
				break;
			}
		}
	};

	auto get_successors = [&](const SPIRBlock &block) {
		SmallVector<uint32_t> successors;
		if (block.terminator == SPIRBlock::Direct)
			successors.push_back(block.next_block);
		else if (block.terminator == SPIRBlock::Select)
		{
			successors.push_back(block.true_block);
			successors.push_back(block.false_block);
		}
		else if (block.terminator == SPIRBlock::MultiSelect)
		{
			for (auto &c : get_case_list(block))
				successors.push_back(c.block);
			successors.push_back(block.default_block);
		}
		return successors;
	};

	// workgroupUniformLoad() is a barrier itself, and a function with a barrier is one for its callers,
	// so repeat this until there are no new ones.
	unordered_set<uint32_t> barrier_functions;
	for (bool changed = true; changed;)
	{
		changed = false;
		for (auto func_id : functions)
		{
			auto &func = get<SPIRFunction>(func_id);

			// The blocks which all invocations of a workgroup have to reach together.
			unordered_set<uint32_t> uniform_blocks;
			for (auto block_id : func.blocks)
			{
				for (auto &i : get<SPIRBlock>(block_id).ops)
				{
					auto *ops = stream(i);
					auto op = static_cast<Op>(i.op);
					if ((op == OpControlBarrier && evaluate_constant_u32(ops[0]) == ScopeWorkgroup) ||
					    (op == OpFunctionCall && barrier_functions.count(ops[2])) ||
					    (op == OpLoad && workgroup_uniform_loads.count(ops[1])))
						uniform_blocks.insert(block_id);
				}
			}
			if (uniform_blocks.empty())
				continue;
			if (barrier_functions.insert(func_id).second)
				changed = true;

			SmallVector<uint32_t> pending;
			for (auto block_id : uniform_blocks)
				pending.push_back(block_id);
			while (!pending.empty())
			{
				uint32_t target = pending.back();
				pending.pop_back();

				// The blocks from which the function can end without going through the target.
				unordered_set<uint32_t> avoids_target;
				for (bool found = true; found;)
				{
					found = false;
					for (auto block_id : func.blocks)
					{
						if (block_id == target || avoids_target.count(block_id))
							continue;
						auto successors = get_successors(get<SPIRBlock>(block_id));
						bool avoids = successors.empty();
						for (auto successor : successors)
							avoids = avoids || avoids_target.count(successor);
						if (avoids)
						{
							avoids_target.insert(block_id);
							found = true;
						}
					}
				}

				// A branch decides about the target if only some of its directions always lead there.
				for (auto block_id : func.blocks)
				{
					auto &block = get<SPIRBlock>(block_id);
					if (block.terminator != SPIRBlock::Select && block.terminator != SPIRBlock::MultiSelect)
						continue;
					if (block_id != target && !avoids_target.count(block_id))
						continue;
					bool leads_to_target = false;
					for (auto successor : get_successors(block))
						leads_to_target = leads_to_target || !avoids_target.count(successor);
					if (!leads_to_target)
						continue;

					size_t load_count = workgroup_uniform_loads.size();
					trace_condition(block.condition);
					if (workgroup_uniform_loads.size() != load_count)
						changed = true;
					if (uniform_blocks.insert(block_id).second)
						pending.push_back(block_id);
				}
			}
		}
	}
}

bool CompilerWGSL::leaves_16bit_range(Op opcode)
{
	switch (opcode)
	{
	case OpIAdd:
	case OpISub:
	case OpIMul:
	case OpSNegate:
	case OpNot:
	case OpBitFieldInsert:
	case OpShiftLeftLogical:
		return true;
	default:
		return false;
	}
}

string CompilerWGSL::bitcast_16bit_function(const SPIRType &out_type, const SPIRType &in_type)
{
	bool in_16bit = in_type.basetype == SPIRType::Short || in_type.basetype == SPIRType::UShort;
	bool out_16bit = out_type.basetype == SPIRType::Short || out_type.basetype == SPIRType::UShort;
	uint32_t in_bits = (in_16bit ? 16 : in_type.width) * in_type.vecsize;
	uint32_t out_bits = (out_16bit ? 16 : out_type.width) * out_type.vecsize;

	// The callers also cast between integers of different widths, which converts the value.
	if (in_bits != out_bits)
	{
		if (in_type.vecsize != out_type.vecsize || in_type.basetype == SPIRType::Half ||
		    out_type.basetype == SPIRType::Half || out_16bit)
			SPIRV_CROSS_THROW("Unsupported bitcast of 16-bit integers in WGSL.");
		return type_to_glsl(out_type);
	}
	if (in_type.width == 64 || out_type.width == 64)
		SPIRV_CROSS_THROW("Bitcasts between 16-bit and 64-bit types are not supported in WGSL.");

	static const char components[] = "xyzw";
	uint32_t words = (in_bits + 31) / 32;
	string words_type = words == 1 ? "u32" : "vec2<u32>";
	auto word = [&](uint32_t index) { return words == 1 ? string("w") : join("w.", components[index]); };
	auto component = [&](const SPIRType &type, uint32_t index) {
		return type.vecsize == 1 ? string("v") : join("v.", components[index]);
	};

	// Pack the input into 32-bit words.
	string pack;
	if (in_16bit)
	{
		for (uint32_t i = 0; i < in_type.vecsize; i++)
		{
			if (i > 0)
				pack += i == 2 ? ", " : " | ";
			string value = join("(bitcast<u32>(", component(in_type, i), ") & 0xffffu)");
			pack += i & 1 ? join("(", value, " << 16u)") : value;
		}
		if (words == 2)
			pack = join("vec2<u32>(", pack, ")");
	}
	else if (in_type.basetype == SPIRType::Half)
	{
		for (uint32_t i = 0; i < in_type.vecsize; i += 2)
		{
			string pair = i + 1 < in_type.vecsize ? (i ? "v.zw" : "v.xy") : join(component(in_type, i), ", 0h");
			pack += join(i ? ", " : "", "pack2x16float(vec2<f32>(vec2<f16>(", pair, ")))");
		}
		if (words == 2)
			pack = join("vec2<u32>(", pack, ")");
	}
	else
		pack = join("bitcast<", words_type, ">(v)");

	// Unpack the words into the output.
	string unpack;
	if (out_16bit)
	{
		const char *scalar = out_type.basetype == SPIRType::Short ? "bitcast<i32>(" : "(";
		for (uint32_t i = 0; i < out_type.vecsize; i++)
			unpack += join(i ? ", " : "", "extractBits(", scalar, word(i / 2), "), ", (i & 1) * 16, "u, 16u)");
		if (out_type.vecsize > 1)
			unpack = join(type_to_glsl(out_type), "(", unpack, ")");
	}
	else if (out_type.basetype == SPIRType::Half)
	{
		unpack = words == 1 ? "unpack2x16float(w)" : "vec4<f32>(unpack2x16float(w.x), unpack2x16float(w.y))";
		if (out_type.vecsize & 1)
			unpack += out_type.vecsize == 1 ? ".x" : ".xyz";
		unpack = join(type_to_glsl(out_type), "(", unpack, ")");
	}
	else
		unpack = join("bitcast<", type_to_glsl(out_type), ">(w)");

	auto type_name = [&](const SPIRType &type) {
		string name = type.basetype == SPIRType::Short  ? "I16" :
		              type.basetype == SPIRType::UShort ? "U16" :
		              type.basetype == SPIRType::Half   ? "F16" :
		              type.basetype == SPIRType::Int    ? "I32" :
		              type.basetype == SPIRType::UInt   ? "U32" :
		                                                  "F32";
		return type.vecsize == 1 ? name : join(name, "x", type.vecsize);
	};
	string name = join("spv", type_name(out_type), "From", type_name(in_type));
	string &body = bitcast_16bit_functions[name];
	if (body.empty())
	{
		body = join("fn ", name, "(v : ", type_to_glsl(in_type), ") -> ", type_to_glsl(out_type), " { let w = ", pack,
		            "; return ", unpack, "; }");
		force_recompile();
	}
	return name;
}

void CompilerWGSL::analyze_atomics()
{
	atomic_members.clear();
	atomic_variables.clear();
	atomic_images.clear();

	for (auto &id : ir.ids)
	{
		if (id.get_type() != TypeFunction)
			continue;
		auto &func = id.get<SPIRFunction>();
		for (auto block_id : func.blocks)
		{
			auto &block = get<SPIRBlock>(block_id);
			for (auto &i : block.ops)
			{
				auto *ops = stream(i);
				switch (static_cast<Op>(i.op))
				{
				case OpAtomicStore:
					mark_atomic_pointer(ops[0], OpAtomicStore);
					break;

				case OpAtomicLoad:
				case OpAtomicExchange:
				case OpAtomicCompareExchange:
				case OpAtomicCompareExchangeWeak:
				case OpAtomicIIncrement:
				case OpAtomicIDecrement:
				case OpAtomicIAdd:
				case OpAtomicISub:
				case OpAtomicSMin:
				case OpAtomicUMin:
				case OpAtomicSMax:
				case OpAtomicUMax:
				case OpAtomicAnd:
				case OpAtomicOr:
				case OpAtomicXor:
					mark_atomic_pointer(ops[2], static_cast<Op>(i.op));
					break;

				case OpImageTexelPointer:
				{
					auto *var = maybe_get<SPIRVariable>(ops[2]);
					if (wgsl_options.unsupported_images_as_buffers && var && var->storage == StorageClassUniformConstant)
						atomic_images.insert(ops[2]);
					break;
				}

				default:
					break;
				}
			}
		}
	}
}

// Collects the images that the shader does not read, whether or not it declares them as writeonly. Images passed to
// functions count as read.
void CompilerWGSL::analyze_unread_images()
{
	unread_images.clear();
	ir.for_each_typed_id<SPIRVariable>([&](uint32_t id, const SPIRVariable &var) {
		if (var.storage == StorageClassUniformConstant && this->get<SPIRType>(var.basetype).basetype == SPIRType::Image)
			unread_images.insert(id);
	});

	// Block order need not follow dominance. Collect alias edges before resolving any reads.
	unordered_map<uint32_t, uint32_t> sources;
	auto is_alias = [](Op op) {
		return op == OpLoad || op == OpCopyObject || op == OpAccessChain || op == OpInBoundsAccessChain;
	};
	if (unread_images.empty())
		return;
	ir.for_each_typed_id<SPIRBlock>([&](uint32_t, const SPIRBlock &block) {
		for (auto &i : block.ops)
		{
			if (!is_alias(static_cast<Op>(i.op)))
				continue;
			auto *ops = stream(i);
			if (this->get<SPIRType>(ops[0]).basetype == SPIRType::Image)
				sources[ops[1]] = ops[2];
		}
	});
	ir.for_each_typed_id<SPIRBlock>([&](uint32_t, const SPIRBlock &block) {
		for (auto &i : block.ops)
		{
			auto op = static_cast<Op>(i.op);
			if (is_alias(op) || op == OpImageWrite || op == OpImageQuerySize)
				continue;
			auto *ops = stream(i);
			for (uint32_t j = 0; j < i.length; j++)
			{
				uint32_t id = ops[j];
				while (sources.count(id))
					id = sources.at(id);
				unread_images.erase(id);
			}
		}
	});
}

// Collects the images that the shader reads and writes in a format without read_write access. The other formats
// without it are not emulated.
void CompilerWGSL::analyze_read_write_images()
{
	read_write_images.clear();
	if (!wgsl_options.unsupported_images_as_buffers)
		return;
	ir.for_each_typed_id<SPIRVariable>([&](uint32_t id, const SPIRVariable &var) {
		auto &type = get_variable_data_type(var);
		if (var.storage != StorageClassUniformConstant || type.basetype != SPIRType::Image || type.image.sampled != 2 ||
		    is_buffer_image(id) || image_access_to_wgsl(type, id) != "read_write")
			return;
		switch (type.image.format)
		{
		case ImageFormatRg16f:
		case ImageFormatRg32f:
		case ImageFormatRg32i:
		case ImageFormatRg32ui:
			read_write_images.insert(id);
			break;

		default:
			break;
		}
	});
}

bool CompilerWGSL::is_buffer_image(VariableID id) const
{
	return atomic_images.count(id) != 0 || read_write_images.count(id) != 0;
}

// Returns the index into buffer_image_layouts.
uint32_t CompilerWGSL::buffer_image_layout(uint32_t var_id) const
{
	auto &type = get_variable_data_type(get<SPIRVariable>(var_id));
	if (!type.array.empty() || type.image.ms)
		SPIRV_CROSS_THROW("Images with atomic operations, or with reads and writes in this format, are only supported "
		                  "in WGSL if they are single-sampled and not in an array.");
	if (!atomic_images.count(var_id))
		return type.image.format == ImageFormatRg16f ? 2 : 3;
	auto basetype = get<SPIRType>(type.image.type).basetype;
	if (basetype != SPIRType::Int && basetype != SPIRType::UInt)
		SPIRV_CROSS_THROW("Image atomics are only supported in WGSL on 32-bit integer images.");
	return basetype == SPIRType::Int ? 1 : 0;
}

// Returns the element of the storage buffer which holds a texel of an image.
string CompilerWGSL::buffer_image_texel(uint32_t image_id, uint32_t coord_id, bool read_only)
{
	string image = to_image_expression(image_id);
	auto coord_type = expression_type(coord_id);
	string coord = to_unpacked_expression(coord_id);
	// Negative coordinates become large, which is out of bounds as well.
	if (coord_type.basetype != SPIRType::UInt)
	{
		auto unsigned_type = coord_type;
		unsigned_type.basetype = SPIRType::UInt;
		coord = bitcast_expression(unsigned_type, coord_type.basetype, coord);
	}
	if (coord_type.vecsize < 3)
		coord = join("vec3u(", coord, coord_type.vecsize == 1 ? ", 0u, 0u)" : ", 0u)");
	uint32_t texel_size = buffer_image_layouts[buffer_image_layout(maybe_get_backing_variable(image_id)->self)].texel_size;
	return join(image, ".texels[spvBufferImageTexel(", image, ".size, ", coord, ", ",
	            (buffer_image_texel_offset - 16) / texel_size, "u, ", read_only ? "true" : "false", ")]");
}

// Walks an access chain and returns the innermost struct member which contains the accessed element,
// or the base variable if the chain does not go through a struct.
bool CompilerWGSL::resolve_atomic_target(uint32_t ptr_id, uint32_t &type_id, uint32_t &member, uint32_t &var_id)
{
	// Collect the chain of indices back to the base variable.
	SmallVector<uint32_t> indices;
	uint32_t base = ptr_id;
	for (;;)
	{
		if (ir.ids[base].get_type() == TypeVariable)
			break;

		// Find the instruction that defines the access chain.
		bool found = false;
		for (auto &id : ir.ids)
		{
			if (id.get_type() != TypeFunction)
				continue;
			auto &func = id.get<SPIRFunction>();
			for (auto block_id : func.blocks)
			{
				auto &block = get<SPIRBlock>(block_id);
				for (auto &i : block.ops)
				{
					auto op = static_cast<Op>(i.op);
					if ((op == OpAccessChain || op == OpInBoundsAccessChain) && ir.spirv[i.offset + 1] == base)
					{
						const uint32_t *ops = &ir.spirv[i.offset];
						SmallVector<uint32_t> new_indices;
						for (uint32_t j = 3; j < i.length; j++)
							new_indices.push_back(ops[j]);
						new_indices.insert(new_indices.end(), indices.begin(), indices.end());
						indices = std::move(new_indices);
						base = ops[2];
						found = true;
						break;
					}
				}
				if (found)
					break;
			}
			if (found)
				break;
		}

		if (!found)
			return false;
	}

	auto &var = get<SPIRVariable>(base);
	auto *type = &get_variable_data_type(var);

	type_id = 0;
	member = 0;
	var_id = var.self;

	for (auto index : indices)
	{
		if (!type->array.empty())
		{
			type = &get<SPIRType>(type->parent_type);
		}
		else if (type->basetype == SPIRType::Struct)
		{
			member = evaluate_constant_u32(index);
			type_id = type->self;
			var_id = 0;
			type = &get<SPIRType>(type->member_types[member]);
		}
		else
			break;
	}

	return true;
}

void CompilerWGSL::mark_atomic_pointer(uint32_t ptr_id, Op opcode)
{
	uint32_t type_id, member, var_id;
	if (!resolve_atomic_target(ptr_id, type_id, member, var_id))
		return;

	uint64_t key;
	if (var_id)
	{
		atomic_variables.insert(var_id);
		key = atomic_variable_key(var_id);
	}
	else
	{
		key = atomic_member_key(type_id, member);
		atomic_members.insert(key);
	}

	if (opcode == OpAtomicSMin || opcode == OpAtomicSMax)
		atomic_min_max_signedness[key] |= ATOMIC_MIN_MAX_SIGNED;
	else if (opcode == OpAtomicUMin || opcode == OpAtomicUMax)
		atomic_min_max_signedness[key] |= ATOMIC_MIN_MAX_UNSIGNED;
}

// WGSL's atomicMin() / atomicMax() take their signedness from the atomic's type, so an atomic is declared
// with the signedness of the min / max operations on it. The other operations work on the bits, and
// are the same for either signedness.
SPIRType::BaseType CompilerWGSL::atomic_target_basetype(uint64_t key, SPIRType::BaseType basetype) const
{
	auto itr = atomic_min_max_signedness.find(key);
	if (itr == end(atomic_min_max_signedness))
		return basetype;
	if (itr->second == ATOMIC_MIN_MAX_SIGNED)
		return SPIRType::Int;
	if (itr->second == ATOMIC_MIN_MAX_UNSIGNED)
		return SPIRType::UInt;
	return basetype;
}

SPIRType::BaseType CompilerWGSL::atomic_basetype(uint32_t ptr_id)
{
	auto basetype = get_pointee_type(expression_type(ptr_id)).basetype;
	uint32_t type_id, member, var_id;
	if (!resolve_atomic_target(ptr_id, type_id, member, var_id))
		return basetype;
	return atomic_target_basetype(var_id ? atomic_variable_key(var_id) : atomic_member_key(type_id, member),
	                              basetype);
}

bool CompilerWGSL::is_atomic_pointer(uint32_t ptr_id)
{
	if (atomic_members.empty() && atomic_variables.empty())
		return false;

	uint32_t type_id, member, var_id;
	if (!resolve_atomic_target(ptr_id, type_id, member, var_id))
		return false;

	if (var_id)
		return atomic_variables.count(var_id) != 0;
	else
		return member_is_atomic(type_id, member);
}

bool CompilerWGSL::member_is_atomic(uint32_t type_id, uint32_t index) const
{
	return atomic_members.count(atomic_member_key(type_id, index)) != 0;
}

bool CompilerWGSL::variable_is_atomic(uint32_t var_id) const
{
	return atomic_variables.count(var_id) != 0;
}

// Resources

bool CompilerWGSL::member_is_non_native_row_major_matrix(const SPIRType &type, uint32_t index, bool)
{
	// Row-major matrices are declared transposed, so non-square matrices are fine.
	return has_member_decoration(type.self, index, DecorationRowMajor);
}

static bool is_matrix_or_matrix_array(const Compiler &compiler, uint32_t type_id)
{
	auto *type = &compiler.get_type(type_id);
	while (!type->array.empty())
		type = &compiler.get_type(type->parent_type);
	return type->columns > 1;
}

string CompilerWGSL::declared_type_to_wgsl(uint32_t type_id, bool transpose)
{
	auto &type = get<SPIRType>(type_id);
	if (!type.array.empty())
	{
		string elem = declared_type_to_wgsl(type.parent_type, transpose);
		if (!type.array_size_literal.back())
			return join("array<", elem, ", ", to_expression(type.array.back()), ">");
		else if (type.array.back() == 0)
			return join("array<", elem, ">");
		else
			return join("array<", elem, ", ", type.array.back(), ">");
	}

	if (transpose && type.columns > 1)
	{
		auto transposed = type;
		swap(transposed.columns, transposed.vecsize);
		return type_to_glsl(transposed);
	}

	return type_to_glsl(type);
}

void CompilerWGSL::wgsl_layout(uint32_t type_id, bool transpose, uint32_t &align, uint32_t &size)
{
	auto &t = get<SPIRType>(type_id);

	if (!t.array.empty())
	{
		uint32_t ealign, esize;
		wgsl_layout(t.parent_type, transpose, ealign, esize);
		uint32_t stride = round_up(esize, ealign);
		if (has_decoration(type_id, DecorationArrayStride))
		{
			uint32_t decl_stride = get_decoration(type_id, DecorationArrayStride);
			if (decl_stride != stride)
			{
				SPIRV_CROSS_THROW(join("Array stride ", decl_stride,
				                       " cannot be represented in WGSL (natural stride is ", stride, ")."));
			}
		}
		align = ealign;
		uint32_t count = t.array_size_literal.back() ? t.array.back() : 1;
		size = stride * max(count, 1u);
		return;
	}

	if (t.basetype == SPIRType::Struct)
	{
		align = 1;
		size = 0;
		for (uint32_t i = 0; i < uint32_t(t.member_types.size()); i++)
		{
			uint32_t malign, msize;
			uint32_t physical = get_extended_member_decoration(t.self, i, SPIRVCrossDecorationPhysicalTypeID);
			if (physical)
				wgsl_layout(physical, false, malign, msize);
			else
				wgsl_layout(t.member_types[i], has_member_decoration(t.self, i, DecorationRowMajor), malign, msize);
			align = max(align, malign);
			uint32_t offset = has_member_decoration(t.self, i, DecorationOffset) ?
			                      get_member_decoration(t.self, i, DecorationOffset) :
			                      round_up(size, malign);
			size = max(size, offset + msize);
		}
		size = max(round_up(size, align), struct_padded_size(type_id));
		return;
	}

	uint32_t scalar = t.basetype == SPIRType::Boolean ? 4 : t.width / 8;
	uint32_t columns = t.columns;
	uint32_t vecsize = t.vecsize;
	if (transpose && columns > 1)
		swap(columns, vecsize);
	uint32_t vec_align = vecsize == 3 ? 4 * scalar : vecsize * scalar;
	uint32_t vec_size = vecsize * scalar;
	align = vec_align;
	size = columns > 1 ? columns * round_up(vec_size, vec_align) : vec_size;
}

uint32_t CompilerWGSL::struct_padded_size(uint32_t struct_type_id)
{
	// If a struct is used in an array with a larger stride than its size, its last member is padded.
	uint32_t padded_size = 0;
	ir.for_each_typed_id<SPIRType>(
	    [&](uint32_t id, const SPIRType &t)
	    {
		    if (!t.array.empty() && !t.pointer && t.parent_type == struct_type_id &&
		        has_decoration(id, DecorationArrayStride))
		    {
			    padded_size = max(padded_size, get_decoration(id, DecorationArrayStride));
		    }
	    });
	return padded_size;
}

uint32_t CompilerWGSL::build_padded_physical_type(uint32_t type_id, bool transpose)
{
	// Builds a type with the same shape, but with vectors widened so that the WGSL layout
	// matches a 16 byte array or matrix stride (std140).
	// Row-major matrices are declared transposed, so the transposed columns are padded.
	auto &type = get<SPIRType>(type_id);
	uint32_t new_id = ir.increase_bound_by(1);
	if (!type.array.empty())
	{
		uint32_t elem = build_padded_physical_type(type.parent_type, transpose);
		auto &new_type = set<SPIRType>(new_id, get<SPIRType>(type_id));
		auto &elem_type = get<SPIRType>(elem);
		new_type.parent_type = elem;
		new_type.self = elem_type.self;
		new_type.vecsize = elem_type.vecsize;
		new_type.columns = elem_type.columns;
	}
	else
	{
		auto &new_type = set<SPIRType>(new_id, get<SPIRType>(type_id));
		if (transpose && new_type.columns > 1)
			new_type.columns = new_type.vecsize;
		new_type.vecsize = 4;
		new_type.parent_type = 0;
	}
	return new_id;
}

void CompilerWGSL::prepare_buffer_layouts()
{
	SmallVector<uint32_t> struct_types;
	ir.for_each_typed_id<SPIRType>(
	    [&](uint32_t id, SPIRType &type)
	    {
		    if (type.basetype == SPIRType::Struct && type.array.empty() && !type.pointer &&
		        !type.member_types.empty() && has_member_decoration(type.self, 0, DecorationOffset) && id == type.self)
			    struct_types.push_back(id);
	    });

	for (auto struct_id : struct_types)
	{
		for (uint32_t i = 0; i < uint32_t(get<SPIRType>(struct_id).member_types.size()); i++)
		{
			if (has_extended_member_decoration(struct_id, i, SPIRVCrossDecorationPhysicalTypeID))
				continue;

			uint32_t member_type_id = get<SPIRType>(struct_id).member_types[i];
			bool row_major = has_member_decoration(struct_id, i, DecorationRowMajor);

			// Find the innermost element type and check whether any stride needs padding.
			bool needs_padding = false;
			uint32_t elem_id = member_type_id;
			while (!get<SPIRType>(elem_id).array.empty())
			{
				auto &arr = get<SPIRType>(elem_id);
				auto &elem = get<SPIRType>(arr.parent_type);
				if (has_decoration(elem_id, DecorationArrayStride) && elem.basetype != SPIRType::Struct &&
				    elem.array.empty() && elem.columns == 1)
				{
					uint32_t ealign, esize;
					wgsl_layout(arr.parent_type, false, ealign, esize);
					uint32_t stride = get_decoration(elem_id, DecorationArrayStride);
					if (stride != round_up(esize, ealign))
					{
						if (stride != 16 || elem.vecsize == 4 || elem.width != 32)
							SPIRV_CROSS_THROW(join("Array stride ", stride, " cannot be represented in WGSL."));
						needs_padding = true;
					}
				}
				elem_id = arr.parent_type;
			}

			auto *mtype = &get<SPIRType>(elem_id);
			if (mtype->columns > 1 && has_member_decoration(struct_id, i, DecorationMatrixStride))
			{
				uint32_t stride = get_member_decoration(struct_id, i, DecorationMatrixStride);
				uint32_t vecsize = row_major ? mtype->columns : mtype->vecsize;
				uint32_t scalar = mtype->width / 8;
				uint32_t natural = vecsize == 2 ? 2 * scalar : 4 * scalar;
				if (stride != natural)
				{
					if (stride != 16 || vecsize != 2 || scalar != 4)
						SPIRV_CROSS_THROW(join("Matrix stride ", stride, " cannot be represented in WGSL."));
					needs_padding = true;
				}
			}

			if (needs_padding)
			{
				uint32_t physical = build_padded_physical_type(member_type_id, row_major);
				set_extended_member_decoration(struct_id, i, SPIRVCrossDecorationPhysicalTypeID, physical);
			}
		}
	}
}

// A root, read-only block of 32-bit scalars and vectors may have scalar-layout offsets
// that cannot appear in a WGSL struct declaration. Reconstruct a logical value instead.
// Do not change physical layouts of nested, array, storage or interface structs.
void CompilerWGSL::find_scalar_uniform_layouts()
{
	scalar_uniform_layouts.clear();
	auto is_uniform = [&](const SPIRVariable &var, const SPIRType &type) {
		return type.basetype == SPIRType::Struct && type.array.empty() &&
		       (var.storage == StorageClassPushConstant ||
		        (var.storage == StorageClassUniform && has_decoration(type.self, DecorationBlock) &&
		         !has_decoration(type.self, DecorationBufferBlock)));
	};

	ir.for_each_typed_id<SPIRVariable>([&](uint32_t, const SPIRVariable &var) {
		auto &type = get<SPIRType>(var.basetype);
		if (!is_uniform(var, type))
			return;

		bool needs_raw = false;
		uint32_t end = 0;
		for (uint32_t i = 0; i < type.member_types.size(); i++)
		{
			auto &member = get<SPIRType>(type.member_types[i]);
			if (member.pointer || !member.array.empty() || member.columns != 1 || member.width != 32 ||
			    (member.basetype != SPIRType::UInt && member.basetype != SPIRType::Int &&
			     member.basetype != SPIRType::Float) ||
			    !has_member_decoration(type.self, i, DecorationOffset))
				return;
			uint32_t align, size;
			wgsl_layout(type.member_types[i], false, align, size);
			uint32_t offset = get_member_decoration(type.self, i, DecorationOffset);
			uint32_t natural = round_up(end, align);
			// Keep the native layout if emit_struct_wgsl can represent it, including @size padding.
			if (offset != natural && (offset < natural || i == 0 || offset % align != 0))
				needs_raw = true;
			end = offset + size;
		}
		if (needs_raw)
			scalar_uniform_layouts.insert(type.self);
	});

	if (scalar_uniform_layouts.empty())
		return;

	// The same SPIR-V type may also be used as a physical layout elsewhere. Leave those
	// cases to the existing layout validation rather than silently changing another binding.
	ir.for_each_typed_id<SPIRVariable>([&](uint32_t, const SPIRVariable &var) {
		auto &type = get<SPIRType>(var.basetype);
		if (type.basetype == SPIRType::Struct && var.storage != StorageClassFunction && !is_uniform(var, type))
			scalar_uniform_layouts.erase(type.self);
	});
	ir.for_each_typed_id<SPIRType>([&](uint32_t, const SPIRType &type) {
		if (type.basetype != SPIRType::Struct)
			return;
		if (!type.array.empty() || (type.pointer && type.storage == StorageClassPhysicalStorageBuffer))
			scalar_uniform_layouts.erase(type.self);
		if (!type.pointer)
			for (auto member : type.member_types)
			{
				auto &member_type = get<SPIRType>(member);
				if (member_type.basetype == SPIRType::Struct)
					scalar_uniform_layouts.erase(member_type.self);
			}
	});
}

string CompilerWGSL::convert_row_major_matrix(string exp_str, const SPIRType &exp_type, uint32_t physical_type_id,
                                              bool is_packed, bool relaxed)
{
	if (physical_type_id && exp_type.columns > 1)
	{
		strip_enclosed_expression(exp_str);
		return join("transpose(", unpack_expression_type(exp_str, exp_type, physical_type_id, false, true), ")");
	}
	return CompilerGLSL::convert_row_major_matrix(exp_str, exp_type, physical_type_id, is_packed, relaxed);
}

void CompilerWGSL::emit_store_statement(uint32_t lhs_expression, uint32_t rhs_expression)
{
	// A function local variable declared by its first store infers its type from the stored value.
	auto *var = maybe_get<SPIRVariable>(lhs_expression);
	if (var && var->deferred_declaration && var->storage == StorageClassFunction && !variable_is_atomic(var->self))
	{
		auto rhs = to_pointer_expression(rhs_expression);
		if (!rhs.empty())
		{
			// The type is inferred, but make sure it is representable in WGSL.
			type_to_glsl(get_variable_data_type(*var), var->self);
			var->deferred_declaration = false;
			statement(variable_can_be_let(var->self) ? "let " : "var ", to_name(var->self), " = ", rhs, ";");
			register_write(lhs_expression);
			return;
		}
	}

	auto *e = maybe_get<SPIRExpression>(lhs_expression);
	bool need_transpose = e && e->need_transpose;
	uint32_t physical = get_extended_decoration(lhs_expression, SPIRVCrossDecorationPhysicalTypeID);

	if (!need_transpose && !physical)
	{
		CompilerGLSL::emit_store_statement(lhs_expression, rhs_expression);
		return;
	}

	auto &value_type = expression_type(rhs_expression);
	if (e)
		e->need_transpose = false;
	string lhs = to_dereferenced_expression(lhs_expression);
	if (e)
		e->need_transpose = need_transpose;

	string rhs = to_unpacked_expression(rhs_expression);
	if (!should_forward(rhs_expression) || needs_enclose_expression(rhs))
	{
		// The value is referenced multiple times below.
		auto tmp = join("_", lhs_expression, "_", rhs_expression, "_store");
		statement("let ", tmp, " = ", rhs, ";");
		rhs = tmp;
	}

	if (need_transpose && value_type.columns > 1)
	{
		if (physical)
		{
			// Padded row-major matrix, store the transposed rows element by element.
			for (uint32_t c = 0; c < value_type.columns; c++)
				for (uint32_t r = 0; r < value_type.vecsize; r++)
					statement(lhs, "[", r, "][", c, "] = ", rhs, "[", c, "][", r, "];");
		}
		else
			statement(lhs, " = transpose(", rhs, ");");
	}
	else if (need_transpose)
	{
		// Storing a column of a row-major matrix. Scatter the elements to the rows.
		auto index = lhs.find_last_of('[');
		if (index == string::npos || value_type.vecsize == 1)
			SPIRV_CROSS_THROW("Unsupported store to row-major matrix.");
		auto base = lhs.substr(0, index);
		auto column = lhs.substr(index);
		for (uint32_t r = 0; r < value_type.vecsize; r++)
			statement(base, "[", r, "]", column, " = ", rhs, ".", swizzle_components[r], ";");
	}
	else if (value_type.columns > 1)
	{
		// Padded column-major matrix.
		for (uint32_t c = 0; c < value_type.columns; c++)
			for (uint32_t r = 0; r < value_type.vecsize; r++)
				statement(lhs, "[", c, "][", r, "] = ", rhs, "[", c, "][", r, "];");
	}
	else if (value_type.array.empty())
	{
		// Scalar or vector stored into a padded vector.
		if (value_type.vecsize == 1)
			statement(lhs, ".x = ", rhs, ";");
		else
			for (uint32_t i = 0; i < value_type.vecsize; i++)
				statement(lhs, ".", swizzle_components[i], " = ", rhs, ".", swizzle_components[i], ";");
	}
	else
		SPIRV_CROSS_THROW("Storing arrays to padded buffer members is not supported in WGSL.");

	register_write(lhs_expression);
}

string CompilerWGSL::unpack_expression_type(string expr_str, const SPIRType &type, uint32_t physical_type_id, bool,
                                            bool row_major)
{
	if (physical_type_id == 0)
		return expr_str;

	static const char *swizzle_lut[] = { ".x", ".xy", ".xyz", "" };
	auto &physical_type = get<SPIRType>(physical_type_id);

	if (!type.array.empty())
	{
		// Whole array load, unpack element by element.
		if (!type.array_size_literal.back() || type.array.back() == 0)
			SPIRV_CROSS_THROW("Cannot unpack runtime or specialization constant sized arrays.");
		if (physical_type.array.empty())
			return expr_str;

		auto &elem_type = get<SPIRType>(type.parent_type);
		string unpacked = join(type_to_glsl(type), "(");
		for (uint32_t i = 0; i < type.array.back(); i++)
		{
			if (i)
				unpacked += ", ";
			unpacked += unpack_expression_type(join(enclose_expression(expr_str), "[", i, "]"), elem_type,
			                                   physical_type.parent_type, false, false);
		}
		unpacked += ")";
		return unpacked;
	}

	// Indexing into an array of padded elements.
	const SPIRType *element_physical_type = &physical_type;
	while (!element_physical_type->array.empty())
		element_physical_type = &get<SPIRType>(element_physical_type->parent_type);

	if (type.columns > 1)
	{
		// Padded matrix. Rebuild the matrix from the padded columns.
		// For row-major matrices, this rebuilds the matrix as declared, i.e. transposed.
		auto stored_type = type;
		if (row_major)
			swap(stored_type.columns, stored_type.vecsize);
		if (element_physical_type->vecsize == stored_type.vecsize)
			return expr_str;
		string unpacked = join(type_to_glsl(stored_type), "(");
		for (uint32_t i = 0; i < stored_type.columns; i++)
		{
			if (i)
				unpacked += ", ";
			unpacked += join(enclose_expression(expr_str), "[", i, "]", swizzle_lut[stored_type.vecsize - 1]);
		}
		unpacked += ")";
		return unpacked;
	}

	if ((physical_type.columns > 1 || !physical_type.array.empty() || physical_type.vecsize > type.vecsize) &&
	    type.vecsize < 4)
	{
		// Vector or scalar loaded from a padded vector.
		auto *phys = &physical_type;
		while (!phys->array.empty())
			phys = &get<SPIRType>(phys->parent_type);
		if (phys->vecsize > type.vecsize)
			return enclose_expression(expr_str) + swizzle_lut[type.vecsize - 1];
	}

	return expr_str;
}

void CompilerWGSL::emit_struct_wgsl(SPIRType &type)
{
	// Struct types can be stamped out multiple times with just different offsets, matrix layouts, etc ...
	if (type.type_alias != TypeID(0) &&
	    !has_extended_decoration(type.type_alias, SPIRVCrossDecorationBufferBlockRepacked))
		return;

	add_resource_name(type.self);
	statement("struct ", to_name(type.self));
	begin_scope();

	type.member_name_cache.clear();

	uint32_t member_count = uint32_t(type.member_types.size());
	bool has_offsets = member_count > 0 && has_member_decoration(type.self, 0, DecorationOffset) &&
	                   !scalar_uniform_layouts.count(type.self);

	// Compute @size attributes required to match the SPIR-V member offsets.
	SmallVector<uint32_t> size_attrs(member_count);
	if (has_offsets)
	{
		uint32_t offset = 0;
		for (uint32_t i = 0; i < member_count; i++)
		{
			uint32_t malign, msize;
			uint32_t physical = get_extended_member_decoration(type.self, i, SPIRVCrossDecorationPhysicalTypeID);
			if (physical)
				wgsl_layout(physical, false, malign, msize);
			else
				wgsl_layout(type.member_types[i], has_member_decoration(type.self, i, DecorationRowMajor), malign,
				            msize);

			uint32_t decl_offset = get_member_decoration(type.self, i, DecorationOffset);
			uint32_t natural_offset = round_up(offset, malign);

			if (decl_offset != natural_offset)
			{
				if (decl_offset < natural_offset || i == 0 || (decl_offset % malign) != 0)
				{
					SPIRV_CROSS_THROW(join("Member offset ", decl_offset, " of struct ", to_name(type.self),
					                       " cannot be represented in WGSL."));
				}

				uint32_t prev_offset = get_member_decoration(type.self, i - 1, DecorationOffset);
				size_attrs[i - 1] = decl_offset - prev_offset;
			}

			offset = decl_offset + msize;
		}

		// If the struct is used in an array with a larger stride, pad the last member.
		uint32_t struct_size = offset;
		uint32_t padded_size = struct_padded_size(type.self);
		if (padded_size > struct_size)
		{
			uint32_t last_offset = get_member_decoration(type.self, member_count - 1, DecorationOffset);
			size_attrs[member_count - 1] = padded_size - last_offset;
		}
	}

	for (uint32_t i = 0; i < member_count; i++)
	{
		add_member_name(type, i);
		auto &membertype = get<SPIRType>(type.member_types[i]);

		string attrs;
		if (size_attrs[i])
			attrs = join("@size(", size_attrs[i], ") ");

		string type_name;
		uint32_t physical = get_extended_member_decoration(type.self, i, SPIRVCrossDecorationPhysicalTypeID);
		if (physical)
			type_name = declared_type_to_wgsl(physical, false);
		else
			type_name =
			    declared_type_to_wgsl(type.member_types[i], has_member_decoration(type.self, i, DecorationRowMajor) &&
			                                                    is_matrix_or_matrix_array(*this, type.member_types[i]));

		if (member_is_atomic(type.self, i))
			type_name = wrap_atomic(membertype, type_name, atomic_member_key(type.self, i));

		statement(attrs, to_member_name(type, i), " : ", type_name, ",");
	}

	if (member_count == 0)
		statement("empty_struct_member : i32,");

	end_scope();
	statement("");
}

void CompilerWGSL::emit_constants_and_structs()
{
	SpecializationConstant wg_x, wg_y, wg_z;
	ID workgroup_size_id = get_work_group_size_specialization_constants(wg_x, wg_y, wg_z);

	bool emitted = false;
	// SPIR-V allows several constants with one SpecId (glslang emits two for LocalSizeId), but WGSL does not allow
	// duplicate @id attributes.
	unordered_map<uint32_t, uint32_t> spec_id_to_constant;
	// Use the soft loop lock, as CompilerMSL::emit_specialization_constants_and_structs does when it iterates over
	// the same list. Emitting a constant that is the result of OpSpecConstantOp CompositeInsert creates new
	// constants on the fly (see CompilerGLSL::constant_op_expression), which the hard lock forbids. The soft lock
	// allows this without adding the new constants to the list we are iterating over. We don't need to visit
	// them, because they are only referenced from the expression of the constant that created them.
	auto loop_lock = ir.create_loop_soft_lock();
	for (auto &id_ : ir.ids_for_constant_undef_or_type)
	{
		auto &id = ir.ids[id_];

		if (id.get_type() == TypeConstant)
		{
			auto &c = id.get<SPIRConstant>();
			auto &type = get<SPIRType>(c.constant_type);

			if (c.self == workgroup_size_id)
			{
				// If the workgroup size is specialized, it is an override-expression and is emitted inline.
				// Otherwise only declare it if the shader actually references it.
				if (!c.specialization && uses_workgroup_size_constant)
				{
					statement("const gl_WorkGroupSize : vec3u = ", constant_expression(c), ";");
					emitted = true;
				}
			}
			else if (c.specialization)
			{
				add_resource_name(c.self);
				auto name = to_name(c.self);

				if (type.vecsize == 1 && type.columns == 1 && type.array.empty() && type.basetype != SPIRType::Struct)
				{
					if (has_decoration(c.self, DecorationSpecId))
					{
						uint32_t spec_id = get_decoration(c.self, DecorationSpecId);
						auto first = spec_id_to_constant.find(spec_id);
						if (first == spec_id_to_constant.end())
						{
							spec_id_to_constant[spec_id] = c.self;
							statement("@id(", spec_id, ") override ", name, " : ", type_to_glsl(type), " = ",
							          constant_expression(c), ";");
						}
						else
						{
							// Follows the constant declared with this @id, which pipelines set.
							auto &first_type = get<SPIRType>(get<SPIRConstant>(first->second).constant_type);
							string value = to_name(first->second);
							if (first_type.basetype != type.basetype)
								value = join(type_to_glsl(type), "(", value, ")");
							statement("override ", name, " : ", type_to_glsl(type), " = ", value, ";");
						}
					}
					else
						statement("override ", name, " : ", type_to_glsl(type), " = ", constant_expression(c), ";");
				}
				else
				{
					// Only scalars can be overrides. Composites are emitted inline as override-expressions.
					forwarded_temporaries.insert(c.self);
					// They cannot be bound to temporaries either, so reading them several times is expected.
					suppressed_usage_tracking.insert(c.self);
				}
				emitted = true;
			}
			else if (c.is_used_as_lut)
			{
				add_resource_name(c.self);
				statement("const ", to_name(c.self), " : ", type_to_glsl(type), " = ", constant_expression(c), ";");
				emitted = true;
			}
		}
		else if (id.get_type() == TypeConstantOp)
		{
			auto &c = id.get<SPIRConstantOp>();
			auto &type = get<SPIRType>(c.basetype);
			add_resource_name(c.self);
			auto name = to_name(c.self);
			if (type.vecsize == 1 && type.columns == 1 && type.array.empty() && type.basetype != SPIRType::Struct)
			{
				statement("override ", name, " : ", type_to_glsl(type), " = ", constant_op_expression(c), ";");
				emitted = true;
			}
			else
			{
				// Only scalars can be overrides. Composites are emitted inline as override-expressions.
				set_name(c.self, join("(", constant_op_expression(c), ")"));
			}
		}
		else if (id.get_type() == TypeType)
		{
			auto &type = id.get<SPIRType>();
			if (type.basetype == SPIRType::Struct && type.array.empty() && !type.pointer && !is_builtin_type(type))
			{
				if (emitted)
					statement("");
				emitted = false;
				emit_struct_wgsl(type);
			}
		}
		else if (id.get_type() == TypeUndef)
		{
			auto &undef = id.get<SPIRUndef>();
			auto &type = get<SPIRType>(undef.basetype);
			if (type.basetype == SPIRType::Void || type_is_top_level_block(type) || type.pointer ||
			    type_is_opaque_value(type))
				continue;
			statement("var<private> ", to_name(undef.self), " : ", type_to_glsl(type), ";");
			private_types.push_back(undef.basetype);
			emitted = true;
		}
	}

	if (emitted)
		statement("");
}

void CompilerWGSL::set_sampler_part_binding(VariableID id, uint32_t binding)
{
	sampler_part_bindings[id] = binding;
}

void CompilerWGSL::set_depth_alias_binding(VariableID id, uint32_t binding)
{
	depth_alias_bindings[id] = binding;
}

bool CompilerWGSL::is_depth_alias_used(VariableID id) const
{
	return depth_aliases_used.count(id) != 0;
}

uint32_t CompilerWGSL::depth_alias_variable(uint32_t img)
{
	auto *combined = maybe_get<SPIRCombinedImageSampler>(img);
	uint32_t id = combined ? uint32_t(combined->image) : img;
	auto *var = maybe_get_backing_variable(id);
	// The callers of a function pass the alias along with a depth image, see to_func_call_arg().
	if (!var || (!var->parameter && depth_alias_bindings.count(var->self) == 0))
		return 0;
	return var->self;
}

CompilerWGSL::DepthAliasCondition CompilerWGSL::get_depth_alias_condition(VariableID id) const
{
	DepthAliasCondition condition;
	auto itr = depth_alias_conditions.find(id);
	if (itr != depth_alias_conditions.end() && !itr->second.empty())
	{
		auto &bits = *itr->second.begin();
		condition.source = bits.first.first;
		condition.index = bits.first.second;
		condition.mask = bits.second;
	}
	return condition;
}

void CompilerWGSL::analyze_definitions()
{
	ir.for_each_typed_id<SPIRBlock>([&](uint32_t id, SPIRBlock &block) {
		for (auto &phi : block.phi_variables)
			phi_blocks[phi.function_variable] = id;
		for (auto &instruction : block.ops)
		{
			uint32_t result_type = 0, result_id = 0;
			if (instruction_to_result_type(result_type, result_id, static_cast<Op>(instruction.op), stream(instruction),
			                               instruction.length))
				definitions[result_id] = &instruction;
		}
	});
}

// What holds if both a and b hold. One mask per value is enough.
CompilerWGSL::NonZeroBits CompilerWGSL::conditions_of_both(NonZeroBits a, const NonZeroBits &b)
{
	a.insert(b.begin(), b.end());
	return a;
}

// What holds if a or b holds.
CompilerWGSL::NonZeroBits CompilerWGSL::conditions_of_either(const NonZeroBits &a, const NonZeroBits &b)
{
	NonZeroBits result;
	for (auto &bits : a)
	{
		auto itr = b.find(bits.first);
		if (itr != b.end())
			result[bits.first] = bits.second | itr->second;
	}
	return result;
}

uint32_t CompilerWGSL::single_return_value(uint32_t func) const
{
	uint32_t value = 0;
	for (auto block_id : get<SPIRFunction>(func).blocks)
	{
		auto &block = get<SPIRBlock>(block_id);
		if (block.terminator != SPIRBlock::Return)
			continue;
		if (value)
			return 0;
		value = block.return_value;
	}
	return value;
}

// Whether the integer is ((source & mask) >> shift) of a specialization constant or a push constant.
bool CompilerWGSL::find_source_bits(uint32_t id, SourceBits &bits, uint32_t depth) const
{
	auto is_word = [](const SPIRType &type) {
		return (type.basetype == SPIRType::UInt || type.basetype == SPIRType::Int) && type.width == 32 &&
		       type.vecsize == 1 && type.columns == 1 && type.array.empty();
	};

	if (depth == 0)
		return false;

	if (auto *constant = maybe_get<SPIRConstant>(id))
	{
		if (!constant->specialization || !has_decoration(id, DecorationSpecId) ||
		    !is_word(get<SPIRType>(constant->constant_type)))
			return false;
		bits = { { DepthAliasCondition::SpecConstant, get_decoration(id, DecorationSpecId) }, ~0u, 0 };
		return true;
	}

	auto itr = definitions.find(id);
	if (itr == definitions.end())
		return false;
	auto *ops = stream(*itr->second);

	switch (static_cast<Op>(itr->second->op))
	{
	case OpFunctionCall:
	{
		uint32_t value = single_return_value(ops[2]);
		return value && find_source_bits(value, bits, depth - 1);
	}

	case OpShiftRightLogical:
	case OpBitwiseAnd:
	{
		auto *operand = maybe_get<SPIRConstant>(ops[3]);
		if (!operand || operand->specialization || !is_word(get<SPIRType>(operand->constant_type)) ||
		    !find_source_bits(ops[2], bits, depth - 1))
			return false;
		if (itr->second->op == OpBitwiseAnd)
			bits.mask &= operand->scalar() << bits.shift;
		else if (operand->scalar() + bits.shift < 32)
		{
			bits.shift += operand->scalar();
			bits.mask &= ~0u << bits.shift;
		}
		else
			return false;
		return true;
	}

	case OpLoad:
	{
		auto chain = definitions.find(ops[2]);
		if (chain == definitions.end() || chain->second->op != OpAccessChain || chain->second->length != 4)
			return false;
		auto *chain_ops = stream(*chain->second);
		auto *var = maybe_get<SPIRVariable>(chain_ops[2]);
		if (!var || var->storage != StorageClassPushConstant)
			return false;
		auto &type = get_variable_data_type(*var);
		uint32_t member = get<SPIRConstant>(chain_ops[3]).scalar();
		if (type.basetype != SPIRType::Struct || !is_word(get<SPIRType>(type.member_types[member])))
			return false;
		bits = { { DepthAliasCondition::PushConstant, type_struct_member_offset(type, member) }, ~0u, 0 };
		return true;
	}

	default:
		return false;
	}
}

// What holds if the boolean is true. Anything that is not understood adds no condition.
CompilerWGSL::NonZeroBits CompilerWGSL::conditions_of_true(const CFG &cfg, uint32_t id, uint32_t depth) const
{
	if (depth == 0)
		return {};

	// A short-circuiting && or ||.
	auto phi_itr = phi_blocks.find(id);
	if (phi_itr != phi_blocks.end())
	{
		uint32_t dominator = cfg.get_immediate_dominator(phi_itr->second);
		NonZeroBits result;
		bool first = true;
		for (auto &phi : get<SPIRBlock>(phi_itr->second).phi_variables)
		{
			if (phi.function_variable != id)
				continue;
			auto *constant = maybe_get<SPIRConstant>(phi.local_variable);
			if (constant && !constant->specialization && constant->scalar() == 0)
				continue;
			auto conditions = conditions_of_both(conditions_of_true(cfg, phi.local_variable, depth - 1),
			                                     conditions_of_block(cfg, phi.parent, dominator, depth - 1));
			result = first ? conditions : conditions_of_either(result, conditions);
			first = false;
		}
		return result;
	}

	auto itr = definitions.find(id);
	if (itr == definitions.end())
		return {};
	auto *ops = stream(*itr->second);

	switch (static_cast<Op>(itr->second->op))
	{
	case OpFunctionCall:
	{
		uint32_t value = single_return_value(ops[2]);
		return value ? conditions_of_true(get_cfg_for_function(ops[2]), value, depth - 1) : NonZeroBits();
	}

	case OpLogicalAnd:
		return conditions_of_both(conditions_of_true(cfg, ops[2], depth - 1), conditions_of_true(cfg, ops[3], depth - 1));

	case OpLogicalOr:
		return conditions_of_either(conditions_of_true(cfg, ops[2], depth - 1), conditions_of_true(cfg, ops[3], depth - 1));

	case OpINotEqual:
	{
		auto *zero = maybe_get<SPIRConstant>(ops[3]);
		SourceBits bits;
		if (!zero || zero->specialization || zero->scalar() != 0 || !find_source_bits(ops[2], bits, depth - 1))
			return {};
		return { { bits.source, bits.mask } };
	}

	default:
		return {};
	}
}

// What holds in a block because of the branches that lead to it from a block that dominates it.
CompilerWGSL::NonZeroBits CompilerWGSL::conditions_of_block(const CFG &cfg, uint32_t block, uint32_t from,
                                                            uint32_t depth) const
{
	NonZeroBits result;
	while (block != from)
	{
		uint32_t dominator = cfg.get_immediate_dominator(block);
		if (dominator == 0 || dominator == block)
			break;
		auto &branch = get<SPIRBlock>(dominator);
		if (branch.terminator == SPIRBlock::Select && branch.true_block == block && branch.false_block != block &&
		    cfg.get_preceding_edges(block).size() == 1)
			result = conditions_of_both(move(result), conditions_of_true(cfg, branch.condition, depth));
		block = dominator;
	}
	return result;
}

string CompilerWGSL::use_depth_alias(uint32_t var, const NonZeroBits &conditions)
{
	if (depth_aliases_used.insert(var).second)
		force_recompile();

	NonZeroBits use = conditions;
	if (current_emitting_block)
		use = conditions_of_both(move(use), conditions_of_block(get_cfg_for_current_function(),
		                                                        current_emitting_block->self, 0, 8));
	auto itr = depth_alias_conditions.find(var);
	if (itr == depth_alias_conditions.end())
		depth_alias_conditions[var] = use;
	else
		itr->second = conditions_of_either(itr->second, use);

	return join(to_name(var), "_float");
}

string CompilerWGSL::depth_alias_type(const SPIRType &type) const
{
	return join("texture_", type.image.dim == DimCube ? "cube" : "2d", type.image.arrayed ? "_array" : "", "<f32>");
}

bool CompilerWGSL::is_resource_active(VariableID id) const
{
	if (ir.is_library_module)
		return true;
	return active_resource_vars.count(id) != 0;
}

bool CompilerWGSL::is_resource_array_element_active(VariableID id, uint32_t element) const
{
	if (ir.is_library_module)
		return true;
	if (active_resource_vars.count(id) == 0)
		return false;
	auto itr = active_resource_array_elements.find(id);
	if (itr == active_resource_array_elements.end())
		return true;
	return itr->second.count(element) != 0;
}

bool CompilerWGSL::is_texture_sampled(VariableID id) const
{
	return sampled_textures.count(id) != 0;
}

bool CompilerWGSL::is_texture_loaded(VariableID id) const
{
	return loaded_textures.count(id) != 0;
}

void CompilerWGSL::analyze_texture_usage()
{
	sampled_textures.clear();
	loaded_textures.clear();
	if (ir.is_library_module)
		return;

	auto is_texture_type = [&](uint32_t type_id) {
		auto &type = get<SPIRType>(type_id);
		return type.basetype == SPIRType::Image || type.basetype == SPIRType::SampledImage;
	};
	unordered_set<uint32_t> textures;
	for (auto id : active_resource_vars)
		if (is_texture_type(get<SPIRVariable>(id).basetype))
			textures.insert(id);
	if (textures.empty())
		return;

	// Gather dependency edges from all reachable blocks before resolving image operations.
	// A formal parameter depends on its corresponding argument at every call site. The
	// direction matters: two different arguments to a load-only helper are both loaded,
	// but neither inherits an unrelated sampling operation on the other argument.
	struct TextureUsageHandler : OpcodeHandler
	{
		CompilerWGSL &wgsl;
		unordered_map<uint32_t, SmallVector<uint32_t>> sources;
		unordered_set<uint32_t> seen_functions;
		unordered_set<uint32_t> sampled;
		unordered_set<uint32_t> loaded;

		explicit TextureUsageHandler(CompilerWGSL &compiler_) : OpcodeHandler(compiler_), wgsl(compiler_) {}

		bool is_texture_type(uint32_t type_id) const
		{
			auto &type = wgsl.get<SPIRType>(type_id);
			return type.basetype == SPIRType::Image || type.basetype == SPIRType::SampledImage;
		}

		bool follow_function_call(const SPIRFunction &func) override
		{
			return seen_functions.insert(func.self).second;
		}

		void set_current_block(const SPIRBlock &block) override
		{
			for (auto &phi : block.phi_variables)
				if (is_texture_type(wgsl.get<SPIRVariable>(phi.function_variable).basetype))
					sources[phi.function_variable].push_back(phi.local_variable);
		}

		bool handle(Op op, const uint32_t *args, uint32_t length) override
		{
			switch (op)
			{
			case OpLoad:
			case OpCopyObject:
			case OpCopyLogical:
			case OpSampledImage:
			case OpImage:
			case OpAccessChain:
			case OpInBoundsAccessChain:
			case OpPtrAccessChain:
			case OpInBoundsPtrAccessChain:
				if (length >= 3 && is_texture_type(args[0]))
					sources[args[1]].push_back(args[2]);
				break;

			case OpSelect:
				if (length >= 5 && is_texture_type(args[0]))
				{
					sources[args[1]].push_back(args[3]);
					sources[args[1]].push_back(args[4]);
				}
				break;

			case OpVariable:
				if (length >= 4 && is_texture_type(args[0]))
					sources[args[1]].push_back(args[3]);
				break;

			case OpStore:
				if (length >= 2)
					if (auto *var = wgsl.maybe_get<SPIRVariable>(args[0]))
						if (is_texture_type(var->basetype))
							sources[args[0]].push_back(args[1]);
				break;

			case OpFunctionCall:
			{
				auto &func = wgsl.get<SPIRFunction>(args[2]);
				for (uint32_t i = 0; i < length - 3; i++)
					if (is_texture_type(func.arguments[i].type))
						sources[func.arguments[i].id].push_back(args[3 + i]);
				if (is_texture_type(args[0]))
					for (auto block_id : func.blocks)
					{
						auto &block = wgsl.get<SPIRBlock>(block_id);
						if (block.terminator == SPIRBlock::Return && block.return_value)
							sources[args[1]].push_back(block.return_value);
					}
				break;
			}

			case OpImageFetch:
			case OpImageRead:
			case OpImageSparseFetch:
			case OpImageSparseRead:
				loaded.insert(args[2]);
				break;

			case OpImageSampleExplicitLod:
			case OpImageSampleProjExplicitLod:
			case OpImageSampleDrefExplicitLod:
			case OpImageSampleProjDrefExplicitLod:
			case OpImageSampleImplicitLod:
			case OpImageSampleProjImplicitLod:
			case OpImageSampleDrefImplicitLod:
			case OpImageSampleProjDrefImplicitLod:
			case OpImageGather:
			case OpImageDrefGather:
			case OpImageSparseSampleImplicitLod:
			case OpImageSparseSampleExplicitLod:
			case OpImageSparseSampleDrefImplicitLod:
			case OpImageSparseSampleDrefExplicitLod:
			case OpImageSparseSampleProjImplicitLod:
			case OpImageSparseSampleProjExplicitLod:
			case OpImageSparseSampleProjDrefImplicitLod:
			case OpImageSparseSampleProjDrefExplicitLod:
			case OpImageSparseGather:
			case OpImageSparseDrefGather:
				sampled.insert(args[2]);
				break;

			default:
				break;
			}
			return true;
		}
	};
	TextureUsageHandler handler(*this);
	traverse_all_reachable_opcodes(get<SPIRFunction>(ir.default_entry_point), handler);

	auto collect = [&](const unordered_set<uint32_t> &roots, unordered_set<uint32_t> &result) {
		unordered_set<uint32_t> visited;
		vector<uint32_t> work(roots.begin(), roots.end());
		bool resolved = true;
		while (!work.empty())
		{
			auto id = work.back();
			work.pop_back();
			if (!visited.insert(id).second)
				continue;
			if (textures.count(id))
				result.insert(id);
			auto itr = handler.sources.find(id);
			if (itr != handler.sources.end())
				work.insert(work.end(), itr->second.begin(), itr->second.end());
			else if (!textures.count(id))
				resolved = false;
		}
		return resolved && (roots.empty() || !result.empty());
	};

	// Never mark a possibly filtered texture unfilterable if an unsupported alias
	// obscured the origin of a sampling operation.
	if (!collect(handler.sampled, sampled_textures))
		sampled_textures.insert(textures.begin(), textures.end());
	collect(handler.loaded, loaded_textures);
}

void CompilerWGSL::analyze_active_resources()
{
	active_resource_vars.clear();
	active_resource_array_elements.clear();

	if (ir.is_library_module)
		return;

	active_resource_vars = get_active_interface_variables();

	struct ResourceArrayUsageHandler : OpcodeHandler
	{
		const CompilerWGSL &wgsl;
		std::unordered_map<VariableID, std::unordered_set<uint32_t>> &elements;

		ResourceArrayUsageHandler(CompilerWGSL &compiler_,
		                          std::unordered_map<VariableID, std::unordered_set<uint32_t>> &elements_)
		    : OpcodeHandler(compiler_)
		    , wgsl(compiler_)
		    , elements(elements_)
		{
		}

		bool handle(Op opcode, const uint32_t *args, uint32_t length) override
		{
			if ((opcode == OpAccessChain || opcode == OpInBoundsAccessChain) && length >= 4)
			{
				uint32_t array_size = 0;
				uint32_t var_id = args[2];
				if (wgsl.is_resource_array_variable(var_id, array_size))
				{
					uint32_t idx_id = args[3];
					auto &set = elements[VariableID(var_id)];
					auto *c = wgsl.maybe_get<SPIRConstant>(idx_id);
					if (c && !c->specialization)
					{
						uint32_t ci = c->scalar();
						if (ci >= array_size)
							ci = array_size - 1;
						set.insert(ci);
					}
					else
					{
						for (uint32_t i = 0; i < array_size; i++)
							set.insert(i);
					}
				}
			}
			return true;
		}
	};

	ResourceArrayUsageHandler handler(*this, active_resource_array_elements);
	traverse_all_reachable_opcodes(get<SPIRFunction>(ir.default_entry_point), handler);

	for (VariableID var_id : active_resource_vars)
	{
		uint32_t array_size = 0;
		if (is_resource_array_variable(var_id, array_size))
		{
			auto itr = active_resource_array_elements.find(var_id);
			if (itr == active_resource_array_elements.end() || itr->second.empty())
			{
				auto &set = active_resource_array_elements[var_id];
				for (uint32_t i = 0; i < array_size; i++)
					set.insert(i);
			}
		}
	}
}

string CompilerWGSL::binding_attributes(uint32_t var_id, bool sampler_part, uint32_t binding_offset)
{
	uint32_t group = get_decoration(var_id, DecorationDescriptorSet);
	uint32_t binding = get_decoration(var_id, DecorationBinding);

	if (wgsl_options.resolve_binding_conflicts)
	{
		auto &bindings = sampler_part ? resolved_sampler_bindings : resolved_bindings;
		auto itr = bindings.find(var_id);
		if (itr != bindings.end())
			binding = itr->second;
	}
	else if (sampler_part)
	{
		auto itr = sampler_part_bindings.find(var_id);
		if (itr != sampler_part_bindings.end())
			binding = itr->second;
		else
			binding += wgsl_options.combined_sampler_binding_offset;
	}

	binding += binding_offset;

	return join("@group(", group, ") @binding(", binding, ") ");
}

uint32_t CompilerWGSL::get_resource_array_size(const SPIRType &type, uint32_t var_id) const
{
	if (type.array.empty())
		return 0;
	if (type.array.size() > 1)
		SPIRV_CROSS_THROW(join("Multidimensional arrays of textures or samplers ('", to_name(var_id),
		                       "') are not supported in WGSL."));
	uint32_t size = 0;
	if (type.array_size_literal[0])
	{
		size = type.array[0];
	}
	else
	{
		auto *c = maybe_get<SPIRConstant>(type.array[0]);
		if (!c || c->specialization)
			SPIRV_CROSS_THROW(join("Specialization-constant-sized arrays of textures or samplers ('", to_name(var_id),
			                       "') are not supported in WGSL."));
		size = c->scalar();
	}
	if (size == 0)
		SPIRV_CROSS_THROW(join("Runtime-sized arrays of textures or samplers ('", to_name(var_id),
		                       "') are not supported in WGSL."));
	return size;
}

bool CompilerWGSL::is_resource_array_variable(uint32_t var_id, uint32_t &array_size) const
{
	auto *var = maybe_get<SPIRVariable>(var_id);
	if (!var || var->storage != StorageClassUniformConstant)
		return false;
	auto &type = get_variable_data_type(*var);
	if (type.array.empty())
		return false;
	if (type.basetype != SPIRType::Image && type.basetype != SPIRType::SampledImage &&
	    type.basetype != SPIRType::Sampler)
		return false;
	array_size = get_resource_array_size(type, var_id);
	return true;
}

void CompilerWGSL::collect_dynamic_resource_accesses(uint32_t id, SmallVector<uint32_t> &out) const
{
	auto add_unique = [&](uint32_t rid)
	{
		if (resource_array_accesses.count(rid) == 0)
			return;
		if (find(out.begin(), out.end(), rid) == out.end())
			out.push_back(rid);
	};

	if (auto *combined = maybe_get<SPIRCombinedImageSampler>(id))
	{
		add_unique(combined->image);
		if (combined->sampler)
			add_unique(combined->sampler);
	}
	else
	{
		add_unique(id);
	}
}

void CompilerWGSL::emit_with_dynamic_resource_switch(uint32_t result_type_id, uint32_t result_id,
                                                     const SmallVector<uint32_t> &resource_ids,
                                                     const std::function<void(const std::string &)> &emit_case)
{
	SmallVector<uint32_t> dyn_ids;
	for (auto rid : resource_ids)
		collect_dynamic_resource_accesses(rid, dyn_ids);

	if (dyn_ids.empty())
	{
		emit_case("");
		return;
	}

	string lhs;
	if (result_type_id != 0 && result_id != 0)
	{
		auto &result_type = get<SPIRType>(result_type_id);
		if (result_type.basetype != SPIRType::Void)
		{
			if (!block_temporary_hoisting && current_continue_block && !hoisted_temporaries.count(result_id))
			{
				hoisted_temporaries.insert(result_id);
				force_recompile();
			}
			add_local_variable_name(result_id);
			lhs = to_name(result_id);
			if (!hoisted_temporaries.count(result_id))
				statement("var ", lhs, " : ", type_to_glsl(result_type), ";");
		}
	}

	std::function<void(size_t)> emit_level = [&](size_t depth)
	{
		if (depth == dyn_ids.size())
		{
			emit_case(lhs);
			return;
		}

		uint32_t dyn_id = dyn_ids[depth];
		const ResourceArrayAccess access = resource_array_accesses.at(dyn_id);
		string base_name = to_name(access.var_id);

		if (access.array_size == 1)
		{
			active_resource_override[dyn_id] = join(base_name, "_0");
			emit_level(depth + 1);
			active_resource_override.erase(dyn_id);
			return;
		}

		string idx_expr = access.index_expr;
		auto &idx_type = expression_type(access.index_id);
		if (idx_type.basetype != SPIRType::UInt)
			idx_expr = join("u32(", idx_expr, ")");

		statement("switch (", idx_expr, ")");
		begin_scope();
		for (uint32_t i = 0; i < access.array_size; i++)
		{
			if (i + 1 < access.array_size)
				statement("case ", i, "u:");
			else
				statement("default:");
			begin_scope();
			active_resource_override[dyn_id] = join(base_name, "_", i);
			emit_level(depth + 1);
			end_scope();
		}
		active_resource_override.erase(dyn_id);
		end_scope();
	};

	emit_level(0);

	if (!lhs.empty())
		set<SPIRExpression>(result_id, lhs, result_type_id, true);
}

void CompilerWGSL::resolve_binding_conflicts()
{
	// Mirrors tint's SPIR-V reader, which runs these steps:
	// 1. SPIRV-Tools split-combined-image-sampler: every combined image sampler becomes a new sampler variable
	//    followed by a new image variable, both with the original binding and with IDs above all existing IDs.
	// 2. SPIRV-Tools resolve-binding-conflicts: per group, the resources statically used by the entry point are
	//    sorted by binding, then samplers after non-samplers, then by ID, and every binding which is not greater
	//    than the previous one becomes the previous binding + 1.
	// 3. tint RemapSamplers: any sampler which still shares its binding point with another variable, used or not,
	//    is moved to the highest binding in its group + 1, in declaration order.
	resolved_bindings.clear();
	resolved_sampler_bindings.clear();

	unordered_set<VariableID> active;
	if (!ir.is_library_module)
		active = get_active_interface_variables();

	struct Resource
	{
		uint32_t var_id;
		uint32_t group;
		uint32_t binding;
		bool sampler;      // Sampler-like resources sort after textures with the same binding.
		bool sampler_part; // The sampler half of a combined image sampler.
		uint32_t order;    // ID of the variable after splitting combined image samplers.
		bool active;
	};
	SmallVector<Resource> resources;

	uint32_t split_id = uint32_t(ir.ids.size());
	ir.for_each_typed_id<SPIRVariable>(
	    [&](uint32_t, SPIRVariable &var)
	    {
		    if (var.storage == StorageClassFunction || var.storage == StorageClassInput ||
		        var.storage == StorageClassOutput || var.storage == StorageClassPushConstant)
			    return;
		    if (!has_decoration(var.self, DecorationDescriptorSet) || !has_decoration(var.self, DecorationBinding))
			    return;

		    const SPIRType *type = &get_variable_data_type(var);
		    while (!type->array.empty())
			    type = &this->get<SPIRType>(type->parent_type);

		    uint32_t group = get_decoration(var.self, DecorationDescriptorSet);
		    uint32_t binding = get_decoration(var.self, DecorationBinding);
		    bool is_active = ir.is_library_module || active.count(var.self) != 0;

		    if (type->basetype == SPIRType::SampledImage)
		    {
			    uint32_t sampler_order = split_id++;
			    uint32_t image_order = split_id++;
			    resources.push_back({ var.self, group, binding, true, true, sampler_order, is_active });
			    resources.push_back({ var.self, group, binding, false, false, image_order, is_active });
		    }
		    else
		    {
			    resources.push_back(
			        { var.self, group, binding, type->basetype == SPIRType::Sampler, false, var.self, is_active });
		    }
	    });

	// Step 2, resolve conflicts between the resources used by the entry point.
	unordered_map<uint32_t, SmallVector<Resource *>> groups;
	for (auto &res : resources)
		if (res.active)
			groups[res.group].push_back(&res);

	for (auto &group : groups)
	{
		auto &list = group.second;
		stable_sort(list.begin(), list.end(),
		            [](const Resource *a, const Resource *b)
		            {
			            if (a->binding != b->binding)
				            return a->binding < b->binding;
			            if (a->sampler != b->sampler)
				            return b->sampler;
			            return a->order < b->order;
		            });

		for (size_t i = 1; i < list.size(); i++)
			if (list[i]->binding <= list[i - 1]->binding)
				list[i]->binding = list[i - 1]->binding + 1;
	}

	// Step 3, move samplers which still share a binding point.
	unordered_map<uint32_t, uint32_t> max_binding;
	unordered_map<uint64_t, uint32_t> binding_use_count;
	for (auto &res : resources)
	{
		auto &m = max_binding[res.group];
		m = max(m, res.binding);
		binding_use_count[(uint64_t(res.group) << 32) | res.binding]++;
	}

	for (auto &res : resources)
	{
		if (res.sampler && binding_use_count[(uint64_t(res.group) << 32) | res.binding] > 1)
			res.binding = ++max_binding[res.group];
	}

	for (auto &res : resources)
		(res.sampler_part ? resolved_sampler_bindings : resolved_bindings)[res.var_id] = res.binding;
}

bool CompilerWGSL::valid_uniform_layout(uint32_t type_id)
{
	auto &type = get<SPIRType>(type_id);
	if (!type.array.empty())
	{
		if (!type.array_size_literal.back() || !type.array.back())
			SPIRV_CROSS_THROW("WGSL uniform arrays require a fixed literal size.");
		return get_decoration(type_id, DecorationArrayStride) % 16 == 0 && valid_uniform_layout(type.parent_type);
	}

	for (uint32_t i = 0; i < type.member_types.size(); i++)
	{
		uint32_t id = type.member_types[i];
		auto &member = get<SPIRType>(id);
		if (member.array.empty() && member.basetype != SPIRType::Struct)
			continue;
		uint32_t offset = get_member_decoration(type.self, i, DecorationOffset);
		if (offset % 16 || !valid_uniform_layout(id))
			return false;
		if (member.array.empty() && i + 1 < type.member_types.size())
		{
			uint32_t align, size;
			wgsl_layout(id, false, align, size);
			if (get_member_decoration(type.self, i + 1, DecorationOffset) < offset + round_up(size, 16))
				return false;
		}
	}
	return true;
}

string CompilerWGSL::uniform_value(const string &raw, uint32_t type_id, uint32_t offset, bool transpose)
{
	auto &type = get<SPIRType>(type_id);
	string args;
	if (!type.array.empty())
	{
		if (!type.array_size_literal.back() || !type.array.back())
			SPIRV_CROSS_THROW("Cannot reconstruct a WGSL uniform array without a fixed literal size.");
		uint32_t align, size;
		wgsl_layout(type.parent_type, transpose, align, size);
		uint32_t stride = round_up(size, align);
		for (uint32_t i = 0; i < type.array.back(); i++)
			args += join(i ? ", " : "", uniform_value(raw, type.parent_type, offset + i * stride, transpose));
	}
	else if (type.basetype == SPIRType::Struct)
	{
		for (uint32_t i = 0; i < type.member_types.size(); i++)
		{
			uint32_t physical = get_extended_member_decoration(type.self, i, SPIRVCrossDecorationPhysicalTypeID);
			uint32_t start = offset + get_member_decoration(type.self, i, DecorationOffset);
			bool row_major = !physical && has_member_decoration(type.self, i, DecorationRowMajor);
			args += join(i ? ", " : "",
			             uniform_value(raw, physical ? physical : uint32_t(type.member_types[i]), start, row_major));
		}
	}
	else
	{
		if (type.width != 32 || (type.basetype != SPIRType::Float && type.basetype != SPIRType::Int &&
		                         type.basetype != SPIRType::UInt))
			SPIRV_CROSS_THROW("Raw WGSL uniforms require f32, i32 or u32 components.");

		auto column = type;
		if (transpose && column.columns > 1)
			swap(column.columns, column.vecsize);
		uint32_t count = column.columns;
		column.columns = 1;
		uint32_t stride = column.vecsize == 3 ? 16 : column.vecsize * 4;
		for (uint32_t i = 0; i < count; i++, offset += stride)
		{
			uint32_t word = offset / 4;
			uint32_t component = word % 4;
			string value;
			if (component + column.vecsize <= 4)
			{
				value = join(raw, "[", word / 4, "]");
				if (column.vecsize < 4)
					value += "." + string("xyzw").substr(component, column.vecsize);
			}
			else
			{
				// Scalar layout can place a vector across two vec4s. Assemble the individual
				// words before bitcasting, without truncating or reading the wrong components.
				value = join("vec", column.vecsize, "u(");
				for (uint32_t r = 0; r < column.vecsize; r++)
					value += join(r ? ", " : "", raw, "[", (word + r) / 4, "].", string("xyzw").substr((word + r) % 4, 1));
				value += ")";
			}
			if (column.basetype != SPIRType::UInt)
				value = join("bitcast<", type_to_glsl(column), ">(", value, ")");
			if (count == 1)
				return value;
			args += join(i ? ", " : "", value);
		}
	}
	return join(declared_type_to_wgsl(type_id, transpose), "(", args, ")");
}

void CompilerWGSL::emit_uniform_block(const SPIRVariable &var, const string &attributes)
{
	auto &type = get<SPIRType>(var.basetype);
	string name = to_name(var.self);
	string decl = type_to_glsl(type, var.self);
	bool scalar_layout = scalar_uniform_layouts.count(type.self) != 0;
	if (!scalar_layout && valid_uniform_layout(type.self))
	{
		statement(attributes, "var<uniform> ", name, " : ", decl, ";");
		return;
	}

	// Preserve the host layout without requiring uniform_buffer_standard_layout.
	size_t host_size;
	if (scalar_layout)
		host_size = get_declared_struct_size(get<SPIRType>(type.self));
	else
	{
		uint32_t align, size;
		wgsl_layout(type.self, false, align, size);
		host_size = size;
	}
	string raw = name + "_raw", load = name + "_load";
	for (auto *unique : { &raw, &load })
	{
		ParsedIR::sanitize_underscores(*unique);
		update_name_cache(resource_names, block_names, *unique);
	}
	statement(attributes, "var<uniform> ", raw, " : array<vec4<u32>, ", (host_size + 15) / 16, ">;");
	statement("fn ", load, "() -> ", decl);
	begin_scope();
	statement("return ", uniform_value(raw, type.self, 0, false), ";");
	end_scope();
	uniform_loads[var.self] = load;
}

// A private copy of a uniform would not count as uniform, so barriers could not depend on it. A local one does.
void CompilerWGSL::emit_uniform_copies(const SPIRFunction &func)
{
	if (uniform_loads.empty())
		return;

	std::set<uint32_t> used;
	unordered_set<VariableID> accessed;
	InterfaceVariableAccessHandler handler(*this, accessed);
	auto mark = [&](uint32_t id) {
		if (uniform_loads.count(id))
			used.insert(id);
	};

	for (auto block_id : func.blocks)
	{
		auto &block = get<SPIRBlock>(block_id);
		// Phi operands and return values have already been separated from block.ops by the parser.
		for (auto &phi : block.phi_variables)
			mark(phi.local_variable);
		if (block.terminator == SPIRBlock::Return)
			mark(block.return_value);

		for (auto &i : block.ops)
		{
			auto op = static_cast<Op>(i.op);
			auto *ops = stream(i);
			// Inspect only this function, not its callees: each callee gets its own local copy.
			// Use typed variable accesses, so literals (such as a GLSL.std.450 opcode) are not IDs.
			if (!handler.handle(op, ops, i.length))
				SPIRV_CROSS_THROW("Invalid SPIR-V while analyzing uniform copies.");

			// Also cover pointer/value aliases not handled by InterfaceVariableAccessHandler.
			switch (op)
			{
			case OpCopyLogical:
			case OpInBoundsPtrAccessChain:
				if (i.length >= 3)
					mark(ops[2]);
				break;

			case OpCopyMemorySized:
			case OpStore:
				if (i.length >= 2)
					mark(ops[1]);
				break;

			case OpVariable:
				if (i.length >= 4)
					mark(ops[3]);
				break;

			default:
				break;
			}
		}
	}
	for (auto id : accessed)
		mark(id);

	for (uint32_t id : used)
		statement("var ", to_name(id), " = ", uniform_loads.at(id), "();");
}

void CompilerWGSL::emit_buffer_block(const SPIRVariable &var)
{
	auto &type = get<SPIRType>(var.basetype);
	if (!type.array.empty())
		SPIRV_CROSS_THROW("Arrays of buffers are not supported in WGSL.");

	bool ssbo = var.storage == StorageClassStorageBuffer ||
	            ir.meta[type.self].decoration.decoration_flags.get(DecorationBufferBlock);

	add_resource_name(var.self);

	string space;
	if (ssbo)
	{
		auto flags = ir.get_buffer_block_flags(var);
		bool readonly = flags.get(DecorationNonWritable);
		space = readonly ? "storage, read" : "storage, read_write";
	}
	else
	{
		emit_uniform_block(var, binding_attributes(var.self));
		return;
	}

	statement(binding_attributes(var.self), "var<", space, "> ", to_name(var.self), " : ",
	          type_to_glsl(type, var.self), ";");
}

void CompilerWGSL::emit_push_constant_block(const SPIRVariable &var)
{
	add_resource_name(var.self);

	uint32_t group = wgsl_options.push_constant_group;
	uint32_t binding = wgsl_options.push_constant_binding;
	if (has_decoration(var.self, DecorationDescriptorSet))
		group = get_decoration(var.self, DecorationDescriptorSet);
	if (has_decoration(var.self, DecorationBinding))
		binding = get_decoration(var.self, DecorationBinding);

	emit_uniform_block(var, join("@group(", group, ") @binding(", binding, ") "));
}

void CompilerWGSL::emit_uniform(const SPIRVariable &var)
{
	auto &type = get<SPIRType>(var.basetype);
	add_resource_name(var.self);
	auto name = to_name(var.self);

	if (!type.array.empty())
	{
		uint32_t count = get_resource_array_size(type, var.self);
		auto &elem_type = get<SPIRType>(get_variable_data_type(var).parent_type);
		for (uint32_t i = 0; i < count; i++)
		{
			if (wgsl_options.omit_unused_resources && !ir.is_library_module &&
			    !is_resource_array_element_active(var.self, i))
				continue;
			string elem_name = join(name, "_", i);
			resource_names.insert(elem_name);
			switch (type.basetype)
			{
			case SPIRType::SampledImage:
			{
				statement(binding_attributes(var.self, false, i), "var ", elem_name, " : ",
				          type_to_glsl(elem_type, var.self), ";");
				string samp_name = join(elem_name, "_sampler");
				resource_names.insert(samp_name);
				statement(binding_attributes(var.self, true, i), "var ", samp_name, " : ",
				          is_comparison_sampler(var.self) ? "sampler_comparison" : "sampler", ";");
				break;
			}

			case SPIRType::Image:
			case SPIRType::Sampler:
				statement(binding_attributes(var.self, false, i), "var ", elem_name, " : ",
				          type_to_glsl(elem_type, var.self), ";");
				break;

			default:
				SPIRV_CROSS_THROW("Uniform type is not supported in WGSL.");
			}
		}
		return;
	}

	switch (type.basetype)
	{
	case SPIRType::SampledImage:
		statement(binding_attributes(var.self), "var ", name, " : ", type_to_glsl(type, var.self), ";");
		statement(binding_attributes(var.self, true), "var ", name,
		          "_sampler : ", is_comparison_sampler(var.self) ? "sampler_comparison" : "sampler", ";");
		break;

	case SPIRType::Image:
	case SPIRType::Sampler:
		if (is_buffer_image(var.self))
		{
			statement(binding_attributes(var.self), "var<storage, read_write> ", name, " : ",
			          buffer_image_layouts[buffer_image_layout(var.self)].name, ";");
			break;
		}
		statement(binding_attributes(var.self), "var ", name, " : ", type_to_glsl(type, var.self), ";");
		if (depth_aliases_used.count(var.self))
		{
			string alias_name = join(name, "_float");
			resource_names.insert(alias_name);
			statement("@group(", get_decoration(var.self, DecorationDescriptorSet), ") @binding(",
			          depth_alias_bindings[var.self], ") var ", alias_name, " : ", depth_alias_type(type), ";");
		}
		break;

	default:
		SPIRV_CROSS_THROW("Uniform type is not supported in WGSL.");
	}
}

void CompilerWGSL::emit_resources()
{
	uniform_loads.clear();
	auto &execution = get_entry_point();

	replace_illegal_names();

	emit_constants_and_structs();

	bool emitted = false;

	const bool filter_unused = wgsl_options.omit_unused_resources && !ir.is_library_module;

	// Output UBOs and SSBOs
	ir.for_each_typed_id<SPIRVariable>(
	    [&](uint32_t, SPIRVariable &var)
	    {
		    auto &type = this->get<SPIRType>(var.basetype);

		    bool is_block_storage = type.storage == StorageClassStorageBuffer || type.storage == StorageClassUniform;
		    bool has_block_flags = ir.meta[type.self].decoration.decoration_flags.get(DecorationBlock) ||
		                           ir.meta[type.self].decoration.decoration_flags.get(DecorationBufferBlock);

		    if (var.storage != StorageClassFunction && type.pointer && is_block_storage && !is_hidden_variable(var) &&
		        has_block_flags)
		    {
			    if (filter_unused && !is_resource_active(var.self))
				    return;
			    emit_buffer_block(var);
			    emitted = true;
		    }
	    });

	// Output push constant blocks
	ir.for_each_typed_id<SPIRVariable>(
	    [&](uint32_t, SPIRVariable &var)
	    {
		    auto &type = this->get<SPIRType>(var.basetype);
		    if (var.storage != StorageClassFunction && type.pointer && type.storage == StorageClassPushConstant &&
		        !is_hidden_variable(var))
		    {
			    if (filter_unused && !is_resource_active(var.self))
				    return;
			    emit_push_constant_block(var);
			    emitted = true;
		    }
	    });

	// Output textures and samplers.
	ir.for_each_typed_id<SPIRVariable>(
	    [&](uint32_t, SPIRVariable &var)
	    {
		    auto &type = this->get<SPIRType>(var.basetype);
		    if (var.storage != StorageClassFunction && !is_builtin_variable(var) && !var.remapped_variable &&
		        type.pointer && type.storage == StorageClassUniformConstant && !is_hidden_variable(var))
		    {
			    if (filter_unused && !is_resource_active(var.self))
				    return;
			    emit_uniform(var);
			    emitted = true;
		    }
	    });

	if (emitted)
		statement("");
	emitted = false;

	// Stage inputs and outputs are declared as private variables.
	unordered_set<uint32_t> emitted_builtins;
	ir.for_each_typed_id<SPIRVariable>(
	    [&](uint32_t, SPIRVariable &var)
	    {
		    auto &type = this->get<SPIRType>(var.basetype);
		    if ((var.storage != StorageClassInput && var.storage != StorageClassOutput) || !type.pointer ||
		        !interface_variable_exists_in_entry_point(var.self))
			    return;

		    auto &active = var.storage == StorageClassInput ? active_input_builtins : active_output_builtins;
		    if (has_decoration(var.self, DecorationBuiltIn))
		    {
			    auto builtin = BuiltIn(get_decoration(var.self, DecorationBuiltIn));
			    uint32_t key = (uint32_t(var.storage) << 16) | uint32_t(builtin);
			    if (!active.get(builtin) || emitted_builtins.count(key))
				    return;
			    emitted_builtins.insert(key);
			    if (builtin == BuiltInClipDistance)
				    clip_distance_count =
				        get_variable_data_type(var).array.empty() ? 1 : get_variable_data_type(var).array.back();
			    string init;
			    if (builtin == BuiltInPointCoord)
				    init = " = vec2f(0.5)";
			    else if (builtin == BuiltInViewIndex && var.storage == StorageClassInput)
			    {
				    // The driver renders a multiview pass once per view, with a pipeline that sets this.
				    statement("@id(65535) override godot_view_index : u32 = 0u;");
				    init = join(" = ", type_to_glsl(get_variable_data_type(var)), "(godot_view_index)");
			    }
			    else if (builtin == BuiltInSubgroupSize && wgsl_options.emulate_subgroups)
				    init = " = 1u";
			    statement("var<private> ", builtin_to_glsl(builtin, var.storage), " : ",
			              type_to_glsl(get_variable_data_type(var)), init, ";");
			    private_types.push_back(get_variable_data_type_id(var));
			    emitted = true;
		    }
		    else if (is_builtin_type(get_variable_data_type(var)))
		    {
			    auto &block_type = get_variable_data_type(var);
			    for (uint32_t i = 0; i < uint32_t(block_type.member_types.size()); i++)
			    {
				    if (!has_member_decoration(block_type.self, i, DecorationBuiltIn))
					    continue;
				    auto builtin = BuiltIn(get_member_decoration(block_type.self, i, DecorationBuiltIn));
				    uint32_t key = (uint32_t(var.storage) << 16) | uint32_t(builtin);
				    if (!active.get(builtin) || emitted_builtins.count(key))
					    continue;
				    emitted_builtins.insert(key);
				    auto &member_type = this->get<SPIRType>(block_type.member_types[i]);
				    if (builtin == BuiltInClipDistance)
					    clip_distance_count = member_type.array.empty() ? 1 : member_type.array.back();
				    statement("var<private> ", builtin_to_glsl(builtin, var.storage), " : ", type_to_glsl(member_type),
				              ";");
				    private_types.push_back(block_type.member_types[i]);
				    emitted = true;
			    }
		    }
		    else
		    {
			    add_resource_name(var.self);
			    statement("var<private> ", to_name(var.self), " : ",
			              type_to_glsl(get_variable_data_type(var), var.self), ";");
			    private_types.push_back(get_variable_data_type_id(var));
			    emitted = true;
		    }
	    });

	// Subpass inputs require @builtin(position) (gl_FragCoord) in fragment shaders.
	if (uses_subpass_input && execution.model == ExecutionModelFragment)
	{
		uint32_t fragcoord_key = (uint32_t(StorageClassInput) << 16) | uint32_t(BuiltInFragCoord);
		if (!emitted_builtins.count(fragcoord_key))
		{
			emitted_builtins.insert(fragcoord_key);
			statement("var<private> ", builtin_to_glsl(BuiltInFragCoord, StorageClassInput), " : vec4f;");
			emitted = true;
		}
	}

	// Global variables.
	for (auto global : global_variables)
	{
		auto &var = get<SPIRVariable>(global);
		if (is_hidden_variable(var, true))
			continue;

		if (var.storage == StorageClassPrivate || var.storage == StorageClassWorkgroup)
		{
			if (var.storage == StorageClassWorkgroup && execution.model != ExecutionModelGLCompute)
				SPIRV_CROSS_THROW("Workgroup variables are only supported in compute shaders.");

			add_resource_name(var.self);
			statement(variable_decl(var), ";");
			if (var.storage == StorageClassPrivate)
				private_types.push_back(get_variable_data_type_id(var));
			emitted = true;
		}
	}

	if (emitted)
		statement("");
}

// Entry point wrapper

string CompilerWGSL::interpolation_attributes(const Bitset &flags, const SPIRType &type, StorageClass storage,
                                              bool flat_required)
{
	auto &execution = get_entry_point();
	bool interpolated = (execution.model == ExecutionModelVertex && storage == StorageClassOutput) ||
	                    (execution.model == ExecutionModelFragment && storage == StorageClassInput);
	if (!interpolated)
		return "";

	if (flat_required || flags.get(DecorationFlat) || type.basetype == SPIRType::Int || type.basetype == SPIRType::UInt)
		return "@interpolate(flat) ";

	const char *interp = flags.get(DecorationNoPerspective) ? "linear" : "perspective";
	if (flags.get(DecorationCentroid))
		return join("@interpolate(", interp, ", centroid) ");
	else if (flags.get(DecorationSample))
		return join("@interpolate(", interp, ", sample) ");
	else if (flags.get(DecorationNoPerspective))
		return "@interpolate(linear) ";
	return "";
}

void CompilerWGSL::collect_packed_location_slots(uint32_t type_id, uint32_t &location, uint32_t component,
                                                 unordered_map<uint32_t, uint32_t> &location_counts,
                                                 unordered_set<uint32_t> &packed) const
{
	auto &type = get<SPIRType>(type_id);

	if (!type.array.empty())
	{
		if (!type.array_size_literal.back())
			return;
		for (uint32_t i = 0; i < type.array.back(); i++)
			collect_packed_location_slots(type.parent_type, location, component, location_counts, packed);
		return;
	}

	if (type.basetype == SPIRType::Struct)
	{
		for (uint32_t i = 0; i < uint32_t(type.member_types.size()); i++)
		{
			if (has_member_decoration(type.self, i, DecorationLocation))
				location = get_member_decoration(type.self, i, DecorationLocation);
			uint32_t member_component = has_member_decoration(type.self, i, DecorationComponent) ?
			                                get_member_decoration(type.self, i, DecorationComponent) :
			                                0;
			collect_packed_location_slots(type.member_types[i], location, member_component, location_counts, packed);
		}
		return;
	}

	if (type.columns > 1)
	{
		for (uint32_t i = 0; i < type.columns; i++)
			collect_packed_location_slots(type.parent_type, location, component, location_counts, packed);
		return;
	}

	if (++location_counts[location] > 1 || component != 0)
		packed.insert(location);
	location++;
}

unordered_set<uint32_t> CompilerWGSL::get_packed_locations() const
{
	unordered_set<uint32_t> packed;
	if (ir.is_library_module)
		return packed;

	auto &execution = get_entry_point();
	StorageClass storage;
	if (execution.model == ExecutionModelVertex)
		storage = StorageClassOutput;
	else if (execution.model == ExecutionModelFragment)
		storage = StorageClassInput;
	else
		return packed;

	unordered_map<uint32_t, uint32_t> location_counts;
	ir.for_each_typed_id<SPIRVariable>(
	    [&](uint32_t, const SPIRVariable &var)
	    {
		    auto &type = this->get<SPIRType>(var.basetype);
		    if (var.storage != storage || !type.pointer || !interface_variable_exists_in_entry_point(var.self))
			    return;

		    auto &data_type = get_variable_data_type(var);
		    if (has_decoration(var.self, DecorationBuiltIn) || is_builtin_type(data_type))
			    return;

		    uint32_t location = get_decoration(var.self, DecorationLocation);
		    uint32_t component = get_decoration(var.self, DecorationComponent);
		    collect_packed_location_slots(get_variable_data_type_id(var), location, component, location_counts, packed);
	    });

	return packed;
}

void CompilerWGSL::add_stage_io_member(SmallVector<StageIOMember> &members, const string &lhs, const string &name,
                                       uint32_t type_id, uint32_t &location, uint32_t component, const Bitset &flags,
                                       StorageClass storage, bool flat_required)
{
	auto &type = get<SPIRType>(type_id);

	if (!type.array.empty())
	{
		if (!type.array_size_literal.back())
			SPIRV_CROSS_THROW("Stage I/O arrays must have a literal size in WGSL.");
		for (uint32_t i = 0; i < type.array.back(); i++)
			add_stage_io_member(members, join(lhs, "[", i, "]"), join(name, "_", i), type.parent_type, location,
			                    component, flags, storage, flat_required);
		return;
	}

	if (type.basetype == SPIRType::Struct)
	{
		for (uint32_t i = 0; i < uint32_t(type.member_types.size()); i++)
		{
			if (has_member_decoration(type.self, i, DecorationLocation))
				location = get_member_decoration(type.self, i, DecorationLocation);
			uint32_t member_component = has_member_decoration(type.self, i, DecorationComponent) ?
			                                get_member_decoration(type.self, i, DecorationComponent) :
			                                0;
			Bitset member_flags = flags;
			member_flags.merge_or(get_member_decoration_bitset(type.self, i));
			auto member_name = to_member_name(type, i);
			add_stage_io_member(members, join(lhs, ".", member_name), join(name, "_", member_name),
			                    type.member_types[i], location, member_component, member_flags, storage, flat_required);
		}
		return;
	}

	if (type.columns > 1)
	{
		for (uint32_t i = 0; i < type.columns; i++)
			add_stage_io_member(members, join(lhs, "[", i, "]"), join(name, "_", i), type.parent_type, location,
			                    component, flags, storage, flat_required);
		return;
	}

	if (type.basetype == SPIRType::Boolean)
		SPIRV_CROSS_THROW("Boolean stage inputs and outputs are not supported in WGSL.");

	StageIOMember member;
	member.lhs = lhs;
	member.name = name;
	member.type_id = type_id;
	member.wgsl_type = type_to_glsl(type);
	member.sort_key = location * 2;
	member.location = location;
	member.component = component;
	member.interp = interpolation_attributes(flags, type, storage, flat_required);
	member.attributes = join("@location(", location, ") ", member.interp);
	members.push_back(std::move(member));
	location++;
}

void CompilerWGSL::add_stage_io_builtin(SmallVector<StageIOMember> &members, BuiltIn builtin, uint32_t type_id,
                                        StorageClass storage, bool invariant)
{
	auto &execution = get_entry_point();
	auto name = wgsl_builtin_name(builtin, storage);
	if (name.empty())
	{
		// Some builtins are written but have no equivalent in WGSL. They are ignored.
		if (builtin == BuiltInPointSize)
		{
			warn(WGSL_WARNING_IGNORED_BUILTIN, "gl_PointSize is written, but ignored since WGSL always renders points with size 1.");
			return;
		}
		if (builtin == BuiltInPosition && storage == StorageClassInput)
			return;
		// Points are always one pixel in WGSL, so gl_PointCoord is the pixel center (see the private variable).
		if (builtin == BuiltInPointCoord && storage == StorageClassInput)
			return;
		// WGSL has no multiview; the private variable reads the godot_view_index override instead.
		if (builtin == BuiltInViewIndex && storage == StorageClassInput)
			return;
		// WGSL does not run side effects (or report anything) for helper invocations, so the private variable is false.
		if (builtin == BuiltInHelperInvocation && storage == StorageClassInput)
			return;
		if (builtin == BuiltInClipDistance)
		{
			warn(WGSL_WARNING_IGNORED_BUILTIN,
			     storage == StorageClassInput ? "gl_ClipDistance input is not available in WGSL and reads as zero." :
			                                    "gl_ClipDistance is written, but ignored outside of vertex shaders.");
			return;
		}
		SPIRV_CROSS_THROW(join("Builtin ", builtin_to_glsl(builtin, storage), " is not supported in WGSL."));
	}

	if (builtin == BuiltInClipDistance)
		require_enable(requires_clip_distances);
	if (builtin == BuiltInSubgroupSize || builtin == BuiltInSubgroupLocalInvocationId)
	{
		// The private variables already have the values of a single invocation subgroup.
		if (wgsl_options.emulate_subgroups)
			return;
		require_enable(requires_subgroups);
	}

	(void)execution;
	auto &type = get<SPIRType>(type_id);

	StageIOMember member;
	member.name = builtin_to_glsl(builtin, storage);
	member.lhs = member.name;
	member.type_id = type_id;
	member.wgsl_type = wgsl_builtin_type(builtin);
	member.sort_key = 0x10000 + uint32_t(builtin);
	member.is_builtin = true;
	member.attributes = join("@builtin(", name, ") ");
	if (invariant && builtin == BuiltInPosition)
		member.attributes += "@invariant ";

	// Sample mask is an array in SPIR-V.
	if (builtin == BuiltInSampleMask && !type.array.empty())
	{
		member.lhs += "[0]";
		member.type_id = type.parent_type;
	}

	members.push_back(std::move(member));
}

void CompilerWGSL::collect_stage_io(StorageClass storage, SmallVector<StageIOMember> &members)
{
	auto &active = storage == StorageClassInput ? active_input_builtins : active_output_builtins;
	unordered_set<uint32_t> seen_builtins;

	ir.for_each_typed_id<SPIRVariable>(
	    [&](uint32_t, SPIRVariable &var)
	    {
		    auto &type = this->get<SPIRType>(var.basetype);
		    if (var.storage != storage || !type.pointer || !interface_variable_exists_in_entry_point(var.self))
			    return;

		    auto &data_type = get_variable_data_type(var);
		    bool invariant = has_decoration(var.self, DecorationInvariant);

		    if (has_decoration(var.self, DecorationBuiltIn))
		    {
			    auto builtin = BuiltIn(get_decoration(var.self, DecorationBuiltIn));
			    if (active.get(builtin) && !seen_builtins.count(builtin))
			    {
				    seen_builtins.insert(builtin);
				    add_stage_io_builtin(members, builtin, get_variable_data_type_id(var), storage, invariant);
			    }
		    }
		    else if (is_builtin_type(data_type))
		    {
			    for (uint32_t i = 0; i < uint32_t(data_type.member_types.size()); i++)
			    {
				    if (!has_member_decoration(data_type.self, i, DecorationBuiltIn))
					    continue;
				    auto builtin = BuiltIn(get_member_decoration(data_type.self, i, DecorationBuiltIn));
				    if (!active.get(builtin) || seen_builtins.count(builtin))
					    continue;
				    seen_builtins.insert(builtin);
				    bool member_invariant = invariant || has_member_decoration(data_type.self, i, DecorationInvariant);
				    add_stage_io_builtin(members, builtin, data_type.member_types[i], storage, member_invariant);
			    }
		    }
		    else
		    {
			    uint32_t location = get_decoration(var.self, DecorationLocation);
			    uint32_t component = get_decoration(var.self, DecorationComponent);
			    auto flags = get_decoration_bitset(var.self);
			    if (storage == StorageClassOutput && get_entry_point().model == ExecutionModelFragment &&
			        has_decoration(var.self, DecorationIndex))
			    {
				    require_enable(requires_dual_source_blending);
			    }
			    auto name = to_name(var.self);
			    size_t first = members.size();
			    add_stage_io_member(members, name, name, get_variable_data_type_id(var), location, component, flags,
			                        storage, false);

			    if (requires_dual_source_blending && has_decoration(var.self, DecorationIndex))
			    {
				    uint32_t index = get_decoration(var.self, DecorationIndex);
				    for (size_t i = first; i < members.size(); i++)
				    {
					    members[i].attributes += join("@blend_src(", index, ") ");
					    members[i].sort_key += index;
					    members[i].has_blend_src = true;
					    members[i].blend_src = index;
				    }
			    }
		    }
	    });

	stable_sort(members.begin(), members.end(),
	            [](const StageIOMember &a, const StageIOMember &b) { return a.sort_key < b.sort_key; });

	auto &execution = get_entry_point();
	bool is_vertex_input = execution.model == ExecutionModelVertex && storage == StorageClassInput;
	bool is_inter_stage = (execution.model == ExecutionModelVertex && storage == StorageClassOutput) ||
	                      (execution.model == ExecutionModelFragment && storage == StorageClassInput);

	unordered_set<string> used_member_names;
	for (auto &m : members)
		used_member_names.insert(m.name);

	SmallVector<StageIOMember> result;
	result.reserve(members.size());

	size_t i = 0;
	while (i < members.size())
	{
		if (members[i].is_builtin)
		{
			result.push_back(std::move(members[i]));
			i++;
			continue;
		}

		size_t end = i + 1;
		while (end < members.size() && !members[end].is_builtin && members[end].sort_key == members[i].sort_key)
			end++;

		size_t count = end - i;
		uint32_t loc = members[i].location;
		bool any_nonzero_component = false;
		for (size_t k = i; k < end; k++)
			if (members[k].component != 0)
				any_nonzero_component = true;

		if (is_vertex_input)
		{
			if (count > 1 || any_nonzero_component)
				SPIRV_CROSS_THROW("Multiple stage inputs or outputs at the same location (Component decoration) are "
				                  "not supported in WGSL.");
			result.push_back(std::move(members[i]));
			i = end;
			continue;
		}

		bool force_packed = is_inter_stage && wgsl_options.packed_locations.count(loc) != 0;
		if (count == 1 && !any_nonzero_component && !force_packed)
		{
			result.push_back(std::move(members[i]));
			i = end;
			continue;
		}

		auto &first_type = get<SPIRType>(members[i].type_id);
		const string &first_interp = members[i].interp;
		bool used_comp[4] = {};
		SmallVector<StageIOMember::Component> packed_components;

		for (size_t k = i; k < end; k++)
		{
			auto &m = members[k];
			auto &t = get<SPIRType>(m.type_id);
			if (t.basetype != first_type.basetype || t.width != first_type.width)
				SPIRV_CROSS_THROW(join("Stage I/O variables at location ", loc, " must have the same scalar type."));
			if (m.interp != first_interp)
				SPIRV_CROSS_THROW(
				    join("Stage I/O variables at location ", loc, " must have the same interpolation."));
			if (m.component >= 4 || m.component + t.vecsize > 4)
				SPIRV_CROSS_THROW(
				    join("Stage I/O variable at location ", loc, " exceeds the four components of a location."));
			for (uint32_t c = m.component; c < m.component + t.vecsize; c++)
			{
				if (used_comp[c])
					SPIRV_CROSS_THROW(
					    join("Multiple stage I/O variables occupy component ", c, " of location ", loc, "."));
				used_comp[c] = true;
			}
			packed_components.push_back({ m.lhs, m.type_id, m.component, t.vecsize });
		}

		sort(packed_components.begin(), packed_components.end(),
		     [](const StageIOMember::Component &a, const StageIOMember::Component &b) {
			     return a.component < b.component;
		     });

		SPIRType vec4_type = first_type;
		vec4_type.vecsize = 4;
		vec4_type.columns = 1;
		vec4_type.array.clear();

		StageIOMember packed_member;
		packed_member.location = loc;
		packed_member.sort_key = members[i].sort_key;
		packed_member.has_blend_src = members[i].has_blend_src;
		packed_member.blend_src = members[i].blend_src;
		packed_member.type_id = members[i].type_id;
		packed_member.wgsl_type = type_to_glsl(vec4_type);
		packed_member.interp = first_interp;
		packed_member.attributes = join("@location(", loc, ") ", first_interp);
		if (packed_member.has_blend_src)
			packed_member.attributes += join("@blend_src(", packed_member.blend_src, ") ");

		string base_name = packed_member.has_blend_src ? join("spvLocation", loc, "_", packed_member.blend_src) :
		                                                 join("spvLocation", loc);
		string candidate = base_name;
		uint32_t suffix = 0;
		while (used_member_names.count(candidate))
			candidate = join(base_name, "_", suffix++);
		used_member_names.insert(candidate);
		packed_member.name = candidate;
		packed_member.packed = std::move(packed_components);
		result.push_back(std::move(packed_member));
		i = end;
	}

	members = std::move(result);
}

// WGSL treats values read from private variables, and from a struct with any per-invocation member, as
// non-uniform. Pass the inputs that are equal in a whole workgroup on their own, so that they can guard barriers.
SmallVector<CompilerWGSL::StageIOMember> CompilerWGSL::take_workgroup_inputs(SmallVector<StageIOMember> &inputs) const
{
	SmallVector<StageIOMember> workgroup_inputs, others;
	if (get_entry_point().model != ExecutionModelGLCompute)
		return workgroup_inputs;
	for (auto &m : inputs)
	{
		bool uniform = m.attributes.find("@builtin(workgroup_id)") != string::npos ||
		               m.attributes.find("@builtin(num_workgroups)") != string::npos;
		(uniform ? workgroup_inputs : others).push_back(std::move(m));
	}
	inputs = std::move(others);
	return workgroup_inputs;
}

void CompilerWGSL::emit_entry_point_wrapper()
{
	auto &execution = get_entry_point();

	SmallVector<StageIOMember> inputs, outputs;
	collect_stage_io(StorageClassInput, inputs);
	collect_stage_io(StorageClassOutput, outputs);
	auto workgroup_inputs = take_workgroup_inputs(inputs);

	if (execution.model == ExecutionModelVertex)
	{
		bool has_position = false;
		for (auto &m : outputs)
			if (m.attributes.find("@builtin(position)") != string::npos)
				has_position = true;
		if (!has_position)
		{
			StageIOMember member;
			member.name = "gl_Position";
			member.lhs = "";
			member.wgsl_type = "vec4f";
			member.attributes = "@builtin(position) ";
			member.sort_key = 0x10000;
			outputs.push_back(std::move(member));
		}
	}

	if (execution.model == ExecutionModelFragment && uses_subpass_input)
	{
		bool has_position = false;
		for (auto &m : inputs)
			if (m.attributes.find("@builtin(position)") != string::npos)
				has_position = true;
		if (!has_position)
		{
			StageIOMember member;
			member.name = builtin_to_glsl(BuiltInFragCoord, StorageClassInput);
			member.lhs = member.name;
			member.type_id = 0;
			member.wgsl_type = "vec4f";
			member.attributes = "@builtin(position) ";
			member.sort_key = 0x10000 + uint32_t(BuiltInFragCoord);
			inputs.push_back(std::move(member));
		}
	}

	if (!inputs.empty())
	{
		statement("struct SPIRV_Cross_Input");
		begin_scope();
		for (auto &m : inputs)
			statement(m.attributes, m.name, " : ", m.wgsl_type, ",");
		end_scope();
		statement("");
	}

	if (!outputs.empty())
	{
		statement("struct SPIRV_Cross_Output");
		begin_scope();
		for (auto &m : outputs)
			statement(m.attributes, m.name, " : ", m.wgsl_type, ",");
		end_scope();
		statement("");
	}

	switch (execution.model)
	{
	case ExecutionModelVertex:
		statement("@vertex");
		break;
	case ExecutionModelFragment:
		statement("@fragment");
		break;
	case ExecutionModelGLCompute:
	{
		SpecializationConstant wg_x, wg_y, wg_z;
		get_work_group_size_specialization_constants(wg_x, wg_y, wg_z);
		// With LocalSizeId, the sizes which are not specialized are constants, which workgroup_size.x/y/z do not have.
		auto size = [&](const SpecializationConstant &wg, uint32_t index) -> string {
			if (wg.id)
				return to_name(wg.id);
			return convert_to_string(get_execution_mode_argument(ExecutionModeLocalSize, index));
		};
		string x = size(wg_x, 0);
		string y = size(wg_y, 1);
		string z = size(wg_z, 2);
		statement("@compute @workgroup_size(", x, ", ", y, ", ", z, ")");
		break;
	}
	default:
		break;
	}

	SmallVector<string> params, args;
	if (!inputs.empty())
		params.push_back("stage_input : SPIRV_Cross_Input");
	for (auto &m : workgroup_inputs)
	{
		string name = join(m.name, "_input");
		params.push_back(join(m.attributes, name, " : ", m.wgsl_type));
		string type = type_to_glsl(get<SPIRType>(m.type_id));
		args.push_back(type == m.wgsl_type ? name : join(type, "(", name, ")"));
	}
	string decl = join("fn ", get_entry_point_wrapper_name(), "(", merge(params), ")");
	if (!outputs.empty())
		decl += " -> SPIRV_Cross_Output";
	statement(decl);
	begin_scope();

	for (auto &m : inputs)
	{
		if (!m.packed.empty())
		{
			for (auto &c : m.packed)
			{
				string value = join("stage_input.", m.name);
				if (c.vecsize < 4)
					value += join(".", string(swizzle_components + c.component, c.vecsize));
				statement(c.lhs, " = ", value, ";");
			}
			continue;
		}

		string value = join("stage_input.", m.name);
		if (m.type_id != 0)
		{
			auto &type = get<SPIRType>(m.type_id);
			if (type_to_glsl(type) != m.wgsl_type)
				value = join(type_to_glsl(type), "(", value, ")");
		}
		statement(m.lhs, " = ", value, ";");
	}

	// Other functions still read the private variables.
	for (size_t i = 0; i < workgroup_inputs.size(); i++)
		statement(workgroup_inputs[i].lhs, " = ", args[i], ";");

	statement(get_inner_entry_point_name(), "(", merge(args), ");");

	if (!outputs.empty())
	{
		statement("var stage_output : SPIRV_Cross_Output;");
		for (auto &m : outputs)
		{
			if (!m.packed.empty())
			{
				if (m.packed.size() == 1 && m.packed[0].component == 0 && m.packed[0].vecsize == 4)
				{
					statement("stage_output.", m.name, " = ", m.packed[0].lhs, ";");
				}
				else
				{
					auto &scalar_type = get<SPIRType>(m.type_id);
					const char *zero = nullptr;
					switch (scalar_type.basetype)
					{
					case SPIRType::Float:
						zero = "0.0f";
						break;
					case SPIRType::Half:
						zero = "0.0h";
						break;
					case SPIRType::Int:
					case SPIRType::Short:
						zero = "0i";
						break;
					case SPIRType::UInt:
					case SPIRType::UShort:
						zero = "0u";
						break;
					default:
						SPIRV_CROSS_THROW(join("Packed stage I/O type ", base_type_name(scalar_type),
						                       " is not supported in WGSL."));
					}
					string args[4] = { zero, zero, zero, zero };
					for (auto &c : m.packed)
					{
						if (c.vecsize == 1)
						{
							args[c.component] = c.lhs;
						}
						else
						{
							for (uint32_t k = 0; k < c.vecsize; k++)
								args[c.component + k] = join(c.lhs, ".", swizzle_components[k]);
						}
					}
					statement("stage_output.", m.name, " = ", m.wgsl_type, "(", args[0], ", ", args[1], ", ", args[2],
					          ", ", args[3], ");");
				}
				continue;
			}

			if (m.lhs.empty())
				continue;
			auto &type = get<SPIRType>(m.type_id);
			string value = m.lhs;
			if (type_to_glsl(type) != m.wgsl_type)
				value = join(m.wgsl_type, "(", value, ")");
			statement("stage_output.", m.name, " = ", value, ";");
		}
		statement("return stage_output;");
	}

	end_scope();
}

// Expressions

string CompilerWGSL::splat(const SPIRType &type, const string &scalar_literal)
{
	if (type.vecsize == 1)
		return scalar_literal;
	return join(type_to_glsl(type), "(", scalar_literal, ")");
}

string CompilerWGSL::to_unsigned_expression(uint32_t id, uint32_t vecsize)
{
	auto &type = expression_type(id);
	auto target = type;
	target.basetype = SPIRType::UInt;
	target.vecsize = vecsize;
	target.columns = 1;

	string expr = to_unpacked_expression(id);
	if (type.basetype != SPIRType::UInt)
		expr = join(type_to_glsl(target), "(", expr, ")");
	else if (type.vecsize != vecsize)
		expr = join(type_to_glsl(target), "(", expr, ")");
	return expr;
}

// In WGSL, "a < b, c > d" in an argument list is parsed as a template list if a is an identifier.
static bool ends_with_identifier(const string &expr)
{
	size_t i = expr.size();
	while (i > 0 && (isalnum(static_cast<unsigned char>(expr[i - 1])) || expr[i - 1] == '_'))
		i--;
	return i < expr.size() && !isdigit(static_cast<unsigned char>(expr[i]));
}

static string component_expression(const string &enclosed, uint32_t vecsize, uint32_t start, uint32_t count)
{
	if (vecsize == 1)
		return enclosed;
	if (start == 0 && count == vecsize)
		return enclosed;
	return join(enclosed, ".", string(swizzle_components + start, count));
}

string CompilerWGSL::to_function_name(const TextureFunctionNameArguments &args)
{
	bool implicit_lod = implicit_lod_allowed();
	if (implicit_lod && !args.base.is_fetch && !args.base.is_gather && !args.lod && !args.has_grad)
		require_enable(uses_implicit_derivatives);
	if (args.base.is_fetch)
		return "textureLoad";
	if (args.base.is_gather)
		return args.has_dref ? "textureGatherCompare" : "textureGather";
	if (args.has_dref)
		return (args.lod || args.has_grad || !implicit_lod) ? "textureSampleCompareLevel" : "textureSampleCompare";
	if (args.has_grad || !resource_gradient_prefix.empty())
		return "textureSampleGrad";
	if (args.lod)
		return "textureSampleLevel";
	if (args.has_bias && implicit_lod)
		return "textureSampleBias";
	return implicit_lod ? "textureSample" : "textureSampleLevel";
}

string CompilerWGSL::to_function_args(const TextureFunctionArguments &args, bool *p_forward)
{
	if (args.dref && !args.base.is_gather && !args.base.is_fetch)
	{
		auto *lod_constant = args.lod ? maybe_get<SPIRConstant>(args.lod) : nullptr;
		bool zero_lod = lod_constant && !lod_constant->specialization && lod_constant->scalar_f32() == 0.0f;
		if (args.grad_x || (args.lod && !zero_lod))
		{
			warn(WGSL_WARNING_DEPTH_COMPARE_LOD,
			     join("Depth comparison with ", args.grad_x ? "explicit gradients" : "an explicit LOD", " ",
			          warning_location(), " samples LOD 0, since WGSL only supports depth comparisons at LOD 0."));
		}
	}

	if (args.bias && !implicit_lod_allowed())
	{
		warn(WGSL_WARNING_IGNORED_BIAS,
		     join("LOD bias ", warning_location(), " is ignored, since WGSL only supports bias in fragment shaders."));
	}

	auto &imgtype = *args.base.imgtype;
	uint32_t img = args.base.img;
	bool implicit_lod = implicit_lod_allowed();
	bool depth = is_depth_texture(img);

	// A depth image sampled without a comparison reads its float alias, if the caller provided one.
	uint32_t depth_alias_var = 0;
	if (depth && !args.dref && !args.base.is_fetch)
	{
		depth_alias_var = depth_alias_variable(img);
		if (depth_alias_var)
			depth = false;
	}

	uint32_t dims = 2;
	switch (imgtype.image.dim)
	{
	case Dim1D:
		dims = 1;
		break;
	case Dim3D:
	case DimCube:
		dims = 3;
		break;
	default:
		dims = 2;
		break;
	}

	bool forward = should_forward(args.coord);
	auto &coord_type = expression_type(args.coord);
	string coord_expr = to_enclosed_unpacked_expression(args.coord);

	SmallVector<string> arglist;

	if (args.base.is_fetch)
	{
		arglist.push_back(to_image_expression(img));
		string coords = component_expression(coord_expr, coord_type.vecsize, 0, dims);
		if (args.offset)
		{
			coords = join(coords, " + ", to_enclosed_expression(args.offset));
			forward = forward && should_forward(args.offset);
		}
		arglist.push_back(coords);
		if (imgtype.image.arrayed)
			arglist.push_back(component_expression(coord_expr, coord_type.vecsize, dims, 1));
		if (imgtype.image.ms)
		{
			arglist.push_back(to_expression(args.sample));
			forward = forward && should_forward(args.sample);
		}
		else if (imgtype.image.sampled != 2)
		{
			if (args.lod)
			{
				arglist.push_back(to_expression(args.lod));
				forward = forward && should_forward(args.lod);
			}
			else
				arglist.push_back("0");
		}
		*p_forward = forward;
		return merge(arglist);
	}

	if (args.base.is_gather && !args.dref && !depth)
	{
		if (args.component)
			arglist.push_back(to_expression(args.component));
		else
			arglist.push_back("0");
	}

	arglist.push_back(depth_alias_var ? use_depth_alias(depth_alias_var, {}) : to_image_expression(img));
	arglist.push_back(to_sampler_expression(img));

	// Coordinates.
	if (get<SPIRType>(imgtype.image.type).basetype != SPIRType::Float &&
	    get<SPIRType>(imgtype.image.type).basetype != SPIRType::Half)
	{
		SPIRV_CROSS_THROW("WGSL does not support sampling integer textures, only texelFetch().");
	}

	if (imgtype.image.dim == Dim1D &&
	    (args.lod || args.bias || args.grad_x || args.offset || args.dref || args.base.is_gather || !implicit_lod))
	{
		SPIRV_CROSS_THROW("WGSL only supports textureSample() without LOD, bias, gradients or offsets on 1D textures.");
	}

	string q;
	if (args.base.is_proj)
		q = component_expression(coord_expr, coord_type.vecsize, args.coord_components - 1, 1);

	string coords = component_expression(coord_expr, coord_type.vecsize, 0, dims);
	if (!q.empty())
		coords = join(coords, " / ", q);
	arglist.push_back(coords);

	if (imgtype.image.arrayed)
		arglist.push_back(join("i32(round(", component_expression(coord_expr, coord_type.vecsize, dims, 1), "))"));

	if (args.dref)
	{
		string dref = to_enclosed_unpacked_expression(args.dref);
		if (!q.empty())
			dref = join(dref, " / ", q);
		arglist.push_back(dref);
		forward = forward && should_forward(args.dref);
	}
	else if (args.base.is_gather)
	{
		// Nothing more.
	}
	else if (!resource_gradient_prefix.empty())
	{
		arglist.push_back(resource_gradient_prefix + "x");
		arglist.push_back(resource_gradient_prefix + "y");
	}
	else if (args.grad_x && args.grad_y)
	{
		arglist.push_back(to_unpacked_expression(args.grad_x));
		arglist.push_back(to_unpacked_expression(args.grad_y));
		forward = forward && should_forward(args.grad_x) && should_forward(args.grad_y);
	}
	else if (args.lod)
	{
		if (depth)
			arglist.push_back(join("i32(", to_unpacked_expression(args.lod), ")"));
		else
			arglist.push_back(to_unpacked_expression(args.lod));
		forward = forward && should_forward(args.lod);
	}
	else if (args.bias && implicit_lod)
	{
		arglist.push_back(to_unpacked_expression(args.bias));
		forward = forward && should_forward(args.bias);
	}
	else if (!implicit_lod)
	{
		arglist.push_back(depth ? "0" : "0.0f");
	}

	if (args.offset && imgtype.image.dim != DimCube)
	{
		if (args.has_array_offsets)
			SPIRV_CROSS_THROW("textureGatherOffsets is not supported in WGSL.");
		arglist.push_back(to_expression(args.offset));
	}

	if (args.min_lod)
		SPIRV_CROSS_THROW("Min LOD is not supported in WGSL.");
	if (args.sparse_texel)
		SPIRV_CROSS_THROW("Sparse texture feedback is not supported in WGSL.");

	*p_forward = forward;
	return merge(arglist);
}

void CompilerWGSL::emit_image_query(const Instruction &instruction)
{
	auto ops = stream(instruction);
	auto opcode = static_cast<Op>(instruction.op);
	uint32_t result_type_id = ops[0];
	uint32_t id = ops[1];
	uint32_t img = ops[2];
	auto &result_type = get<SPIRType>(result_type_id);
	auto &type = expression_type(img);

	auto scalar_type = result_type;
	scalar_type.vecsize = 1;
	string scalar = type_to_glsl(scalar_type);

	string lod_expr;
	if (opcode == OpImageQuerySizeLod)
		lod_expr = to_unpacked_expression(ops[3]);

	auto build_query_expr = [&]() -> string
	{
		string img_expr = to_image_expression(img);
		auto *var = maybe_get_backing_variable(img);
		if (var && is_buffer_image(var->self))
		{
			if (opcode != OpImageQuerySize)
				SPIRV_CROSS_THROW("Unsupported image query.");
			return join(type_to_glsl(result_type), "(", img_expr, ".size",
			            result_type.vecsize == 3 ? ".xyz" : result_type.vecsize == 2 ? ".xy" : ".x", ")");
		}

		switch (opcode)
		{
		case OpImageQuerySizeLod:
		case OpImageQuerySize:
		{
			uint32_t dims = 2;
			switch (type.image.dim)
			{
			case Dim1D:
				dims = 1;
				break;
			case Dim3D:
				dims = 3;
				break;
			default:
				dims = 2;
				break;
			}

			string dim_expr;
			if (opcode == OpImageQuerySizeLod)
				dim_expr = join("textureDimensions(", img_expr, ", ", lod_expr, ")");
			else
				dim_expr = join("textureDimensions(", img_expr, ")");

			auto dim_type = result_type;
			dim_type.vecsize = dims;
			dim_expr = join(type_to_glsl(dim_type), "(", dim_expr, ")");

			if (type.image.arrayed)
				return join(type_to_glsl(result_type), "(", dim_expr, ", ", scalar, "(textureNumLayers(", img_expr,
				            ")))");
			return dim_expr;
		}

		case OpImageQueryLevels:
			return join(scalar, "(textureNumLevels(", img_expr, "))");

		case OpImageQuerySamples:
			return join(scalar, "(textureNumSamples(", img_expr, "))");

		default:
			SPIRV_CROSS_THROW("Unsupported image query.");
		}
	};

	SmallVector<uint32_t> dyn_ids;
	collect_dynamic_resource_accesses(img, dyn_ids);
	if (!dyn_ids.empty())
	{
		emit_with_dynamic_resource_switch(result_type_id, id, { img }, [&](const string &lhs)
		{
			statement(lhs, " = ", build_query_expr(), ";");
		});
		if (opcode == OpImageQuerySizeLod)
			inherit_expression_dependencies(id, ops[3]);
	}
	else
	{
		emit_op(result_type_id, id, build_query_expr(), true);
	}
}

void CompilerWGSL::emit_atomic_op(const Instruction &instruction)
{
	auto ops = stream(instruction);
	auto opcode = static_cast<Op>(instruction.op);

	if (opcode == OpAtomicStore)
	{
		uint32_t ptr = ops[0];
		uint32_t value = ops[3];
		auto atomic_type = get_pointee_type(expression_type(ptr));
		atomic_type.basetype = atomic_basetype(ptr);
		auto &value_type = expression_type(value);
		string value_expr = to_unpacked_expression(value);
		if (value_type.basetype != atomic_type.basetype)
			value_expr = bitcast_expression(atomic_type, value_type.basetype, value_expr);
		statement("atomicStore(&", to_expression(ptr), ", ", value_expr, ");");
		flush_all_atomic_capable_variables();
		register_write(ptr);
		return;
	}

	uint32_t result_type = ops[0];
	uint32_t id = ops[1];
	uint32_t ptr = ops[2];
	auto ptr_type = get_pointee_type(expression_type(ptr));
	if (ptr_type.basetype != SPIRType::Int && ptr_type.basetype != SPIRType::UInt)
		SPIRV_CROSS_THROW("WGSL only supports atomics on 32-bit integers.");
	ptr_type.basetype = atomic_basetype(ptr);
	string ptr_expr = join("&", to_expression(ptr));

	auto value_expr = [&](uint32_t value) -> string
	{
		auto &value_type = expression_type(value);
		string expr = to_unpacked_expression(value);
		if (value_type.basetype != ptr_type.basetype)
			expr = bitcast_expression(ptr_type, value_type.basetype, expr);
		return expr;
	};

	// The signedness of WGSL's atomicMin() / atomicMax() comes from the atomic's type, which is declared
	// with the signedness of the min / max operations on it. If both are used on the same atomic, emulate
	// the other one with a compare-exchange loop.
	bool is_signed_min_max = opcode == OpAtomicSMin || opcode == OpAtomicSMax;
	bool is_min_max = is_signed_min_max || opcode == OpAtomicUMin || opcode == OpAtomicUMax;
	if (is_min_max && is_signed_min_max != (ptr_type.basetype == SPIRType::Int))
	{
		warn(WGSL_WARNING_ATOMIC_MIN_MAX_EMULATION,
		     join(is_signed_min_max ? "Signed" : "Unsigned", " atomic min / max ", warning_location(),
		          " is emulated with a compare-exchange loop, since the same memory is also used with ",
		          is_signed_min_max ? "unsigned" : "signed", " atomic min / max."));

		auto op_type = ptr_type;
		op_type.basetype = is_signed_min_max ? SPIRType::Int : SPIRType::UInt;
		bool is_min = opcode == OpAtomicSMin || opcode == OpAtomicUMin;

		// The loop makes the expressions in it conditional, so flush control dependent expressions first.
		assert(current_emitting_block);
		flush_control_dependent_expressions(current_emitting_block->self);
		emit_uninitialized_temporary_expression(result_type, id);
		auto old_value = to_expression(id);
		auto exchange = join(old_value, "_exchange");
		auto new_value = join(is_min ? "min(" : "max(", bitcast_expression(op_type, ptr_type.basetype, old_value),
		                      ", ", bitcast_expression(op_type, ptr_type.basetype, value_expr(ops[5])), ")");
		statement(old_value, " = atomicLoad(", ptr_expr, ");");
		begin_while_loop("");
		statement("let ", exchange, " = atomicCompareExchangeWeak(", ptr_expr, ", ", old_value, ", ",
		          bitcast_expression(ptr_type, op_type.basetype, new_value), ");");
		statement("if (", exchange, ".exchanged)");
		begin_scope();
		statement("break;");
		end_scope();
		statement(old_value, " = ", exchange, ".old_value;");
		end_scope();
		flush_all_atomic_capable_variables();
		register_write(ptr);
		return;
	}

	string expr;
	switch (opcode)
	{
	case OpAtomicLoad:
		expr = join("atomicLoad(", ptr_expr, ")");
		break;
	case OpAtomicExchange:
		expr = join("atomicExchange(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	case OpAtomicCompareExchange:
	case OpAtomicCompareExchangeWeak:
		if (opcode == OpAtomicCompareExchange)
		{
			warn(WGSL_WARNING_WEAK_COMPARE_EXCHANGE,
			     join("Compare-exchange ", warning_location(),
			          " is emitted as atomicCompareExchangeWeak(), which may fail spuriously."));
		}
		expr = join("atomicCompareExchangeWeak(", ptr_expr, ", ", value_expr(ops[7]), ", ", value_expr(ops[6]),
		            ").old_value");
		break;
	case OpAtomicIIncrement:
		expr = join("atomicAdd(", ptr_expr, ", ", ptr_type.basetype == SPIRType::Int ? "1i" : "1u", ")");
		break;
	case OpAtomicIDecrement:
		expr = join("atomicSub(", ptr_expr, ", ", ptr_type.basetype == SPIRType::Int ? "1i" : "1u", ")");
		break;
	case OpAtomicIAdd:
		expr = join("atomicAdd(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	case OpAtomicISub:
		expr = join("atomicSub(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	case OpAtomicSMin:
	case OpAtomicUMin:
		expr = join("atomicMin(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	case OpAtomicSMax:
	case OpAtomicUMax:
		expr = join("atomicMax(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	case OpAtomicAnd:
		expr = join("atomicAnd(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	case OpAtomicOr:
		expr = join("atomicOr(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	case OpAtomicXor:
		expr = join("atomicXor(", ptr_expr, ", ", value_expr(ops[5]), ")");
		break;
	default:
		SPIRV_CROSS_THROW("Unsupported atomic operation.");
	}

	auto &out_type = get<SPIRType>(result_type);
	if (out_type.basetype != ptr_type.basetype)
		expr = bitcast_expression(out_type, ptr_type.basetype, expr);

	forced_temporaries.insert(id);
	emit_op(result_type, id, expr, false);
	flush_all_atomic_capable_variables();
	register_write(ptr);
}

void CompilerWGSL::emit_shift_op(uint32_t result_type, uint32_t id, uint32_t op0, uint32_t op1, const char *op,
                                 SPIRType::BaseType input_type)
{
	auto &out_type = get<SPIRType>(result_type);
	auto &type0 = expression_type(op0);

	string lhs = to_enclosed_unpacked_expression(op0);
	if (type0.basetype != input_type)
	{
		auto expected = type0;
		expected.basetype = input_type;
		lhs = bitcast_expression(expected, type0.basetype, lhs);
	}

	string rhs = to_unsigned_expression(op1, type0.vecsize);
	if (needs_enclose_expression(rhs))
		rhs = enclose_expression(rhs);

	string expr = join(lhs, " ", op, " ", rhs);
	if (out_type.basetype != input_type)
		expr = bitcast_expression(out_type, input_type, expr);

	emit_op(result_type, id, expr, should_forward(op0) && should_forward(op1));
	inherit_expression_dependencies(id, op0);
	inherit_expression_dependencies(id, op1);
}

void CompilerWGSL::emit_vector_compare(uint32_t result_type, uint32_t id, uint32_t op0, uint32_t op1, const char *op,
                                       SPIRType::BaseType input_type, bool unordered, bool sign_invariant)
{
	if (input_type == SPIRType::Unknown)
	{
		string lhs = to_enclosed_unpacked_expression(op0);
		string expr = join(lhs, " ", op, " ", to_enclosed_unpacked_expression(op1));
		if (unordered)
			expr = join("!(", expr, ")");
		else if (strcmp(op, "<") == 0 && ends_with_identifier(lhs))
			expr = join("(", expr, ")");
		emit_op(result_type, id, expr, should_forward(op0) && should_forward(op1));
		inherit_expression_dependencies(id, op0);
		inherit_expression_dependencies(id, op1);
	}
	else
	{
		emit_binary_op_cast(result_type, id, op0, op1, op, input_type, sign_invariant, false);
		if (strcmp(op, "<") == 0)
		{
			// "a < b, c > d" in an argument list is parsed as a template list in WGSL.
			auto *e = maybe_get<SPIRExpression>(id);
			auto cmp = e ? e->expression.find(" < ") : string::npos;
			if (e && cmp != string::npos && ends_with_identifier(e->expression.substr(0, cmp)) &&
			    !(e->expression.front() == '(' && e->expression.back() == ')'))
			{
				e->expression = join("(", e->expression, ")");
			}
		}
	}
}

// Builtin variables are declared as private variables with their SPIR-V types, and the entry point wrapper converts
// them from and to the WGSL builtin types, so loads and stores need none of the casts GLSL's builtins require.
void CompilerWGSL::cast_from_variable_load(uint32_t, string &, const SPIRType &)
{
}

void CompilerWGSL::cast_to_variable_store(uint32_t, string &, const SPIRType &)
{
}

void CompilerWGSL::emit_single_invocation_subgroup_op(const Instruction &i)
{
	const uint32_t *ops = stream(i);
	auto op = static_cast<Op>(i.op);
	uint32_t result_type = ops[0];
	uint32_t id = ops[1];

	auto emit_value = [&](uint32_t value)
	{
		emit_op(result_type, id, to_unpacked_expression(value), should_forward(value));
		inherit_expression_dependencies(id, value);
	};

	switch (op)
	{
	case OpGroupNonUniformElect:
		emit_op(result_type, id, "true", true);
		break;

	case OpGroupNonUniformAll:
	case OpGroupNonUniformAny:
	case OpGroupNonUniformBroadcast:
	case OpGroupNonUniformBroadcastFirst:
	case OpGroupNonUniformShuffle:
	case OpGroupNonUniformShuffleXor:
	case OpGroupNonUniformShuffleUp:
	case OpGroupNonUniformShuffleDown:
		emit_value(ops[3]);
		break;

	case OpGroupNonUniformBallot:
		emit_op(result_type, id, join("vec4u(select(0u, 1u, ", to_unpacked_expression(ops[3]), "), 0u, 0u, 0u)"),
		        should_forward(ops[3]));
		inherit_expression_dependencies(id, ops[3]);
		break;

	case OpGroupNonUniformBallotBitCount:
		if (static_cast<GroupOperation>(ops[3]) == GroupOperationExclusiveScan)
			emit_op(result_type, id, "0u", true);
		else
		{
			emit_op(result_type, id, join("(", to_enclosed_expression(ops[4]), ".x & 1u)"), should_forward(ops[4]));
			inherit_expression_dependencies(id, ops[4]);
		}
		break;

	case OpGroupNonUniformIAdd:
	case OpGroupNonUniformFAdd:
	case OpGroupNonUniformIMul:
	case OpGroupNonUniformFMul:
	case OpGroupNonUniformSMin:
	case OpGroupNonUniformUMin:
	case OpGroupNonUniformFMin:
	case OpGroupNonUniformSMax:
	case OpGroupNonUniformUMax:
	case OpGroupNonUniformFMax:
	case OpGroupNonUniformBitwiseAnd:
	case OpGroupNonUniformBitwiseOr:
	case OpGroupNonUniformBitwiseXor:
	case OpGroupNonUniformLogicalAnd:
	case OpGroupNonUniformLogicalOr:
	case OpGroupNonUniformLogicalXor:
		if (static_cast<GroupOperation>(ops[3]) != GroupOperationReduce &&
		    static_cast<GroupOperation>(ops[3]) != GroupOperationInclusiveScan)
			SPIRV_CROSS_THROW("Exclusive subgroup scans are not supported with emulated subgroups in WGSL.");
		emit_value(ops[4]);
		break;

	default:
		SPIRV_CROSS_THROW("Subgroup operation is not supported with emulated subgroups in WGSL.");
	}
}

void CompilerWGSL::emit_subgroup_op(const Instruction &i)
{
	const uint32_t *ops = stream(i);
	auto op = static_cast<Op>(i.op);
	uint32_t result_type = ops[0];
	uint32_t id = ops[1];

	if (evaluate_constant_u32(ops[2]) != ScopeSubgroup)
		SPIRV_CROSS_THROW("Only subgroup scope is supported in WGSL.");

	if (wgsl_options.emulate_subgroups)
	{
		emit_single_invocation_subgroup_op(i);
		return;
	}

	require_enable(requires_subgroups);

	auto emit_group_op = [&](const char *reduce, const char *inclusive, const char *exclusive)
	{
		auto operation = static_cast<GroupOperation>(ops[3]);
		const char *func = nullptr;
		switch (operation)
		{
		case GroupOperationReduce:
			func = reduce;
			break;
		case GroupOperationInclusiveScan:
			func = inclusive;
			break;
		case GroupOperationExclusiveScan:
			func = exclusive;
			break;
		default:
			break;
		}
		if (!func)
			SPIRV_CROSS_THROW("Unsupported subgroup group operation in WGSL.");
		emit_unary_func_op(result_type, id, ops[4], func);
	};

	auto int_type = to_signed_basetype(32);
	auto uint_type = to_unsigned_basetype(32);

	switch (op)
	{
	case OpGroupNonUniformElect:
		emit_op(result_type, id, "subgroupElect()", false);
		break;

	case OpGroupNonUniformAll:
		emit_unary_func_op(result_type, id, ops[3], "subgroupAll");
		break;

	case OpGroupNonUniformAny:
		emit_unary_func_op(result_type, id, ops[3], "subgroupAny");
		break;

	case OpGroupNonUniformBallot:
		emit_unary_func_op(result_type, id, ops[3], "subgroupBallot");
		break;

	case OpGroupNonUniformBroadcastFirst:
		emit_unary_func_op(result_type, id, ops[3], "subgroupBroadcastFirst");
		break;

	case OpGroupNonUniformBroadcast:
	{
		// subgroupBroadcast() requires a constant lane index.
		bool constant_lane = maybe_get<SPIRConstant>(ops[4]) != nullptr;
		string expr = join(constant_lane ? "subgroupBroadcast(" : "subgroupShuffle(", to_unpacked_expression(ops[3]),
		                   ", ", to_unsigned_expression(ops[4], 1), ")");
		emit_op(result_type, id, expr, false);
		break;
	}

	case OpGroupNonUniformShuffle:
	case OpGroupNonUniformShuffleXor:
	case OpGroupNonUniformShuffleUp:
	case OpGroupNonUniformShuffleDown:
	{
		const char *func = op == OpGroupNonUniformShuffle    ? "subgroupShuffle" :
		                   op == OpGroupNonUniformShuffleXor ? "subgroupShuffleXor" :
		                   op == OpGroupNonUniformShuffleUp  ? "subgroupShuffleUp" :
		                                                       "subgroupShuffleDown";
		emit_op(result_type, id,
		        join(func, "(", to_unpacked_expression(ops[3]), ", ", to_unsigned_expression(ops[4], 1), ")"), false);
		break;
	}

	case OpGroupNonUniformIAdd:
	case OpGroupNonUniformFAdd:
		emit_group_op("subgroupAdd", "subgroupInclusiveAdd", "subgroupExclusiveAdd");
		break;

	case OpGroupNonUniformIMul:
	case OpGroupNonUniformFMul:
		emit_group_op("subgroupMul", "subgroupInclusiveMul", "subgroupExclusiveMul");
		break;

	case OpGroupNonUniformSMin:
	case OpGroupNonUniformSMax:
	case OpGroupNonUniformUMin:
	case OpGroupNonUniformUMax:
	{
		if (static_cast<GroupOperation>(ops[3]) != GroupOperationReduce)
			SPIRV_CROSS_THROW("Only reductions are supported for subgroup min/max in WGSL.");
		bool is_min = op == OpGroupNonUniformSMin || op == OpGroupNonUniformUMin;
		bool is_signed = op == OpGroupNonUniformSMin || op == OpGroupNonUniformSMax;
		emit_unary_func_op_cast(result_type, id, ops[4], is_min ? "subgroupMin" : "subgroupMax",
		                        is_signed ? int_type : uint_type, is_signed ? int_type : uint_type);
		break;
	}

	case OpGroupNonUniformFMin:
	case OpGroupNonUniformFMax:
	case OpGroupNonUniformBitwiseAnd:
	case OpGroupNonUniformBitwiseOr:
	case OpGroupNonUniformBitwiseXor:
	{
		if (static_cast<GroupOperation>(ops[3]) != GroupOperationReduce)
			SPIRV_CROSS_THROW("Only reductions are supported for this subgroup operation in WGSL.");
		const char *func = op == OpGroupNonUniformFMin       ? "subgroupMin" :
		                   op == OpGroupNonUniformFMax       ? "subgroupMax" :
		                   op == OpGroupNonUniformBitwiseAnd ? "subgroupAnd" :
		                   op == OpGroupNonUniformBitwiseOr  ? "subgroupOr" :
		                                                       "subgroupXor";
		emit_unary_func_op(result_type, id, ops[4], func);
		break;
	}

	case OpGroupNonUniformLogicalAnd:
	case OpGroupNonUniformLogicalOr:
		if (static_cast<GroupOperation>(ops[3]) != GroupOperationReduce || get<SPIRType>(result_type).vecsize != 1)
			SPIRV_CROSS_THROW("Unsupported subgroup logical operation in WGSL.");
		emit_unary_func_op(result_type, id, ops[4], op == OpGroupNonUniformLogicalAnd ? "subgroupAll" : "subgroupAny");
		break;

	case OpGroupNonUniformQuadBroadcast:
		emit_op(result_type, id,
		        join("quadBroadcast(", to_unpacked_expression(ops[3]), ", ", to_unsigned_expression(ops[4], 1), ")"),
		        false);
		break;

	case OpGroupNonUniformQuadSwap:
	{
		uint32_t direction = evaluate_constant_u32(ops[4]);
		const char *func = direction == 0 ? "quadSwapX" : direction == 1 ? "quadSwapY" : "quadSwapDiagonal";
		emit_unary_func_op(result_type, id, ops[3], func);
		break;
	}

	default:
		SPIRV_CROSS_THROW("Subgroup operation is not supported in WGSL.");
	}

	register_control_dependent_expression(id);
}

void CompilerWGSL::emit_select_op(uint32_t result_type, uint32_t id, uint32_t cond, uint32_t true_value,
                                  uint32_t false_value)
{
	auto &type = get<SPIRType>(result_type);
	if (type.pointer)
		SPIRV_CROSS_THROW("Selecting pointers is not supported in WGSL.");

	if (type.columns > 1 || !type.array.empty() || type.basetype == SPIRType::Struct)
	{
		// select() only works on scalars and vectors. Unlike select(), an if statement makes the
		// expressions in it conditional, so flush any control dependent expressions (e.g. implicit
		// derivatives) to temporaries before it.
		assert(current_emitting_block);
		flush_control_dependent_expressions(current_emitting_block->self);
		emit_uninitialized_temporary_expression(result_type, id);
		statement("if (", to_expression(cond), ")");
		begin_scope();
		statement(to_expression(id), " = ", to_unpacked_expression(true_value), ";");
		end_scope();
		statement("else");
		begin_scope();
		statement(to_expression(id), " = ", to_unpacked_expression(false_value), ";");
		end_scope();
		return;
	}

	string expr = to_ternary_expression(type, cond, true_value, false_value);
	emit_op(result_type, id, expr, should_forward(cond) && should_forward(true_value) && should_forward(false_value));
	inherit_expression_dependencies(id, cond);
	inherit_expression_dependencies(id, true_value);
	inherit_expression_dependencies(id, false_value);
}

void CompilerWGSL::emit_isnan_isinf(uint32_t result_type, uint32_t id, uint32_t op0, bool is_nan)
{
	auto &type = expression_type(op0);
	string expr;
	if (type.basetype == SPIRType::Float)
	{
		auto utype = type;
		utype.basetype = SPIRType::UInt;
		string bits = join("(bitcast<", type_to_glsl(utype), ">(", to_unpacked_expression(op0), ") & ",
		                   splat(utype, "0x7fffffffu"), ")");
		expr = join(bits, is_nan ? " > " : " == ", splat(utype, "0x7f800000u"));
	}
	else
	{
		string e = to_enclosed_unpacked_expression(op0);
		if (is_nan)
			expr = join(e, " != ", e);
		else
			expr = join("(", e, " == ", e, ") & (", e, " - ", e, " != ", e, " - ", e, ")");
	}
	emit_op(result_type, id, expr, should_forward(op0));
	inherit_expression_dependencies(id, op0);
}

void CompilerWGSL::emit_bitfield_op(const Instruction &instruction)
{
	auto ops = stream(instruction);
	auto opcode = static_cast<Op>(instruction.op);
	uint32_t result_type = ops[0];
	uint32_t id = ops[1];
	auto &out_type = get<SPIRType>(result_type);

	string expr;
	bool forward = true;
	switch (opcode)
	{
	case OpBitFieldInsert:
		expr = join("insertBits(", to_unpacked_expression(ops[2]), ", ", to_unpacked_expression(ops[3]), ", ",
		            to_unsigned_expression(ops[4], 1), ", ", to_unsigned_expression(ops[5], 1), ")");
		forward = should_forward(ops[2]) && should_forward(ops[3]) && should_forward(ops[4]) && should_forward(ops[5]);
		for (uint32_t i = 2; i < 6; i++)
			inherit_expression_dependencies(id, ops[i]);
		break;

	case OpBitFieldSExtract:
	case OpBitFieldUExtract:
	{
		auto input_type = opcode == OpBitFieldSExtract ? to_signed_basetype(out_type.width) :
		                                                to_unsigned_basetype(out_type.width);
		auto &base_type = expression_type(ops[2]);
		string base = to_unpacked_expression(ops[2]);
		if (base_type.basetype != input_type)
		{
			auto expected = base_type;
			expected.basetype = input_type;
			base = bitcast_expression(expected, base_type.basetype, base);
		}
		expr = join("extractBits(", base, ", ", to_unsigned_expression(ops[3], 1), ", ",
		            to_unsigned_expression(ops[4], 1), ")");
		// Metal sign-extends an empty signed field to -1 on some GPUs, while SPIR-V and WGSL define it as 0.
		auto *count = maybe_get<SPIRConstant>(ops[4]);
		if (opcode == OpBitFieldSExtract && (!count || count->specialization || count->scalar() == 0))
		{
			auto value_type = base_type;
			value_type.basetype = input_type;
			expr = join("select(", expr, ", ", type_to_glsl(value_type), "(), (",
			            to_unsigned_expression(ops[4], 1), ") == 0u)");
		}
		if (out_type.basetype != input_type)
			expr = bitcast_expression(out_type, input_type, expr);
		forward = should_forward(ops[2]) && should_forward(ops[3]) && should_forward(ops[4]);
		for (uint32_t i = 2; i < 5; i++)
			inherit_expression_dependencies(id, ops[i]);
		break;
	}

	case OpBitCount:
	case OpBitReverse:
	{
		auto &in_type = expression_type(ops[2]);
		if (is_16bit_integer_type(in_type.self))
			SPIRV_CROSS_THROW("Counting or reversing the bits of 16-bit integers is not supported in WGSL.");
		expr = join(opcode == OpBitCount ? "countOneBits(" : "reverseBits(", to_unpacked_expression(ops[2]), ")");
		if (out_type.basetype != in_type.basetype)
			expr = bitcast_expression(out_type, in_type.basetype, expr);
		forward = should_forward(ops[2]);
		inherit_expression_dependencies(id, ops[2]);
		break;
	}

	default:
		break;
	}

	emit_op(result_type, id, expr, forward);
}

void CompilerWGSL::emit_extended_arithmetic_op(const Instruction &instruction)
{
	auto ops = stream(instruction);
	auto opcode = static_cast<Op>(instruction.op);
	uint32_t result_type = ops[0];
	uint32_t result_id = ops[1];
	uint32_t op0 = ops[2];
	uint32_t op1 = ops[3];

	auto &type = get<SPIRType>(result_type);
	if (type.basetype != SPIRType::Struct || type.member_types.size() != 2)
		SPIRV_CROSS_THROW("Extended arithmetic is not supported in WGSL.");

	auto &elem_type = get<SPIRType>(type.member_types[0]);
	auto &elem_type1 = get<SPIRType>(type.member_types[1]);
	if (elem_type.width != 32 || (elem_type.basetype != SPIRType::UInt && elem_type.basetype != SPIRType::Int) ||
	    elem_type.vecsize < 1 || elem_type.vecsize > 4 || elem_type.columns != 1 || !elem_type.array.empty() ||
	    elem_type1.basetype != elem_type.basetype || elem_type1.width != elem_type.width ||
	    elem_type1.vecsize != elem_type.vecsize)
		SPIRV_CROSS_THROW("Extended arithmetic is not supported in WGSL.");

	bool is_signed = opcode == OpSMulExtended;
	SPIRType op_type = elem_type;
	op_type.basetype = is_signed ? SPIRType::Int : SPIRType::UInt;

	auto &type0 = expression_type(op0);
	auto &type1 = expression_type(op1);
	string expr0 = bitcast_expression(op_type, type0.basetype, to_unpacked_expression(op0));
	string expr1 = bitcast_expression(op_type, type1.basetype, to_unpacked_expression(op1));

	emit_uninitialized_temporary_expression(result_type, result_id);
	string res = to_expression(result_id);
	string m0 = join(res, ".", to_member_name(type, 0));
	string m1 = join(res, ".", to_member_name(type, 1));
	string a = join(res, "_a");
	string b = join(res, "_b");

	// Bind operands to temporaries so each expression is evaluated once.
	statement("let ", a, " = ", expr0, ";");
	statement("let ", b, " = ", expr1, ";");

	switch (opcode)
	{
	case OpIAddCarry:
	{
		string low = join(res, "_low");
		statement("let ", low, " = ", a, " + ", b, ";");
		statement(m0, " = ", bitcast_expression(elem_type, SPIRType::UInt, low), ";");
		const char *zero = elem_type.basetype == SPIRType::Int ? "0i" : "0u";
		const char *one = elem_type.basetype == SPIRType::Int ? "1i" : "1u";
		statement(m1, " = select(", splat(elem_type, zero), ", ", splat(elem_type, one), ", ", low, " < ", a, ");");
		break;
	}

	case OpISubBorrow:
	{
		statement(m0, " = ", bitcast_expression(elem_type, SPIRType::UInt, join(a, " - ", b)), ";");
		const char *zero = elem_type.basetype == SPIRType::Int ? "0i" : "0u";
		const char *one = elem_type.basetype == SPIRType::Int ? "1i" : "1u";
		statement(m1, " = select(", splat(elem_type, zero), ", ", splat(elem_type, one), ", ", a, " < ", b, ");");
		break;
	}

	case OpUMulExtended:
	{
		require_enable(requires_umul_hi[elem_type.vecsize - 1]);
		const char *hi_fn = umul_hi_names[elem_type.vecsize - 1];
		statement(m0, " = ", bitcast_expression(elem_type, SPIRType::UInt, join(a, " * ", b)), ";");
		statement(m1, " = ", bitcast_expression(elem_type, SPIRType::UInt, join(hi_fn, "(", a, ", ", b, ")")), ";");
		break;
	}

	case OpSMulExtended:
	{
		require_enable(requires_umul_hi[elem_type.vecsize - 1]);
		const char *hi_fn = umul_hi_names[elem_type.vecsize - 1];
		SPIRType utype = elem_type;
		utype.basetype = SPIRType::UInt;
		string ua = bitcast_expression(utype, SPIRType::Int, a);
		string ub = bitcast_expression(utype, SPIRType::Int, b);
		string uhi = bitcast_expression(op_type, SPIRType::UInt, join(hi_fn, "(", ua, ", ", ub, ")"));
		string zero = splat(op_type, "0i");
		string hi = join(uhi, " - select(", zero, ", ", b, ", ", a, " < ", zero, ") - select(", zero, ", ", a, ", ", b,
		                 " < ", zero, ")");
		statement(m0, " = ", bitcast_expression(elem_type, SPIRType::Int, join(a, " * ", b)), ";");
		statement(m1, " = ", bitcast_expression(elem_type, SPIRType::Int, hi), ";");
		break;
	}

	default:
		break;
	}
}

string CompilerWGSL::constant_op_expression(const SPIRConstantOp &cop)
{
	switch (cop.opcode)
	{
	case OpShiftLeftLogical:
	case OpShiftRightLogical:
	case OpShiftRightArithmetic:
	{
		auto &out_type = get<SPIRType>(cop.basetype);
		auto &type0 = expression_type(cop.arguments[0]);
		SPIRType::BaseType input_type = cop.opcode == OpShiftRightLogical    ? SPIRType::UInt :
		                                cop.opcode == OpShiftRightArithmetic ? SPIRType::Int :
		                                                                       type0.basetype;
		string lhs = to_enclosed_expression(cop.arguments[0]);
		if (type0.basetype != input_type)
		{
			auto expected = type0;
			expected.basetype = input_type;
			lhs = bitcast_expression(expected, type0.basetype, lhs);
		}
		string rhs = to_unsigned_expression(cop.arguments[1], type0.vecsize);
		if (needs_enclose_expression(rhs))
			rhs = enclose_expression(rhs);
		string expr = join(lhs, cop.opcode == OpShiftLeftLogical ? " << " : " >> ", rhs);
		if (out_type.basetype != input_type)
			expr = bitcast_expression(out_type, input_type, expr);
		return expr;
	}

	default:
		return CompilerGLSL::constant_op_expression(cop);
	}
}

bool CompilerWGSL::emit_complex_bitcast(uint32_t, uint32_t, uint32_t)
{
	// Let bitcast_glsl_op select the portable helper for component count changes.
	return false;
}

void CompilerWGSL::emit_instruction(const Instruction &instruction)
{
	auto ops = stream(instruction);
	auto opcode = static_cast<Op>(instruction.op);
	uint32_t length = instruction.length;

	uint32_t integer_width = get_integer_width_for_instruction(instruction);
	auto int_type = to_signed_basetype(integer_width);
	auto uint_type = to_unsigned_basetype(integer_width);

	switch (opcode)
	{
	case OpSNegate:
	{
		// WGSL has no unary minus for unsigned integers, so negate by subtracting from zero, which wraps.
		auto &input_type = expression_type(ops[2]);
		if (input_type.basetype != SPIRType::UInt && input_type.basetype != SPIRType::UShort)
		{
			CompilerGLSL::emit_instruction(instruction);
			break;
		}
		auto expr = join("(0u - ", to_enclosed_unpacked_expression(ops[2]), ")");
		auto &out_type = get<SPIRType>(ops[0]);
		if (out_type.basetype != input_type.basetype)
			expr = bitcast_expression(out_type, input_type.basetype, expr);
		emit_op(ops[0], ops[1], expr, should_forward(ops[2]));
		inherit_expression_dependencies(ops[1], ops[2]);
		break;
	}

	case OpCopyMemory:
	{
		if (is_override_sized_array(get_pointee_type(expression_type(ops[0]))))
			SPIRV_CROSS_THROW(override_sized_array_error);
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	case OpAccessChain:
	case OpInBoundsAccessChain:
	{
		uint32_t array_size = 0;
		if (instruction.length >= 4 && is_resource_array_variable(ops[2], array_size))
		{
			uint32_t result_type = ops[0];
			uint32_t result_id = ops[1];
			uint32_t var_id = ops[2];
			uint32_t idx_id = ops[3];

			auto *c = maybe_get<SPIRConstant>(idx_id);
			if (c && !c->specialization)
			{
				uint32_t ci = c->scalar();
				if (ci >= array_size)
					ci = array_size - 1;
				auto &e = set<SPIRExpression>(result_id, join(to_name(var_id), "_", ci), result_type, true);
				e.loaded_from = var_id;
				e.access_chain = true;
			}
			else
			{
				ResourceArrayAccess access;
				access.var_id = var_id;
				access.index_id = idx_id;
				access.index_expr = to_unpacked_expression(idx_id);
				access.array_size = array_size;
				resource_array_accesses[result_id] = std::move(access);

				auto &e = set<SPIRExpression>(result_id, join(to_name(var_id), "_0"), result_type, true);
				e.loaded_from = var_id;
				e.access_chain = true;
				inherit_expression_dependencies(result_id, idx_id);
			}
			break;
		}
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	case OpCopyObject:
	{
		auto itr = resource_array_accesses.find(ops[2]);
		if (itr != resource_array_accesses.end())
		{
			ResourceArrayAccess access = itr->second;
			resource_array_accesses[ops[1]] = access;
			auto &e = set<SPIRExpression>(ops[1], to_expression(ops[2]), ops[0], true);
			e.loaded_from = access.var_id;
			break;
		}
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	case OpLoad:
	{
		auto res_itr = resource_array_accesses.find(ops[2]);
		if (res_itr != resource_array_accesses.end())
		{
			ResourceArrayAccess access = res_itr->second;
			resource_array_accesses[ops[1]] = access;
			auto &e = set<SPIRExpression>(ops[1], to_expression(ops[2]), ops[0], true);
			e.loaded_from = access.var_id;
			break;
		}
		// The value would be declared without a type, so type_to_glsl() does not see it.
		if (is_override_sized_array(get<SPIRType>(ops[0])))
			SPIRV_CROSS_THROW(override_sized_array_error);
		bool workgroup_uniform = workgroup_uniform_loads.count(ops[1]) != 0;
		if (workgroup_uniform)
		{
			// This is a barrier too, see OpControlBarrier.
			assert(current_emitting_block);
			flush_control_dependent_expressions(current_emitting_block->self);
			flush_all_active_variables();
		}
		if (workgroup_uniform || is_atomic_pointer(ops[2]))
		{
			uint32_t result_type = ops[0];
			uint32_t id = ops[1];
			forced_temporaries.insert(id);
			auto expr = join(workgroup_uniform ? "workgroupUniformLoad(&" : "atomicLoad(&", to_expression(ops[2]), ")");
			auto basetype = atomic_basetype(ops[2]);
			auto &out_type = get<SPIRType>(result_type);
			if (out_type.basetype != basetype)
				expr = bitcast_expression(out_type, basetype, expr);
			emit_op(result_type, id, expr, false);
			break;
		}
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	case OpStore:
	{
		if (is_atomic_pointer(ops[0]))
		{
			auto atomic_type = expression_type(ops[1]);
			auto value_basetype = atomic_type.basetype;
			atomic_type.basetype = atomic_basetype(ops[0]);
			auto value_expr = to_unpacked_expression(ops[1]);
			if (value_basetype != atomic_type.basetype)
				value_expr = bitcast_expression(atomic_type, value_basetype, value_expr);
			statement("atomicStore(&", to_expression(ops[0]), ", ", value_expr, ");");
			register_write(ops[0]);
			break;
		}
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	case OpIEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "==", int_type, false, true);
		break;
	case OpINotEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "!=", int_type, false, true);
		break;
	case OpSLessThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<", int_type, false);
		break;
	case OpSLessThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<=", int_type, false);
		break;
	case OpSGreaterThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">", int_type, false);
		break;
	case OpSGreaterThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">=", int_type, false);
		break;
	case OpULessThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<", uint_type, false);
		break;
	case OpULessThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<=", uint_type, false);
		break;
	case OpUGreaterThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">", uint_type, false);
		break;
	case OpUGreaterThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">=", uint_type, false);
		break;

	case OpLogicalEqual:
	case OpFOrdEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "==", SPIRType::Unknown, false);
		break;
	case OpLogicalNotEqual:
	case OpFOrdNotEqual:
	case OpFUnordNotEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "!=", SPIRType::Unknown, false);
		break;
	case OpFOrdLessThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<", SPIRType::Unknown, false);
		break;
	case OpFOrdLessThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<=", SPIRType::Unknown, false);
		break;
	case OpFOrdGreaterThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">", SPIRType::Unknown, false);
		break;
	case OpFOrdGreaterThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">=", SPIRType::Unknown, false);
		break;
	case OpFUnordEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "!=", SPIRType::Unknown, true);
		break;
	case OpFUnordLessThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">=", SPIRType::Unknown, true);
		break;
	case OpFUnordLessThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], ">", SPIRType::Unknown, true);
		break;
	case OpFUnordGreaterThan:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<=", SPIRType::Unknown, true);
		break;
	case OpFUnordGreaterThanEqual:
		emit_vector_compare(ops[0], ops[1], ops[2], ops[3], "<", SPIRType::Unknown, true);
		break;

	case OpLogicalNot:
		emit_unary_op(ops[0], ops[1], ops[2], "!");
		break;

	case OpLogicalAnd:
		if (get<SPIRType>(ops[0]).vecsize > 1)
			emit_binary_op(ops[0], ops[1], ops[2], ops[3], "&");
		else
		{
			// SPIR-V does not short circuit, but && does, which would make control dependent
			// expressions (e.g. subgroup operations) in the right operand conditional.
			flush_control_dependent_expressions(current_emitting_block->self);
			emit_binary_op(ops[0], ops[1], ops[2], ops[3], "&&");
		}
		break;

	case OpLogicalOr:
		if (get<SPIRType>(ops[0]).vecsize > 1)
			emit_binary_op(ops[0], ops[1], ops[2], ops[3], "|");
		else
		{
			flush_control_dependent_expressions(current_emitting_block->self);
			emit_binary_op(ops[0], ops[1], ops[2], ops[3], "||");
		}
		break;

	case OpShiftLeftLogical:
		emit_shift_op(ops[0], ops[1], ops[2], ops[3], "<<", expression_type(ops[2]).basetype);
		break;
	case OpShiftRightLogical:
		emit_shift_op(ops[0], ops[1], ops[2], ops[3], ">>", uint_type);
		break;
	case OpShiftRightArithmetic:
		emit_shift_op(ops[0], ops[1], ops[2], ops[3], ">>", int_type);
		break;

	case OpFMod:
	{
		uint32_t op0 = ops[2];
		uint32_t op1 = ops[3];
		auto a = to_enclosed_unpacked_expression(op0);
		auto b = to_enclosed_unpacked_expression(op1);
		emit_op(ops[0], ops[1], join(a, " - ", b, " * floor(", a, " / ", b, ")"),
		        should_forward(op0) && should_forward(op1));
		inherit_expression_dependencies(ops[1], op0);
		inherit_expression_dependencies(ops[1], op1);
		break;
	}

	case OpFRem:
		emit_binary_op(ops[0], ops[1], ops[2], ops[3], "%");
		break;

	case OpIsNan:
		emit_isnan_isinf(ops[0], ops[1], ops[2], true);
		break;
	case OpIsInf:
		emit_isnan_isinf(ops[0], ops[1], ops[2], false);
		break;

	case OpSelect:
		emit_select_op(ops[0], ops[1], ops[2], ops[3], ops[4]);
		break;

	case OpUConvert:
	case OpSConvert:
	{
		auto &out_type = get<SPIRType>(ops[0]);
		if (is_16bit_integer_type(ops[0]))
		{
			// Truncate to 16 bits (sign-extending for SConvert), but keep the value in a 32-bit integer.
			auto &in_type = expression_type(ops[2]);
			auto wide_type = out_type;
			wide_type.width = 32;
			string expr;
			if (opcode == OpUConvert)
			{
				wide_type.basetype = SPIRType::UInt;
				string value = to_enclosed_unpacked_expression(ops[2]);
				if (in_type.basetype != SPIRType::UInt)
					value = bitcast_expression(wide_type, in_type.basetype, value);
				expr = join(value, " & ", splat(wide_type, "0xffffu"));
			}
			else
			{
				wide_type.basetype = SPIRType::Int;
				string value = to_enclosed_unpacked_expression(ops[2]);
				if (in_type.basetype != SPIRType::Int)
					value = bitcast_expression(wide_type, in_type.basetype, value);
				auto shift_type = wide_type;
				shift_type.basetype = SPIRType::UInt;
				expr = join("(", value, " << ", splat(shift_type, "16u"), ") >> ", splat(shift_type, "16u"));
			}
			auto narrow = opcode == OpUConvert ? SPIRType::UShort : SPIRType::Short;
			expr = bitcast_expression(out_type, narrow, expr);
			emit_op(ops[0], ops[1], expr, should_forward(ops[2]));
			inherit_expression_dependencies(ops[1], ops[2]);
			break;
		}
		if (out_type.width == 32 && is_16bit_integer_type(expression_type(ops[2]).self))
		{
			// Interpret the source at its original width before widening the container.
			auto source = expression_type(ops[2]);
			auto narrow = source.basetype;
			source.basetype = opcode == OpUConvert ? SPIRType::UShort : SPIRType::Short;
			auto expr = bitcast_expression(source, narrow, to_unpacked_expression(ops[2]));
			expr = bitcast_expression(out_type, opcode == OpUConvert ? SPIRType::UInt : SPIRType::Int, expr);
			emit_op(ops[0], ops[1], expr, should_forward(ops[2]));
			inherit_expression_dependencies(ops[1], ops[2]);
			break;
		}
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	case OpUCountLeadingZerosINTEL:
	case OpUCountTrailingZerosINTEL:
	case OpAbsISubINTEL:
	case OpAbsUSubINTEL:
	case OpIAddSatINTEL:
	case OpUAddSatINTEL:
	case OpIAverageINTEL:
	case OpUAverageINTEL:
	case OpIAverageRoundedINTEL:
	case OpUAverageRoundedINTEL:
	case OpISubSatINTEL:
	case OpUSubSatINTEL:
	case OpIMul32x16INTEL:
	case OpUMul32x16INTEL:
		SPIRV_CROSS_THROW("SPV_INTEL_shader_integer_functions2 is not supported in WGSL.");

	case OpBeginInvocationInterlockEXT:
	case OpEndInvocationInterlockEXT:
		SPIRV_CROSS_THROW("Fragment shader interlock is not supported in WGSL.");

	case OpSDot:
	case OpUDot:
	case OpSUDot:
	case OpSDotAccSat:
	case OpUDotAccSat:
	case OpSUDotAccSat:
		SPIRV_CROSS_THROW("Integer dot products are not supported in WGSL.");

	case OpOuterProduct:
	{
		uint32_t result_type = ops[0];
		uint32_t id = ops[1];
		uint32_t a = ops[2];
		uint32_t b = ops[3];
		auto &type = get<SPIRType>(result_type);
		string expr = join(type_to_glsl(type), "(");
		for (uint32_t i = 0; i < type.columns; i++)
		{
			expr += join(to_enclosed_unpacked_expression(a), " * ", to_extract_component_expression(b, i));
			if (i + 1 < type.columns)
				expr += ", ";
		}
		expr += ")";
		emit_op(result_type, id, expr, should_forward(a) && should_forward(b));
		inherit_expression_dependencies(id, a);
		inherit_expression_dependencies(id, b);
		break;
	}

	case OpBitFieldInsert:
	case OpBitFieldSExtract:
	case OpBitFieldUExtract:
	case OpBitCount:
	case OpBitReverse:
		emit_bitfield_op(instruction);
		break;

	case OpDPdx:
	case OpDPdy:
	case OpFwidth:
	case OpDPdxFine:
	case OpDPdyFine:
	case OpFwidthFine:
	case OpDPdxCoarse:
	case OpDPdyCoarse:
	case OpFwidthCoarse:
	{
		const char *func = opcode == OpDPdx       ? "dpdx" :
		                   opcode == OpDPdy       ? "dpdy" :
		                   opcode == OpFwidth     ? "fwidth" :
		                   opcode == OpDPdxFine   ? "dpdxFine" :
		                   opcode == OpDPdyFine   ? "dpdyFine" :
		                   opcode == OpFwidthFine ? "fwidthFine" :
		                   opcode == OpDPdxCoarse ? "dpdxCoarse" :
		                   opcode == OpDPdyCoarse ? "dpdyCoarse" :
		                                            "fwidthCoarse";
		auto &type = get<SPIRType>(ops[0]);
		if (type.basetype == SPIRType::Half)
		{
			// WGSL derivatives take only f32.
			SPIRType f32_type = type;
			f32_type.basetype = SPIRType::Float;
			f32_type.width = 32;
			bool forward = should_forward(ops[2]);
			emit_op(ops[0], ops[1],
			        join(type_to_glsl(type), "(", func, "(", type_to_glsl(f32_type), "(", to_unpacked_expression(ops[2]), ")))"),
			        forward);
			inherit_expression_dependencies(ops[1], ops[2]);
		}
		else
			emit_unary_func_op(ops[0], ops[1], ops[2], func);
		register_control_dependent_expression(ops[1]);
		require_enable(uses_implicit_derivatives);
		break;
	}

	case OpQuantizeToF16:
		emit_unary_func_op(ops[0], ops[1], ops[2], "quantizeToF16");
		break;

	case OpArrayLength:
	{
		uint32_t result_type = ops[0];
		uint32_t id = ops[1];
		auto e =
		    access_chain_internal(ops[2], &ops[3], length - 3, ACCESS_CHAIN_INDEX_IS_LITERAL_BIT, nullptr, nullptr);
		string expr = join("arrayLength(&", e, ")");
		if (get<SPIRType>(result_type).basetype != SPIRType::UInt)
			expr = join(type_to_glsl(get<SPIRType>(result_type)), "(", expr, ")");
		set<SPIRExpression>(id, expr, result_type, true);
		break;
	}

	case OpControlBarrier:
	case OpMemoryBarrier:
	{
		uint32_t execution_scope = 0;
		uint32_t semantics;
		if (opcode == OpMemoryBarrier)
			semantics = evaluate_constant_u32(ops[1]);
		else
		{
			execution_scope = evaluate_constant_u32(ops[0]);
			semantics = evaluate_constant_u32(ops[2]);
		}

		semantics = mask_relevant_memory_semantics(semantics);

		if (opcode == OpMemoryBarrier)
		{
			// The following control barrier covers this memory barrier.
			const Instruction *next = get_next_instruction_in_block(instruction);
			if (next && next->op == OpControlBarrier)
				break;
		}

		if (semantics || opcode == OpControlBarrier)
		{
			assert(current_emitting_block);
			flush_control_dependent_expressions(current_emitting_block->self);
			flush_all_active_variables();
		}

		if (semantics & MemorySemanticsUniformMemoryMask)
			statement("storageBarrier();");
		if (semantics & MemorySemanticsImageMemoryMask)
			statement("textureBarrier();");
		if ((opcode == OpControlBarrier && execution_scope == ScopeWorkgroup) ||
		    (semantics & MemorySemanticsWorkgroupMemoryMask))
			statement("workgroupBarrier();");
		break;
	}

	case OpAtomicFAddEXT:
	case OpAtomicFMinEXT:
	case OpAtomicFMaxEXT:
		SPIRV_CROSS_THROW("Floating point atomics are not supported in WGSL.");

	case OpAtomicLoad:
	case OpAtomicStore:
	case OpAtomicExchange:
	case OpAtomicCompareExchange:
	case OpAtomicCompareExchangeWeak:
	case OpAtomicIIncrement:
	case OpAtomicIDecrement:
	case OpAtomicIAdd:
	case OpAtomicISub:
	case OpAtomicSMin:
	case OpAtomicUMin:
	case OpAtomicSMax:
	case OpAtomicUMax:
	case OpAtomicAnd:
	case OpAtomicOr:
	case OpAtomicXor:
		emit_atomic_op(instruction);
		break;

	case OpFunctionCall:
	{
		uint32_t result_type = ops[0];
		uint32_t id = ops[1];
		uint32_t func = ops[2];
		const uint32_t *arg = &ops[3];
		uint32_t arg_count = instruction.length - 3;

		SmallVector<uint32_t> call_res_ids;
		for (uint32_t i = 0; i < arg_count; i++)
			collect_dynamic_resource_accesses(arg[i], call_res_ids);

		if (call_res_ids.empty())
		{
			CompilerGLSL::emit_instruction(instruction);
			break;
		}

		auto &callee = get<SPIRFunction>(func);
		auto &return_type = get<SPIRType>(callee.return_type);
		bool pure = function_is_pure(callee);
		bool control_dependent = function_is_control_dependent(callee);

		for (uint32_t i = 0; i < arg_count; i++)
		{
			if (callee.arguments[i].write_count)
				register_call_out_argument(arg[i]);
			flush_variable_declaration(arg[i]);
		}
		if (!pure)
			register_impure_function_call();

		SmallVector<uint32_t> arg_ids;
		for (uint32_t i = 0; i < arg_count; i++)
			arg_ids.push_back(arg[i]);

		emit_with_dynamic_resource_switch(
		    return_type.basetype != SPIRType::Void ? result_type : 0,
		    return_type.basetype != SPIRType::Void ? id : 0, arg_ids, [&](const string &lhs)
		    {
			    SmallVector<string> arglist;
			    for (uint32_t i = 0; i < arg_count; i++)
			    {
				    if (skip_argument(arg[i]))
					    continue;
				    arglist.push_back(to_func_call_arg(callee.arguments[i], arg[i]));
			    }
			    string funexpr = join(to_name(func), "(", merge(arglist), ")");
			    if (!lhs.empty())
				    statement(lhs, " = ", funexpr, ";");
			    else
				    statement(funexpr, ";");
		    });

		if (return_type.basetype != SPIRType::Void)
		{
			for (uint32_t i = 0; i < arg_count; i++)
				inherit_expression_dependencies(id, arg[i]);
			if (control_dependent)
				register_control_dependent_expression(id);
		}
		break;
	}

	case OpImageSampleExplicitLod:
	case OpImageSampleProjExplicitLod:
	case OpImageSampleDrefExplicitLod:
	case OpImageSampleProjDrefExplicitLod:
	case OpImageSampleImplicitLod:
	case OpImageSampleProjImplicitLod:
	case OpImageSampleDrefImplicitLod:
	case OpImageSampleProjDrefImplicitLod:
	case OpImageFetch:
	case OpImageGather:
	case OpImageDrefGather:
	{
		uint32_t result_type = ops[0];
		uint32_t id = ops[1];
		uint32_t img = ops[2];

		SmallVector<uint32_t> dyn_ids;
		collect_dynamic_resource_accesses(img, dyn_ids);
		if (dyn_ids.empty())
		{
			CompilerGLSL::emit_instruction(instruction);
			break;
		}

		// Derivatives must be evaluated before lanes diverge on the resource index.
		if ((opcode == OpImageSampleImplicitLod || opcode == OpImageSampleProjImplicitLod) &&
		    get_execution_model() == ExecutionModelFragment && (!is_depth_texture(img) || depth_alias_variable(img)) &&
		    std::any_of(dyn_ids.begin(), dyn_ids.end(), [&](uint32_t rid) {
			    return resource_array_accesses.at(rid).array_size > 1;
		    }))
		{
			auto &image = get<SPIRType>(expression_type(img).self).image;
			if (image.dim != Dim1D)
			{
				uint32_t dims = image.dim == Dim2D ? 2 : 3;
				auto size = expression_type(ops[3]).vecsize;
				string coord = to_enclosed_unpacked_expression(ops[3]);
				string uv = component_expression(coord, size, 0, dims);
				if (opcode == OpImageSampleProjImplicitLod)
					uv = join(uv, " / ", component_expression(coord, size, dims, 1));
				string scale;
				if (length >= 6 && (ops[4] & ImageOperandsBiasMask))
					scale = join(" * exp2(", to_unpacked_expression(ops[5]), ")");
				resource_gradient_prefix = join("_", id, "_grad_");
				statement("let ", resource_gradient_prefix, "x = dpdx(", uv, ")", scale, ";");
				statement("let ", resource_gradient_prefix, "y = dpdy(", uv, ")", scale, ";");
			}
		}

		SmallVector<uint32_t> inherited_expressions;
		emit_with_dynamic_resource_switch(result_type, id, { img }, [&](const string &lhs)
		{
			bool forward = false;
			SmallVector<uint32_t> case_inherited;
			string expr = to_texture_op(instruction, false, &forward, case_inherited);
			if (inherited_expressions.empty())
				inherited_expressions = std::move(case_inherited);
			statement(lhs, " = ", expr, ";");
		});
		resource_gradient_prefix.clear();

		for (auto &inherit : inherited_expressions)
			inherit_expression_dependencies(id, inherit);

		switch (opcode)
		{
		case OpImageSampleDrefImplicitLod:
		case OpImageSampleImplicitLod:
		case OpImageSampleProjImplicitLod:
		case OpImageSampleProjDrefImplicitLod:
			register_control_dependent_expression(id);
			break;
		default:
			break;
		}
		break;
	}

	case OpImage:
	{
		uint32_t result_type = ops[0];
		uint32_t id = ops[1];
		uint32_t src_id = ops[2];
		if (auto *combined = maybe_get<SPIRCombinedImageSampler>(src_id))
			src_id = combined->image;
		auto res_itr = resource_array_accesses.find(src_id);
		if (res_itr != resource_array_accesses.end())
		{
			ResourceArrayAccess access = res_itr->second;
			resource_array_accesses[id] = access;
			auto &e = set<SPIRExpression>(id, to_image_expression(ops[2]), result_type, true);
			e.loaded_from = access.var_id;
			break;
		}
		auto &e = emit_op(result_type, id, to_image_expression(ops[2]), true, true);
		auto *var = maybe_get_backing_variable(ops[2]);
		e.loaded_from = var ? var->self : ID(0);
		break;
	}

	case OpImageRead:
	{
		uint32_t result_type = ops[0];
		uint32_t id = ops[1];
		uint32_t img = ops[2];
		uint32_t coord = ops[3];
		auto &type = expression_type(img);
		auto &out_type = get<SPIRType>(result_type);
		uint32_t sample_id = 0;
		if (instruction.length >= 6)
		{
			uint32_t flags = ops[4];
			uint32_t opt_idx = 5;
			auto skip_opt = [&](uint32_t mask, uint32_t words)
			{
				if ((flags & mask) && opt_idx + words <= instruction.length)
					opt_idx += words;
			};
			skip_opt(ImageOperandsBiasMask, 1);
			skip_opt(ImageOperandsLodMask, 1);
			skip_opt(ImageOperandsGradMask, 2);
			skip_opt(ImageOperandsConstOffsetMask, 1);
			skip_opt(ImageOperandsOffsetMask, 1);
			skip_opt(ImageOperandsConstOffsetsMask, 1);
			if ((flags & ImageOperandsSampleMask) && opt_idx < instruction.length)
				sample_id = ops[opt_idx++];
		}

		if (type.image.dim == DimSubpassData)
			require_enable(uses_subpass_input);

		auto *image_var = maybe_get_backing_variable(img);
		if (image_var && is_buffer_image(image_var->self))
		{
			bool is_atomic = atomic_images.count(image_var->self) != 0;
			string expr = buffer_image_texel(img, coord, true);
			if (!is_atomic)
			{
				if (type.image.format == ImageFormatRg16f)
					expr = join("unpack2x16float(", expr, ")");
				else if (type.image.format != ImageFormatRg32ui)
					expr = join("bitcast<", type.image.format == ImageFormatRg32f ? "vec2f" : "vec2i", ">(", expr, ")");
				auto texel_type = out_type;
				texel_type.vecsize = 4;
				expr = component_expression(join(type_to_glsl(texel_type), "(", expr, ", 0, 1)"), 4, 0, out_type.vecsize);
			}
			else
				expr = join("atomicLoad(&", expr, ")");
			if (is_atomic && out_type.vecsize > 1)
			{
				expr = join(type_to_glsl(out_type), "(", expr);
				for (uint32_t i = 1; i < out_type.vecsize; i++)
					expr += i == 3 ? ", 1" : ", 0";
				expr += ")";
			}
			emit_op(result_type, id, expr, false);
			inherit_expression_dependencies(id, coord);
			break;
		}

		auto build_read_expr = [&]() -> string
		{
			string expr;
			if (type.image.dim == DimSubpassData)
			{
				string pos_expr =
				    join("vec2<i32>(floor(", builtin_to_glsl(BuiltInFragCoord, StorageClassInput), ".xy))");
				if (!expression_is_constant_null(coord))
					pos_expr = join(pos_expr, " + vec2<i32>(", to_unpacked_expression(coord), ")");
				string last_arg = type.image.ms ? (sample_id ? to_unpacked_expression(sample_id) : "0") : "0";
				expr = join("textureLoad(", to_image_expression(img), ", ", pos_expr, ", ", last_arg, ")");
			}
			else
			{
				auto &coord_type = expression_type(coord);
				uint32_t dims = type.image.dim == Dim1D ? 1 : (type.image.dim == Dim3D ? 3 : 2);
				string coord_expr = to_enclosed_unpacked_expression(coord);
				expr = join("textureLoad(", to_image_expression(img), ", ",
				            component_expression(coord_expr, coord_type.vecsize, 0, dims));
				if (type.image.arrayed)
					expr += join(", ", component_expression(coord_expr, coord_type.vecsize, dims, 1));
				if (!is_storage_image_type(type, img))
					expr += ", 0";
				expr += ")";
			}
			if (out_type.vecsize < 4)
				expr = join(expr, ".", string(swizzle_components, out_type.vecsize));
			return expr;
		};

		SmallVector<uint32_t> dyn_ids;
		collect_dynamic_resource_accesses(img, dyn_ids);
		if (!dyn_ids.empty())
		{
			emit_with_dynamic_resource_switch(result_type, id, { img }, [&](const string &lhs)
			{
				statement(lhs, " = ", build_read_expr(), ";");
			});
		}
		else
		{
			emit_op(result_type, id, build_read_expr(), false);
		}
		inherit_expression_dependencies(id, coord);
		if (sample_id)
			inherit_expression_dependencies(id, sample_id);
		break;
	}

	case OpImageWrite:
	{
		uint32_t img = ops[0];
		uint32_t coord = ops[1];
		uint32_t value = ops[2];
		auto &type = expression_type(img);
		auto &coord_type = expression_type(coord);
		auto &value_type = expression_type(value);
		auto *image_var = maybe_get_backing_variable(img);
		if (image_var && is_buffer_image(image_var->self))
		{
			bool is_atomic = atomic_images.count(image_var->self) != 0;
			string texel = buffer_image_texel(img, coord, false);
			string expr = component_expression(to_enclosed_unpacked_expression(value), value_type.vecsize, 0, is_atomic ? 1 : 2);
			if (is_atomic)
				statement("atomicStore(&", texel, ", ", expr, ");");
			else if (type.image.format == ImageFormatRg32ui)
				statement(texel, " = ", expr, ";");
			else
				statement(texel, " = ", type.image.format == ImageFormatRg16f ? "pack2x16float(" : "bitcast<vec2u>(", expr, ");");
			register_write(img);
			break;
		}

		uint32_t dims = type.image.dim == Dim1D ? 1 : (type.image.dim == Dim3D ? 3 : 2);
		string coord_expr = to_enclosed_unpacked_expression(coord);
		string coords = component_expression(coord_expr, coord_type.vecsize, 0, dims);
		string layer =
		    type.image.arrayed ? join(", ", component_expression(coord_expr, coord_type.vecsize, dims, 1)) : "";

		string value_expr = to_unpacked_expression(value);
		if (value_type.vecsize < 4)
		{
			auto vec4_type = value_type;
			vec4_type.vecsize = 4;
			string zero = value_type.basetype == SPIRType::Float ? "0.0f" : "0";
			string one = value_type.basetype == SPIRType::Float ? "1.0f" : "1";
			value_expr = join(type_to_glsl(vec4_type), "(", value_expr);
			for (uint32_t i = value_type.vecsize; i < 3; i++)
				value_expr += join(", ", zero);
			value_expr += join(", ", one, ")");
		}

		emit_with_dynamic_resource_switch(0, 0, { img }, [&](const string &)
		{
			statement("textureStore(", to_image_expression(img), ", ", coords, layer, ", ", value_expr, ");");
		});
		register_write(img);
		break;
	}

	case OpImageQuerySizeLod:
	case OpImageQuerySize:
	case OpImageQueryLevels:
	case OpImageQuerySamples:
		emit_image_query(instruction);
		break;

	case OpImageQueryLod:
		SPIRV_CROSS_THROW("textureQueryLod is not supported in WGSL.");

	case OpImageTexelPointer:
	{
		if (!is_buffer_image(ops[2]))
			SPIRV_CROSS_THROW("Image atomics are not supported in WGSL.");
		auto &e = set<SPIRExpression>(ops[1], buffer_image_texel(ops[2], ops[3], false), ops[0], true);
		e.loaded_from = ops[2];
		inherit_expression_dependencies(ops[1], ops[3]);
		break;
	}

	case OpUMulExtended:
	case OpSMulExtended:
	case OpIAddCarry:
	case OpISubBorrow:
		emit_extended_arithmetic_op(instruction);
		break;

	case OpExtInst:
	{
		auto &ext = get<SPIRExtension>(ops[2]).ext;
		if (ext == SPIRExtension::NonSemanticDebugPrintf)
			SPIRV_CROSS_THROW("Debug printf is not supported in WGSL.");
		if (ext == SPIRExtension::SPV_AMD_shader_ballot || ext == SPIRExtension::SPV_AMD_shader_trinary_minmax ||
		    ext == SPIRExtension::SPV_AMD_shader_explicit_vertex_parameter || ext == SPIRExtension::SPV_AMD_gcn_shader)
			SPIRV_CROSS_THROW("AMD extended instructions are not supported in WGSL.");
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	case OpSubgroupAllKHR:
	case OpSubgroupAnyKHR:
	case OpSubgroupAllEqualKHR:
	case OpSubgroupBallotKHR:
	case OpSubgroupFirstInvocationKHR:
	case OpSubgroupReadInvocationKHR:
		SPIRV_CROSS_THROW("KHR subgroup instructions are not supported in WGSL.");

	case OpEmitVertex:
	case OpEndPrimitive:
	case OpEmitStreamVertex:
	case OpEndStreamPrimitive:
		SPIRV_CROSS_THROW("Geometry shaders are not supported in WGSL.");

	case OpReadClockKHR:
		SPIRV_CROSS_THROW("Shader clocks are not supported in WGSL.");

	case OpIsHelperInvocationEXT:
		emit_op(ops[0], ops[1], "false", true);
		break;

	default:
		CompilerGLSL::emit_instruction(instruction);
		break;
	}

	if (lower_16bit_integers && leaves_16bit_range(opcode) && is_16bit_integer_type(ops[0]))
	{
		auto &e = get<SPIRExpression>(ops[1]);
		e.expression = join("extractBits(", e.expression, ", 0u, 16u)");
	}
}

void CompilerWGSL::emit_glsl_op(uint32_t result_type, uint32_t id, uint32_t eop, const uint32_t *args, uint32_t count)
{
	auto op = static_cast<GLSLstd450>(eop);
	auto int_type = to_signed_basetype(32);
	auto uint_type = to_unsigned_basetype(32);

	switch (op)
	{
	case GLSLstd450RoundEven:
		emit_unary_func_op(result_type, id, args[0], "round");
		break;

	case GLSLstd450InverseSqrt:
		emit_unary_func_op(result_type, id, args[0], "inverseSqrt");
		break;

	case GLSLstd450Atan2:
		emit_binary_func_op(result_type, id, args[0], args[1], "atan2");
		break;

	case GLSLstd450Normalize:
		// WGSL normalize() only accepts vectors.
		if (get<SPIRType>(result_type).vecsize == 1)
			emit_unary_func_op(result_type, id, args[0], "sign");
		else
			emit_unary_func_op(result_type, id, args[0], "normalize");
		break;

	case GLSLstd450FaceForward:
	case GLSLstd450Reflect:
	case GLSLstd450Refract:
	{
		const char *func =
		    op == GLSLstd450FaceForward ? "faceForward" : (op == GLSLstd450Reflect ? "reflect" : "refract");
		auto &type = get<SPIRType>(result_type);
		if (type.vecsize == 1)
		{
			// WGSL only accepts vectors, so compute the result in a 2-component vector.
			auto vec2_type = type;
			vec2_type.vecsize = 2;
			auto vec2_name = type_to_glsl(vec2_type);
			string zero = type.basetype == SPIRType::Half ? "0.0h" : "0.0f";
			auto widen = [&](uint32_t arg)
			{ return join(vec2_name, "(", to_unpacked_expression(arg), ", ", zero, ")"); };

			string expr = join(func, "(", widen(args[0]), ", ", widen(args[1]), ", ");
			if (op == GLSLstd450Reflect)
				expr = join(func, "(", widen(args[0]), ", ", widen(args[1]), ").x");
			else if (op == GLSLstd450Refract)
				expr += join(to_unpacked_expression(args[2]), ").x");
			else
				expr += join(widen(args[2]), ").x");

			bool forward = should_forward(args[0]) && should_forward(args[1]) &&
			               (op == GLSLstd450Reflect || should_forward(args[2]));
			emit_op(result_type, id, expr, forward);
			inherit_expression_dependencies(id, args[0]);
			inherit_expression_dependencies(id, args[1]);
			if (op != GLSLstd450Reflect)
				inherit_expression_dependencies(id, args[2]);
		}
		else if (op == GLSLstd450Reflect)
			emit_binary_func_op(result_type, id, args[0], args[1], func);
		else
			emit_trinary_func_op(result_type, id, args[0], args[1], args[2], func);
		break;
	}

	case GLSLstd450NMin:
		emit_binary_func_op(result_type, id, args[0], args[1], "min");
		break;
	case GLSLstd450NMax:
		emit_binary_func_op(result_type, id, args[0], args[1], "max");
		break;
	case GLSLstd450NClamp:
		emit_trinary_func_op(result_type, id, args[0], args[1], args[2], "clamp");
		break;

	case GLSLstd450PackSnorm4x8:
		emit_unary_func_op(result_type, id, args[0], "pack4x8snorm");
		break;
	case GLSLstd450PackUnorm4x8:
		emit_unary_func_op(result_type, id, args[0], "pack4x8unorm");
		break;
	case GLSLstd450PackSnorm2x16:
		emit_unary_func_op(result_type, id, args[0], "pack2x16snorm");
		break;
	case GLSLstd450PackUnorm2x16:
		emit_unary_func_op(result_type, id, args[0], "pack2x16unorm");
		break;
	case GLSLstd450PackHalf2x16:
		emit_unary_func_op(result_type, id, args[0], "pack2x16float");
		break;
	case GLSLstd450UnpackSnorm4x8:
		emit_unary_func_op(result_type, id, args[0], "unpack4x8snorm");
		break;
	case GLSLstd450UnpackUnorm4x8:
		emit_unary_func_op(result_type, id, args[0], "unpack4x8unorm");
		break;
	case GLSLstd450UnpackSnorm2x16:
		emit_unary_func_op(result_type, id, args[0], "unpack2x16snorm");
		break;
	case GLSLstd450UnpackUnorm2x16:
		emit_unary_func_op(result_type, id, args[0], "unpack2x16unorm");
		break;
	case GLSLstd450UnpackHalf2x16:
		emit_unary_func_op(result_type, id, args[0], "unpack2x16float");
		break;

	case GLSLstd450FindILsb:
	{
		auto basetype = expression_type(args[0]).basetype;
		emit_unary_func_op_cast(result_type, id, args[0], "firstTrailingBit", basetype, basetype);
		break;
	}
	case GLSLstd450FindSMsb:
		emit_unary_func_op_cast(result_type, id, args[0], "firstLeadingBit", int_type, int_type);
		break;
	case GLSLstd450FindUMsb:
		emit_unary_func_op_cast(result_type, id, args[0], "firstLeadingBit", uint_type, uint_type);
		break;

	case GLSLstd450Modf:
	case GLSLstd450Frexp:
	{
		bool is_modf = op == GLSLstd450Modf;
		auto tmp = join("_", id, is_modf ? "_modf" : "_frexp");
		statement("let ", tmp, " = ", is_modf ? "modf(" : "frexp(", to_unpacked_expression(args[0]), ");");
		statement(to_expression(args[1]), " = ", tmp, is_modf ? ".whole;" : ".exp;");
		register_write(args[1]);
		emit_op(result_type, id, join(tmp, ".fract"), false);
		break;
	}

	case GLSLstd450ModfStruct:
	case GLSLstd450FrexpStruct:
	{
		bool is_modf = op == GLSLstd450ModfStruct;
		auto tmp = join("_", id, is_modf ? "_modf" : "_frexp");
		statement("let ", tmp, " = ", is_modf ? "modf(" : "frexp(", to_unpacked_expression(args[0]), ");");
		emit_op(
		    result_type, id,
		    join(type_to_glsl(get<SPIRType>(result_type)), "(", tmp, ".fract, ", tmp, is_modf ? ".whole)" : ".exp)"),
		    false);
		break;
	}

	case GLSLstd450MatrixInverse:
	{
		auto &type = get<SPIRType>(result_type);
		if (type.basetype != SPIRType::Float || type.vecsize != type.columns)
			SPIRV_CROSS_THROW("Unsupported matrix inverse.");

		const char *func = nullptr;
		bool *flag = nullptr;
		switch (type.vecsize)
		{
		case 2:
			func = "spvInverse2x2";
			flag = &requires_inverse_2x2;
			break;
		case 3:
			func = "spvInverse3x3";
			flag = &requires_inverse_3x3;
			break;
		case 4:
			func = "spvInverse4x4";
			flag = &requires_inverse_4x4;
			break;
		default:
			SPIRV_CROSS_THROW("Unsupported matrix inverse.");
		}

		if (!*flag)
		{
			*flag = true;
			force_recompile();
		}
		emit_unary_func_op(result_type, id, args[0], func);
		break;
	}

	case GLSLstd450PackDouble2x32:
	case GLSLstd450UnpackDouble2x32:
		SPIRV_CROSS_THROW("64-bit types are not supported in WGSL.");

	case GLSLstd450InterpolateAtCentroid:
	case GLSLstd450InterpolateAtSample:
	case GLSLstd450InterpolateAtOffset:
		SPIRV_CROSS_THROW("Interpolation functions are not supported in WGSL.");

	default:
		CompilerGLSL::emit_glsl_op(result_type, id, eop, args, count);
		break;
	}
}
