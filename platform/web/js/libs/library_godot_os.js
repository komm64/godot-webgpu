/**************************************************************************/
/*  library_godot_os.js                                                   */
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

const IDHandler = {
	$IDHandler: {
		_last_id: 0,
		_references: {},

		get: function (p_id) {
			return IDHandler._references[p_id];
		},

		add: function (p_data) {
			const id = ++IDHandler._last_id;
			IDHandler._references[id] = p_data;
			return id;
		},

		remove: function (p_id) {
			delete IDHandler._references[p_id];
		},
	},
};

autoAddDeps(IDHandler, '$IDHandler');
mergeInto(LibraryManager.library, IDHandler);

const GodotConfig = {
	$GodotConfig__postset: 'Module["initConfig"] = GodotConfig.init_config;',
	$GodotConfig__deps: ['$GodotRuntime'],
	$GodotConfig: {
		canvas: null,
		canvas_attribute: null,
		locale: 'en',
		canvas_resize_policy: 2, // Adaptive
		virtual_keyboard: false,
		persistent_drops: false,
		godot_pool_size: 4,
		on_execute: null,
		on_exit: null,

		init_config: function (p_opts) {
			GodotConfig.canvas_resize_policy = p_opts['canvasResizePolicy'];
			GodotConfig.canvas = p_opts['canvas'];
			GodotConfig.locale = p_opts['locale'] || GodotConfig.locale;
			GodotConfig.virtual_keyboard = p_opts['virtualKeyboard'];
			GodotConfig.persistent_drops = !!p_opts['persistentDrops'];
			GodotConfig.godot_pool_size = p_opts['godotPoolSize'];
			GodotConfig.on_execute = p_opts['onExecute'];
			GodotConfig.on_exit = p_opts['onExit'];
			if (p_opts['focusCanvas']) {
				GodotConfig.canvas.focus();
			}
		},

		locate_file: function (file) {
			return Module['locateFile'](file);
		},
		clear: function () {
			if (GodotConfig.canvas_attribute) {
				GodotConfig.canvas.removeAttribute(GodotConfig.canvas_attribute);
				GodotConfig.canvas_attribute = null;
			}
			GodotConfig.canvas = null;
			GodotConfig.locale = 'en';
			GodotConfig.canvas_resize_policy = 2;
			GodotConfig.virtual_keyboard = false;
			GodotConfig.persistent_drops = false;
			GodotConfig.on_execute = null;
			GodotConfig.on_exit = null;
		},
	},

	godot_js_config_canvas_id_get__proxy: 'sync',
	godot_js_config_canvas_id_get__sig: 'vii',
	godot_js_config_canvas_id_get: function (p_ptr, p_ptr_max) {
		const canvas = GodotConfig.canvas;
		// Keep ordinary selectors intact. A custom shell can also supply an
		// unnamed canvas or an ID which cannot be used as a short CSS selector.
		if (/^[a-zA-Z_][a-zA-Z0-9_-]*$/.test(canvas.id) && canvas.id.length + 1 < p_ptr_max && document.getElementById(canvas.id) === canvas) {
			GodotRuntime.stringToHeap(`#${canvas.id}`, p_ptr, p_ptr_max);
			return;
		}
		if (!GodotConfig.canvas_attribute) {
			let index = 0;
			while (document.querySelector(`[data-godot-canvas-${index}]`)) {
				index++;
			}
			GodotConfig.canvas_attribute = `data-godot-canvas-${index}`;
			canvas.setAttribute(GodotConfig.canvas_attribute, '');
		}
		GodotRuntime.stringToHeap(`[${GodotConfig.canvas_attribute}]`, p_ptr, p_ptr_max);
	},

	godot_js_config_locale_get__proxy: 'sync',
	godot_js_config_locale_get__sig: 'vii',
	godot_js_config_locale_get: function (p_ptr, p_ptr_max) {
		GodotRuntime.stringToHeap(GodotConfig.locale, p_ptr, p_ptr_max);
	},
};

autoAddDeps(GodotConfig, '$GodotConfig');
mergeInto(LibraryManager.library, GodotConfig);

