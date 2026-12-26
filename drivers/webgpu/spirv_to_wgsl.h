/**************************************************************************/
/*  spirv_to_wgsl.h                                                       */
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

#pragma once

#include "core/error/error_list.h"
#include "core/string/ustring.h"
#include "core/templates/local_vector.h"

#include <cstddef>
#include <cstdint>

enum WebGPUTextureViewDim : uint32_t {
	WEBGPU_VIEW_DIM_UNDEFINED = 0,
	WEBGPU_VIEW_DIM_1D = 1,
	WEBGPU_VIEW_DIM_2D = 2,
	WEBGPU_VIEW_DIM_2D_ARRAY = 3,
	WEBGPU_VIEW_DIM_CUBE = 4,
	WEBGPU_VIEW_DIM_CUBE_ARRAY = 5,
	WEBGPU_VIEW_DIM_3D = 6,
};

enum WebGPUTextureSampleKind : uint32_t {
	WEBGPU_SAMPLE_KIND_NONE = 0,
	WEBGPU_SAMPLE_KIND_FLOAT = 1,
	WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT = 2,
	WEBGPU_SAMPLE_KIND_DEPTH = 3,
	WEBGPU_SAMPLE_KIND_SINT = 4,
	WEBGPU_SAMPLE_KIND_UINT = 5,
};

enum WebGPUSamplerKind : uint32_t {
	WEBGPU_SAMPLER_KIND_NONE = 0,
	WEBGPU_SAMPLER_KIND_FILTERING = 1,
	WEBGPU_SAMPLER_KIND_COMPARISON = 2,
	WEBGPU_SAMPLER_KIND_NON_FILTERING = 3,
};

enum WebGPUStorageAccess : uint32_t {
	WEBGPU_STORAGE_ACCESS_NONE = 0,
	WEBGPU_STORAGE_ACCESS_WRITE_ONLY = 1,
	WEBGPU_STORAGE_ACCESS_READ_ONLY = 2,
	WEBGPU_STORAGE_ACCESS_READ_WRITE = 3,
	WEBGPU_STORAGE_ACCESS_BUFFER = 4, // Atomic, or read-write in a format without it; emitted as a storage buffer.
};

// Such an image is a storage buffer: width, height, depth or layer count
// and row pitch in texels, as u32, then the texels from this offset in bytes.
static constexpr uint32_t WEBGPU_BUFFER_IMAGE_TEXEL_OFFSET = 512;

// A depth alias is only read if (value & mask) != 0. The value is a specialization constant (index is its
// ID) or a word of the push constants (index is its offset in bytes).
enum WebGPUConditionSource : uint32_t {
	WEBGPU_CONDITION_ALWAYS = 0,
	WEBGPU_CONDITION_SPECIALIZATION_CONSTANT = 1,
	WEBGPU_CONDITION_PUSH_CONSTANT = 2,
};

struct WebGPUCondition {
	uint32_t source = WEBGPU_CONDITION_ALWAYS;
	uint32_t index = 0;
	uint32_t mask = 0;
};

struct WebGPUBindingRemap {
	uint32_t rd_set = 0;
	uint32_t rd_binding = 0;
	uint32_t wgpu_group = 0;
	uint32_t wgpu_binding = 0;
	uint32_t wgpu_sampler_binding = UINT32_MAX;
	// Binding for the float alias of a separate depth image that is also sampled without a comparison.
	uint32_t wgpu_depth_alias_binding = UINT32_MAX;
	uint32_t array_length = 1;
	bool read_only = false; // Storage buffers only: declare the buffer read-only.
};

struct WebGPUSpirvToWgslOptions {
	LocalVector<WebGPUBindingRemap> remaps;
	LocalVector<uint32_t> packed_locations;
	uint32_t push_constant_group = 0;
	uint32_t push_constant_binding = 0;
};

struct WebGPUResourceUsage {
	uint32_t rd_set = 0;
	uint32_t rd_binding = 0;
	WebGPUTextureViewDim view_dim = WEBGPU_VIEW_DIM_UNDEFINED;
	WebGPUTextureSampleKind sample_kind = WEBGPU_SAMPLE_KIND_NONE;
	WebGPUSamplerKind sampler_kind = WEBGPU_SAMPLER_KIND_NONE;
	WebGPUStorageAccess storage_access = WEBGPU_STORAGE_ACCESS_NONE;
	bool multisampled = false;
	bool sampled = false;
	bool loaded = false;
	bool is_depth = false;
	bool is_comparison_sampler = false;
	bool depth_alias_used = false; // Non-comparison samples read the float alias binding.
	WebGPUCondition depth_alias_condition;
	// Array element indices [0 .. array_length - 1] referenced by this stage's entry point.
	// For non-array resources, contains {0} if referenced and is empty if unused.
	LocalVector<uint32_t> used_elements;
};

// Collects inter-stage varying locations (vertex outputs or fragment inputs) that need
// vec4 packing because more than one variable uses them or a variable uses a non-zero component.
Error webgpu_spirv_packed_locations(
		const uint32_t *p_spirv_words,
		size_t p_word_count,
		LocalVector<uint32_t> &r_locations,
		String &r_error);

// Translates SPIR-V words into WGSL source with explicit dense binding remaps
// and extracts per-resource usage metadata from the translator output.
// On success, writes WGSL to r_wgsl and per-resource usage to r_usages and returns OK.
// On failure (including any translator warning), writes a diagnostic to r_error
// and returns an error code.
Error webgpu_spirv_to_wgsl(
		const uint32_t *p_spirv_words,
		size_t p_word_count,
		const WebGPUSpirvToWgslOptions &p_options,
		String &r_wgsl,
		LocalVector<WebGPUResourceUsage> &r_usages,
		String &r_error,
		bool *r_push_constants_used = nullptr);

// Convenience overload with default options.
Error webgpu_spirv_to_wgsl(const uint32_t *p_spirv_words, size_t p_word_count, String &r_wgsl, String &r_error);
