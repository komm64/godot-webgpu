// WebGPU operations for the single-queue, single-threaded RD experiment.
//
// All passes and copies are recorded on one encoder until the next in-order
// submission boundary. Small per-draw bytes (push constants, streams WebGPU
// cannot bind in place) are snapshotted into upload pages as the draw is
// recorded. Pages are reused only across separate queue submissions, with an
// ordered write before each consuming submission.
function createMiniRasterBatch(device) {
	const pageSize = 2 * 1024 * 1024, batchBytes = 32 * 1024 * 1024;
	const maxPooledPages = 8;
	const usage = GPUBufferUsage.COPY_DST | GPUBufferUsage.UNIFORM | GPUBufferUsage.STORAGE | GPUBufferUsage.VERTEX | GPUBufferUsage.INDEX;
	const align = (n, a) => Math.ceil(n / a) * a;
	const reusable = [];
	let active = null;
	// Identifies the commands recorded since the last submission.
	let epoch = 1;

	function endPass() {
		if (!active?.pass) return;
		active.pass.end();
		active.pass = null;
	}

	function flush() {
		if (!active) return;
		const {encoder, pages} = active;
		try {
			endPass();
			active = null;
			epoch++;
			const commands = encoder.finish();
			for (const page of pages) {
				device.queue.writeBuffer(page.buffer, 0, page.data, 0, page.used);
			}
			device.queue.submit([commands]);
		} finally {
			active = null;
			for (const page of pages) {
				if (!page.pooled) page.buffer.destroy();
			}
		}
	}

	function acquire(padded) {
		const capacity = Math.min(device.limits.maxBufferSize, Math.max(pageSize, padded));
		const canPool = capacity === pageSize && active.pooledPages < maxPooledPages;
		const slot = canPool ? active.pooledPages++ : -1;
		let storage = canPool ? reusable[slot] : null;
		if (!storage) {
			storage = {buffer: device.createBuffer({size: capacity, usage}), data: new Uint8Array(capacity)};
			if (canPool) reusable[slot] = storage;
		}
		return {...storage, used: 0, pooled: canPool};
	}

	// Ends the open pass and returns the shared encoder for other commands.
	function encoder() {
		endPass();
		active ??= {encoder: device.createCommandEncoder(), pass: null, pages: [], bytes: 0, pooledPages: 0};
		return active.encoder;
	}

	return {
		flush,
		endPass,
		encoder,
		// Consecutive dispatches share a pass.
		compute() {
			if (!active?.pass || !active.compute) {
				const pass = encoder().beginComputePass();
				Object.assign(active, {pass, compute: true});
			}
			return active.pass;
		},
		get epoch() { return epoch; },
		// The result's "state" lives as long as the pass, so that a caller can skip
		// what the pass already has set.
		begin(target, depth, format, clear, ranges, descriptor) {
			let bytes = 0;
			for (const r of ranges) {
				const size = align(r.size, 4);
				if (size <= 0 || size > device.limits.maxBufferSize || r.ptr + r.size > HEAPU8.byteLength) {
					throw new Error('raster upload exceeds buffer or heap limits');
				}
				bytes += size + (r.alignment ?? 4) - 1;
			}
			if (active && active.bytes + bytes > batchBytes) flush();
			if (!active?.pass || active.compute || active.target !== target || active.depth !== depth || active.format !== format || clear) {
				const attachments = descriptor();
				const pass = encoder().beginRenderPass(attachments);
				Object.assign(active, {target, depth, format, pass, state: {}, compute: false});
			}
			active.bytes += bytes;
			return active;
		},
		upload({ptr, size, alignment = 4}) {
			const padded = align(size, 4);
			let page = active.pages.at(-1);
			let offset = page ? align(page.used, alignment) : 0;
			if (!page || offset + padded > page.data.byteLength) {
				page = acquire(padded);
				active.pages.push(page);
				offset = 0;
			}
			page.data.fill(0, page.used, offset);
			page.data.set(HEAPU8.subarray(ptr, ptr + size), offset);
			page.data.fill(0, offset + size, offset + padded);
			page.used = offset + padded;
			return {buffer: page.buffer, offset, size: padded};
		},
	};
}

