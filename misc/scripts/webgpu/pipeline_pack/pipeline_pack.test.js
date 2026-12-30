'use strict';

const assert = require('node:assert/strict');
const { test } = require('node:test');
const { setImmediate: tick } = require('node:timers/promises');
const PipelinePack = require('./pipeline_pack.js');

const OPTIONS = { build: 'build-1', renderer: 'mobile' };

// A page with a fake WebGPU. Async pipelines stay pending until the test settles them.
function makeScope({ cores = 8, features = ['b', 'a'], canvas = 'bgra8unorm', fetch } = {}) {
	const devices = [];
	class GPUDevice {
		constructor() {
			this.features = new Set(features);
			this.lost = new Promise((resolve) => {
				this.lose = () => resolve({ reason: 'unknown' });
			});
			this.calls = [];
			this.scopes = 0;
			devices.push(this);
		}

		create(type, descriptor) {
			const call = { type, descriptor, object: { type } };
			this.calls.push(call);
			return call;
		}

		createShaderModule(descriptor) {
			return this.create('shader', descriptor).object;
		}

		createBindGroupLayout(descriptor) {
			return this.create('group', descriptor).object;
		}

		createPipelineLayout(descriptor) {
			return this.create('layout', descriptor).object;
		}

		createRenderPipeline(descriptor) {
			return this.create('sync', descriptor).object;
		}

		createComputePipeline(descriptor) {
			return this.create('sync', descriptor).object;
		}

		createRenderPipelineAsync(descriptor) {
			const call = this.create('async', descriptor);
			return new Promise((resolve, reject) => {
				call.resolve = () => resolve(call.object);
				call.reject = reject;
			});
		}

		createComputePipelineAsync(descriptor) {
			return GPUDevice.prototype.createRenderPipelineAsync.call(this, descriptor);
		}

		pushErrorScope() {
			this.scopes++;
		}

		popErrorScope() {
			this.scopes--;
			return Promise.resolve(null);
		}

		of(type) {
			return this.calls.filter((call) => call.type === type);
		}
	}
	class GPUAdapter {
		async requestDevice() {
			return new GPUDevice();
		}
	}
	class GPURenderPassEncoder {
		setPipeline(pipeline) {
			this.pipeline = pipeline;
		}
	}
	class GPUComputePassEncoder extends GPURenderPassEncoder {
		setPipeline(pipeline) {
			this.pipeline = pipeline;
		}
	}
	return {
		GPUAdapter, GPURenderPassEncoder, GPUComputePassEncoder, devices, fetch,
		navigator: { hardwareConcurrency: cores, gpu: { getPreferredCanvasFormat: () => canvas } },
	};
}

function freeze(value) {
	Object.values(value).filter((item) => item && typeof item === 'object' && !item.type).forEach(freeze);
	return Object.freeze(value);
}

function makeLayout(device, visibility = 4) {
	const group = device.createBindGroupLayout(freeze({ label: 'group', entries: [{ binding: 0, visibility, buffer: { type: 'uniform' } }] }));
	return device.createPipelineLayout(freeze({ label: 'layout', bindGroupLayouts: [group, null] }));
}

function compute(device, code, { constants, label = 'compute', layout = makeLayout(device) } = {}) {
	return freeze({ label, layout, compute: { module: device.createShaderModule({ label, code }), entryPoint: undefined, constants } });
}

function render(device, code, cullMode = 'none', constants = { 0: 1.5, label: 2 }) {
	return freeze({
		label: 'render',
		layout: makeLayout(device),
		vertex: { module: device.createShaderModule({ code }), constants, buffers: [] },
		primitive: { topology: 'triangle-list', cullMode, stripIndexFormat: undefined },
		multisample: { count: 4, mask: 0xffffffff, alphaToCoverageEnabled: false },
		fragment: { module: device.createShaderModule({ code: 'fragment' }), targets: [undefined, { format: 'rgba16float', writeMask: 15 }] },
	});
}

// Records what build(device) returns: [method, descriptor] pairs, all of them bound.
async function recordPack(build, scopeOptions) {
	const scope = makeScope(scopeOptions);
	const recorder = PipelinePack.record(OPTIONS, scope);
	const device = await new scope.GPUAdapter().requestDevice();
	const pass = new scope.GPURenderPassEncoder();
	for (const [method, descriptor] of build(device)) {
		pass.setPipeline(device[method](descriptor));
	}
	return JSON.parse(recorder.json());
}

async function startReplay(pack, scopeOptions = {}, options = OPTIONS) {
	const scope = makeScope({ fetch: async () => ({ ok: true, json: async () => pack }), ...scopeOptions });
	const { stats } = PipelinePack.replay({ ...options, url: 'pack.json' }, scope);
	const device = await new scope.GPUAdapter().requestDevice();
	await tick();
	return { scope, stats, device };
}

function muteWarnings(t) {
	return t.mock.method(console, 'warn', () => {}).mock;
}

