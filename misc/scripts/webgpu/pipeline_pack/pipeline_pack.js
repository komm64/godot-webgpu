/**
 * Experiment: records the WebGPU pipelines that a web export binds, and compiles them early on
 * a later visit. Does nothing until the page calls PipelinePack.record() or .replay().
 * See README.md.
 */
(function (root) {
	'use strict';

	const FORMAT = 'godot-webgpu-pipeline-pack';
	const VERSION = 1;
	const STAGES = { render: ['vertex', 'fragment'], compute: ['compute'] };
	const CREATE = { render: 'createRenderPipeline', compute: 'createComputePipeline' };
	const PASSES = ['GPURenderPassEncoder', 'GPURenderBundleEncoder', 'GPUComputePassEncoder'];
	const patchedScopes = new WeakSet();

	function warn(message, err) {
		console.warn(`Pipeline pack: ${message}`, err || ''); // eslint-disable-line no-console
	}

	// Copies plain data with sorted keys and without undefined members, so that equal descriptors
	// give equal JSON. Throws for anything that JSON would change.
	function clean(value) {
		if (value === null || typeof value === 'string' || typeof value === 'boolean') {
			return value;
		}
		if (typeof value === 'number' && Number.isFinite(value) && !Object.is(value, -0)) {
			return value;
		}
		if (Array.isArray(value)) {
			return Array.from(value, (item) => (item === undefined ? null : clean(item)));
		}
		if (isPlain(value)) {
			return Object.fromEntries(Object.keys(value).sort()
				.filter((key) => value[key] !== undefined)
				.map((key) => [key, clean(value[key])]));
		}
		throw new TypeError('unsupported descriptor value');
	}

	function isPlain(value) {
		if (typeof value !== 'object' || value === null) {
			return false;
		}
		const proto = Object.getPrototypeOf(value);
		return proto === null || proto === Object.prototype;
	}

	// Only the outer label is one. A shader constant can have that name too.
	function withoutLabel(descriptor) {
		if (!isPlain(descriptor)) {
			throw new TypeError('unsupported descriptor');
		}
		const { label, ...rest } = descriptor; // eslint-disable-line no-unused-vars
		return rest;
	}

	// Unique descriptors, and which of them each GPU object was made from.
	class Table {
		constructor() {
			this.items = [];
			this.indices = new Map();
			this.objects = new WeakMap();
		}

		add(value) {
			const item = clean(value);
			const key = JSON.stringify(item);
			let index = this.indices.get(key);
			if (index === undefined) {
				index = this.items.push(item) - 1;
				this.indices.set(key, index);
			}
			return index;
		}

		indexOf(object) {
			const index = this.objects.get(object);
			if (index === undefined) {
				throw new TypeError('unknown object or automatic layout');
			}
			return index;
		}
	}

	function makeTables() {
		return { shaders: new Table(), bindGroupLayouts: new Table(), pipelineLayouts: new Table() };
	}

	function tableItems(tables) {
		return Object.fromEntries(Object.entries(tables).map(([name, table]) => [name, table.items]));
	}

	function mapStages(kind, descriptor, getModule) {
		const result = { ...descriptor };
		for (const stage of STAGES[kind]) {
			if (result[stage] !== undefined && result[stage] !== null) {
				if (!isPlain(result[stage])) {
					throw new TypeError('unsupported stage');
				}
				result[stage] = { ...result[stage], module: getModule(result[stage].module, stage) };
			}
		}
		return result;
	}

	function makePipeline(kind, descriptor) {
		const item = clean(descriptor);
		return {
			kind,
			descriptor: item,
			key: JSON.stringify([kind, item]),
			// What the browser compiles: shaders, entry points and constants, but no fixed state.
			program: JSON.stringify(STAGES[kind].map((stage) => {
				const { module, entryPoint, constants } = item[stage] || {};
				return [module, entryPoint, constants];
			})),
		};
	}

	// Returns a function that moves pipelines from one set of descriptor lists to other tables.
	function makeTransfer(from, to) {
		const moved = { shaders: new Map(), bindGroupLayouts: new Map(), pipelineLayouts: new Map() };
		function move(name, index, convert = (item) => item) {
			if (!moved[name].has(index)) {
				if (!Number.isInteger(index) || !from[name][index]) {
					throw new RangeError(`invalid index in ${name}`);
				}
				moved[name].set(index, to[name].add(convert(from[name][index])));
			}
			return moved[name].get(index);
		}
		return function ({ kind, descriptor }) {
			if (!Object.hasOwn(STAGES, kind)) {
				throw new TypeError('invalid pipeline kind');
			}
			const result = mapStages(kind, descriptor, (index) => move('shaders', index));
			result.layout = move('pipelineLayouts', descriptor.layout, (layout) => ({
				...layout,
				bindGroupLayouts: layout.bindGroupLayouts.map((index) => (index === null ? null : move('bindGroupLayouts', index))),
			}));
			return makePipeline(kind, result);
		};
	}

	// Follows the objects of one device. Every native call gets the caller's own descriptor.
	class Session {
		constructor(device, header) {
			this.device = device;
			this.header = header;
			this.closed = false;
			this.tables = makeTables();
			this.native = {};
			for (const name of ['createShaderModule', 'createBindGroupLayout', 'createPipelineLayout',
				'createRenderPipeline', 'createRenderPipelineAsync', 'createComputePipeline', 'createComputePipelineAsync']) {
				this.native[name] = device[name].bind(device);
			}
			this.follow('createShaderModule', this.tables.shaders);
			this.follow('createBindGroupLayout', this.tables.bindGroupLayouts);
			this.follow('createPipelineLayout', this.tables.pipelineLayouts, (descriptor) => ({
				...descriptor,
				bindGroupLayouts: descriptor.bindGroupLayouts.map((layout) => (
					layout === null || layout === undefined ? null : this.tables.bindGroupLayouts.indexOf(layout))),
			}));
			for (const kind of Object.keys(CREATE)) {
				const name = CREATE[kind];
				device[name] = (descriptor) => this.createSync(kind, descriptor);
				device[`${name}Async`] = (descriptor) => this.createAsync(kind, descriptor);
			}
			device.lost.then(() => this.close());
		}

		follow(name, table, convert = (descriptor) => descriptor) {
			this.device[name] = (descriptor) => {
				const object = this.native[name](descriptor);
				try {
					table.objects.set(object, table.add(convert(withoutLabel(descriptor))));
				} catch {
					// Unsupported: pipelines that use this object are left alone.
				}
				return object;
			};
		}

		// Null if the pipeline can't be described safely, for example with an automatic layout:
		// bind groups for one work with that single pipeline object only.
		describe(kind, descriptor) {
			try {
				const result = mapStages(kind, withoutLabel(descriptor), (module) => this.tables.shaders.indexOf(module));
				result.layout = this.tables.pipelineLayouts.indexOf(descriptor.layout);
				return makePipeline(kind, result);
			} catch {
				return null;
			}
		}

		close() {
			this.closed = true;
		}
	}

	class RecordSession extends Session {
		constructor(device, header) {
			super(device, header);
			this.unbound = new WeakMap();
			this.bound = new Map(); // In order of first use.
		}

		remember(pipeline, entry) {
			if (entry) {
				this.unbound.set(pipeline, entry);
			}
			return pipeline;
		}

		createSync(kind, descriptor) {
			return this.remember(this.native[CREATE[kind]](descriptor), this.describe(kind, descriptor));
		}

		createAsync(kind, descriptor) {
			const entry = this.describe(kind, descriptor);
			return this.native[`${CREATE[kind]}Async`](descriptor).then((pipeline) => this.remember(pipeline, entry));
		}

		bind(pipeline) {
			const entry = this.unbound.get(pipeline);
			if (entry) {
				this.unbound.delete(pipeline);
				if (!this.bound.has(entry.key)) {
					this.bound.set(entry.key, entry);
				}
			}
		}

		json() {
			const tables = makeTables(); // Leaves out what no bound pipeline uses.
			const transfer = makeTransfer(tableItems(this.tables), tables);
			const pipelines = Array.from(this.bound.values(), (entry) => {
				const { kind, descriptor } = transfer(entry);
				return { kind, descriptor };
			});
			return JSON.stringify({ header: this.header, ...tableItems(tables), pipelines });
		}
	}

	class ReplaySession extends Session {
		constructor(device, header, stats, limit) {
			super(device, header);
			this.stats = stats;
			this.limit = limit;
			this.queue = [];
			this.jobs = new Map(); // Started by the pack and not failed.
			this.requested = new Set(); // Left to the engine, which asked first.
			this.running = 0;
			this.programs = new Map();
			this.objects = { shaders: [], bindGroupLayouts: [], pipelineLayouts: [] };
		}

		load(pack) {
			if (this.closed) {
				return;
			}
			for (const name of Object.keys(this.header)) {
				if (JSON.stringify(pack.header[name]) !== JSON.stringify(this.header[name])) {
					throw new Error(`made for another ${name}`);
				}
			}
			this.queue = pack.pipelines.map(makeTransfer(pack, this.tables));
			this.stats.loaded = this.queue.length;
			this.pump();
		}

		// The engine's own requests count too, so that the pack gives way to them.
		track(program, promise) {
			this.running++;
			this.programs.set(program, (this.programs.get(program) || 0) + 1);
			const done = () => {
				this.running--;
				const left = this.programs.get(program) - 1;
				if (left) {
					this.programs.set(program, left);
				} else {
					this.programs.delete(program);
				}
				this.pump();
			};
			promise.then(done, done);
			return promise;
		}

		pump() {
			for (let i = 0; i < this.queue.length && this.running < this.limit;) {
				const entry = this.queue[i];
				if (this.requested.has(entry.key) || this.jobs.has(entry.key)) {
					this.queue.splice(i, 1);
				} else if (this.programs.has(entry.program)) {
					i++; // The browser reuses the shaders of a finished pipeline only.
				} else {
					this.queue.splice(i, 1);
					this.compile(entry);
				}
			}
		}

		compile(entry) {
			const job = { pipeline: null, promise: null };
			let native = null;
			// Pushed and popped within one task, so the engine's own scopes are not affected.
			this.device.pushErrorScope('validation');
			try {
				const descriptor = mapStages(entry.kind, entry.descriptor, (index) => this.object('shaders', index));
				descriptor.layout = this.object('pipelineLayouts', entry.descriptor.layout);
				native = this.native[`${CREATE[entry.kind]}Async`](descriptor);
			} catch (err) {
				native = Promise.reject(err);
			}
			this.device.popErrorScope().catch(() => {});
			job.promise = native.then((pipeline) => {
				job.pipeline = pipeline;
				this.stats.compiled++;
				return pipeline;
			});
			this.jobs.set(entry.key, job);
			job.promise.catch((err) => {
				this.jobs.delete(entry.key); // The engine's request goes to the browser.
				this.stats.failed++;
				if (!this.closed) {
					warn('a pipeline failed to compile.', err);
				}
			});
			this.track(entry.program, job.promise);
		}

		object(name, index) {
			const objects = this.objects[name];
			if (!objects[index]) {
				const item = this.tables[name].items[index];
				if (name === 'shaders') {
					objects[index] = this.native.createShaderModule(item);
				} else if (name === 'bindGroupLayouts') {
					objects[index] = this.native.createBindGroupLayout(item);
				} else {
					objects[index] = this.native.createPipelineLayout({
						...item,
						bindGroupLayouts: item.bindGroupLayouts.map((i) => (i === null ? null : this.object('bindGroupLayouts', i))),
					});
				}
			}
			return objects[index];
		}

		createSync(kind, descriptor) {
			const entry = this.describe(kind, descriptor);
			const job = entry && this.jobs.get(entry.key);
			if (job && job.pipeline) {
				this.stats.reused++;
				return job.pipeline;
			}
			// A compile that is still running can't be waited for here.
			this.stats.missed++;
			if (entry && !job) {
				this.requested.add(entry.key);
			}
			return this.native[CREATE[kind]](descriptor);
		}

		createAsync(kind, descriptor) {
			const create = this.native[`${CREATE[kind]}Async`];
			const entry = this.describe(kind, descriptor);
			const job = entry && this.jobs.get(entry.key);
			if (job) {
				// The caller may change its descriptor before a fallback needs it.
				const own = mapStages(kind, entry.descriptor, (_, stage) => descriptor[stage].module);
				own.layout = descriptor.layout;
				if (descriptor.label !== undefined) {
					own.label = descriptor.label;
				}
				const request = job.promise.then((pipeline) => {
					this.stats.reused++;
					return pipeline;
				}, () => {
					this.stats.missed++;
					return create(own);
				});
				// Reserve capacity before rejection handlers can start another compile.
				return job.pipeline ? request : this.track(entry.program, request);
			}
			this.stats.missed++;
			if (!entry) {
				return create(descriptor);
			}
			this.requested.add(entry.key);
			return this.track(entry.program, create(descriptor));
		}

		close() {
			super.close();
			this.queue = [];
			this.jobs.clear();
			this.objects = { shaders: [], bindGroupLayouts: [], pipelineLayouts: [] };
		}
	}

	function checkOptions(options, names) {
		for (const name of names) {
			if (!options || typeof options[name] !== 'string' || !options[name]) {
				throw new TypeError(`PipelinePack: "${name}" must be a non-empty string.`);
			}
		}
	}

	// Calls attach() with the first device, and with the next one after a loss.
	function onDevice(scope, options, attach) {
		if (patchedScopes.has(scope)) {
			throw new Error('PipelinePack: already enabled on this page.');
		}
		if (!scope.GPUAdapter || !scope.navigator || !scope.navigator.gpu) {
			warn('WebGPU is not available.');
			return;
		}
		patchedScopes.add(scope);
		let session = null;
		const proto = scope.GPUAdapter.prototype;
		const requestDevice = proto.requestDevice;
		proto.requestDevice = async function (...args) {
			const device = await requestDevice.apply(this, args);
			if (!session || session.closed) {
				try {
					session = attach(device, {
						format: FORMAT,
						version: VERSION,
						build: options.build,
						renderer: options.renderer,
						canvas: scope.navigator.gpu.getPreferredCanvasFormat(),
						features: Array.from(device.features).sort(),
					});
				} catch (err) {
					warn('could not follow the device.', err);
				}
			}
			return device;
		};
	}

	function record(options, scope = root) {
		checkOptions(options, ['build', 'renderer']);
		let session = null;
		onDevice(scope, options, (device, header) => {
			session = new RecordSession(device, header);
			return session;
		});
		for (const name of PASSES) {
			const proto = scope[name] && scope[name].prototype;
			if (proto) {
				const setPipeline = proto.setPipeline;
				proto.setPipeline = function (pipeline) {
					setPipeline.call(this, pipeline);
					if (session) {
						session.bind(pipeline);
					}
				};
			}
		}
		return {
			json() {
				if (!session) {
					throw new Error('PipelinePack: the page has not requested a device yet.');
				}
				return session.json();
			},
		};
	}

	function replay(options, scope = root) {
		checkOptions(options, ['build', 'renderer', 'url']);
		const stats = { loaded: 0, compiled: 0, failed: 0, reused: 0, missed: 0 };
		const limit = Math.max(Math.floor(((scope.navigator && scope.navigator.hardwareConcurrency) || 1) / 2) - 1, 1);
		let pack = null;
		onDevice(scope, options, (device, header) => {
			const session = new ReplaySession(device, header, stats, limit);
			pack.then((data) => data && session.load(data)).catch((err) => warn('not used.', err));
			return session;
		});
		// Starts now, next to the engine's downloads. Startup never waits for it.
		pack = Promise.resolve().then(() => scope.fetch(options.url)).then((response) => {
			if (!response.ok) {
				throw new Error(`HTTP ${response.status}`);
			}
			return response.json();
		}).catch((err) => {
			warn('could not be loaded.', err);
			return null;
		});
		return { stats };
	}

	const PipelinePack = { record, replay };
	if (typeof module !== 'undefined' && module.exports) {
		module.exports = PipelinePack;
	} else {
		root.PipelinePack = PipelinePack;
	}
}(globalThis));
