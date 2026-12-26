'use strict';

const query = new URLSearchParams(location.search);
const sample = CATALOG.samples.find((s) => s.id === query.get('sample'));
const threads = query.get('build') === 'threads' && Boolean(CATALOG.builds.threads);
const build = CATALOG.builds[threads ? 'threads' : 'single'];
const pack = `samples/${sample.id}/game.pck`;
const message = document.getElementById('message');
const progress = document.getElementById('progress');

function fail(error) {
	console.error(error);
	document.getElementById('status').hidden = false;
	progress.hidden = true;
	message.textContent = error.message || String(error);
}

// GitHub Pages does not compress packs, so its site stores the large files as
// gzip. Godot's loader asks for the plain ones.
if (CATALOG.gzip) {
	const types = { wasm: 'application/wasm', pck: 'application/octet-stream' };
	const plainFetch = globalThis.fetch;
	globalThis.fetch = async (url, options) => {
		const type = types[String(url).split('.').pop()];
		const response = await plainFetch(type ? `${url}.gz` : url, options);
		if (!type || !response.ok) {
			return response;
		}
		return new Response(response.body.pipeThrough(new DecompressionStream('gzip')), { headers: { 'Content-Type': type } });
	};
}

// The engine runs for some seconds before its first picture, because it waits
// for the shaders. Keep the loading screen until then.
function hideStatusAtFirstPicture() {
	const context = GPUCanvasContext.prototype;
	const acquire = context.getCurrentTexture;
	context.getCurrentTexture = function () {
		if (this.canvas.id === 'canvas') {
			context.getCurrentTexture = acquire;
			requestAnimationFrame(() => {
				document.getElementById('status').hidden = true;
			});
		}
		return acquire.call(this);
	};
}

document.getElementById('splash').src = `samples/${sample.id}/thumb.jpg`;

const script = document.createElement('script');
script.src = `${build.executable}.js`;
script.onerror = () => fail(new Error('The engine could not be loaded.'));
script.onload = () => {
	const missing = Engine.getMissingFeatures({ threads, webgpu: true });
	if (missing.length) {
		fail(new Error(`This browser cannot run the sample. Missing: ${missing.join(', ')}`));
		return;
	}
	hideStatusAtFirstPicture();
	const engine = new Engine({
		args: sample.args,
		canvasResizePolicy: 2,
		executable: build.executable,
		fileSizes: { [`${build.executable}.wasm`]: build.bytes, [pack]: sample.bytes },
		focusCanvas: true,
		mainPack: pack,
		renderingDriver: 'webgpu',
	});
	engine.startGame({
		onProgress: (current, total) => {
			progress.value = total ? current / total : 0;
			message.textContent = current < total ? `Loading ${Math.round(current / 1e6)} of ${Math.round(total / 1e6)} MB` : 'Preparing shaders';
		},
	}).catch(fail);
};
document.head.append(script);
