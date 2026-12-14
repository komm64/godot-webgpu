/**************************************************************************/
/*  spirv_to_wgsl.h                                                       */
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

#include "core/string/ustring.h"

// Translates Godot's SPIR-V to WGSL: runs the spirv_preprocess passes, then
// spirv-cross-wgsl. Array expansion can depend on the texture budget;
// affected stages carry a budget marker with their WGSL. Thread-safe.
// Returns a malloc'd null-terminated string (caller frees), or nullptr with
// r_error set.
char *webgpu_spirv_to_wgsl(const uint8_t *p_spv, int p_size, String *r_error);

#ifdef WEBGPU_ENABLED
// Cached SPIR-V to WGSL translation provided by the WebGPU driver (precompiled
// table, in-memory cache, persistent disk cache). Thread-safe.
// Returns a malloc'd null-terminated string (caller frees), or nullptr on failure.
char *webgpu_spirv_to_wgsl_cached(const uint8_t *p_spv, int p_size);
#endif
