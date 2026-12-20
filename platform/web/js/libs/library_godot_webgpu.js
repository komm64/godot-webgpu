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
	$GodotWebGPU: {
		running: false,
		rafId: 0,
	},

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
