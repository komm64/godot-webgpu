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

#include "rendering_shader_container_webgpu.h"

#include "spirv_to_wgsl.h"

// RenderingShaderContainerWebGPU

uint32_t RenderingShaderContainerWebGPU::_format() const {
	return FORMAT_MAGIC;
}

uint32_t RenderingShaderContainerWebGPU::_format_version() const {
	return FORMAT_VERSION;
}

bool RenderingShaderContainerWebGPU::_set_code_from_spirv(const ReflectShader &p_shader) {
	const LocalVector<ReflectShaderStage> &stages = p_shader.shader_stages;
	shaders.resize(stages.size());

	for (uint32_t i = 0; i < stages.size(); i++) {
		const ReflectShaderStage &stage_data = stages[i];
		const RDC::ShaderStage stage = stage_data.shader_stage;
		const Span<uint32_t> spirv = stage_data.spirv();

		String wgsl;
		String error;
		const Error err = webgpu_spirv_to_wgsl(spirv.ptr(), spirv.size(), wgsl, error);
		if (err != OK) {
			ERR_PRINT(vformat("WebGPU: Failed to translate SPIR-V to WGSL for stage %s: %s", RDC::SHADER_STAGE_NAMES[stage], error));
			return false;
		}

		const CharString wgsl_utf8 = wgsl.utf8();
		const uint32_t wgsl_size = wgsl_utf8.length();

		Shader &shader = shaders.ptrw()[i];
		shader.shader_stage = stage;
		shader.code_compressed_bytes.resize(wgsl_size);
		if (wgsl_size > 0) {
			memcpy(shader.code_compressed_bytes.ptrw(), wgsl_utf8.get_data(), wgsl_size);
		}
		shader.code_compression_flags = 0;
		shader.code_decompressed_size = wgsl_size;
	}

	return true;
}

// RenderingShaderContainerFormatWebGPU

Ref<RenderingShaderContainer> RenderingShaderContainerFormatWebGPU::create_container() const {
	return memnew(RenderingShaderContainerWebGPU);
}

RenderingDeviceCommons::ShaderLanguageVersion RenderingShaderContainerFormatWebGPU::get_shader_language_version() const {
	return SHADER_LANGUAGE_VULKAN_VERSION_1_1;
}

RenderingDeviceCommons::ShaderSpirvVersion RenderingShaderContainerFormatWebGPU::get_shader_spirv_version() const {
	return SHADER_SPIRV_VERSION_1_4;
}