const GodotFS = {
	$GodotFS__deps: ['$FS', '$IDBFS', '$GodotRuntime'],
	$GodotFS__postset: [
		'Module["initFS"] = GodotFS.init;',
		'Module["copyToFS"] = GodotFS.copy_to_fs;',
	].join(''),
	$GodotFS: {
		// ERRNO_CODES works every odd version of emscripten, but this will break too eventually.
		ENOENT: 44,
		_idbfs: false,
		_syncing: false,
		_mount_points: [],

		is_persistent: function () {
			return GodotFS._idbfs ? 1 : 0;
		},

		// Initialize godot file system, setting up persistent paths.
		// Returns a promise that resolves when the FS is ready.
		// We keep track of mount_points, so that we can properly close the IDBFS
		// since emscripten is not doing it by itself. (emscripten GH#12516).
		init: function (persistentPaths) {
			GodotFS._idbfs = false;
			if (!Array.isArray(persistentPaths)) {
				return Promise.reject(new Error('Persistent paths must be an array'));
			}
			if (!persistentPaths.length) {
				return Promise.resolve();
			}
			GodotFS._mount_points = persistentPaths.slice();

			function createRecursive(dir) {
				try {
					FS.stat(dir);
				} catch (e) {
					if (e.errno !== GodotFS.ENOENT) {
						// Let mkdirTree throw in case, we cannot trust the above check.
						GodotRuntime.error(e);
					}
					FS.mkdirTree(dir);
				}
			}

			GodotFS._mount_points.forEach(function (path) {
				createRecursive(path);
				FS.mount(IDBFS, {}, path);
			});
			return new Promise(function (resolve, reject) {
				FS.syncfs(true, function (err) {
					if (err) {
						GodotFS._mount_points = [];
						GodotFS._idbfs = false;
						GodotRuntime.print(`IndexedDB not available: ${err.message}`);
					} else {
						GodotFS._idbfs = true;
					}
					resolve(err);
				});
			});
		},

		// Deinit godot file system, making sure to unmount file systems, and close IDBFS(s).
		deinit: function () {
			GodotFS._mount_points.forEach(function (path) {
				try {
					FS.unmount(path);
				} catch (e) {
					GodotRuntime.print('Already unmounted', e);
				}
				if (GodotFS._idbfs && IDBFS.dbs[path]) {
					IDBFS.dbs[path].close();
					delete IDBFS.dbs[path];
				}
			});
			GodotFS._mount_points = [];
			GodotFS._idbfs = false;
			GodotFS._syncing = false;
		},

		sync: function () {
			if (GodotFS._syncing) {
				GodotRuntime.error('Already syncing!');
				return Promise.resolve();
			}
			GodotFS._syncing = true;
			return new Promise(function (resolve, reject) {
				FS.syncfs(false, function (error) {
					if (error) {
						GodotRuntime.error(`Failed to save IDB file system: ${error.message}`);
					}
					GodotFS._syncing = false;
					resolve(error);
				});
			});
		},

		// Copies a buffer to the internal file system. Creating directories recursively.
		copy_to_fs: function (path, buffer) {
			const idx = path.lastIndexOf('/');
			let dir = '/';
			if (idx > 0) {
				dir = path.slice(0, idx);
			}
			try {
				FS.stat(dir);
			} catch (e) {
				if (e.errno !== GodotFS.ENOENT) {
					// Let mkdirTree throw in case, we cannot trust the above check.
					GodotRuntime.error(e);
				}
				FS.mkdirTree(dir);
			}
			FS.writeFile(path, new Uint8Array(buffer));
		},
	},
};
mergeInto(LibraryManager.library, GodotFS);