test('records bound pipelines in order of first use, without labels and duplicates', async () => {
	const scope = makeScope();
	const recorder = PipelinePack.record(OPTIONS, scope);
	assert.throws(() => recorder.json(), /not requested a device/);
	const device = await new scope.GPUAdapter().requestDevice();
	const first = device.createComputePipeline(compute(device, 'shared', { label: 'x' }));
	const same = device.createComputePipeline(compute(device, 'shared', { label: 'y' }));
	device.createComputePipeline(compute(device, 'never bound'));
	const pending = device.createRenderPipelineAsync(render(device, 'shared'));
	device.of('async')[0].resolve();
	const second = await pending;

	const renderPass = new scope.GPURenderPassEncoder();
	const computePass = new scope.GPUComputePassEncoder();
	renderPass.setPipeline(second);
	computePass.setPipeline(first);
	computePass.setPipeline(same);
	assert.equal(renderPass.pipeline, second);
	assert.equal(computePass.pipeline, same);

	const pack = JSON.parse(recorder.json());
	assert.deepEqual(pack.header, {
		format: 'godot-webgpu-pipeline-pack', version: 1, ...OPTIONS, canvas: 'bgra8unorm', features: ['a', 'b'],
	});
	assert.deepEqual(pack.shaders, [{ code: 'shared' }, { code: 'fragment' }]);
	assert.deepEqual(pack.bindGroupLayouts, [{ entries: [{ binding: 0, buffer: { type: 'uniform' }, visibility: 4 }] }]);
	assert.deepEqual(pack.pipelineLayouts, [{ bindGroupLayouts: [0, null] }]);
	assert.deepEqual(pack.pipelines, [{
		kind: 'render',
		descriptor: {
			layout: 0,
			vertex: { module: 0, constants: { 0: 1.5, label: 2 }, buffers: [] },
			primitive: { topology: 'triangle-list', cullMode: 'none' },
			multisample: { count: 4, mask: 0xffffffff, alphaToCoverageEnabled: false },
			fragment: { module: 1, targets: [null, { format: 'rgba16float', writeMask: 15 }] },
		},
	}, { kind: 'compute', descriptor: { layout: 0, compute: { module: 0 } } }]);
});

test('leaves out automatic layouts and values that JSON would change', async () => {
	const pack = await recordPack((device) => [
		['createComputePipeline', compute(device, 'a', { layout: 'auto' })],
		['createComputePipeline', compute(device, 'b', { constants: { 0: NaN } })],
		['createComputePipeline', compute(device, 'c', { constants: { 0: -0 } })],
		['createComputePipeline', compute(device, 'd')],
	]);
	assert.deepEqual(pack.shaders, [{ code: 'd' }]);
	assert.equal(pack.pipelines.length, 1);
});

test('gives identical requests the pending or the ready pipeline', async () => {
	const pack = await recordPack((device) => [['createRenderPipeline', render(device, 'a')]]);
	const { device, stats } = await startReplay(pack);
	const warm = device.of('async');
	assert.equal(warm.length, 1);
	assert.equal(device.scopes, 0);
	assert.deepEqual(warm[0].descriptor.vertex.constants, { 0: 1.5, label: 2 });

	const pending = device.createRenderPipelineAsync(render(device, 'a'));
	warm[0].resolve();
	assert.equal(await pending, warm[0].object);
	assert.equal(await device.createRenderPipelineAsync(render(device, 'a')), warm[0].object);
	assert.equal(device.createRenderPipeline(render(device, 'a')), warm[0].object);
	assert.equal(device.calls.filter(({ type }) => type.endsWith('sync')).length, 1);
	assert.deepEqual(stats, { loaded: 1, compiled: 1, failed: 0, reused: 3, missed: 0 });
});

test('passes different requests through unchanged', async () => {
	const pack = await recordPack((device) => [['createComputePipeline', compute(device, 'a', { constants: { 0: 1 } })]]);
	const { device, stats } = await startReplay(pack);
	device.of('async')[0].resolve();
	await tick();
	for (const descriptor of [
		compute(device, 'other', { constants: { 0: 1 } }),
		compute(device, 'a', { constants: { 0: 2 } }),
		compute(device, 'a', { constants: { 0: 1 }, layout: makeLayout(device, 1) }),
		compute(device, 'a', { constants: { 0: 1 }, layout: 'auto' }),
	]) {
		device.createComputePipelineAsync(descriptor);
		assert.equal(device.calls.at(-1).type, 'async');
		assert.equal(device.calls.at(-1).descriptor, descriptor);
	}
	assert.equal(stats.reused, 0);
});

test('a synchronous request does not wait for a pending compile', async () => {
	const pack = await recordPack((device) => [['createComputePipeline', compute(device, 'a')]]);
	const { device } = await startReplay(pack);
	const pipeline = device.createComputePipeline(compute(device, 'a'));
	assert.equal(pipeline, device.of('sync')[0].object);
});

