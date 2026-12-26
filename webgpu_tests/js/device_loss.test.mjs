import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';

const source = readFileSync(new URL('../../platform/web/js/engine/config.js', import.meta.url), 'utf8');
class HTMLCanvasElement {}

function launch(driver = 'webgpu') {
	const events = [];
	let resolveLoss;
	const lost = new Promise((resolve) => { resolveLoss = resolve; });
	const device = { lost, destroy() { resolveLoss({ reason: 'destroyed', message: '' }); } };
	const context = vm.createContext({ HTMLCanvasElement, navigator: { language: 'en' } });
	const Config = vm.runInContext(source + '\nInternalConfig;', context);
	const config = new Config({
		renderingDriver: driver,
		canvas: new HTMLCanvasElement(),
		preinitializedWebGPUDevice: device,
		onWebGPUDeviceLost: (info) => events.push(info.reason),
	});
	const runtime = config.getGodotConfig(() => {});
	return { device, events, runtime };
}

test('device loss during a running WebGPU game reaches the host once', async () => {
	const { device, events } = launch();
	device.destroy();
	device.destroy();
	await device.lost;
	assert.deepEqual(events, ['destroyed']);
});

test('teardown does not tell the player to reload a game that has already exited', async () => {
	const { device, events, runtime } = launch();
	runtime.onExit(0);
	device.destroy();
	await device.lost;
	assert.deepEqual(events, []);
});

test('a non-WebGPU export does not subscribe to a supplied GPU device', async () => {
	const { device, events } = launch('opengl3');
	device.destroy();
	await device.lost;
	assert.deepEqual(events, []);
});

