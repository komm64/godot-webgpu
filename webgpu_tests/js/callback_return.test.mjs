import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const defaultLibPath = path.resolve(__dirname, '../../platform/web/js/libs/library_godot_webgpu.js');
const libArg = process.argv[2] || defaultLibPath;
const source = libArg === '-' ? fs.readFileSync(0, 'utf8') : fs.readFileSync(libArg, 'utf8');

function loadLibrary(src) {
	const LibraryManager = { library: {} };
	const loaderContext = vm.createContext({
		LibraryManager,
		autoAddDeps: () => {},
		mergeInto: (target, obj) => Object.assign(target, obj),
		addToLibrary: (obj) => Object.assign(LibraryManager.library, obj),
	});
	vm.runInContext(src, loaderContext, { filename: 'library_godot_webgpu.js' });

	const lib = LibraryManager.library;
	const funcs = new Map();
	const GodotRuntime = {
		get_func: (ptr) => funcs.get(ptr),
	};
	const Asyncify = {};
	const GodotWebGPU = {};
	const runtimeContext = vm.createContext({
		Asyncify,
		GodotRuntime,
		GodotWebGPU,
		Promise,
		queueMicrotask,
		console,
	});

	for (const [key, val] of Object.entries(lib.$GodotWebGPU)) {
		GodotWebGPU[key] = typeof val === 'function'
			? vm.runInContext(`(${val.toString()})`, runtimeContext)
			: val;
	}

	const callbackReturn = typeof lib.godot_js_webgpu_callback_return === 'function'
		? vm.runInContext(`(${lib.godot_js_webgpu_callback_return.toString()})`, runtimeContext)
		: undefined;

	GodotWebGPU.jspi = false;
	GodotWebGPU.active = false;
	GodotWebGPU.wrapCallbacks();

	const register = (fn) => {
		const id = funcs.size + 1;
		funcs.set(id, fn);
		return GodotRuntime.get_func(id);
	};

	return { GodotWebGPU, GodotRuntime, callbackReturn, register };
}

let failed = 0;

async function check(name, fn) {
	try {
		await fn();
		console.log(`PASS: ${name}`);
	} catch (err) {
		failed++;
		console.log(`FAIL: ${name} (${err.message})`);
	}
}

function assert(cond, msg) {
	if (!cond) {
		throw new Error(msg);
	}
}

await check('callback setting 0 returns 0 (falsy) and setting 1 returns 1', () => {
	const { callbackReturn, register } = loadLibrary(source);
	assert(typeof callbackReturn === 'function', 'godot_js_webgpu_callback_return is missing');
	const cb0 = register(() => {
		callbackReturn(0);
		return 0;
	});
	const cb1 = register(() => {
		callbackReturn(1);
		return 1;
	});
	const r0 = cb0();
	const r1 = cb1();
	assert(r0 === 0 && !r0, `expected 0, got ${r0}`);
	assert(r1 === 1, `expected 1, got ${r1}`);
});

await check('callback setting nothing returns a Promise', () => {
	const { register } = loadLibrary(source);
	const cb = register(() => 42);
	const res = cb();
	assert(res instanceof Promise, `expected Promise, got ${typeof res}`);
});

await check('after callback setting 1, callback setting nothing does not return 1', () => {
	const { callbackReturn, register } = loadLibrary(source);
	assert(typeof callbackReturn === 'function', 'godot_js_webgpu_callback_return is missing');
	const cb1 = register(() => {
		callbackReturn(1);
		return 1;
	});
	const cbNone = register(() => 0);
	const r1 = cb1();
	assert(r1 === 1, `expected first call to return 1, got ${r1}`);
	const r2 = cbNone();
	assert(r2 !== 1 && r2 instanceof Promise, `expected Promise (not 1), got ${r2}`);
});

await check('while active is true raw return value comes back unchanged', () => {
	const { GodotWebGPU, register } = loadLibrary(source);
	const cb = register((v) => v);
	GodotWebGPU.active = true;
	const r0 = cb(0);
	const r1 = cb(1);
	const rStr = cb('raw');
	assert(r0 === 0, `expected 0, got ${r0}`);
	assert(r1 === 1, `expected 1, got ${r1}`);
	assert(rStr === 'raw', `expected 'raw', got ${rStr}`);
});

await check('exception in callback still reaches rethrow', async () => {
	const { GodotWebGPU, register } = loadLibrary(source);
	const caught = [];
	GodotWebGPU.rethrow = (err) => caught.push(err);
	const boom = new Error('boom');
	const cb = register(() => {
		throw boom;
	});
	cb();
	await new Promise((resolve) => setTimeout(resolve, 0));
	assert(caught.length === 1 && caught[0] === boom, `expected rethrow with boom, got ${caught.length} errors`);
});

await check('nested callback setting 1 does not leak to enclosing callback', () => {
	const { callbackReturn, register } = loadLibrary(source);
	assert(typeof callbackReturn === 'function', 'godot_js_webgpu_callback_return is missing');
	const inner = register(() => {
		callbackReturn(1);
		return 1;
	});
	const outer = register(() => {
		const innerResult = inner();
		assert(innerResult === 1, `expected nested call to return 1, got ${innerResult}`);
	});
	const res = outer();
	assert(res instanceof Promise, `expected outer to return Promise, got ${res}`);
});

if (failed > 0) {
	process.exit(1);
}
