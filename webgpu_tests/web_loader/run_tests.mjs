// Run with Node.js 22+: node --test webgpu_tests/web_loader/run_tests.mjs
// Exercise the actual web loader. Only the browser APIs and Emscripten module
// are stand-ins; compilation and instantiation use real WebAssembly.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';

const source = ['features', 'preloader', 'config', 'engine'].map((name) =>
	readFileSync(new URL(`../../platform/web/js/engine/${name}.js`, import.meta.url), 'utf8')).join('\n');
const wasm = new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]);

function fixture(options = {}) {
	const device = { lost: new Promise(() => {}), addEventListener() {} };
	const log = { adapters: 0, devices: [], fetches: [], copies: [], starts: [] };
	class HTMLCanvasElement {}
	const canvas = new HTMLCanvasElement();
	const context = {
		window: {}, HTMLCanvasElement, console, Response, ReadableStream,
		requestAnimationFrame() {}, setTimeout: (fn) => setTimeout(fn, 0),
		WebAssembly: options.buffered ? { instantiate: WebAssembly.instantiate } : WebAssembly,
		navigator: {
			language: 'en',
			gpu: {
				async requestAdapter() {
					log.adapters++;
					if (options.fail === 'adapter') return null;
					return {
						features: new Set(),
						async requestDevice() {
							if (options.fail === 'device') throw new Error('device');
							return device;
						},
					};
				},
			},
		},
		async fetch(path) {
			log.fetches.push(path);
			if (options.fail === path) return new Response('', { status: 404 });
			if (path.endsWith('.pck')) return new Response('pack');
			if (options.fail === 'stream') {
				return new Response(new ReadableStream({ pull(controller) { controller.error(new Error('stream')); } }));
			}
			return new Response(options.fail === 'invalid' ? 'badwasm' : wasm);
		},
		Godot(config) {
			log.devices.push(config.preinitializedWebGPUDevice);
			if (options.fail === 'factory') throw new Error('factory');
			if (options.fail === 'module') return Promise.reject(new Error('module'));
			const module = {
				initFS() {
					if (options.fail === 'fs') return Promise.reject(new Error('fs'));
					if (options.fail === 'mount') throw new Error('mount');
					return Promise.resolve();
				},
				initConfig(settings) {
					assert.equal(settings.canvas, canvas);
					if (options.fail === 'initConfig') throw new Error('initConfig');
				},
				copyToFS(path) {
					if (options.fail === 'copyToFS' && path.endsWith('.pck')) throw new Error('copyToFS');
					log.copies.push(path);
				},
				callMain(args) {
					if (options.mutateCallMainArgs) args.unshift('./game');
					if (options.fail === 'callMain') throw new Error('callMain');
					log.starts.push(Array.from(args));
				},
			};
			// Like older Emscripten versions, then() need not return a promise.
			return { then(ready) { config.instantiateWasm({}, () => ready(module)); } };
		},
	};
	vm.runInNewContext(source, context);
	const { Engine } = context.window;
	const engine = new Engine({
		executable: 'game', renderingDriver: options.driver || 'webgpu', canvas,
		preinitializedWebGPUDevice: options.injected, args: ['--verbose'],
	});
	return { Engine, engine, device, log, context };
}

for (const mode of ['startGame', 'init/startGame', 'init/start', 'load/start', 'injected', 'webgl']) {
	test(mode, async () => {
		const injected = mode === 'injected' ? {} : undefined;
		const { Engine, engine, device, log } = fixture({ injected, driver: mode === 'webgl' ? 'opengl3' : 'webgpu' });
		if (mode.startsWith('init/')) {
			const first = engine.init('game');
			assert.equal(engine.init('game'), first);
			await first;
		}
		if (mode === 'load/start') await Engine.load('game');
		if (mode.endsWith('/start')) await engine.start();
		else await engine.startGame();
		assert.equal(log.adapters, injected || mode === 'webgl' ? 0 : 1);
		assert.equal(log.devices.length, 1);
		assert.equal(log.devices[0], mode === 'webgl' ? undefined : injected || device);
		assert.equal(log.starts.length, 1);
	});
}

for (const fail of ['game.wasm', 'game.pck', 'invalid', 'buffered', 'stream', 'factory', 'module', 'fs', 'mount', 'adapter']) {
	test(`${fail}: reject and retry`, { timeout: 3000 }, async () => {
		const options = { fail: fail === 'buffered' ? 'invalid' : fail, buffered: fail === 'buffered' };
		const { engine, log } = fixture(options);
		await assert.rejects(engine.startGame(), options.fail === 'invalid' ? WebAssembly.CompileError : new RegExp(fail));
		assert.equal(log.starts.length, 0);
		if (fail === 'adapter') assert.equal(log.fetches.length, 0);
		options.fail = null;
		await engine.startGame();
		assert.deepEqual(log.copies, ['game.pck']);
		assert.deepEqual(log.starts, [['--main-pack', 'game.pck', '--verbose']]);
	});
}

