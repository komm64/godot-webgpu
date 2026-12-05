/**************************************************************************/
/*  spirv_preprocess.cpp                                                  */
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

#include "spirv_preprocess.h"

#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/vector.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <spirv-tools/optimizer.hpp>
#include <spirv/unified1/spirv.hpp11>

namespace spirv_preprocess {

// ---- SPIR-V opcode constants ----

[[maybe_unused]] static constexpr uint16_t OP_NAME = 5;
static constexpr uint16_t OP_TYPE_BOOL = 20;
static constexpr uint16_t OP_TYPE_FUNCTION = 33;
static constexpr uint16_t OP_TYPE_INT = 21;
static constexpr uint16_t OP_TYPE_FLOAT = 22;
static constexpr uint16_t OP_TYPE_IMAGE = 25;
static constexpr uint16_t OP_TYPE_SAMPLER = 26;
static constexpr uint16_t OP_TYPE_SAMPLED_IMAGE = 27;
static constexpr uint16_t OP_TYPE_POINTER = 32;
static constexpr uint16_t OP_CONSTANT_TRUE = 41;
static constexpr uint16_t OP_CONSTANT_FALSE = 42;
static constexpr uint16_t OP_CONSTANT = 43;
static constexpr uint16_t OP_CONSTANT_COMPOSITE = 44;
static constexpr uint16_t OP_SPEC_CONSTANT_TRUE = 48;
static constexpr uint16_t OP_SPEC_CONSTANT_FALSE = 49;
static constexpr uint16_t OP_SPEC_CONSTANT = 50;
static constexpr uint16_t OP_SPEC_CONSTANT_COMPOSITE = 51;
static constexpr uint16_t OP_SPEC_CONSTANT_OP = 52;
static constexpr uint16_t OP_FUNCTION = 54;
static constexpr uint16_t OP_FUNCTION_PARAMETER = 55;
static constexpr uint16_t OP_FUNCTION_END = 56;
static constexpr uint16_t OP_FUNCTION_CALL = 57;
static constexpr uint16_t OP_VARIABLE = 59;
static constexpr uint16_t OP_LOAD = 61;
static constexpr uint16_t OP_DECORATE = 71;
static constexpr uint16_t OP_COPY_OBJECT = 83;
static constexpr uint16_t OP_SAMPLED_IMAGE = 86;
static constexpr uint16_t OP_IMAGE = 100;
static constexpr uint16_t OP_TYPE_VECTOR = 23;
static constexpr uint16_t OP_STORE = 62;
static constexpr uint16_t OP_ACCESS_CHAIN = 65;
static constexpr uint16_t OP_MEMBER_DECORATE = 72;
static constexpr uint16_t OP_FNEGATE = 127;
static constexpr uint16_t OP_KILL = 252;
static constexpr uint16_t OP_RETURN = 253;
static constexpr uint16_t OP_RETURN_VALUE = 254;
static constexpr uint16_t OP_COPY_LOGICAL = 400;
static constexpr uint16_t OP_TERMINATE_INVOCATION = 4416;
static constexpr uint16_t OP_ENTRY_POINT = 15;
static constexpr uint16_t OP_TYPE_ARRAY = 28;
static constexpr uint16_t OP_TYPE_RUNTIME_ARRAY = 29;
static constexpr uint16_t OP_IN_BOUNDS_ACCESS_CHAIN = 66;
static constexpr uint16_t OP_PTR_ACCESS_CHAIN = 67;
static constexpr uint16_t OP_COPY_MEMORY = 38;
static constexpr uint16_t OP_COPY_MEMORY_SIZED = 39;
static constexpr uint16_t OP_ATOMIC_STORE = 228;
static constexpr uint16_t OP_IN_BOUNDS_PTR_ACCESS_CHAIN = 216;
static constexpr uint16_t OP_DECORATION_GROUP = 73;

// SPIR-V storage class values.
static constexpr uint32_t SC_UNIFORM_CONSTANT = 0;
static constexpr uint32_t SC_OUTPUT = 3;
static constexpr uint32_t SC_STORAGE_BUFFER = 12;
static constexpr uint32_t SC_PUSH_CONSTANT = 9;

// SPIR-V decoration values.
static constexpr uint32_t DECO_BUILTIN = 11;
static constexpr uint32_t DECO_NON_WRITABLE = 24;
static constexpr uint32_t DECO_SPEC_ID = 1;
static constexpr uint32_t DECO_BINDING = 33;
static constexpr uint32_t DECO_DESCRIPTOR_SET = 34;

// SPIR-V BuiltIn values.
static constexpr uint32_t BUILTIN_POSITION = 0;
[[maybe_unused]] static constexpr uint32_t BUILTIN_POINT_SIZE = 1;

// SPIR-V execution model values.
static constexpr uint32_t EXEC_MODEL_VERTEX = 0;

// Binding slot used by the push-constant ring buffer emulation inside group 3.
// Must match the C++ constant PUSH_CONSTANT_RING_BINDING in
// rendering_device_driver_webgpu.cpp.
static constexpr uint32_t PC_RING_BUFFER_BINDING = 120;

// ---- Inline helpers ----

// Read a little-endian u32 from byte data at the given word index.
// Returns 0 for out-of-bounds access (malformed SPIR-V safety).
static inline uint32_t read_word(const uint8_t *p_data, int64_t p_size, uint32_t p_word_idx) {
	uint32_t off = p_word_idx * 4;
	if (off + 3 >= (uint32_t)p_size) {
		return 0;
	}
	uint32_t val;
	memcpy(&val, p_data + off, 4);
	return val; // Assumes little-endian host (which Godot targets require).
}

// Append a u32 as 4 little-endian bytes to a Vector<uint8_t>.
static inline void push_word(Vector<uint8_t> &r_out, uint32_t p_word) {
	int64_t old_size = r_out.size();
	r_out.resize(old_size + 4);
	memcpy(r_out.ptrw() + old_size, &p_word, 4);
}

// Copy a range of bytes from source data to Vector<uint8_t>.
static inline void append_bytes(Vector<uint8_t> &r_out, const uint8_t *p_src, int64_t p_offset, int64_t p_count) {
	if (p_count <= 0) {
		return;
	}
	int64_t old_size = r_out.size();
	r_out.resize(old_size + p_count);
	memcpy(r_out.ptrw() + old_size, p_src + p_offset, p_count);
}

// ---- eval_spec_op ----

// Evaluate a SPIR-V specialization constant operation.
// Returns the computed value as a u64.
static uint64_t eval_spec_op(uint32_t p_opcode, const Vector<uint64_t> &p_operands) {
	auto a = [&]() -> uint64_t { return p_operands.size() > 0 ? p_operands[0] : 0; };
	auto b = [&]() -> uint64_t { return p_operands.size() > 1 ? p_operands[1] : 0; };
	auto c = [&]() -> uint64_t { return p_operands.size() > 2 ? p_operands[2] : 0; };

	switch (p_opcode) {
		// Integer arithmetic.
		case 126: return (uint64_t)(-(int32_t)a()); // SNegate
		case 128: return a() + b(); // IAdd (wrapping)
		case 130: return a() - b(); // ISub (wrapping)
		case 132: return a() * b(); // IMul (wrapping)
		case 134: return b() != 0 ? a() / b() : 0; // UDiv
		case 135: { // SDiv
			int32_t d = (int32_t)b();
			return d != 0 ? (uint64_t)((int32_t)a() / d) : 0;
		}
		case 137: return b() != 0 ? a() % b() : 0; // UMod

		// Logical.
		case 164: return (uint64_t)(a() == b()); // LogicalEqual
		case 165: return (uint64_t)(a() != b()); // LogicalNotEqual
		case 166: return (uint64_t)((a() != 0) || (b() != 0)); // LogicalOr
		case 167: return (uint64_t)((a() != 0) && (b() != 0)); // LogicalAnd
		case 168: return (uint64_t)(a() == 0); // LogicalNot

		// Select: condition, true_val, false_val.
		case 169: return a() != 0 ? b() : c(); // Select

		// Integer comparison.
		case 170: return (uint64_t)(a() == b()); // IEqual
		case 171: return (uint64_t)(a() != b()); // INotEqual
		case 172: return (uint64_t)((uint32_t)a() > (uint32_t)b()); // UGreaterThan
		case 173: return (uint64_t)((int32_t)a() > (int32_t)b()); // SGreaterThan
		case 174: return (uint64_t)((uint32_t)a() >= (uint32_t)b()); // UGreaterThanEqual
		case 175: return (uint64_t)((int32_t)a() >= (int32_t)b()); // SGreaterThanEqual
		case 176: return (uint64_t)((uint32_t)a() < (uint32_t)b()); // ULessThan
		case 177: return (uint64_t)((int32_t)a() < (int32_t)b()); // SLessThan
		case 178: return (uint64_t)((uint32_t)a() <= (uint32_t)b()); // ULessThanEqual
		case 179: return (uint64_t)((int32_t)a() <= (int32_t)b()); // SLessThanEqual

		// Bitwise.
		case 194: return (uint64_t)((uint32_t)a() >> ((uint32_t)b() & 31)); // ShiftRightLogical
		case 195: return (uint64_t)((int32_t)a() >> ((uint32_t)b() & 31)); // ShiftRightArithmetic
		case 196: return (uint64_t)((uint32_t)a() << ((uint32_t)b() & 31)); // ShiftLeftLogical
		case 197: return a() | b(); // BitwiseOr
		case 198: return a() ^ b(); // BitwiseXor
		case 199: return a() & b(); // BitwiseAnd
		case 200: return (uint64_t)(~(uint32_t)a()); // Not

		// Composite.
		case 81: return a(); // CompositeExtract (return first operand)

		// Conversion (values unchanged for const-eval of integers).
		case 109:
		case 110:
		case 111:
		case 112:
		case 113:
		case 114: return a(); // ConvertF/S/U, UConvert, SConvert

		// Default: return 0 for unhandled operations.
		default: return 0;
	}
}

// ---- freeze_spec_constant_ops ----

Vector<uint8_t> freeze_spec_constant_ops(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	// Collect type info: type_id -> true if bool type.
	HashMap<uint32_t, bool> type_bool;
	// Collect type info for int types: type_id -> (width, signed).
	HashMap<uint32_t, uint32_t> type_int_width;

	// Collect constant scalar values: result_id -> value (as u64).
	HashMap<uint32_t, uint64_t> constants;
	// Track which IDs are bool-typed.
	HashSet<uint32_t> bool_ids;

	// First pass: collect types and constant values.
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);

		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		switch (op) {
			case OP_TYPE_BOOL: {
				if (wc >= 2) {
					uint32_t id = read_word(data, len, pos + 1);
					type_bool.insert(id, true);
				}
			} break;

			case OP_TYPE_INT: {
				if (wc >= 4) {
					uint32_t id = read_word(data, len, pos + 1);
					uint32_t width = read_word(data, len, pos + 2);
					type_int_width.insert(id, width);
				}
			} break;

			case OP_CONSTANT:
			case OP_SPEC_CONSTANT: {
				if (wc >= 4) {
					uint32_t type_id = read_word(data, len, pos + 1);
					uint32_t result_id = read_word(data, len, pos + 2);
					uint64_t val = (uint64_t)read_word(data, len, pos + 3);
					// For 64-bit constants, also grab the high word.
					if (wc >= 5) {
						val |= ((uint64_t)read_word(data, len, pos + 4) << 32);
					}
					constants.insert(result_id, val);
					if (type_bool.has(type_id)) {
						bool_ids.insert(result_id);
					}
				}
			} break;

			case OP_CONSTANT_TRUE:
			case OP_SPEC_CONSTANT_TRUE: {
				if (wc >= 3) {
					uint32_t result_id = read_word(data, len, pos + 2);
					constants.insert(result_id, 1);
					bool_ids.insert(result_id);
				}
			} break;

			case OP_CONSTANT_FALSE:
			case OP_SPEC_CONSTANT_FALSE: {
				if (wc >= 3) {
					uint32_t result_id = read_word(data, len, pos + 2);
					constants.insert(result_id, 0);
					bool_ids.insert(result_id);
				}
			} break;

			case OP_SPEC_CONSTANT_OP: {
				if (wc >= 4) {
					uint32_t type_id = read_word(data, len, pos + 1);
					uint32_t result_id = read_word(data, len, pos + 2);
					uint32_t spec_op = read_word(data, len, pos + 3);

					Vector<uint64_t> operands;
					for (uint32_t i = 4; i < wc; i++) {
						uint32_t id = read_word(data, len, pos + i);
						const uint64_t *val_ptr = constants.getptr(id);
						operands.push_back(val_ptr ? *val_ptr : 0);
					}

					uint64_t val = eval_spec_op(spec_op, operands);
					constants.insert(result_id, val);
					if (type_bool.has(type_id)) {
						bool_ids.insert(result_id);
					}
				}
			} break;

			default:
				break;
		}

		pos += wc;
	}

	// Second pass: rewrite, replacing OpSpecConstantOp with OpConstant,
	// and converting OpSpecConstant* to their non-specialization equivalents.
	Vector<uint8_t> out;
	out.resize(0);

	// Copy header (5 words = 20 bytes).
	append_bytes(out, data, 0, 20);

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);

		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		if (op == OP_DECORATE && wc >= 3 && read_word(data, len, pos + 2) == DECO_SPEC_ID) {
			// Strip OpDecorate ... SpecId decorations -- not valid after freezing.
			pos += wc;
			continue;
		} else if (op == OP_SPEC_CONSTANT_OP) {
			// Replace OpSpecConstantOp with evaluated OpConstant.
			uint32_t type_id = read_word(data, len, pos + 1);
			uint32_t result_id = read_word(data, len, pos + 2);
			const uint64_t *val_ptr = constants.getptr(result_id);
			uint64_t val = val_ptr ? *val_ptr : 0;

			if (bool_ids.has(result_id) || type_bool.has(type_id)) {
				uint16_t bool_op = (val != 0) ? OP_CONSTANT_TRUE : OP_CONSTANT_FALSE;
				push_word(out, (3u << 16) | (uint32_t)bool_op);
				push_word(out, type_id);
				push_word(out, result_id);
			} else {
				push_word(out, (4u << 16) | (uint32_t)OP_CONSTANT);
				push_word(out, type_id);
				push_word(out, result_id);
				push_word(out, (uint32_t)val);
			}
		} else if (op == OP_SPEC_CONSTANT_TRUE) {
			// Rewrite as OpConstantTrue (same layout, different opcode).
			push_word(out, ((uint32_t)wc << 16) | (uint32_t)OP_CONSTANT_TRUE);
			for (uint32_t i = 1; i < wc; i++) {
				push_word(out, read_word(data, len, pos + i));
			}
		} else if (op == OP_SPEC_CONSTANT_FALSE) {
			push_word(out, ((uint32_t)wc << 16) | (uint32_t)OP_CONSTANT_FALSE);
			for (uint32_t i = 1; i < wc; i++) {
				push_word(out, read_word(data, len, pos + i));
			}
		} else if (op == OP_SPEC_CONSTANT) {
			push_word(out, ((uint32_t)wc << 16) | (uint32_t)OP_CONSTANT);
			for (uint32_t i = 1; i < wc; i++) {
				push_word(out, read_word(data, len, pos + i));
			}
		} else if (op == OP_SPEC_CONSTANT_COMPOSITE) {
			push_word(out, ((uint32_t)wc << 16) | (uint32_t)OP_CONSTANT_COMPOSITE);
			for (uint32_t i = 1; i < wc; i++) {
				push_word(out, read_word(data, len, pos + i));
			}
		} else {
			// Copy instruction as-is.
			append_bytes(out, data, pos * 4, wc * 4);
		}

		pos += wc;
	}

	return out;
}

// ---- convert_push_constants_to_uniforms ----

Vector<uint8_t> convert_push_constants_to_uniforms(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	// Pass 1: find all OpVariable IDs with StorageClass == PushConstant,
	// and also collect their result_type_id (which is an OpTypePointer).
	Vector<uint32_t> pc_var_ids;
	Vector<uint32_t> pc_ptr_type_ids;

	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		if (op == OP_VARIABLE && wc >= 4) {
			uint32_t type_id = read_word(data, len, pos + 1);
			uint32_t result_id = read_word(data, len, pos + 2);
			uint32_t sc = read_word(data, len, pos + 3);
			if (sc == SC_PUSH_CONSTANT) {
				pc_var_ids.push_back(result_id);
				if (pc_ptr_type_ids.find(type_id) == -1) {
					pc_ptr_type_ids.push_back(type_id);
				}
			}
		}
		pos += wc;
	}

	if (pc_var_ids.is_empty()) {
		return p_bytes;
	}

	// Build decode set: which var IDs already have DescriptorSet / Binding decorations.
	HashSet<uint32_t> has_set;
	HashSet<uint32_t> has_binding;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_DECORATE && wc >= 3) {
			uint32_t target = read_word(data, len, pos + 1);
			uint32_t deco = read_word(data, len, pos + 2);
			if (pc_var_ids.find(target) != -1) {
				if (deco == DECO_DESCRIPTOR_SET) {
					has_set.insert(target);
				}
				if (deco == DECO_BINDING) {
					has_binding.insert(target);
				}
			}
		}
		pos += wc;
	}

	// Pass 2: rewrite SPIR-V.
	Vector<uint8_t> out;

	// Copy 5-word SPIR-V header.
	append_bytes(out, data, 0, 20);

	bool injected_decorations = false;

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		// Injection point: before the first type instruction (opcode 19-32).
		if (!injected_decorations && op >= 19 && op <= 32) {
			injected_decorations = true;
			for (int i = 0; i < pc_var_ids.size(); i++) {
				uint32_t var_id = pc_var_ids[i];
				// OpDecorate <var_id> DescriptorSet 3.
				push_word(out, (4u << 16) | 71u);
				push_word(out, var_id);
				push_word(out, DECO_DESCRIPTOR_SET);
				push_word(out, 3);
				// OpDecorate <var_id> Binding <PC_RING_BUFFER_BINDING>.
				push_word(out, (4u << 16) | 71u);
				push_word(out, var_id);
				push_word(out, DECO_BINDING);
				push_word(out, PC_RING_BUFFER_BINDING);
				// OpDecorate <var_id> NonWritable -- results in var<storage, read> in WGSL.
				push_word(out, (3u << 16) | 71u);
				push_word(out, var_id);
				push_word(out, DECO_NON_WRITABLE);
			}
		}

		// Remove any pre-existing DescriptorSet / Binding decorations on PC vars
		// to avoid duplicates that would conflict with the injected ones above.
		if (op == OP_DECORATE && wc >= 3) {
			uint32_t target = read_word(data, len, pos + 1);
			if (pc_var_ids.find(target) != -1) {
				uint32_t deco = read_word(data, len, pos + 2);
				if (deco == DECO_DESCRIPTOR_SET || deco == DECO_BINDING) {
					pos += wc;
					continue; // Skip.
				}
			}
		}

		// Rewrite ALL OpTypePointer PushConstant -> StorageBuffer.
		// This covers both the variable's own pointer type AND the pointer
		// types used by OpAccessChain results (e.g. PushConstant %v2int).
		if (op == OP_TYPE_POINTER && wc == 4) {
			uint32_t ptr_result_id = read_word(data, len, pos + 1);
			uint32_t ptr_sc = read_word(data, len, pos + 2);
			if (ptr_sc == SC_PUSH_CONSTANT) {
				push_word(out, (4u << 16) | (uint32_t)OP_TYPE_POINTER);
				push_word(out, ptr_result_id);
				push_word(out, SC_STORAGE_BUFFER); // Changed storage class.
				push_word(out, read_word(data, len, pos + 3)); // Pointee type_id.
				pos += wc;
				continue;
			}
		}

		if (op == OP_VARIABLE && wc >= 4) {
			uint32_t result_id = read_word(data, len, pos + 2);
			if (pc_var_ids.find(result_id) != -1) {
				// Emit OpVariable with StorageClass changed to StorageBuffer.
				push_word(out, ((uint32_t)wc << 16) | (uint32_t)OP_VARIABLE);
				push_word(out, read_word(data, len, pos + 1)); // type_id.
				push_word(out, result_id);
				push_word(out, SC_STORAGE_BUFFER); // Changed!
				for (uint32_t i = 4; i < wc; i++) {
					push_word(out, read_word(data, len, pos + i));
				}
				pos += wc;
				continue;
			}
		}

		// Copy instruction as-is.
		append_bytes(out, data, pos * 4, wc * 4);
		pos += wc;
	}

	return out;
}

// ---- rewrite_copy_logical ----

Vector<uint8_t> rewrite_copy_logical(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	const uint8_t *data = p_bytes.ptr();

	// Quick scan: if no CopyLogical present, return as-is.
	bool found = false;
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_COPY_LOGICAL) {
			found = true;
			break;
		}
		pos += wc;
	}

	if (!found) {
		return p_bytes;
	}

	// Rewrite: replace OpCopyLogical with OpCopyObject (same word count and layout).
	Vector<uint8_t> out = p_bytes;
	uint8_t *out_data = out.ptrw();

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(out_data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_COPY_LOGICAL) {
			// Replace opcode in-place: keep word count, change opcode to CopyObject.
			uint32_t new_w0 = (wc << 16) | (uint32_t)OP_COPY_OBJECT;
			uint32_t off = pos * 4;
			memcpy(out_data + off, &new_w0, 4);
		}
		pos += wc;
	}

	return out;
}

// ---- rewrite_terminate_invocation ----

Vector<uint8_t> rewrite_terminate_invocation(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	const uint8_t *data = p_bytes.ptr();

	// Quick scan: if no TerminateInvocation present, return as-is.
	bool found = false;
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_TERMINATE_INVOCATION) {
			found = true;
			break;
		}
		pos += wc;
	}

	if (!found) {
		return p_bytes;
	}

	// Rewrite in-place.
	Vector<uint8_t> out = p_bytes;
	uint8_t *out_data = out.ptrw();

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(out_data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_TERMINATE_INVOCATION) {
			// Replace opcode in-place: keep word count, change opcode to OpKill.
			uint32_t new_w0 = (wc << 16) | (uint32_t)OP_KILL;
			uint32_t off = pos * 4;
			memcpy(out_data + off, &new_w0, 4);
		}
		pos += wc;
	}

	return out;
}

// ---- split_combined_samplers ----

