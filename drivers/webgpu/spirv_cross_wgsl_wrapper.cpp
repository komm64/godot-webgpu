/**************************************************************************/
/*  spirv_cross_wgsl_wrapper.cpp                                          */
/**************************************************************************/
/*                       This file is part of:                            */
/*                           GODOT ENGINE                                 */
/*                      https://godotengine.org                           */
/**************************************************************************/
/* Compiled with SPIRV_CROSS_NAMESPACE_OVERRIDE=spirv_cross_wgsl and C++  */
/* exceptions enabled (spirv-cross reports errors by throwing).  Wraps    */
/* CompilerWGSL behind a simple interface so that the main Godot driver   */
/* code never includes spirv-cross headers.                               */
/**************************************************************************/

#include "spirv_cross_wgsl_wrapper.h"

#include "thirdparty/spirv-cross-wgsl/spirv_wgsl.hpp"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

static char *dup_string(const std::string &p_str) {
	char *out = (char *)malloc(p_str.size() + 1);
	if (out) {
		memcpy(out, p_str.c_str(), p_str.size() + 1);
	}
	return out;
}

char *spirv_cross_wgsl_spirv_to_wgsl(const uint32_t *p_spirv_words, size_t p_word_count, char **r_error) {
	try {
		SPIRV_CROSS_NAMESPACE::CompilerWGSL compiler(p_spirv_words, p_word_count);
		return dup_string(compiler.compile());
	} catch (const std::exception &e) {
		if (r_error) {
			*r_error = dup_string(e.what());
		}
		return nullptr;
	}
}