// Reads a storage buffer back before returning. WebGPU only maps buffers
// asynchronously, but a 2D canvas can read a WebGPU canvas at once: draw the
// bytes as opaque RGB pixels, which the canvases pass through unchanged.
function createMiniReadNow(device, queue) {
	const maxWidth = 4096;
	const source = new OffscreenCanvas(1, 1), copy = new OffscreenCanvas(1, 1);
	const context = source.getContext('webgpu');
	const reader = copy.getContext('2d', {alpha: false, willReadFrequently: true});
	if (!context || !reader) return () => null;
	const format = 'rgba8unorm';
	context.configure({device, format, alphaMode: 'opaque'});
	const module = device.createShaderModule({code: `
@group(0) @binding(0) var<storage, read> words: array<u32>;
struct Varyings { @builtin(position) position: vec4f, @location(0) @interpolate(flat) width: u32 }
@vertex fn vs(@builtin(vertex_index) i: u32, @builtin(instance_index) width: u32) -> Varyings {
	return Varyings(vec4f(f32(i & 1u) * 4.0 - 1.0, f32(i >> 1u) * 4.0 - 1.0, 0.0, 1.0), width);
}
fn byte(i: u32) -> f32 { return f32((words[i / 4u] >> (i % 4u * 8u)) & 255u) / 255.0; }
@fragment fn fs(v: Varyings) -> @location(0) vec4f {
	let i = (u32(v.position.y) * v.width + u32(v.position.x)) * 3u;
	return vec4f(byte(i), byte(i + 1u), byte(i + 2u), 1.0);
}`});
	const pipeline = device.createRenderPipeline({layout: 'auto', vertex: {module}, fragment: {module, targets: [{format}]}});
	function read(buffer, size) {
		const pixels = Math.ceil(size / 3), width = Math.min(pixels, maxWidth), height = Math.ceil(pixels / width);
		if (height > device.limits.maxTextureDimension2D) return null;
		for (const canvas of [source, copy]) {
			canvas.width = width;
			canvas.height = height;
		}
		const enc = device.createCommandEncoder();
		const pass = enc.beginRenderPass({colorAttachments: [{view: context.getCurrentTexture().createView(), loadOp: 'clear', storeOp: 'store'}]});
		pass.setPipeline(pipeline);
		pass.setBindGroup(0, device.createBindGroup({layout: pipeline.getBindGroupLayout(0), entries: [{binding: 0, resource: {buffer}}]}));
		pass.draw(3, 1, 0, width);
		pass.end();
		queue.submit([enc.finish()]);
		reader.drawImage(source, 0, 0);
		const rgba = reader.getImageData(0, 0, width, height).data;
		const data = new Uint8Array(size);
		for (let from = 0, to = 0; to < size; from++) {
			if ((from & 3) !== 3) data[to++] = rgba[from];
		}
		return data;
	}
	// Privacy modes may add noise to canvas reads. Never return altered data.
	const sample = Uint8Array.from({length: 12288}, (_, i) => (i * 167 + (i >> 8) * 59) & 255);
	const buffer = device.createBuffer({size: sample.length, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.STORAGE});
	queue.writeBuffer(buffer, 0, sample);
	const exact = read(buffer, sample.length).every((value, i) => value === sample[i]);
	buffer.destroy();
	return exact ? read : () => null;
}

// This runs when the module is created, as the engine's Wasm starts to
// download and compile. The device needs neither, so ask for it now instead
// of after the engine has started.
const miniDevice = (async () => {
	const adapter = await navigator.gpu?.requestAdapter();
	if (!adapter) {
		throw new Error('WebGPU adapter unavailable');
	}
	const optional = ['float32-filterable', 'texture-component-swizzle', 'texture-compression-bc'];
	return adapter.requestDevice({requiredFeatures: optional.filter(feature => adapter.features.has(feature))});
})();
miniDevice.catch(() => {}); // initWebGPUMini() reports it.