test('limits compiles and never runs two of the same shaders and constants', async () => {
	const pack = await recordPack((device) => [
		['createRenderPipeline', render(device, 'a', 'none')],
		['createRenderPipeline', render(device, 'a', 'back')],
		['createRenderPipeline', render(device, 'b')],
		['createRenderPipeline', render(device, 'c')],
	]);
	const names = (device) => device.of('async').map(({ descriptor }) => (
		`${device.of('shader').find(({ object }) => object === descriptor.vertex.module).descriptor.code}:${descriptor.primitive.cullMode}`));

	const { device } = await startReplay(pack, { cores: 6 }); // Two at a time.
	assert.deepEqual(names(device), ['a:none', 'b:none']);
	device.of('async')[1].resolve();
	await tick();
	assert.deepEqual(names(device), ['a:none', 'b:none', 'c:none']);
	device.of('async')[0].resolve();
	await tick();
	assert.deepEqual(names(device), ['a:none', 'b:none', 'c:none', 'a:back']);

	const single = await startReplay(pack, { cores: 1 });
	assert.equal(single.device.of('async').length, 1);
});

test('does not compile what the engine requested first', async () => {
	const pack = await recordPack((device) => [
		['createComputePipeline', compute(device, 'a')],
		['createComputePipeline', compute(device, 'b')],
	]);
	const { device } = await startReplay(pack, { cores: 1 });
	device.createComputePipelineAsync(compute(device, 'b'));
	assert.equal(device.of('async').length, 2);
	device.of('async').forEach((call) => call.resolve());
	await tick();
	assert.equal(device.of('async').length, 2);
});

test('a failed compile falls back to the request of the engine', async (t) => {
	muteWarnings(t);
	const pack = await recordPack((device) => [
		['createComputePipeline', compute(device, 'a')],
		['createComputePipeline', compute(device, 'b')],
	]);
	const { device, stats } = await startReplay(pack, { cores: 1 });
	const descriptor = compute(device, 'a', { label: 'mine' });
	const request = device.createComputePipelineAsync(descriptor);
	device.of('async')[0].reject(new Error('internal'));
	await tick();
	assert.equal(device.of('async').length, 2);
	const retry = device.of('async')[1];
	assert.equal(retry.descriptor.layout, descriptor.layout);
	assert.equal(retry.descriptor.compute.module, descriptor.compute.module);
	assert.equal(retry.descriptor.label, 'mine');
	retry.resolve();
	assert.equal(await request, retry.object);
	assert.equal(stats.failed, 1);
	assert.equal(device.of('async').length, 3);
});

test('ignores missing, broken and stale packs', async (t) => {
	const warnings = muteWarnings(t);
	const good = await recordPack((device) => [['createComputePipeline', compute(device, 'a')]]);
	const badIndex = structuredClone(good);
	badIndex.pipelines[0].descriptor.layout = 7;
	const cases = [
		[good, { fetch: async () => ({ ok: false, status: 404 }) }],
		[good, { fetch: async () => Promise.reject(new TypeError('network')) }],
		[{}, {}],
		[badIndex, {}],
		[{ ...good, header: { ...good.header, version: 2 } }, {}],
		[good, { canvas: 'rgba8unorm' }],
		[good, { features: ['a'] }],
		[good, {}, { ...OPTIONS, build: 'build-2' }],
		[good, {}, { ...OPTIONS, renderer: 'forward_plus' }],
	];
	for (const [index, args] of cases.entries()) {
		const { device } = await startReplay(...args);
		assert.equal(device.of('async').length, 0, `case ${index}`);
		assert.equal(warnings.callCount(), index + 1, `case ${index}`);
		assert.equal(device.createComputePipeline(compute(device, 'a')), device.of('sync')[0].object);
	}
});

test('stops after a device loss and starts again on the next device', async () => {
	const pack = await recordPack((device) => [
		['createComputePipeline', compute(device, 'a')],
		['createComputePipeline', compute(device, 'b')],
	]);
	const { device, scope } = await startReplay(pack, { cores: 1 });
	device.of('async')[0].resolve();
	device.lose();
	await tick();
	const before = device.of('async').length;
	device.createComputePipelineAsync(compute(device, 'a'));
	assert.equal(device.of('async').length, before + 1);

	const next = await new scope.GPUAdapter().requestDevice();
	await tick();
	assert.equal(next.of('async').length, 1);
});

test('the engine gets its device while the pack is still loading', async () => {
	const { device, stats } = await startReplay(null, { fetch: () => new Promise(() => {}) });
	assert.equal(device.createComputePipeline(compute(device, 'a')), device.of('sync')[0].object);
	assert.equal(stats.loaded, 0);
});

test('checks its options and can be enabled once per page', () => {
	const scope = makeScope();
	assert.throws(() => PipelinePack.record({ build: '' }, scope), TypeError);
	PipelinePack.record(OPTIONS, scope);
	assert.throws(() => PipelinePack.record(OPTIONS, scope), /already enabled/);
});
