/**************************************************************************/
/*  rendering_shader_container_webgpu.cpp                                 */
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

// Built in editors too (shader baker), so not guarded by WEBGPU_ENABLED.

#include "rendering_shader_container_webgpu.h"

#if defined(WEBGPU_BAKE_WGSL) || defined(WEBGPU_ENABLED)
#include "spirv_preprocess.h"
#include "spirv_to_wgsl.h"

#include <cstdlib>
#endif

bool RenderingShaderContainerWebGPU::_set_code_from_spirv(const ReflectShader &p_shader) {
	const uint32_t stage_count = p_shader.shader_stages.size();
	shaders.resize(stage_count);
	stage_wgsl.resize(stage_count);

	for (uint32_t i = 0; i < stage_count; i++) {
		const ReflectShaderStage &stage = p_shader.shader_stages[i];
		Vector<uint8_t> spirv_bytes = stage.spirv_data();
		shaders.write[i].shader_stage = stage.shader_stage;
		shaders.write[i].code_compression_flags = 0; // No compression.
		shaders.write[i].code_decompressed_size = 0; // 0 = not compressed (use raw bytes).
		shaders.write[i].code_compressed_bytes = spirv_bytes;

#if defined(WEBGPU_BAKE_WGSL) || defined(WEBGPU_ENABLED)
		header_data.flags |= HEADER_FLAG_HAS_WGSL | HEADER_FLAG_BUDGET_AWARE;
#ifdef WEBGPU_BAKE_WGSL
		// Baking: translate now so the browser skips Tint for this stage.
		String error;
		char *wgsl = webgpu_spirv_to_wgsl(spirv_bytes.ptr(), spirv_bytes.size(), &error);
#else
		// Runtime: translate here so ShaderRD workers run it off the device thread.
		char *wgsl = webgpu_spirv_to_wgsl_cached(spirv_bytes.ptr(), spirv_bytes.size());
#endif
		if (wgsl) {
			stage_wgsl[i] = CharString(wgsl);
			if (stage_wgsl[i].length() > 0 && !spirv_preprocess::has_frozen_spec_constants(wgsl) && !spirv_preprocess::has_texture_budget(wgsl)) {
				shaders.write[i].code_compressed_bytes.clear();
			}
			free(wgsl);
		}
#ifdef WEBGPU_BAKE_WGSL
		else {
			WARN_PRINT(vformat("WebGPU: SPIR-V to WGSL failed for '%s', left to the browser: %s", String(shader_name.get_data()), error));
		}
#endif
#endif
	}

	// Decide push constant bind group slot.
	if (p_shader.push_constant_size > 0) {
		// Convention: push constants use bind group 3, binding PUSH_CONSTANT_RING_BINDING (120).
		// Chosen high enough to avoid collision with split combined-sampler bindings
		// (original binding N → sampler@N*2, image@N*2+1; max reasonable N ~20 → max~41).
		// Must match the binding in spirv_preprocess::convert_push_constants_to_uniforms()
		// and PUSH_CONSTANT_RING_BINDING in rendering_device_driver_webgpu.h.
		header_data.push_constant_bind_group = 3;
		header_data.push_constant_binding = 120; // PUSH_CONSTANT_RING_BINDING
	} else {
		header_data.push_constant_bind_group = RenderingShaderContainerWebGPU::NO_PUSH_CONSTANTS;
		header_data.push_constant_binding = 120; // PUSH_CONSTANT_RING_BINDING
	}

	return true;
}

// =========================================================================
// Serialization
// =========================================================================

uint32_t RenderingShaderContainerWebGPU::_from_bytes_header_extra_data(const uint8_t *p_bytes) {
	if (p_bytes) {
		memcpy(&header_data, p_bytes, sizeof(HeaderData));
	}
	return sizeof(HeaderData);
}

uint32_t RenderingShaderContainerWebGPU::_to_bytes_header_extra_data(uint8_t *p_bytes) const {
	if (p_bytes) {
		memcpy(p_bytes, &header_data, sizeof(HeaderData));
	}
	return sizeof(HeaderData);
}

// Per stage: uint32 length, then the WGSL bytes padded to 4.
uint32_t RenderingShaderContainerWebGPU::_from_bytes_shader_extra_data(const uint8_t *p_bytes, uint32_t p_index) {
	if (!(header_data.flags & HEADER_FLAG_HAS_WGSL)) {
		return 0;
	}
	uint32_t length = 0;
	memcpy(&length, p_bytes, sizeof(uint32_t));
	if (stage_wgsl.size() <= p_index) {
		stage_wgsl.resize(p_index + 1);
	}
	CharString &wgsl = stage_wgsl[p_index];
	wgsl = CharString();
	if (length > 0) {
		wgsl.resize_uninitialized(length + 1);
		memcpy(wgsl.ptrw(), p_bytes + sizeof(uint32_t), length);
		wgsl.ptrw()[length] = 0;
	}
	return sizeof(uint32_t) + ((length + 3u) & ~3u);
}

uint32_t RenderingShaderContainerWebGPU::_to_bytes_shader_extra_data(uint8_t *p_bytes, uint32_t p_index) const {
	if (!(header_data.flags & HEADER_FLAG_HAS_WGSL)) {
		return 0;
	}
	const uint32_t length = p_index < stage_wgsl.size() ? uint32_t(stage_wgsl[p_index].length()) : 0;
	const uint32_t size = sizeof(uint32_t) + ((length + 3u) & ~3u);
	if (p_bytes) {
		memset(p_bytes, 0, size);
		memcpy(p_bytes, &length, sizeof(uint32_t));
		if (length > 0) {
			memcpy(p_bytes + sizeof(uint32_t), stage_wgsl[p_index].get_data(), length);
		}
	}
	return size;
}

// =========================================================================
// Public API
// =========================================================================

CharString RenderingShaderContainerWebGPU::get_stage_wgsl(uint32_t p_index) const {
	if (p_index >= stage_wgsl.size()) {
		return CharString();
	}
#if defined(WEBGPU_BAKE_WGSL) || defined(WEBGPU_ENABLED)
	// The driver already translates SPIR-V when the WGSL is absent. A legacy
	// container has no budget provenance; treat it as a miss on lower tiers.
	const uint32_t budget = spirv_preprocess::get_texture_budget();
	if (!(header_data.flags & HEADER_FLAG_BUDGET_AWARE) && budget != spirv_preprocess::DEFAULT_TEXTURE_BUDGET) {
		return CharString();
	}
	if (!spirv_preprocess::matches_texture_budget(stage_wgsl[p_index].get_data(), budget)) {
		return CharString();
	}
#endif
	return stage_wgsl[p_index];
}

bool RenderingShaderContainerWebGPU::is_texture_budget_compatible() const {
	// The common reader accepts older format versions. A v3 WGSL-only
	// stage rejected by get_stage_wgsl() has no SPIR-V to translate instead.
	for (int i = 0; i < shaders.size(); i++) {
		if (shaders[i].code_compressed_bytes.is_empty() && get_stage_wgsl(i).length() == 0) {
			return false;
		}
	}
	return true;
}

RenderingShaderContainerWebGPU::RenderingShaderContainerWebGPU() {
}

RenderingShaderContainerWebGPU::~RenderingShaderContainerWebGPU() {
}

