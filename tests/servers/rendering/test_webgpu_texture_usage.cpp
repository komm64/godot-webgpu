/**************************************************************************/
/*  test_webgpu_texture_usage.cpp                                       */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_webgpu_texture_usage)

#include "modules/modules_enabled.gen.h"

#if (defined(TOOLS_ENABLED) || defined(WEBGPU_ENABLED)) && defined(MODULE_GLSLANG_ENABLED)
#include "drivers/webgpu/rendering_shader_container_webgpu.h"
#include "modules/glslang/shader_compile.h"

namespace TestWebGPUTextureUsage {

TEST_CASE("[WebGPU] Texture usage follows image arguments through helper functions") {
	const String source = R"GLSL(
#version 450
#extension GL_EXT_samplerless_texture_functions : require

layout(local_size_x = 1) in;
layout(set = 0, binding = 0) uniform texture2D load_a;
layout(set = 0, binding = 1) uniform texture2D load_b;
layout(set = 0, binding = 2) uniform texture2D sampled;
layout(set = 0, binding = 3) uniform sampler smp;
layout(set = 0, binding = 4) uniform texture2D mixed;
layout(set = 0, binding = 5) uniform texture2D direct_load;
layout(set = 0, binding = 6) uniform texture2D images[2];
layout(set = 0, binding = 7) uniform sampler2D combined_fetch;
layout(set = 0, binding = 8) uniform sampler2D combined_sample;
layout(set = 0, binding = 9, std430) buffer Results { float values[8]; } result;

float leaf(texture2D t) {
	return texelFetch(t, ivec2(0), 0).r;
}
float nested(texture2D t) {
	return leaf(t) + float(textureSize(t, 0).x);
}
float combined_leaf(sampler2D t) {
	return texelFetch(t, ivec2(0), 0).r;
}
float sample_leaf(texture2D t, sampler s) {
	return textureLod(sampler2D(t, s), vec2(0.5), 0.0).r;
}
void main() {
	result.values[0] = nested(load_a);
	result.values[1] = nested(load_b);
	result.values[2] = sample_leaf(sampled, smp);
	result.values[3] = nested(mixed) + sample_leaf(mixed, smp);
	result.values[4] = texelFetch(direct_load, ivec2(0), 0).r;
	result.values[5] = texelFetch(images[gl_GlobalInvocationID.x & 1u], ivec2(0), 0).r;
	result.values[6] = combined_leaf(combined_fetch);
	result.values[7] = textureLod(combined_sample, vec2(0.5), 0.0).r;
}
)GLSL";

	RenderingShaderContainerFormatWebGPU format;
	using RDC = RenderingDeviceCommons;
	RDC::ShaderStageSPIRVData stage;
	stage.shader_stage = RDC::SHADER_STAGE_COMPUTE;
	String error;
	stage.spirv = compile_glslang_shader(stage.shader_stage, source, format.get_shader_language_version(), format.get_shader_spirv_version(stage.shader_stage), &error);
	INFO(error);
	REQUIRE_FALSE(stage.spirv.is_empty());

	Vector<RDC::ShaderStageSPIRVData> stages;
	stages.push_back(stage);
	Ref<RenderingShaderContainer> baked = format.create_container();
	REQUIRE(baked->set_code_from_spirv("texture_usage_test", stages));

	// Exercise the metadata that gets serialized by the baker and read by the driver.
	Ref<RenderingShaderContainerWebGPU> restored = format.create_container();
	REQUIRE(restored.is_valid());
	REQUIRE(restored->from_bytes(baked->to_bytes()));
	RenderingShaderContainerWebGPU::WebGPUShaderManifest manifest;
	REQUIRE(restored->get_webgpu_manifest(manifest));
	REQUIRE(manifest.uniform_sets.size() == 1);

	struct Expected {
		uint32_t binding;
		WebGPUTextureSampleKind kind;
	};
	const Expected expected[] = {
		{ 0, WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT },
		{ 1, WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT },
		{ 2, WEBGPU_SAMPLE_KIND_FLOAT },
		{ 4, WEBGPU_SAMPLE_KIND_FLOAT },
		{ 5, WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT },
		{ 6, WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT },
		{ 7, WEBGPU_SAMPLE_KIND_UNFILTERABLE_FLOAT },
		{ 8, WEBGPU_SAMPLE_KIND_FLOAT },
	};
	for (const Expected &entry : expected) {
		CAPTURE(entry.binding);
		bool found = false;
		for (const RenderingShaderContainerWebGPU::UniformData &uniform : manifest.uniform_sets[0]) {
			if (uniform.rd_binding == entry.binding) {
				CHECK(uniform.sample_kind == uint32_t(entry.kind));
				found = true;
				break;
			}
		}
		CHECK(found);
	}
}

TEST_CASE("[WebGPU] Texture usage follows image arguments including gather and query-only") {
	// Gather is sampling even when the image arrives through a helper parameter.
	// Querying only the image size must not be mistaken for sampling.
	const String source = R"GLSL(
#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform texture2D gather_tex;
layout(set = 0, binding = 1) uniform sampler smp;
layout(set = 0, binding = 2) uniform texture2D query_tex;

vec4 gather_helper(texture2D t, sampler s) {
	return textureGather(sampler2D(t, s), vec2(0.5));
}
float query_helper(texture2D t) {
	return float(textureSize(t, 0).x);
}
void main() {
	color = gather_helper(gather_tex, smp) + vec4(query_helper(query_tex));
}
)GLSL";

	RenderingShaderContainerFormatWebGPU format;
	using RDC = RenderingDeviceCommons;
	String error;
	const Vector<uint8_t> spirv = compile_glslang_shader(RDC::SHADER_STAGE_FRAGMENT, source, format.get_shader_language_version(), format.get_shader_spirv_version(RDC::SHADER_STAGE_FRAGMENT), &error);
	INFO(error);
	REQUIRE_FALSE(spirv.is_empty());

	WebGPUSpirvToWgslOptions options;
	for (uint32_t i = 0; i < 3; i++) {
		WebGPUBindingRemap remap;
		remap.rd_binding = i;
		remap.wgpu_binding = i;
		options.remaps.push_back(remap);
	}
	String wgsl;
	LocalVector<WebGPUResourceUsage> usages;
	REQUIRE(webgpu_spirv_to_wgsl(reinterpret_cast<const uint32_t *>(spirv.ptr()), spirv.size() / sizeof(uint32_t), options, wgsl, usages, error) == OK);
	bool found_gather = false;
	bool found_query = false;
	for (const WebGPUResourceUsage &usage : usages) {
		if (usage.rd_binding == 0) {
			CHECK(usage.sampled);
			CHECK_FALSE(usage.loaded);
			found_gather = true;
		} else if (usage.rd_binding == 2) {
			CHECK_FALSE(usage.sampled);
			CHECK_FALSE(usage.loaded);
			found_query = true;
		}
	}
	CHECK(found_gather);
	CHECK(found_query);
}

} // namespace TestWebGPUTextureUsage
#endif
