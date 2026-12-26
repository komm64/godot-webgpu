/**************************************************************************/
/*  webgpu_texture_compression.h                                          */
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

enum class WebGPUTextureCompression {
	NONE,
	BC,
	ETC2,
	ASTC,
};

constexpr WebGPUTextureCompression webgpu_texture_compression(WGPUTextureFormat p_format) {
	switch (p_format) {
		case WGPUTextureFormat_BC1RGBAUnorm:
		case WGPUTextureFormat_BC1RGBAUnormSrgb:
		case WGPUTextureFormat_BC2RGBAUnorm:
		case WGPUTextureFormat_BC2RGBAUnormSrgb:
		case WGPUTextureFormat_BC3RGBAUnorm:
		case WGPUTextureFormat_BC3RGBAUnormSrgb:
		case WGPUTextureFormat_BC4RUnorm:
		case WGPUTextureFormat_BC4RSnorm:
		case WGPUTextureFormat_BC5RGUnorm:
		case WGPUTextureFormat_BC5RGSnorm:
		case WGPUTextureFormat_BC6HRGBUfloat:
		case WGPUTextureFormat_BC6HRGBFloat:
		case WGPUTextureFormat_BC7RGBAUnorm:
		case WGPUTextureFormat_BC7RGBAUnormSrgb:
			return WebGPUTextureCompression::BC;
		case WGPUTextureFormat_ETC2RGB8Unorm:
		case WGPUTextureFormat_ETC2RGB8UnormSrgb:
		case WGPUTextureFormat_ETC2RGB8A1Unorm:
		case WGPUTextureFormat_ETC2RGB8A1UnormSrgb:
		case WGPUTextureFormat_ETC2RGBA8Unorm:
		case WGPUTextureFormat_ETC2RGBA8UnormSrgb:
		case WGPUTextureFormat_EACR11Unorm:
		case WGPUTextureFormat_EACR11Snorm:
		case WGPUTextureFormat_EACRG11Unorm:
		case WGPUTextureFormat_EACRG11Snorm:
			return WebGPUTextureCompression::ETC2;
		case WGPUTextureFormat_ASTC4x4Unorm:
		case WGPUTextureFormat_ASTC4x4UnormSrgb:
		case WGPUTextureFormat_ASTC5x4Unorm:
		case WGPUTextureFormat_ASTC5x4UnormSrgb:
		case WGPUTextureFormat_ASTC5x5Unorm:
		case WGPUTextureFormat_ASTC5x5UnormSrgb:
		case WGPUTextureFormat_ASTC6x5Unorm:
		case WGPUTextureFormat_ASTC6x5UnormSrgb:
		case WGPUTextureFormat_ASTC6x6Unorm:
		case WGPUTextureFormat_ASTC6x6UnormSrgb:
		case WGPUTextureFormat_ASTC8x5Unorm:
		case WGPUTextureFormat_ASTC8x5UnormSrgb:
		case WGPUTextureFormat_ASTC8x6Unorm:
		case WGPUTextureFormat_ASTC8x6UnormSrgb:
		case WGPUTextureFormat_ASTC8x8Unorm:
		case WGPUTextureFormat_ASTC8x8UnormSrgb:
		case WGPUTextureFormat_ASTC10x5Unorm:
		case WGPUTextureFormat_ASTC10x5UnormSrgb:
		case WGPUTextureFormat_ASTC10x6Unorm:
		case WGPUTextureFormat_ASTC10x6UnormSrgb:
		case WGPUTextureFormat_ASTC10x8Unorm:
		case WGPUTextureFormat_ASTC10x8UnormSrgb:
		case WGPUTextureFormat_ASTC10x10Unorm:
		case WGPUTextureFormat_ASTC10x10UnormSrgb:
		case WGPUTextureFormat_ASTC12x10Unorm:
		case WGPUTextureFormat_ASTC12x10UnormSrgb:
		case WGPUTextureFormat_ASTC12x12Unorm:
		case WGPUTextureFormat_ASTC12x12UnormSrgb:
			return WebGPUTextureCompression::ASTC;
		default:
			return WebGPUTextureCompression::NONE;
	}
}
