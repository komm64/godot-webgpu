// SPDX-License-Identifier: MIT
// Single-threaded sidecar: no SPIRV-Cross symbols or exception ABI in the engine.
#include "spirv_wgsl.hpp"

static std::string result;

extern "C" const char *translation_error() {
	return result.c_str();
}

extern "C" const char *translate(const uint32_t *words, uint32_t count) {
	try {
		spirv_cross::CompilerWGSL compiler(words, count);
		auto options = compiler.get_common_options();
		options.vertex.flip_vert_y = true;
		compiler.set_common_options(options);
		result = compiler.compile();
		if (!compiler.get_warnings().empty()) {
			result = compiler.get_warnings().front().message;
			return nullptr;
		}
		return result.c_str();
	} catch (const std::exception &e) {
		result = e.what();
		return nullptr;
	}
}
