// WebGPU operations for the single-queue, single-threaded RD experiment.
Module['initWebGPUMini'] = async function () {
	const adapter = await navigator.gpu?.requestAdapter();
	if (!adapter) {
		throw new Error('WebGPU adapter unavailable');
	}
	const device = await adapter.requestDevice();
	const { queue } = device;
	const images = new Map();
	const maps = new Map();
	const reported = new Set();
	const pipelines = new Map();
	let context;
	device.addEventListener('uncapturederror', (e) => console.error(e.error.message));

	function image(id, w, h, mips, format = 'rgba8unorm', layers = 1, volume = false) {
		if (!images.has(id)) {
			images.set(id, device.createTexture({
				size: [w, h, layers], format, mipLevelCount: mips, dimension: volume ? '3d' : '2d',
				usage: GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST | GPUTextureUsage.TEXTURE_BINDING | (volume ? 0 : GPUTextureUsage.RENDER_ATTACHMENT),
			}));
		}
		return images.get(id);
	}
	function upload(ptr, size, usage) {
		const buffer = device.createBuffer({size: Math.ceil(size / 4) * 4, usage, mappedAtCreation: true});
		new Uint8Array(buffer.getMappedRange()).set(HEAPU8.subarray(ptr, ptr + size));
		buffer.unmap();
		return buffer;
	}
	const meshShader = `
	struct Scene {
		projection: mat4x4f, view: mat3x4f, object: mat3x4f, albedo: vec4f,
	};
	@group(0) @binding(0) var<uniform> scene: Scene;
	@vertex fn vert(@location(0) position: vec3f) -> @builtin(position) vec4f {
		let world = vec4f(position, 1.0) * scene.object;
		let view = vec4f(world, 1.0) * scene.view;
		let clip = scene.projection * vec4f(view, 1.0);
		return vec4f(clip.x, -clip.y, clip.z, clip.w);
	}
	@fragment fn frag() -> @location(0) vec4f {
		return scene.albedo;
	}`;
	const copyShader = `
	@group(0) @binding(0) var src: texture_2d<f32>;
	@vertex fn vert(@builtin(vertex_index) index: u32) -> @builtin(position) vec4f {
		return vec4f(array<vec2f, 3>(vec2f(-1,-1), vec2f(-1,3), vec2f(3,-1))[index], 0.0, 1.0);
	}
	@fragment fn frag(@builtin(position) position: vec4f) -> @location(0) vec4f {
		return textureLoad(src, vec2i(position.xy), 0);
	}`;
	function pipeline(format, stride) {
		const key = format + ':' + stride;
		if (!pipelines.has(key)) {
			const module = device.createShaderModule({code: stride ? meshShader : copyShader});
			const buffers = stride ? [{arrayStride: stride, attributes: [{shaderLocation: 0, offset: 0, format: 'float32x3'}]}] : [];
			pipelines.set(key, device.createRenderPipeline({
				layout: 'auto', vertex: {module, entryPoint: 'vert', buffers},
				fragment: {module, entryPoint: 'frag', targets: [{format}]},
			}));
		}
		return pipelines.get(key);
	}
	function render(target, color, stride, resource, draw) {
		const encoder = device.createCommandEncoder();
		const pass = encoder.beginRenderPass({colorAttachments: [{
			view: target.createView({mipLevelCount: 1}), loadOp: 'clear', storeOp: 'store', clearValue: color,
		}]});
		const p = pipeline(target.format, stride);
		pass.setPipeline(p);
		pass.setBindGroup(0, device.createBindGroup({layout: p.getBindGroupLayout(0), entries: [{binding: 0, resource}]}));
		draw(pass);
		pass.end();
		queue.submit([encoder.finish()]);
	}
	Module['wgMini'] = {
		pending: 0,
		configure(id) {
			context = document.querySelector(id)?.getContext('webgpu');
			if (!context) return 0;
			context.configure({device, format: navigator.gpu.getPreferredCanvasFormat(), alphaMode: 'opaque'});
			return 1;
		},
		unsupported(key) {
			if (!reported.has(key)) {
				console.warn('WebGPU mini: unsupported ' + key);
				reported.add(key);
			}
		},
		realize: image,
		clear(id, colorPtr, first, levels) {
			const texture = images.get(id);
			const clearValue = HEAPF32.subarray(colorPtr / 4, colorPtr / 4 + 4);
			const enc = device.createCommandEncoder();
			for (let mip = first; mip < first + levels; mip++) {
				const view = texture.createView({baseMipLevel: mip, mipLevelCount: 1});
				enc.beginRenderPass({colorAttachments: [{view, loadOp: 'clear', storeOp: 'store', clearValue}]}).end();
			}
			queue.submit([enc.finish()]);
		},
		transfer(id, mipLevel, origin, extent, ptr, pitch, bpp, download, bufferID) {
			const view = {texture: images.get(id), mipLevel, origin};
			const [w, h, d] = extent;
			const size = (h * d - 1) * pitch + w * bpp;
			const layout = {bytesPerRow: pitch, rowsPerImage: h};
			if (!download) {
				queue.writeTexture(view, HEAPU8.subarray(ptr, ptr + size), layout, extent);
				return;
			}
			const dst = device.createBuffer({size: Math.ceil(size / 4) * 4, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
			const enc = device.createCommandEncoder();
			enc.copyTextureToBuffer(view, {buffer: dst, ...layout}, extent);
			queue.submit([enc.finish()]);
			const token = {bufferID};
			maps.set(dst, token);
			this.pending++;
			dst.mapAsync(GPUMapMode.READ).then(() => {
				if (maps.get(dst) === token) {
					HEAPU8.set(new Uint8Array(dst.getMappedRange(), 0, size), ptr);
					dst.unmap();
				}
			}).catch((e) => console.error('WebGPU mini download failed', e)).finally(() => {
				maps.delete(dst);
				dst.destroy();
				this.pending--;
			});
		},
		unmap(bufferID) {
			for (const [dst, token] of maps) {
				if (token.bufferID === bufferID) maps.delete(dst);
			}
		},
		freeTexture(id) {
			images.get(id)?.destroy();
			images.delete(id);
		},
		mesh(dst, w, h, clearPtr, dataPtr, vbPtr, vbSize, stride, ibPtr, ibSize, wide, count, first, base) {
			const vb = upload(vbPtr, vbSize, GPUBufferUsage.VERTEX);
			const ib = ibPtr ? upload(ibPtr, ibSize, GPUBufferUsage.INDEX) : null;
			const ubo = upload(dataPtr, 176, GPUBufferUsage.UNIFORM);
			const color = HEAPF32.subarray(clearPtr / 4, clearPtr / 4 + 4);
			render(image(dst, w, h, 1), color, stride, {buffer: ubo}, (pass) => {
				pass.setVertexBuffer(0, vb);
				if (ib) {
					pass.setIndexBuffer(ib, wide ? 'uint32' : 'uint16');
					pass.drawIndexed(count, 1, first, base);
				} else {
					pass.draw(count, 1, first);
				}
			});
			vb.destroy();
			ib?.destroy();
			ubo.destroy();
		},
		blit(src, dst, w, h) {
			const texture = images.get(src);
			if (!texture) return this.unsupported('unavailable blit source');
			const target = dst ? image(dst, w, h, 1) : context.getCurrentTexture();
			render(target, [0, 0, 0, 1], 0, texture.createView(), (pass) => pass.draw(3));
		},
		dispose() {
			maps.clear();
			context?.unconfigure();
			device.destroy();
		},
	};
};