Vector<uint8_t> split_combined_samplers(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	// --- First pass: collect type info and combined sampler variables ---

	// sampled_image_type_id -> image_type_id.
	HashMap<uint32_t, uint32_t> sampled_image_types;
	// image_type_ids that are multisampled (MS field == 1).
	HashSet<uint32_t> multisampled_image_types;
	// sampled_image_type_ids that wrap a multisampled image (to be stripped).
	HashSet<uint32_t> multisampled_sampled_image_types;
	// pointer_type_id -> base_type_id (for UniformConstant pointers).
	HashMap<uint32_t, uint32_t> uc_pointer_types;
	// variable_id -> pointer_type_id (for UniformConstant variables).
	HashMap<uint32_t, uint32_t> uc_variables;
	// Track decorations: id -> set, id -> binding.
	HashMap<uint32_t, uint32_t> var_sets;
	HashMap<uint32_t, uint32_t> var_bind_nums;
	// Sampler type ID (if any exists).
	uint32_t existing_sampler_type = 0;
	bool has_sampler_type = false;
	// Current max ID for allocating new IDs.
	uint32_t bound = read_word(data, len, 3);

	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		switch (op) {
			case OP_TYPE_IMAGE: { // OpTypeImage
				// OpTypeImage %result %sampled_type %dim %depth %arrayed %ms %sampled %format
				// MS field is at word index 6 (0-based from instruction start). 1 = multisampled.
				if (wc >= 9) {
					uint32_t id = read_word(data, len, pos + 1);
					uint32_t ms = read_word(data, len, pos + 6);
					if (ms == 1) {
						multisampled_image_types.insert(id);
					}
				}
			} break;

			case OP_TYPE_SAMPLED_IMAGE: { // OpTypeSampledImage
				if (wc >= 3) {
					uint32_t id = read_word(data, len, pos + 1);
					uint32_t image_id = read_word(data, len, pos + 2);
					sampled_image_types.insert(id, image_id);
					if (multisampled_image_types.has(image_id)) {
						multisampled_sampled_image_types.insert(id);
					}
				}
			} break;

			case OP_TYPE_SAMPLER: { // OpTypeSampler
				if (wc >= 2) {
					existing_sampler_type = read_word(data, len, pos + 1);
					has_sampler_type = true;
				}
			} break;

			case OP_TYPE_POINTER: { // OpTypePointer
				if (wc >= 4) {
					uint32_t id = read_word(data, len, pos + 1);
					uint32_t sc = read_word(data, len, pos + 2);
					uint32_t base = read_word(data, len, pos + 3);
					if (sc == SC_UNIFORM_CONSTANT) {
						uc_pointer_types.insert(id, base);
					}
				}
			} break;

			case OP_VARIABLE: { // OpVariable
				if (wc >= 4) {
					uint32_t type_id = read_word(data, len, pos + 1);
					uint32_t id = read_word(data, len, pos + 2);
					uint32_t sc = read_word(data, len, pos + 3);
					if (sc == SC_UNIFORM_CONSTANT) {
						uc_variables.insert(id, type_id);
					}
				}
			} break;

			case OP_DECORATE: { // OpDecorate
				if (wc >= 4) {
					uint32_t target = read_word(data, len, pos + 1);
					uint32_t decoration = read_word(data, len, pos + 2);
					uint32_t value = read_word(data, len, pos + 3);
					if (decoration == DECO_DESCRIPTOR_SET) {
						var_sets.insert(target, value);
					} else if (decoration == DECO_BINDING) {
						var_bind_nums.insert(target, value);
					}
				}
			} break;

			default:
				break;
		}

		pos += wc;
	}

	// Build binding map: var_id -> (set, binding).
	HashMap<uint32_t, uint32_t> var_binding_set; // var_id -> set
	HashMap<uint32_t, uint32_t> var_binding_num; // var_id -> binding
	for (const KeyValue<uint32_t, uint32_t> &kv : uc_variables) {
		uint32_t var_id = kv.key;
		const uint32_t *set_ptr = var_sets.getptr(var_id);
		const uint32_t *bind_ptr = var_bind_nums.getptr(var_id);
		if (set_ptr && bind_ptr) {
			var_binding_set.insert(var_id, *set_ptr);
			var_binding_num.insert(var_id, *bind_ptr);
		}
	}

	// Identify which variables are combined image samplers.
	// combined_var_id -> image_type_id.
	struct CombinedVarInfo {
		uint32_t image_type_id;
		uint32_t sampled_image_type_id;
		uint32_t set;
		uint32_t binding;
		bool is_multisampled;
	};
	HashMap<uint32_t, CombinedVarInfo> combined_vars;

	for (const KeyValue<uint32_t, uint32_t> &kv : uc_variables) {
		uint32_t var_id = kv.key;
		uint32_t ptr_type_id = kv.value;
		const uint32_t *base_type_ptr = uc_pointer_types.getptr(ptr_type_id);
		if (!base_type_ptr) {
			continue;
		}
		const uint32_t *image_type_ptr = sampled_image_types.getptr(*base_type_ptr);
		if (!image_type_ptr) {
			continue;
		}
		const uint32_t *set_ptr = var_binding_set.getptr(var_id);
		const uint32_t *bind_ptr = var_binding_num.getptr(var_id);
		if (!set_ptr || !bind_ptr) {
			continue;
		}
		CombinedVarInfo info;
		info.image_type_id = *image_type_ptr;
		info.sampled_image_type_id = *base_type_ptr;
		info.set = *set_ptr;
		info.binding = *bind_ptr;
		info.is_multisampled = multisampled_image_types.has(*image_type_ptr);
		combined_vars.insert(var_id, info);
	}

	// NOTE: Do NOT early-return when combined_vars is empty.
	// The binding-doubling logic below must run for ALL shaders so that
	// non-combined bindings are also doubled (matching the BGL's u.binding*2).

	// --- Allocate new IDs ---
	uint32_t next_id = bound;
	auto alloc_id = [&]() -> uint32_t {
		uint32_t id = next_id;
		next_id++;
		return id;
	};

	// For each combined var, reuse the original var as the image var (just change
	// its binding and type pointer). Allocate NEW IDs for:
	//   image_ptr_type_id: OpTypePointer UniformConstant image_type_id
	//   sampler_ptr_type_id: OpTypePointer UniformConstant sampler_type_id
	//   sampler_var_id: the new separate sampler variable
	struct SplitInfo {
		uint32_t image_type_id;
		uint32_t sampled_image_type_id;
		uint32_t original_ptr_type_id;
		uint32_t image_ptr_type_id;
		uint32_t sampler_ptr_type_id;
		uint32_t image_var_id;
		uint32_t sampler_var_id;
		uint32_t set;
		uint32_t binding;
		bool is_multisampled;
	};

	// Check if any non-multisampled combined vars need a sampler type.
	bool has_non_ms_combined = false;
	for (const KeyValue<uint32_t, CombinedVarInfo> &kv : combined_vars) {
		if (!kv.value.is_multisampled) {
			has_non_ms_combined = true;
			break;
		}
	}
	uint32_t sampler_type_id = 0;
	bool need_sampler_type = false;
	if (has_non_ms_combined) {
		if (has_sampler_type) {
			sampler_type_id = existing_sampler_type;
		} else {
			sampler_type_id = alloc_id();
		}
		need_sampler_type = !has_sampler_type;
	}

	// Pre-compute image_ptr_type_id per unique image_type_id.
	HashMap<uint32_t, uint32_t> image_ptr_type_map; // image_type_id -> image_ptr_type_id
	for (const KeyValue<uint32_t, CombinedVarInfo> &kv : combined_vars) {
		if (!image_ptr_type_map.has(kv.value.image_type_id)) {
			image_ptr_type_map.insert(kv.value.image_type_id, alloc_id());
		}
	}

	HashMap<uint32_t, SplitInfo> splits;
	for (const KeyValue<uint32_t, CombinedVarInfo> &kv : combined_vars) {
		uint32_t var_id = kv.key;
		const CombinedVarInfo &info = kv.value;
		uint32_t original_ptr_type_id = uc_variables[var_id];

		SplitInfo split;
		split.image_type_id = info.image_type_id;
		split.sampled_image_type_id = info.sampled_image_type_id;
		split.original_ptr_type_id = original_ptr_type_id;
		split.image_ptr_type_id = image_ptr_type_map[info.image_type_id];
		split.sampler_ptr_type_id = alloc_id();
		split.image_var_id = var_id; // Reuse the combined var ID as the image var.
		split.sampler_var_id = alloc_id();
		split.set = info.set;
		split.binding = info.binding;
		split.is_multisampled = info.is_multisampled;
		splits.insert(var_id, split);
	}

	// --- Collect function parameters that receive combined vars at call sites ---
	// (func_id, param_index) -> combined_var_id.
	HashMap<uint64_t, uint32_t> call_combined_args; // Pack (func_id, param_index) into uint64_t.
	// func_id -> list of param_ids.
	HashMap<uint32_t, Vector<uint32_t>> function_param_ids;
	// func_id -> func_type_id (from OpFunction word 4).
	HashMap<uint32_t, uint32_t> function_type_ids;
	// func_type_id -> list of param_type_ids (from OpTypeFunction).
	HashMap<uint32_t, Vector<uint32_t>> func_type_params;

	// First scan: collect OpTypeFunction definitions.
	{
		uint32_t pos2 = 5;
		while (pos2 < total_words) {
			uint32_t w0 = read_word(data, len, pos2);
			uint32_t wc2 = (w0 >> 16);
			uint16_t op2 = (uint16_t)(w0 & 0xFFFF);
			if (wc2 == 0 || pos2 + wc2 > total_words) {
				break;
			}
			if (op2 == OP_TYPE_FUNCTION && wc2 >= 3) {
				uint32_t type_id = read_word(data, len, pos2 + 1);
				// return type at word 2, params start at word 3.
				Vector<uint32_t> params;
				for (uint32_t i = 3; i < wc2; i++) {
					params.push_back(read_word(data, len, pos2 + i));
				}
				func_type_params.insert(type_id, params);
			}
			pos2 += wc2;
		}
	}

	{
		uint32_t cur_func = 0;
		uint32_t cur_func_type = 0;
		Vector<uint32_t> cur_params;
		uint32_t pos2 = 5;
		while (pos2 < total_words) {
			uint32_t w0 = read_word(data, len, pos2);
			uint32_t wc2 = (w0 >> 16);
			uint16_t op2 = (uint16_t)(w0 & 0xFFFF);
			if (wc2 == 0 || pos2 + wc2 > total_words) {
				break;
			}

			switch (op2) {
				case OP_FUNCTION: { // OpFunction
					if (cur_func != 0) {
						function_param_ids.insert(cur_func, cur_params);
						function_type_ids.insert(cur_func, cur_func_type);
					}
					cur_func = read_word(data, len, pos2 + 2); // result_id.
					cur_func_type = (wc2 >= 5) ? read_word(data, len, pos2 + 4) : 0;
					cur_params.clear();
				} break;

				case OP_FUNCTION_PARAMETER: { // OpFunctionParameter
					if (wc2 >= 3) {
						cur_params.push_back(read_word(data, len, pos2 + 2));
					}
				} break;

				case OP_FUNCTION_END: { // OpFunctionEnd
					if (cur_func != 0) {
						function_param_ids.insert(cur_func, cur_params);
						function_type_ids.insert(cur_func, cur_func_type);
						cur_func = 0;
						cur_func_type = 0;
						cur_params.clear();
					}
				} break;

				case OP_FUNCTION_CALL: { // OpFunctionCall
					if (wc2 >= 4) {
						uint32_t func_id = read_word(data, len, pos2 + 3);
						for (uint32_t arg_idx = 0; arg_idx < wc2 - 4; arg_idx++) {
							uint32_t arg_id = read_word(data, len, pos2 + 4 + arg_idx);
							if (combined_vars.has(arg_id)) {
								uint64_t key = ((uint64_t)func_id << 32) | (uint64_t)arg_idx;
								call_combined_args.insert(key, arg_id);
							}
						}
					}
				} break;

				default:
					break;
			}

			pos2 += wc2;
		}
		if (cur_func != 0) {
			function_param_ids.insert(cur_func, cur_params);
			function_type_ids.insert(cur_func, cur_func_type);
		}
	}

	// Build: param_id -> combined_var_id (for function parameters that receive combined vars).
	HashMap<uint32_t, uint32_t> param_combined;
	for (const KeyValue<uint64_t, uint32_t> &kv : call_combined_args) {
		uint32_t func_id = (uint32_t)(kv.key >> 32);
		uint32_t param_pos_val = (uint32_t)(kv.key & 0xFFFFFFFF);
		uint32_t combined_var_id = kv.value;
		const Vector<uint32_t> *params = function_param_ids.getptr(func_id);
		if (params && (int)param_pos_val < params->size()) {
			param_combined.insert((*params)[param_pos_val], combined_var_id);
		}
	}

	// Build: func_id -> new_func_type_id for functions with combined-var params.
	// Also build: param_id -> image_ptr_type_id for parameter type rewriting.
	HashMap<uint32_t, uint32_t> param_new_type; // param_id -> new pointer type (image_ptr_type_id)
	HashMap<uint32_t, uint32_t> func_new_type_id; // func_id -> new OpTypeFunction id
	// new_func_type_id -> (return_type, [param_types...]) for injection.
	struct NewFuncType {
		uint32_t new_type_id;
		uint32_t return_type;
		Vector<uint32_t> param_types;
	};
	Vector<NewFuncType> new_func_types;

	for (const KeyValue<uint32_t, uint32_t> &kv : param_combined) {
		const SplitInfo &split = splits[kv.value];
		param_new_type.insert(kv.key, split.image_ptr_type_id);
	}

	// For each function that has combined-var params, create a new func type.
	{
		HashSet<uint32_t> funcs_needing_new_type;
		for (const KeyValue<uint64_t, uint32_t> &kv : call_combined_args) {
			uint32_t func_id = (uint32_t)(kv.key >> 32);
			funcs_needing_new_type.insert(func_id);
		}
		for (uint32_t func_id : funcs_needing_new_type) {
			const uint32_t *ft_ptr = function_type_ids.getptr(func_id);
			if (!ft_ptr) {
				continue;
			}
			uint32_t old_ft = *ft_ptr;
			const Vector<uint32_t> *old_params = func_type_params.getptr(old_ft);
			if (!old_params) {
				continue;
			}
			const Vector<uint32_t> *param_ids = function_param_ids.getptr(func_id);
			if (!param_ids) {
				continue;
			}

			// Build new param type list, replacing SampledImage ptr types with Image ptr types.
			NewFuncType nft;
			nft.new_type_id = alloc_id();
			// Return type is at word 2 of OpTypeFunction. Read it from the original type.
			// We need to find the return type. It's stored separately: OpFunction has it at word 1.
			// But we can also find it in the OpTypeFunction definition.
			// func_type_params stores params starting at word 3, return type is word 2.
			// Let's scan for the return type from the original OpTypeFunction.
			nft.return_type = 0;
			{
				uint32_t pos2 = 5;
				while (pos2 < total_words) {
					uint32_t w0 = read_word(data, len, pos2);
					uint32_t wc2 = (w0 >> 16);
					uint16_t op2 = (uint16_t)(w0 & 0xFFFF);
					if (wc2 == 0 || pos2 + wc2 > total_words) {
						break;
					}
					if (op2 == OP_TYPE_FUNCTION && wc2 >= 3 && read_word(data, len, pos2 + 1) == old_ft) {
						nft.return_type = read_word(data, len, pos2 + 2);
						break;
					}
					pos2 += wc2;
				}
			}

			for (int i = 0; i < old_params->size(); i++) {
				uint32_t param_type = (*old_params)[i];
				// Check if this parameter position needs remapping.
				if (i < (int)param_ids->size()) {
					uint32_t param_id = (*param_ids)[i];
					const uint32_t *new_type = param_new_type.getptr(param_id);
					if (new_type) {
						param_type = *new_type;
					}
				}
				nft.param_types.push_back(param_type);
			}

			func_new_type_id.insert(func_id, nft.new_type_id);
			new_func_types.push_back(nft);
		}
	}

	// Collect OpLoad result IDs that load from combined vars or combined-var function params.
	// load_result_id -> combined_var_id.
	HashMap<uint32_t, uint32_t> combined_loads;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_LOAD && wc >= 4) {
			uint32_t result_id = read_word(data, len, pos + 2);
			uint32_t pointer_id = read_word(data, len, pos + 3);
			if (combined_vars.has(pointer_id)) {
				combined_loads.insert(result_id, pointer_id);
			} else {
				const uint32_t *cv = param_combined.getptr(pointer_id);
				if (cv) {
					combined_loads.insert(result_id, *cv);
				}
			}
		}
		pos += wc;
	}

	// Allocate IDs for split loads.
	// For non-multisampled: variable is ptr(Image), so:
	//   si_load_id:   OpLoad Image from variable
	//   img_id:       (unused, kept for allocation consistency)
	//   samp_load_id: OpLoad sampler from sampler variable
	// Then OpSampledImage recombines into result_id.
	struct LoadSplitIds {
		uint32_t si_load_id;
		uint32_t img_id;
		uint32_t samp_load_id;
	};
	HashMap<uint32_t, LoadSplitIds> load_splits;
	for (const KeyValue<uint32_t, uint32_t> &kv : combined_loads) {
		LoadSplitIds ids;
		ids.si_load_id = alloc_id();
		ids.img_id = alloc_id();
		ids.samp_load_id = alloc_id();
		load_splits.insert(kv.key, ids);
	}

	// --- Second pass: rewrite ---
	Vector<uint8_t> out;

	// Copy header but update bound.
	append_bytes(out, data, 0, 12);
	push_word(out, next_id); // Updated bound.
	push_word(out, read_word(data, len, 4)); // Schema.

	// Track injection state.
	bool decorations_injected = false;
	bool types_injected = false;
	HashSet<uint32_t> image_ptr_injected; // Set of image_type_ids already injected.

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		// Rewrite OpEntryPoint: keep combined var (now = image var), add sampler_var.
		if (op == OP_ENTRY_POINT) {
			uint32_t exec_model = read_word(data, len, pos + 1);
			uint32_t entry_id = read_word(data, len, pos + 2);

			// Find end of name string (null-terminated, packed into words).
			uint32_t name_end = pos + 3;
			while (name_end < pos + wc) {
				uint32_t w = read_word(data, len, name_end);
				name_end++;
				if ((w & 0xFF) == 0 || ((w >> 8) & 0xFF) == 0 ||
						((w >> 16) & 0xFF) == 0 || ((w >> 24) & 0xFF) == 0) {
					break;
				}
			}

			// Keep combined var IDs (they are now image vars), add sampler_var IDs.
			Vector<uint32_t> new_vars;
			for (uint32_t i = name_end; i < pos + wc; i++) {
				uint32_t var_id = read_word(data, len, i);
				new_vars.push_back(var_id);
				const SplitInfo *split = splits.getptr(var_id);
				if (split && !split->is_multisampled) {
					new_vars.push_back(split->sampler_var_id);
				}
			}

			uint32_t new_wc = (name_end - pos) + new_vars.size();
			push_word(out, (new_wc << 16) | (uint32_t)OP_ENTRY_POINT);
			push_word(out, exec_model);
			push_word(out, entry_id);
			for (uint32_t i = pos + 3; i < name_end; i++) {
				push_word(out, read_word(data, len, i));
			}
			for (int i = 0; i < new_vars.size(); i++) {
				push_word(out, new_vars[i]);
			}

			pos += wc;
			continue;
		}

		// Inject decorations before the first type instruction (opcodes 19-33).
		if (!decorations_injected && op >= 19 && op <= 33) {
			decorations_injected = true;
			for (const KeyValue<uint32_t, SplitInfo> &kv : splits) {
				const SplitInfo &split = kv.value;
				if (split.is_multisampled) {
					continue; // No sampler variable for multisampled.
				}
				// Decorations for sampler var only.
				push_word(out, (4u << 16) | 71u); // OpDecorate
				push_word(out, split.sampler_var_id);
				push_word(out, DECO_DESCRIPTOR_SET);
				push_word(out, split.set);

				push_word(out, (4u << 16) | 71u); // OpDecorate
				push_word(out, split.sampler_var_id);
				push_word(out, DECO_BINDING);
				push_word(out, split.binding * 2);
			}
		}

		// Inject new types/variables before first OpFunction.
		if (op == OP_FUNCTION && !types_injected) {
			types_injected = true;
			// Emit OpTypeSampler if needed.
			if (need_sampler_type) {
				push_word(out, (2u << 16) | (uint32_t)OP_TYPE_SAMPLER);
				push_word(out, sampler_type_id);
			}
			// For each split, emit the sampler pointer type + sampler variable.
			for (const KeyValue<uint32_t, SplitInfo> &kv : splits) {
				const SplitInfo &split = kv.value;
				if (split.is_multisampled) {
					continue; // No sampler variable for multisampled.
				}
				// OpTypePointer %sampler_ptr UniformConstant %sampler_type.
				push_word(out, (4u << 16) | (uint32_t)OP_TYPE_POINTER);
				push_word(out, split.sampler_ptr_type_id);
				push_word(out, SC_UNIFORM_CONSTANT);
				push_word(out, sampler_type_id);

				// OpVariable %sampler_ptr %sampler_var UniformConstant.
				push_word(out, (4u << 16) | (uint32_t)OP_VARIABLE);
				push_word(out, split.sampler_ptr_type_id);
				push_word(out, split.sampler_var_id);
				push_word(out, SC_UNIFORM_CONSTANT);
			}
			// Emit new OpTypeFunction for functions with combined-var params.
			for (const NewFuncType &nft : new_func_types) {
				uint32_t wc2 = 3 + nft.param_types.size();
				push_word(out, (wc2 << 16) | (uint32_t)OP_TYPE_FUNCTION);
				push_word(out, nft.new_type_id);
				push_word(out, nft.return_type);
				for (int i = 0; i < nft.param_types.size(); i++) {
					push_word(out, nft.param_types[i]);
				}
			}
		}

		// Rewrite OpFunction: use new func type if this function had combined-var params.
		if (op == OP_FUNCTION && wc >= 5) {
			uint32_t func_id = read_word(data, len, pos + 2);
			const uint32_t *new_ft = func_new_type_id.getptr(func_id);
			if (new_ft) {
				push_word(out, w0);
				push_word(out, read_word(data, len, pos + 1)); // return type
				push_word(out, func_id);
				push_word(out, read_word(data, len, pos + 3)); // function control
				push_word(out, *new_ft); // new function type
				pos += wc;
				continue;
			}
		}

		// Rewrite OpFunctionParameter: change type for combined-var params.
		if (op == OP_FUNCTION_PARAMETER && wc >= 3) {
			uint32_t param_id = read_word(data, len, pos + 2);
			const uint32_t *new_type = param_new_type.getptr(param_id);
			if (new_type) {
				push_word(out, w0);
				push_word(out, *new_type); // new type (ptr(Image) instead of ptr(SampledImage))
				push_word(out, param_id);
				pos += wc;
				continue;
			}
		}

		// Rewrite OpDecorate for combined sampler vars and adjust bindings.
		if (op == OP_DECORATE && wc >= 3) {
			uint32_t target = read_word(data, len, pos + 1);
			uint32_t decoration = read_word(data, len, pos + 2);

			if (combined_vars.has(target)) {
				if (decoration == DECO_BINDING) {
					// Change Binding from original to binding*2+1 (image slot).
					const CombinedVarInfo &cinfo = combined_vars[target];
					push_word(out, w0); // Same wc|op.
					push_word(out, target);
					push_word(out, DECO_BINDING);
					// The image always gets binding*2+1, matching the combined BGL entry.
					// Regular: the sampler gets binding*2. Multisampled: there is no
					// sampler variable, and the BGL's sampler slot goes unused.
					push_word(out, cinfo.binding * 2 + 1);
					pos += wc;
					continue;
				} else if (decoration == DECO_NON_WRITABLE) {
					// Remove NonWritable on combined vars.
					pos += wc;
					continue;
				}
				// Keep DescriptorSet and all other decorations as-is.
			} else if (decoration == DECO_BINDING) {
				// Binding for non-combined var: double it.
				uint32_t old_binding = (wc >= 4) ? read_word(data, len, pos + 3) : 0;
				// Don't double the PC ring-buffer binding.
				uint32_t new_binding = (old_binding == PC_RING_BUFFER_BINDING) ? old_binding : old_binding * 2;
				push_word(out, w0);
				push_word(out, target);
				push_word(out, decoration);
				push_word(out, new_binding);
				for (uint32_t i = 4; i < wc; i++) {
					push_word(out, read_word(data, len, pos + i));
				}
				pos += wc;
				continue;
			}
		}

		// Rewrite OpVariable for ALL combined vars.
		// Change type from ptr(SampledImage) to ptr(Image) so Tint's built-in
		// SplitCombinedImageSamplerPass won't see them as combined samplers
		// and try to split them again (which would create extra bindings that
		// don't exist in the BGL, causing "Binding doesn't exist" errors).
		if (op == OP_VARIABLE && wc >= 4) {
			uint32_t var_id = read_word(data, len, pos + 2);
			const SplitInfo *sp = splits.getptr(var_id);
			if (sp) {
				push_word(out, w0);
				push_word(out, sp->image_ptr_type_id); // ptr(Image) instead of ptr(SampledImage)
				push_word(out, var_id);
				push_word(out, read_word(data, len, pos + 3)); // storage class
				pos += wc;
				continue;
			}
		}

		// Rewrite OpLoad of combined image sampler (from global var or function param).
		if (op == OP_LOAD && wc >= 4) {
			uint32_t result_id = read_word(data, len, pos + 2);
			const uint32_t *combined_var_ptr = combined_loads.getptr(result_id);
			if (combined_var_ptr) {
				const SplitInfo &split = splits[*combined_var_ptr];
				const LoadSplitIds &lids = load_splits[result_id];

				if (split.is_multisampled) {
					// Multisampled: variable type was changed to ptr(Image),
					// so load Image directly. No sampler needed.
					push_word(out, (4u << 16) | (uint32_t)OP_LOAD);
					push_word(out, split.image_type_id);
					push_word(out, result_id); // Original result_id, now image type.
					push_word(out, split.image_var_id);
				} else {
					// Non-multisampled: variable type was changed to ptr(Image),
					// so load Image directly, load sampler separately, then
					// recombine with OpSampledImage for downstream consumers.
					//
					// OpLoad %ImageType %si_load %image_var
					push_word(out, (4u << 16) | (uint32_t)OP_LOAD);
					push_word(out, split.image_type_id);
					push_word(out, lids.si_load_id);
					push_word(out, split.image_var_id);

					// OpLoad %SamplerType %samp_load %sampler_var
					push_word(out, (4u << 16) | (uint32_t)OP_LOAD);
					push_word(out, sampler_type_id);
					push_word(out, lids.samp_load_id);
					push_word(out, split.sampler_var_id);

					// OpSampledImage %SampledImageType %result_id %si_load %samp_load
					push_word(out, (5u << 16) | (uint32_t)OP_SAMPLED_IMAGE);
					push_word(out, split.sampled_image_type_id);
					push_word(out, result_id);
					push_word(out, lids.si_load_id);
					push_word(out, lids.samp_load_id);
				}

				pos += wc;
				continue;
			}
		}

		// Strip OpImage instructions that extract from multisampled combined loads.
		// After the load rewrite, the load already produces the image type directly,
		// so OpImage is no longer needed. Replace with OpCopyObject.
		if (op == OP_IMAGE && wc >= 4) {
			uint32_t result_type = read_word(data, len, pos + 1);
			uint32_t result_id = read_word(data, len, pos + 2);
			uint32_t sampled_image_id = read_word(data, len, pos + 3);
			const uint32_t *combined_var_ptr = combined_loads.getptr(sampled_image_id);
			if (combined_var_ptr && splits.has(*combined_var_ptr) && splits[*combined_var_ptr].is_multisampled) {
				// The load already produces image type directly. Emit OpCopyObject
				// so downstream instructions still find this result_id.
				push_word(out, (4u << 16) | (uint32_t)OP_COPY_OBJECT);
				push_word(out, result_type);
				push_word(out, result_id);
				push_word(out, sampled_image_id); // Now points to an image load, not sampled-image.
				pos += wc;
				continue;
			}
		}

		// Copy instruction as-is.
		append_bytes(out, data, pos * 4, wc * 4);

		// After copying an OpTypeImage, inject the image pointer type for any
		// split that uses this image_type_id as its base. This ensures the
		// OpTypePointer is defined AFTER its base type and BEFORE the OpVariable.
		if (op == OP_TYPE_IMAGE && wc >= 9) {
			uint32_t image_type_id = read_word(data, len, pos + 1);
			for (const KeyValue<uint32_t, SplitInfo> &kv : splits) {
				if (kv.value.image_type_id == image_type_id && !image_ptr_injected.has(image_type_id)) {
					image_ptr_injected.insert(image_type_id);
					// OpTypePointer image_ptr_type_id UniformConstant image_type_id.
					push_word(out, (4u << 16) | (uint32_t)OP_TYPE_POINTER);
					push_word(out, kv.value.image_ptr_type_id);
					push_word(out, SC_UNIFORM_CONSTANT);
					push_word(out, kv.value.image_type_id);
				}
			}
		}

		pos += wc;
	}

	return out;
}

