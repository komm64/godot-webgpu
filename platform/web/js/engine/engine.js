/**
 * Projects exported for the Web expose the :js:class:`Engine` class to the JavaScript environment, that allows
 * fine control over the engine's start-up process.
 *
 * This API is built in an asynchronous manner and requires basic understanding
 * of `Promises <https://developer.mozilla.org/en-US/docs/Web/JavaScript/Guide/Using_promises>`__.
 *
 * @module Engine
 * @header Web export JavaScript reference
 */
const Engine = (function () {
	const preloader = new Preloader();

	let loadPromise = null;
	let loadPath = '';

	/**
	 * @classdesc The ``Engine`` class provides methods for loading and starting exported projects on the Web. For default export
	 * settings, this is already part of the exported HTML page. To understand practical use of the ``Engine`` class,
	 * see :ref:`Custom HTML page for Web export <doc_customizing_html5_shell>`.
	 *
	 * @description Create a new Engine instance with the given configuration.
	 *
	 * @global
	 * @constructor
	 * @param {?EngineConfig} initConfig The initial config for this instance.
	 */
	function Engine(initConfig) { // eslint-disable-line no-shadow
		this.config = new InternalConfig(initConfig);
		this.rtenv = null;
		this.initPromise = null;
		this.gpuPromise = null;
	}

	/**
	 * Load the engine from the specified base path.
	 *
	 * @export
	 * @param {string} basePath Base path of the engine to load.
	 * @param {number=} [size=0] The file size if known.
	 * @return {!Promise} A Promise that resolves once the engine is loaded.
	 *
	 * @function Engine.load
	 */
	Engine.load = function (basePath, size) {
		if (loadPromise == null) {
			loadPath = basePath;
			loadPromise = preloader.loadPromise(`${loadPath}.wasm`, size, true);
			requestAnimationFrame(preloader.animateProgress);
		}
		return loadPromise;
	};

	/**
	 * Unload the engine to free memory.
	 *
	 * This method will be called automatically depending on the configuration. See :js:attr:`unloadAfterInit`.
	 *
	 * @export
	 * @function Engine.unload
	 */
	Engine.unload = function () {
		loadPromise = null;
	};

	/**
	 * Request a WebGPU device with the adapter's full limits and features.
	 *
	 * @returns {!Promise<{device: !GPUDevice, adapterInfo: !Object}>} A Promise resolving to the device and adapter info.
	 *
	 * @function Engine.requestWebGPUDevice
	 */
	Engine.requestWebGPUDevice = function () {
		if (typeof navigator === 'undefined' || !navigator.gpu) {
			return Promise.reject(new Error('WebGPU is not available in this browser.'));
		}
		function requestDevice(adapter, withFeatures) {
			const requiredLimits = {};
			if (adapter.limits) {
				const proto = Object.getPrototypeOf(adapter.limits);
				const keys = (proto && proto !== Object.prototype) ? Object.getOwnPropertyNames(proto) : Object.keys(adapter.limits);
				for (let i = 0; i < keys.length; i++) {
					const key = keys[i];
					if (key === 'constructor') {
						continue;
					}
					const val = adapter.limits[key];
					if (typeof val === 'number') {
						requiredLimits[key] = val;
					}
				}
			}
			const requiredFeatures = (withFeatures && adapter.features) ? Array.from(adapter.features) : [];
			const info = adapter.info || {};
			const adapterInfo = {
				'vendor': info.vendor || '',
				'architecture': info.architecture || '',
				'device': info.device || '',
				'description': info.description || '',
			};
			return adapter.requestDevice({
				requiredFeatures: requiredFeatures,
				requiredLimits: requiredLimits,
			}).then(function (device) {
				device.lost.then(function (lostInfo) {
					console.error('WebGPU device lost:', lostInfo.reason, lostInfo.message); // eslint-disable-line no-console
				});
				device.addEventListener('uncapturederror', function (e) {
					console.error('WebGPU error:', e.error.message); // eslint-disable-line no-console
				});
				return {
					device: device,
					adapterInfo: adapterInfo,
				};
			});
		}
		return navigator.gpu.requestAdapter().then(function (adapter) {
			if (!adapter) {
				return Promise.reject(new Error('WebGPU is not available in this browser.'));
			}
			return requestDevice(adapter, true).catch(function (err) {
				console.warn('WebGPU device request failed, trying again without optional features:', err); // eslint-disable-line no-console
				// An adapter gives only one device, even if the request fails.
				return navigator.gpu.requestAdapter().then(function (newAdapter) {
					return requestDevice(newAdapter, false);
				}).catch(function () {
					return Promise.reject(err);
				});
			});
		});
	};

	// Requests the device once per instance when the WebGPU driver is selected.
	function requestGPU(engine) {
		if (engine.config.renderingDriver !== 'webgpu') {
			return Promise.resolve();
		}
		if (engine.config.preinitializedWebGPUDevice) {
			return Promise.resolve();
		}
		if (!engine.gpuPromise) {
			// Ask again after a failure or a lost device, so that start() can be retried.
			const reset = function () {
				engine.config.preinitializedWebGPUDevice = null;
				engine.gpuPromise = null;
			};
			engine.gpuPromise = Engine.requestWebGPUDevice().then(function (result) {
				engine.config.preinitializedWebGPUDevice = result.device;
				engine.config.webgpuAdapterInfo = result.adapterInfo;
				result.device.lost.then(reset);
			}).catch(function (err) {
				reset();
				throw err;
			});
		}
		return engine.gpuPromise;
	}

	// Keep the automatic pack and arguments local to a successful launch.
	function startRuntime(me, args, pack = null) {
		if (!me.rtenv) {
			return Promise.reject(new Error('The engine must be initialized before it can be started'));
		}

		let config = {};
		try {
			config = me.config.getGodotConfig(function () {
				me.rtenv = null;
			});
		} catch (e) {
			return Promise.reject(e);
		}
		// Godot configuration.
		me.rtenv['initConfig'](config);

		// Preload GDExtension libraries.
		if (me.config.gdextensionLibs.length > 0 && !me.rtenv['loadDynamicLibrary']) {
			return Promise.reject(new Error('GDExtension libraries are not supported by this engine version. '
				+ 'Enable "Extensions Support" for your export preset and/or build your custom template with "dlink_enabled=yes".'));
		}
		return new Promise(function (resolve, reject) {
			for (const file of preloader.preloadedFiles) {
				me.rtenv['copyToFS'](file.path, file.buffer);
			}
			preloader.preloadedFiles.length = 0; // Clear memory
			if (pack) {
				me.rtenv['copyToFS'](pack.path, pack.buffer);
			}
			// Read by RenderingContextDriverWebGPU::initialize().
			me.rtenv['preinitializedWebGPUDevice'] = me.config.preinitializedWebGPUDevice;
			me.rtenv['webgpuAdapterInfo'] = me.config.webgpuAdapterInfo;
			// Under JSPI (-sJSPI=1), callMain wraps main() via WebAssembly.promising()
			// and returns a Promise; await it before treating startup as complete.
			Promise.resolve(me.rtenv['callMain'](args)).then(function () {
				me.initPromise = null;
				me.installServiceWorker();
				resolve();
			}, reject);
		});
	}

	/**
	 * Safe Engine constructor, creates a new prototype for every new instance to avoid prototype pollution.
	 * @ignore
	 * @constructor
	 */
	function SafeEngine(initConfig) {
		const proto = /** @lends Engine.prototype */ {
			/**
			 * Initialize the engine instance. Optionally, pass the base path to the engine to load it,
			 * if it hasn't been loaded yet. See :js:meth:`Engine.load`.
			 *
			 * @export
			 * @param {string=} basePath Base path of the engine to load.
			 * @return {!Promise} A Promise that resolves once the engine is loaded and initialized.
			 */
			init: function (basePath) {
				if (this.initPromise) {
					return this.initPromise;
				}
				if (loadPromise == null) {
					if (!basePath) {
						return Promise.reject(new Error('A base path must be provided when calling `init` and the engine is not loaded.'));
					}
					Engine.load(basePath, this.config.fileSizes[`${basePath}.wasm`]);
				}
				const me = this;
				// Another instance can replace the shared download while this one initializes.
				const request = loadPromise;
				const path = loadPath;
				function doInit(promise) {
					// Care! Promise chaining is bogus with old emscripten versions.
					// This caused a regression with the Mono build (which uses an older emscripten version).
					// Make sure to test that when refactoring.
					return new Promise(function (resolve, reject) {
						promise.then(function (response) {
							const cloned = new Response(response.clone().body, { 'headers': [['content-type', 'application/wasm']] });
							Godot(me.config.getModuleConfig(path, cloned, reject)).then(function (module) {
								const paths = me.config.persistentPaths;
								module['initFS'](paths).then(function (err) {
									me.rtenv = module;
									if (me.config.unloadAfterInit && loadPromise === request) {
										Engine.unload();
									}
									resolve();
								});
							}).catch(reject);
						}).catch(reject);
					});
				}
				preloader.setProgressFunc(this.config.onProgress);
				this.initPromise = doInit(request).catch(function (err) {
					// A streaming load can resolve at the headers and fail later when
					// instantiating its body. A new launch needs a fresh response.
					if (loadPromise === request) {
						Engine.unload();
					}
					me.initPromise = null;
					throw err;
				});
				return this.initPromise;
			},

			/**
			 * Load a file so it is available in the instance's file system once it runs. Must be called **before** starting the
			 * instance.
			 *
			 * If not provided, the ``path`` is derived from the URL of the loaded file.
			 *
			 * @param {string|!ArrayBuffer} file The file to preload.
			 *
			 * If a ``string`` the file will be loaded from that path.
			 *
			 * If an ``ArrayBuffer`` or a view on one, the buffer will used as the content of the file.
			 *
			 * @export
			 * @param {string=} path Path by which the file will be accessible. Required, if ``file`` is not a string.
			 * @return {!Promise} A Promise that resolves once the file is loaded.
			 */
			preloadFile: function (file, path) {
				const size = typeof (file) == 'string' ? this.config.fileSizes[file] : 0;
				return preloader.preload(file, path, size);
			},

			/**
			 * Start the engine instance using the given override configuration (if any).
			 * :js:meth:`startGame <Engine.prototype.startGame>` can be used in typical cases instead.
			 *
			 * This will initialize the instance if it is not initialized. For manual initialization, see :js:meth:`init <Engine.prototype.init>`.
			 * The engine must be loaded beforehand.
			 *
			 * Fails if a canvas cannot be found on the page, or not specified in the configuration.
			 *
			 * @export
			 * @param {?EngineConfig} override An optional configuration override.
			 * @return {!Promise} A Promise that resolves once the engine started.
			 */
			start: function (override) {
				this.config.update(override);
				const me = this;
				// The device request runs alongside the engine download.
				return Promise.all([requestGPU(me), me.init()]).then(function () {
					return startRuntime(me, me.config.args.slice());
				});
			},

			/**
			 * Start the game instance using the given configuration override (if any).
			 *
			 * This will initialize the instance if it is not initialized. For manual initialization, see :js:meth:`init <Engine.prototype.init>`.
			 *
			 * This will load the engine if it is not loaded, and preload the main pck.
			 *
			 * This method expects the initial config (or the override) to have both the :js:attr:`executable` and :js:attr:`mainPack`
			 * properties set (normally done by the editor during export).
			 *
			 * @export
			 * @param {?EngineConfig} override An optional configuration override.
			 * @return {!Promise} A Promise that resolves once the game started.
			 */
			startGame: function (override) {
				this.config.update(override);
				const exe = this.config.executable;
				const pack = this.config.mainPack || `${exe}.pck`;
				const args = ['--main-pack', pack].concat(this.config.args);
				// Start and init with execName as loadPath if not inited.
				const me = this;
				return Promise.all([
					requestGPU(me),
					me.init(exe),
					preloader.loadPromise(pack, me.config.fileSizes[pack]),
				]).then(function (results) {
					return startRuntime(me, args, { path: pack, buffer: results[2] });
				});
			},

			/**
			 * Create a file at the specified ``path`` with the passed as ``buffer`` in the instance's file system.
			 *
			 * @export
			 * @param {string} path The location where the file will be created.
			 * @param {!ArrayBuffer} buffer The content of the file.
			 */
			copyToFS: function (path, buffer) {
				if (this.rtenv == null) {
					throw new Error('Engine must be inited before copying files');
				}
				this.rtenv['copyToFS'](path, buffer);
			},

			/**
			 * Request that the current instance quit.
			 *
			 * This is akin the user pressing the close button in the window manager, and will
			 * have no effect if the engine has crashed, or is stuck in a loop.
			 *
			 * @export
			 */
			requestQuit: function () {
				if (this.rtenv) {
					this.rtenv['request_quit']();
				}
			},

			/**
			 * Forcibly exit the current instance.
			 *
			 * This is akin to terminating the process on a regular OS, and *may* be able to terminate
			 * the engine and free resources even if the engine has crashed, or is stuck in a loop.
			 *
			 * @export
			 */
			forceQuit: function () {
				if (this.rtenv) {
					this.rtenv['force_quit']();
				}
			},

			/**
			 * Editor-Only.
			 *
			 * Adds a new EditorDebuggerSession connected via the given port.
			 *
			 * @export
			 * @param {!MessagePort} port The port used for the debugger session.
			 */
			addDebuggerSession: function (port) {
				if (this.rtenv) {
					this.rtenv['add_debugger_session'](port);
				}
			},

			/**
			 * Install the progressive-web app service worker.
			 *
			 * @export
			 * @return {!Promise} The service worker registration promise.
			 */
			installServiceWorker: function () {
				if (this.config.serviceWorker && 'serviceWorker' in navigator) {
					try {
						return navigator.serviceWorker.register(this.config.serviceWorker);
					} catch (e) {
						return Promise.reject(e);
					}
				}
				return Promise.resolve();
			},
		};

		Engine.prototype = proto;
		return new Engine(initConfig);
	}

	// Closure compiler exported static methods.
	SafeEngine['load'] = Engine.load;
	SafeEngine['unload'] = Engine.unload;
	SafeEngine['requestWebGPUDevice'] = Engine.requestWebGPUDevice;

	// Feature-detection utilities.
	SafeEngine['isWebGLAvailable'] = Features.isWebGLAvailable;
	SafeEngine['isFetchAvailable'] = Features.isFetchAvailable;
	SafeEngine['isSecureContext'] = Features.isSecureContext;
	SafeEngine['isCrossOriginIsolated'] = Features.isCrossOriginIsolated;
	SafeEngine['isSharedArrayBufferAvailable'] = Features.isSharedArrayBufferAvailable;
	SafeEngine['isAudioWorkletAvailable'] = Features.isAudioWorkletAvailable;
	SafeEngine['getMissingFeatures'] = Features.getMissingFeatures;

	return SafeEngine;
}());
if (typeof window !== 'undefined') {
	window['Engine'] = Engine;
}
