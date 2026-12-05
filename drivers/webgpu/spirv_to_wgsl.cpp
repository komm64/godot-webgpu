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

#include "spirv_preprocess.h"
#ifdef WEBGPU_WGSL_SPIRV_CROSS
#include "spirv_cross_wgsl_wrapper.h"
#else
#include "tint_wrapper.h"
#endif

#include <cstring>
#include <vector>

char *webgpu_spirv_to_wgsl(const uint8_t *p_spv, int p_size, String *r_error) {
#ifndef WEBGPU_WGSL_SPIRV_CROSS
	static const bool tint_initialized = (tint_wrapper_initialize(), true);
	(void)tint_initialized;
#endif

	if (p_size < 20 || (p_size % 4) != 0) {
		if (r_error) {
			*r_error = "invalid SPIR-V size";
		}
		return nullptr;
	}

	Vector<uint8_t> input;
	input.resize(p_size);
	memcpy(input.ptrw(), p_spv, p_size);
	input = spirv_preprocess::lower_image_atomics_to_read_write(input);

	if (const char *feature = spirv_preprocess::find_unsupported_feature(input)) {
		if (r_error) {
			*r_error = String(feature) + " is not supported by WebGPU";
		}
		return nullptr;
	}

	// Keep specialization constants as overrides when the translator accepts them;
	// otherwise translate again with their default values baked in.
	const bool has_spec_constants = spirv_preprocess::has_spec_constants(input);
	bool freeze = has_spec_constants && !spirv_preprocess::spec_constants_fit_overrides(input);
	char *out = nullptr;
	char *error_msg = nullptr;
	while (true) {
		const Vector<uint8_t> spv = spirv_preprocess::prepare_for_tint(input, freeze);
		std::vector<uint32_t> words(spv.size() / 4);
		memcpy(words.data(), spv.ptr(), spv.size());
		if (error_msg) {
			free(error_msg);
			error_msg = nullptr;
		}
#ifdef WEBGPU_WGSL_SPIRV_CROSS
		out = spirv_cross_wgsl_spirv_to_wgsl(words.data(), words.size(), &error_msg);
#else
		out = tint_wrapper_spirv_to_wgsl(words.data(), words.size(), &error_msg);
#endif
		if (out != nullptr || freeze || !has_spec_constants) {
			break;
		}
		freeze = true;
	}
	if (out != nullptr && freeze) {
		const size_t marker_len = strlen(spirv_preprocess::FROZEN_SPEC_CONSTANTS_MARKER);
		const size_t len = strlen(out);
		char *marked = (char *)malloc(marker_len + len + 1);
		memcpy(marked, spirv_preprocess::FROZEN_SPEC_CONSTANTS_MARKER, marker_len);
		memcpy(marked + marker_len, out, len + 1);
		free(out);
		out = marked;
	}
	if (out == nullptr && r_error) {
		*r_error = error_msg ? String::utf8(error_msg) : String("unknown error");
	}
	if (error_msg) {
		free(error_msg);
	}
	return out;
}