// ---- fix_depth2_images ----

DepthImageFixResult fix_depth2_images(const Vector<uint8_t> &p_bytes) {
	DepthImageFixResult result;
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		result.bytes = p_bytes;
		return result;
	}

	result.bytes = p_bytes;
	uint8_t *out_data = result.bytes.ptrw();

	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(out_data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		if (op == OP_TYPE_IMAGE && wc >= 9) {
			uint32_t depth = read_word(out_data, len, pos + 4);
			if (depth == 2) {
				// Set depth=2 -> depth=1 (explicit depth).
				uint32_t off = (pos + 4) * 4;
				uint32_t new_depth = 1;
				memcpy(out_data + off, &new_depth, 4);
			}
		}

		pos += wc;
	}

	return result;
}

// ---- negate_position_y ----

Vector<uint8_t> negate_position_y(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	// --- Pass 1: Collect type info, find Position variable, find vertex entry point ---

	uint32_t bound = read_word(data, len, 3);

	// Find BuiltIn Position decoration.
	// Case A: OpDecorate %var BuiltIn Position → direct variable
	// Case B: OpMemberDecorate %struct member BuiltIn Position → struct member
	uint32_t position_var_id = 0; // Direct position variable (case A).
	uint32_t position_struct_type = 0; // Struct type with Position member (case B).
	uint32_t position_member_idx = 0; // Member index within struct.
	bool position_is_member = false;

	// Find vertex entry point function ID.
	uint32_t vertex_func_id = 0;

	// Type info.
	uint32_t float32_type_id = 0;
	HashSet<uint32_t> int_type_ids; // All integer type IDs (for filtering constants).
	HashMap<uint32_t, uint32_t> ptr_type_base; // ptr_type_id → base_type_id (for Output pointers).
	HashMap<uint32_t, uint32_t> var_ptr_type; // var_id → ptr_type_id (for Output variables).

	// Integer constants: value → result_id.
	HashMap<uint32_t, uint32_t> int_constants;

	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		switch (op) {
			case OP_ENTRY_POINT: {
				if (wc >= 3) {
					uint32_t exec_model = read_word(data, len, pos + 1);
					if (exec_model == EXEC_MODEL_VERTEX) {
						vertex_func_id = read_word(data, len, pos + 2);
					}
				}
			} break;

			case OP_DECORATE: {
				if (wc >= 4) {
					uint32_t target = read_word(data, len, pos + 1);
					uint32_t deco = read_word(data, len, pos + 2);
					uint32_t value = read_word(data, len, pos + 3);
					if (deco == DECO_BUILTIN && value == BUILTIN_POSITION) {
						position_var_id = target;
						position_is_member = false;
					}
				}
			} break;

			case OP_MEMBER_DECORATE: {
				if (wc >= 4) {
					uint32_t struct_type = read_word(data, len, pos + 1);
					uint32_t member = read_word(data, len, pos + 2);
					uint32_t deco = read_word(data, len, pos + 3);
					if (deco == DECO_BUILTIN && wc >= 5) {
						uint32_t value = read_word(data, len, pos + 4);
						if (value == BUILTIN_POSITION) {
							position_struct_type = struct_type;
							position_member_idx = member;
							position_is_member = true;
						}
					}
				}
			} break;

			case OP_TYPE_INT: {
				if (wc >= 3) {
					int_type_ids.insert(read_word(data, len, pos + 1));
				}
			} break;

			case OP_TYPE_FLOAT: {
				if (wc >= 3) {
					uint32_t width = read_word(data, len, pos + 2);
					if (width == 32) {
						float32_type_id = read_word(data, len, pos + 1);
					}
				}
			} break;

			case OP_TYPE_VECTOR: {
				// Tracked for potential future use (vec4<f32> identification).
			} break;

			case OP_TYPE_POINTER: {
				if (wc >= 4) {
					uint32_t id = read_word(data, len, pos + 1);
					uint32_t sc = read_word(data, len, pos + 2);
					uint32_t base = read_word(data, len, pos + 3);
					if (sc == SC_OUTPUT) {
						ptr_type_base.insert(id, base);
					}
				}
			} break;

			case OP_VARIABLE: {
				if (wc >= 4) {
					uint32_t type_id = read_word(data, len, pos + 1);
					uint32_t id = read_word(data, len, pos + 2);
					uint32_t sc = read_word(data, len, pos + 3);
					if (sc == SC_OUTPUT) {
						var_ptr_type.insert(id, type_id);
					}
				}
			} break;

			case OP_CONSTANT: {
				if (wc >= 4) {
					uint32_t type_id = read_word(data, len, pos + 1);
					uint32_t id = read_word(data, len, pos + 2);
					uint32_t value = read_word(data, len, pos + 3);
					// Only track small integer constants (for member/component indices).
					// Must verify the constant's type is actually an integer type,
					// not a float (e.g. 0.0f has bit pattern 0x00000000 which == 0).
					if (value <= 4 && int_type_ids.has(type_id)) {
						int_constants.insert(value, id);
					}
				}
			} break;

			default:
				break;
		}

		pos += wc;
	}

	// Bail if no vertex entry point or no Position found.
	if (vertex_func_id == 0) {
		return p_bytes;
	}
	if (!position_is_member && position_var_id == 0) {
		return p_bytes;
	}
	if (position_is_member && position_struct_type == 0) {
		return p_bytes;
	}

	// For case B (struct member): find the Output variable whose pointer type
	// points to the struct containing Position.
	uint32_t output_var_id = 0;
	if (position_is_member) {
		for (const KeyValue<uint32_t, uint32_t> &kv : var_ptr_type) {
			uint32_t var_id = kv.key;
			uint32_t ptr_id = kv.value;
			const uint32_t *base = ptr_type_base.getptr(ptr_id);
			if (base && *base == position_struct_type) {
				output_var_id = var_id;
				break;
			}
		}
		if (output_var_id == 0) {
			return p_bytes;
		}
	} else {
		output_var_id = position_var_id;
	}

	if (float32_type_id == 0) {
		return p_bytes;
	}

	// --- Allocate new IDs ---
	uint32_t next_id = bound;
	auto alloc_id = [&]() -> uint32_t { return next_id++; };

	// We need:
	// - A pointer type: OpTypePointer Output float32
	// - Integer constants for member index and component index 1 (Y)
	uint32_t ptr_output_float_id = alloc_id();
	uint32_t const_member_idx_id = 0;
	uint32_t const_1_id = 0;

	// Check if we already have the integer constants we need.
	if (position_is_member) {
		const uint32_t *existing = int_constants.getptr(position_member_idx);
		if (existing) {
			const_member_idx_id = *existing;
		} else {
			const_member_idx_id = alloc_id();
		}
	}
	{
		const uint32_t *existing = int_constants.getptr(1);
		if (existing) {
			const_1_id = *existing;
		} else {
			const_1_id = alloc_id();
		}
	}

	// IDs for the Y-negate sequence (per OpReturn).
	// We'll allocate fresh IDs during the rewrite pass.

	// Find an integer type for constants (32-bit signed or unsigned).
	uint32_t int32_type_id = 0;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_TYPE_INT && wc >= 4) {
			uint32_t width = read_word(data, len, pos + 2);
			if (width == 32) {
				int32_type_id = read_word(data, len, pos + 1);
				break;
			}
		}
		pos += wc;
	}

	if (int32_type_id == 0) {
		// No 32-bit int type? Can't create constants. Bail.
		return p_bytes;
	}

	// --- Pass 2: Count OpReturn/OpReturnValue in vertex function to pre-allocate IDs ---
	uint32_t return_count = 0;
	bool in_vertex_func = false;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_FUNCTION && wc >= 3) {
			uint32_t func_id = read_word(data, len, pos + 2);
			in_vertex_func = (func_id == vertex_func_id);
		}
		if (op == OP_FUNCTION_END) {
			in_vertex_func = false;
		}
		if (in_vertex_func && (op == OP_RETURN || op == OP_RETURN_VALUE)) {
			return_count++;
		}
		pos += wc;
	}

	if (return_count == 0) {
		return p_bytes;
	}

	// Per return site, we need 3 new IDs: access_chain_result, load_result, fnegate_result.
	Vector<uint32_t> ac_ids;
	Vector<uint32_t> load_ids;
	Vector<uint32_t> neg_ids;
	for (uint32_t i = 0; i < return_count; i++) {
		ac_ids.push_back(alloc_id());
		load_ids.push_back(alloc_id());
		neg_ids.push_back(alloc_id());
	}

	// --- Pass 3: Rewrite ---
	Vector<uint8_t> out;

	// Copy header but update bound.
	append_bytes(out, data, 0, 12);
	push_word(out, next_id); // Updated bound.
	push_word(out, read_word(data, len, 4)); // Schema.

	bool types_injected = false;
	in_vertex_func = false;
	uint32_t return_idx = 0;

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		// Inject new types/constants before the first OpFunction.
		if (op == OP_FUNCTION && !types_injected) {
			types_injected = true;

			// OpTypePointer %ptr_output_float Output %float32.
			push_word(out, (4u << 16) | (uint32_t)OP_TYPE_POINTER);
			push_word(out, ptr_output_float_id);
			push_word(out, SC_OUTPUT);
			push_word(out, float32_type_id);

			// Integer constant for member index (if not already existing).
			if (position_is_member && !int_constants.has(position_member_idx)) {
				push_word(out, (4u << 16) | (uint32_t)OP_CONSTANT);
				push_word(out, int32_type_id);
				push_word(out, const_member_idx_id);
				push_word(out, position_member_idx);
			}

			// Integer constant for 1 (Y component index).
			if (!int_constants.has(1)) {
				push_word(out, (4u << 16) | (uint32_t)OP_CONSTANT);
				push_word(out, int32_type_id);
				push_word(out, const_1_id);
				push_word(out, 1);
			}
		}

		if (op == OP_FUNCTION && wc >= 3) {
			uint32_t func_id = read_word(data, len, pos + 2);
			in_vertex_func = (func_id == vertex_func_id);
		}
		if (op == OP_FUNCTION_END) {
			in_vertex_func = false;
		}

		// Before OpReturn in vertex function, insert Y-negate sequence.
		if (in_vertex_func && (op == OP_RETURN || op == OP_RETURN_VALUE) && return_idx < return_count) {
			uint32_t ac_id = ac_ids[return_idx];
			uint32_t ld_id = load_ids[return_idx];
			uint32_t ng_id = neg_ids[return_idx];
			return_idx++;

			if (position_is_member) {
				// OpAccessChain %ptr_output_float %output_var %member_idx %const_1
				push_word(out, (6u << 16) | (uint32_t)OP_ACCESS_CHAIN);
				push_word(out, ptr_output_float_id);
				push_word(out, ac_id);
				push_word(out, output_var_id);
				push_word(out, const_member_idx_id);
				push_word(out, const_1_id);
			} else {
				// Direct vec4 position variable:
				// OpAccessChain %ptr_output_float %output_var %const_1
				push_word(out, (5u << 16) | (uint32_t)OP_ACCESS_CHAIN);
				push_word(out, ptr_output_float_id);
				push_word(out, ac_id);
				push_word(out, output_var_id);
				push_word(out, const_1_id);
			}

			// OpLoad %float32 %ld_id %ac_id
			push_word(out, (4u << 16) | (uint32_t)OP_LOAD);
			push_word(out, float32_type_id);
			push_word(out, ld_id);
			push_word(out, ac_id);

			// OpFNegate %float32 %ng_id %ld_id
			push_word(out, (4u << 16) | (uint32_t)OP_FNEGATE);
			push_word(out, float32_type_id);
			push_word(out, ng_id);
			push_word(out, ld_id);

			// OpStore %ac_id %ng_id
			push_word(out, (3u << 16) | (uint32_t)OP_STORE);
			push_word(out, ac_id);
			push_word(out, ng_id);
		}

		// Copy original instruction.
		append_bytes(out, data, pos * 4, wc * 4);
		pos += wc;
	}

	return out;
}

// ---- strip_restrict_decoration ----

Vector<uint8_t> strip_restrict_decoration(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	const uint8_t *data = p_bytes.ptr();
	static constexpr uint32_t DECO_RESTRICT = 19;
	static constexpr uint32_t DECO_VOLATILE = 21;
	static constexpr uint32_t DECO_INPUT_ATTACHMENT_INDEX = 43;

	// Helper: is this a decoration we need to strip?
	auto is_stripped_deco = [](uint32_t d) {
		return d == DECO_RESTRICT || d == DECO_VOLATILE || d == DECO_INPUT_ATTACHMENT_INDEX;
	};

	// Quick scan: any stripped decoration present?
	bool found = false;
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_DECORATE && wc >= 3 && is_stripped_deco(read_word(data, len, pos + 2))) {
			found = true;
			break;
		}
		if (op == OP_MEMBER_DECORATE && wc >= 4 && is_stripped_deco(read_word(data, len, pos + 3))) {
			found = true;
			break;
		}
		pos += wc;
	}

	if (!found) {
		return p_bytes;
	}

	// Strip all OpDecorate/OpMemberDecorate with stripped decorations.
	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20);

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		bool skip = false;
		if (op == OP_DECORATE && wc >= 3 && is_stripped_deco(read_word(data, len, pos + 2))) {
			skip = true;
		}
		if (op == OP_MEMBER_DECORATE && wc >= 4 && is_stripped_deco(read_word(data, len, pos + 3))) {
			skip = true;
		}

		if (!skip) {
			append_bytes(out, data, pos * 4, wc * 4);
		}
		pos += wc;
	}

	return out;
}

// ---- lower_subgroup_ops ----

Vector<uint8_t> lower_subgroup_ops(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);
	if (total_words < 5) {
		return p_bytes;
	}
	const uint8_t *data = p_bytes.ptr();
	static constexpr uint16_t OP_CAPABILITY = 17;
	static constexpr uint16_t OP_COMPOSITE_CONSTRUCT = 80;
	static constexpr uint16_t OP_COMPOSITE_EXTRACT = 81;
	static constexpr uint16_t OP_SELECT = 169;
	static constexpr uint16_t OP_BITWISE_AND = 199;
	static constexpr uint16_t OP_GNU_BROADCAST = 337;
	static constexpr uint16_t OP_GNU_BROADCAST_FIRST = 338;
	static constexpr uint16_t OP_GNU_BALLOT = 339;
	static constexpr uint16_t OP_GNU_BALLOT_BIT_COUNT = 342;
	static constexpr uint16_t OP_GNU_ARITH_FIRST = 349; // OpGroupNonUniformIAdd
	static constexpr uint16_t OP_GNU_ARITH_LAST = 364; // OpGroupNonUniformLogicalXor
	static constexpr uint16_t OP_GNU_QUAD_BROADCAST = 365;
	static constexpr uint16_t OP_GNU_QUAD_SWAP = 366;
	static constexpr uint32_t CAP_GROUP_NON_UNIFORM_FIRST = 61; // GroupNonUniform
	static constexpr uint32_t CAP_GROUP_NON_UNIFORM_LAST = 68; // GroupNonUniformQuad
	static constexpr uint32_t GROUP_OP_EXCLUSIVE_SCAN = 2;

	// Find a 32-bit unsigned int type and whether any subgroup op is present.
	uint32_t uint_type = 0;
	bool found = false;
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op == OP_TYPE_INT && wc == 4 && read_word(data, len, pos + 2) == 32 && read_word(data, len, pos + 3) == 0 && uint_type == 0) {
			uint_type = read_word(data, len, pos + 1);
		}
		if (op == OP_GNU_BROADCAST || op == OP_GNU_BROADCAST_FIRST || op == OP_GNU_BALLOT || op == OP_GNU_BALLOT_BIT_COUNT ||
				op == OP_GNU_QUAD_BROADCAST || op == OP_GNU_QUAD_SWAP ||
				(op >= OP_GNU_ARITH_FIRST && op <= OP_GNU_ARITH_LAST)) {
			found = true;
		}
		pos += wc;
	}
	if (!found || uint_type == 0) {
		return p_bytes;
	}

	uint32_t bound = read_word(data, len, 3);
	const uint32_t c0 = bound++;
	const uint32_t c1 = bound++;

	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20);
	bool constants_injected = false;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		auto w = [&](uint32_t i) { return read_word(data, len, pos + i); };

		if (op == OP_CAPABILITY && wc == 2 && w(1) >= CAP_GROUP_NON_UNIFORM_FIRST && w(1) <= CAP_GROUP_NON_UNIFORM_LAST) {
			pos += wc;
			continue;
		}
		if (op == OP_FUNCTION && !constants_injected) {
			for (uint32_t c : { c0, c1 }) {
				push_word(out, (4u << 16) | OP_CONSTANT);
				push_word(out, uint_type);
				push_word(out, c);
				push_word(out, c == c1 ? 1 : 0);
			}
			constants_injected = true;
		}
		// [result type, result, scope, value(, id/dir)] -> the value.
		if ((op == OP_GNU_BROADCAST || op == OP_GNU_BROADCAST_FIRST || op == OP_GNU_QUAD_BROADCAST || op == OP_GNU_QUAD_SWAP) && wc >= 5) {
			push_word(out, (4u << 16) | OP_COPY_OBJECT);
			push_word(out, w(1));
			push_word(out, w(2));
			push_word(out, w(4));
			pos += wc;
			continue;
		}
		// [result type, result, scope, group op, value(, cluster size)] -> the value.
		if (op >= OP_GNU_ARITH_FIRST && op <= OP_GNU_ARITH_LAST && wc >= 6 && w(4) != GROUP_OP_EXCLUSIVE_SCAN) {
			push_word(out, (4u << 16) | OP_COPY_OBJECT);
			push_word(out, w(1));
			push_word(out, w(2));
			push_word(out, w(5));
			pos += wc;
			continue;
		}
		// [uvec4, result, scope, predicate] -> uvec4(predicate ? 1 : 0, 0, 0, 0).
		if (op == OP_GNU_BALLOT && wc == 5) {
			const uint32_t bit = bound++;
			push_word(out, (6u << 16) | OP_SELECT);
			push_word(out, uint_type);
			push_word(out, bit);
			push_word(out, w(4));
			push_word(out, c1);
			push_word(out, c0);
			push_word(out, (7u << 16) | OP_COMPOSITE_CONSTRUCT);
			push_word(out, w(1));
			push_word(out, w(2));
			push_word(out, bit);
			push_word(out, c0);
			push_word(out, c0);
			push_word(out, c0);
			pos += wc;
			continue;
		}
		// [uint, result, scope, group op, uvec4] -> 0 for an exclusive scan,
		// otherwise bit 0 of the ballot.
		if (op == OP_GNU_BALLOT_BIT_COUNT && wc == 6) {
			if (w(4) == GROUP_OP_EXCLUSIVE_SCAN) {
				push_word(out, (4u << 16) | OP_COPY_OBJECT);
				push_word(out, w(1));
				push_word(out, w(2));
				push_word(out, c0);
			} else {
				const uint32_t x = bound++;
				push_word(out, (5u << 16) | OP_COMPOSITE_EXTRACT);
				push_word(out, uint_type);
				push_word(out, x);
				push_word(out, w(5));
				push_word(out, 0);
				push_word(out, (5u << 16) | OP_BITWISE_AND);
				push_word(out, w(1));
				push_word(out, w(2));
				push_word(out, x);
				push_word(out, c1);
			}
			pos += wc;
			continue;
		}
		append_bytes(out, data, pos * 4, wc * 4);
		pos += wc;
	}
	((uint32_t *)out.ptrw())[3] = bound;
	return out;
}

