/**************************************************************************/
/*  webgpu_copy_scratch.h                                                 */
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

#include <webgpu/webgpu.h>

#include <cstdint>

// Intermediate storage for copies within one buffer, which WebGPU rejects.
// Small copies share a buffer that is kept. Larger ones get a temporary buffer,
// so that one big copy does not hold on to its memory.
class WebGPUCopyScratch {
	static constexpr uint64_t MAX_KEPT_SIZE = 1024 * 1024;

	WGPUBuffer buffer = nullptr;
	uint64_t capacity = 0;
	uint64_t last_use = 0;

public:
	template <typename Retire>
	void release(Retire p_retire) {
		if (buffer) {
			p_retire(buffer, last_use);
			buffer = nullptr;
			capacity = 0;
		}
	}

	template <typename Retire>
	bool copy(WGPUDevice p_device, WGPUCommandEncoder p_encoder, WGPUBuffer p_buffer, uint64_t p_src_offset, uint64_t p_dst_offset, uint64_t p_size, uint64_t p_generation, Retire p_retire) {
		if (p_size == 0) {
			return true;
		}
		WGPUBuffer scratch = buffer;
		if (p_size > capacity) {
			WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			desc.usage = WGPUBufferUsage_CopySrc | WGPUBufferUsage_CopyDst;
			desc.size = p_size;
			scratch = wgpuDeviceCreateBuffer(p_device, &desc);
			if (!scratch) {
				return false;
			}
			if (p_size <= MAX_KEPT_SIZE) {
				release(p_retire);
				buffer = scratch;
				capacity = p_size;
			}
		}
		// Copies execute in queue order. A later pair cannot overwrite the scratch before this pair reads it.
		wgpuCommandEncoderCopyBufferToBuffer(p_encoder, p_buffer, p_src_offset, scratch, 0, p_size);
		wgpuCommandEncoderCopyBufferToBuffer(p_encoder, scratch, 0, p_buffer, p_dst_offset, p_size);
		if (scratch == buffer) {
			last_use = p_generation;
		} else {
			p_retire(scratch, p_generation);
		}
		return true;
	}
};