Module['initWebGPUMini'] = async function () {
	const device = await miniDevice;
	// Any immediate operation on the device queue must come after the
	// translated draws already recorded, including lazy compressed views.
	const rasterBatch = createMiniRasterBatch(device);
	const queue = {
		submit: (...args) => { rasterBatch.flush(); device.queue.submit(...args); },
		writeBuffer: (...args) => { rasterBatch.flush(); device.queue.writeBuffer(...args); },
		writeTexture: (...args) => { rasterBatch.flush(); device.queue.writeTexture(...args); },
	};
	const images = new Map();
	const slices = new Map();
	const compressedAliases = new Map();
	const depthColorViews = new WeakMap();
	const geometryBuffers = new Map();
	// GPU copies of CPU-owned RD buffers: {buffer, used}, with "used" the batch
	// epoch of the last command that reads it.
	const sharedBuffers = new Map();
	const geometry = {
		shared: id => sharedBuffers.get(id),
		read: id => geometryBuffers.get(id),
		// The record of a vertex or index buffer, wherever it is owned.
		vertex(id) {
			const buffer = geometryBuffers.get(id);
			return buffer ? (buffer.record ??= {used: 0, buffer}) : sharedBuffers.get(id);
		},
		written(id, size) {
			let buffer = geometryBuffers.get(id);
			if (!buffer) {
				buffer = device.createBuffer({size, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_SRC});
				geometryBuffers.set(id, buffer);
			}
			return buffer;
		},
		storage(id, size, initial) {
			let buffer = geometryBuffers.get(id);
			if (!buffer) {
				if (!initial || !size || size % 4 || size > device.limits.maxStorageBufferBindingSize) {
					throw new Error('invalid persistent particle buffer');
				}
				buffer = device.createBuffer({label: 'RD persistent storage', size,
					usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST | GPUBufferUsage.COPY_SRC});
				queue.writeBuffer(buffer, 0, HEAPU8.subarray(initial, initial + size));
				geometryBuffers.set(id, buffer);
			}
			return buffer;
		},
	};
	const samplers = new Map();
	const depthLinearSamplers = new Set();
	// Texture downloads that the CPU has not received yet.
	const downloads = new Set();
	let readNow = null;
	const reported = new Set();
	const pipelines = new Map();
	let context;
	device.addEventListener('uncapturederror', (e) => console.error(e.error.message));

	function image(id, w, h, mips, format = 'rgba8unorm', layers = 1, volume = false, sampleCount = 1) {
		if (!images.has(id)) {
			const compressed = format.startsWith('bc3-');
			const srgbAlias = format === 'rgba8unorm';
			images.set(id, device.createTexture({
				size: [w, h, layers], format, sampleCount,
				viewFormats: srgbAlias && !volume ? [format + '-srgb'] : [], mipLevelCount: mips, dimension: volume ? '3d' : '2d',
				usage: sampleCount > 1 ? GPUTextureUsage.RENDER_ATTACHMENT |
					(format.startsWith('depth') ? GPUTextureUsage.TEXTURE_BINDING : 0) :
					GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST | GPUTextureUsage.TEXTURE_BINDING | (volume || compressed ? 0 : GPUTextureUsage.RENDER_ATTACHMENT),
			}));
		}
		return images.get(id);
	}
	function sampleView(texture, options) {
		if (texture.format !== 'bc3-rgba-unorm' || options.format !== 'bc3-rgba-unorm-srgb') {
			return texture.createView(options);
		}
		// Some backends ignore the sRGB reinterpretation on compressed views.
		// Give the sRGB view native storage, updated lazily by a bitwise GPU copy.
		let alias = compressedAliases.get(texture);
		if (!alias) {
			alias = {dirty: true, texture: device.createTexture({
				size: [texture.width, texture.height, texture.depthOrArrayLayers], format: options.format,
				mipLevelCount: texture.mipLevelCount,
				usage: GPUTextureUsage.COPY_DST | GPUTextureUsage.TEXTURE_BINDING,
			})};
			compressedAliases.set(texture, alias);
		}
		if (alias.dirty) {
			const enc = rasterBatch.encoder();
			for (let mip = 0; mip < texture.mipLevelCount; mip++) {
				const blockExtent = length => Math.ceil(Math.max(1, length >> mip) / 4) * 4;
				enc.copyTextureToTexture({texture, mipLevel: mip}, {texture: alias.texture, mipLevel: mip},
					[blockExtent(texture.width), blockExtent(texture.height), texture.depthOrArrayLayers]);
			}
			alias.dirty = false;
		}
		return alias.texture.createView(options);
	}
	function upload(ptr, size, usage) {
		const buffer = device.createBuffer({size: Math.ceil(size / 4) * 4, usage, mappedAtCreation: true});
		new Uint8Array(buffer.getMappedRange()).set(HEAPU8.subarray(ptr, ptr + size));
		buffer.unmap();
		return buffer;
	}
	const meshShader = `
	struct Scene {
		projection: mat4x4f, view: mat3x4f, object: mat3x4f, albedoLuminance: vec4f, uvTransform: vec4f,
	};
	struct Vertex {
		@builtin(position) position: vec4f,
		@location(0) uv: vec2f,
	};
	@group(0) @binding(0) var<uniform> scene: Scene;
	@group(0) @binding(1) var albedoTexture: texture_2d<f32>;
	@group(0) @binding(2) var albedoSampler: sampler;
	@vertex fn vert(@location(0) position: vec3f, @location(4) uv: vec2f) -> Vertex {
		let world = vec4f(position, 1.0) * scene.object;
		let view = vec4f(world, 1.0) * scene.view;
		let clip = scene.projection * vec4f(view, 1.0);
		return Vertex(vec4f(clip.x, -clip.y, clip.z, clip.w), uv * scene.uvTransform.xy + scene.uvTransform.zw);
	}
	@fragment fn frag(input: Vertex) -> @location(0) vec4f {
		let color = textureSample(albedoTexture, albedoSampler, input.uv).rgb * scene.albedoLuminance.rgb;
		return vec4f(color / scene.albedoLuminance.w, 1.0);
	}`;
	// The first directional light through the first split's matrix, laid out
	// exactly as in LightStorage::DirectionalLightData. No fabricated light data.
	const shadowShader = `
	struct DirectionalLight {
		directionEnergy: vec4f, colorSize: vec4f, specularMaskSoftness: vec4f,
		blendOpacityFade: vec4f, bake: vec4f, bias: vec4f, normalBias: vec4f,
		transmittance: vec4f, zRange: vec4f, rangeBegin: vec4f, splits: vec4f, matrix: mat4x4f,
	};
	struct LitVertex {
		@builtin(position) position: vec4f, @location(0) uv: vec2f,
		@location(1) view: vec3f, @location(2) normal: vec3f,
	};
	@group(0) @binding(3) var<uniform> light: DirectionalLight;
	@group(0) @binding(4) var shadowAtlas: texture_depth_2d;
	@group(0) @binding(5) var shadowSampler: sampler_comparison;
	@vertex fn caster(@location(0) position: vec3f) -> @builtin(position) vec4f {
		let world = vec4f(position, 1.0) * scene.object;
		let view = vec4f(world, 1.0) * scene.view;
		let clip = scene.projection * vec4f(view, 1.0);
		let z = select(clip.z, min(clip.z, 0.9999), scene.albedoLuminance.w != 0.0);
		return vec4f(clip.x, -clip.y, z, clip.w);
	}
	@vertex fn receiver(@location(0) position: vec3f, @location(4) uv: vec2f, @location(1) oct: vec2f) -> LitVertex {
		let world = vec4f(position, 1.0) * scene.object;
		let view = vec4f(world, 1.0) * scene.view;
		let clip = scene.projection * vec4f(view, 1.0);
		let rg = oct * 2.0 - 1.0;
		let z = 1.0 - abs(rg.x) - abs(rg.y);
		let n = vec3f(rg - select(vec2f(-1), vec2f(1), rg >= vec2f(0)) * max(-z, 0.0), z);
		// Inverse transpose (up to scale) for nonuniform object transforms.
		let a = scene.object[0].xyz;
		let b = scene.object[1].xyz;
		let c = scene.object[2].xyz;
		let cofactors = mat3x3f(cross(b, c), cross(c, a), cross(a, b));
		let worldN = (n * cofactors) * sign(dot(a, cofactors[0]));
		let viewN = normalize(vec4f(worldN, 0.0) * scene.view);
		return LitVertex(vec4f(clip.x, -clip.y, clip.z, clip.w), uv * scene.uvTransform.xy + scene.uvTransform.zw, view, viewN);
	}
	fn lambert(input: LitVertex, visibility: f32) -> vec4f {
		let color = textureSample(albedoTexture, albedoSampler, input.uv).rgb * scene.albedoLuminance.rgb;
		let ndotl = max(0.0, dot(normalize(input.normal), light.directionEnergy.xyz));
		let scale = visibility * ndotl * light.directionEnergy.w / (3.14159265 * scene.albedoLuminance.w);
		return vec4f(color * light.colorSize.rgb * scale, 1.0);
	}
	@fragment fn lit(input: LitVertex) -> @location(0) vec4f {
		return lambert(input, 1.0);
	}
	@fragment fn shadowed(input: LitVertex) -> @location(0) vec4f {
		let n = normalize(input.normal);
		let l = light.directionEnergy.xyz;
		let offset = n * (1.0 - max(0.0, dot(l, -n))) * light.normalBias.x;
		let v = input.view + offset - l * dot(l, offset) + l * light.bias.x;
		let p = light.matrix * vec4f(v, 1.0);
		let visible = textureSampleCompare(shadowAtlas, shadowSampler, p.xy / p.w, p.z / p.w);
		let fade = smoothstep(-light.blendOpacityFade.z, -light.blendOpacityFade.w, -input.view.z);
		return lambert(input, mix(1.0, visible, light.blendOpacityFade.y * (1.0 - fade)));
	}`;
	const copyShader = `
	@group(0) @binding(0) var src: texture_2d<f32>;
	override exposure: f32 = 0.0;
	@vertex fn vert(@builtin(vertex_index) index: u32) -> @builtin(position) vec4f {
		return vec4f(array<vec2f, 3>(vec2f(-1,-1), vec2f(-1,3), vec2f(3,-1))[index], 0.0, 1.0);
	}
	@fragment fn frag(@builtin(position) position: vec4f) -> @location(0) vec4f {
		let pixel = textureLoad(src, vec2i(position.xy), 0);
		if (exposure > 0.0) {
			let c = exposure * pixel.rgb;
			return vec4f(select(1.055 * pow(c, vec3f(1.0 / 2.4)) - 0.055, 12.92 * c, c < vec3f(0.0031308)), pixel.a);
		}
		return pixel;
	}`;
	const compare = ['never', 'less', 'equal', 'less-equal', 'greater', 'not-equal', 'greater-equal', 'always'];
	function pipeline(format, buffers, depthStencil, exposure, variant = 'frag', raster = 0) {
		const key = JSON.stringify([format, buffers, depthStencil, exposure, variant, raster]);
		if (!pipelines.has(key)) {
			const module = device.createShaderModule({code: buffers.length ? meshShader + shadowShader : copyShader});
			const vert = !format ? 'caster' : variant === 'frag' ? 'vert' : 'receiver';
			pipelines.set(key, device.createRenderPipeline({
				layout: 'auto', vertex: {module, entryPoint: vert, buffers},
				fragment: !format ? undefined : {module, entryPoint: variant, targets: [{format}], constants: buffers.length ? {} : {exposure}},
				// Negating clip Y compensates for WebGPU's framebuffer transform,
				// so the winding observed in the framebuffer still matches RD.
				primitive: {cullMode: ['none', 'front', 'back'][raster & 3], frontFace: raster & 4 ? 'ccw' : 'cw'},
				depthStencil,
			}));
		}
		return pipelines.get(key);
	}
	function render(target, color, p, resources, draw, depthStencilAttachment) {
		const pass = rasterBatch.encoder().beginRenderPass({colorAttachments: !target ? [] : [{
			view: target.createView({mipLevelCount: 1}), loadOp: color ? 'clear' : 'load', storeOp: 'store', clearValue: color ?? undefined,
		}], depthStencilAttachment});
		if (p) {
			pass.setPipeline(p);
			pass.setBindGroup(0, device.createBindGroup({
				layout: p.getBindGroupLayout(0), entries: resources.map((resource, binding) => ({binding, resource})),
			}));
			draw(pass);
		}
		pass.end();
	}
	let depthResolvePipeline;
	function getDepthResolvePipeline() {
		if (!depthResolvePipeline) {
			const module = device.createShaderModule({code: `
				@group(0) @binding(0) var source: texture_depth_multisampled_2d;
				@vertex fn vert(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
					let p = array<vec2f, 3>(vec2f(-1, -1), vec2f(-1, 3), vec2f(3, -1))[i];
					return vec4f(p, 0, 1);
				}
				@fragment fn frag(@builtin(position) pos: vec4f) -> @location(0) f32 {
					let count = textureNumSamples(source);
					var sum = 0.0;
					for (var i = 0u; i < count; i++) {
						sum += textureLoad(source, vec2i(pos.xy), i);
					}
					return sum / f32(count);
				}`});
			depthResolvePipeline = device.createRenderPipeline({
				label: 'RD multisample depth average', layout: 'auto', vertex: {module, entryPoint: 'vert'},
				fragment: {module, entryPoint: 'frag', targets: [{format: 'r32float'}]},
			});
		}
		return depthResolvePipeline;
	}
	let depthColorPipeline;
	function screenDepthView(source) {
		if (!device.features.has('float32-filterable') || source.format !== 'depth16unorm' ||
				source.dimension !== '2d' || source.depthOrArrayLayers !== 1 ||
				source.mipLevelCount !== 1 || source.sampleCount !== 1 ||
				!(source.usage & GPUTextureUsage.TEXTURE_BINDING)) return undefined;
		let alias = depthColorViews.get(source);
		if (!alias) {
			const texture = device.createTexture({
				label: 'RD sampleable screen depth', size: [source.width, source.height], format: 'r32float',
				usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.RENDER_ATTACHMENT,
			});
			alias = {texture, view: texture.createView(), dirty: true};
			depthColorViews.set(source, alias);
		}
		if (alias.dirty) {
			if (!depthColorPipeline) {
				const module = device.createShaderModule({code: `
					@group(0) @binding(0) var source: texture_depth_2d;
					@vertex fn vert(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
						let p = array<vec2f, 3>(vec2f(-1, -1), vec2f(-1, 3), vec2f(3, -1))[i];
						return vec4f(p, 0, 1);
					}
					@fragment fn frag(@builtin(position) pos: vec4f) -> @location(0) f32 {
						return textureLoad(source, vec2i(pos.xy), 0);
					}`});
				depthColorPipeline = device.createRenderPipeline({
					layout: 'auto', vertex: {module, entryPoint: 'vert'},
					fragment: {module, entryPoint: 'frag', targets: [{format: 'r32float'}]},
				});
			}
			// Native depth sampling provides precisely the stored depth; no
			// assumed default value or transfer function. The pass follows any
			// draws which had already sampled the previous contents.
			render(alias.texture, null, depthColorPipeline, [source.createView({aspect: 'depth-only'})], pass => pass.draw(3));
			alias.dirty = false;
		}
		return alias.view;
	}
	function depthChanged(texture) {
		const alias = depthColorViews.get(texture);
		if (alias) alias.dirty = true;
	}
	const depthClearPipelines = new Map();
	let depthClearValue, depthClearContents;
	function depthClearPipeline(format) {
		if (!depthClearPipelines.has(format)) {
			const module = device.createShaderModule({code: `
				@group(0) @binding(0) var<uniform> depth: f32;
				@vertex fn clearDepth(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
					let p = array<vec2f, 3>(vec2f(-1, -1), vec2f(-1, 3), vec2f(3, -1))[i];
					return vec4f(p, depth, 1);
				}`});
			depthClearPipelines.set(format, device.createRenderPipeline({
				layout: 'auto',
				vertex: {module, entryPoint: 'clearDepth'},
				depthStencil: {format, depthWriteEnabled: true, depthCompare: 'always'},
			}));
		}
		return depthClearPipelines.get(format);
	}
	const depthOnly = {
		image: (id, w, h, shortDepth) => image(id, w, h, 1, shortDepth ? 'depth16unorm' : 'depth32float'),
		attachment(texture) {
			depthChanged(texture);
			return {view: texture.createView(), depthLoadOp: 'load', depthStoreOp: 'store'};
		},
		setRects(pass, rects) {
			pass.setViewport(rects[0], rects[1], rects[2], rects[3], 0, 1);
			pass.setScissorRect(rects[4], rects[5], rects[6], rects[7]);
		},
	};
	function sceneDepth(depth, ptr) {
		depthChanged(depth);
		return {
			view: depth.createView(), depthLoadOp: ptr ? 'clear' : 'load', depthStoreOp: 'store',
			depthClearValue: ptr ? HEAPF32[ptr / 4] : undefined,
			stencilReadOnly: depth.format.includes('stencil') ? true : undefined,
		};
	}
	function endDownload(download) {
		if (!downloads.delete(download)) return;
		download.stage.destroy();
		Module['wgMini'].pending--;
	}
	async function mapDownload(download) {
		if (!downloads.has(download)) return;
		const {stage, size, ptr} = download;
		const target = device.createBuffer({size: stage.size, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
		try {
			const enc = device.createCommandEncoder();
			enc.copyBufferToBuffer(stage, 0, target, 0, stage.size);
			queue.submit([enc.finish()]);
			await target.mapAsync(GPUMapMode.READ);
			if (downloads.has(download)) HEAPU8.set(new Uint8Array(target.getMappedRange(), 0, size), ptr);
		} catch (e) {
			console.error('WebGPU mini download failed', e);
		} finally {
			target.destroy();
			endDownload(download);
		}
	}
	Module['wgMini'] = {
		pending: 0,
		'supportsBC': device.features.has('texture-compression-bc'),
		'sampleView': sampleView,
		flushRaster: rasterBatch.flush,
		endRasterPass: rasterBatch.endPass,
		'translated': await globalThis['createMiniTranslator']?.(device, image, upload, queue.submit),
		'spatial': globalThis['webgpuMiniSpatialShaders'] === true ? await globalThis['createMiniSpatial']?.(device, image, upload, render, sceneDepth, {
			get: id => images.get(id), slice: id => slices.get(id), screenDepthView,
		}, samplers, depthLinearSamplers, depthOnly, sampleView, rasterBatch, geometry) : null,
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
		defineSlice(id, backing, baseArrayLayer, arrayLayerCount, baseMipLevel, mipLevelCount) {
			if (slices.has(id)) return 1;
			const texture = images.get(backing);
			if (!texture || texture.dimension !== '2d' ||
					baseArrayLayer + arrayLayerCount > texture.depthOrArrayLayers ||
					baseMipLevel + mipLevelCount > texture.mipLevelCount) {
				this.unsupported('texture subresource outside realized image');
				return 0;
			}
			slices.set(id, {texture, range: {baseArrayLayer, arrayLayerCount, baseMipLevel, mipLevelCount}});
			return 1;
		},
		freeSlice(id) { slices.delete(id); },
		clearColor(dst, w, h, format, clearPtr) {
			const slice = slices.get(dst);
			const target = slice?.texture ?? image(dst, w, h, 1, format);
			const range = slice?.range;
			if (range && (target.format !== format || target.sampleCount !== 1 ||
					Math.max(1, target.width >> range.baseMipLevel) !== w ||
					Math.max(1, target.height >> range.baseMipLevel) !== h)) {
				this.unsupported('color clear subresource does not match its render pass');
				return;
			}
			const color = HEAPF32.subarray(clearPtr / 4, clearPtr / 4 + 4);
			rasterBatch.encoder().beginRenderPass({colorAttachments: [{
				view: target.createView({...range, dimension:'2d', format, mipLevelCount:1}), loadOp: 'clear', storeOp: 'store', clearValue: color,
			}]}).end();
		},
		clearScene(dst, w, h, depthID, clearPtr, depthPtr, samples, depth32) {
			const slice = slices.get(dst);
			const color = clearPtr ? HEAPF32.subarray(clearPtr / 4, clearPtr / 4 + 4) : undefined;
			const format = 'rgb10a2unorm';
			const target = slice?.texture ?? image(dst, w, h, 1, format, 1, false, samples);
			const depthFormat = depth32 ? 'depth32float' : 'depth24plus-stencil8';
			const depth = image(depthID, w, h, 1, depthFormat, 1, false, samples);
			const range = slice?.range;
			if (target.format !== format || target.sampleCount !== samples ||
					Math.max(1, target.width >> (range?.baseMipLevel ?? 0)) !== w ||
					Math.max(1, target.height >> (range?.baseMipLevel ?? 0)) !== h ||
					depth.format !== depthFormat || depth.sampleCount !== samples || depth.width !== w || depth.height !== h) {
				this.unsupported('scene clear attachment shape');
				return;
			}
			rasterBatch.encoder().beginRenderPass({colorAttachments: [{
				view: target.createView({...range, dimension: '2d', format, mipLevelCount: 1}),
				loadOp: color ? 'clear' : 'load', storeOp: 'store', clearValue: color,
			}], depthStencilAttachment: sceneDepth(depth, depthPtr)}).end();
		},
		resolveDepth(src, dst, w, h, samples) {
			const source = images.get(src);
			if (!source || source.sampleCount !== samples || source.width !== w || source.height !== h ||
					!source.format.startsWith('depth') || !(source.usage & GPUTextureUsage.TEXTURE_BINDING)) {
				this.unsupported('unavailable multisampled depth source');
				return 0;
			}
			const target = image(dst, w, h, 1, 'r32float');
			if (target.format !== 'r32float' || target.sampleCount !== 1 || target.width !== w || target.height !== h) {
				this.unsupported('invalid raster depth resolve target');
				return 0;
			}
			render(target, null, getDepthResolvePipeline(), [source.createView({aspect: 'depth-only'})], pass => pass.draw(3));
			return 1;
		},
		resolveScene(src, dst, w, h) {
			const source = image(src, w, h, 1, 'rgb10a2unorm', 1, false, 4);
			const target = image(dst, w, h, 1, source.format);
			rasterBatch.encoder().beginRenderPass({colorAttachments: [{
				view: source.createView(), resolveTarget: target.createView(),
				loadOp: 'load', storeOp: 'store',
			}]}).end();
		},
		clear(id, colorPtr, first, levels) {
			const texture = images.get(id);
			const clearValue = HEAPF32.subarray(colorPtr / 4, colorPtr / 4 + 4);
			const enc = rasterBatch.encoder();
			for (let mip = first; mip < first + levels; mip++) {
				const view = texture.createView({baseMipLevel: mip, mipLevelCount: 1});
				enc.beginRenderPass({colorAttachments: [{view, loadOp: 'clear', storeOp: 'store', clearValue}]}).end();
			}
		},
		transfer(id, mipLevel, origin, extent, ptr, pitch, rowBytes, rowsPerImage, download, bufferID) {
			const view = {texture: images.get(id), mipLevel, origin};
			const size = (rowsPerImage * extent[2] - 1) * pitch + rowBytes;
			const layout = {bytesPerRow: pitch, rowsPerImage};
			if (!download) {
				queue.writeTexture(view, HEAPU8.subarray(ptr, ptr + size), layout, extent);
				const alias = compressedAliases.get(view.texture);
				if (alias) alias.dirty = true;
				depthChanged(view.texture);
				return;
			}
			const stage = device.createBuffer({size: Math.ceil(size / 4) * 4, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.COPY_SRC | GPUBufferUsage.STORAGE});
			rasterBatch.encoder().copyTextureToBuffer(view, {buffer: stage, ...layout}, extent);
			const entry = {bufferID, stage, size, ptr};
			downloads.add(entry);
			this.pending++;
			// Unless buffer_map() asks for the data in this same call, map it
			// without stalling. The main loop yields until it has arrived.
			queueMicrotask(() => mapDownload(entry));
		},
		// The caller needs the data of this CPU buffer now. False if it cannot be had.
		finishDownloads(bufferID) {
			for (const download of downloads) {
				if (download.bufferID !== bufferID) continue;
				readNow ??= createMiniReadNow(device, queue);
				const data = readNow(download.stage, download.size);
				if (!data) return false;
				HEAPU8.set(data, download.ptr);
				endDownload(download);
			}
			return true;
		},
		dropDownloads(bufferID) {
			for (const download of downloads) {
				if (download.bufferID === bufferID) endDownload(download);
			}
		},
		copyParticleStorage(dst, dstOffset, src, srcOffset, size) {
			const target = geometryBuffers.get(dst);
			const from = src && geometryBuffers.get(src);
			if (!target || (src && !from)) throw new Error('missing persistent particle buffer');
			if (from) {
				rasterBatch.encoder().copyBufferToBuffer(from, srcOffset, target, dstOffset, size);
			} else {
				queue.writeBuffer(target, dstOffset, HEAPU8.subarray(srcOffset, srcOffset + size));
			}
		},
		clearParticleStorage(dst, offset, size) {
			const target = geometryBuffers.get(dst);
			if (!target) throw new Error('missing persistent particle buffer');
			rasterBatch.encoder().clearBuffer(target, offset, size);
		},
		// Send the bytes [begin, end) of a CPU-owned buffer that changed.
		syncShared(id, ptr, size, begin, end) {
			const padded = Math.ceil(size / 4) * 4;
			let shared = sharedBuffers.get(id);
			if (!shared) {
				shared = {used: 0, buffer: device.createBuffer({label: 'RD shared input', size: padded,
					usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.STORAGE | GPUBufferUsage.VERTEX | GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST})};
				sharedBuffers.set(id, shared);
				begin = 0;
				end = size;
			}
			// Commands already recorded read the previous contents.
			if (shared.used === rasterBatch.epoch) rasterBatch.flush();
			begin = Math.floor(begin / 4) * 4;
			const whole = Math.min(Math.ceil(end / 4) * 4, Math.floor(size / 4) * 4);
			if (whole > begin) device.queue.writeBuffer(shared.buffer, begin, HEAPU8, ptr + begin, whole - begin);
			if (end > whole) {
				const tail = new Uint8Array(4);
				tail.set(HEAPU8.subarray(ptr + whole, ptr + size));
				device.queue.writeBuffer(shared.buffer, whole, tail);
			}
		},
		freeShared(id) {
			const shared = sharedBuffers.get(id);
			if (!shared) return;
			if (shared.used === rasterBatch.epoch) rasterBatch.flush();
			shared.buffer.destroy();
			sharedBuffers.delete(id);
		},
		freeGeometry(id) {
			const buffer = geometryBuffers.get(id);
			if (!buffer) return;
			rasterBatch.flush();
			buffer.destroy();
			geometryBuffers.delete(id);
		},
		freeTexture(id) {
			rasterBatch.flush();
			const texture = images.get(id);
			compressedAliases.get(texture)?.texture.destroy();
			compressedAliases.delete(texture);
			depthColorViews.get(texture)?.texture.destroy();
			depthColorViews.delete(texture);
			texture?.destroy();
			images.delete(id);
		},
		sampler(id, u, v, mag, min, mip, minLod, maxLod, op, depthLinearClamp) {
			const address = ['repeat', 'mirror-repeat', 'clamp-to-edge'];
			const filter = ['nearest', 'linear'];
			if (depthLinearClamp) depthLinearSamplers.add(id);
			samplers.set(id, device.createSampler({
				addressModeU: address[u], addressModeV: address[v], compare: op < 0 ? undefined : compare[op],
				magFilter: filter[mag], minFilter: filter[min], mipmapFilter: filter[mip],
				lodMinClamp: Math.max(0, minLod), lodMaxClamp: Math.max(0, maxLod),
			}));
		},
		freeSampler(id) {
			depthLinearSamplers.delete(id);
			samplers.delete(id);
		},
		clearAtlas(id, w, h, shortDepth, value, x = 0, y = 0, width = w, height = h) {
			const atlas = depthOnly.image(id, w, h, shortDepth);
			if (!width || !height) return;
			const attachment = depthOnly.attachment(atlas);
			if (!x && !y && width === w && height === h) {
				attachment.depthLoadOp = 'clear';
				attachment.depthClearValue = value;
				render(null, null, null, null, null, attachment);
				return;
			}
			// A WebGPU load clear would also erase neighboring atlas tiles.
			// Draw the requested value only inside the RD rectangle instead.
			if (!depthClearValue) {
				depthClearValue = device.createBuffer({size: 4, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST});
			}
			if (value !== depthClearContents) {
				queue.writeBuffer(depthClearValue, 0, new Float32Array([value]));
				depthClearContents = value;
			}
			render(null, null, depthClearPipeline(atlas.format), [{buffer: depthClearValue}], (pass) => {
				pass.setScissorRect(x, y, width, height);
				pass.draw(3);
			}, attachment);
		},
		cast(id, w, h, shortDepth, depthOp, writeDepth, dataPtr, vbPtr, vbSize, stride, ibPtr, ibSize, wide, count, first, base, rects, raster) {
			const atlas = depthOnly.image(id, w, h, shortDepth);
			const buffers = [{arrayStride: stride, attributes: [{shaderLocation: 0, offset: 0, format: 'float32x3'}]}];
			const p = pipeline(null, buffers, {format: atlas.format, depthWriteEnabled: !!writeDepth, depthCompare: compare[depthOp]}, undefined, 'frag', raster);
			const ubo = upload(dataPtr, 192, GPUBufferUsage.UNIFORM);
			const vb = upload(vbPtr, vbSize, GPUBufferUsage.VERTEX);
			const ib = ibPtr ? upload(ibPtr, ibSize, GPUBufferUsage.INDEX) : null;
			render(null, null, p, [{buffer: ubo}], (pass) => {
				depthOnly.setRects(pass, rects);
				pass.setVertexBuffer(0, vb);
				if (ib) {
					pass.setIndexBuffer(ib, wide ? 'uint32' : 'uint16');
					pass.drawIndexed(count, 1, first, base);
				} else {
					pass.draw(count, 1, first);
				}
			}, depthOnly.attachment(atlas));
			rasterBatch.flush();
			vb.destroy();
			ib?.destroy();
			ubo.destroy();
		},
		mesh(dst, w, h, depthID, clearPtr, depthPtr, depthOp, writeDepth, dataPtr, albedoID, samplerID,
				vbPtr, vbSize, stride, uvPtr, uvSize, uvStride, ibPtr, ibSize, wide, count, first,
				lightPtr, normalPtr, normalSize, normalStride, atlasID, shadowSamplerID, base) {
			const atlas = images.get(atlasID);
			const shadowSampler = samplers.get(shadowSamplerID);
			if (atlasID && (!atlas || !shadowSampler)) return this.unsupported('shadow atlas/sampler');
			const albedo = images.get(albedoID);
			const sampler = samplers.get(samplerID);
			if (!albedo || !sampler || !['rgba8unorm', 'rgba8unorm-srgb'].includes(albedo.format)) {
				return this.unsupported('albedo texture/sampler');
			}
			const vb = upload(vbPtr, vbSize, GPUBufferUsage.VERTEX);
			const uv = upload(uvPtr, uvSize, GPUBufferUsage.VERTEX);
			const ib = ibPtr ? upload(ibPtr, ibSize, GPUBufferUsage.INDEX) : null;
			const ubo = upload(dataPtr, 192, GPUBufferUsage.UNIFORM);
			const color = clearPtr ? HEAPF32.subarray(clearPtr / 4, clearPtr / 4 + 4) : undefined;
			const target = image(dst, w, h, 1, 'rgb10a2unorm');
			const depth = image(depthID, w, h, 1, 'depth24plus-stencil8');
			const buffers = [
				{arrayStride: stride, attributes: [{shaderLocation: 0, offset: 0, format: 'float32x3'}]},
				{arrayStride: uvStride, attributes: [{shaderLocation: 4, offset: 0, format: 'float32x2'}]},
			];
			const light = lightPtr ? upload(lightPtr, 240, GPUBufferUsage.UNIFORM) : null;
			const normals = normalPtr ? upload(normalPtr, normalSize, GPUBufferUsage.VERTEX) : null;
			if (normals) buffers.push({arrayStride: normalStride, attributes: [{shaderLocation: 1, offset: 0, format: 'unorm16x2'}]});
			const p = pipeline(target.format, buffers, {
				format: depth.format, depthWriteEnabled: !!writeDepth, depthCompare: compare[depthOp],
			}, undefined, atlasID ? 'shadowed' : lightPtr ? 'lit' : 'frag');
			const entries = [{buffer: ubo}, albedo.createView({format: 'rgba8unorm-srgb'}), sampler];
			if (light) entries.push({buffer: light});
			if (atlasID) entries.push(atlas.createView(), shadowSampler);
			render(target, color, p, entries, (pass) => {
				pass.setVertexBuffer(0, vb);
				pass.setVertexBuffer(1, uv);
				if (normals) pass.setVertexBuffer(2, normals);
				if (ib) {
					pass.setIndexBuffer(ib, wide ? 'uint32' : 'uint16');
					pass.drawIndexed(count, 1, first, base);
				} else {
					pass.draw(count, 1, first);
				}
			}, sceneDepth(depth, depthPtr));
			rasterBatch.flush();
			vb.destroy();
			uv.destroy();
			normals?.destroy();
			light?.destroy();
			ib?.destroy();
			ubo.destroy();
		},
		blit(src, dst, w, h, exposure) {
			const texture = images.get(src);
			if (!texture) return this.unsupported('unavailable blit source');
			const target = dst ? image(dst, w, h, 1) : context.getCurrentTexture();
			const p = pipeline(target.format, [], undefined, exposure);
			render(target, [0, 0, 0, 1], p, [texture.createView()], (pass) => pass.draw(3));
		},
		dispose() {
			rasterBatch.flush();
			depthClearValue?.destroy();
			for (const buffer of geometryBuffers.values()) buffer.destroy();
			geometryBuffers.clear();
			downloads.clear();
			context?.unconfigure();
			device.destroy();
		},
	};
};