// ---- privatize_builtin_input ----

Vector<uint8_t> privatize_builtin_input(const Vector<uint8_t> &p_bytes, uint32_t p_builtin) {
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);
	if (total_words < 5) {
		return p_bytes;
	}
	const uint8_t *data = p_bytes.ptr();
	static constexpr uint32_t SC_PRIVATE = 6;

	// Find the builtin's variable, its pointee type, and make sure it is only
	// loaded (an access chain would yield Input-typed pointers).
	uint32_t var_id = 0;
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op == OP_DECORATE && wc >= 4 && read_word(data, len, pos + 2) == DECO_BUILTIN &&
				read_word(data, len, pos + 3) == p_builtin) {
			var_id = read_word(data, len, pos + 1);
			break;
		}
		pos += wc;
	}
	if (var_id == 0) {
		return p_bytes;
	}

	HashMap<uint32_t, uint32_t> pointee_of; // OpTypePointer id -> pointee type.
	uint32_t var_ptr_type = 0;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op == OP_TYPE_POINTER && wc == 4) {
			pointee_of.insert(read_word(data, len, pos + 1), read_word(data, len, pos + 3));
		} else if (op == OP_VARIABLE && wc >= 4 && read_word(data, len, pos + 2) == var_id) {
			var_ptr_type = read_word(data, len, pos + 1);
		} else if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 4 &&
				read_word(data, len, pos + 3) == var_id) {
			return p_bytes;
		}
		pos += wc;
	}
	if (var_ptr_type == 0 || !pointee_of.has(var_ptr_type)) {
		return p_bytes;
	}
	const uint32_t pointee = pointee_of[var_ptr_type];

	// SPIR-V 1.4+ lists every global in the entry point interface; earlier
	// versions only Input/Output ones.
	const bool keep_in_interface = read_word(data, len, 1) >= 0x00010400;
	const uint32_t private_ptr_type = read_word(data, len, 3); // New id at the old bound.

	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20);
	{
		uint32_t *hdr = (uint32_t *)out.ptrw();
		hdr[3] = private_ptr_type + 1;
	}

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}

		if (op == OP_DECORATE && wc >= 3 && read_word(data, len, pos + 1) == var_id) {
			pos += wc; // BuiltIn (and any other decoration) of the old input.
			continue;
		}
		if (op == OP_ENTRY_POINT && !keep_in_interface) {
			uint32_t name_end = pos + 3;
			while (name_end < pos + wc) {
				uint32_t w = read_word(data, len, name_end);
				name_end++;
				if ((w & 0xFF) == 0 || ((w >> 8) & 0xFF) == 0 ||
						((w >> 16) & 0xFF) == 0 || ((w >> 24) & 0xFF) == 0) {
					break;
				}
			}
			Vector<uint32_t> words;
			for (uint32_t i = pos + 1; i < pos + wc; i++) {
				uint32_t w = read_word(data, len, i);
				if (i >= name_end && w == var_id) {
					continue;
				}
				words.push_back(w);
			}
			push_word(out, ((uint32_t)(words.size() + 1) << 16) | (uint32_t)OP_ENTRY_POINT);
			for (int i = 0; i < words.size(); i++) {
				push_word(out, words[i]);
			}
			pos += wc;
			continue;
		}
		if (op == OP_VARIABLE && wc >= 4 && read_word(data, len, pos + 2) == var_id) {
			push_word(out, (4u << 16) | (uint32_t)OP_TYPE_POINTER);
			push_word(out, private_ptr_type);
			push_word(out, SC_PRIVATE);
			push_word(out, pointee);
			push_word(out, (4u << 16) | (uint32_t)OP_VARIABLE);
			push_word(out, private_ptr_type);
			push_word(out, var_id);
			push_word(out, SC_PRIVATE);
			pos += wc;
			continue;
		}
		append_bytes(out, data, pos * 4, wc * 4);
		pos += wc;
	}
	return out;
}

// ---- strip_memory_barrier ----

Vector<uint8_t> strip_memory_barrier(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	const uint8_t *data = p_bytes.ptr();
	static constexpr uint16_t OP_MEMORY_BARRIER = 225;

	// Quick scan.
	bool found = false;
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_MEMORY_BARRIER) {
			found = true;
			break;
		}
		pos += wc;
	}

	if (!found) {
		return p_bytes;
	}

	// Strip OpMemoryBarrier by skipping it entirely.
	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20);

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		if (op == OP_MEMORY_BARRIER) {
			// Skip — Tint does not support OpMemoryBarrier.
			pos += wc;
			continue;
		} else {
			append_bytes(out, data, pos * 4, wc * 4);
		}
		pos += wc;
	}

	return out;
}

// ---- rewrite_is_inf_nan ----

Vector<uint8_t> rewrite_is_inf_nan(const Vector<uint8_t> &p_bytes) {
	static constexpr uint16_t OP_IS_NAN = 156;
	static constexpr uint16_t OP_IS_INF = 157;
	static constexpr uint16_t OP_LOGICAL_OR = 166;
	static constexpr uint16_t OP_F_ORD_LESS_THAN = 184;
	static constexpr uint16_t OP_F_ORD_GREATER_THAN = 186;
	static constexpr uint16_t OP_F_UNORD_NOT_EQUAL = 183;
	static constexpr uint32_t FLT_MAX_BITS = 0x7f7fffff;
	static constexpr uint32_t NEG_FLT_MAX_BITS = 0xff7fffff;

	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);
	if (total_words < 5) {
		return p_bytes;
	}
	const uint8_t *data = p_bytes.ptr();

	// Pass 1: 32-bit float scalar and vector types, the type of every value
	// defined in a function or as a constant, and where functions begin.
	struct VectorType {
		uint32_t component = 0;
		uint32_t count = 0;
	};
	struct Limits {
		uint32_t max = 0; // FLT_MAX
		uint32_t min = 0; // -FLT_MAX
	};
	HashSet<uint32_t> f32_types;
	HashMap<uint32_t, VectorType> vector_types;
	HashMap<uint32_t, uint32_t> value_types; // value id -> type id
	uint32_t first_function = 0;
	bool found = false;
	bool in_function = false;
	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op == OP_TYPE_FLOAT && wc >= 3 && read_word(data, len, pos + 2) == 32) {
			f32_types.insert(read_word(data, len, pos + 1));
		} else if (op == OP_TYPE_VECTOR && wc >= 4) {
			vector_types.insert(read_word(data, len, pos + 1), VectorType{ read_word(data, len, pos + 2), read_word(data, len, pos + 3) });
		} else if (op == OP_FUNCTION) {
			in_function = true;
			if (first_function == 0) {
				first_function = pos;
			}
		} else if (op == OP_FUNCTION_END) {
			in_function = false;
		}
		if (op == OP_IS_NAN || op == OP_IS_INF) {
			found = true;
		}
		// Instructions with a result type keep it in word 1 and the result in
		// word 2. Inside functions, skip the few that have neither.
		const bool is_constant = op >= OP_CONSTANT_TRUE && op <= OP_SPEC_CONSTANT_OP;
		const bool has_no_result = op == OP_STORE || op == OP_COPY_MEMORY || op == OP_COPY_MEMORY_SIZED || op == OP_ATOMIC_STORE ||
				op == OP_KILL || op == OP_RETURN || op == OP_RETURN_VALUE || op == OP_FUNCTION_END || op == OP_TERMINATE_INVOCATION ||
				(op >= 246 && op <= 251) || op == 255 || op == 8 || op == 317 || op == 99 || op == 224 || op == 225 || op == 218 || op == 219;
		if (wc >= 3 && (is_constant || (in_function && !has_no_result))) {
			value_types.insert(read_word(data, len, pos + 2), read_word(data, len, pos + 1));
		}
		pos += wc;
	}
	if (!found || first_function == 0) {
		return p_bytes;
	}

	uint32_t bound = read_word(data, len, 3);
	Vector<uint8_t> constants; // Inserted before the first function.
	HashMap<uint32_t, Limits> limits; // float type -> its FLT_MAX and -FLT_MAX constants
	auto limits_for = [&](uint32_t p_type) -> const Limits * {
		if (const Limits *existing = limits.getptr(p_type)) {
			return existing;
		}
		uint32_t scalar = p_type;
		uint32_t count = 1;
		if (const VectorType *vec = vector_types.getptr(p_type)) {
			scalar = vec->component;
			count = vec->count;
		}
		if (!f32_types.has(scalar)) {
			return nullptr;
		}
		const uint32_t max_id = bound++;
		const uint32_t min_id = bound++;
		for (int i = 0; i < 2; i++) {
			push_word(constants, (4u << 16) | OP_CONSTANT);
			push_word(constants, scalar);
			push_word(constants, i == 0 ? max_id : min_id);
			push_word(constants, i == 0 ? FLT_MAX_BITS : NEG_FLT_MAX_BITS);
		}
		Limits ids{ max_id, min_id };
		if (count > 1) {
			ids = Limits{ bound, bound + 1 };
			bound += 2;
			for (int i = 0; i < 2; i++) {
				push_word(constants, ((3u + count) << 16) | OP_CONSTANT_COMPOSITE);
				push_word(constants, p_type);
				push_word(constants, i == 0 ? ids.max : ids.min);
				for (uint32_t c = 0; c < count; c++) {
					push_word(constants, i == 0 ? max_id : min_id);
				}
			}
		}
		limits.insert(p_type, ids);
		return limits.getptr(p_type);
	};

	// Pass 2: rewrite. isnan(x) -> !(x == x); isinf(x) -> x > FLT_MAX || x < -FLT_MAX.
	Vector<uint8_t> body;
	pos = first_function;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (op == OP_IS_NAN && wc == 4) {
			push_word(body, (5u << 16) | OP_F_UNORD_NOT_EQUAL);
			push_word(body, read_word(data, len, pos + 1));
			push_word(body, read_word(data, len, pos + 2));
			push_word(body, read_word(data, len, pos + 3));
			push_word(body, read_word(data, len, pos + 3));
		} else if (op == OP_IS_INF && wc == 4) {
			const uint32_t result_type = read_word(data, len, pos + 1);
			const uint32_t result = read_word(data, len, pos + 2);
			const uint32_t x = read_word(data, len, pos + 3);
			const uint32_t *x_type = value_types.getptr(x);
			const Limits *ids = x_type ? limits_for(*x_type) : nullptr;
			if (ids) {
				const uint32_t above = bound++;
				const uint32_t below = bound++;
				const uint32_t compare[2][3] = { { OP_F_ORD_GREATER_THAN, above, ids->max }, { OP_F_ORD_LESS_THAN, below, ids->min } };
				for (const uint32_t *c : compare) {
					push_word(body, (5u << 16) | c[0]);
					push_word(body, result_type);
					push_word(body, c[1]);
					push_word(body, x);
					push_word(body, c[2]);
				}
				push_word(body, (5u << 16) | OP_LOGICAL_OR);
				push_word(body, result_type);
				push_word(body, result);
				push_word(body, above);
				push_word(body, below);
			} else {
				append_bytes(body, data, pos * 4, wc * 4); // Unknown operand type: leave it.
			}
		} else {
			append_bytes(body, data, pos * 4, wc * 4);
		}
		pos += wc;
	}

	Vector<uint8_t> out;
	append_bytes(out, data, 0, first_function * 4);
	memcpy(out.ptrw() + 12, &bound, 4);
	append_bytes(out, constants.ptr(), 0, constants.size());
	append_bytes(out, body.ptr(), 0, body.size());
	return out;
}

// ---- fix_nonfinite_literals ----

Vector<uint8_t> fix_nonfinite_literals(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	const uint8_t *data = p_bytes.ptr();

	// Pass 1: Find float type IDs and their widths.
	HashMap<uint32_t, uint32_t> float_types; // type_id -> width_in_bits
	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_TYPE_FLOAT && wc >= 3) {
			uint32_t id = read_word(data, len, pos + 1);
			uint32_t width = read_word(data, len, pos + 2);
			float_types.insert(id, width);
		}
		pos += wc;
	}

	if (float_types.is_empty()) {
		return p_bytes;
	}

	// Quick check: any non-finite constant?
	bool has_nonfinite = false;
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		if ((op == OP_CONSTANT || op == OP_SPEC_CONSTANT) && wc >= 4) {
			uint32_t type_id = read_word(data, len, pos + 1);
			const uint32_t *width = float_types.getptr(type_id);
			if (width) {
				if (*width == 32) {
					uint32_t bits = read_word(data, len, pos + 3);
					float f;
					memcpy(&f, &bits, 4);
					if (!std::isfinite(f)) {
						has_nonfinite = true;
						break;
					}
				} else if (*width == 64 && wc >= 5) {
					uint32_t lo = read_word(data, len, pos + 3);
					uint32_t hi = read_word(data, len, pos + 4);
					uint64_t bits64 = ((uint64_t)hi << 32) | lo;
					double d;
					memcpy(&d, &bits64, 8);
					if (!std::isfinite(d)) {
						has_nonfinite = true;
						break;
					}
				}
			}
		}
		pos += wc;
	}

	if (!has_nonfinite) {
		return p_bytes;
	}

	// In-place rewrite: replace non-finite float constants with FLT_MAX/MIN.
	Vector<uint8_t> out = p_bytes;
	uint8_t *out_data = out.ptrw();

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(out_data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		if ((op == OP_CONSTANT || op == OP_SPEC_CONSTANT) && wc >= 4) {
			uint32_t type_id = read_word(out_data, len, pos + 1);
			const uint32_t *width = float_types.getptr(type_id);
			if (width) {
				if (*width == 32) {
					uint32_t off = (pos + 3) * 4;
					uint32_t bits;
					memcpy(&bits, out_data + off, 4);
					float f;
					memcpy(&f, &bits, 4);
					if (!std::isfinite(f)) {
						float replacement = std::signbit(f) ? -FLT_MAX : FLT_MAX;
						memcpy(out_data + off, &replacement, 4);
					}
				} else if (*width == 64 && wc >= 5) {
					uint32_t off = (pos + 3) * 4;
					double d;
					memcpy(&d, out_data + off, 8);
					if (!std::isfinite(d)) {
						double replacement = std::signbit(d) ? -DBL_MAX : DBL_MAX;
						memcpy(out_data + off, &replacement, 8);
					}
				}
			}
		}
		pos += wc;
	}

	return out;
}

// ---- collect_id_operand_words ----
//
// The word positions of every id operand in the module, from the SPIR-V
// grammar, so that id remapping never touches a literal.

static bool collect_id_operand_words(const Vector<uint8_t> &p_bytes, HashSet<uint32_t> &r_words) {
	struct Ctx {
		const uint32_t *base;
		HashSet<uint32_t> *words;
	} ctx = { (const uint32_t *)p_bytes.ptr(), &r_words };
	spv_context context = spvContextCreate(SPV_ENV_VULKAN_1_2);
	const spv_result_t result = spvBinaryParse(
			context, &ctx, ctx.base, (size_t)(p_bytes.size() / 4), nullptr,
			[](void *p_user, const spv_parsed_instruction_t *p_inst) -> spv_result_t {
				Ctx *c = (Ctx *)p_user;
				const uint32_t start = (uint32_t)(p_inst->words - c->base);
				for (uint16_t i = 0; i < p_inst->num_operands; i++) {
					switch (p_inst->operands[i].type) {
						case SPV_OPERAND_TYPE_ID:
						case SPV_OPERAND_TYPE_TYPE_ID:
						case SPV_OPERAND_TYPE_RESULT_ID:
						case SPV_OPERAND_TYPE_SCOPE_ID:
						case SPV_OPERAND_TYPE_MEMORY_SEMANTICS_ID:
							c->words->insert(start + p_inst->operands[i].offset);
							break;
						default:
							break;
					}
				}
				return SPV_SUCCESS;
			},
			nullptr);
	spvContextDestroy(context);
	if (result != SPV_SUCCESS) {
		fprintf(stderr, "WebGPU: SPIR-V could not be parsed for id remapping (%d).\n", (int)result);
		return false;
	}
	return true;
}

// ---- expand_texture_arrays ----
//
// flatten_binding_arrays below turns `tex[i]` into `tex`, so every element
// reads element 0 (SDFGI cascades, VoxelGI instances, lightmaps). Here texture
// arrays become one variable per element first, using two SPIRV-Tools passes:
// ReplaceDescArrayAccessUsingVarIndex turns a dynamic index into a switch with
// a constant index per case, and DescriptorArrayScalarReplacement gives element
// k its own variable at binding + k. Godot's bindings are doubled and packed,
// so binding + k would collide: the arrays move to array_element_binding(b, 0)
// for the passes and element 0 moves back to b afterwards. Handle arrays that
// are not expanded lose their descriptor decorations during the passes (the
// passes would expand them too) and get them back afterwards.

static uint32_t texture_budget = DEFAULT_TEXTURE_BUDGET;

void set_texture_budget(uint32_t p_budget) {
	texture_budget = std::min<uint32_t>(p_budget, DEFAULT_TEXTURE_BUDGET);
}

uint32_t get_texture_budget() {
	return texture_budget;
}

static Vector<uint8_t> scalarize_descriptor_arrays(const Vector<uint8_t> &p_bytes, std::string &r_error) {
	std::vector<uint32_t> words((size_t)(p_bytes.size() / 4));
	memcpy(words.data(), p_bytes.ptr(), (size_t)p_bytes.size());
	spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_2);
	optimizer.SetMessageConsumer([&r_error](spv_message_level_t p_level, const char *, const spv_position_t &, const char *p_message) {
		if (p_level <= SPV_MSG_ERROR && r_error.empty() && p_message) {
			r_error = p_message;
		}
	});
	optimizer.RegisterPass(spvtools::CreateReplaceDescArrayAccessUsingVarIndexPass());
	// The old dynamic-index access chains stay behind unused; scalar replacement rejects them.
	optimizer.RegisterPass(spvtools::CreateAggressiveDCEPass(true, true));
	optimizer.RegisterPass(spvtools::CreateDescriptorArrayScalarReplacementPass());
	std::vector<uint32_t> result;
	spvtools::ValidatorOptions validator_options;
	if (!optimizer.Run(words.data(), words.size(), &result, validator_options, /*skip_validation=*/true)) {
		return Vector<uint8_t>();
	}
	Vector<uint8_t> out;
	out.resize((int64_t)(result.size() * 4));
	memcpy(out.ptrw(), result.data(), result.size() * 4);
	return out;
}

