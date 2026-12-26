#!/usr/bin/env node
// Runs project/ on a WebGPU web template in headless Chrome and exits with 1 on
// a failed check, a WebGPU or engine error, or a page that never finishes.
// Node 22+, no packages.
//
//   node check.mjs --template <godot.web.*.zip, unpacked> --out <dir>
//        [--method mobile|forward_plus] [--chrome <path>] [--seconds 300]
//        [--float32-filterable auto|native|disabled]

import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { parseArgs } from 'node:util';

const { values: args } = parseArgs({
	options: {
		template: { type: 'string' },
		out: { type: 'string' },
		method: { type: 'string', default: 'mobile' },
		'float32-filterable': { type: 'string', default: 'auto' },
		chrome: {
			type: 'string',
			default: {
				win32: 'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',
				darwin: '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
			}[process.platform] ?? 'google-chrome',
		},
		seconds: { type: 'string', default: '300' },
	},
});
if (!args.template || !args.out) {
	throw new Error('--template and --out are required');
}

// The normal CI matrix exercises the fallback on Mobile and keeps the native
// feature selection for Forward+. Override either when comparing the same renderer.
if (!['auto', 'native', 'disabled'].includes(args['float32-filterable'])) {
	throw new Error('--float32-filterable must be auto, native, or disabled');
}
const withoutFloat32Filterable = args['float32-filterable'] === 'disabled' ||
	(args['float32-filterable'] === 'auto' && args.method === 'mobile');

const project = path.join(import.meta.dirname, 'project');
const out = path.resolve(args.out);
fs.mkdirSync(out, { recursive: true });

// Release templates load a project only from a pack. This writes the simplest one,
// format 2 of core/io/file_access_pack.cpp, so that no editor is needed.
function makePack() {
	const u32 = (...values) => Buffer.from(Uint32Array.from(values).buffer);
	const u64 = (value) => Buffer.from(BigUint64Array.of(BigInt(value)).buffer);
	const files = fs.readdirSync(project).map((name) => ({ name, data: fs.readFileSync(path.join(project, name)) }));
	// An export always has this list. The project has no named classes.
	files.push({ name: '.godot/global_script_class_cache.cfg', data: Buffer.from('list=[]\n') });
	const directory = [u32(files.length)];
	let offset = 0;
	for (const { name, data } of files) {
		const file = Buffer.from(name);
		directory.push(u32(file.length), file, u64(offset), u64(data.length), createHash('md5').update(data).digest(), u32(0));
		offset += data.length;
	}
	const list = Buffer.concat(directory);
	// "GDPC", format, engine 4.0.0, flag for offsets relative to the pack, start of the data, reserved.
	const header = [u32(0x43504447, 2, 4, 0, 0, 2), u64(96 + list.length), Buffer.alloc(64)];
	return Buffer.concat([...header, list, ...files.map(({ data }) => data)]);
}
const pack = makePack();

const engineArgs = ['--rendering-method', args.method, '--rendering-driver', 'webgpu'];
const page = `<!DOCTYPE html><html><head><link rel="icon" href="data:,"></head><body style="margin:0">
<canvas id="canvas" width="256" height="256"></canvas><script src="godot.js"></script><script>
(async () => {
	if (${withoutFloat32Filterable}) {
		// Request a real device without this optional feature. Do not merely hide
		// it from the driver: the bind group validator must run without it too.
		const requestDevice = GPUAdapter.prototype.requestDevice;
		GPUAdapter.prototype.requestDevice = async function (descriptor = {}) {
			const requiredFeatures = Array.from(descriptor.requiredFeatures || []).filter(feature => feature !== 'float32-filterable');
			const device = await requestDevice.call(this, { ...descriptor, requiredFeatures });
			if (device.features.has('float32-filterable')) {
				throw new Error('float32-filterable was unexpectedly enabled');
			}
			console.log('CHECK DEVICE without float32-filterable');
			return device;
		};
	}
	const engine = new Engine({
		executable: 'godot',
		mainPack: 'project.pck',
		renderingDriver: 'webgpu',
		canvas: document.getElementById('canvas'),
		canvasResizePolicy: 0,
		experimentalVK: false,
		args: ${JSON.stringify(engineArgs)},
		onExit: (code) => console.log('ENGINE EXITED ' + code),
	});
	await engine.startGame();
})().catch((err) => console.error('START FAILED ' + (err && err.stack || err)));
</script></body></html>`;

