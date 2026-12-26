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

#ifndef SPIRV_WGSL_HPP
#define SPIRV_WGSL_HPP

#include "spirv_glsl.hpp"
#include <functional>
#include <map>
#include <unordered_set>

namespace SPIRV_CROSS_NAMESPACE
{
using namespace SPIRV_CROSS_SPV_HEADER_NAMESPACE;

// Emits WGSL (WebGPU Shading Language) from SPIR-V.
//
// Stage inputs and outputs are declared as module scope private variables, and a wrapper
// entry point copies them from and to the WGSL entry point parameters and return value,
// similar to how the HLSL backend works.
//
// WGSL has no combined image samplers. Combined image samplers are split into a texture which keeps
// the original binding, and a sampler named <texture>_sampler, which is assigned
// binding + combined_sampler_binding_offset in the same group. Alternatively, resolve_binding_conflicts
// assigns bindings the same way as tint's SPIR-V reader.
//
// WGSL has no push constants. Push constant blocks are emitted as uniform buffers using
// push_constant_group and push_constant_binding.

// Warnings for constructs which compile, but whose translation is not exact.
// Retrieve them with CompilerWGSL::get_warnings() after compile().
enum WGSLWarning
{
	// Infinity or NaN constants are computed at runtime with spvNonFinite(), since WGSL rejects
	// non-finite values in constant expressions.
	WGSL_WARNING_NON_FINITE_CONSTANT = 0,

	// Depth comparison with an explicit non-zero LOD or gradients. WGSL only supports comparisons at LOD 0.
	WGSL_WARNING_DEPTH_COMPARE_LOD,

	// LOD bias outside of fragment shaders is ignored.
	WGSL_WARNING_IGNORED_BIAS,

	// Strong compare-exchange atomics are emitted as atomicCompareExchangeWeak(), which may fail spuriously.
	WGSL_WARNING_WEAK_COMPARE_EXCHANGE,

	// Builtin outputs which do not exist in WGSL (e.g. gl_PointSize) are written but ignored.
	WGSL_WARNING_IGNORED_BUILTIN,

	// Atomic min / max used with both signednesses on the same memory. WGSL's atomicMin() / atomicMax()
	// take their signedness from the atomic's type, so the other signedness is emulated with a
	// compare-exchange loop.
	WGSL_WARNING_ATOMIC_MIN_MAX_EMULATION,

	WGSL_WARNING_COUNT
};

class CompilerWGSL : public CompilerGLSL
{
public:
	struct Warning
	{
		WGSLWarning kind;
		std::string message;
	};

	struct Options
	{
		// Binding offset applied to the sampler part of combined image samplers.
		uint32_t combined_sampler_binding_offset = 16;

		// If enabled, assign bindings the same way as tint's SPIR-V reader (the SPIRV-Tools
		// split-combined-image-sampler and resolve-binding-conflicts passes): the sampler part of a combined
		// image sampler shares the binding of its texture, and then, within each group, the resources used by
		// the entry point are sorted by binding (samplers after textures) and any binding which is not greater
		// than the previous one is moved to the previous binding + 1. combined_sampler_binding_offset is ignored.
		// In library modules there is no entry point, so every resource is considered used.
		bool resolve_binding_conflicts = false;

		// Group and binding used for push constant blocks.
		uint32_t push_constant_group = 0;
		uint32_t push_constant_binding = 0;

		// SPIR-V allows implicit derivatives (textureSample(), dpdx(), etc.) in non-uniform control flow,
		// but WGSL rejects them by default. If enabled, shaders using implicit derivatives
		// emit "diagnostic(off, derivative_uniformity);".
		bool allow_non_uniform_derivatives = true;

		// If enabled, omit declarations for resources (and expanded resource array elements)
		// that are not statically reachable from the entry point.
		bool omit_unused_resources = false;

		// If enabled, subgroup operations are lowered as if every subgroup had a single invocation, which is
		// always a valid subgroup size. The "subgroups" feature, and the uniform control flow WGSL requires
		// for subgroup operations, are then not needed.
		bool emulate_subgroups = false;

		// If enabled, storage images that are only read are emitted as sampled textures and read with
		// textureLoad() at level 0. That needs neither a storage format nor a storage texture slot.
		bool read_only_storage_images_as_sampled = false;