Vector<uint8_t> expand_texture_arrays(const Vector<uint8_t> &p_bytes, uint32_t p_texture_budget) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);
	if (total_words < 5) {
		return p_bytes;
	}

	HashSet<uint32_t> handle_types;
	HashSet<uint32_t> textures; // OpTypeImage with Sampled == 1.
	HashMap<uint32_t, uint32_t> constants; // id -> 32-bit value
	HashMap<uint32_t, uint32_t> constant_types; // id -> int type
	struct ArrayType {
		uint32_t elem = 0;
		uint32_t length_id = 0;
		uint32_t length = 0;
		uint32_t expand = 0; // Elements kept; below 2 = not expanded.
		uint32_t vars = 0;
	};
	HashMap<uint32_t, ArrayType> arrays; // handle arrays
	HashMap<uint32_t, uint32_t> pointers; // UniformConstant pointer -> pointee
	struct Binding {
		uint32_t set = UINT32_MAX;
		uint32_t binding = UINT32_MAX;
	};
	HashMap<uint32_t, Binding> bindings;
	std::vector<uint32_t> handle_vars; // UniformConstant variables of handle or handle array type
	HashMap<uint32_t, uint32_t> var_types; // var -> pointee

	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		switch (op) {
			case OP_TYPE_IMAGE:
				if (wc >= 9) {
					handle_types.insert(read_word(data, len, pos + 1));
					if (read_word(data, len, pos + 7) == 1) {
						textures.insert(read_word(data, len, pos + 1));
					}
				}
				break;
			case OP_TYPE_SAMPLER:
			case OP_TYPE_SAMPLED_IMAGE:
				handle_types.insert(read_word(data, len, pos + 1));
				break;
			case OP_CONSTANT:
				if (wc == 4) {
					constant_types[read_word(data, len, pos + 2)] = read_word(data, len, pos + 1);
					constants[read_word(data, len, pos + 2)] = read_word(data, len, pos + 3);
				}
				break;
			case OP_TYPE_ARRAY:
				if (wc == 4 && handle_types.has(read_word(data, len, pos + 2))) {
					ArrayType at;
					at.elem = read_word(data, len, pos + 2);
					at.length_id = read_word(data, len, pos + 3);
					const uint32_t *n = constants.getptr(at.length_id);
					at.length = n ? *n : 0;
					arrays[read_word(data, len, pos + 1)] = at;
				}
				break;
			case OP_TYPE_POINTER:
				if (wc == 4 && read_word(data, len, pos + 2) == SC_UNIFORM_CONSTANT) {
					pointers[read_word(data, len, pos + 1)] = read_word(data, len, pos + 3);
				}
				break;
			case OP_VARIABLE:
				if (wc >= 4 && read_word(data, len, pos + 3) == SC_UNIFORM_CONSTANT) {
					const uint32_t *pointee = pointers.getptr(read_word(data, len, pos + 1));
					if (pointee && (handle_types.has(*pointee) || arrays.has(*pointee))) {
						handle_vars.push_back(read_word(data, len, pos + 2));
						var_types[read_word(data, len, pos + 2)] = *pointee;
					}
				}
				break;
			case OP_DECORATE:
				if (wc == 4) {
					const uint32_t deco = read_word(data, len, pos + 2);
					if (deco == DECO_BINDING) {
						bindings[read_word(data, len, pos + 1)].binding = read_word(data, len, pos + 3);
					} else if (deco == DECO_DESCRIPTOR_SET) {
						bindings[read_word(data, len, pos + 1)].set = read_word(data, len, pos + 3);
					}
				}
				break;
			default:
				break;
		}
		pos += wc;
	}

	// Pick the texture arrays to expand and count the textures already used.
	uint32_t used = 0;
	uint32_t wanted = 0;
	HashSet<uint32_t> expand_vars;
	for (uint32_t var : handle_vars) {
		const uint32_t type = var_types[var];
		if (textures.has(type)) {
			used++;
			continue;
		}
		ArrayType *at = arrays.getptr(type);
		if (!at || !textures.has(at->elem)) {
			continue;
		}
		used++; // Element 0.
		const Binding *b = bindings.getptr(var);
		if (!b || b->set == UINT32_MAX || b->binding == UINT32_MAX || (b->binding % 2) != 0 || at->length < 2 ||
				array_element_binding(b->binding, ARRAY_ELEMENTS_MAX - 1) >= 1000) {
			continue;
		}
		expand_vars.insert(var);
		at->vars++;
		wanted += std::min<uint32_t>(at->length, ARRAY_ELEMENTS_MAX) - 1;
	}
	if (expand_vars.is_empty()) {
		return p_bytes;
	}
	const uint32_t room = p_texture_budget > used ? p_texture_budget - used : 0;
	HashSet<uint32_t> kept_vars;
	for (uint32_t var : handle_vars) {
		if (!expand_vars.has(var)) {
			continue;
		}
		ArrayType &at = arrays[var_types[var]];
		const uint32_t full = std::min<uint32_t>(at.length, ARRAY_ELEMENTS_MAX);
		at.expand = wanted <= room ? full : 1 + (full - 1) * room / wanted;
		if (at.expand >= 2) {
			kept_vars.insert(var);
		}
	}
	expand_vars = kept_vars;
	if (expand_vars.is_empty()) {
		return p_bytes;
	}

	// Rewrite: shorter array lengths, moved bindings, and no descriptor
	// decorations on the handle arrays that stay single.
	uint32_t bound = read_word(data, len, 3);
	Vector<uint8_t> out;
	uint32_t copy_from = 0;
	pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (op == OP_TYPE_ARRAY && wc == 4) {
			const ArrayType *at = arrays.getptr(read_word(data, len, pos + 1));
			if (at && at->expand >= 2 && at->expand != at->length && constant_types.has(at->length_id)) {
				append_bytes(out, data, (int64_t)copy_from * 4, (int64_t)(pos - copy_from) * 4);
				const uint32_t length_id = bound++;
				push_word(out, (4u << 16) | OP_CONSTANT);
				push_word(out, constant_types[at->length_id]);
				push_word(out, length_id);
				push_word(out, at->expand);
				append_bytes(out, data, (int64_t)pos * 4, 12);
				push_word(out, length_id);
				pos += wc;
				copy_from = pos;
				continue;
			}
		}
		if (op == OP_DECORATE && wc == 4) {
			const uint32_t target = read_word(data, len, pos + 1);
			const uint32_t deco = read_word(data, len, pos + 2);
			if ((deco == DECO_BINDING || deco == DECO_DESCRIPTOR_SET) && var_types.has(target) && arrays.has(var_types[target])) {
				if (!expand_vars.has(target)) {
					append_bytes(out, data, (int64_t)copy_from * 4, (int64_t)(pos - copy_from) * 4);
					pos += wc;
					copy_from = pos;
					continue;
				}
				if (deco == DECO_BINDING) {
					append_bytes(out, data, (int64_t)copy_from * 4, (int64_t)(pos - copy_from + 3) * 4);
					push_word(out, array_element_binding(read_word(data, len, pos + 3), 0));
					pos += wc;
					copy_from = pos;
					continue;
				}
			}
		}
		pos += wc;
	}
	append_bytes(out, data, (int64_t)copy_from * 4, (int64_t)(pos - copy_from) * 4);
	((uint32_t *)out.ptrw())[3] = bound;

	std::string error;
	Vector<uint8_t> split = scalarize_descriptor_arrays(out, error);
	if (split.is_empty()) {
		fprintf(stderr, "WebGPU: expand_texture_arrays: SPIRV-Tools passes failed (%s); texture arrays read element 0.\n", error.c_str());
		return p_bytes;
	}

	// Element 0 back to the array's binding; the stripped decorations back on
	// the arrays that stay single (before the first OpDecorate).
	const uint8_t *sdata = split.ptr();
	const int64_t slen = split.size();
	const uint32_t swords = (uint32_t)(slen / 4);
	Vector<uint8_t> result;
	copy_from = 0;
	bool restored = false;
	pos = 5;
	while (pos < swords) {
		const uint32_t w0 = read_word(sdata, slen, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > swords) {
			return p_bytes;
		}
		if (op == OP_DECORATE && !restored) {
			append_bytes(result, sdata, (int64_t)copy_from * 4, (int64_t)(pos - copy_from) * 4);
			copy_from = pos;
			restored = true;
			for (uint32_t var : handle_vars) {
				if (!arrays.has(var_types[var]) || expand_vars.has(var) || !bindings.has(var)) {
					continue;
				}
				const Binding &b = bindings[var];
				if (b.set != UINT32_MAX) {
					push_word(result, (4u << 16) | OP_DECORATE);
					push_word(result, var);
					push_word(result, DECO_DESCRIPTOR_SET);
					push_word(result, b.set);
				}
				if (b.binding != UINT32_MAX) {
					push_word(result, (4u << 16) | OP_DECORATE);
					push_word(result, var);
					push_word(result, DECO_BINDING);
					push_word(result, b.binding);
				}
			}
		}
		if (op == OP_DECORATE && wc == 4 && read_word(sdata, slen, pos + 2) == DECO_BINDING) {
			const uint32_t value = read_word(sdata, slen, pos + 3);
			if (value >= ARRAY_ELEMENT_BINDING_BASE && (value - ARRAY_ELEMENT_BINDING_BASE) % ARRAY_ELEMENTS_MAX == 0) {
				append_bytes(result, sdata, (int64_t)copy_from * 4, (int64_t)(pos - copy_from + 3) * 4);
				push_word(result, (value - ARRAY_ELEMENT_BINDING_BASE) / ARRAY_ELEMENTS_MAX * 2);
				pos += wc;
				copy_from = pos;
				continue;
			}
		}
		pos += wc;
	}
	if (!restored) {
		return p_bytes;
	}
	append_bytes(result, sdata, (int64_t)copy_from * 4, (int64_t)(pos - copy_from) * 4);
	return result;
}

// ---- flatten_binding_arrays ----
//
// Tint rejects OpTypeArray/OpTypeRuntimeArray of handle types (image, sampler,
// sampled_image) regardless of array size. We must fully eliminate these array
// types from SPIR-V and replace them with scalar element types.
//
// Strategy: build a map of array_type_id → element_type_id, then do a
// comprehensive ID replacement across all instructions. Every operand word
// that matches an array type ID gets replaced with the element type ID.
// Then the OpTypeArray instruction itself is stripped (the ID is no longer
// referenced anywhere). OpAccessChain into handle array variables becomes
// a direct variable reference.
//
// Only id operands are replaced (see collect_id_operand_words).

Vector<uint8_t> flatten_binding_arrays(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	if (total_words < 5) {
		return p_bytes;
	}

	// Pass 1: Collect handle types and find arrays of handles.
	HashSet<uint32_t> handle_types;
	HashMap<uint32_t, uint32_t> array_to_elem; // array_type_id → element_type_id

	uint32_t pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		switch (op) {
			case OP_TYPE_IMAGE:
			case OP_TYPE_SAMPLER:
			case OP_TYPE_SAMPLED_IMAGE: {
				if (wc >= 2) {
					handle_types.insert(read_word(data, len, pos + 1));
				}
			} break;

			case OP_TYPE_ARRAY: {
				if (wc >= 4) {
					uint32_t result_id = read_word(data, len, pos + 1);
					uint32_t elem_type = read_word(data, len, pos + 2);
					if (handle_types.has(elem_type)) {
						array_to_elem.insert(result_id, elem_type);
					}
				}
			} break;

			case OP_TYPE_RUNTIME_ARRAY: {
				if (wc >= 3) {
					uint32_t result_id = read_word(data, len, pos + 1);
					uint32_t elem_type = read_word(data, len, pos + 2);
					if (handle_types.has(elem_type)) {
						array_to_elem.insert(result_id, elem_type);
					}
				}
			} break;

			default:
				break;
		}
		pos += wc;
	}

	if (array_to_elem.is_empty()) {
		return p_bytes;
	}

	// Pass 2: Identify pointer types for handle arrays and handle array variables,
	// needed to detect OpAccessChain targets.
	// Also collect ALL OpTypePointer for deduplication after array→elem replacement.
	HashSet<uint32_t> handle_array_ptr_types;
	HashSet<uint32_t> handle_array_vars;
	HashMap<uint32_t, uint32_t> ac_to_var; // access_chain_result → variable_id

	// For pointer type dedup: collect (storage_class, base_type) → first_ptr_id.
	// After array→elem replacement, two OpTypePointer can become identical
	// (same sc + same base type but different IDs). SPIR-V validates types by ID,
	// so we must remap duplicates to a single canonical ID.
	struct PtrTypeInfo {
		uint32_t ptr_id;
		uint32_t storage_class;
		uint32_t base_type;
	};
	Vector<PtrTypeInfo> all_ptr_types;

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_TYPE_POINTER && wc >= 4) {
			uint32_t ptr_id = read_word(data, len, pos + 1);
			uint32_t sc = read_word(data, len, pos + 2);
			uint32_t base_type = read_word(data, len, pos + 3);
			all_ptr_types.push_back({ ptr_id, sc, base_type });
			if (array_to_elem.has(base_type)) {
				handle_array_ptr_types.insert(ptr_id);
			}
		}
		if (op == OP_VARIABLE && wc >= 4) {
			uint32_t type_id = read_word(data, len, pos + 1);
			if (handle_array_ptr_types.has(type_id)) {
				handle_array_vars.insert(read_word(data, len, pos + 2));
			}
		}
		pos += wc;
	}

	// Pointer type deduplication: after array_to_elem replacement, some
	// OpTypePointer instructions will point to the same (sc, base_type).
	// Find these duplicates and remap them to a single canonical ID.
	HashMap<uint32_t, uint32_t> ptr_remap; // duplicate_ptr_id → canonical_ptr_id
	HashSet<uint32_t> strip_ptr_ids; // duplicate OpTypePointer to remove
	{
		// Build effective (sc, base_type) for each pointer type after replacement.
		// Key: (sc << 32 | effective_base_type) → first ptr_id seen (canonical).
		HashMap<uint64_t, uint32_t> sc_base_to_canonical;
		for (int i = 0; i < all_ptr_types.size(); i++) {
			const PtrTypeInfo &info = all_ptr_types[i];
			// Compute effective base type after array→elem replacement.
			uint32_t effective_base = info.base_type;
			const uint32_t *elem = array_to_elem.getptr(effective_base);
			if (elem) {
				effective_base = *elem;
			}
			uint64_t key = ((uint64_t)info.storage_class << 32) | effective_base;
			uint32_t *canonical = sc_base_to_canonical.getptr(key);
			if (canonical) {
				// This pointer type is a duplicate. Remap to canonical.
				ptr_remap.insert(info.ptr_id, *canonical);
				strip_ptr_ids.insert(info.ptr_id);
			} else {
				sc_base_to_canonical.insert(key, info.ptr_id);
			}
		}
	}

	// Pass 3: Find OpAccessChain/OpInBoundsAccessChain on handle array vars.
	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 5) {
			uint32_t result_id = read_word(data, len, pos + 2);
			uint32_t base_id = read_word(data, len, pos + 3);
			if (handle_array_vars.has(base_id)) {
				ac_to_var.insert(result_id, base_id);
			}
		}
		pos += wc;
	}

	HashSet<uint32_t> id_words;
	if (!collect_id_operand_words(p_bytes, id_words)) {
		return p_bytes;
	}

	// Pass 4: Rewrite the SPIR-V.
	// - Strip OpTypeArray/OpTypeRuntimeArray for handle types.
	// - Strip duplicate OpTypePointer (from pointer dedup).
	// - Strip OpAccessChain for handle array vars.
	// - In all other instructions, replace array type IDs with element type IDs,
	//   access chain results with the underlying variable ID,
	//   and duplicate pointer type IDs with canonical IDs.
	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20); // Copy header.

	pos = 5;
	while (pos < total_words) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		// Strip OpTypeArray/OpTypeRuntimeArray for handle types.
		if ((op == OP_TYPE_ARRAY || op == OP_TYPE_RUNTIME_ARRAY) && wc >= 3) {
			uint32_t type_id = read_word(data, len, pos + 1);
			if (array_to_elem.has(type_id)) {
				pos += wc;
				continue;
			}
		}

		// Strip duplicate OpTypePointer instructions (pointer dedup).
		if (op == OP_TYPE_POINTER && wc >= 4) {
			uint32_t ptr_id = read_word(data, len, pos + 1);
			if (strip_ptr_ids.has(ptr_id)) {
				pos += wc;
				continue;
			}
		}

		// Strip OpAccessChain/OpInBoundsAccessChain for handle array vars.
		if ((op == OP_ACCESS_CHAIN || op == OP_IN_BOUNDS_ACCESS_CHAIN) && wc >= 5) {
			uint32_t result_id = read_word(data, len, pos + 2);
			if (ac_to_var.has(result_id)) {
				pos += wc;
				continue;
			}
		}

		// Only id operands are replaced: a literal (a member index, an
		// OpConstant value, a decoration number, a string) can equal a
		// remapped id.
		bool needs_rewrite = false;
		for (uint32_t i = 1; i < wc; i++) {
			const uint32_t word = read_word(data, len, pos + i);
			if (id_words.has(pos + i) && (array_to_elem.has(word) || ac_to_var.has(word) || ptr_remap.has(word))) {
				needs_rewrite = true;
				break;
			}
		}

		if (needs_rewrite) {
			push_word(out, w0);
			for (uint32_t i = 1; i < wc; i++) {
				uint32_t word = read_word(data, len, pos + i);
				if (id_words.has(pos + i)) {
					if (const uint32_t *elem = array_to_elem.getptr(word)) {
						word = *elem; // Array type -> element type.
					} else if (const uint32_t *var = ac_to_var.getptr(word)) {
						word = *var; // Access chain result -> variable.
					} else if (const uint32_t *canonical = ptr_remap.getptr(word)) {
						word = *canonical; // Duplicate pointer type -> canonical.
					}
				}
				push_word(out, word);
			}
		} else {
			append_bytes(out, data, pos * 4, wc * 4);
		}

		pos += wc;
	}

	return out;
}

// ---- infer_readonly_storage ----

Vector<uint8_t> infer_readonly_storage(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	int64_t len = p_bytes.size();
	if (len < 20 || (len % 4) != 0) {
		return p_bytes;
	}
	uint32_t nwords = (uint32_t)(len / 4);

	// Pass 1: Collect all OpVariable with StorageBuffer storage class (12).
	HashSet<uint32_t> storage_vars;
	{
		uint32_t pos = 5;
		while (pos < nwords) {
			uint32_t word0 = read_word(data, len, pos);
			uint32_t wc = (word0 >> 16) & 0xFFFF;
			uint16_t op = word0 & 0xFFFF;
			if (wc == 0 || pos + wc > nwords) {
				break;
			}
			if (op == OP_VARIABLE && wc >= 4) {
				uint32_t result_id = read_word(data, len, pos + 2);
				uint32_t storage_class = read_word(data, len, pos + 3);
				if (storage_class == SC_STORAGE_BUFFER) {
					storage_vars.insert(result_id);
				}
			}
			pos += wc;
		}
	}

	if (storage_vars.is_empty()) {
		return p_bytes;
	}

	// Pass 2: Track which storage vars are written to.
	// Uses pointer-to-root mapping for access chain chaining.
	// Multiple iterations handle nested access chains.
	HashMap<uint32_t, uint32_t> ptr_to_root;
	HashSet<uint32_t> written_vars;

	for (int iter = 0; iter < 3; iter++) {
		uint32_t pos = 5;
		while (pos < nwords) {
			uint32_t word0 = read_word(data, len, pos);
			uint32_t wc = (word0 >> 16) & 0xFFFF;
			uint16_t op = word0 & 0xFFFF;
			if (wc == 0 || pos + wc > nwords) {
				break;
			}

			switch (op) {
				// OpAccessChain / OpInBoundsAccessChain: result_type result_id base indices...
				case OP_ACCESS_CHAIN:
				case OP_IN_BOUNDS_ACCESS_CHAIN: {
					if (wc >= 4) {
						uint32_t result_id = read_word(data, len, pos + 2);
						uint32_t base_id = read_word(data, len, pos + 3);
						if (storage_vars.has(base_id)) {
							ptr_to_root.insert(result_id, base_id);
						} else {
							const uint32_t *root = ptr_to_root.getptr(base_id);
							if (root) {
								ptr_to_root.insert(result_id, *root);
							}
						}
					}
				} break;

				// OpPtrAccessChain / OpInBoundsPtrAccessChain: result_type result_id base element indices...
				case OP_PTR_ACCESS_CHAIN:
				case OP_IN_BOUNDS_PTR_ACCESS_CHAIN: {
					if (wc >= 5) {
						uint32_t result_id = read_word(data, len, pos + 2);
						uint32_t base_id = read_word(data, len, pos + 3);
						if (storage_vars.has(base_id)) {
							ptr_to_root.insert(result_id, base_id);
						} else {
							const uint32_t *root = ptr_to_root.getptr(base_id);
							if (root) {
								ptr_to_root.insert(result_id, *root);
							}
						}
					}
				} break;

				// OpStore: pointer value [memory_access]
				case OP_STORE: {
					if (wc >= 3) {
						uint32_t ptr_id = read_word(data, len, pos + 1);
						if (storage_vars.has(ptr_id)) {
							written_vars.insert(ptr_id);
						} else {
							const uint32_t *root = ptr_to_root.getptr(ptr_id);
							if (root) {
								written_vars.insert(*root);
							}
						}
					}
				} break;

				// OpAtomicStore: pointer scope semantics value
				case OP_ATOMIC_STORE: {
					if (wc >= 5) {
						uint32_t ptr_id = read_word(data, len, pos + 1);
						if (storage_vars.has(ptr_id)) {
							written_vars.insert(ptr_id);
						} else {
							const uint32_t *root = ptr_to_root.getptr(ptr_id);
							if (root) {
								written_vars.insert(*root);
							}
						}
					}
				} break;

				// OpCopyMemory / OpCopyMemorySized: target is at pos+1
				case OP_COPY_MEMORY:
				case OP_COPY_MEMORY_SIZED: {
					if (wc >= 3) {
						uint32_t ptr_id = read_word(data, len, pos + 1);
						if (storage_vars.has(ptr_id)) {
							written_vars.insert(ptr_id);
						} else {
							const uint32_t *root = ptr_to_root.getptr(ptr_id);
							if (root) {
								written_vars.insert(*root);
							}
						}
					}
				} break;

				// OpFunctionCall: result_type result_id function arg0 arg1 ...
				// Conservatively mark any storage var passed as argument as writable.
				case OP_FUNCTION_CALL: {
					if (wc >= 4) {
						for (uint32_t arg_pos = pos + 4; arg_pos < pos + wc; arg_pos++) {
							uint32_t arg_id = read_word(data, len, arg_pos);
							if (storage_vars.has(arg_id)) {
								written_vars.insert(arg_id);
							} else {
								const uint32_t *root = ptr_to_root.getptr(arg_id);
								if (root) {
									written_vars.insert(*root);
								}
							}
						}
					}
				} break;

				default: {
					// OpAtomicExchange(229) through OpAtomicXor(242):
					// result_type result_id pointer scope ... — pointer at pos+3
					if (op >= 229 && op <= 242 && wc >= 6) {
						uint32_t ptr_id = read_word(data, len, pos + 3);
						if (storage_vars.has(ptr_id)) {
							written_vars.insert(ptr_id);
						} else {
							const uint32_t *root = ptr_to_root.getptr(ptr_id);
							if (root) {
								written_vars.insert(*root);
							}
						}
					}
				} break;
			}

			pos += wc;
		}
	}

	// Pass 3: Find storage vars that already have NonWritable decoration.
	HashSet<uint32_t> already_nonwritable;
	{
		uint32_t pos = 5;
		while (pos < nwords) {
			uint32_t word0 = read_word(data, len, pos);
			uint32_t wc = (word0 >> 16) & 0xFFFF;
			uint16_t op = word0 & 0xFFFF;
			if (wc == 0 || pos + wc > nwords) {
				break;
			}
			if (op == OP_DECORATE && wc >= 3) {
				uint32_t target = read_word(data, len, pos + 1);
				uint32_t deco = read_word(data, len, pos + 2);
				if (deco == DECO_NON_WRITABLE) {
					already_nonwritable.insert(target);
				}
			}
			pos += wc;
		}
	}

	// Determine which vars need NonWritable added.
	Vector<uint32_t> to_add;
	for (const uint32_t &var_id : storage_vars) {
		if (!written_vars.has(var_id) && !already_nonwritable.has(var_id)) {
			to_add.push_back(var_id);
		}
	}

	if (to_add.is_empty()) {
		return p_bytes;
	}

	// Build output: insert OpDecorate NonWritable before first annotation.
	Vector<uint8_t> out;
	out.resize(0);
	append_bytes(out, data, 0, 20); // Copy header.

	bool inserted = false;
	uint32_t pos = 5;
	while (pos < nwords) {
		uint32_t word0 = read_word(data, len, pos);
		uint32_t wc = (word0 >> 16) & 0xFFFF;
		uint16_t op = word0 & 0xFFFF;
		if (wc == 0) {
			break;
		}
		if (pos + wc > nwords) {
			append_bytes(out, data, pos * 4, len - pos * 4);
			break;
		}

		if (!inserted && (op == OP_DECORATE || op == OP_MEMBER_DECORATE || op == OP_DECORATION_GROUP)) {
			for (int64_t i = 0; i < to_add.size(); i++) {
				push_word(out, (3u << 16) | OP_DECORATE);
				push_word(out, to_add[i]);
				push_word(out, DECO_NON_WRITABLE);
			}
			inserted = true;
		}

		append_bytes(out, data, pos * 4, wc * 4);
		pos += wc;
	}

	if (!inserted) {
		// Fallback: append at end.
		for (int64_t i = 0; i < to_add.size(); i++) {
			push_word(out, (3u << 16) | OP_DECORATE);
			push_word(out, to_add[i]);
			push_word(out, DECO_NON_WRITABLE);
		}
	}

	return out;
}

// ---- initialize_local_arrays ----

