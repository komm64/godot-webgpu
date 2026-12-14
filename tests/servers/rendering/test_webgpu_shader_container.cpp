/**************************************************************************/
/*  test_webgpu_shader_container.cpp                                      */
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

TEST_FORCE_LINK(test_webgpu_shader_container)

#ifdef TOOLS_ENABLED

#include "drivers/webgpu/rendering_shader_container_webgpu.h"
#include "drivers/webgpu/spirv_preprocess.h"

namespace TestWebGPUShaderContainer {

class BakedContainer : public RenderingShaderContainerWebGPU {
	uint32_t _format_version() const override {
		return (header_data.flags & HEADER_FLAG_BUDGET_AWARE) ? FORMAT_VERSION : 3;
	}

public:
	PackedByteArray bake(bool p_budget_aware, const char *p_wgsl) {
		header_data.flags = HEADER_FLAG_HAS_WGSL;
		if (p_budget_aware) {
			header_data.flags |= HEADER_FLAG_BUDGET_AWARE;
		}
		shaders.resize(1);
		shaders.write[0].shader_stage = RDC::SHADER_STAGE_FRAGMENT;
		stage_wgsl.resize(1);
		stage_wgsl[0] = CharString(p_wgsl);
		return to_bytes();
	}
};

TEST_CASE("[WebGPU] Reject incompatible WGSL-only stages before accepting the cached shader") {
	Ref<BakedContainer> baker;
	baker.instantiate();
	Ref<RenderingShaderContainerWebGPU> legacy;
	legacy.instantiate();
	Ref<RenderingShaderContainerWebGPU> portable;
	portable.instantiate();
	Ref<RenderingShaderContainerWebGPU> marked;
	marked.instantiate();
	REQUIRE(legacy->from_bytes(baker->bake(false, "// legacy")));
	REQUIRE(portable->from_bytes(baker->bake(true, "// portable")));
	REQUIRE(marked->from_bytes(baker->bake(true, "// WebGPU texture budget: 48\n// marked")));

	const uint32_t saved_budget = spirv_preprocess::get_texture_budget();
	spirv_preprocess::set_texture_budget(48);
	CHECK(legacy->is_texture_budget_compatible());
	CHECK(marked->is_texture_budget_compatible());

	spirv_preprocess::set_texture_budget(16);
	CHECK_FALSE(legacy->is_texture_budget_compatible());
	CHECK(portable->is_texture_budget_compatible());
	CHECK_FALSE(marked->is_texture_budget_compatible());
	// A stage with retained SPIR-V can still be translated for this device.
	legacy->shaders.write[0].code_compressed_bytes.resize(4);
	marked->shaders.write[0].code_compressed_bytes.resize(4);
	CHECK(legacy->is_texture_budget_compatible());
	CHECK(marked->is_texture_budget_compatible());
	CHECK(legacy->get_stage_wgsl(0).length() == 0);
	CHECK(marked->get_stage_wgsl(0).length() == 0);
	spirv_preprocess::set_texture_budget(saved_budget);
}

} // namespace TestWebGPUShaderContainer

#endif // TOOLS_ENABLED
