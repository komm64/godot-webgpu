/**************************************************************************/
/*  wgsl_storage_images.h                                                 */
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

#include <cstdint>
#include <string>

bool webgpu_wgsl_storage_texture_to_buffer(std::string &r_wgsl, uint32_t p_group, uint32_t p_binding, std::string &r_error);

// WebGPU enum suffix, WGSL spelling, channel type, bytes per texel.
// clang-format off
#define WEBGPU_WGSL_STORAGE_FORMATS(m_format) \
	m_format(R8Unorm, "r8unorm", 'f', 1), \
	m_format(R8Snorm, "r8snorm", 'f', 1), \
	m_format(R8Uint, "r8uint", 'u', 1), \
	m_format(R8Sint, "r8sint", 'i', 1), \
	m_format(RG8Unorm, "rg8unorm", 'f', 2), \
	m_format(RG8Snorm, "rg8snorm", 'f', 2), \
	m_format(RG8Uint, "rg8uint", 'u', 2), \
	m_format(RG8Sint, "rg8sint", 'i', 2), \
	m_format(RGBA8Unorm, "rgba8unorm", 'f', 4), \
	m_format(RGBA8Snorm, "rgba8snorm", 'f', 4), \
	m_format(RGBA8Uint, "rgba8uint", 'u', 4), \
	m_format(RGBA8Sint, "rgba8sint", 'i', 4), \
	m_format(BGRA8Unorm, "bgra8unorm", 'f', 4), \
	m_format(R16Uint, "r16uint", 'u', 2), \
	m_format(R16Sint, "r16sint", 'i', 2), \
	m_format(R16Float, "r16float", 'f', 2), \
	m_format(RG16Uint, "rg16uint", 'u', 4), \
	m_format(RG16Sint, "rg16sint", 'i', 4), \
	m_format(RG16Float, "rg16float", 'f', 4), \
	m_format(RGBA16Uint, "rgba16uint", 'u', 8), \
	m_format(RGBA16Sint, "rgba16sint", 'i', 8), \
	m_format(RGBA16Float, "rgba16float", 'f', 8), \
	m_format(R32Uint, "r32uint", 'u', 4), \
	m_format(R32Sint, "r32sint", 'i', 4), \
	m_format(R32Float, "r32float", 'f', 4), \
	m_format(RG32Uint, "rg32uint", 'u', 8), \
	m_format(RG32Sint, "rg32sint", 'i', 8), \
	m_format(RG32Float, "rg32float", 'f', 8), \
	m_format(RGBA32Uint, "rgba32uint", 'u', 16), \
	m_format(RGBA32Sint, "rgba32sint", 'i', 16), \
	m_format(RGBA32Float, "rgba32float", 'f', 16), \
	m_format(RGB10A2Unorm, "rgb10a2unorm", 'f', 4), \
	m_format(RGB10A2Uint, "rgb10a2uint", 'u', 4), \
	m_format(RG11B10Ufloat, "rg11b10ufloat", 'f', 4)
// clang-format on
