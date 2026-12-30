// Exercise the shipped loader and WebAssembly instantiation. Only the network,
// animation clock, canvas, and Emscripten module factory are substituted.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';

const source = ['features', 'preloader', 'config', 'engine'].map((name) =>
	readFileSync(new URL(`../../platform/web/js/engine/${name}.js`, import.meta.url), 'utf8')).join('\n');
const wasm = Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0);
const pack = Uint8Array.of(8, 9, 10);

function partialDownload() {
	let sent = false;
	return new Response(new ReadableStream({
		pull(controller) {
			if (sent) {
				controller.error(new Error('connection interrupted'));
			} else {
				controller.enqueue(Uint8Array.of(0));
				sent = true;
			}
		},
	}));
}

function fixture(interrupt, streaming = true) {
	const fetches = [];
	const copies = [];
	const starts = [];
	const frames = [];
	class HTMLCanvasElement {}
	const context = {
		window: {}, navigator: { language: 'en' }, HTMLCanvasElement, console, ReadableStream, Response,
		requestAnimationFrame: (callback) => frames.push(callback),
		// Keep the four real retry attempts but skip their 1-second backoff.
		setTimeout: (callback) => setTimeout(callback, 0),
		WebAssembly: streaming ? WebAssembly : { instantiate: WebAssembly.instantiate },
		async fetch(path) {
			fetches.push(path);
			if (interrupt(path, fetches.filter((p) => p === path).length)) return partialDownload();
			return new Response(path.endsWith('.wasm') ? wasm : pack);
		},
		Godot(config) {
			return new Promise((resolve) => {
				config.instantiateWasm({}, () => resolve({
					initFS: () => Promise.resolve(),
					initConfig() {},
					copyToFS(path, buffer) { copies.push([path, Array.from(new Uint8Array(buffer))]); },
					callMain(args) { starts.push(Array.from(args)); },
				}));
			});
		},
	};
	vm.runInNewContext(source, context);
	const createEngine = (config = {}) => new context.window.Engine({
		executable: 'game', renderingDriver: 'opengl3', canvas: new HTMLCanvasElement(), args: ['--verbose'], ...config,
	});
	return { engine: createEngine(), createEngine, fetches, copies, starts, frames };
}

test('a partially read PCK retries from byte zero and starts exactly once', { timeout: 3000 }, async () => {
	const { engine, fetches, copies, starts } = fixture((path, attempt) => path === 'game.pck' && attempt === 1);
	await engine.startGame();
	assert.equal(fetches.filter((path) => path === 'game.pck').length, 2);
	assert.deepEqual(copies, [['game.pck', Array.from(pack)]]);
	assert.deepEqual(starts, [['--main-pack', 'game.pck', '--verbose']]);
});

test('four failed PCK bodies reject startup, stop progress, and permit a fresh launch', { timeout: 3000 }, async () => {
	const { engine, fetches, copies, starts, frames } = fixture((path) => path === 'game.pck');
	await assert.rejects(engine.startGame(), /connection interrupted/);
	assert.equal(fetches.filter((path) => path === 'game.pck').length, 4);
	assert.deepEqual(starts, []);
	assert.deepEqual(copies, []);
	for (const draw of frames.splice(0)) draw();
	assert.equal(frames.length, 0);
	await engine.startGame({ mainPack: 'new.pck' });
	assert.deepEqual(copies, [['new.pck', Array.from(pack)]]);
	assert.deepEqual(starts, [['--main-pack', 'new.pck', '--verbose']]);
});

for (const streaming of [true, false]) {
	test(`WASM body failure rejects and can be retried (${streaming ? 'streaming' : 'buffered'})`, { timeout: 3000 }, async () => {
		const { engine, fetches, copies, starts } = fixture((path, attempt) => path === 'game.wasm' && attempt === 1, streaming);
		await engine.preloadFile('extra.dat');
		await assert.rejects(engine.startGame(), /connection interrupted/);
		assert.deepEqual(starts, []);
		await engine.startGame({ mainPack: 'new.pck' });
		assert.equal(fetches.filter((path) => path === 'game.wasm').length, 2);
		assert.deepEqual(copies, [['extra.dat', Array.from(pack)], ['new.pck', Array.from(pack)]]);
		assert.deepEqual(starts, [['--main-pack', 'new.pck', '--verbose']]);
	});
}

test('a new Engine starts only its own pack after another one failed to stream', { timeout: 3000 }, async () => {
	const { engine, createEngine, fetches, copies, starts } = fixture((path) => path === 'game.pck');
	await assert.rejects(engine.startGame(), /connection interrupted/);
	assert.deepEqual(starts, []);
	await createEngine().startGame({ mainPack: 'new.pck' });
	assert.equal(fetches.filter((path) => path === 'game.pck').length, 4);
	assert.equal(fetches.filter((path) => path === 'new.pck').length, 1);
	assert.deepEqual(copies, [['new.pck', Array.from(pack)]]);
	assert.deepEqual(starts, [['--main-pack', 'new.pck', '--verbose']]);
});

test('init without a base path rejects and can be called again with one', { timeout: 3000 }, async () => {
	const { engine, fetches, starts } = fixture(() => false);
	await assert.rejects(engine.init(), /A base path must be provided/);
	assert.deepEqual(fetches, []);
	await engine.init('game');
	assert.deepEqual(fetches, ['game.wasm']);
	await engine.start();
	assert.deepEqual(starts, [['--verbose']]);
});

test('Engine instances share one WASM download', { timeout: 3000 }, async () => {
	const { createEngine, fetches, starts } = fixture(() => false);
	const engines = [1, 2, 3].map(() => createEngine({ unloadAfterInit: false }));
	await Promise.all([engines[0].init('game'), engines[1].init('game')]);
	await engines[2].init('game');
	assert.deepEqual(fetches, ['game.wasm']);
	for (const engine of engines) await engine.start();
	assert.deepEqual(starts, [['--verbose'], ['--verbose'], ['--verbose']]);
});