const GodotOS = {
	$GodotOS__deps: ['$GodotRuntime', '$GodotConfig', '$GodotFS'],
	$GodotOS__postset: [
		'Module["request_quit"] = function() { GodotOS.request_quit() };',
		'Module["onExit"] = GodotOS.cleanup;',
		'GodotOS._fs_sync_promise = Promise.resolve();',
	].join(''),
	$GodotOS: {
		request_quit: function () {},
		_async_cbs: [],
		_fs_sync_promise: null,

		atexit: function (p_promise_cb) {
			GodotOS._async_cbs.push(p_promise_cb);
		},

		cleanup: function (exit_code) {
			const cb = GodotConfig.on_exit;
			GodotFS.deinit();
			GodotConfig.clear();
			if (cb) {
				cb(exit_code);
			}
		},

		finish_async: function (callback) {
			GodotOS._fs_sync_promise.then(function (err) {
				const promises = [];
				GodotOS._async_cbs.forEach(function (cb) {
					promises.push(new Promise(cb));
				});
				return Promise.all(promises);
			}).then(function () {
				return GodotFS.sync(); // Final FS sync.
			}).then(function (err) {
				// Always deferred.
				setTimeout(function () {
					callback();
				}, 0);
			});
		},
	},

	godot_js_os_finish_async__proxy: 'sync',
	godot_js_os_finish_async__sig: 'vi',
	godot_js_os_finish_async: function (p_callback) {
		const func = GodotRuntime.get_func(p_callback);
		GodotOS.finish_async(func);
	},

	godot_js_os_request_quit_cb__proxy: 'sync',
	godot_js_os_request_quit_cb__sig: 'vi',
	godot_js_os_request_quit_cb: function (p_callback) {
		GodotOS.request_quit = GodotRuntime.get_func(p_callback);
	},

	godot_js_os_fs_is_persistent__proxy: 'sync',
	godot_js_os_fs_is_persistent__sig: 'i',
	godot_js_os_fs_is_persistent: function () {
		return GodotFS.is_persistent();
	},

	godot_js_os_fs_sync__proxy: 'sync',
	godot_js_os_fs_sync__sig: 'vi',
	godot_js_os_fs_sync: function (callback) {
		const func = GodotRuntime.get_func(callback);
		GodotOS._fs_sync_promise = GodotFS.sync();
		GodotOS._fs_sync_promise.then(function (err) {
			func();
		});
	},

	godot_js_os_has_feature__proxy: 'sync',
	godot_js_os_has_feature__sig: 'ii',
	godot_js_os_has_feature: function (p_ftr) {
		const ftr = GodotRuntime.parseString(p_ftr);
		const ua = navigator.userAgent;
		if (ftr === 'web_macos') {
			return (ua.indexOf('Mac') !== -1) ? 1 : 0;
		}
		if (ftr === 'web_windows') {
			return (ua.indexOf('Windows') !== -1) ? 1 : 0;
		}
		if (ftr === 'web_android') {
			return (ua.indexOf('Android') !== -1) ? 1 : 0;
		}
		if (ftr === 'web_ios') {
			return ((ua.indexOf('iPhone') !== -1) || (ua.indexOf('iPad') !== -1) || (ua.indexOf('iPod') !== -1)) ? 1 : 0;
		}
		if (ftr === 'web_linuxbsd') {
			return ((ua.indexOf('CrOS') !== -1) || (ua.indexOf('BSD') !== -1) || (ua.indexOf('Linux') !== -1) || (ua.indexOf('X11') !== -1)) ? 1 : 0;
		}
		return 0;
	},

	godot_js_os_execute__proxy: 'sync',
	godot_js_os_execute__sig: 'ii',
	godot_js_os_execute: function (p_json) {
		const json_args = GodotRuntime.parseString(p_json);
		const args = JSON.parse(json_args);
		if (GodotConfig.on_execute) {
			GodotConfig.on_execute(args);
			return 0;
		}
		return 1;
	},

	godot_js_os_shell_open__proxy: 'sync',
	godot_js_os_shell_open__sig: 'vi',
	godot_js_os_shell_open: function (p_uri) {
		window.open(GodotRuntime.parseString(p_uri), '_blank');
	},

	godot_js_os_hw_concurrency_get__proxy: 'sync',
	godot_js_os_hw_concurrency_get__sig: 'i',
	godot_js_os_hw_concurrency_get: function () {
		// TODO Godot core needs fixing to avoid spawning too many threads (> 24).
		const concurrency = navigator.hardwareConcurrency || 1;
		return concurrency < 2 ? concurrency : 2;
	},

	godot_js_os_thread_pool_size_get__proxy: 'sync',
	godot_js_os_thread_pool_size_get__sig: 'i',
	godot_js_os_thread_pool_size_get: function () {
		if (typeof PThread === 'undefined') {
			// Threads aren't supported, so default to `1`.
			return 1;
		}

		return GodotConfig.godot_pool_size;
	},

	godot_js_os_download_buffer__proxy: 'sync',
	godot_js_os_download_buffer__sig: 'viiii',
	godot_js_os_download_buffer: function (p_ptr, p_size, p_name, p_mime) {
		const buf = GodotRuntime.heapSlice(HEAP8, p_ptr, p_size);
		const name = GodotRuntime.parseString(p_name);
		const mime = GodotRuntime.parseString(p_mime);
		const blob = new Blob([buf], { type: mime });
		const url = window.URL.createObjectURL(blob);
		const a = document.createElement('a');
		a.href = url;
		a.download = name;
		a.style.display = 'none';
		document.body.appendChild(a);
		a.click();
		a.remove();
		window.URL.revokeObjectURL(url);
	},
};