		// Format of floating-point storage images declared without one, which SPIR-V allows and WGSL does not.
		ImageFormat default_float_storage_image_format = ImageFormatUnknown;

		// WGSL has no atomic operations on images, and only few formats support read_write access. If enabled,
		// images that need either are emitted as storage buffers instead, see is_buffer_image().
		bool unsupported_images_as_buffers = false;

		// Inter-stage varying locations (vertex outputs and fragment inputs) to pack into a 4-component
		// vector even when this stage alone would not need it, so that both stages agree on the type.
		std::unordered_set<uint32_t> packed_locations;
	};

	explicit CompilerWGSL(std::vector<uint32_t> spirv_)
	    : CompilerGLSL(std::move(spirv_))
	{
	}

	CompilerWGSL(const uint32_t *ir_, size_t size)
	    : CompilerGLSL(ir_, size)
	{
	}

	explicit CompilerWGSL(const ParsedIR &ir_)
	    : CompilerGLSL(ir_)
	{
	}

	explicit CompilerWGSL(ParsedIR &&ir_)
	    : CompilerGLSL(std::move(ir_))
	{
	}

	const Options &get_wgsl_options() const
	{
		return wgsl_options;
	}

	void set_wgsl_options(const Options &opts)
	{
		wgsl_options = opts;
	}

	void set_sampler_part_binding(VariableID id, uint32_t binding);

	// A depth image that is also sampled without a comparison cannot share a filtering sampler in WebGPU.
	// When a binding is set here, non-comparison samples of the image read a texture_*<f32> alias declared
	// at this binding instead; the caller binds a float copy of the depth texture there.
	void set_depth_alias_binding(VariableID id, uint32_t binding);
	bool is_depth_alias_used(VariableID id) const;

	// The alias is only read when (value & mask) != 0 for a 32-bit integer the caller knows: a specialization
	// constant, or a push constant. Without such a condition (Always) it may be read by any invocation.
	struct DepthAliasCondition
	{
		enum Source
		{
			Always,
			SpecConstant,
			PushConstant
		};
		Source source = Always;
		uint32_t index = 0; // The constant ID, or the byte offset in the push constant block.
		uint32_t mask = 0;
	};
	DepthAliasCondition get_depth_alias_condition(VariableID id) const;

	// Whether the image is emitted as a storage buffer, because of Options::unsupported_images_as_buffers.
	// The caller binds a buffer of 32-bit words which holds the texels, and copies it from and to the image:
	// - words 0 to 3 are the width, the height, the depth or the number of layers (or 1), and the distance
	//   between rows in texels;
	// - the texels start at buffer_image_texel_offset, tightly packed except for the distance between rows;
	// - the other words are reserved, and must be zero.
	bool is_buffer_image(VariableID id) const;
	static constexpr uint32_t buffer_image_texel_offset = 512; // In bytes.

	bool is_resource_active(VariableID id) const;
	bool is_resource_array_element_active(VariableID id, uint32_t element) const;

	// Query per-texture access, including accesses through function parameters.
	bool is_texture_sampled(VariableID id) const;
	bool is_texture_loaded(VariableID id) const;

	// Returns the inter-stage varying locations (vertex outputs or fragment inputs) that need vec4
	// packing because more than one variable uses them or a variable has a non-zero Component decoration.
	std::unordered_set<uint32_t> get_packed_locations() const;

	std::string compile() override;

	// Warnings produced by the last call to compile(). Disabled warnings are not reported.
	const SmallVector<Warning> &get_warnings() const
	{
		return warnings;
	}

	void set_warning_enabled(WGSLWarning kind, bool enabled);
	bool is_warning_enabled(WGSLWarning kind) const;

