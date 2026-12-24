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
	$GodotWebGPU__deps: ['$GodotRuntime', 'emwgpuOnCreateComputePipelineCompleted', 'emwgpuOnCreateRenderPipelineCompleted',
		'emwgpuOnPopErrorScopeCompleted', 'emwgpuOnWorkDoneCompleted'],
	$GodotWebGPU__postset: function () {
		// A pipeline can still be compiling when the game quits. Exiting the
		// runtime destroys emdawnwebgpu's event table, so a completion that
		// arrives later must not enter the module: it reads out of bounds.
		addAtExit('_emwgpuOnCreateComputePipelineCompleted = _emwgpuOnCreateRenderPipelineCompleted = '
			+ '_emwgpuOnPopErrorScopeCompleted = _emwgpuOnWorkDoneCompleted = () => {};');
		return 'GodotWebGPU.patchViewUsage(); GodotWebGPU.wrapCallbacks();';
	},
	$GodotWebGPU: {
		running: false,
		idlePending: false,
		iterate: null,
		active: true, // main() already runs under WebAssembly.promising.
		suspended: false,
		nested: 0,
		getRawFunc: null,

		enter: function (p_promising, p_args) {
			this.active = true;
			const leave = () => {
				this.active = false;
			};
			try {
				const promise = p_promising(...p_args);
				if (this.suspended) {
					promise.then(leave, leave);
				} else {
					leave();
				}
				return promise;
			} catch (err) {
				leave();
				throw err;
			}
		},

		// An error in a promise only reaches 'unhandledrejection'. Throw it where window.onerror sees it,
		// as without JSPI. emscripten_force_exit() throws an ExitStatus, which is no error.
		rethrow: function (p_err) {
			if (p_err.name !== 'ExitStatus') {
				queueMicrotask(() => {
					throw p_err;
				});
			}
		},

		wrapCallbacks: function () {
			this.getRawFunc = GodotRuntime.get_func;
			GodotRuntime.get_func = (ptr) => {
				const raw = this.getRawFunc(ptr);
				let promising;
				return (...args) => {
					if (this.active) {
						this.nested++;
						try {
							return raw(...args);
						} finally {
							this.nested--;
						}
					}
					if (!promising) {
						promising = WebAssembly.promising(raw);
					}
					const promise = this.enter(promising, args);
					promise.catch(this.rethrow);
					return promise;
				};
			};
		},

		wait: function (p_start) {
			if (this.nested > 0) {
				console.error('A script called from JavaScript inside the engine cannot wait for the GPU.'); // eslint-disable-line no-console
				return 0;
			}
			this.suspended = true;
			const promise = Asyncify.handleAsync(p_start);
			const clear = () => {
				this.suspended = false;
			};
			// Register before JSPI resumes the wasm stack.
			promise.then(clear, clear);
			return promise;
		},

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
					return createView.call(this, { ...p_desc, swizzle: swizzle, usage: GPUTextureUsage.TEXTURE_BINDING });
				}
				return createView.call(this, p_desc);
			};
		},
		nextSwizzle: null,
		resume: null,
	},

	godot_js_webgpu_run_idle__proxy: 'async',
	godot_js_webgpu_run_idle__sig: 'vi',
	godot_js_webgpu_run_idle: function (p_callback) {
		if (GodotWebGPU.idlePending) {
			return;
		}
		function retry() {
			// Emscripten can run proxies while the engine waits for a lock.
			GodotWebGPU.idlePending = GodotWebGPU.active;
			if (GodotWebGPU.active) {
				setTimeout(retry, 50);
			} else if (GodotWebGPU.running) {
				GodotRuntime.get_func(p_callback)();
			}
		}
		// A thread can hold a lock while it waits for its own call to this thread. No such call runs
		// until this one has returned, so the engine must not take the lock before that.
		GodotWebGPU.idlePending = true;
		queueMicrotask(retry);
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

	godot_js_webgpu_is_suspended__sig: 'i',
	godot_js_webgpu_is_suspended: () => (GodotWebGPU.suspended ? 1 : 0),

	// The frame suspends here through JSPI for a fence or for pipelines still
	// compiling; the WebGPU callback that completes them calls
	// godot_js_webgpu_resume(). Replaces wgpuInstanceWaitAny, whose i64 future id
	// and C++ state did not survive the suspension (std::overflow_error from a
	// corrupted local unordered_map).
	godot_js_webgpu_suspend__sig: 'i',
	godot_js_webgpu_suspend__async: true,
	godot_js_webgpu_suspend: () => GodotWebGPU.wait(() => new Promise((resolve) => {
		GodotWebGPU.resume = resolve;
	})),

	godot_js_webgpu_resume__sig: 'v',
	godot_js_webgpu_resume: function () {
		const resolve = GodotWebGPU.resume;
		GodotWebGPU.resume = null;
		resolve(1);
	},

	// fence_wait() copies what the GPU wrote into download buffers back to their
	// CPU shadows: map every range at once, copy, unmap. p_ranges holds
	// (offset, size) pairs; p_dsts the matching HEAPU8 destinations.
	godot_js_webgpu_buffers_read__deps: ['$WebGPU'],
	godot_js_webgpu_buffers_read__sig: 'iippp',
	godot_js_webgpu_buffers_read__async: true,
	godot_js_webgpu_buffers_read: (p_count, p_buffers, p_ranges, p_dsts) => GodotWebGPU.wait(async () => {
		const jobs = [];
		for (let i = 0; i < p_count; i++) {
			const buffer = WebGPU.getJsObject(HEAPU32[(p_buffers >> 2) + i]);
			const offset = HEAPU32[(p_ranges >> 2) + i * 2];
			const size = HEAPU32[(p_ranges >> 2) + i * 2 + 1];
			const dst = HEAPU32[(p_dsts >> 2) + i];
			jobs.push(buffer.mapAsync(GPUMapMode.READ, offset, size).then(() => {
				try {
					HEAPU8.set(new Uint8Array(buffer.getMappedRange(offset, size)), dst);
				} finally {
					buffer.unmap();
				}
			}));
		}
		// Wait for every job, even after one fails: returning early would let the others
		// write into wasm memory later and leave their buffers mapped.
		const results = await Promise.allSettled(jobs);
		let ok = 1;
		for (const result of results) {
			if (result.status === 'rejected') {
				console.error(result.reason); // eslint-disable-line no-console
				ok = 0;
			}
		}
		return ok;
	}),

	// The loop replaces emscripten_set_main_loop, so it must hold the runtime
	// alive itself: otherwise returning from main exits the runtime.
	godot_js_webgpu_loop_start__deps: ['$runtimeKeepalivePush'],
	godot_js_webgpu_loop_start__sig: 'vi',
	godot_js_webgpu_loop_start: function (p_fn) {
		GodotWebGPU.iterate = WebAssembly.promising(GodotWebGPU.getRawFunc(p_fn));
		if (GodotWebGPU.running) {
			return; // The running loop goes on with the new function.
		}
		GodotWebGPU.active = false;
		GodotWebGPU.running = true;
		runtimeKeepalivePush();
		function frame() {
			if (!GodotWebGPU.running) {
				return;
			}
			if (GodotWebGPU.active) {
				requestAnimationFrame(frame);
				return;
			}
			GodotWebGPU.enter(GodotWebGPU.iterate, []).then(function () {
				if (GodotWebGPU.running) {
					requestAnimationFrame(frame);
				}
			}, function (err) {
				GodotWebGPU.running = false;
				GodotWebGPU.rethrow(err);
			});
		}
		requestAnimationFrame(frame);
	},

	// With JSPI, emscripten makes these two suspend. Threads call them where
	// they can't suspend (each one loads the GDExtensions again), so keep the
	// versions of a build without JSPI. The libraries are already compiled.
	_dlopen_js__deps: ['$dlopenInternal'],
	_dlopen_js__async: false,
	_dlopen_js: (p_handle) => dlopenInternal(p_handle, { loadAsync: false }),

	fd_sync__deps: [],
	fd_sync__async: false,
	fd_sync: (p_fd) => 0,
};

autoAddDeps(GodotWebGPU, '$GodotWebGPU');
mergeInto(LibraryManager.library, GodotWebGPU);