Vector<uint8_t> initialize_local_arrays(const Vector<uint8_t> &p_bytes) {
	static constexpr uint16_t OP_CONSTANT_NULL = 46;
	static constexpr uint16_t OP_LABEL = 248;
	static constexpr uint32_t SC_FUNCTION = 7;

	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);
	if (total_words < 5) {
		return p_bytes;
	}

	HashSet<uint32_t> array_types;
	HashSet<uint32_t> array_pointer_types;
	HashSet<uint32_t> constants;
	// Candidate variable id -> word position of its OpVariable; ids already
	// used once are in `used`.
	HashMap<uint32_t, uint32_t> candidates;
	HashSet<uint32_t> used;
	// Variable position -> constant id to initialize it with.
	HashMap<uint32_t, uint32_t> rewrites;
	HashSet<uint32_t> store_positions;
	int labels_in_function = 0;

	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op == OP_TYPE_ARRAY && wc >= 2) {
			array_types.insert(read_word(data, len, pos + 1));
		} else if (op == OP_TYPE_POINTER && wc == 4 && read_word(data, len, pos + 2) == SC_FUNCTION && array_types.has(read_word(data, len, pos + 3))) {
			array_pointer_types.insert(read_word(data, len, pos + 1));
		} else if ((op == OP_CONSTANT_COMPOSITE || op == OP_CONSTANT_NULL) && wc >= 3) {
			constants.insert(read_word(data, len, pos + 2));
		} else if (op == OP_FUNCTION) {
			labels_in_function = 0;
			candidates.clear();
			used.clear();
		} else if (op == OP_LABEL) {
			labels_in_function++;
		} else if (op == OP_VARIABLE && wc == 4 && read_word(data, len, pos + 3) == SC_FUNCTION && array_pointer_types.has(read_word(data, len, pos + 1))) {
			candidates.insert(read_word(data, len, pos + 2), pos);
		} else if (!candidates.is_empty()) {
			// Any other mention of a candidate ends its candidacy; the first
			// one may be the store we want.
			for (uint32_t i = 1; i < wc; i++) {
				const uint32_t id = read_word(data, len, pos + i);
				const uint32_t *var_pos = candidates.getptr(id);
				if (!var_pos || used.has(id)) {
					continue;
				}
				if (op == OP_STORE && wc == 3 && i == 1 && labels_in_function == 1 && constants.has(read_word(data, len, pos + 2))) {
					rewrites.insert(*var_pos, read_word(data, len, pos + 2));
					store_positions.insert(pos);
				}
				used.insert(id);
			}
		}
		pos += wc;
	}

	if (rewrites.is_empty()) {
		return p_bytes;
	}

	Vector<uint8_t> out;
	out.resize(len);
	out.resize(0);
	append_bytes(out, data, 0, 5 * 4);
	pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint32_t *init = rewrites.getptr(pos);
		if (init) {
			// OpVariable %type %id Function -> OpVariable %type %id Function %constant
			push_word(out, (5u << 16) | (w0 & 0xFFFF));
			append_bytes(out, data, (int64_t)(pos + 1) * 4, 3 * 4);
			push_word(out, *init);
		} else if (!store_positions.has(pos)) {
			append_bytes(out, data, (int64_t)pos * 4, (int64_t)wc * 4);
		}
		pos += wc;
	}
	return out;
}

// ---- strip_writeonly_storage_decoration ----

Vector<uint8_t> strip_writeonly_storage_decoration(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	if (len < 20 || (len % 4) != 0) {
		return p_bytes;
	}
	const uint32_t nwords = (uint32_t)(len / 4);
	static constexpr uint32_t DECO_NON_READABLE = 25;

	// Pass 1: collect all OpVariable with StorageBuffer storage class (12).
	// NonReadable is left untouched on anything else (e.g. write-only
	// storage images, which WGSL supports fine).
	HashSet<uint32_t> storage_vars;
	{
		uint32_t pos = 5;
		while (pos < nwords) {
			uint32_t w0 = read_word(data, len, pos);
			uint32_t wc = (w0 >> 16);
			uint16_t op = (uint16_t)(w0 & 0xFFFF);
			if (wc == 0 || pos + wc > nwords) {
				break;
			}
			if (op == OP_VARIABLE && wc >= 4) {
				uint32_t result_id = read_word(data, len, pos + 2);
				uint32_t storage_class = read_word(data, len, pos + 3);
				if (storage_class == SC_STORAGE_BUFFER) {
					storage_vars.insert(result_id);
				}
			}
			pos += wc;
		}
	}

	if (storage_vars.is_empty()) {
		return p_bytes;
	}

	// Pass 2: quick scan for any NonReadable decoration on a storage buffer var.
	bool found = false;
	{
		uint32_t pos = 5;
		while (pos < nwords) {
			uint32_t w0 = read_word(data, len, pos);
			uint32_t wc = (w0 >> 16);
			uint16_t op = (uint16_t)(w0 & 0xFFFF);
			if (wc == 0 || pos + wc > nwords) {
				break;
			}
			if (op == OP_DECORATE && wc >= 3 && read_word(data, len, pos + 2) == DECO_NON_READABLE &&
					storage_vars.has(read_word(data, len, pos + 1))) {
				found = true;
				break;
			}
			pos += wc;
		}
	}

	if (!found) {
		return p_bytes;
	}

	// Pass 3: strip those specific OpDecorate instructions.
	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20);

	uint32_t pos = 5;
	while (pos < nwords) {
		uint32_t w0 = read_word(data, len, pos);
		uint32_t wc = (w0 >> 16);
		uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > nwords) {
			append_bytes(out, data, pos * 4, len - pos * 4);
			break;
		}

		if (op == OP_DECORATE && wc >= 3 && read_word(data, len, pos + 2) == DECO_NON_READABLE &&
				storage_vars.has(read_word(data, len, pos + 1))) {
			pos += wc;
			continue;
		}

		append_bytes(out, data, pos * 4, wc * 4);
		pos += wc;
	}

	return out;
}

// ---- inline_opaque_functions ----

// Collect function signatures that take or return an opaque type, matching
// InlineOpaquePass::IsOpaqueType for types declared in dependency order.
static bool collect_opaque_function_types(const std::vector<uint32_t> &p_words, HashSet<uint32_t> &r_opaque_types, bool &r_has_forward_pointer) {
	static constexpr uint16_t OP_TYPE_STRUCT = 30;
	static constexpr uint16_t OP_TYPE_FORWARD_POINTER = 39;
	HashSet<uint32_t> opaque;
	for (size_t pos = 5; pos < p_words.size();) {
		const uint32_t wc = p_words[pos] >> 16;
		const uint16_t op = (uint16_t)(p_words[pos] & 0xFFFF);
		if (wc == 0 || pos + wc > p_words.size()) {
			return false;
		}
		switch (op) {
			case OP_TYPE_IMAGE:
			case OP_TYPE_SAMPLER:
			case OP_TYPE_SAMPLED_IMAGE:
				if (wc < 2) {
					return false;
				}
				opaque.insert(p_words[pos + 1]);
				break;
			case OP_TYPE_FORWARD_POINTER:
				r_has_forward_pointer = true;
				break;
			case OP_TYPE_POINTER:
				if (wc == 4 && opaque.has(p_words[pos + 3])) {
					opaque.insert(p_words[pos + 1]);
				}
				break;
			case OP_TYPE_STRUCT:
				for (uint32_t i = 2; i < wc; i++) {
					if (opaque.has(p_words[pos + i])) {
						opaque.insert(p_words[pos + 1]);
						break;
					}
				}
				break;
			case OP_TYPE_FUNCTION:
				for (uint32_t i = 2; i < wc; i++) {
					if (opaque.has(p_words[pos + i])) {
						r_opaque_types.insert(p_words[pos + 1]);
						break;
					}
				}
				break;
			case OP_FUNCTION:
				return true; // All types come before the first function.
		}
		pos += wc;
	}
	return true;
}

static void restrict_inlining_to_opaque_functions(std::vector<uint32_t> &r_words, const HashSet<uint32_t> &p_opaque_types, HashMap<uint32_t, uint32_t> &r_controls) {
	static constexpr uint32_t FUNCTION_INLINE = 1;
	static constexpr uint32_t FUNCTION_DONT_INLINE = 2;
	for (size_t pos = 5; pos < r_words.size();) {
		const uint32_t wc = r_words[pos] >> 16;
		const uint16_t op = (uint16_t)(r_words[pos] & 0xFFFF);
		if (wc == 0 || pos + wc > r_words.size()) {
			return; // The optimizer still handles malformed input.
		}
		if (op == OP_FUNCTION && wc == 5 && !p_opaque_types.has(r_words[pos + 4])) {
			uint32_t &control = r_words[pos + 3];
			if ((control & FUNCTION_DONT_INLINE) == 0) {
				r_controls.insert(r_words[pos + 2], control);
				control = (control & ~FUNCTION_INLINE) | FUNCTION_DONT_INLINE;
			}
		}
		pos += wc;
	}
}

Vector<uint8_t> inline_opaque_functions(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	if (len < 20 || (len % 4) != 0) {
		return p_bytes;
	}

	const size_t word_count = (size_t)(len / 4);
	std::vector<uint32_t> words(word_count);
	memcpy(words.data(), p_bytes.ptr(), (size_t)len);
	HashSet<uint32_t> opaque_types;
	bool has_forward_pointer = false;
	const bool classified = collect_opaque_function_types(words, opaque_types, has_forward_pointer);
	if (classified && opaque_types.is_empty()) {
		return p_bytes;
	}

	// SPV_ENV_VULKAN_1_2 (SPIR-V up to 1.5) rather than SPV_ENV_VULKAN_1_0
	// (SPIR-V up to 1.0-1.3 depending on extensions): Godot's *internal*
	// glslang integration (used at actual engine runtime) emits SPIR-V 1.4,
	// which SPV_ENV_VULKAN_1_0's validator rejects outright -- silently
	// falling back to unmodified, un-inlined input below and reintroducing
	// the exact Tint ConvertUserCall crash this pass exists to prevent (see
	// webgpu_notes/TASKS.md Task 8.2). This only went unnoticed during
	// development because glslangValidator's CLI defaults to an older SPIR-V
	// version than Godot's own compiler settings request.
	spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_2);
	optimizer.SetMessageConsumer([](spv_message_level_t, const char *, const spv_position_t &, const char *) {});
	HashMap<uint32_t, uint32_t> original_controls;
	if (classified && !has_forward_pointer) {
		// A call's argument and result types match its callee's signature.
		// Both passes use the same inliner and visit calls in the same order.
		// Selecting callees up front avoids rebuilding def-use analysis after
		// each inline just to test the next call's operand types.
		restrict_inlining_to_opaque_functions(words, opaque_types, original_controls);
		optimizer.RegisterPass(spvtools::CreateInlineExhaustivePass());
	} else {
		optimizer.RegisterPass(spvtools::CreateInlineOpaquePass());
	}

	// Skip the optimizer's own re-validation entirely rather than just
	// picking a newer fixed target env: we already trust this is well-formed
	// output from Godot's own shader compiler, and this sidesteps the whole
	// class of "our hardcoded target env doesn't cover whatever SPIR-V
	// version Godot's glslang integration happens to emit" bugs for good,
	// including future version bumps we won't see coming.
	std::vector<uint32_t> result;
	spvtools::ValidatorOptions validator_options;
	if (!optimizer.Run(words.data(), words.size(), &result, validator_options, /*skip_validation=*/true)) {
		// Genuinely unexpected at this point (not a validation rejection --
		// those are skipped above). Warn loudly instead of silently falling
		// back: a silent no-op here means inlining didn't happen and the
		// Tint crash this pass exists to prevent can resurface invisibly.
		// fprintf rather than WARN_PRINT: this file is also compiled standalone
		// for tint_cli against shim core/templates/ headers with no error_macros.h.
		fprintf(stderr, "WebGPU: inline_opaque_functions: SPIRV-Tools optimizer pass failed; falling back to "
						 "un-inlined SPIR-V. Texture-parameter helper functions in this shader may crash Tint.\n");
		return p_bytes;
	}

	// The inliner retains function definitions and their result IDs.
	if (!original_controls.is_empty()) {
		for (size_t pos = 5; pos < result.size(); pos += result[pos] >> 16) {
			if ((result[pos] & 0xFFFF) == OP_FUNCTION) {
				const uint32_t *control = original_controls.getptr(result[pos + 2]);
				if (control) {
					result[pos + 3] = *control;
				}
			}
		}
	}

	Vector<uint8_t> out;
	out.resize((int64_t)(result.size() * 4));
	memcpy(out.ptrw(), result.data(), result.size() * 4);
	return out;
}

namespace {

// A sufficient liveness proof for ordinary shader modules. The grammar
// supplies the ID operands, so literals can never make a definition appear
// live. Follow only dependencies that ADCE follows itself, and fall back if
// any instruction or block cannot be proved live.
struct DeadResourceCheck {
	using Op = spv::Op;

	struct Instruction {
		const uint32_t *words;
		uint32_t operand;
		uint32_t block;
		uint32_t next_store = 0;
		bool live = false;
	};

	struct Block {
		uint32_t label = 0;
		uint32_t merge = 0;
		uint32_t end = 0;
		uint32_t function = 0;
		uint32_t parent = 0;
		uint32_t merge_block = 0;
		uint32_t successors_begin = 0;
		uint32_t successors_end = 0;
		bool reachable = false;
		bool visited = false;
	};

	std::vector<Instruction> instructions = { {} };
	std::vector<uint32_t> operands;
	std::vector<uint32_t> definitions;
	std::vector<uint32_t> first_blocks;
	std::vector<bool> has_calls;
	std::vector<bool> is_entry;
	std::vector<uint32_t> store_head;
	std::vector<uint32_t> store_last_function;
	std::vector<Block> blocks = { {} };
	std::vector<uint32_t> successors;
	std::vector<uint32_t> live;
	std::vector<uint32_t> reachable;
	std::vector<uint32_t> entries;
	std::vector<uint32_t> names_and_decorations;
	uint32_t current_block = 0;
	uint32_t current_function = 0;

	Op opcode(uint32_t p_inst) const {
		return (Op)(instructions[p_inst].words[0] & 0xffff);
	}

	void mark(uint32_t p_inst) {
		if (p_inst && !instructions[p_inst].live) {
			instructions[p_inst].live = true;
			live.push_back(p_inst);
		}
	}

	void reach(uint32_t p_block) {
		if (p_block && !blocks[p_block].reachable) {
			blocks[p_block].reachable = true;
			reachable.push_back(p_block);
		}
	}

	// ADCE follows loads and stores through these direct pointer chains.
	uint32_t base_variable(uint32_t p_pointer) const {
		for (uint32_t inst = definitions[p_pointer]; inst;) {
			switch (opcode(inst)) {
				case Op::OpAccessChain:
				case Op::OpInBoundsAccessChain:
				case Op::OpCopyObject: {
					const uint32_t base = definitions[instructions[inst].words[3]];
					if (base >= inst) {
						return 0;
					}
					inst = base;
				} break;
				case Op::OpVariable:
				case Op::OpFunctionParameter:
					return instructions[inst].words[2];
				default:
					return 0;
			}
		}
		return 0;
	}

	void mark_stores(uint32_t p_pointer, uint32_t p_function) {
		const uint32_t base = base_variable(p_pointer);
		if (!store_head[base] || store_last_function[base] == p_function) {
			return;
		}
		store_last_function[base] = p_function;
		for (uint32_t store = store_head[base]; store; store = instructions[store].next_store) {
			if (blocks[instructions[store].block].function == p_function) {
				mark(store);
			}
		}
	}

	static spv_result_t parse(void *p_user, const spv_parsed_instruction_t *p_inst) {
		return static_cast<DeadResourceCheck *>(p_user)->add(*p_inst) ? SPV_SUCCESS : SPV_REQUESTED_TERMINATION;
	}

	bool add(const spv_parsed_instruction_t &p_inst) {
		const Op op = (Op)p_inst.opcode;
		const uint32_t *words = p_inst.words;
		switch (op) {
			case Op::OpCapability:
			case Op::OpExtension:
			case Op::OpMemoryModel:
			case Op::OpSource:
			case Op::OpSourceContinued:
			case Op::OpSourceExtension:
			case Op::OpModuleProcessed:
			case Op::OpMemberName:
				return true;
			case Op::OpName:
			case Op::OpMemberDecorate:
			case Op::OpDecorate:
				names_and_decorations.push_back(words[1]);
				if (op != Op::OpDecorate || p_inst.num_words != 4 || words[2] != DECO_BUILTIN || words[3] != (uint32_t)spv::BuiltIn::WorkgroupSize) {
					return true;
				}
				break;
			case Op::OpFunctionEnd:
				if (current_block || !current_function || !first_blocks[current_function]) {
					return false;
				}
				current_function = 0;
				return true;
			case Op::OpExtInstImport:
				// Other sets can carry debug or non-semantic instructions that
				// the optimizer handles separately during loading and emission.
				if (strcmp((const char *)(words + 2), "GLSL.std.450") != 0) {
					return false;
				}
				break;
			default:
				break;
		}

		const uint32_t index = (uint32_t)instructions.size();
		if (p_inst.result_id) {
			if (p_inst.result_id >= definitions.size() || definitions[p_inst.result_id]) {
				return false;
			}
			definitions[p_inst.result_id] = index;
		}
		if (op == Op::OpLabel) {
			if (!current_function || current_block) {
				return false;
			}
			current_block = (uint32_t)blocks.size();
			blocks.emplace_back();
			blocks.back().label = index;
			blocks.back().function = current_function;
			if (!first_blocks[current_function]) {
				first_blocks[current_function] = current_block;
			}
		}
		const uint32_t operand_start = (uint32_t)operands.size();
		for (uint16_t i = 0; i < p_inst.num_operands; i++) {
			const auto &operand = p_inst.operands[i];
			switch (operand.type) {
				case SPV_OPERAND_TYPE_ID:
				case SPV_OPERAND_TYPE_TYPE_ID:
				case SPV_OPERAND_TYPE_SCOPE_ID:
				case SPV_OPERAND_TYPE_MEMORY_SEMANTICS_ID: {
					const uint32_t id = words[operand.offset];
					if (id == 0 || id >= definitions.size()) {
						return false;
					}
					operands.push_back(id);
				} break;
				default:
					break;
			}
		}
		instructions.push_back({ words, operand_start, current_block });
		switch (op) {
			case Op::OpFunction:
				current_function = p_inst.result_id;
				break;
			case Op::OpEntryPoint:
				entries.push_back(words[2]);
				[[fallthrough]];
			case Op::OpExecutionMode:
			case Op::OpExecutionModeId:
			case Op::OpDecorate: // WorkgroupSize, handled above.
			case Op::OpFunctionParameter:
			case Op::OpImageWrite:
			case Op::OpAtomicStore:
			case Op::OpControlBarrier:
			case Op::OpMemoryBarrier:
				mark(index);
				break;
			case Op::OpFunctionCall:
				has_calls[current_function] = true;
				mark(index);
				break;
			case Op::OpStore:
				break;
			case Op::OpLoopMerge:
			case Op::OpSelectionMerge:
				if (!current_block) {
					return false;
				}
				blocks[current_block].merge = index;
				break;
			case Op::OpReturn:
			case Op::OpReturnValue:
			case Op::OpKill:
			case Op::OpTerminateInvocation:
				mark(index);
				[[fallthrough]];
			case Op::OpBranch:
			case Op::OpBranchConditional:
			case Op::OpSwitch:
			case Op::OpUnreachable:
				if (!current_block) {
					return false;
				}
				blocks[current_block].end = index;
				current_block = 0;
				break;
			default:
				if (!p_inst.result_id) {
					return false;
				}
				break;
		}
		return true;
	}

	bool all_live() {
		instructions.push_back({ nullptr, (uint32_t)operands.size(), 0 });
		for (uint32_t id : operands) {
			if (!definitions[id]) {
				return false;
			}
		}
		for (uint32_t entry : entries) {
			is_entry[entry] = true;
			reach(first_blocks[entry]);
		}
		// Follow the CFG, including synthetic merge and continue edges, as
		// ADCE's CFG cleanup does. Calls discover reachable functions.
		for (size_t i = 0; i < reachable.size(); i++) {
			const uint32_t b = reachable[i];
			Block &block = blocks[b];
			if (!block.end) {
				return false;
			}
			for (uint32_t inst = block.label + 1; inst < block.end; inst++) {
				if (opcode(inst) == Op::OpFunctionCall) {
					reach(first_blocks[instructions[inst].words[3]]);
				}
				if (opcode(inst) == Op::OpStore) {
					const uint32_t base = base_variable(instructions[inst].words[1]);
					if (!base) {
						return false;
					}
					uint32_t storage = UINT32_MAX;
					if (opcode(definitions[base]) == Op::OpVariable) {
						storage = instructions[definitions[base]].words[3];
					}
					const bool private_or_workgroup = storage == (uint32_t)spv::StorageClass::Private || storage == (uint32_t)spv::StorageClass::Workgroup;
					if (storage == (uint32_t)spv::StorageClass::Function || (private_or_workgroup && is_entry[block.function] && !has_calls[block.function])) {
						instructions[inst].next_store = store_head[base];
						store_head[base] = inst;
					} else {
						mark(inst);
					}
				}
			}
			block.successors_begin = (uint32_t)successors.size();
			if (block.merge) {
				const uint32_t *merge = instructions[block.merge].words;
				block.merge_block = instructions[definitions[merge[1]]].block;
				successors.push_back(block.merge_block);
				if (opcode(block.merge) == Op::OpLoopMerge) {
					successors.push_back(instructions[definitions[merge[2]]].block);
				}
			}
			const Op end = opcode(block.end);
			if (end == Op::OpBranch || end == Op::OpBranchConditional || end == Op::OpSwitch) {
				const uint32_t first = instructions[block.end].operand + (end != Op::OpBranch);
				for (uint32_t j = first; j < instructions[block.end + 1].operand; j++) {
					successors.push_back(instructions[definitions[operands[j]]].block);
				}
			}
			block.successors_end = (uint32_t)successors.size();
			for (uint32_t j = block.successors_begin; j < block.successors_end; j++) {
				reach(successors[j]);
			}
		}
		if (reachable.size() + 1 != blocks.size()) {
			return false;
		}
		// Structured order visits the merge and continue targets first in
		// the DFS, then reverses postorder to recover construct nesting.
		for (uint32_t first : first_blocks) {
			if (!first) {
				continue;
			}
			mark(blocks[first].label);
			std::vector<std::pair<uint32_t, uint32_t>> stack = { { first, blocks[first].successors_begin } };
			std::vector<uint32_t> order;
			blocks[first].visited = true;
			while (!stack.empty()) {
				auto &[block, next] = stack.back();
				if (next == blocks[block].successors_end) {
					order.push_back(block);
					stack.pop_back();
				} else {
					const uint32_t target = successors[next++];
					if (!target || blocks[target].function != blocks[first].function) {
						return false;
					}
					if (!blocks[target].visited) {
						blocks[target].visited = true;
						stack.emplace_back(target, blocks[target].successors_begin);
					}
				}
			}
			std::vector<uint32_t> constructs = { 0 };
			for (auto block = order.rbegin(); block != order.rend(); ++block) {
				if (*block == blocks[constructs.back()].merge_block) {
					constructs.pop_back();
				}
				blocks[*block].parent = constructs.back();
				if (blocks[*block].merge) {
					constructs.push_back(*block);
				}
			}
			if (constructs.size() != 1) {
				return false;
			}
		}

		for (size_t i = 0; i < live.size(); i++) {
			const uint32_t index = live[i];
			const Instruction &inst = instructions[index];
			for (uint32_t j = inst.operand; j < instructions[index + 1].operand; j++) {
				mark(definitions[operands[j]]);
			}
			if (!inst.block) {
				continue;
			}
			const Block &block = blocks[inst.block];
			mark(block.label);
			if (!block.merge) {
				mark(block.end);
			} else if (opcode(block.merge) == Op::OpLoopMerge && index != block.label) {
				mark(block.merge);
				mark(block.end);
			} else {
				mark(definitions[instructions[block.merge].words[1]]);
			}
			// ADCE keeps the enclosing construct of live blocks. For loop
			// headers its rule differs, so let the loop's own body prove it.
			if ((!block.merge || opcode(block.merge) != Op::OpLoopMerge) && block.parent) {
				const Block &parent = blocks[block.parent];
				mark(parent.merge);
				mark(parent.end);
			}
			if (opcode(index) == Op::OpLoad) {
				mark_stores(inst.words[3], block.function);
			} else if (opcode(index) == Op::OpFunctionCall) {
				for (uint32_t j = inst.operand + 2; j < instructions[index + 1].operand; j++) {
					mark_stores(operands[j], block.function);
				}
			}
		}
		for (uint32_t id : names_and_decorations) {
			if (id >= definitions.size() || !instructions[definitions[id]].live) {
				return false;
			}
		}
		for (uint32_t i = 1; i + 1 < instructions.size(); i++) {
			if (!instructions[i].live && opcode(i) != Op::OpExtInstImport && opcode(i) != Op::OpString) {
				return false;
			}
		}
		return !entries.empty();
	}
};

} // namespace