const types = { '.js': 'text/javascript', '.wasm': 'application/wasm' };
const server = http.createServer((req, res) => {
	const name = decodeURIComponent(new URL(req.url, 'http://localhost').pathname).slice(1);
	// Needed by templates built with threads, harmless for the others.
	res.setHeader('Cross-Origin-Opener-Policy', 'same-origin');
	res.setHeader('Cross-Origin-Embedder-Policy', 'require-corp');
	if (name === '') {
		res.setHeader('Content-Type', 'text/html; charset=utf-8');
		res.end(page);
		return;
	}
	if (name === 'project.pck') {
		res.setHeader('Content-Type', 'application/octet-stream');
		res.end(pack);
		return;
	}
	const file = path.join(args.template, path.basename(name));
	if (!fs.existsSync(file)) {
		res.statusCode = 404;
		res.end();
		return;
	}
	res.setHeader('Content-Type', types[path.extname(file)] ?? 'application/octet-stream');
	fs.createReadStream(file).pipe(res);
});
await new Promise((resolve) => {
	server.listen(0, '127.0.0.1', resolve);
});

// Windows without a GPU, as in CI: Chrome accepts WARP (Direct3D 12 on the CPU) only
// when its block list is off. On Linux it falls back to SwiftShader, which has 16
// sampled textures per stage. The 3D shaders need more, so the check fails there.
const gpuFlags = {
	win32: ['--ignore-gpu-blocklist'],
	linux: ['--enable-features=Vulkan', '--use-angle=vulkan', '--use-vulkan=native'],
}[process.platform] ?? [];
// Chrome records call stacks for a random sample of the allocations and crashes
// when that happens on a JSPI stack, which this engine runs on.
const stackSampling = '--disable-features=HeapProfilerReporting,GwpAsanMalloc,GwpAsanPartitionAlloc';
const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'browser-check-'));
const chrome = spawn(args.chrome, [
	'--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
	'--enable-unsafe-webgpu', ...gpuFlags, stackSampling, '--no-first-run', '--disable-extensions', '--disable-sync',
	'--disable-background-timer-throttling', '--disable-renderer-backgrounding', 'about:blank',
], { stdio: ['ignore', 'ignore', 'pipe'] });

// The tests that project/main.gd reports. A script error in a release template only
// ends the function, without a message, so a missing report counts as a failure.
const TESTS = [
	'rendering device', 'texture readback in _ready', 'compute', 'float32 sampling and exact readback', 'picture',
	'texture readback after the first frames', '60 frames of new meshes and textures',
];

const log = [];
const problems = [];
const passed = [];
let device = 'No WebGPU device';
let float32FeatureDisabled = false;
let finish;
const finished = new Promise((resolve) => {
	finish = resolve;
});
const started = Date.now();

// An error in every frame would fill the log.
const seen = new Map();
function note(line) {
	const count = (seen.get(line) ?? 0) + 1;
	seen.set(line, count);
	if (count > 3) {
		return;
	}
	const text = `${((Date.now() - started) / 1000).toFixed(1).padStart(6)} ${line.slice(0, 1000)}`;
	log.push(text);
	console.log(text);
}

function problem(text) {
	const short = text.slice(0, 300);
	if (!problems.includes(short)) {
		problems.push(short);
	}
}

// Godot prints warnings, and the "at:" line below each message, as errors too.
let afterWarning = false;
function onConsole(level, text) {
	note(`[${level}] ${text}`);
	if (text.startsWith('WebGPU ') && text.includes('Using Device')) {
		device = text;
	}
	if (text === 'CHECK DEVICE without float32-filterable') {
		float32FeatureDisabled = true;
	} else if (text.startsWith('CHECK PASS')) {
		passed.push(text);
		if (text.includes('rendering device') && !text.endsWith(`| ${args.method}`)) {
			problem(`The engine did not start with ${args.method}: ${text}`);
		}
	} else if (text.startsWith('CHECK FAIL')) {
		problem(text);
	} else if (text.startsWith('CHECK DONE')) {
		finish('done');
	} else if (text.startsWith('START FAILED')) {
		problem(text);
		finish('start failed');
	} else if (text.startsWith('ENGINE EXITED')) {
		problem(`${text} before the check was done`);
		finish('exited');
	} else if (level === 'error' || level === 'assert') {
		if (/^\s+at: /.test(text)) {
			if (!afterWarning) {
				problem(text);
			}
			return;
		}
		afterWarning = /^(USER |SHADER )?WARNING:/.test(text);
		if (!afterWarning) {
			problem(text);
		}
	}
}

