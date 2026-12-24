/**************************************************************************/
/*  webgpu_command_list.h                                                 */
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

#include "core/math/color.h"
#include "core/math/rect2i.h"
#include "core/templates/local_vector.h"
#include "servers/rendering/rendering_device_driver.h"

#include <cstdint>
#include <cstring>

struct WebGPUCommandList {
	enum class CmdType : uint8_t {
		// Transfer / copy / clear commands.
		CLEAR_BUFFER,
		COPY_BUFFER,
		COPY_TEXTURE,
		COPY_BUFFER_TO_TEXTURE,
		COPY_TEXTURE_TO_BUFFER,
		RESOLVE_TEXTURE,
		CLEAR_COLOR_TEXTURE,
		CLEAR_DEPTH_STENCIL_TEXTURE,

		// Render pass lifecycle.
		BEGIN_RENDER_PASS,
		NEXT_RENDER_SUBPASS,
		END_RENDER_PASS,

		// Render dynamic state and buffer bindings.
		SET_VIEWPORT,
		SET_SCISSOR,
		CLEAR_ATTACHMENTS,
		BIND_VERTEX_BUFFERS,
		BIND_INDEX_BUFFER,
		SET_BLEND_CONSTANTS,
		SET_LINE_WIDTH,

		// C2c: render pipelines, bindings, push constants, draws.
		BIND_RENDER_PIPELINE,
		BIND_RENDER_UNIFORM_SETS,
		BIND_PUSH_CONSTANTS,
		DRAW,
		DRAW_INDEXED,
		DRAW_INDIRECT,
		DRAW_INDEXED_INDIRECT,
		DRAW_INDIRECT_COUNT,
		DRAW_INDEXED_INDIRECT_COUNT,

		// C2c: compute pipelines, bindings, dispatches.
		BIND_COMPUTE_PIPELINE,
		BIND_COMPUTE_UNIFORM_SETS,
		DISPATCH,
		DISPATCH_INDIRECT,

		WRITE_TIMESTAMP,
	};

	struct VertexBufferBinding {
		RDD::BufferID buffer;
		uint64_t offset = 0;
	};

	struct Cmd {
		CmdType type = CmdType::END_RENDER_PASS;
		// Primary variable-size payload in arena (regions, clear values, bindings, etc.).
		uint32_t data_offset = 0;
		uint32_t data_count = 0;
		// Secondary variable-size payload in arena (clear overrides on pass/subpass, rects on CLEAR_ATTACHMENTS).
		uint32_t aux_offset = 0;
		uint32_t aux_count = 0;

		union {
			struct {
				RDD::BufferID buffer;
				uint64_t offset;
				uint64_t size;
			} clear_buffer;

			struct {
				RDD::BufferID src_buffer;
				RDD::BufferID dst_buffer;
			} copy_buffer;

			struct {
				RDD::TextureID src_texture;
				RDD::TextureID dst_texture;
			} copy_texture;

			struct {
				RDD::BufferID buffer;
				RDD::TextureID texture;
			} copy_buffer_texture;

			struct {
				RDD::TextureID src_texture;
				RDD::TextureID dst_texture;
				uint32_t src_layer;
				uint32_t src_mipmap;
				uint32_t dst_layer;
				uint32_t dst_mipmap;
			} resolve_texture;

			struct {
				RDD::TextureID texture;
				Color color;
				RDD::TextureSubresourceRange subresources;
			} clear_color_texture;

			struct {
				RDD::TextureID texture;
				float depth;
				uint8_t stencil;
				RDD::TextureSubresourceRange subresources;
			} clear_depth_stencil_texture;

			struct {
				RDD::RenderPassID render_pass;
				RDD::FramebufferID framebuffer;
				Rect2i rect;
			} begin_render_pass;

			struct {
				Rect2i rect;
			} viewport_scissor;

			struct {
				RDD::BufferID buffer;
				RDD::IndexBufferFormat format;
				uint64_t offset;
			} bind_index_buffer;

			struct {
				Color constants;
			} blend_constants;

			struct {
				float width;
			} line_width;

			// C2c payloads.
			struct {
				RDD::PipelineID pipeline;
			} bind_pipeline;

			// UniformSetIDs are stored in [data_offset, data_count];
			// per-dynamic-buffer slice indices (uint32_t) are stored in [aux_offset, aux_count].
			struct {
				RDD::ShaderID shader;
				uint32_t first_set_index;
				uint32_t set_count;
			} bind_uniform_sets;

			// Push constant words (uint32_t) are stored in [data_offset, data_count].
			struct {
				RDD::ShaderID shader;
				uint32_t first_index;
			} push_constants;

			struct {
				uint32_t vertex_count;
				uint32_t instance_count;
				uint32_t base_vertex;
				uint32_t first_instance;
			} draw;

			struct {
				uint32_t index_count;
				uint32_t instance_count;
				uint32_t first_index;
				int32_t vertex_offset;
				uint32_t first_instance;
			} draw_indexed;

			struct {
				RDD::BufferID indirect_buffer;
				uint64_t offset;
				RDD::BufferID count_buffer;
				uint64_t count_buffer_offset;
				uint32_t draw_count;
				uint32_t stride;
			} draw_indirect;

			struct {
				uint32_t x_groups;
				uint32_t y_groups;
				uint32_t z_groups;
			} dispatch;

			struct {
				RDD::BufferID indirect_buffer;
				uint64_t offset;
			} dispatch_indirect;

			struct {
				RDD::QueryPoolID pool;
				uint32_t index;
			} write_timestamp;
		};

		Cmd() {
			memset((void *)this, 0, sizeof(Cmd));
			type = CmdType::END_RENDER_PASS;
		}
		// Every payload is plain data; the union's members only lack trivial constructors.
		Cmd(const Cmd &p_other) { memcpy((void *)this, (const void *)&p_other, sizeof(Cmd)); }
		Cmd &operator=(const Cmd &p_other) {
			memcpy((void *)this, (const void *)&p_other, sizeof(Cmd));
			return *this;
		}
	};

	LocalVector<Cmd> cmds;
	LocalVector<uint8_t> arena;

	// Recording-time state.
	bool is_secondary = false;
	RDD::RenderPassID secondary_render_pass;
	uint32_t secondary_subpass = 0;
	RDD::FramebufferID secondary_framebuffer;

	bool in_render_pass = false;
	uint32_t current_pass_cmd_idx = UINT32_MAX;
	uint32_t current_subpass = 0;
	bool subpass_has_draw = false;
	RDD::RenderPassID current_render_pass;
	RDD::FramebufferID current_framebuffer;

	void clear();
	uint32_t alloc_arena(uint32_t p_bytes);
	void append_secondary(const WebGPUCommandList &p_secondary);

	template <typename T>
	uint32_t push_array(const T *p_data, uint32_t p_count) {
		if (p_count == 0 || !p_data) {
			return 0;
		}
		const uint32_t bytes = p_count * uint32_t(sizeof(T));
		const uint32_t offset = alloc_arena(bytes);
		memcpy(arena.ptr() + offset, p_data, bytes);
		return offset;
	}

	template <typename T>
	const T *get_array(uint32_t p_offset) const {
		return reinterpret_cast<const T *>(arena.ptr() + p_offset);
	}
};
