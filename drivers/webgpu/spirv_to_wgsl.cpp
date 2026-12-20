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

#include <exception>
#include <string>

Error webgpu_spirv_to_wgsl(const uint32_t *p_spirv_words, size_t p_word_count, String &r_wgsl, String &r_error) {
	r_wgsl = String();
	r_error = String();

	if (p_spirv_words == nullptr || p_word_count < 5) {
		r_error = "Invalid SPIR-V input: fewer than 5 words.";
		return ERR_INVALID_PARAMETER;
	}

	try {
		SPIRV_CROSS_NAMESPACE::CompilerWGSL compiler(p_spirv_words, p_word_count);
		std::string wgsl = compiler.compile();

		const auto &warnings = compiler.get_warnings();
		if (!warnings.empty()) {
			String msg;
			for (size_t i = 0; i < warnings.size(); i++) {
				if (i > 0) {
					msg += "\n";
				}
				const char *name = SPIRV_CROSS_NAMESPACE::CompilerWGSL::get_warning_name(warnings[i].kind);
				msg += String("[") + name + "] " + String::utf8(warnings[i].message.c_str(), static_cast<int>(warnings[i].message.size()));
			}
			r_error = msg;
			return FAILED;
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