autoAddDeps(GodotOS, '$GodotOS');
mergeInto(LibraryManager.library, GodotOS);

/*
 * Godot event listeners.
 * Keeps track of registered event listeners so it can remove them on shutdown.
 */
const GodotEventListeners = {
	$GodotEventListeners__deps: ['$GodotOS'],
	$GodotEventListeners__postset: 'GodotOS.atexit(function(resolve, reject) { GodotEventListeners.clear(); resolve(); });',
	$GodotEventListeners: {
		handlers: [],

		has: function (target, event, method, capture) {
			return GodotEventListeners.handlers.findIndex(function (e) {
				return e.target === target && e.event === event && e.method === method && e.capture === capture;
			}) !== -1;
		},

		add: function (target, event, method, capture) {
			if (GodotEventListeners.has(target, event, method, capture)) {
				return;
			}
			function Handler(p_target, p_event, p_method, p_capture) {
				this.target = p_target;
				this.event = p_event;
				this.method = p_method;
				this.capture = p_capture;
			}
			GodotEventListeners.handlers.push(new Handler(target, event, method, capture));
			target.addEventListener(event, method, capture);
		},

		clear: function () {
			GodotEventListeners.handlers.forEach(function (h) {
				h.target.removeEventListener(h.event, h.method, h.capture);
			});
			GodotEventListeners.handlers.length = 0;
		},
	},
};
mergeInto(LibraryManager.library, GodotEventListeners);

const GodotPWA = {

	$GodotPWA__deps: ['$GodotRuntime', '$GodotEventListeners'],
	$GodotPWA: {
		hasUpdate: false,

		updateState: function (cb, reg) {
			if (!reg) {
				return;
			}
			if (!reg.active) {
				return;
			}
			if (reg.waiting) {
				GodotPWA.hasUpdate = true;
				cb();
			}
			GodotEventListeners.add(reg, 'updatefound', function () {
				const installing = reg.installing;
				GodotEventListeners.add(installing, 'statechange', function () {
					if (installing.state === 'installed') {
						GodotPWA.hasUpdate = true;
						cb();
					}
				});
			});
		},
	},

	godot_js_pwa_cb__proxy: 'sync',
	godot_js_pwa_cb__sig: 'vi',
	godot_js_pwa_cb: function (p_update_cb) {
		if ('serviceWorker' in navigator) {
			try {
				const cb = GodotRuntime.get_func(p_update_cb);
				navigator.serviceWorker.getRegistration().then(GodotPWA.updateState.bind(null, cb));
			} catch (e) {
				GodotRuntime.error('Failed to assign PWA callback', e);
			}
		}
	},

	godot_js_pwa_update__proxy: 'sync',
	godot_js_pwa_update__sig: 'i',
	godot_js_pwa_update: function () {
		if ('serviceWorker' in navigator && GodotPWA.hasUpdate) {
			try {
				navigator.serviceWorker.getRegistration().then(function (reg) {
					if (!reg || !reg.waiting) {
						return;
					}
					reg.waiting.postMessage('update');
				});
			} catch (e) {
				GodotRuntime.error(e);
				return 1;
			}
			return 0;
		}
		return 1;
	},
};

