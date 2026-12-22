/**************************************************************************/
/*  library_godot_webgpu.js                                               */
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

const GodotWebGPU = {
	$GodotWebGPU__deps: ['$GodotRuntime'],
	$GodotWebGPU__postset: 'GodotWebGPU.patchViewUsage();',
	$GodotWebGPU: {
		running: false,
		rafId: 0,

		// emdawnwebgpu drops WGPUTextureViewDescriptor.usage. An sRGB view of a
		// storage-capable texture needs it: sRGB formats can't be storage-bound,
		// so such a view inherits the texture's usage minus STORAGE_BINDING.
		patchViewUsage: function () {
			if (typeof GPUTexture === 'undefined' || GPUTexture.prototype.godotViewUsage) {
				return;
			}
			const createView = GPUTexture.prototype.createView;
			const STORAGE = 0x08; // GPUTextureUsage.STORAGE_BINDING
			GPUTexture.prototype.godotViewUsage = true;
			GPUTexture.prototype.createView = function (p_desc) {
				if (p_desc && p_desc.usage === undefined && (this.usage & STORAGE)
						&& typeof p_desc.format === 'string' && p_desc.format.endsWith('-srgb') && p_desc.format !== this.format) {
					p_desc.usage = this.usage & ~STORAGE;
				}
				// emdawnwebgpu has no swizzle field either; the driver sets it
				// right before the call (godot_js_webgpu_next_view_swizzle).
				const swizzle = GodotWebGPU.nextSwizzle;
				if (swizzle) {
					GodotWebGPU.nextSwizzle = null;
					p_desc = Object.assign({}, p_desc, { swizzle: swizzle, usage: GPUTextureUsage.TEXTURE_BINDING });
				}
				return createView.call(this, p_desc);
			};
		},
		nextSwizzle: null,
		pipelinesReady: null,
	},

	godot_js_webgpu_has_feature__deps: ['$WebGPU'],
	godot_js_webgpu_has_feature__sig: 'ipp',
	godot_js_webgpu_has_feature: function (p_device, p_name) {
		return WebGPU.getJsObject(p_device).features.has(GodotRuntime.parseString(p_name)) ? 1 : 0;
	},

	godot_js_webgpu_next_view_swizzle__sig: 'vp',
	godot_js_webgpu_next_view_swizzle: function (p_code) {
		GodotWebGPU.nextSwizzle = GodotRuntime.parseString(p_code);
	},

	// fence_wait() suspends here through JSPI until the queue has finished all
	// submitted work. The driver's own AllowSpontaneous work-done callbacks were
	// registered earlier, so they have run by the time this resolves. Replaces
	// wgpuInstanceWaitAny, whose i64 future id and C++ state did not survive the
	// suspension (std::overflow_error from a corrupted local unordered_map).
	godot_js_webgpu_queue_wait__deps: ['$WebGPU'],
	godot_js_webgpu_queue_wait__sig: 'ip',
	godot_js_webgpu_queue_wait__async: true,
	godot_js_webgpu_queue_wait: (p_queue) => Asyncify.handleAsync(async () => {
		try {
			await WebGPU.getJsObject(p_queue).onSubmittedWorkDone();
			return 1;
		} catch (err) {
			console.error(err); // eslint-disable-line no-console
			return 0;
		}
	}),

	// A submission that uses pipelines still compiling suspends here; the callback
	// of the last one it needs calls godot_js_webgpu_pipelines_ready().
	godot_js_webgpu_pipelines_wait__sig: 'v',
	godot_js_webgpu_pipelines_wait__async: true,
	godot_js_webgpu_pipelines_wait: () => Asyncify.handleAsync(() => new Promise((resolve) => {
		GodotWebGPU.pipelinesReady = resolve;
	})),

	godot_js_webgpu_pipelines_ready__sig: 'v',
	godot_js_webgpu_pipelines_ready: function () {
		const resolve = GodotWebGPU.pipelinesReady;
		GodotWebGPU.pipelinesReady = null;
		resolve();
	},

	// fence_wait() copies what the GPU wrote into download buffers back to their
	// CPU shadows: map every range at once, copy, unmap. p_ranges holds
	// (offset, size) pairs; p_dsts the matching HEAPU8 destinations.
	godot_js_webgpu_buffers_read__deps: ['$WebGPU'],
	godot_js_webgpu_buffers_read__sig: 'iippp',
	godot_js_webgpu_buffers_read__async: true,
	godot_js_webgpu_buffers_read: (p_count, p_buffers, p_ranges, p_dsts) => Asyncify.handleAsync(async () => {
		const jobs = [];
		for (let i = 0; i < p_count; i++) {
			const buffer = WebGPU.getJsObject(HEAPU32[(p_buffers >> 2) + i]);
			const offset = HEAPU32[(p_ranges >> 2) + i * 2];
			const size = HEAPU32[(p_ranges >> 2) + i * 2 + 1];
			const dst = HEAPU32[(p_dsts >> 2) + i];
			jobs.push(buffer.mapAsync(GPUMapMode.READ, offset, size).then(() => {
				HEAPU8.set(new Uint8Array(buffer.getMappedRange(offset, size)), dst);
				buffer.unmap();
			}));
		}
		try {
			await Promise.all(jobs);
			return 1;
		} catch (err) {
			console.error(err); // eslint-disable-line no-console
			return 0;
		}
	}),

	// The loop replaces emscripten_set_main_loop, so it must hold the runtime
	// alive itself: otherwise returning from main exits the runtime.
	godot_js_webgpu_loop_start__deps: ['$runtimeKeepalivePush'],
	godot_js_webgpu_loop_start__sig: 'vi',
	godot_js_webgpu_loop_start: function (p_fn) {
		if (GodotWebGPU.running) {
			return;
		}
		const raw = GodotRuntime.get_func(p_fn);
		const iterate = (typeof WebAssembly !== 'undefined' && typeof WebAssembly.promising === 'function')
			? WebAssembly.promising(raw)
			: raw;
		GodotWebGPU.running = true;
		runtimeKeepalivePush();
		function frame() {
			if (!GodotWebGPU.running) {
				return;
			}
			GodotWebGPU.rafId = 0;
			let res;
			try {
				res = iterate();
			} catch (err) {
				GodotWebGPU.running = false;
				console.error(err); // eslint-disable-line no-console
				return;
			}
			Promise.resolve(res).then(function () {
				if (GodotWebGPU.running) {
					GodotWebGPU.rafId = requestAnimationFrame(frame);
				}
			}, function (err) {
				GodotWebGPU.running = false;
				console.error(err); // eslint-disable-line no-console
			});
		}
		GodotWebGPU.rafId = requestAnimationFrame(frame);
	},

	godot_js_webgpu_loop_stop__deps: ['$runtimeKeepalivePop'],
	godot_js_webgpu_loop_stop__sig: 'v',
	godot_js_webgpu_loop_stop: function () {
		if (!GodotWebGPU.running) {
			return;
		}
		GodotWebGPU.running = false;
		runtimeKeepalivePop();
		if (GodotWebGPU.rafId) {
			cancelAnimationFrame(GodotWebGPU.rafId);
			GodotWebGPU.rafId = 0;
		}
	},
};

autoAddDeps(GodotWebGPU, '$GodotWebGPU');
mergeInto(LibraryManager.library, GodotWebGPU);
