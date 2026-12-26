// Exercise the exported page's actual startup code and feature checks, without a build.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import { setImmediate } from 'node:timers/promises';
import vm from 'node:vm';

const src = (path) => readFileSync(new URL(path, import.meta.url), 'utf8');
const features = src('../../platform/web/js/engine/features.js');
const shell = src('../../misc/dist/html/full-size.html').split('<script>')[1].split('</script>')[0];

function launch({ gpu = true, isolated = false, threads = true, headers = true, secure = true,
	sharedBuffer = isolated, registration = null, install = Promise.resolve(), ready = Promise.resolve(), storage = new Map() } = {}) {
	const calls = { lookups: 0, installs: 0, reloads: 0, starts: 0 };
	const lines = [];
	const notice = { style: {}, appendChild: (line) => lines.push(line) };
	let timeout;
	const config = { renderingDriver: 'webgpu', serviceWorker: 'worker.js', ensureCrossOriginIsolationHeaders: headers };
	class Engine {
		installServiceWorker() { calls.installs++; return install; }
		startGame() { calls.starts++; return Promise.resolve(); }
	}
	const script = shell.replace('$GODOT_CONFIG', JSON.stringify(config)).replace('$GODOT_THREADS_ENABLED', String(threads));
	vm.runInNewContext(`${features}\nObject.assign(Engine, Features);\n${script}`, {
		Engine, console: { error() {} },
		window: {
			fetch, Response, isSecureContext: secure, crossOriginIsolated: isolated,
			...(sharedBuffer ? { SharedArrayBuffer } : {}),
			location: { pathname: '/game/', reload() { calls.reloads++; } },
		},
		navigator: {
			gpu: gpu ? {} : undefined,
			serviceWorker: { getRegistration() { calls.lookups++; return Promise.resolve(registration); }, ready },
		},
		sessionStorage: { getItem: (key) => storage.get(key), setItem: (key, value) => storage.set(key, value) },
		document: {
			getElementById: (id) => id === 'status-notice' ? notice : { style: {}, remove() {} },
			createTextNode: (line) => line, createElement: () => '\n',
		},
		setTimeout(fn) { timeout = fn; return 1; }, clearTimeout() { timeout = undefined; },
	});
	return { calls, notice, lines, timeout: () => timeout() };
}

for (const [name, opts, missing] of [
	['non-threaded WebGPU unavailable', { gpu: false, threads: false }, /WebGPU/],
	['missing WebGPU and isolation', { gpu: false }, /WebGPU[\s\S]+Cross-Origin Isolation/],
	['insecure context and missing isolation', { secure: false }, /Secure Context/],
	['non-threaded WebGPU in an insecure context', { gpu: false, threads: false, secure: false }, /WebGPU[\s\S]+Secure Context/],
	['isolation headers disabled in the export', { headers: false }, /Cross-Origin Isolation/],
	['SharedArrayBuffer missing despite isolation', { isolated: true, sharedBuffer: false }, /SharedArrayBuffer/],
]) {
	test(name + ': show the features without attempting worker recovery', async () => {
		const page = launch(opts);
		await setImmediate();
		assert.equal(page.notice.style.display, 'block');
		assert.match(page.lines.join(''), missing);
		assert.deepEqual(page.calls, { lookups: 0, installs: 0, reloads: 0, starts: 0 });
	});
}

test('an existing worker with missing isolation shows the actionable notice', async () => {
	const page = launch({ registration: {} });
	await setImmediate();
	assert.match(page.lines.join(''), /Cross-Origin Isolation/);
	assert.deepEqual(page.calls, { lookups: 1, installs: 0, reloads: 0, starts: 0 });
});

test('isolation-only recovery waits for activation and reloads once per tab and path', async () => {
	const storage = new Map();
	const ready = Promise.withResolvers();
	const page = launch({ storage, ready: ready.promise });
	await setImmediate();
	assert.equal(page.calls.installs, 1);
	assert.equal(page.calls.reloads, 0);
	ready.resolve();
	await setImmediate();
	assert.equal(page.calls.reloads, 1);
	const retry = launch({ storage });
	await setImmediate();
	assert.equal(retry.notice.style.display, 'block');
	assert.deepEqual(retry.calls, { lookups: 0, installs: 0, reloads: 0, starts: 0 });
});

for (const phase of ['lookup', 'activation']) {
	test('timed-out ' + phase + ' cannot trigger a late reload', async () => {
		const pending = Promise.withResolvers();
		const page = launch(phase === 'lookup' ? { registration: pending.promise } : { ready: pending.promise });
		await setImmediate();
		page.timeout();
		assert.match(page.lines.join(''), /Cross-Origin Isolation/);
		const before = page.lines.slice();
		pending.resolve(null);
		await setImmediate();
		assert.deepEqual(page.lines, before);
		assert.equal(page.calls.installs, phase === 'lookup' ? 0 : 1);
		assert.equal(page.calls.reloads, 0);
	});
}

test('already isolated: start the game without a recovery reload', async () => {
	const page = launch({ isolated: true });
	await setImmediate();
	assert.deepEqual(page.calls, { lookups: 0, installs: 0, reloads: 0, starts: 1 });
});
