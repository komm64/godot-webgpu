import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const enginePath = path.resolve(__dirname, '../../platform/web/js/engine/engine.js');
const engineSource = fs.readFileSync(enginePath, 'utf8');

function loadEngine({ navigator, console: customConsole }) {
	const context = vm.createContext({
		Features: {},
		Preloader: function () {},
		InternalConfig: function () {},
		window: {},
		navigator,
		console: customConsole,
	});
	vm.runInContext(engineSource, context, { filename: enginePath });
	return context.window.Engine;
}

function makeDevice(id) {
	return {
		id,
		lost: new Promise(() => {}),
		addEventListener() {},
	};
}

function makeLimits(values) {
	const proto = {};
	for (const [key, val] of Object.entries(values)) {
		Object.defineProperty(proto, key, {
			get() {
				return val;
			},
			enumerable: true,
		});
	}
	return Object.create(proto);
}

function makeAdapter({ id, features, limits, info, onRequestDevice }) {
	let used = false;
	return {
		id,
		features: new Set(features),
		limits: makeLimits(limits),
		info,
		requestDevice(descriptor) {
			if (used) {
				return Promise.reject(new Error(`Adapter ${id} already used`));
			}
			used = true;
			return onRequestDevice(descriptor);
		},
	};
}

function makeConsole() {
	const warns = [];
	const errors = [];
	return {
		warns,
		errors,
		warn(...args) {
			warns.push(args);
		},
		error(...args) {
			errors.push(args);
		},
	};
}

const checks = [
	{
		name: 'first try succeeds with one request carrying all features and limits',
		async run() {
			const limits = { maxTextureDimension2D: 8192, maxBufferSize: 268435456 };
			const info = { vendor: 'v', architecture: 'a', device: 'd', description: 'desc' };
			const device1 = makeDevice('dev1');
			const deviceCalls = [];
			const adapter1 = makeAdapter({
				id: 'a1',
				features: ['shader-f16', 'texture-compression-bc'],
				limits,
				info,
				onRequestDevice(desc) {
					deviceCalls.push(desc);
					return Promise.resolve(device1);
				},
			});

			let adapterCalls = 0;
			const con = makeConsole();
			const Engine = loadEngine({
				navigator: {
					gpu: {
						requestAdapter() {
							adapterCalls += 1;
							return Promise.resolve(adapter1);
						},
					},
				},
				console: con,
			});

			const result = await Engine.requestWebGPUDevice();
			assert.equal(adapterCalls, 1);
			assert.equal(deviceCalls.length, 1);
			assert.deepEqual([...deviceCalls[0].requiredFeatures], ['shader-f16', 'texture-compression-bc']);
			assert.deepEqual({ ...deviceCalls[0].requiredLimits }, limits);
			assert.equal(result.device, device1);
			assert.deepEqual({ ...result.adapterInfo }, info);
			assert.equal(con.warns.length, 0);
		},
	},
	{
		name: 'rejected first try retries on a new adapter without requiredFeatures and with limits',
		async run() {
			const limits = { maxTextureDimension2D: 8192, maxBufferSize: 268435456 };
			const info = { vendor: 'v', architecture: 'a', device: 'd', description: 'desc' };
			const firstErr = new Error('feature rejected');
			const device2 = makeDevice('dev2');
			const a1Calls = [];
			const a2Calls = [];

			const adapter1 = makeAdapter({
				id: 'a1',
				features: ['shader-f16', 'bgra8unorm-storage'],
				limits,
				info,
				onRequestDevice(desc) {
					a1Calls.push(desc);
					return Promise.reject(firstErr);
				},
			});
			const adapter2 = makeAdapter({
				id: 'a2',
				features: ['shader-f16', 'bgra8unorm-storage'],
				limits,
				info,
				onRequestDevice(desc) {
					a2Calls.push(desc);
					return Promise.resolve(device2);
				},
			});

			const adapters = [adapter1, adapter2];
			const adapterArgCounts = [];
			const con = makeConsole();
			const Engine = loadEngine({
				navigator: {
					gpu: {
						requestAdapter(...args) {
							adapterArgCounts.push(args.length);
							return Promise.resolve(adapters.shift() || null);
						},
					},
				},
				console: con,
			});

			const result = await Engine.requestWebGPUDevice();
			assert.deepEqual(adapterArgCounts, [0, 0]);
			assert.equal(a1Calls.length, 1);
			assert.deepEqual([...a1Calls[0].requiredFeatures], ['shader-f16', 'bgra8unorm-storage']);
			assert.deepEqual({ ...a1Calls[0].requiredLimits }, limits);
			assert.equal(a2Calls.length, 1);
			assert.deepEqual([...(a2Calls[0].requiredFeatures ?? [])], []);
			assert.deepEqual({ ...a2Calls[0].requiredLimits }, limits);
			assert.equal(result.device, device2);
			assert.deepEqual({ ...result.adapterInfo }, info);
			assert.equal(con.warns.length, 1);
			assert.equal(con.warns[0].includes(firstErr), true);
		},
	},
	{
		name: 'two rejections reject with the first error',
		async run() {
			const limits = { maxTextureDimension2D: 4096 };
			const firstErr = new Error('first failure');
			const secondErr = new Error('second failure');

			const adapters = [
				makeAdapter({
					id: 'a1',
					features: ['shader-f16'],
					limits,
					info: {},
					onRequestDevice() {
						return Promise.reject(firstErr);
					},
				}),
				makeAdapter({
					id: 'a2',
					features: ['shader-f16'],
					limits,
					info: {},
					onRequestDevice() {
						return Promise.reject(secondErr);
					},
				}),
			];

			const con = makeConsole();
			const Engine = loadEngine({
				navigator: {
					gpu: {
						requestAdapter() {
							return Promise.resolve(adapters.shift() || null);
						},
					},
				},
				console: con,
			});

			await assert.rejects(
				() => Engine.requestWebGPUDevice(),
				(err) => err === firstErr
			);
			assert.equal(con.warns.length, 1);
			assert.equal(con.warns[0].includes(firstErr), true);
		},
	},
	{
		name: 'no adapter gives the error of today',
		async run() {
			const con1 = makeConsole();
			const EngineNoGpu = loadEngine({ navigator: {}, console: con1 });
			await assert.rejects(
				() => EngineNoGpu.requestWebGPUDevice(),
				{ message: 'WebGPU is not available in this browser.' }
			);
			assert.equal(con1.warns.length, 0);

			const con2 = makeConsole();
			const EngineNullAdapter = loadEngine({
				navigator: {
					gpu: {
						requestAdapter() {
							return Promise.resolve(null);
						},
					},
				},
				console: con2,
			});
			await assert.rejects(
				() => EngineNullAdapter.requestWebGPUDevice(),
				{ message: 'WebGPU is not available in this browser.' }
			);
			assert.equal(con2.warns.length, 0);
		},
	},
];

let failed = 0;
for (const check of checks) {
	try {
		await check.run();
		console.log(`PASS: ${check.name}`);
	} catch (err) {
		failed += 1;
		const msg = String(err && err.message ? err.message : err).replace(/\s+/g, ' ').trim();
		console.log(`FAIL: ${check.name} (${msg})`);
	}
}

if (failed > 0) {
	process.exit(1);
}
