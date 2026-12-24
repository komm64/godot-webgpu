/**************************************************************************/
/*  webgpu_command_list.cpp                                               */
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

#include "webgpu_command_list.h"

static bool _is_draw_cmd(WebGPUCommandList::CmdType p_type) {
	switch (p_type) {
		case WebGPUCommandList::CmdType::DRAW:
		case WebGPUCommandList::CmdType::DRAW_INDEXED:
		case WebGPUCommandList::CmdType::DRAW_INDIRECT:
		case WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT:
		case WebGPUCommandList::CmdType::DRAW_INDIRECT_COUNT:
		case WebGPUCommandList::CmdType::DRAW_INDEXED_INDIRECT_COUNT:
			return true;
		default:
			return false;
	}
}

void WebGPUCommandList::clear() {
	cmds.clear();
	arena.clear();
	is_secondary = false;
	secondary_render_pass = RDD::RenderPassID();
	secondary_subpass = 0;
	secondary_framebuffer = RDD::FramebufferID();
	in_render_pass = false;
	current_pass_cmd_idx = UINT32_MAX;
	current_subpass = 0;
	subpass_has_draw = false;
	current_render_pass = RDD::RenderPassID();
	current_framebuffer = RDD::FramebufferID();
}

uint32_t WebGPUCommandList::alloc_arena(uint32_t p_bytes) {
	const uint32_t aligned = (arena.size() + 7U) & ~7U;
	const uint32_t new_size = aligned + p_bytes;
	arena.resize(new_size);
	return aligned;
}

void WebGPUCommandList::append_secondary(const WebGPUCommandList &p_secondary) {
	if (p_secondary.cmds.is_empty()) {
		return;
	}

	uint32_t base_offset = 0;
	if (!p_secondary.arena.is_empty()) {
		base_offset = alloc_arena(p_secondary.arena.size());
		memcpy(arena.ptr() + base_offset, p_secondary.arena.ptr(), p_secondary.arena.size());
	}

	const uint32_t old_count = cmds.size();
	cmds.resize(old_count + p_secondary.cmds.size());
	for (uint32_t i = 0; i < p_secondary.cmds.size(); i++) {
		Cmd c = p_secondary.cmds[i];
		if (c.data_count > 0) {
			c.data_offset += base_offset;
		}
		if (c.aux_count > 0) {
			c.aux_offset += base_offset;
		}
		if (_is_draw_cmd(c.type) || c.type == CmdType::CLEAR_ATTACHMENTS) {
			subpass_has_draw = true;
		}
		cmds[old_count + i] = c;
	}
}
