/**************************************************************************/
/*  rendering_shader_container_webgpu.h                                   */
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

#pragma once

#include "drivers/webgpu/spirv_to_wgsl.h"
#include "servers/rendering/rendering_shader_container.h"

class RenderingShaderContainerWebGPU : public RenderingShaderContainer {
	GDSOFTCLASS(RenderingShaderContainerWebGPU, RenderingShaderContainer);

public:
	// Increase it whenever the layout of the data below or the WGSL conventions change.
	static constexpr uint32_t FORMAT_VERSION = 20;
	// The shared loader accepts containers with an older format version, but this driver only reads
	// its own layout. The version is part of the format so that every other version is refused.
	static constexpr uint32_t FORMAT_MAGIC = 0x57475000 + FORMAT_VERSION; // 'WGP' + version
	// WebGPU has no multiview: the translator reads gl_ViewIndex from this override.
	static constexpr uint32_t VIEW_INDEX_CONSTANT_ID = 65535;

	struct HeaderData {
		uint32_t push_constant_group = UINT32_MAX;
		uint32_t push_constant_binding = 0;
		uint32_t push_constant_size = 0; // Rounded up to 16 bytes, or 0 if unused.
		uint32_t push_constant_stages = 0; // BitField<RDC::ShaderStage>
		uint32_t total_binding_stages_count = 0; // Number of uint32_t entries in binding_stages.
	};

	struct UniformData {
		uint32_t rd_type = 0; // RDC::UniformType
		uint32_t rd_binding = 0;
		uint32_t wgpu_binding = 0; // First WebGPU binding in group (= set index).
		// Total consecutive WebGPU bindings allocated for this uniform:
		// - 1 for buffers;
		// - N for texture / sampler / storage image / input attachment arrays of length N;
		// - 2*N for SAMPLER_WITH_TEXTURE of length N, laid out as N consecutive texture
		//   bindings [wgpu_binding, wgpu_binding + N) followed by N consecutive sampler
		//   bindings [wgpu_binding + N, wgpu_binding + 2*N).
		uint32_t binding_count = 0;
		uint32_t stages = 0; // BitField<RDC::ShaderStage>
		uint32_t writable = 0; // 0 or 1, as declared. The same for all shaders that can share a uniform set.
		uint32_t layout_writable = 0; // 0 or 1. Storage buffers are read-only if the vertex stage uses them.
		uint32_t view_dimension = 0; // WebGPUTextureViewDim
		uint32_t sample_kind = 0; // WebGPUTextureSampleKind
		uint32_t sampler_kind = 0; // WebGPUSamplerKind
		uint32_t multisampled = 0; // 0 or 1
		uint32_t storage_format = 0; // RDC::DataFormat
		uint32_t storage_access = 0; // WebGPUStorageAccess
		// Offset into WebGPUShaderManifest::binding_stages; length is binding_count.
		// Each entry is a BitField<RDC::ShaderStage> of stages whose WGSL references that dense binding.
		uint32_t binding_stages_offset = 0;
		// Float alias binding of a depth texture that is also sampled without a comparison
		// (UINT32_MAX if none), and the stages that read it. The driver binds a float copy there.
		uint32_t depth_alias_binding = UINT32_MAX;
		uint32_t depth_alias_stages = 0;
		WebGPUCondition depth_alias_condition;
	};

	struct WebGPUShaderManifest {
		HeaderData header;
		Vector<Vector<UniformData>> uniform_sets;
		Vector<uint32_t> binding_stages;
	};

private:
	static constexpr uint32_t MAX_BIND_GROUPS = 4;
	static constexpr uint32_t PUSH_CONSTANT_GROUP = MAX_BIND_GROUPS - 1;
	static constexpr uint32_t MAX_BINDING = 1000; // maxBindingsPerBindGroup in WebGPU's default limits.
	static constexpr uint32_t MAX_BINDING_STAGES = 65536;

	HeaderData wgpu_header;
	Vector<UniformData> wgpu_uniforms_data;
	Vector<uint32_t> wgpu_binding_stages;

	bool _is_manifest_valid() const;

protected:
	virtual uint32_t _format() const override final;
	virtual uint32_t _format_version() const override final;
	virtual bool _set_code_from_spirv(const ReflectShader &p_shader) override final;

	virtual uint32_t _from_bytes_reflection_extra_data(const uint8_t *p_bytes) override final;
	virtual uint32_t _from_bytes_reflection_binding_uniform_extra_data_start(const uint8_t *p_bytes) override final;
	virtual uint32_t _from_bytes_reflection_binding_uniform_extra_data(const uint8_t *p_bytes, uint32_t p_index) override final;

	virtual bool _from_bytes_check_reflection_extra_data(const uint8_t *p_bytes, uint64_t p_size) const override final;
	virtual uint32_t _from_bytes_reflection_binding_uniform_extra_data_min_size() const override final;
	virtual bool _from_bytes_check_finished() const override final;

	virtual uint32_t _to_bytes_reflection_extra_data(uint8_t *p_bytes) const override final;
	virtual uint32_t _to_bytes_reflection_binding_uniform_extra_data(uint8_t *p_bytes, uint32_t p_index) const override final;

public:
	// Fails if the data is inconsistent, for example because the file it came from is damaged.
	bool get_webgpu_manifest(WebGPUShaderManifest &r_manifest) const;

	RenderingShaderContainerWebGPU() = default;
	virtual ~RenderingShaderContainerWebGPU() override = default;
};

class RenderingShaderContainerFormatWebGPU : public RenderingShaderContainerFormat {
	GDSOFTCLASS(RenderingShaderContainerFormatWebGPU, RenderingShaderContainerFormat);

public:
	virtual Ref<RenderingShaderContainer> create_container() const override final;
	virtual ShaderLanguageVersion get_shader_language_version() const override final;
	virtual ShaderSpirvVersion get_shader_spirv_version(ShaderStage p_stage) const override final;
	RenderingShaderContainerFormatWebGPU() = default;
	virtual ~RenderingShaderContainerFormatWebGPU() override = default;
};