static bool dead_resource_pass_is_noop(const std::vector<uint32_t> &p_words) {
	const uint32_t bound = p_words[3];
	if (p_words[0] != 0x07230203 || bound == 0 || bound > p_words.size()) {
		return false;
	}
	DeadResourceCheck check;
	check.instructions.reserve(p_words.size() / 4);
	check.operands.reserve(p_words.size() / 2);
	check.definitions.resize(bound);
	check.first_blocks.resize(bound);
	check.has_calls.resize(bound);
	check.is_entry.resize(bound);
	check.store_head.resize(bound);
	check.store_last_function.resize(bound);
	spv_context context = spvContextCreate(SPV_ENV_VULKAN_1_2);
	const spv_result_t parsed = spvBinaryParse(context, &check, p_words.data(), p_words.size(), nullptr, DeadResourceCheck::parse, nullptr);
	spvContextDestroy(context);
	return parsed == SPV_SUCCESS && check.all_live();
}

Vector<uint8_t> eliminate_dead_resources(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	if (len < 20 || (len % 4) != 0) {
		return p_bytes;
	}

	const size_t word_count = (size_t)(len / 4);
	std::vector<uint32_t> words(word_count);
	memcpy(words.data(), p_bytes.ptr(), (size_t)len);
	if (dead_resource_pass_is_noop(words)) {
		return p_bytes;
	}

	spvtools::Optimizer optimizer(SPV_ENV_VULKAN_1_2);
	optimizer.SetMessageConsumer([](spv_message_level_t, const char *, const spv_position_t &, const char *) {});
	optimizer.RegisterPass(spvtools::CreateAggressiveDCEPass(/*preserve_interface=*/true, /*remove_outputs=*/true));

	std::vector<uint32_t> result;
	spvtools::ValidatorOptions validator_options;
	if (!optimizer.Run(words.data(), words.size(), &result, validator_options, /*skip_validation=*/true)) {
		// fprintf rather than WARN_PRINT: this file is also compiled standalone
		// for tint_cli against shim core/templates/ headers with no error_macros.h.
		fprintf(stderr, "WebGPU: eliminate_dead_resources: SPIRV-Tools optimizer pass failed; falling back to "
						 "unmodified SPIR-V. Per-stage bind group visibility may be overly broad.\n");
		return p_bytes;
	}

	Vector<uint8_t> out;
	out.resize((int64_t)(result.size() * 4));
	memcpy(out.ptrw(), result.data(), result.size() * 4);
	return out;
}

// ---- fix_unknown_storage_image_format ----

Vector<uint8_t> fix_unknown_storage_image_format(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	if (len < 20 || (len % 4) != 0) {
		return p_bytes;
	}
	const uint8_t *data = p_bytes.ptr();
	const uint32_t total_words = (uint32_t)(len / 4);

	static constexpr uint32_t FMT_UNKNOWN = 0;
	static constexpr uint32_t FMT_RGBA16F = 2;
	static constexpr uint32_t FMT_RGBA32I = 21;
	static constexpr uint32_t FMT_RGBA32UI = 30;

	HashMap<uint32_t, uint32_t> int_signedness; // type_id -> signedness (0=u, 1=s)
	bool found = false;

	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op == OP_TYPE_INT && wc == 4) {
			int_signedness.insert(read_word(data, len, pos + 1), read_word(data, len, pos + 3));
		} else if (op == OP_TYPE_IMAGE && wc >= 9) {
			const uint32_t sampled = read_word(data, len, pos + 7);
			const uint32_t fmt = read_word(data, len, pos + 8);
			if (sampled == 2 && fmt == FMT_UNKNOWN) {
				found = true;
			}
		}
		pos += wc;
	}

	if (!found) {
		return p_bytes;
	}

	Vector<uint8_t> out = p_bytes;
	pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_TYPE_IMAGE && wc >= 9) {
			const uint32_t sampled = read_word(data, len, pos + 7);
			const uint32_t fmt = read_word(data, len, pos + 8);
			if (sampled == 2 && fmt == FMT_UNKNOWN) {
				const uint32_t sampled_ty = read_word(data, len, pos + 2);
				uint32_t replacement = FMT_RGBA16F;
				if (const uint32_t *sign = int_signedness.getptr(sampled_ty)) {
					replacement = (*sign != 0) ? FMT_RGBA32I : FMT_RGBA32UI;
				}
				memcpy(out.ptrw() + (pos + 8) * 4, &replacement, 4);
			}
		}
		pos += wc;
	}

	return out;
}

// ---- lower_image_atomics ----

static bool is_lowerable_atomic_image_2d(uint32_t p_dim, uint32_t p_arrayed, uint32_t p_ms, uint32_t p_sampled, uint32_t p_format) {
	static constexpr uint32_t DIM_2D = 1;
	static constexpr uint32_t FMT_R32I = 24;
	static constexpr uint32_t FMT_R32UI = 33;
	return p_dim == DIM_2D && p_arrayed == 0 && p_ms == 0 && p_sampled == 2 &&
			(p_format == FMT_R32UI || p_format == FMT_R32I);
}

Vector<uint8_t> lower_image_atomics(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	if (len < 20 || (len % 4) != 0) {
		return p_bytes;
	}
	const uint8_t *data = p_bytes.ptr();
	const uint32_t total_words = (uint32_t)(len / 4);

	static constexpr uint16_t OP_UNDEF = 1;
	static constexpr uint16_t OP_EXT_INST = 12;
	static constexpr uint16_t OP_TYPE_STRUCT = 30;
	static constexpr uint16_t OP_IMAGE_TEXEL_POINTER = 60;
	static constexpr uint16_t OP_COMPOSITE_CONSTRUCT = 80;
	static constexpr uint16_t OP_COMPOSITE_EXTRACT = 81;
	static constexpr uint16_t OP_IMAGE_READ = 98;
	static constexpr uint16_t OP_IMAGE_WRITE = 99;
	static constexpr uint16_t OP_IMAGE_QUERY_SIZE = 104;
	static constexpr uint16_t OP_BITCAST = 124;
	static constexpr uint16_t OP_IADD = 128;
	static constexpr uint16_t OP_IMUL = 132;
	static constexpr uint16_t OP_LOGICAL_AND = 167;
	static constexpr uint16_t OP_SELECT = 169;
	static constexpr uint16_t OP_ULESS_THAN = 176;
	static constexpr uint16_t OP_ATOMIC_LOAD = 227;
	static constexpr uint32_t SC_IMAGE = 11;
	static constexpr uint32_t DECO_BLOCK = 2;
	static constexpr uint32_t DECO_ARRAY_STRIDE = 6;
	static constexpr uint32_t DECO_NON_READABLE = 25;
	static constexpr uint32_t DECO_OFFSET = 35;

	struct ImgTypeInfo {
		uint32_t sampled_ty = 0;
		uint32_t dim = 0;
		uint32_t arrayed = 0;
		uint32_t ms = 0;
		uint32_t sampled = 0;
		uint32_t format = 0;
	};
	struct PtrTypeInfo {
		uint32_t sc = 0;
		uint32_t pointee = 0;
	};
	struct VecTypeInfo {
		uint32_t elem_ty = 0;
		uint32_t count = 0;
	};

	uint32_t bool_ty = 0;
	uint32_t u32_ty = 0;
	HashSet<uint32_t> all_type_ids;
	HashMap<uint32_t, ImgTypeInfo> img_types;
	HashMap<uint32_t, PtrTypeInfo> ptr_types;
	HashMap<uint32_t, VecTypeInfo> vec_types;
	HashMap<uint32_t, uint32_t> var_ptr_type;
	HashMap<uint32_t, uint32_t> id_type;
	HashMap<uint32_t, uint32_t> atomic_vars; // var_id -> elem_ty
	bool has_unlowered_texel_ptr = false;

	// Pass 1: collect types, variables, and OpImageTexelPointer targets.
	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op >= 19 && op <= 39 && wc >= 2) {
			all_type_ids.insert(read_word(data, len, pos + 1));
		}
		switch (op) {
			case OP_TYPE_BOOL:
				if (wc == 2 && bool_ty == 0) {
					bool_ty = read_word(data, len, pos + 1);
				}
				break;
			case OP_TYPE_INT:
				if (wc == 4 && read_word(data, len, pos + 2) == 32 && read_word(data, len, pos + 3) == 0 && u32_ty == 0) {
					u32_ty = read_word(data, len, pos + 1);
				}
				break;
			case OP_TYPE_VECTOR:
				if (wc == 4) {
					vec_types.insert(read_word(data, len, pos + 1), { read_word(data, len, pos + 2), read_word(data, len, pos + 3) });
				}
				break;
			case OP_TYPE_IMAGE:
				if (wc >= 9) {
					img_types.insert(read_word(data, len, pos + 1), {
							read_word(data, len, pos + 2),
							read_word(data, len, pos + 3),
							read_word(data, len, pos + 5),
							read_word(data, len, pos + 6),
							read_word(data, len, pos + 7),
							read_word(data, len, pos + 8) });
				}
				break;
			case OP_TYPE_POINTER:
				if (wc == 4) {
					ptr_types.insert(read_word(data, len, pos + 1), { read_word(data, len, pos + 2), read_word(data, len, pos + 3) });
				}
				break;
			case OP_VARIABLE:
				if (wc >= 4) {
					const uint32_t ty = read_word(data, len, pos + 1);
					const uint32_t id = read_word(data, len, pos + 2);
					var_ptr_type.insert(id, ty);
					id_type.insert(id, ty);
				}
				break;
			case OP_IMAGE_TEXEL_POINTER:
				if (wc >= 6) {
					const uint32_t img_ptr = read_word(data, len, pos + 3);
					const uint32_t *v_ptr_ty = var_ptr_type.getptr(img_ptr);
					const PtrTypeInfo *pti = v_ptr_ty ? ptr_types.getptr(*v_ptr_ty) : nullptr;
					const ImgTypeInfo *iti = (pti && pti->sc == SC_UNIFORM_CONSTANT) ? img_types.getptr(pti->pointee) : nullptr;
					if (iti && is_lowerable_atomic_image_2d(iti->dim, iti->arrayed, iti->ms, iti->sampled, iti->format)) {
						atomic_vars.insert(img_ptr, iti->sampled_ty);
					} else {
						has_unlowered_texel_ptr = true;
					}
					id_type.insert(read_word(data, len, pos + 2), read_word(data, len, pos + 1));
				}
				break;
			default:
				if (wc >= 3 && (op == OP_UNDEF || op == OP_EXT_INST || (op >= 41 && op != OP_FUNCTION_END &&
						op != OP_STORE && op != OP_DECORATE && op != OP_MEMBER_DECORATE &&
						op != OP_DECORATION_GROUP && op != 74 && op != 75 && op != OP_IMAGE_WRITE &&
						op != 224 && op != 225 && op != OP_ATOMIC_STORE && (op < 245 || op > 256)))) {
					const uint32_t w1 = read_word(data, len, pos + 1);
					if (all_type_ids.has(w1)) {
						id_type.insert(read_word(data, len, pos + 2), w1);
					}
				}
				break;
		}
		pos += wc;
	}

	if (atomic_vars.is_empty()) {
		return p_bytes;
	}

	// Pass 1b: track OpLoad results of lowered image variables so OpImageWrite / OpImageRead /
	// OpImageQuerySize on them are lowered and the OpLoad + any debug OpName are dropped.
	HashMap<uint32_t, uint32_t> loaded_img_to_var;
	HashSet<uint32_t> dropped_ids;
	pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}
		if (op == OP_LOAD && wc >= 4) {
			const uint32_t ptr_id = read_word(data, len, pos + 3);
			if (atomic_vars.has(ptr_id)) {
				const uint32_t res_id = read_word(data, len, pos + 2);
				loaded_img_to_var.insert(res_id, ptr_id);
				dropped_ids.insert(res_id);
			}
		}
		pos += wc;
	}

	// Allocate synthetic type and constant IDs.
	uint32_t bound = read_word(data, len, 3);
	const bool emit_bool_ty = (bool_ty == 0);
	if (emit_bool_ty) {
		bool_ty = bound++;
	}
	const bool emit_u32_ty = (u32_ty == 0);
	if (emit_u32_ty) {
		u32_ty = bound++;
	}
	const uint32_t c_u32_0 = bound++;
	const uint32_t c_u32_1 = bound++;
	const uint32_t c_u32_2 = bound++;
	const uint32_t c_u32_4 = bound++;
	const uint32_t ptr_sb_u32 = bound++;

	struct BufTypeSet {
		uint32_t elem_ty = 0;
		uint32_t rta_ty = 0;
		uint32_t struct_ty = 0;
		uint32_t ptr_sb_struct = 0;
		uint32_t ptr_sb_elem = 0;
		uint32_t c_elem_0 = 0;
		uint32_t c_elem_1 = 0;
	};
	HashMap<uint32_t, BufTypeSet> buf_types;
	for (const KeyValue<uint32_t, uint32_t> &kv : atomic_vars) {
		const uint32_t elem_ty = kv.value;
		if (buf_types.has(elem_ty)) {
			continue;
		}
		BufTypeSet bts;
		bts.elem_ty = elem_ty;
		bts.rta_ty = bound++;
		bts.struct_ty = bound++;
		bts.ptr_sb_struct = bound++;
		bts.ptr_sb_elem = (elem_ty == u32_ty) ? ptr_sb_u32 : bound++;
		bts.c_elem_0 = (elem_ty == u32_ty) ? c_u32_0 : bound++;
		bts.c_elem_1 = (elem_ty == u32_ty) ? c_u32_1 : bound++;
		buf_types.insert(elem_ty, bts);
	}

	// Pass 2: rebuild SPIR-V module.
	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20);
	// StorageBuffer storage class requires SPIR-V >= 1.3.
	uint32_t version = read_word(data, len, 1);
	if (version < 0x00010300u) {
		version = 0x00010300u;
		memcpy(out.ptrw() + 4, &version, 4);
	}

	bool injected_decorations = false;
	bool injected_types_and_vars = false;

	auto emit_elem_ptr = [&](uint32_t p_var_id, uint32_t p_coord_id, uint32_t p_out_ptr_id) {
		const BufTypeSet &bts = buf_types[atomic_vars[p_var_id]];
		const uint32_t *coord_ty_ptr = id_type.getptr(p_coord_id);
		const VecTypeInfo *coord_vec = coord_ty_ptr ? vec_types.getptr(*coord_ty_ptr) : nullptr;
		const uint32_t coord_elem_ty = coord_vec ? coord_vec->elem_ty : u32_ty;

		const uint32_t cx_raw = bound++;
		push_word(out, (5u << 16) | OP_COMPOSITE_EXTRACT);
		push_word(out, coord_elem_ty);
		push_word(out, cx_raw);
		push_word(out, p_coord_id);
		push_word(out, 0);

		const uint32_t cy_raw = bound++;
		push_word(out, (5u << 16) | OP_COMPOSITE_EXTRACT);
		push_word(out, coord_elem_ty);
		push_word(out, cy_raw);
		push_word(out, p_coord_id);
		push_word(out, 1);

		uint32_t cx = cx_raw;
		uint32_t cy = cy_raw;
		if (coord_elem_ty != u32_ty) {
			cx = bound++;
			push_word(out, (4u << 16) | OP_BITCAST);
			push_word(out, u32_ty);
			push_word(out, cx);
			push_word(out, cx_raw);

			cy = bound++;
			push_word(out, (4u << 16) | OP_BITCAST);
			push_word(out, u32_ty);
			push_word(out, cy);
			push_word(out, cy_raw);
		}

		// Load header fields: stride (member 0), width (member 1), height (member 2).
		const uint32_t p_stride = bound++;
		push_word(out, (5u << 16) | OP_ACCESS_CHAIN);
		push_word(out, ptr_sb_u32);
		push_word(out, p_stride);
		push_word(out, p_var_id);
		push_word(out, c_u32_0);
		const uint32_t stride = bound++;
		push_word(out, (4u << 16) | OP_LOAD);
		push_word(out, u32_ty);
		push_word(out, stride);
		push_word(out, p_stride);

		const uint32_t p_width = bound++;
		push_word(out, (5u << 16) | OP_ACCESS_CHAIN);
		push_word(out, ptr_sb_u32);
		push_word(out, p_width);
		push_word(out, p_var_id);
		push_word(out, c_u32_1);
		const uint32_t width = bound++;
		push_word(out, (4u << 16) | OP_LOAD);
		push_word(out, u32_ty);
		push_word(out, width);
		push_word(out, p_width);

		const uint32_t p_height = bound++;
		push_word(out, (5u << 16) | OP_ACCESS_CHAIN);
		push_word(out, ptr_sb_u32);
		push_word(out, p_height);
		push_word(out, p_var_id);
		push_word(out, c_u32_2);
		const uint32_t height = bound++;
		push_word(out, (4u << 16) | OP_LOAD);
		push_word(out, u32_ty);
		push_word(out, height);
		push_word(out, p_height);

		// Bounds check: unsigned (cx < width && cy < height) catches negative signed coords too.
		const uint32_t x_ok = bound++;
		push_word(out, (5u << 16) | OP_ULESS_THAN);
		push_word(out, bool_ty);
		push_word(out, x_ok);
		push_word(out, cx);
		push_word(out, width);

		const uint32_t y_ok = bound++;
		push_word(out, (5u << 16) | OP_ULESS_THAN);
		push_word(out, bool_ty);
		push_word(out, y_ok);
		push_word(out, cy);
		push_word(out, height);

		const uint32_t in_bounds = bound++;
		push_word(out, (5u << 16) | OP_LOGICAL_AND);
		push_word(out, bool_ty);
		push_word(out, in_bounds);
		push_word(out, x_ok);
		push_word(out, y_ok);

		// data[0..3] is out-of-bounds trash; pixel (0,0) starts at data[4] (byte offset 32).
		const uint32_t row_off = bound++;
		push_word(out, (5u << 16) | OP_IMUL);
		push_word(out, u32_ty);
		push_word(out, row_off);
		push_word(out, cy);
		push_word(out, stride);

		const uint32_t lin_off = bound++;
		push_word(out, (5u << 16) | OP_IADD);
		push_word(out, u32_ty);
		push_word(out, lin_off);
		push_word(out, row_off);
		push_word(out, cx);

		const uint32_t pix_idx = bound++;
		push_word(out, (5u << 16) | OP_IADD);
		push_word(out, u32_ty);
		push_word(out, pix_idx);
		push_word(out, lin_off);
		push_word(out, c_u32_4);

		const uint32_t idx = bound++;
		push_word(out, (6u << 16) | OP_SELECT);
		push_word(out, u32_ty);
		push_word(out, idx);
		push_word(out, in_bounds);
		push_word(out, pix_idx);
		push_word(out, c_u32_0);

		push_word(out, (6u << 16) | OP_ACCESS_CHAIN);
		push_word(out, bts.ptr_sb_elem);
		push_word(out, p_out_ptr_id);
		push_word(out, p_var_id);
		push_word(out, c_u32_4);
		push_word(out, idx);
	};

	pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			break;
		}

		// Inject buffer struct/array decorations at the end of the annotation section.
		if (!injected_decorations && ((op >= 19 && op <= 52) || op == OP_VARIABLE || op == OP_FUNCTION)) {
			injected_decorations = true;
			for (const KeyValue<uint32_t, BufTypeSet> &kv : buf_types) {
				const BufTypeSet &bts = kv.value;
				// OpDecorate rta_ty ArrayStride 4
				push_word(out, (4u << 16) | OP_DECORATE);
				push_word(out, bts.rta_ty);
				push_word(out, DECO_ARRAY_STRIDE);
				push_word(out, 4);
				// OpDecorate struct_ty Block
				push_word(out, (3u << 16) | OP_DECORATE);
				push_word(out, bts.struct_ty);
				push_word(out, DECO_BLOCK);
				// OpMemberDecorate struct_ty 0..4 Offset 0..16
				for (uint32_t m = 0; m < 5; m++) {
					push_word(out, (5u << 16) | OP_MEMBER_DECORATE);
					push_word(out, bts.struct_ty);
					push_word(out, m);
					push_word(out, DECO_OFFSET);
					push_word(out, m * 4);
				}
			}
		}

		// Inject synthetic types, constants, and rewritten StorageBuffer variables at the end of Section 9.
		if (!injected_types_and_vars && op == OP_FUNCTION) {
			injected_types_and_vars = true;
			if (emit_bool_ty) {
				push_word(out, (2u << 16) | OP_TYPE_BOOL);
				push_word(out, bool_ty);
			}
			if (emit_u32_ty) {
				push_word(out, (4u << 16) | OP_TYPE_INT);
				push_word(out, u32_ty);
				push_word(out, 32);
				push_word(out, 0);
			}
			auto emit_u32_const = [&](uint32_t id, uint32_t val) {
				push_word(out, (4u << 16) | OP_CONSTANT);
				push_word(out, u32_ty);
				push_word(out, id);
				push_word(out, val);
			};
			emit_u32_const(c_u32_0, 0);
			emit_u32_const(c_u32_1, 1);
			emit_u32_const(c_u32_2, 2);
			emit_u32_const(c_u32_4, 4);

			push_word(out, (4u << 16) | OP_TYPE_POINTER);
			push_word(out, ptr_sb_u32);
			push_word(out, SC_STORAGE_BUFFER);
			push_word(out, u32_ty);

			for (const KeyValue<uint32_t, BufTypeSet> &kv : buf_types) {
				const BufTypeSet &bts = kv.value;
				push_word(out, (3u << 16) | OP_TYPE_RUNTIME_ARRAY);
				push_word(out, bts.rta_ty);
				push_word(out, bts.elem_ty);

				push_word(out, (7u << 16) | OP_TYPE_STRUCT);
				push_word(out, bts.struct_ty);
				push_word(out, u32_ty);
				push_word(out, u32_ty);
				push_word(out, u32_ty);
				push_word(out, u32_ty);
				push_word(out, bts.rta_ty);

				push_word(out, (4u << 16) | OP_TYPE_POINTER);
				push_word(out, bts.ptr_sb_struct);
				push_word(out, SC_STORAGE_BUFFER);
				push_word(out, bts.struct_ty);

				if (bts.ptr_sb_elem != ptr_sb_u32) {
					push_word(out, (4u << 16) | OP_TYPE_POINTER);
					push_word(out, bts.ptr_sb_elem);
					push_word(out, SC_STORAGE_BUFFER);
					push_word(out, bts.elem_ty);
				}
				if (bts.c_elem_0 != c_u32_0) {
					push_word(out, (4u << 16) | OP_CONSTANT);
					push_word(out, bts.elem_ty);
					push_word(out, bts.c_elem_0);
					push_word(out, 0);
					push_word(out, (4u << 16) | OP_CONSTANT);
					push_word(out, bts.elem_ty);
					push_word(out, bts.c_elem_1);
					push_word(out, 1);
				}
			}

			for (const KeyValue<uint32_t, uint32_t> &kv : atomic_vars) {
				const BufTypeSet &bts = buf_types[kv.value];
				push_word(out, (4u << 16) | OP_VARIABLE);
				push_word(out, bts.ptr_sb_struct);
				push_word(out, kv.key);
				push_word(out, SC_STORAGE_BUFFER);
			}
		}

		// Drop OpName / OpDecorate targeting dropped OpLoad IDs, and NonReadable/NonWritable on lowered vars.
		if (op == OP_NAME && wc >= 2 && dropped_ids.has(read_word(data, len, pos + 1))) {
			pos += wc;
			continue;
		}
		if (op == OP_DECORATE && wc >= 3) {
			const uint32_t target = read_word(data, len, pos + 1);
			const uint32_t deco = read_word(data, len, pos + 2);
			if (dropped_ids.has(target) ||
					(atomic_vars.has(target) && (deco == DECO_NON_READABLE || deco == DECO_NON_WRITABLE))) {
				pos += wc;
				continue;
			}
		}
		// Drop StorageClass::Image pointer types once no OpImageTexelPointer remains.
		if (op == OP_TYPE_POINTER && wc == 4 && !has_unlowered_texel_ptr && read_word(data, len, pos + 2) == SC_IMAGE) {
			pos += wc;
			continue;
		}
		// Original OpVariable for lowered atomic images is re-emitted before OpFunction.
		if (op == OP_VARIABLE && wc >= 4 && atomic_vars.has(read_word(data, len, pos + 2))) {
			pos += wc;
			continue;
		}
		// Drop OpLoad of lowered image variables.
		if (op == OP_LOAD && wc >= 4 && dropped_ids.has(read_word(data, len, pos + 2))) {
			pos += wc;
			continue;
		}
		// Rewrite OpImageTexelPointer -> bounds-checked OpAccessChain into StorageBuffer data[].
		if (op == OP_IMAGE_TEXEL_POINTER && wc >= 6) {
			const uint32_t var_id = read_word(data, len, pos + 3);
			if (atomic_vars.has(var_id)) {
				const uint32_t res_id = read_word(data, len, pos + 2);
				const uint32_t coord_id = read_word(data, len, pos + 4);
				emit_elem_ptr(var_id, coord_id, res_id);
				pos += wc;
				continue;
			}
		}
		// Rewrite OpImageWrite -> OpAtomicStore.
		if (op == OP_IMAGE_WRITE && wc >= 4) {
			const uint32_t loaded_img = read_word(data, len, pos + 1);
			if (const uint32_t *var_ptr = loaded_img_to_var.getptr(loaded_img)) {
				const uint32_t var_id = *var_ptr;
				const uint32_t coord_id = read_word(data, len, pos + 2);
				const uint32_t texel_id = read_word(data, len, pos + 3);
				const BufTypeSet &bts = buf_types[atomic_vars[var_id]];

				const uint32_t elem_ptr = bound++;
				emit_elem_ptr(var_id, coord_id, elem_ptr);

				const uint32_t *texel_ty = id_type.getptr(texel_id);
				uint32_t val_id = texel_id;
				if (!texel_ty || *texel_ty != bts.elem_ty) {
					val_id = bound++;
					push_word(out, (5u << 16) | OP_COMPOSITE_EXTRACT);
					push_word(out, bts.elem_ty);
					push_word(out, val_id);
					push_word(out, texel_id);
					push_word(out, 0);
				}

				push_word(out, (5u << 16) | OP_ATOMIC_STORE);
				push_word(out, elem_ptr);
				push_word(out, c_u32_1); // Scope: Device
				push_word(out, c_u32_0); // Semantics: None
				push_word(out, val_id);
				pos += wc;
				continue;
			}
		}
		// Rewrite OpImageRead -> OpAtomicLoad.
		if (op == OP_IMAGE_READ && wc >= 5) {
			const uint32_t loaded_img = read_word(data, len, pos + 3);
			if (const uint32_t *var_ptr = loaded_img_to_var.getptr(loaded_img)) {
				const uint32_t var_id = *var_ptr;
				const uint32_t res_ty = read_word(data, len, pos + 1);
				const uint32_t res_id = read_word(data, len, pos + 2);
				const uint32_t coord_id = read_word(data, len, pos + 4);
				const BufTypeSet &bts = buf_types[atomic_vars[var_id]];

				const uint32_t elem_ptr = bound++;
				emit_elem_ptr(var_id, coord_id, elem_ptr);

				if (res_ty == bts.elem_ty) {
					push_word(out, (6u << 16) | OP_ATOMIC_LOAD);
					push_word(out, bts.elem_ty);
					push_word(out, res_id);
					push_word(out, elem_ptr);
					push_word(out, c_u32_1);
					push_word(out, c_u32_0);
				} else {
					const uint32_t val_id = bound++;
					push_word(out, (6u << 16) | OP_ATOMIC_LOAD);
					push_word(out, bts.elem_ty);
					push_word(out, val_id);
					push_word(out, elem_ptr);
					push_word(out, c_u32_1);
					push_word(out, c_u32_0);

					const VecTypeInfo *vti = vec_types.getptr(res_ty);
					const uint32_t comp_count = vti ? vti->count : 4;
					push_word(out, ((3u + comp_count) << 16) | OP_COMPOSITE_CONSTRUCT);
					push_word(out, res_ty);
					push_word(out, res_id);
					push_word(out, val_id);
					for (uint32_t c = 1; c < comp_count; c++) {
						push_word(out, (c == 3) ? bts.c_elem_1 : bts.c_elem_0);
					}
				}
				pos += wc;
				continue;
			}
		}
		// Rewrite OpImageQuerySize -> load width/height from buffer header.
		if (op == OP_IMAGE_QUERY_SIZE && wc == 4) {
			const uint32_t loaded_img = read_word(data, len, pos + 3);
			if (const uint32_t *var_ptr = loaded_img_to_var.getptr(loaded_img)) {
				const uint32_t var_id = *var_ptr;
				const uint32_t res_ty = read_word(data, len, pos + 1);
				const uint32_t res_id = read_word(data, len, pos + 2);
				const VecTypeInfo *vti = vec_types.getptr(res_ty);
				const uint32_t res_elem_ty = vti ? vti->elem_ty : u32_ty;

				const uint32_t p_w = bound++;
				push_word(out, (5u << 16) | OP_ACCESS_CHAIN);
				push_word(out, ptr_sb_u32);
				push_word(out, p_w);
				push_word(out, var_id);
				push_word(out, c_u32_1);
				uint32_t w_val = bound++;
				push_word(out, (4u << 16) | OP_LOAD);
				push_word(out, u32_ty);
				push_word(out, w_val);
				push_word(out, p_w);

				const uint32_t p_h = bound++;
				push_word(out, (5u << 16) | OP_ACCESS_CHAIN);
				push_word(out, ptr_sb_u32);
				push_word(out, p_h);
				push_word(out, var_id);
				push_word(out, c_u32_2);
				uint32_t h_val = bound++;
				push_word(out, (4u << 16) | OP_LOAD);
				push_word(out, u32_ty);
				push_word(out, h_val);
				push_word(out, p_h);

				if (res_elem_ty != u32_ty) {
					const uint32_t w_cast = bound++;
					push_word(out, (4u << 16) | OP_BITCAST);
					push_word(out, res_elem_ty);
					push_word(out, w_cast);
					push_word(out, w_val);
					w_val = w_cast;

					const uint32_t h_cast = bound++;
					push_word(out, (4u << 16) | OP_BITCAST);
					push_word(out, res_elem_ty);
					push_word(out, h_cast);
					push_word(out, h_val);
					h_val = h_cast;
				}

				push_word(out, (5u << 16) | OP_COMPOSITE_CONSTRUCT);
				push_word(out, res_ty);
				push_word(out, res_id);
				push_word(out, w_val);
				push_word(out, h_val);
				pos += wc;
				continue;
			}
		}

		append_bytes(out, data, pos * 4, wc * 4);
		pos += wc;
	}

	// Update SPIR-V ID bound in header word 3.
	memcpy(out.ptrw() + 12, &bound, 4);
	return out;
}