	// Short names, e.g. "non-finite-constant", used for diagnostics and command line options.
	static const char *get_warning_name(WGSLWarning kind);
	static bool get_warning_from_name(const std::string &name, WGSLWarning &kind);

protected:
	std::string type_to_glsl(const SPIRType &type, uint32_t id = 0) override;
	std::string type_to_array_glsl(const SPIRType &type, uint32_t variable_id) override;
	std::string image_type_glsl(const SPIRType &type, uint32_t id = 0, bool member = false) override;
	std::string variable_decl(const SPIRType &type, const std::string &name, uint32_t id = 0) override;
	std::string variable_decl(const SPIRVariable &variable) override;
	std::string to_name(uint32_t id, bool allow_alias = true) const override;
	std::string builtin_to_glsl(BuiltIn builtin, StorageClass storage) override;
	std::string bitcast_glsl_op(const SPIRType &result_type, const SPIRType &argument_type) override;
	std::string to_ternary_expression(const SPIRType &result_type, uint32_t select, uint32_t true_value,
	                                  uint32_t false_value) override;
	std::string to_function_name(const TextureFunctionNameArguments &args) override;
	std::string to_function_args(const TextureFunctionArguments &args, bool *p_forward) override;
	std::string to_func_call_arg(const SPIRFunction::Parameter &arg, uint32_t id) override;
	std::string to_initializer_expression(const SPIRVariable &var) override;
	std::string constant_op_expression(const SPIRConstantOp &cop) override;
	std::string to_qualifiers_glsl(uint32_t id) override;

	void emit_header() override;
	void emit_function_prototype(SPIRFunction &func, const Bitset &return_flags) override;
	void emit_instruction(const Instruction &instruction) override;
	void emit_glsl_op(uint32_t result_type, uint32_t result_id, uint32_t op, const uint32_t *args,
	                  uint32_t count) override;
	void emit_sampled_image_op(uint32_t result_type, uint32_t result_id, uint32_t image_id, uint32_t samp_id) override;
	void emit_buffer_block(const SPIRVariable &var) override;
	bool valid_uniform_layout(uint32_t type_id);
	std::string uniform_value(const std::string &raw, uint32_t type_id, uint32_t offset, bool transpose);
	void emit_uniform_block(const SPIRVariable &var, const std::string &attributes);
	void emit_uniform_copies(const SPIRFunction &func);
	std::unordered_set<uint32_t> scalar_uniform_layouts; // Root structs reconstructed from scalar-layout host words.
	std::unordered_map<uint32_t, std::string> uniform_loads; // Functions that read a uniform with a raw host layout.
	std::unordered_set<uint32_t> uniform_copy_hooks; // Function IDs whose fixup hook is already installed.
	void emit_push_constant_block(const SPIRVariable &var) override;
	void emit_uniform(const SPIRVariable &var) override;
	void replace_illegal_names() override;
	void emit_block_hints(const SPIRBlock &block) override;
	bool emit_complex_bitcast(uint32_t result_type, uint32_t id, uint32_t op0) override;
	bool member_is_non_native_row_major_matrix(const SPIRType &type, uint32_t index,
	                                           bool is_layout_disabled = false) override;
	std::string unpack_expression_type(std::string expr_str, const SPIRType &type, uint32_t physical_type_id,
	                                   bool packed, bool row_major) override;
	std::string convert_row_major_matrix(std::string exp_str, const SPIRType &exp_type, uint32_t physical_type_id,
	                                     bool is_packed, bool relaxed) override;
	void emit_store_statement(uint32_t lhs_expression, uint32_t rhs_expression) override;
	void flush_variable_declaration(uint32_t id) override;
	std::string declare_temporary(uint32_t result_type, uint32_t result_id) override;
	std::string convert_half_to_string(const SPIRConstant &value, uint32_t col, uint32_t row) override;
	std::string convert_float_to_string(const SPIRConstant &value, uint32_t col, uint32_t row) override;
	std::string constant_expression_vector(const SPIRConstant &c, uint32_t vector) override;
	std::string non_finite_float_expression(uint32_t bits);
	void emit_subgroup_op(const Instruction &i) override;
	void emit_single_invocation_subgroup_op(const Instruction &i);
	void cast_from_variable_load(uint32_t source_id, std::string &expr, const SPIRType &expr_type) override;
	void cast_to_variable_store(uint32_t target_id, std::string &expr, const SPIRType &expr_type) override;
	bool skip_argument(uint32_t id) const override;
	using CompilerGLSL::variable_decl;

private:
	Options wgsl_options;

	SmallVector<Warning> warnings;
	uint32_t disabled_warnings = 0;
	void warn(WGSLWarning kind, const std::string &message);
	std::string warning_location();

	struct StageIOMember
	{
		struct Component
		{
			std::string lhs;
			uint32_t type_id = 0;
			uint32_t component = 0;
			uint32_t vecsize = 0;
		};

