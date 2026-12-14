/**************************************************************************/
/*  library_godot_jspi.js                                                 */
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

/*
 * JavaScript Promise Integration (JSPI): lets the main loop wait for a
 * promise without blocking the browser. Engine.instantiateWasm wraps
 * godot_js_jspi_wait in WebAssembly.Suspending when the browser supports it.
 */
const GodotJSPI = {
	$GodotJSPI__deps: ['$GodotRuntime', '$GodotBootTrace'],
	$GodotJSPI: {
		running: false,
		wake: null,
	},

	godot_js_jspi_main_loop_start__deps: ['godot_js_jspi_wait'],
	godot_js_jspi_main_loop_start__sig: 'ii',
	godot_js_jspi_main_loop_start: function (p_callback) {
		if (!_godot_js_jspi_wait['godotSuspending']) { // eslint-disable-line no-undef
			return 0;
		}
		GodotBootTrace.start();
		const iterate = WebAssembly.promising(GodotRuntime.get_func(p_callback));
		GodotJSPI.running = true;
		function frame() {
			if (!GodotJSPI.running) {
				return;
			}
			// The next frame is requested only once this one has finished, waits included.
			iterate().then(function () {
				requestAnimationFrame(frame);
			}, function (e) {
				GodotJSPI.running = false;
				GodotRuntime.error(e);
			});
		}
		requestAnimationFrame(frame);
		return 1;
	},

	godot_js_jspi_main_loop_stop__sig: 'v',
	godot_js_jspi_main_loop_stop: function () {
		GodotJSPI.running = false;
	},

	godot_js_jspi_wait__sig: 'v',
	// The import name is minified in production builds without dynamic linking,
	// so Engine.instantiateWasm finds the function by this tag instead.
	godot_js_jspi_wait__postset: '_godot_js_jspi_wait["godotJspiWait"] = true;',
	godot_js_jspi_wait: function () {
		if (!GodotBootTrace.active) {
			return new Promise(function (resolve) {
				GodotJSPI.wake = resolve;
			});
		}
		const t0 = performance.now();
		const site = GodotBootTrace._pendingSite;
		const arg = GodotBootTrace._pendingArg;
		GodotBootTrace._pendingSite = 0;
		GodotBootTrace._pendingArg = 0;
		GodotBootTrace.snapshot();
		GodotBootTrace.inWait = true;
		return new Promise(function (resolve) {
			GodotJSPI.wake = function () {
				GodotBootTrace.snapshot();
				GodotBootTrace.inWait = false;
				GodotBootTrace.recordWait(t0, performance.now(), site, arg);
				resolve();
			};
		});
	},

	godot_js_jspi_wake__sig: 'v',
	godot_js_jspi_wake: function () {
		const wake = GodotJSPI.wake;
		GodotJSPI.wake = null;
		if (wake) {
			wake();
		}
	},
};

autoAddDeps(GodotJSPI, '$GodotJSPI');
mergeInto(LibraryManager.library, GodotJSPI);
