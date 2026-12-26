import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';

const libs = new URL('../../platform/web/js/libs/', import.meta.url);
const binding = fs.readFileSync(new URL('library_godot_audio.js', libs), 'utf8');
const processor = fs.readFileSync(new URL('audio.worklet.js', libs), 'utf8');

function setup() {
	const lib = {};
	vm.runInNewContext(binding, {
		LibraryManager: { library: lib },
		autoAddDeps() {},
		mergeInto: Object.assign,
	});

	// Like Emscripten, emit the library callbacks into a separate runtime scope.
	const errors = [];
	const runtime = vm.createContext({
		GodotAudio: {},
		GodotAudioWorklet: {},
		GodotRuntime: {
			error: (...args) => errors.push(args),
			heapSlice: (heap, ptr, size) => heap.slice(ptr, ptr + size),
			heapSub: (heap, ptr, size) => heap.subarray(ptr, ptr + size),
		},
		HEAPF32: new Float32Array(32),
		navigator: { mediaDevices: {} },
	});
	const emit = (fn) => vm.runInContext(`(${fn})`, runtime);
	for (const name of ['GodotAudio', 'GodotAudioWorklet']) {
		for (const [key, value] of Object.entries(lib['$' + name])) {
			runtime[name][key] = typeof value === 'function' ? emit(value) : value;
		}
	}
	return {
		runtime, errors,
		start: emit(lib.godot_audio_input_start),
		stop: emit(lib.godot_audio_input_stop),
	};
}

const flush = () => new Promise((resolve) => setImmediate(resolve));

function media() {
	const { runtime, start, stop, errors } = setup();
	const pending = [];
	const connections = [];
	const node = {};
	let ready;
	const driver = {
		promise: new Promise((resolve) => { ready = resolve; }),
		get_node: () => null,
	};
	runtime.GodotAudio.driver = driver;
	runtime.navigator.mediaDevices.getUserMedia = () => new Promise((resolve) => pending.push(resolve));
	runtime.GodotAudio.ctx = {
		createMediaStreamSource: (stream) => ({
			mediaStream: stream,
			connect(dest) { assert.equal(dest, node); connections.push(stream); },
			disconnect() {},
		}),
	};
	function grant(index) {
		const stream = {
			stopped: false,
			getTracks: () => [{ stop: () => { stream.stopped = true; } }],
		};
		pending[index](stream);
		return stream;
	}
	return { start, stop, errors, connections, grant, pending, ready() { driver.get_node = () => node; ready(); } };
}

test('capture connects once when worklet initialization finishes', async () => {
	const m = media();
	m.start();
	const stream = m.grant(0);
	await flush();
	m.start();
	m.ready();
	await flush();
	assert.deepEqual(m.connections, [stream]);
	assert.equal(m.errors.length, 0);
});

test('stop and restart while waiting for the worklet connects only the replacement', async () => {
	const m = media();
	m.start();
	const first = m.grant(0);
	await flush();
	m.stop();
	m.start();
	const second = m.grant(1);
	await flush();
	m.ready();
	await flush();
	assert.equal(first.stopped, true);
	assert.deepEqual(m.connections, [second]);
	assert.equal(m.errors.length, 0);
});

test('repeated starts share a pending permission request; a late grant cannot restart stopped input', async () => {
	const m = media();
	m.ready();
	m.start();
	m.start();
	assert.equal(m.pending.length, 1);
	m.stop();
	m.start();
	const current = m.grant(1);
	await flush();
	const stale = m.grant(0);
	await flush();
	assert.equal(stale.stopped, true);
	assert.deepEqual(m.connections, [current]);
});

test('nonthreaded capture backpressures an idle main thread, drops stale input, and resumes fresh samples', async () => {
	const { runtime, errors } = setup();
	const queued = [];
	let Processor;
	const workletScope = vm.createContext({
		currentTime: 1,
		AudioWorkletProcessor: class {
			constructor() { this.port = { postMessage: (message) => queued.push(structuredClone(message)) }; }
		},
		registerProcessor(name, klass) { Processor = klass; },
	});
	vm.runInContext(processor, workletScope);
	const worklet = new Processor();
	const audio = runtime.GodotAudio;
	const driver = runtime.GodotAudioWorklet;
	audio.ctx = { currentTime: 1, destination: {} };
	driver.promise = Promise.resolve();
	const node = { connect() {}, port: { postMessage: (data) => worklet.port.onmessage({ data }) } };
	driver.worklet = node;
	const received = [];
	driver.start_no_threads(0, 8, () => {}, 16, 6, (start, count) => received.push([start, count]));
	await flush();

	const capture = (value) => worklet.process([[new Float32Array([value, value + 1, value + 2, value + 3])]], [], {});
	for (let i = 0; i < 40; i++) {
		capture(i);
	}
	assert.equal(queued.length, 32);
	// Thaw the main thread after a second: ACK stale messages but never deliver them.
	audio.ctx.currentTime = workletScope.currentTime = 2;
	while (queued.length) {
		node.port.onmessage({ data: queued.shift() });
	}
	assert.deepEqual(received, []);
	for (const value of [10, 20]) {
		capture(value);
		assert.equal(queued.length, 1);
		node.port.onmessage({ data: queued.shift() });
	}
	assert.deepEqual(received, [[0, 4], [4, 4]]);
	assert.deepEqual(Array.from(runtime.HEAPF32.slice(16, 22)), [22, 23, 12, 13, 20, 21]);
	assert.equal(errors.length, 0);
});