		std::string lhs; // Expression of the private variable (or a sub-element of it).
		std::string name; // Member name in the entry point I/O struct.
		uint32_t type_id = 0; // SPIR-V type of the private variable sub-element.
		std::string attributes; // @location, @builtin, @interpolate, etc.
		std::string wgsl_type; // Type of the I/O struct member.
		uint32_t sort_key = 0;
		uint32_t location = 0;
		uint32_t component = 0;
		bool is_builtin = false;
		bool has_blend_src = false;
		uint32_t blend_src = 0;
		std::string interp; // Interpolation attributes, used to validate packed locations.
		SmallVector<Component> packed; // Non-empty when this member packs a location into a vec4.
	};

	void emit_resources();
	void analyze_active_resources();
	void analyze_texture_usage();
	void resolve_binding_conflicts();
	std::string binding_attributes(uint32_t var_id, bool sampler_part = false, uint32_t binding_offset = 0);
	uint32_t get_resource_array_size(const SPIRType &type, uint32_t var_id) const;
	bool is_resource_array_variable(uint32_t var_id, uint32_t &array_size) const;
	void collect_dynamic_resource_accesses(uint32_t id, SmallVector<uint32_t> &out) const;
	void emit_with_dynamic_resource_switch(uint32_t result_type_id, uint32_t result_id,
	                                       const SmallVector<uint32_t> &resource_ids,
	                                       const std::function<void(const std::string &)> &emit_case);
	void emit_struct_wgsl(SPIRType &type);
	void prepare_buffer_layouts();
	void find_scalar_uniform_layouts();
	uint32_t build_padded_physical_type(uint32_t type_id, bool transpose);
	uint32_t struct_padded_size(uint32_t struct_type_id);
	void wgsl_layout(uint32_t type_id, bool transpose, uint32_t &align, uint32_t &size);
	std::string declared_type_to_wgsl(uint32_t type_id, bool transpose);
	void emit_constants_and_structs();
	void emit_entry_point_wrapper();
	void emit_helper_functions();
	void collect_stage_io(StorageClass storage, SmallVector<StageIOMember> &members);
	SmallVector<StageIOMember> take_workgroup_inputs(SmallVector<StageIOMember> &inputs) const;
	void collect_packed_location_slots(uint32_t type_id, uint32_t &location, uint32_t component,
	                                   std::unordered_map<uint32_t, uint32_t> &location_counts,
	                                   std::unordered_set<uint32_t> &packed) const;
	void add_stage_io_member(SmallVector<StageIOMember> &members, const std::string &lhs, const std::string &name,
	                         uint32_t type_id, uint32_t &location, uint32_t component, const Bitset &flags,
	                         StorageClass storage, bool flat_required);
	void add_stage_io_builtin(SmallVector<StageIOMember> &members, BuiltIn builtin, uint32_t type_id,
	                          StorageClass storage, bool invariant);
	std::string interpolation_attributes(const Bitset &flags, const SPIRType &type, StorageClass storage,
	                                     bool flat_required);
	std::string wgsl_builtin_name(BuiltIn builtin, StorageClass storage) const;
	std::string wgsl_builtin_type(BuiltIn builtin) const;

