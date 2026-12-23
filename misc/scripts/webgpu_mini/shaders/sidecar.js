
// SPDX-License-Identifier: MIT
// Loaded before engine startup, separately from the ordinary Mobile renderer.

// The page needs one compiler for this path and the Mobile path, and they
// need nothing from the engine. Start compiling them now, while the engine
// still downloads, rather than one after the other once it has started.
// A Worker that loads this file makes its own (see spatial.js).
if (typeof importScripts !== 'function') {
	let cross = null, lowerer;
	globalThis['miniCross'] = () => (cross ??= createMiniCross());
	globalThis['miniParticleLowerer'] = () => (lowerer ??=
		typeof globalThis.createMiniParticleLowerer === 'function' ? globalThis.createMiniParticleLowerer() : null);
	// The engine reports a failure when it awaits these.
	globalThis['miniCross']().catch(() => {});
	globalThis['miniParticleLowerer']()?.catch(() => {});
}
globalThis['createMiniTranslator'] = async function (device, image, upload, submit = commands => device.queue.submit(commands)) {
	const cross = await (globalThis['miniCross']?.() ?? createMiniCross());
	const programs = new Map();
	let next = 1;

	function moduleFromSPIRV(bytes) {
		if (bytes.byteLength < 20 || bytes.byteLength % 4 !== 0 ||
				new DataView(bytes.buffer, bytes.byteOffset).getUint32(0, true) !== 0x07230203) {
			throw new Error('Invalid SPIR-V stage');
		}
		const ptr = cross._malloc(bytes.byteLength);
		if (!ptr) throw new Error('Cannot allocate SPIR-V stage');
		try {
			cross.HEAPU8.set(bytes, ptr);
			const result = cross._translate(ptr, bytes.byteLength / 4);
			if (!result) throw new Error(cross.UTF8ToString(cross._translation_error()));
			return device.createShaderModule({code: cross.UTF8ToString(result)});
		} finally {
			cross._free(ptr);
		}
	}
	return {
		compile(vert, frag, binding) {
			try {
				const vertex = moduleFromSPIRV(vert);
				const fragment = moduleFromSPIRV(frag);
				const id = next++;
				programs.set(id, {vertex, fragment, binding, pipelines: new Map()});
				return id;
			} catch (error) {
				console.error('Mini RD shader translation failed:', error);
				return 0;
			}
		},
		free(id) {
			programs.delete(id);
		},
		draw(id, dst, w, h, clear, uniPtr, uniSize, dataPtr, dataSize, stride, count, first) {
			const shader = programs.get(id);
			const target = image(dst, w, h, 1);
			const key = target.format + ':' + stride;
			if (!shader.pipelines.has(key)) {
				const buffers = [{arrayStride: stride, attributes: [{shaderLocation: 0, offset: 0, format: 'float32x3'}]}];
				shader.pipelines.set(key, device.createRenderPipeline({
					layout: 'auto', vertex: {module: shader.vertex, buffers},
					fragment: {module: shader.fragment, targets: [{format: target.format}]},
				}));
			}
			const pipeline = shader.pipelines.get(key);
			const uniform = upload(uniPtr, uniSize, GPUBufferUsage.UNIFORM);
			const vertices = upload(dataPtr, dataSize, GPUBufferUsage.VERTEX);
			try {
				const encoder = device.createCommandEncoder();
				const pass = encoder.beginRenderPass({colorAttachments: [{
					view: target.createView({mipLevelCount: 1}), storeOp: 'store',
					loadOp: clear ? 'clear' : 'load', clearValue: clear ?? undefined,
				}]});
				pass.setPipeline(pipeline);
				pass.setBindGroup(0, device.createBindGroup({
					layout: pipeline.getBindGroupLayout(0),
					entries: [{binding: shader.binding, resource: {buffer: uniform}}],
				}));
				pass.setVertexBuffer(0, vertices);
				pass.draw(count, 1, first);
				pass.end();
				submit([encoder.finish()]);
			} finally {
				vertices.destroy();
				uniform.destroy();
			}
		},
	};
};