autoAddDeps(GodotPWA, '$GodotPWA');
mergeInto(LibraryManager.library, GodotPWA);

/*
 * Opt-in boot trace (?webgpu_diag) for diagnosing startup canvas geometry
 * changes during JSPI waits. Inactive unless ?webgpu_diag is in location.search.
 */
const GodotBootTrace = {
	$GodotBootTrace__deps: ['$GodotConfig'],
	$GodotBootTrace: {
		_enabled: null,
		_started: false,
		active: false,
		inWait: false,
		startTime: 0,
		frames: 0,
		_lastGeom: null,
		_pendingSite: 0,
		_pendingArg: 0,
		_stats: null,
		_sites: ['UNKNOWN', 'PIPELINE_WAIT', 'READBACK_WAIT', 'PIPELINE_SYNC_BUILD', 'PRESENT'],

		isEnabled: function () {
			if (GodotBootTrace._enabled === null) {
				GodotBootTrace._enabled = typeof location !== 'undefined' && /[?&]webgpu_diag(=|&|$)/.test(location.search);
				if (GodotBootTrace._enabled) {
					GodotBootTrace.start();
				}
			}
			return GodotBootTrace._enabled;
		},

		start: function () {
			if (GodotBootTrace._started || !GodotBootTrace.isEnabled()) {
				return;
			}
			GodotBootTrace._started = true;
			GodotBootTrace.active = true;
			GodotBootTrace.startTime = performance.now();
			GodotBootTrace.frames = 0;
			GodotBootTrace._stats = {
				totalWaits: 0, totalWaitMs: 0, maxWaitMs: 0, sites: {},
				syncFallbacks: 0, presents: 0, firstPresentMs: null, geomChanges: 0, geomChangesInWait: 0,
			};
			if (typeof window !== 'undefined') {
				window.__godotBootTrace = { entries: [], summary: null };
			}
			GodotBootTrace.snapshot();
			requestAnimationFrame(GodotBootTrace._tick);
		},

		_push: function (entry, line) {
			if (typeof window !== 'undefined' && window.__godotBootTrace) {
				window.__godotBootTrace.entries.push(entry);
			}
			console.log(line);
		},

		snapshot: function () {
			if (!GodotBootTrace.active) {
				return;
			}
			const c = GodotConfig.canvas;
			let geom = 'canvas=null';
			if (c) {
				const r = c.getBoundingClientRect();
				geom = `rect=${r.x.toFixed(1)},${r.y.toFixed(1)},${r.width.toFixed(1)}x${r.height.toFixed(1)} buf=${c.width}x${c.height} css=${c.style.width || '-'}/${c.style.height || '-'}`;
			}
			const w = typeof window !== 'undefined' ? window : null;
			geom += ` dpr=${(w && w.devicePixelRatio) || 1} win=${w ? w.innerWidth : 0}x${w ? w.innerHeight : 0}`;
			const vv = w && w.visualViewport;
			if (vv) {
				geom += ` vv=${vv.width.toFixed(1)}x${vv.height.toFixed(1)}@${vv.scale.toFixed(2)}+${vv.offsetLeft.toFixed(1)},${vv.offsetTop.toFixed(1)}`;
			}
			if (geom === GodotBootTrace._lastGeom) {
				return;
			}
			GodotBootTrace._lastGeom = geom;
			GodotBootTrace._stats.geomChanges++;
			const inWait = GodotBootTrace.inWait ? 1 : 0;
			if (inWait) {
				GodotBootTrace._stats.geomChangesInWait++;
			}
			const t = (performance.now() - GodotBootTrace.startTime).toFixed(1);
			GodotBootTrace._push({ t: +t, kind: 'geom', geom: geom, inWait: inWait }, `[BOOT-TRACE] t=${t} geom ${geom} inWait=${inWait}`);
		},

		recordWait: function (t0, t1, site, arg) {
			if (!GodotBootTrace.active) {
				return;
			}
			const dur = t1 - t0;
			const name = GodotBootTrace._sites[site] || 'UNKNOWN';
			const type = site === 1 ? (arg === 1 ? 'compute' : 'render') : '-';
			const s = GodotBootTrace._stats;
			s.totalWaits++;
			s.totalWaitMs += dur;
			s.maxWaitMs = Math.max(s.maxWaitMs, dur);
			s.sites[name] = (s.sites[name] || 0) + 1;
			const t = (t1 - GodotBootTrace.startTime).toFixed(1);
			const durStr = dur.toFixed(1);
			GodotBootTrace._push({ t: +t, kind: 'wait', site: name, type: type, dur: +durStr }, `[BOOT-TRACE] t=${t} wait site=${name} type=${type} dur=${durStr}`);
		},

		note: function (site, arg) {
			if (!GodotBootTrace.active) {
				return;
			}
			if (site === 1 || site === 2) {
				GodotBootTrace._pendingSite = site;
				GodotBootTrace._pendingArg = arg;
				return;
			}
			const s = GodotBootTrace._stats;
			const name = GodotBootTrace._sites[site] || 'UNKNOWN';
			s.sites[name] = (s.sites[name] || 0) + 1;
			if (site === 3) {
				s.syncFallbacks++;
				const type = (arg & 1) ? 'compute' : 'render';
				const flags = [arg & 4 ? 'held' : '', arg & 8 ? 'unpresented' : '', arg & 16 ? 'resize' : ''].filter(Boolean).join(',') || 'none';
				const t = (performance.now() - GodotBootTrace.startTime).toFixed(1);
				GodotBootTrace._push({ t: +t, kind: 'sync_build', type: type, flags: flags }, `[BOOT-TRACE] t=${t} sync_build type=${type} flags=${flags}`);
			} else if (site === 4 && ++s.presents === 1) {
				const t = (performance.now() - GodotBootTrace.startTime).toFixed(1);
				s.firstPresentMs = +t;
				GodotBootTrace._push({ t: +t, kind: 'first_present' }, `[BOOT-TRACE] t=${t} first_present`);
			}
		},

		_tick: function () {
			if (!GodotBootTrace.active) {
				return;
			}
			GodotBootTrace.snapshot();
			GodotBootTrace.frames++;
			if (performance.now() - GodotBootTrace.startTime >= 30000 || GodotBootTrace.frames >= 600) {
				GodotBootTrace.stop();
				return;
			}
			requestAnimationFrame(GodotBootTrace._tick);
		},

		stop: function () {
			if (!GodotBootTrace.active) {
				return;
			}
			GodotBootTrace.active = false;
			const s = GodotBootTrace._stats;
			s.durationMs = +(performance.now() - GodotBootTrace.startTime).toFixed(1);
			s.frames = GodotBootTrace.frames;
			s.totalWaitMs = +s.totalWaitMs.toFixed(1);
			s.maxWaitMs = +s.maxWaitMs.toFixed(1);
			if (typeof window !== 'undefined' && window.__godotBootTrace) {
				window.__godotBootTrace.summary = s;
			}
			console.log(`[BOOT-TRACE] summary ${JSON.stringify(s)}`);
		},
	},

	godot_js_boot_trace_enabled__sig: 'i',
	godot_js_boot_trace_enabled: function () {
		return GodotBootTrace.isEnabled() ? 1 : 0;
	},

	godot_js_boot_trace_note__sig: 'vii',
	godot_js_boot_trace_note: function (p_site, p_arg) {
		GodotBootTrace.note(p_site, p_arg);
	},
};

autoAddDeps(GodotBootTrace, '$GodotBootTrace');
mergeInto(LibraryManager.library, GodotBootTrace);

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