	std::string get_inner_entry_point_name() const;
	std::string scalar_type_name(const SPIRType &type) const;
	static std::string base_type_name(const SPIRType &type);
	std::string address_space(StorageClass storage) const;
	std::string ptr_type(const SPIRType &pointee, StorageClass storage, uint32_t id);
	std::string to_sampler_expression(uint32_t id);
	std::string to_image_expression(uint32_t id);
	std::string to_unsigned_expression(uint32_t id, uint32_t vecsize);
	std::string splat(const SPIRType &type, const std::string &scalar_literal);
	bool is_pointer_parameter(const SPIRFunction::Parameter &arg) const;
	bool is_depth_texture(uint32_t id);
	bool is_comparison_sampler(uint32_t id) const;
	bool is_atomic_pointer(uint32_t ptr_id);
	bool resolve_atomic_target(uint32_t ptr_id, uint32_t &type_id, uint32_t &member, uint32_t &var_id);
	bool member_is_atomic(uint32_t type_id, uint32_t index) const;
	bool variable_is_atomic(uint32_t var_id) const;
	SPIRType::BaseType atomic_basetype(uint32_t ptr_id);
	SPIRType::BaseType atomic_target_basetype(uint64_t key, SPIRType::BaseType basetype) const;
	void analyze_atomics();
	void analyze_unread_images();
	void analyze_read_write_images();
	uint32_t buffer_image_layout(uint32_t var_id) const;
	std::string buffer_image_texel(uint32_t image_id, uint32_t coord_id, bool read_only);
	void analyze_mutable_temporaries();
	void analyze_single_store_variables();
	void analyze_16bit_integers();
	static bool leaves_16bit_range(Op opcode);
	void analyze_workgroup_uniform_loads();
	std::string bitcast_16bit_function(const SPIRType &out_type, const SPIRType &in_type);
	bool is_16bit_integer_type(uint32_t type_id) const;
	void mark_atomic_pointer(uint32_t ptr_id, Op opcode);
	std::string wrap_atomic(const SPIRType &type, const std::string &base, uint64_t key);
	std::string image_format_to_wgsl(ImageFormat fmt) const;
	std::string image_access_to_wgsl(const SPIRType &type, uint32_t id);
	bool is_storage_image_type(const SPIRType &type, uint32_t id);

	void emit_image_query(const Instruction &instruction);
	void emit_atomic_op(const Instruction &instruction);
	void emit_shift_op(uint32_t result_type, uint32_t id, uint32_t op0, uint32_t op1, const char *op,
	                   SPIRType::BaseType input_type);
	void emit_vector_compare(uint32_t result_type, uint32_t id, uint32_t op0, uint32_t op1, const char *op,
	                         SPIRType::BaseType input_type, bool unordered, bool sign_invariant = false);
	void emit_isnan_isinf(uint32_t result_type, uint32_t id, uint32_t op0, bool is_nan);
	void emit_bitfield_op(const Instruction &instruction);
	void emit_extended_arithmetic_op(const Instruction &instruction);
	void emit_select_op(uint32_t result_type, uint32_t id, uint32_t cond, uint32_t true_value, uint32_t false_value);
	void require_enable(bool &flag);
	std::string get_entry_point_wrapper_name() const;
	bool is_library_export(uint32_t func_id) const;
	bool implicit_lod_allowed() const;

	// Pointer parameters which need to be dereferenced when used as expressions.
	std::unordered_set<uint32_t> pointer_parameters;

	// Struct members and variables accessed with atomic operations.
	std::unordered_set<uint64_t> atomic_members;
	std::unordered_set<uint32_t> atomic_variables;
	// Images accessed with atomic operations.
	std::unordered_set<uint32_t> atomic_images;
	// Images that are read and written in a format without read_write access.
	std::unordered_set<uint32_t> read_write_images;
	std::unordered_set<uint32_t> unread_images;

	// Results of loads from workgroup variables which decide whether a barrier is reached. They are emitted as
	// workgroupUniformLoad(), because WGSL considers a plain load to be different in every invocation.
	std::unordered_set<uint32_t> workgroup_uniform_loads;
	// Signedness of the atomic min / max operations on each struct member or variable, as a mask of
	// ATOMIC_MIN_MAX_SIGNED and ATOMIC_MIN_MAX_UNSIGNED.
	std::unordered_map<uint64_t, uint32_t> atomic_min_max_signedness;

	// Temporaries which are modified after their declaration, and must be declared with var instead of let.
	std::unordered_set<uint32_t> mutable_temporaries;

	// Function local variables which are stored exactly once and never escape, which can be declared with let.
	// Variables passed to functions are only immutable if the callee parameter is passed by value, which is
	// resolved at emission time, since parameter write counts are computed while emitting the callee.
	std::unordered_set<uint32_t> single_store_variables;
	std::unordered_map<uint32_t, SmallVector<std::pair<uint32_t, uint32_t>>> variable_call_arguments;
	bool variable_is_passed_by_pointer(uint32_t var_id) const;
	bool variable_can_be_let(uint32_t var_id) const;

