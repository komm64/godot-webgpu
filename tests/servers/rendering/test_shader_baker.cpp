/**************************************************************************/
/*  test_shader_baker.cpp                                                 */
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

TEST_FORCE_LINK(test_shader_baker)

#include "modules/modules_enabled.gen.h"

#if defined(TOOLS_ENABLED) && defined(VULKAN_ENABLED) && defined(MODULE_GLSLANG_ENABLED)
#include "core/io/marshalls.h"
#include "drivers/vulkan/rendering_shader_container_vulkan.h"
#include "editor/export/shader_baker/shader_baker_export_plugin.h"

namespace TestShaderBaker {

// Vulkan containers can store the original SPIR-V so the test can inspect the
// baked binary, without a GPU or a dependency on a particular editor driver.
class TargetFormat : public RenderingShaderContainerFormatVulkan {
public:
	ShaderLanguageVersion get_shader_language_version() const override { return SHADER_LANGUAGE_VULKAN_VERSION_1_3; }
	ShaderSpirvVersion get_shader_spirv_version(ShaderStage p_stage) const override { return SHADER_SPIRV_VERSION_1_6; }
};

class TestBaker : public ShaderBakerExportPlugin {
public:
	PackedByteArray bake(RenderingShaderContainerFormat &p_format) {
		WorkItem item;
		item.cache_path = "test";
		item.shader_name = "test_compute";
		item.stage_sources.resize(RenderingDeviceCommons::SHADER_STAGE_COMPUTE + 1);
		item.stage_sources.write[RenderingDeviceCommons::SHADER_STAGE_COMPUTE] = "#version 450\nlayout(local_size_x = 1) in;\nvoid main() {}";

		shader_work_results[item.cache_path].variant_data.resize(1);
		shader_container_format = &p_format;
		tasks_cancelled = false;
		_process_work_item(item);
		shader_container_format = nullptr;
		return shader_work_results[item.cache_path].variant_data[0];
	}
};

TEST_CASE("[ShaderBaker] Export bake uses the target format's SPIR-V version") {
	RenderingShaderContainerFormatVulkan web_equivalent; // Vulkan 1.1, SPIR-V 1.4.
	TargetFormat other_target; // Vulkan 1.3, SPIR-V 1.6.
	Ref<TestBaker> baker;
	baker.instantiate();

	for (RenderingShaderContainerFormatVulkan *format : { &web_equivalent, static_cast<RenderingShaderContainerFormatVulkan *>(&other_target) }) {
		format->set_debug_info_enabled(true); // Preserve the SPIR-V bytes instead of compressing them with SMOL-V.
		PackedByteArray bytes = baker->bake(*format);
		REQUIRE_FALSE(bytes.is_empty());
		Ref<RenderingShaderContainer> container = format->create_container();
		REQUIRE(container->from_bytes(bytes));
		REQUIRE(container->shaders.size() == 1);
		const PackedByteArray &spirv = container->shaders[0].code_compressed_bytes;
		REQUIRE(spirv.size() >= 5 * sizeof(uint32_t));
		CHECK(decode_uint32(spirv.ptr() + sizeof(uint32_t)) == uint32_t(format->get_shader_spirv_version(RenderingDeviceCommons::SHADER_STAGE_COMPUTE)));
	}
}

} // namespace TestShaderBaker
#endif // TOOLS_ENABLED && VULKAN_ENABLED && MODULE_GLSLANG_ENABLED