const browserUrl = await new Promise((resolve, reject) => {
	let stderr = '';
	chrome.stderr.on('data', (data) => {
		stderr += data;
		fs.appendFileSync(path.join(out, 'chrome.log'), data);
		const match = /DevTools listening on (ws:\/\/\S+)/.exec(stderr);
		if (match) {
			resolve(match[1]);
		}
	});
	chrome.on('error', reject);
	chrome.on('exit', (code) => reject(new Error(`Chrome exited with ${code}`)));
	setTimeout(() => reject(new Error('Chrome did not start within 30 s')), 30000).unref();
});

const socket = new WebSocket(browserUrl);
await new Promise((resolve, reject) => {
	socket.onopen = resolve;
	socket.onerror = () => reject(new Error('Could not connect to Chrome'));
});
let nextId = 1;
const pending = new Map();
function send(method, params = {}, sessionId = undefined, timeout = 30000) {
	const id = nextId++;
	return new Promise((resolve, reject) => {
		const timer = setTimeout(() => reject(new Error(`${method} timed out`)), timeout);
		pending.set(id, { resolve, reject, timer });
		socket.send(JSON.stringify({ id, method, params, sessionId }));
	});
}
function describe(arg) {
	return String(arg.value ?? arg.description ?? arg.type);
}
socket.onmessage = ({ data }) => {
	const message = JSON.parse(data);
	if (message.id) {
		const call = pending.get(message.id);
		pending.delete(message.id);
		clearTimeout(call.timer);
		if (message.error) {
			call.reject(new Error(message.error.message));
		} else {
			call.resolve(message.result);
		}
	} else if (message.method === 'Runtime.consoleAPICalled') {
		onConsole(message.params.type, message.params.args.map(describe).join(' '));
	} else if (message.method === 'Runtime.exceptionThrown') {
		const details = message.params.exceptionDetails;
		const text = `EXCEPTION ${details.exception?.description ?? details.text}`;
		note(text);
		problem(text);
	} else if (message.method === 'Log.entryAdded' && message.params.entry.level === 'error') {
		const text = `BROWSER ${message.params.entry.text} ${message.params.entry.url ?? ''}`;
		note(text);
		problem(text);
	} else if (message.method === 'Inspector.targetCrashed') {
		problem('The page crashed');
		finish('crashed');
	}
};

const { targetId } = await send('Target.createTarget', { url: 'about:blank' });
const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
for (const domain of ['Page', 'Runtime', 'Log', 'Inspector']) {
	await send(`${domain}.enable`, {}, sessionId);
}
await send('Page.navigate', { url: `http://127.0.0.1:${server.address().port}/` }, sessionId);

const timer = setTimeout(() => finish('timeout'), Number(args.seconds) * 1000);
const how = await finished;
clearTimeout(timer);
if (how === 'done') {
	// Errors of the last frames arrive after the engine's own output.
	await new Promise((resolve) => {
		setTimeout(resolve, 1000);
	});
	if (withoutFloat32Filterable && !float32FeatureDisabled) {
		problem('The test did not get a device without float32-filterable');
	}
	for (const test of TESTS) {
		if (![...passed, ...problems].some((line) => /^CHECK (PASS|FAIL) /.test(line) && line.slice(11).startsWith(`${test} |`))) {
			problem(`No result from the test "${test}"`);
		}
	}
} else if (how === 'timeout') {
	problem(`Not finished after ${args.seconds} s`);
}

try {
	const shot = await send('Page.captureScreenshot', { format: 'png' }, sessionId);
	fs.writeFileSync(path.join(out, 'page.png'), Buffer.from(shot.data, 'base64'));
} catch (err) {
	note(`No screenshot: ${err.message}`);
}

const summary = [
	`### ${args.method}: ${problems.length ? 'failed' : 'passed'}`,
	'',
	device,
	'',
	...passed.map((line) => `- ${line}`),
	...problems.slice(0, 50).map((line) => `- **${line.replaceAll('\n', ' ')}**`),
	'',
].join('\n');
fs.writeFileSync(path.join(out, 'summary.md'), summary);
fs.writeFileSync(path.join(out, 'console.log'), `${log.join('\n')}\n`);
console.log(`\n${summary}`);

chrome.removeAllListeners('exit');
chrome.kill();
await Promise.race([
	new Promise((resolve) => {
		chrome.on('exit', resolve);
	}),
	new Promise((resolve) => {
		setTimeout(resolve, 5000);
	}),
]);
try {
	fs.rmSync(profile, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
} catch (err) {
	console.log(`Chrome's profile was left behind: ${err.message}`);
}
process.exit(problems.length || !passed.length ? 1 : 0);