	// Firefox reads wrong values from function local arrays which are written element by element on some Intel
	// GPUs, so they are emitted as private variables where possible, see make_array_private().
	std::unordered_set<uint32_t> private_arrays;
	SmallVector<uint32_t> private_types; // The types of all private variables.
	std::unordered_set<std::string> used_local_names; // Names in the functions emitted so far.
	bool uses_barriers = false;
	bool type_contains_array(const SPIRType &type) const;
	uint64_t private_memory_size();
	bool make_array_private(const SPIRVariable &var);
	void emit_private_arrays();

	bool requires_inverse_2x2 = false;
	bool requires_inverse_3x3 = false;
	bool requires_inverse_4x4 = false;
	bool requires_umul_hi[4] = {};
	bool requires_f16 = false;
	bool requires_subgroups = false;
	bool requires_clip_distances = false;
	bool requires_dual_source_blending = false;
	bool uses_implicit_derivatives = false;
	bool uses_subpass_input = false;
	bool requires_non_finite_helper = false;
	// Set while emitting a type which may be an array sized by a specialization constant.
	bool allow_override_sized_array = false;
	bool uses_workgroup_size_constant = false;

	// Bindings assigned by resolve_binding_conflicts(), for textures/buffers/samplers and for the sampler part
	// of combined image samplers.
	std::unordered_map<uint32_t, uint32_t> resolved_bindings;
	std::unordered_map<uint32_t, uint32_t> resolved_sampler_bindings;

	// Explicit bindings for the sampler part of combined image samplers, set by set_sampler_part_binding().
	std::unordered_map<uint32_t, uint32_t> sampler_part_bindings;

	// Float alias bindings of depth images (set_depth_alias_binding()), and the images and image
	// parameters whose alias is used.
	std::unordered_map<uint32_t, uint32_t> depth_alias_bindings;
	std::unordered_set<uint32_t> depth_aliases_used;
	uint32_t depth_alias_variable(uint32_t img);
	// Maps values to a mask of bits of which at least one is set.
	using NonZeroBits = std::map<std::pair<DepthAliasCondition::Source, uint32_t>, uint32_t>;
	struct SourceBits
	{
		std::pair<DepthAliasCondition::Source, uint32_t> source;
		uint32_t mask;
		uint32_t shift;
	};
	std::unordered_map<uint32_t, NonZeroBits> depth_alias_conditions;
	std::unordered_map<uint32_t, const Instruction *> definitions;
	std::unordered_map<uint32_t, uint32_t> phi_blocks;
	void analyze_definitions();
	static NonZeroBits conditions_of_both(NonZeroBits a, const NonZeroBits &b);
	static NonZeroBits conditions_of_either(const NonZeroBits &a, const NonZeroBits &b);
	uint32_t single_return_value(uint32_t func) const;
	bool find_source_bits(uint32_t id, SourceBits &bits, uint32_t depth) const;
	NonZeroBits conditions_of_true(const CFG &cfg, uint32_t id, uint32_t depth) const;
	NonZeroBits conditions_of_block(const CFG &cfg, uint32_t block, uint32_t from, uint32_t depth) const;
	std::string use_depth_alias(uint32_t var, const NonZeroBits &conditions);
	std::string depth_alias_type(const SPIRType &type) const;

	// Active resources and expanded resource-array elements reachable from the entry point.
	std::unordered_set<VariableID> active_resource_vars;
	std::unordered_map<VariableID, std::unordered_set<uint32_t>> active_resource_array_elements;
	std::unordered_set<uint32_t> sampled_textures;
	std::unordered_set<uint32_t> loaded_textures;

	struct ResourceArrayAccess
	{
		uint32_t var_id = 0;
		uint32_t index_id = 0;
		std::string index_expr;
		uint32_t array_size = 0;
	};
	// Dynamically-indexed elements of texture/sampler/image arrays.
	std::unordered_map<uint32_t, ResourceArrayAccess> resource_array_accesses;
	std::string resource_gradient_prefix;
	// Active per-case global name overrides while emitting a dynamic resource array switch.
	std::unordered_map<uint32_t, std::string> active_resource_override;

	// WGSL has no 16-bit integers. They are carried in 32-bit integers.
	bool lower_16bit_integers = false;
	// Helper functions for bitcasts from or to 16-bit integers, by name.
	std::map<std::string, std::string> bitcast_16bit_functions;

	uint32_t clip_distance_count = 0;
};
} // namespace SPIRV_CROSS_NAMESPACE

#endif