for (const fail of ['initConfig', 'copyToFS', 'callMain']) {
	test(`${fail}: retry keeps user preloads and args, not the failed launch's pack`, { timeout: 3000 }, async () => {
		const options = { fail };
		const { engine, log } = fixture(options);
		await engine.preloadFile(new Uint8Array([1]), 'extra.dat');
		await assert.rejects(engine.startGame({ args: ['--quiet'] }), new RegExp(fail));
		options.fail = null;
		await engine.startGame({ mainPack: 'retry.pck' });
		assert.deepEqual(log.starts, [['--main-pack', 'retry.pck', '--quiet']]);
		// Only a failure inside callMain happens after the first pack was copied.
		assert.deepEqual(log.copies, fail === 'callMain' ? ['extra.dat', 'game.pck', 'retry.pck'] : ['extra.dat', 'retry.pck']);
	});
}

test('manual start after failed startGame does not inherit a pack', async () => {
	const options = { fail: 'initConfig' };
	const { engine, log } = fixture(options);
	await assert.rejects(engine.startGame(), /initConfig/);
	options.fail = null;
	await engine.start();
	assert.deepEqual(log.starts, [['--verbose']]);
	assert.deepEqual(log.copies, []);
});

test('manual init can retry after a missing path or failed explicit load', async () => {
	const options = { fail: 'game.wasm' };
	const { engine, Engine } = fixture(options);
	await assert.rejects(engine.init(), /base path/);
	await assert.rejects(Engine.load('game'), /game.wasm/);
	options.fail = null;
	await engine.init('game');
	await engine.start();
});

test('manual start does not share caller arguments with Emscripten', async () => {
	const { Engine, engine, log } = fixture({ mutateCallMainArgs: true });
	const args = ['--verbose'];
	await Engine.load('game');
	await engine.start({ args });
	assert.deepEqual(log.starts, [['./game', '--verbose']]);
	assert.deepEqual(args, ['--verbose']);
});

test('device failure preserves an explicit load for a pathless retry', async () => {
	const options = { fail: 'device' };
	const { Engine, engine, log } = fixture(options);
	const explicit = Engine.load('game');
	await explicit;
	await assert.rejects(engine.init(), /device/);
	assert.equal(Engine.load('game'), explicit);
	options.fail = null;
	await engine.init();
	assert.deepEqual(log.fetches, ['game.wasm']);
});

test('an explicit load started while acquiring the device is not owned by init', async () => {
	const options = { fail: 'factory' };
	const { Engine, engine, log } = fixture(options);
	const initializing = engine.init('game');
	const explicit = Engine.load('game');
	await assert.rejects(initializing, /factory/);
	assert.equal(Engine.load('game'), explicit);
	options.fail = null;
	await engine.init();
	assert.deepEqual(log.fetches, ['game.wasm']);
});

test('a failed init releases the load it started itself', async () => {
	const options = { fail: 'factory' };
	const { engine, log } = fixture(options);
	await assert.rejects(engine.init('game'), /factory/);
	await assert.rejects(engine.init(), /base path/);
	options.fail = null;
	await engine.init('game');
	assert.deepEqual(log.fetches, ['game.wasm', 'game.wasm']);
});

test('the export shell displays a WASM download failure instead of remaining on progress', { timeout: 3000 }, async () => {
	const { context } = fixture({ fail: 'game.wasm' });
	Object.assign(context.window, { Response, fetch: context.fetch, isSecureContext: true });
	const shell = readFileSync(new URL('../../misc/dist/html/full-size.html', import.meta.url), 'utf8')
		.split('<script>')[1].split('</script>')[0]
		.replace('$GODOT_CONFIG', JSON.stringify({ executable: 'game', renderingDriver: 'webgpu' }))
		.replace('$GODOT_THREADS_ENABLED', 'false');
	const elements = {};
	const notice = new Promise((resolve) => {
		context.console = { error() {} };
		context.document = {
			createTextNode: (text) => text, createElement: () => '',
			getElementById(id) {
				const element = { style: {}, text: '', appendChild(text) { this.text += text; if (text.includes('game.wasm')) resolve(); } };
				elements[id] = element;
				return element;
			},
		};
	});
	vm.runInContext(shell, context);
	await notice;
	assert.match(elements['status-notice'].text, /game\.wasm/);
	assert.equal(elements['status-notice'].style.display, 'block');
	assert.equal(elements['status-progress'].style.display, 'none');
});
