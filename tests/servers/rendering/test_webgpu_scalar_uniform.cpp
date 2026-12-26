/**************************************************************************/
/*  test_webgpu_scalar_uniform.cpp                                      */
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

TEST_FORCE_LINK(test_webgpu_scalar_uniform)

#include "modules/modules_enabled.gen.h"

#if (defined(TOOLS_ENABLED) || defined(WEBGPU_ENABLED)) && defined(MODULE_GLSLANG_ENABLED)
#include "drivers/webgpu/rendering_shader_container_webgpu.h"
#include "modules/glslang/shader_compile.h"

namespace TestWebGPUScalarUniform {

TEST_CASE("[WebGPU] Scalar uniform vectors spanning raw words survive shader baking") {
	const String source = R"GLSL(
#version 450
#extension GL_EXT_scalar_block_layout : require
layout(local_size_x = 1) in;
layout(set = 0, binding = 0, scalar) uniform ScalarHost {
	float a;
	uint b;
	int c;
	vec3 cross_vector;
	uint tail;
} u;
layout(push_constant, scalar) uniform ScalarPush {
	uint head;
	ivec4 cross_vector;
	float tail;
} pc;
layout(set = 0, binding = 1, std430) buffer Result { uint words[13]; } dst;
void main() {
	dst.words[0] = floatBitsToUint(u.a);
	dst.words[1] = u.b;
	dst.words[2] = uint(u.c);
	dst.words[3] = floatBitsToUint(u.cross_vector.x);
	dst.words[4] = floatBitsToUint(u.cross_vector.y);
	dst.words[5] = floatBitsToUint(u.cross_vector.z);
	dst.words[6] = u.tail;
	dst.words[7] = pc.head;
	dst.words[8] = uint(pc.cross_vector.x);
	dst.words[9] = uint(pc.cross_vector.y);
	dst.words[10] = uint(pc.cross_vector.z);
	dst.words[11] = uint(pc.cross_vector.w);
	dst.words[12] = floatBitsToUint(pc.tail);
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
	REQUIRE(baked->set_code_from_spirv("scalar_uniform_test", stages));
	Ref<RenderingShaderContainerWebGPU> restored = format.create_container();
	REQUIRE(restored->from_bytes(baked->to_bytes()));

	// Reflection continues to expose the original host layout: SPIRV-Reflect rounds
	// the UBO length to 16 bytes; the push-constant length stays at 24 bytes.
	const RDC::ShaderReflection reflection = restored->get_shader_reflection();
	REQUIRE(reflection.uniform_sets.size() == 1);
	REQUIRE(reflection.uniform_sets[0].size() == 2);
	CHECK(reflection.uniform_sets[0][0].binding == 0);
	CHECK(reflection.uniform_sets[0][0].type == RDC::UNIFORM_TYPE_UNIFORM_BUFFER);
	CHECK(reflection.uniform_sets[0][0].length == 32);
	CHECK(reflection.push_constant_size == 24);

	RenderingShaderContainerWebGPU::WebGPUShaderManifest manifest;
	REQUIRE(restored->get_webgpu_manifest(manifest));
	CHECK(manifest.header.push_constant_group == 3);
	CHECK(manifest.header.push_constant_binding == 0);
	CHECK(manifest.header.push_constant_size == 32);

	REQUIRE(restored->shaders.size() == 1);
	const RenderingShaderContainer::Shader &shader = restored->shaders[0];
	PackedByteArray code;
	code.resize(shader.code_decompressed_size);
	REQUIRE(restored->decompress_code(shader.code_compressed_bytes.ptr(), shader.code_compressed_bytes.size(), shader.code_compression_flags, code.ptrw(), code.size()));
	const String wgsl = String::utf8(reinterpret_cast<const char *>(code.ptr()), code.size());
	CHECK(wgsl.contains("var<uniform> u_raw : array<vec4<u32>, 2>"));
	CHECK(wgsl.contains("var<uniform> pc_raw : array<vec4<u32>, 2>"));
	CHECK(wgsl.contains("vec3u(u_raw[0].w, u_raw[1].x, u_raw[1].y)"));
	CHECK(wgsl.contains("vec4u(pc_raw[0].y, pc_raw[0].z, pc_raw[0].w, pc_raw[1].x)"));
}

} // namespace TestWebGPUScalarUniform
#endif