// ---- lower_image_atomics_to_read_write ----

Vector<uint8_t> lower_image_atomics_to_read_write(const Vector<uint8_t> &p_bytes) {
	const int64_t len = p_bytes.size();
	if (len < 20 || (len % 4) != 0) {
		return p_bytes;
	}
	const uint8_t *data = p_bytes.ptr();
	const uint32_t total_words = (uint32_t)(len / 4);

	static constexpr uint16_t OP_IMAGE_TEXEL_POINTER = 60;
	static constexpr uint16_t OP_COMPOSITE_CONSTRUCT = 80;
	static constexpr uint16_t OP_COMPOSITE_EXTRACT = 81;
	static constexpr uint16_t OP_IMAGE_READ = 98;
	static constexpr uint16_t OP_IMAGE_WRITE = 99;
	static constexpr uint16_t OP_IADD = 128;
	static constexpr uint16_t OP_ISUB = 130;
	static constexpr uint16_t OP_BITWISE_OR = 197;
	static constexpr uint16_t OP_BITWISE_XOR = 198;
	static constexpr uint16_t OP_BITWISE_AND = 199;
	static constexpr uint16_t OP_ATOMIC_EXCHANGE = 229;
	static constexpr uint16_t OP_ATOMIC_IADD = 234;
	static constexpr uint16_t OP_ATOMIC_ISUB = 235;
	static constexpr uint16_t OP_ATOMIC_AND = 240;
	static constexpr uint16_t OP_ATOMIC_OR = 241;
	static constexpr uint16_t OP_ATOMIC_XOR = 242;

	struct TexelPtr {
		uint32_t image_var = 0;
		uint32_t coord = 0;
		uint32_t image_ty = 0;
		uint32_t vec4_ty = 0;
	};
	struct ImgType {
		uint32_t sampled_ty = 0;
		bool lowerable_2d = false;
	};
	HashMap<uint32_t, ImgType> img_types;
	HashMap<uint32_t, uint32_t> uc_ptr_pointee;
	HashMap<uint32_t, uint32_t> var_ptr_type;
	HashMap<uint32_t, uint32_t> vec4_of; // Scalar type -> vec4 type.
	HashMap<uint32_t, TexelPtr> texel_ptrs;
	uint32_t bound = read_word(data, len, 3);

	// Pass 1: find texel pointers into images lower_image_atomics() can't take, and check
	// that each is only used by an atomic a read-modify-write can express.
	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return p_bytes;
		}
		if (op == OP_TYPE_IMAGE && wc >= 9) {
			ImgType it;
			it.sampled_ty = read_word(data, len, pos + 2);
			it.lowerable_2d = is_lowerable_atomic_image_2d(read_word(data, len, pos + 3), read_word(data, len, pos + 5), read_word(data, len, pos + 6), read_word(data, len, pos + 7), read_word(data, len, pos + 8));
			img_types.insert(read_word(data, len, pos + 1), it);
		} else if (op == OP_TYPE_VECTOR && wc == 4 && read_word(data, len, pos + 3) == 4) {
			vec4_of.insert(read_word(data, len, pos + 2), read_word(data, len, pos + 1));
		} else if (op == OP_TYPE_POINTER && wc == 4 && read_word(data, len, pos + 2) == SC_UNIFORM_CONSTANT) {
			uc_ptr_pointee.insert(read_word(data, len, pos + 1), read_word(data, len, pos + 3));
		} else if (op == OP_VARIABLE && wc >= 4) {
			var_ptr_type.insert(read_word(data, len, pos + 2), read_word(data, len, pos + 1));
		} else if (op == OP_IMAGE_TEXEL_POINTER && wc == 6) {
			const uint32_t *ptr_ty = var_ptr_type.getptr(read_word(data, len, pos + 3));
			const uint32_t *img_ty = ptr_ty ? uc_ptr_pointee.getptr(*ptr_ty) : nullptr;
			const ImgType *it = img_ty ? img_types.getptr(*img_ty) : nullptr;
			if (!it) {
				return p_bytes;
			}
			if (!it->lowerable_2d) {
				TexelPtr tp;
				tp.image_var = read_word(data, len, pos + 3);
				tp.coord = read_word(data, len, pos + 4);
				tp.image_ty = *img_ty;
				texel_ptrs.insert(read_word(data, len, pos + 2), tp);
			}
		} else if (!texel_ptrs.is_empty()) {
			const bool rmw = wc == 7 && (op == OP_ATOMIC_EXCHANGE || op == OP_ATOMIC_IADD || op == OP_ATOMIC_ISUB || op == OP_ATOMIC_AND || op == OP_ATOMIC_OR || op == OP_ATOMIC_XOR);
			for (uint32_t i = 1; i < wc; i++) {
				if (texel_ptrs.has(read_word(data, len, pos + i)) && !(rmw && i == 3)) {
					return p_bytes; // Another use; find_unsupported_feature() rejects it.
				}
			}
		}
		pos += wc;
	}
	if (texel_ptrs.is_empty()) {
		return p_bytes;
	}

	// The texels are read and written as 4-vectors; add the types that are missing.
	HashMap<uint32_t, uint32_t> new_vec4; // Scalar type -> new vec4 type.
	Vector<uint32_t> texel_ptr_ids;
	for (const KeyValue<uint32_t, TexelPtr> &E : texel_ptrs) {
		texel_ptr_ids.push_back(E.key);
	}
	for (uint32_t id : texel_ptr_ids) {
		TexelPtr &tp = texel_ptrs[id];
		const uint32_t scalar = img_types[tp.image_ty].sampled_ty;
		if (const uint32_t *v = vec4_of.getptr(scalar)) {
			tp.vec4_ty = *v;
		} else if (const uint32_t *v2 = new_vec4.getptr(scalar)) {
			tp.vec4_ty = *v2;
		} else {
			tp.vec4_ty = bound++;
			new_vec4.insert(scalar, tp.vec4_ty);
		}
	}

	// Pass 2: rewrite each atomic as a read and a write, like the shaders' own
	// NO_IMAGE_ATOMICS fallbacks (not atomic).
	Vector<uint8_t> out;
	append_bytes(out, data, 0, 20);
	pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (op == OP_IMAGE_TEXEL_POINTER && wc == 6 && texel_ptrs.has(read_word(data, len, pos + 2))) {
			pos += wc;
			continue;
		}
		const TexelPtr *tp = (wc == 7 && op >= OP_ATOMIC_EXCHANGE && op <= OP_ATOMIC_XOR) ? texel_ptrs.getptr(read_word(data, len, pos + 3)) : nullptr;
		if (!tp) {
			append_bytes(out, data, (int64_t)pos * 4, (int64_t)wc * 4);
			if (op == OP_TYPE_INT || op == OP_TYPE_FLOAT) {
				if (const uint32_t *v = new_vec4.getptr(read_word(data, len, pos + 1))) {
					push_word(out, (4u << 16) | OP_TYPE_VECTOR);
					push_word(out, *v);
					push_word(out, read_word(data, len, pos + 1));
					push_word(out, 4);
				}
			}
			pos += wc;
			continue;
		}
		const uint32_t result_ty = read_word(data, len, pos + 1);
		const uint32_t result_id = read_word(data, len, pos + 2);
		const uint32_t value = read_word(data, len, pos + 6);
		const uint32_t img = bound++;
		const uint32_t texel = bound++;
		const uint32_t updated = bound++;
		const uint32_t texel_out = bound++;
		push_word(out, (4u << 16) | OP_LOAD);
		push_word(out, tp->image_ty);
		push_word(out, img);
		push_word(out, tp->image_var);
		push_word(out, (5u << 16) | OP_IMAGE_READ);
		push_word(out, tp->vec4_ty);
		push_word(out, texel);
		push_word(out, img);
		push_word(out, tp->coord);
		push_word(out, (5u << 16) | OP_COMPOSITE_EXTRACT);
		push_word(out, result_ty);
		push_word(out, result_id); // An atomic returns the previous value.
		push_word(out, texel);
		push_word(out, 0);
		uint32_t new_value = value;
		if (op != OP_ATOMIC_EXCHANGE) {
			const uint16_t bin = op == OP_ATOMIC_IADD ? OP_IADD : op == OP_ATOMIC_ISUB ? OP_ISUB : op == OP_ATOMIC_AND ? OP_BITWISE_AND : op == OP_ATOMIC_OR ? OP_BITWISE_OR : OP_BITWISE_XOR;
			push_word(out, (5u << 16) | bin);
			push_word(out, result_ty);
			push_word(out, updated);
			push_word(out, result_id);
			push_word(out, value);
			new_value = updated;
		}
		push_word(out, (7u << 16) | OP_COMPOSITE_CONSTRUCT);
		push_word(out, tp->vec4_ty);
		push_word(out, texel_out);
		for (int i = 0; i < 4; i++) {
			push_word(out, new_value);
		}
		push_word(out, (4u << 16) | OP_IMAGE_WRITE);
		push_word(out, img);
		push_word(out, tp->coord);
		push_word(out, texel_out);
		pos += wc;
	}
	uint8_t *w = out.ptrw();
	w[12] = (uint8_t)(bound & 0xFF);
	w[13] = (uint8_t)((bound >> 8) & 0xFF);
	w[14] = (uint8_t)((bound >> 16) & 0xFF);
	w[15] = (uint8_t)((bound >> 24) & 0xFF);
	return out;
}

// ---- find_unsupported_feature ----

const char *find_unsupported_feature(const Vector<uint8_t> &p_bytes) {
	static constexpr uint32_t BUILTIN_VIEW_INDEX = 4440;
	static constexpr uint32_t OP_IMAGE_TEXEL_POINTER = 60;
	static constexpr uint32_t OP_CAPABILITY_ID = 17;
	// WGSL has no such types.
	static constexpr uint32_t CAP_FLOAT64 = 10;
	static constexpr uint32_t CAP_INT64 = 11;
	static constexpr uint32_t CAP_INT16 = 22;
	static constexpr uint32_t CAP_INT8 = 39;
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	HashMap<uint32_t, bool> img_type_lowerable;
	HashMap<uint32_t, uint32_t> uc_ptr_pointee;
	HashMap<uint32_t, uint32_t> ptr_value_type;

	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return nullptr;
		}
		if (op == OP_TYPE_IMAGE && wc >= 9) {
			img_type_lowerable.insert(read_word(data, len, pos + 1),
					is_lowerable_atomic_image_2d(
							read_word(data, len, pos + 3),
							read_word(data, len, pos + 5),
							read_word(data, len, pos + 6),
							read_word(data, len, pos + 7),
							read_word(data, len, pos + 8)));
		} else if (op == OP_TYPE_POINTER && wc == 4 && read_word(data, len, pos + 2) == SC_UNIFORM_CONSTANT) {
			uc_ptr_pointee.insert(read_word(data, len, pos + 1), read_word(data, len, pos + 3));
		} else if ((op == OP_VARIABLE || op == OP_FUNCTION_PARAMETER) && wc >= 3) {
			ptr_value_type.insert(read_word(data, len, pos + 2), read_word(data, len, pos + 1));
		}
		if (op == OP_DECORATE && wc >= 4 && read_word(data, len, pos + 2) == DECO_BUILTIN && read_word(data, len, pos + 3) == BUILTIN_VIEW_INDEX) {
			return "multiview (gl_ViewIndex)";
		}
		if (op == OP_IMAGE_TEXEL_POINTER) {
			const uint32_t img_ptr = wc >= 4 ? read_word(data, len, pos + 3) : 0;
			const uint32_t *ptr_ty = ptr_value_type.getptr(img_ptr);
			const uint32_t *img_ty = ptr_ty ? uc_ptr_pointee.getptr(*ptr_ty) : nullptr;
			const bool *lowerable = img_ty ? img_type_lowerable.getptr(*img_ty) : nullptr;
			if (!lowerable || !*lowerable) {
				return "image atomics";
			}
		}
		if (op == OP_CAPABILITY_ID && wc >= 2) {
			switch (read_word(data, len, pos + 1)) {
				case CAP_FLOAT64:
					return "64-bit floats";
				case CAP_INT64:
				case CAP_INT16:
				case CAP_INT8:
					return "non-32-bit integers";
			}
		}
		pos += wc;
	}
	return nullptr;
}

// ---- has_spec_constants ----

bool has_spec_constants(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return true; // Can't tell; keep the module specializable.
		}
		if (op >= OP_SPEC_CONSTANT_TRUE && op <= OP_SPEC_CONSTANT_OP) {
			return true;
		}
		pos += wc;
	}
	return false;
}

// ---- spec_constants_fit_overrides ----

bool spec_constants_fit_overrides(const Vector<uint8_t> &p_bytes) {
	const uint8_t *data = p_bytes.ptr();
	const int64_t len = p_bytes.size();
	const uint32_t total_words = (uint32_t)(len / 4);

	HashSet<uint32_t> scalar_types;
	uint32_t pos = 5;
	while (pos < total_words) {
		const uint32_t w0 = read_word(data, len, pos);
		const uint32_t wc = w0 >> 16;
		const uint16_t op = (uint16_t)(w0 & 0xFFFF);
		if (wc == 0 || pos + wc > total_words) {
			return false;
		}
		switch (op) {
			case OP_TYPE_BOOL:
			case OP_TYPE_INT:
			case OP_TYPE_FLOAT:
				scalar_types.insert(read_word(data, len, pos + 1));
				break;
			case OP_SPEC_CONSTANT_COMPOSITE:
				return false;
			case OP_SPEC_CONSTANT_OP:
				// WGSL overrides are scalars; Tint stops on vector results.
				if (!scalar_types.has(read_word(data, len, pos + 1))) {
					return false;
				}
				break;
			default:
				break;
		}
		pos += wc;
	}
	return true;
}

// ---- prepare_for_tint ----

Vector<uint8_t> prepare_for_tint(const Vector<uint8_t> &p_bytes, bool p_freeze_spec_constants) {
	Vector<uint8_t> spv = p_bytes;
	spv = inline_opaque_functions(spv);
	if (p_freeze_spec_constants) {
		spv = freeze_spec_constant_ops(spv);
	}
	spv = rewrite_copy_logical(spv);
	spv = rewrite_terminate_invocation(spv);
	spv = rewrite_is_inf_nan(spv);
	spv = convert_push_constants_to_uniforms(spv);
	spv = split_combined_samplers(spv);
	spv = fix_depth2_images(spv).bytes;
	spv = negate_position_y(spv);
	spv = strip_restrict_decoration(spv);
	spv = privatize_builtin_input(spv, 16); // PointCoord
	spv = privatize_builtin_input(spv, 23); // HelperInvocation
	spv = lower_subgroup_ops(spv);
	spv = strip_memory_barrier(spv);
	spv = fix_nonfinite_literals(spv);
	spv = expand_texture_arrays(spv, texture_budget);
	spv = flatten_binding_arrays(spv);
	spv = fix_unknown_storage_image_format(spv);
	spv = lower_image_atomics(spv);
	spv = infer_readonly_storage(spv);
	spv = strip_writeonly_storage_decoration(spv);
	spv = initialize_local_arrays(spv);
	spv = eliminate_dead_resources(spv);
	return spv;
}

} // namespace spirv_preprocess
