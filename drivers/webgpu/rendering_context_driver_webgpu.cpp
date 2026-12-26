/**************************************************************************/
/*  rendering_context_driver_webgpu.cpp                                   */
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

#include "rendering_context_driver_webgpu.h"

#include "rendering_device_driver_webgpu.h"

#include <emscripten.h>

static uint32_t _match_vendor(const String &p_vendor) {
	String v = p_vendor.to_lower();
	if (v.contains("nvidia")) {
		return RenderingContextDriver::Vendor::VENDOR_NVIDIA;
	}
	if (v.contains("imagination") || v.contains("imgtec")) {
		return RenderingContextDriver::Vendor::VENDOR_IMGTEC;
	}
	if (v.contains("amd") || v == "ati" || v.begins_with("ati ")) {
		return RenderingContextDriver::Vendor::VENDOR_AMD;
	}
	if (v.contains("intel")) {
		return RenderingContextDriver::Vendor::VENDOR_INTEL;
	}
	if (v.contains("apple")) {
		return RenderingContextDriver::Vendor::VENDOR_APPLE;
	}
	if (v.contains("qualcomm")) {
		return RenderingContextDriver::Vendor::VENDOR_QUALCOMM;
	}
	if (v.contains("arm")) {
		return RenderingContextDriver::Vendor::VENDOR_ARM;
	}
	if (v.contains("microsoft")) {
		return RenderingContextDriver::Vendor::VENDOR_MICROSOFT;
	}
	return RenderingContextDriver::Vendor::VENDOR_UNKNOWN;
}

Error RenderingContextDriverWebGPU::initialize() {
	WGPUInstanceDescriptor inst_desc = WGPU_INSTANCE_DESCRIPTOR_INIT;
	instance = wgpuCreateInstance(&inst_desc);
	ERR_FAIL_NULL_V_MSG(instance, ERR_CANT_CREATE, "WebGPU: failed to create the instance.");

	device_handle = (WGPUDevice)(uintptr_t)EM_ASM_PTR({
		var d = Module["preinitializedWebGPUDevice"];
		if (!d) {
			return 0;
		}
		return WebGPU["importJsDevice"](d);
	});
	if (!device_handle) {
		wgpuInstanceRelease(instance);
		instance = nullptr;
	}
	ERR_FAIL_NULL_V_MSG(device_handle, ERR_CANT_CREATE, "WebGPU: no device; the loader must request it before the engine starts.");

	queue = wgpuDeviceGetQueue(device_handle);
	if (!queue) {
		wgpuDeviceRelease(device_handle);
		device_handle = nullptr;
		wgpuInstanceRelease(instance);
		instance = nullptr;
	}
	ERR_FAIL_NULL_V_MSG(queue, ERR_CANT_CREATE, "WebGPU: failed to get device queue.");

	char vendor_buf[128] = {};
	char arch_buf[128] = {};
	char desc_buf[256] = {};
	EM_ASM({
		var info = Module["webgpuAdapterInfo"];
		if (!info) {
			return;
		}
		if (info["vendor"]) {
			stringToUTF8(String(info["vendor"]), $0, $1);
		}
		if (info["architecture"]) {
			stringToUTF8(String(info["architecture"]), $2, $3);
		}
		if (info["description"]) {
			stringToUTF8(String(info["description"]), $4, $5);
		} }, vendor_buf, sizeof(vendor_buf), arch_buf, sizeof(arch_buf), desc_buf, sizeof(desc_buf));

	String vendor_str = String::utf8(vendor_buf).strip_edges();
	String arch_str = String::utf8(arch_buf).strip_edges();
	String desc_str = String::utf8(desc_buf).strip_edges();

	if (!desc_str.is_empty()) {
		device.name = desc_str;
	} else if (!vendor_str.is_empty() && !arch_str.is_empty()) {
		device.name = vendor_str + " " + arch_str;
	} else if (!vendor_str.is_empty()) {
		device.name = vendor_str;
	} else if (!arch_str.is_empty()) {
		device.name = arch_str;
	} else {
		device.name = "WebGPU";
	}
	device.vendor = _match_vendor(vendor_str);
	device.type = DEVICE_TYPE_OTHER;

	return OK;
}

const RenderingContextDriver::Device &RenderingContextDriverWebGPU::device_get(uint32_t p_device_index) const {
	DEV_ASSERT(p_device_index == 0);
	return device;
}

uint32_t RenderingContextDriverWebGPU::device_get_count() const {
	return 1;
}

bool RenderingContextDriverWebGPU::device_supports_present(uint32_t p_device_index, SurfaceID p_surface) const {
	return p_device_index == 0;
}

RenderingDeviceDriver *RenderingContextDriverWebGPU::driver_create() {
	return memnew(RenderingDeviceDriverWebGPU(this));
}

void RenderingContextDriverWebGPU::driver_free(RenderingDeviceDriver *p_driver) {
	memdelete(p_driver);
}

