// Run with Node.js 22+: node --test webgpu_tests/web_loader/pwa_isolation.mjs
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import { setImmediate } from 'node:timers/promises';
import vm from 'node:vm';

const features = readFileSync(new URL('../../platform/web/js/engine/features.js', import.meta.url), 'utf8');
const shell = readFileSync(new URL('../../misc/dist/html/full-size.html', import.meta.url), 'utf8')
	.split('<script>')[1].split('</script>')[0]
	.replace('$GODOT_THREADS_ENABLED', 'true')
	.replace('$GODOT_CONFIG', JSON.stringify({
		renderingDriver: 'webgpu', serviceWorker: 'worker.js', ensureCrossOriginIsolationHeaders: true,
	}));

for (const late of ['existing registration', 'registration error']) {
	test(`isolation timeout followed by ${late} renders one notice`, async () => {
		const pending = Promise.withResolvers();
		// Record every append, not just the final DOM text (a redraw looks identical).
		const lines = [];
		const notice = { style: {}, appendChild: (line) => lines.push(line) };
		let timeout;
		class Engine {
			installServiceWorker() { return pending.promise; }
		}
		vm.runInNewContext(`${features}\nObject.assign(Engine, Features);\n${shell}`, {
			Engine, console: { error() {} },
			window: { fetch, Response, isSecureContext: true, location: { pathname: '/game/' } },
			navigator: { gpu: {}, serviceWorker: {
				getRegistration: () => late === 'existing registration' ? pending.promise : Promise.resolve(null),
			} },
			sessionStorage: { getItem: () => null },
			document: {
				getElementById: (id) => id === 'status-notice' ? notice : { style: {} },
				createTextNode: (line) => line, createElement: () => '\n',
			},
			setTimeout(fn) { timeout = fn; }, clearTimeout() {},
		});
		await setImmediate();
		assert.equal(lines.length, 0);
		timeout();
		assert.equal(notice.style.display, 'block');
		assert.match(lines.join(''), /Cross-Origin Isolation/);
		const firstRender = lines.slice();
		if (late === 'existing registration') pending.resolve({});
		else pending.reject(new Error('registration failed'));
		await setImmediate();
		assert.deepEqual(lines, firstRender);
	});
}