RenderingContextDriver::SurfaceID RenderingContextDriverWebGPU::surface_create(const void *p_platform_data) {
	ERR_FAIL_NULL_V(instance, 0);
	const WindowPlatformData *wpd = static_cast<const WindowPlatformData *>(p_platform_data);
	const char *canvas_selector = (wpd && wpd->canvas_selector && wpd->canvas_selector[0] != '\0') ? wpd->canvas_selector : "#canvas";

	WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvas_desc = {};
	canvas_desc.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
	canvas_desc.selector = WGPUStringView{ canvas_selector, WGPU_STRLEN };

	WGPUSurfaceDescriptor surface_desc = {};
	surface_desc.nextInChain = &canvas_desc.chain;

	WGPUSurface wgpu_surface = wgpuInstanceCreateSurface(instance, &surface_desc);
	ERR_FAIL_NULL_V_MSG(wgpu_surface, 0, "WebGPU: failed to create surface from canvas.");

	Surface *surface = memnew(Surface);
	surface->surface = wgpu_surface;
	return SurfaceID(surface);
}

void RenderingContextDriverWebGPU::surface_set_size(SurfaceID p_surface, uint32_t p_width, uint32_t p_height) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	if (surface->width == p_width && surface->height == p_height) {
		return;
	}
	surface->width = p_width;
	surface->height = p_height;
	surface->needs_resize = true;
}

void RenderingContextDriverWebGPU::surface_set_vsync_mode(SurfaceID p_surface, DisplayServerEnums::VSyncMode p_vsync_mode) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	surface->vsync_mode = p_vsync_mode;
}

DisplayServerEnums::VSyncMode RenderingContextDriverWebGPU::surface_get_vsync_mode(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, DisplayServerEnums::VSYNC_ENABLED);
	return surface->vsync_mode;
}

void RenderingContextDriverWebGPU::surface_set_hdr_output_enabled(SurfaceID p_surface, bool p_enabled) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	if (surface->hdr_output == p_enabled) {
		return;
	}
	surface->hdr_output = p_enabled;
	surface->needs_resize = true;
}

bool RenderingContextDriverWebGPU::surface_get_hdr_output_enabled(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, false);
	return surface->hdr_output;
}

void RenderingContextDriverWebGPU::surface_set_hdr_output_reference_luminance(SurfaceID p_surface, float p_reference_luminance) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	surface->hdr_reference_luminance = p_reference_luminance;
}

float RenderingContextDriverWebGPU::surface_get_hdr_output_reference_luminance(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, 200.0f);
	return surface->hdr_reference_luminance;
}

void RenderingContextDriverWebGPU::surface_set_hdr_output_max_luminance(SurfaceID p_surface, float p_max_luminance) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	surface->hdr_max_luminance = p_max_luminance;
}

float RenderingContextDriverWebGPU::surface_get_hdr_output_max_luminance(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, 1000.0f);
	return surface->hdr_max_luminance;
}

void RenderingContextDriverWebGPU::surface_set_hdr_output_linear_luminance_scale(SurfaceID p_surface, float p_linear_luminance_scale) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	surface->hdr_linear_luminance_scale = p_linear_luminance_scale;
}

float RenderingContextDriverWebGPU::surface_get_hdr_output_linear_luminance_scale(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, 200.0f);
	return surface->hdr_linear_luminance_scale;
}

float RenderingContextDriverWebGPU::surface_get_hdr_output_max_value(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, 1.0f);
	if (!surface->hdr_output) {
		return 1.0f;
	}
	return MAX(surface->hdr_max_luminance / MAX(surface->hdr_reference_luminance, 1.0f), 1.0f);
}

uint32_t RenderingContextDriverWebGPU::surface_get_width(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, 0);
	return surface->width;
}

uint32_t RenderingContextDriverWebGPU::surface_get_height(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, 0);
	return surface->height;
}

void RenderingContextDriverWebGPU::surface_set_needs_resize(SurfaceID p_surface, bool p_needs_resize) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	surface->needs_resize = p_needs_resize;
}

bool RenderingContextDriverWebGPU::surface_get_needs_resize(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, false);
	return surface->needs_resize;
}

void RenderingContextDriverWebGPU::surface_destroy(SurfaceID p_surface) {
	Surface *surface = (Surface *)(p_surface);
	ERR_FAIL_NULL(surface);
	if (surface->surface) {
		wgpuSurfaceRelease(surface->surface);
	}
	memdelete(surface);
}

bool RenderingContextDriverWebGPU::is_debug_utils_enabled() const {
	return false;
}

WGPUSurface RenderingContextDriverWebGPU::surface_get_wgpu(SurfaceID p_surface) const {
	const Surface *surface = (const Surface *)(p_surface);
	ERR_FAIL_NULL_V(surface, nullptr);
	return surface->surface;
}

RenderingContextDriverWebGPU::RenderingContextDriverWebGPU() {}

RenderingContextDriverWebGPU::~RenderingContextDriverWebGPU() {
	if (queue) {
		wgpuQueueRelease(queue);
		queue = nullptr;
	}
	if (device_handle) {
		wgpuDeviceRelease(device_handle);
		device_handle = nullptr;
	}
	if (instance) {
		wgpuInstanceRelease(instance);
		instance = nullptr;
	}
}
