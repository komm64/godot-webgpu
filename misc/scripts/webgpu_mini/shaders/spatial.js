// SPDX-License-Identifier: MIT
// Narrow Canvas, Mobile color, and depth passes. Use stock stage binaries
// and RenderingDevice bindings rather than mirroring shaders or layouts.
globalThis.miniTranslateStage = (compiler, bytes, flags) => {
	const ptr = compiler._malloc(bytes.byteLength);
	if (!ptr) throw new Error('could not allocate the shader');
	try {
		compiler.HEAPU8.set(bytes, ptr);
		const q = compiler._translate_mobile(ptr, bytes.byteLength / 4, flags);
		if (!q) throw new Error(compiler.UTF8ToString(compiler._translation_error()));
		const code = compiler.UTF8ToString(q);
		const metadata = JSON.parse(compiler.UTF8ToString(compiler._translation_manifest()));
		// SPIRV-Cross can declare both halves of a combined sampler even
		// when WGSL uses only textureLoad. WebGPU's auto layout omits the
		// unreferenced sampler. Retain the original RD pair, but don't
		// send a resource that is absent from the WebGPU layout.
		const samplerUses = new Map();
		for (const match of code.matchAll(/@group\((\d+)\) @binding\((\d+)\) var (\w+) : sampler;/g)) {
			samplerUses.set(match[3], {key: match[1] + ':' + match[2], uses: 0});
		}
		if (samplerUses.size) {
			for (const token of code.matchAll(/[A-Za-z_]\w*/g)) {
				const info = samplerUses.get(token[0]);
				if (info) info.uses++;
			}
		}
		const unusedSamplers = new Set([...samplerUses.values()].filter(x => x.uses === 1).map(x => x.key));
		return {code, metadata, unusedSamplers};
	} finally { compiler._free(ptr); }
};
// The page also loads this file as a Worker, so that translating a shader does
// not stop a frame.
if (typeof importScripts === 'function') {
	const compiler = createMiniCross();
	globalThis.onmessage = async ({data: {key, bytes, flags}}) => {
		try {
			globalThis.postMessage({key, result: globalThis.miniTranslateStage(await compiler, bytes, flags)});
		} catch (error) {
			globalThis.postMessage({key, error: error.message});
		}
	};
} else {
	globalThis.miniTranslatorURL = globalThis.document?.currentScript?.src;
}
globalThis.createMiniSpatial = async (device, image, _upload, _render, sceneDepth, images, samplers, depthLinearSamplers, depthOnly, sampleView = (texture, options) => texture.createView(options), batch, geometry) => {
	const compiler = await createMiniCross();
	const particleLowerer = typeof globalThis.createMiniParticleLowerer === 'function' ?
		await globalThis.createMiniParticleLowerer() : null;
	const programs = new Map();
	const layoutWarnings = new Set();
	const warnOnce = message => {
		if (layoutWarnings.has(message)) return;
		layoutWarnings.add(message);
		console.warn('WebGPU mini: ' + message);
	};
	// Skips a draw without giving up on its pipeline.
	const skip = message => Object.assign(new Error(message), {skip: true});
	// The format names are C++ literals. Decode each address once.
	const formatNames = new Map();
	const formatName = (ptr, decode) => formatNames.get(ptr) ?? formatNames.set(ptr, decode(ptr)).get(ptr);
	// Binding and access contract of the stock SkeletonShaderRD stages.
	const geometryInputs = [[0, 2], [1, 0], [1, 1], [1, 2], [2, 0]];
	let next = 1;
	const baseAttachmentRange = {baseMipLevel: 0, mipLevelCount: 1, baseArrayLayer: 0, arrayLayerCount: 1};
	// Pipelines made for a depth pass are translated and compiled ahead of their
	// first draw. Godot draws nothing else in place of a general one (an
	// ubershader or the sky), so these go first. A draw compiles one that is not
	// done, but such compiles run one by one. The first frame therefore waits for
	// the general ones made while loading, which start at once. Those made later
	// are drawn in the same frame or, mostly, never, so no other frame waits.
	// Otherwise, at most this many compile at a time, since more starve the main
	// thread. The count is logical cores.
	const maxBackground = Math.max((globalThis.navigator?.hardwareConcurrency >> 1) - 1, 1);
	const backgroundQueue = [];
	let backgroundCompiling = 0;
	let loading = true;
	// Translated stages, shared by all pipelines of one RD shader.
	const translations = new Map();
	const translationQueue = [];
	let translating = 0;
	let worker = null;
	const compares = ['never', 'less', 'equal', 'less-equal', 'greater', 'not-equal', 'greater-equal', 'always'];

	function settleTranslation(entry, result, error) {
		if (entry.result || entry.error) return;
		Object.assign(entry, {result, error, bytes: null});
		for (const program of entry.waiting.splice(0)) prepare(program);
	}
	function translateNow(entry) {
		if (!entry.result && !entry.error) {
			try {
				settleTranslation(entry, globalThis.miniTranslateStage(compiler, entry.bytes, entry.flags));
			} catch (error) {
				settleTranslation(entry, null, error.message);
			}
		}
		if (entry.error) throw new Error(entry.error);
		return entry.result;
	}
	function translateNext() {
		// A draw can need a stage before its turn. Keep the rest here, so that
		// the Worker does not translate that stage again.
		while (translating < 2 && translationQueue.length) {
			const urgent = translationQueue.findIndex(x => x.waiting.some(p => p.state === 'general'));
			const [entry] = translationQueue.splice(Math.max(urgent, 0), 1);
			if (entry.result || entry.error || !entry.uses) continue;
			translating++;
			if (worker) {
				worker.postMessage({key: entry.key, bytes: entry.bytes, flags: entry.flags});
			} else {
				setTimeout(() => {
					translating--;
					if (entry.uses) {
						try { translateNow(entry); } catch { /* prepare() reports it. */ }
					}
					translateNext();
				});
			}
		}
	}
	function startWorker() {
		if (!globalThis.miniTranslatorURL || typeof Worker !== 'function') return;
		const fallBack = () => {
			if (!worker) return;
			worker.terminate();
			worker = null;
			translating = 0;
			translationQueue.unshift(...[...translations.values()].filter(x => x.waiting.length && !translationQueue.includes(x)));
			translateNext();
		};
		try {
			worker = new Worker(globalThis.miniTranslatorURL);
		} catch {
			return;
		}
		worker.onerror = fallBack;
		worker.onmessage = ({data: {key, result, error}}) => {
			translating--;
			const entry = translations.get(key);
			if (entry && error) {
				// The main thread decides, so that a broken Worker loses no shader.
				try { translateNow(entry); } catch { /* prepare() reports it. */ }
			} else if (entry) {
				settleTranslation(entry, result);
			}
			translateNext();
		};
	}
	startWorker();
	function acquireStage(shader, bytes, vertex, canvas, subpass) {
		const flags = (canvas ? 1 : 0) | (subpass ? 2 : 0);
		const key = [shader, vertex, flags].join(':');
		let entry = translations.get(key);
		if (!entry) {
			entry = {key, flags, bytes: bytes.slice(), uses: 0, waiting: []};
			translations.set(key, entry);
		}
		entry.uses++;
		return entry;
	}
	function fail(program, message) {
		program.state = null;
		program.failed = true;
		console.warn('WebGPU mini: ' + message);
	}
	function link(program) {
		if (program.bindings || program.failed) return !program.failed;
		try {
			Object.assign(program, linkStages(program));
		} catch (error) {
			fail(program, 'unsupported translated ' + (program.canvas ? 'Canvas' : 'Mobile') + ' shader: ' + error.message);
		}
		return !program.failed;
	}
	// Continue a pipeline made ahead of its first draw, unless a draw got there first.
	function prepare(program) {
		if (!program.state || programs.get(program.id) !== program) return;
		const missing = program.stages.find(x => !x.result && !x.error);
		if (missing) {
			missing.waiting.push(program);
			if (!missing.queued) translationQueue.push(missing);
			missing.queued = true;
			translateNext();
			return;
		}
		if (!link(program)) return;
		let layouts;
		try {
			const {inputs, target} = program;
			// More attributes than slots: their layout depends on the buffers.
			if (inputs.length > device.limits.maxVertexBuffers) throw new Error('too many vertex attributes');
			layouts = vertexBuffers(inputs, target.attributes.filter(x => inputs.includes(x.location))).map(x => x.layout);
		} catch {
			program.state = null; // The draw reports it.
			return;
		}
		program.key = pipelineKey(program.target, layouts);
		program.descriptor = pipelineDescriptor(program, program.target, layouts);
		if (loading && program.state === 'general') {
			compilePipeline(program);
		} else {
			backgroundQueue.push(program);
			compileBackground();
		}
	}
	function compilePipeline(program) {
		const {key, descriptor} = program;
		program.descriptor = null;
		return device.createRenderPipelineAsync(descriptor).then(pipeline => {
			if (!program.pipeline.has(key)) program.pipeline.set(key, pipeline);
			program.state = null;
		}, error => fail(program, 'could not compile a Mobile pipeline: ' + error.message));
	}
	function compileBackground() {
		while (backgroundCompiling < maxBackground && backgroundQueue.length) {
			const general = backgroundQueue.findIndex(x => x.state === 'general');
			const [program] = backgroundQueue.splice(Math.max(general, 0), 1);
			if (!program.state || programs.get(program.id) !== program) continue;
			backgroundCompiling++;
			compilePipeline(program).finally(() => {
				backgroundCompiling--;
				compileBackground();
			});
		}
	}
	function pipelineKey({colorFormat, depthFormat, samples, compare, write, raster}, layouts) {
		return JSON.stringify([colorFormat, depthFormat, samples, compare, write, raster, layouts]);
	}
	// Explicit layouts let pipelines share bind groups. They need filterable
	// float32 textures: only the shader's own use of a texture tells otherwise
	// whether its layout may claim filtering, and that is what 'auto' looks at.
	const explicitLayouts = device.features.has('float32-filterable');
	const groupLayouts = new Map();
	const pipelineLayouts = new Map();
	const autoLayouts = new WeakMap();
	function layoutEntry({binding, kind, visibility}) {
		const entry = {binding, visibility};
		const texture = /^texture_(multisampled_)?(\dd|\dd_array|cube|cube_array)<([fiu])32>$/.exec(kind);
		if (kind === 'push') entry.buffer = {type: 'uniform', hasDynamicOffset: true, minBindingSize: 128};
		else if (kind === 'uniform') entry.buffer = {type: 'uniform'};
		else if (kind === 'storage, read') entry.buffer = {type: 'read-only-storage'};
		else if (kind === 'sampler') entry.sampler = {type: 'filtering'};
		else if (kind === 'sampler_comparison') entry.sampler = {type: 'comparison'};
		else if (kind === 'texture_depth_2d') entry.texture = {sampleType: 'depth'};
		else if (texture) {
			entry.texture = {viewDimension: texture[2].replace('_', '-'), multisampled: !!texture[1],
				sampleType: texture[3] === 'i' ? 'sint' : texture[3] === 'u' ? 'uint' : texture[1] ? 'unfilterable-float' : 'float'};
		} else throw new Error('unsupported shader binding ' + kind);
		return entry;
	}
	function explicitLayout(bindings, depthLinear) {
		const groups = [[], [], [], []];
		for (const b of bindings.values()) groups[b.group].push(b);
		while (groups.length && !groups.at(-1).length) groups.pop();
		const keys = groups.map((group, i) => {
			const linear = [...depthLinear].filter(key => key.startsWith(i + ':')).sort();
			group.sort((a, b) => a.binding - b.binding);
			const key = JSON.stringify([group.map(b => [b.binding, b.kind, b.visibility]), linear]);
			if (!groupLayouts.has(key)) {
				const layout = device.createBindGroupLayout({entries: group.map(layoutEntry)});
				groupLayouts.set(key, {id: groupLayouts.size, layout, dynamicPush: group.some(b => b.kind === 'push')});
			}
			return groupLayouts.get(key);
		});
		const key = keys.map(x => x.id).join();
		if (!pipelineLayouts.has(key)) {
			pipelineLayouts.set(key, {groups: keys, layout: device.createPipelineLayout({bindGroupLayouts: keys.map(x => x.layout)})});
		}
		return pipelineLayouts.get(key);
	}
	function groupsOf(program, pipeline) {
		if (program.layout) return program.layout.groups;
		if (!autoLayouts.has(pipeline)) {
			const count = Math.max(-1, ...[...program.bindings.values()].map(x => x.group)) + 1;
			autoLayouts.set(pipeline, Array.from({length: count}, (_, i) => ({
				layout: program.groups[i].length ? pipeline.getBindGroupLayout(i) : null})));
		}
		return autoLayouts.get(pipeline);
	}
	// By raster >> 3, which also carries the index format of a strip.
	const topologies = ['triangle-list', 'triangle-strip', 'line-list', 'line-strip', 'point-list'];
	const stripIndex = [undefined, 'uint16', 'uint32'];
	const stripBits = (raster, words) => words[1] && topologies[raster >> 3].endsWith('strip') ? (words[3] ? 2 : 1) << 6 : 0;
	function pipelineDescriptor(program, {colorFormat, depthFormat, samples, compare, write, raster}, layouts) {
		return {
			layout: program.layout?.layout ?? 'auto',
			multisample: {count: samples},
			primitive: {topology: topologies[raster >> 3 & 7], stripIndexFormat: stripIndex[raster >> 6], cullMode: ['none', 'front', 'back'][raster & 3], frontFace: raster & 4 ? 'ccw' : 'cw'},
			vertex: {...program.vert, buffers: layouts},
			// A depth-only fragment stage can still discard fragments.
			fragment: program.frag && {...program.frag, targets: colorFormat ? [{format: colorFormat, blend: program.color?.blend, writeMask: program.color?.writeMask}] : []},
			depthStencil: depthFormat ? {format: depthFormat, depthCompare: compares[compare], depthWriteEnabled: !!write} : undefined,
		};
	}
	function stage(entry, constants) {
		const used = new Set(entry.result.metadata.overrides);
		entry.module ??= device.createShaderModule({code: entry.result.code});
		return {module: entry.module,
			constants: Object.fromEntries(Object.entries(constants).filter(([id]) => used.has(Number(id))))};
	}
	function entries(stages) {
		const out = new Map();
		for (const [i, stageResult] of stages.entries()) {
			for (const [group, binding, kind] of stageResult.metadata.bindings) {
				const key = group + ':' + binding;
				if (kind === 'sampler' && stageResult.unusedSamplers.has(key)) continue;
				const prior = out.get(key);
				if (group > 3 || (prior && prior.kind !== kind)) throw new Error('inconsistent shader binding ' + key);
				if (kind.startsWith('texture_depth') && kind !== 'texture_depth_2d') {
					throw new Error('only single-layer depth textures are supported');
				}
				const visibility = (prior?.visibility ?? 0) | (i ? GPUShaderStage.FRAGMENT : GPUShaderStage.VERTEX);
				out.set(key, {group, binding, kind, visibility});
			}
		}
		return out;
	}
	function combinedSamplerSlots(stages, bindings) {
		const slots = new Map();
		for (const stage of stages) {
			for (const [group, texture, sampler] of stage.metadata.combined_samplers ?? []) {
				const key = group + ':' + texture;
				const prior = slots.get(key);
				if (!bindings.get(key)?.kind.startsWith('texture_') ||
						!stage.metadata.bindings.some(([g, slot, kind]) => g === group && slot === sampler && kind === 'sampler') ||
						sampler >= device.limits.maxBindingsPerBindGroup ||
						(prior !== undefined && prior !== sampler)) {
					throw new Error('inconsistent split combined sampler at ' + key);
				}
				slots.set(key, sampler);
			}
		}
		return slots;
	}
	function sampledView(tex, dimension, flags, range) {
		const desc = {...range, dimension, format: flags & 1 ? tex.format + '-srgb' : undefined};
		const packed = flags >>> 1;
		if (packed) {
			if (!device.features.has('texture-component-swizzle')) {
				throw new Error('texture-component-swizzle is required for this RD texture view');
			}
			const lanes = 'rgba';
			const components = ' 01rgba';
			desc.swizzle = Array.from(lanes, (lane, i) => {
				const code = (packed >>> (3 * i)) & 7;
				return code ? components[code] : lane;
			}).join('');
			desc.usage = GPUTextureUsage.TEXTURE_BINDING;
		}
		return sampleView(tex,desc);
	}
	function overlaps(a, b) {
		if (!a || !b) return true;
		const intersects = (x, n, y, m) => x < y + m && y < x + n;
		return intersects(a.baseArrayLayer, a.arrayLayerCount, b.baseArrayLayer, b.arrayLayerCount) &&
			intersects(a.baseMipLevel, a.mipLevelCount, b.baseMipLevel, b.mipLevelCount);
	}
	function vertexBuffers(inputs, attributes) {
		const groups = new Map(), bindings = new Map(), locations = new Set(inputs);
		// One slot per attribute, so that the layout follows from the RD vertex
		// format alone. A stock mesh often uses implicit bindings for multiple
		// attributes in the same interleaved buffer. With too few slots, coalesce
		// these aliases, not merely binding IDs.
		const split = locations.size <= device.limits.maxVertexBuffers;
		for (const {location, binding, stride, instanced, offset, format, ptr, repacked, buffer} of attributes) {
			if (!locations.delete(location)) throw new Error('unexpected or repeated vertex attribute ' + location);
			const stepMode = instanced ? 'instance' : 'vertex';
			const key = split ? location : [buffer, ptr, stride, stepMode].join(':');
			// Repacked streams have already been split from their RD binding.
			if (!split && !repacked) {
				if (bindings.has(binding) && bindings.get(binding) !== key) throw new Error('inconsistent vertex binding ' + binding);
				bindings.set(binding, key);
			}
			if (!groups.has(key)) groups.set(key, {location, layout: {arrayStride: stride, stepMode, attributes: []}});
			const group = groups.get(key);
			group.layout.attributes.push({shaderLocation: location, offset, format});
		}
		if (locations.size) throw new Error('missing vertex attributes ' + [...locations].join(','));
		if (groups.size > device.limits.maxVertexBuffers) throw new Error('too many vertex buffers for WebGPU');
		for (const {layout} of groups.values()) {
			if (layout.arrayStride > device.limits.maxVertexBufferArrayStride) throw new Error('vertex stride exceeds WebGPU limit');
		}
		return [...groups.values()];
	}
	function colorPipeline(words) {
		if (!words) return null;
		// RD enum order. Dual-source blending is deliberately not advertised.
		const ops = ['add', 'subtract', 'reverse-subtract', 'min', 'max'];
		const factors = ['zero', 'one', 'src', 'one-minus-src', 'dst', 'one-minus-dst',
			'src-alpha', 'one-minus-src-alpha', 'dst-alpha', 'one-minus-dst-alpha',
			'constant', 'one-minus-constant', 'constant', 'one-minus-constant', 'src-alpha-saturated'];
		const component = (op, src, dst, alpha) => {
			if (!ops[op] || !factors[src] || !factors[dst] || (!alpha && [src, dst].some(i => i === 12 || i === 13))) {
				throw new Error('unsupported color blend operation or factor');
			}
			// WebGPU requires ONE for min/max, for which RD ignores both factors.
			return {operation: ops[op], srcFactor: op >= 3 ? 'one' : factors[src], dstFactor: op >= 3 ? 'one' : factors[dst]};
		};
		const [writeMask, blend, rgbOp, rgbSrc, rgbDst, aOp, aSrc, aDst] = words;
		return {writeMask,
			blend: blend ? {color: component(rgbOp, rgbSrc, rgbDst, false),
				alpha: component(aOp, aSrc, aDst, true)} : undefined};
	}
	function linkStages(program) {
		const stages = program.stages.map(translateNow);
		const bindings = entries(stages);
		const combined = combinedSamplerSlots(stages, bindings);
		const inputs = stages[0].metadata.vertex_locations;
		if (inputs.some(location => !Number.isInteger(location) || location < 0 ||
				location >= Math.min(32, device.limits.maxVertexAttributes)) ||
				new Set(inputs).size !== inputs.length) {
			throw new Error('unsupported vertex locations ' + inputs.join(','));
		}
		const depthLinear = new Set();
		for (const {metadata: meta} of stages) {
			for (const [depthGroup, depthBinding, samplerGroup, samplerBinding] of meta.depth_linear_clamp ?? []) {
				const key = depthGroup + ':' + depthBinding;
				if (bindings.get(key)?.kind !== 'texture_depth_2d') throw new Error('missing lowered depth binding ' + key);
				const sampler = samplerGroup + ':' + samplerBinding;
				if (bindings.has(sampler) && bindings.get(sampler).kind !== 'sampler') throw new Error('inconsistent lowered sampler ' + sampler);
				depthLinear.add(sampler);
			}
		}
		const constants = {};
		for (let i = 0; i < program.opts.length; i += 3) {
			const d = new DataView(new ArrayBuffer(4));
			d.setUint32(0, program.opts[i + 2], true);
			constants[program.opts[i]] = program.opts[i + 1] ? d.getFloat32(0, true) : program.opts[i + 2];
		}
		const [vert, frag] = program.stages.map(x => stage(x, constants));
		const groups = [[], [], [], []];
		for (const b of bindings.values()) groups[b.group].push(b);
		const layout = explicitLayouts ? explicitLayout(bindings, depthLinear) : null;
		return {vert, frag, bindings, combined, depthLinear, inputs, groups, layout, variants: []};
	}
	// Every other resource must be ready: it may flush the batch or end its pass.
	function beginCompute(pipeline, inputs, push, pushSize) {
		const pass = batch.compute();
		for (const shared of inputs) shared.used = batch.epoch;
		pass.setPipeline(pipeline);
		return {pass, constants: batch.upload({ptr: push, size: pushSize, alignment: device.limits.minUniformBufferOffsetAlignment})};
	}
	function same(a, b) {
		if (!a || a.length !== b.length) return false;
		for (let i = 0; i < a.length; i++) {
			if (a[i] !== b[i]) return false;
		}
		return true;
	}
	// A draw's vertex attributes start at this word, in records of this many words:
	// location, binding, stride, flags, offset, format, buffer offset, buffer serial.
	const streamHeader = 13, streamWords = 8;
	// The pipeline for the state of one draw. "slots" has, for each vertex buffer,
	// the stream record that names the buffer.
	function variant(program, words, decode, state) {
		// With a slot per attribute, the layout does not depend on the buffers.
		const compared = program.inputs.length <= device.limits.maxVertexBuffers ? 6 : streamWords;
		const found = program.variants.find(v => {
			if (v.words.length !== words.length || Object.keys(state).some(key => v.state[key] !== state[key])) return false;
			for (let i = streamHeader; i < words.length; i += streamWords) {
				for (let j = i; j < i + compared; j++) {
					if (v.words[j] !== words[j]) return false;
				}
			}
			return true;
		});
		if (found) return found;
		const attributes = [];
		for (let i = streamHeader; i < words.length; i += streamWords) {
			attributes.push({location: words[i], binding: words[i + 1], stride: words[i + 2],
				instanced: !!(words[i + 3] & 1), repacked: !!(words[i + 3] & 2), offset: words[i + 4],
				format: formatName(words[i + 5], decode), ptr: words[i + 6], buffer: words[i + 7]});
		}
		let vertices;
		try {
			vertices = vertexBuffers(program.inputs, attributes);
		} catch (error) {
			throw skip('unsupported translated vertex layout: ' + error.message);
		}
		const layouts = vertices.map(x => x.layout);
		const key = pipelineKey(state, layouts);
		let pipeline = program.pipeline.get(key);
		if (!pipeline) {
			// Godot has nothing else to draw here. Shadow maps, probe faces
			// and sky radiance may also be drawn only once.
			device.pushErrorScope('validation');
			pipeline = device.createRenderPipeline(pipelineDescriptor(program, state, layouts));
			device.popErrorScope().then(error => error && fail(program, 'could not compile a raster pipeline: ' + error.message), () => {});
			program.pipeline.set(key, pipeline);
			program.state = null;
		}
		const created = {state, words: words.slice(), pipeline, groups: groupsOf(program, pipeline),
			slots: vertices.map(x => streamHeader + streamWords * attributes.findIndex(a => a.location === x.location))};
		if (program.variants.length >= 16) program.variants.shift();
		program.variants.push(created);
		return created;
	}
	// Bind groups of each RD uniform set, by layout. They last as long as the set,
	// unless a resource of the set moves.
	const uniformSets = new Map();
	// "bind" starts with the serial, first word and end of each of the four sets.
	// Their records are binding, kind, resource, size (or the flags of a view).
	function bindGroup(program, layout, group, bind, target, targetRange, depth) {
		const serial = bind[3 * group];
		const records = bind.subarray(bind[3 * group + 1], bind[3 * group + 2]);
		let cache = uniformSets.get(serial);
		if (!cache) uniformSets.set(serial, cache = new WeakMap());
		let set = cache.get(layout);
		if (!set || !same(set.records, records) ||
				set.textures.some(([id, source]) => (images.slice?.(id) ?? images.get(id)) !== source) ||
				set.storage.some(([id, buffer]) => geometry.read(id) !== buffer) ||
				set.shared.some(([id, shared]) => geometry.shared(id) !== shared)) {
			set = createSet(program, layout, group, records);
			cache.set(layout, set);
		} else {
			for (const refresh of set.refresh) refresh();
		}
		if (set.target !== target || set.depth !== depth) {
			for (const [, source] of set.textures) {
				const texture = source.texture ?? source;
				if ((texture === (target?.texture ?? target) && overlaps(source.range, targetRange)) || texture === depth) {
					throw skip('Cannot sample an overlapping raster attachment in set ' + group);
				}
			}
			set.target = target;
			set.depth = depth;
		}
		return set;
	}
	function createSet(program, layout, group, records) {
		const bound = new Map();
		for (let i = 0; i < records.length; i += 4) bound.set(records[i], records.subarray(i + 1, i + 4));
		for (const key of program.depthLinear) {
			if (!key.startsWith(group + ':')) continue;
			const x = bound.get(Number(key.split(':')[1]));
			if (!x || x[0] !== 4 || !depthLinearSamplers.has(x[1])) {
				throw new Error('unsupported sampler for four-tap depth filtering at ' + key);
			}
		}
		const set = {records: records.slice(), entries: [], textures: [], storage: [], shared: [], refresh: []};
		let push = false;
		for (const {binding, kind} of program.groups[group]) {
			const key = group + ':' + binding;
			if (kind === 'push') {
				if (key !== '3:120') throw new Error('unexpected push constant binding ' + key);
				push = true;
				continue;
			}
			const x = bound.get(binding);
			if (!x) throw new Error('Missing stock Mobile binding ' + key + ' ' + kind);
			const [type, id, size] = x;
			let resource;
			if (type === 6 && (kind === 'uniform' || kind === 'storage, read')) {
				const shared = geometry.shared(id);
				if (!shared || shared.buffer.size < size) throw skip('missing buffer at ' + key);
				set.shared.push([id, shared]);
				resource = {buffer: shared.buffer, size};
			} else if (type === 5 && kind === 'storage, read') {
				const buffer = geometry.read(id);
				if (!buffer || buffer.size < size) throw skip('missing GPU-owned buffer at ' + key);
				set.storage.push([id, buffer]);
				resource = {buffer, size};
			} else if (type === 3 && kind.startsWith('texture_') && !kind.startsWith('texture_storage_')) {
				const slice = images.slice?.(id);
				const tex = slice?.texture ?? images.get(id);
				if (!tex) throw new Error('Texture was not realized at ' + key);
				set.textures.push([id, slice ?? tex]);
				resource = textureResource(program, key, kind, tex, slice, size, set.refresh);
			} else if (type === 4 && kind.startsWith('sampler')) {
				resource = samplers.get(id);
				if (!resource) throw new Error('Missing GPU sampler ' + key);
			} else throw new Error('Unsupported translated Mobile resource ' + key);
			set.entries.push({binding, resource});
		}
		if (!push) {
			set.group = layout.layout && device.createBindGroup({layout: layout.layout, entries: set.entries});
		} else if (layout.dynamicPush) {
			set.groups = new WeakMap(); // By upload page.
		} else {
			set.staged = true;
		}
		return set;
	}
	function textureResource(program, key, kind, tex, slice, flags, refresh) {
		const sampler = program.combined.get(key);
		if (program.bindings.has(key.split(':')[0] + ':' + sampler) && ['r32float', 'rg32float', 'rgba32float'].includes(tex.format) &&
				!device.features.has('float32-filterable')) {
			throw new Error('filterable float32 required for combined sampler at ' + key);
		}
		if (kind === 'texture_depth_2d') {
			if (tex.dimension !== '2d' || tex.depthOrArrayLayers !== 1 || tex.mipLevelCount !== 1 ||
					!['depth16unorm', 'depth32float'].includes(tex.format)) {
				throw new Error('unsupported sampleable depth view at ' + key);
			}
			return tex.createView({...slice?.range, dimension: '2d', aspect: 'depth-only'});
		}
		if (tex.format.startsWith('depth')) {
			// Mobile's screen-depth descriptor is a float texture:
			// normally a back-depth R32F resolve, or stock D16 when
			// no back-depth exists. Vulkan permits both views, but
			// a WebGPU color binding cannot accept a depth texture.
			const view = key === '1:9' && kind === 'texture_2d<f32>' && !slice && !flags && images.screenDepthView?.(tex);
			if (!view) throw skip('Unsupported depth resource for a float raster binding at ' + key);
			refresh.push(() => images.screenDepthView(tex));
			return view;
		}
		const dimension = kind.includes('_2d_array') ? '2d-array' : kind.includes('_cube_array') ? 'cube-array' :
			kind.includes('_cube') ? 'cube' : kind.includes('_3d') ? '3d' : '2d';
		// An sRGB view of BC3 is a copy that follows its texture.
		if (flags & 1 && tex.format.startsWith('bc3-')) refresh.push(() => sampledView(tex, dimension, flags, slice?.range));
		return sampledView(tex, dimension, flags, slice?.range);
	}
	function create(shader, vert, frag, opts, canvas, sceneColor = null, subpass = false) {
		let color;
		try {
			if (canvas && sceneColor) throw new Error('conflicting color attachment state');
			color = colorPipeline(canvas ?? sceneColor);
		} catch (error) {
			console.warn('WebGPU mini: unsupported translated ' + (canvas ? 'Canvas' : 'Mobile') + ' shader: ' + error.message);
			return 0;
		}
		const stages = [acquireStage(shader, vert, true, canvas, false)];
		if (frag.byteLength) stages.push(acquireStage(shader, frag, false, canvas, subpass));
		const id = next++;
		programs.set(id, {id, stages, opts: opts.slice(), color, canvas: !!canvas, pipeline: new Map()});
		return id;
	}
	return {
		vertexLayoutABI: 4,
		supportsDepthOnly: !!depthOnly,
		supportsColorMSAA4: true,
		supportsCanvas: true,
		supportsSceneColor: true,
		supportsSubpassColor: true,
		supportsTextureSlices: true,
		supportsSceneDepthViews: true,
		supportsGeometryCompute: !!geometry,
		supportsParticles: !!particleLowerer && !!geometry?.storage &&
			navigator.gpu.wgslLanguageFeatures?.has('uniform_buffer_standard_layout') === true,
		compileParticle(bytes, copy) {
			try {
				if (!copy) {
					const ptr = particleLowerer._malloc(bytes.byteLength);
					if (!ptr) throw new Error('particle optimizer allocation failed');
					try {
						particleLowerer.HEAPU8.set(bytes, ptr);
						const count = particleLowerer._lower_particle_descriptors(ptr, bytes.byteLength / 4);
						if (!count) throw new Error(particleLowerer.UTF8ToString(particleLowerer._lowering_error()));
						const start = particleLowerer._lowering_result();
						bytes = particleLowerer.HEAPU8.subarray(start, start + 4 * count);
					} finally {
						particleLowerer._free(ptr);
					}
				}
				const translated = globalThis.miniTranslateStage(compiler, bytes, copy ? 4 : 0);
				const bindings = entries([translated]);
				if (translated.metadata.overrides.length ||
						!/@workgroup_size\s*\(\s*64\s*,\s*1\s*,\s*1\s*\)/.test(translated.code) ||
						bindings.get('3:120')?.kind !== 'push' ||
						(!copy && bindings.get('1:1')?.kind !== 'storage, read_write') ||
						(copy && (bindings.get('0:1')?.kind !== 'storage, read' ||
								bindings.get('0:2')?.kind !== 'storage, read_write'))) {
					throw new Error('unexpected stock particle compute layout');
				}
				const comb = combinedSamplerSlots([translated], bindings);
				const pipeline = device.createComputePipeline({
					label: copy ? 'RD particle instance copy' : 'RD particle process',
					layout: 'auto', compute: {module: device.createShaderModule({code: translated.code})},
				});
				const id = next++;
				programs.set(id, {particle: pipeline, bindings, combined: comb});
				return id;
			} catch (error) {
				console.warn('WebGPU mini: unsupported particle stage: ' + error.message);
				return 0;
			}
		},
		particleAccess(id, group, binding) {
			const kind = programs.get(id).bindings.get(group + ':' + binding)?.kind;
			return !kind ? 0 : kind === 'storage, read_write' ? 2 : 1;
		},
		dispatchParticle(id, groups, push, pushSize, packed) {
			try {
				const program = programs.get(id);
				const pipeline = program.particle;
				const records = new Map();
				for (let i = 0; i < packed.length; i += 6) records.set(packed[i] + ':' + packed[i+1], packed.subarray(i+2, i+6));
				const sets = [[], [], [], []];
				const inputs = [];
				for (const [key, b] of program.bindings) {
					const x = records.get(key);
					let resource;
					if (b.kind === 'push' && key === '3:120') {
						continue;
					} else if (!x) {
						throw new Error('missing particle resource ' + key);
					} else if (x[0] === 6 && (b.kind === 'uniform' || b.kind === 'storage, read')) {
						const shared = geometry.shared(x[1]);
						inputs.push(shared);
						resource = {buffer: shared.buffer, size: x[2]};
					} else if (x[0] === 5 && b.kind.startsWith('storage, read')) {
						resource = {buffer: geometry.storage(x[1], x[2], x[3])};
					} else if (x[0] === 3 && ['texture_2d<f32>', 'texture_3d<f32>'].includes(b.kind)) {
						const slice = images.slice?.(x[1]);
						const tex = slice?.texture ?? images.get(x[1]);
						const dimension = b.kind.includes('3d') ? '3d' : '2d';
						if (!tex || tex.dimension !== dimension || tex.format.startsWith('depth') ||
								(tex.format.endsWith('32float') && !device.features.has('float32-filterable'))) {
							throw new Error('unsupported particle texture ' + key);
						}
						resource = sampledView(tex, dimension, x[2], slice?.range);
					} else if (x[0] === 4 && b.kind === 'sampler') {
						resource = samplers.get(x[1]);
					}
					if (!resource) throw new Error('unsupported particle resource ' + key + ' (' + b.kind + ')');
					sets[b.group].push({binding: b.binding, resource});
				}
				const {pass, constants} = beginCompute(pipeline, inputs, push, pushSize);
				sets[3].push({binding: 120, resource: constants});
				sets.forEach((entries, group) => {
					if (entries.length) pass.setBindGroup(group, device.createBindGroup({layout: pipeline.getBindGroupLayout(group), entries}));
				});
				pass.dispatchWorkgroups(groups, 1, 1);
				return 1;
			} catch (error) {
				const message = 'unsupported particle dispatch: ' + error.message;
				if (!layoutWarnings.has(message)) {
					layoutWarnings.add(message);
					console.warn('WebGPU mini: ' + message);
				}
				return 0;
			}
		},
		compileGeometry(bytes) {
			try {
				const source = globalThis.miniTranslateStage(compiler, bytes, 0);
				const expected = new Map(geometryInputs.map(([g, b]) => [g + ':' + b, 'storage, read']));
				expected.set('0:1', 'storage, read_write');
				expected.set('3:120', 'push');
				if (!/@workgroup_size\s*\(\s*64\s*,\s*1\s*,\s*1\s*\)/.test(source.code) ||
						source.metadata.bindings.some(([g, b, kind]) => {
					const key = g + ':' + b;
					return expected.get(key) !== kind || !expected.delete(key);
				}) || expected.size || source.metadata.overrides.length) {
					throw new Error('unexpected stock skeleton resource layout');
				}
				const layouts = [0, 1, 2, 3].map(group => device.createBindGroupLayout({entries: source.metadata.bindings
					.filter(([g]) => g === group).map(([, binding, kind]) => ({binding, visibility: GPUShaderStage.COMPUTE, buffer:
						kind === 'push' ? {type: 'uniform', hasDynamicOffset: true, minBindingSize: 96} :
							{type: kind === 'storage, read' ? 'read-only-storage' : 'storage'}}))}));
				const pipeline = device.createComputePipeline({
					label: 'RD skeleton geometry', layout: device.createPipelineLayout({bindGroupLayouts: layouts}), compute: {module: device.createShaderModule({code: source.code})},
				});
				const id = next++;
				programs.set(id, {geometryPipeline: pipeline, layouts, outputs: new WeakMap(), pushes: new WeakMap()});
				return id;
			} catch (error) {
				console.warn('WebGPU mini: unsupported skeleton shader: ' + error.message);
				return 0;
			}
		},
		dispatchGeometry(id, groups, dst, size, push, sources) {
			try {
				const {geometryPipeline, layouts, outputs, pushes} = programs.get(id);
				const out = geometry.written(dst, size);
				const inputs = geometryInputs.map((_, i) => geometry.shared(sources[2 * i]));
				let cached = outputs.get(out);
				if (!cached || inputs.some((shared, i) => shared.buffer !== cached.buffers[i] || sources[2 * i + 1] !== cached.sizes[i])) {
					const entries = [[{binding: 1, resource: {buffer: out}}], [], []];
					cached = {buffers: inputs.map(shared => shared.buffer), sizes: inputs.map((_, i) => sources[2 * i + 1])};
					geometryInputs.forEach(([group, binding], i) => {
						entries[group].push({binding, resource: {buffer: cached.buffers[i], size: cached.sizes[i]}});
					});
					cached.groups = entries.map((bindings, i) => device.createBindGroup({layout: layouts[i], entries: bindings}));
					outputs.set(out, cached);
				}
				const {pass, constants} = beginCompute(geometryPipeline, inputs, push, 96);
				let pushGroup = pushes.get(constants.buffer);
				if (!pushGroup) {
					pushGroup = device.createBindGroup({layout: layouts[3], entries: [{binding: 120, resource: {buffer: constants.buffer, size: 96}}]});
					pushes.set(constants.buffer, pushGroup);
				}
				cached.groups.forEach((group, i) => pass.setBindGroup(i, group));
				pass.setBindGroup(3, pushGroup, [constants.offset]);
				pass.dispatchWorkgroups(groups, 1, 1);
				return 1;
			} catch (error) {
				console.warn('WebGPU mini: unsupported skeleton dispatch: ' + error.message);
				return 0;
			}
		},
		compile(...args) {
			const id = create(...args);
			return id && link(programs.get(id)) ? id : 0;
		},
		// Like compile(), but do the work ahead of the first draw. The target holds
		// all that a draw would add to the pipeline key.
		prepare(shader, vert, frag, opts, sceneColor, subpass, target) {
			const id = create(shader, vert, frag, opts, null, sceneColor, subpass);
			if (!id) return 0;
			const program = programs.get(id);
			Object.assign(program, {target, state: 'general'});
			if (loading) {
				// The page gets no Worker message until the engine has loaded.
				// Compile meanwhile: the empty submit sends the request now.
				try { program.stages.forEach(translateNow); } catch { /* prepare() reports it. */ }
				prepare(program);
				device.queue.submit([]);
			} else if (program.stages.some(x => !x.result && !x.error)) {
				prepare(program);
			} else {
				// Godot can still ask for it in the background.
				queueMicrotask(() => prepare(program));
			}
			return id;
		},
		// Godot asks only about a pipeline that it can replace with a general one.
		ready(id) {
			const program = programs.get(id);
			if (program.state) program.state = 'specialized';
			return !program.state && !program.failed;
		},
		// True until the pipelines that the first frame waits for are done.
		get loading() {
			loading &&= [...programs.values()].some(x => x.state === 'general');
			return loading;
		},
		link(id) { return link(programs.get(id)); },
		streams(id) {
			return programs.get(id).inputs.reduce((mask, location) => mask | (1 << location), 0);
		},
		needs(id, group, binding) {
			const program = programs.get(id), key = group + ':' + binding;
			return program.bindings.has(key) || program.depthLinear.has(key);
		},
		combinedSampler(id, group, binding) {
			return programs.get(id).combined.get(group + ':' + binding) ?? -1;
		},
		// Releases the bind groups of a freed RD uniform set.
		freeSet(serial) { uniformSets.delete(serial); },
		free(id) {
			const program = programs.get(id);
			program.state = null;
			programs.delete(id);
			for (const entry of program.stages) {
				if (!--entry.uses) translations.delete(entry.key);
			}
		},
		draw(id, dst, depthID, w, h, color, depthPtr, compare, write, bind, words, push, raster, shortDepth, rects, blendConstant, decode) {
			const program = programs.get(id);
			if (program.failed) return 0;
			const canvas = !!words[10];
			const sampleCount = words[9];
			const colorFormat = canvas ? formatName(words[10], decode) : 'rgb10a2unorm';
			const targetSlice = images.slice?.(dst);
			const target = targetSlice?.texture ?? (dst ? image(dst, w, h, 1, colorFormat, 1, false, sampleCount) : null);
			const targetRange = targetSlice?.range ?? baseAttachmentRange;
			if (targetSlice && (target.format !== colorFormat || target.sampleCount !== sampleCount ||
					Math.max(1, target.width >> targetRange.baseMipLevel) !== w ||
					Math.max(1, target.height >> targetRange.baseMipLevel) !== h)) {
				warnOnce('Color raster view does not match its backing subresource');
				return 0;
			}
			const sceneDepthFormat = words[12] ? 'depth32float' : 'depth24plus-stencil8';
			const depth = !depthID ? null : target ? image(depthID, w, h, 1, sceneDepthFormat, 1, false, sampleCount) : depthOnly.image(depthID, w, h, shortDepth);
			if (depth && target && (depth.format !== sceneDepthFormat || depth.width !== w ||
					depth.height !== h || depth.sampleCount !== sampleCount)) {
				warnOnce('Scene depth does not match its render pass');
				return 0;
			}
			try {
				if (canvas !== program.canvas || (!target && !depth)) throw new Error('incompatible raster attachment route');
				const {pipeline, groups, slots} = variant(program, words, decode,
					{colorFormat: target ? colorFormat : undefined, depthFormat: depth?.format, samples: sampleCount, compare, write,
						raster: raster | stripBits(raster, words)});
				// A sampled view may record a lazy texture copy. Resolve all
				// resources before opening a pass or taking an upload span.
				const sets = groups.map((layout, i) => bindGroup(program, layout, i, bind, targetSlice ?? target, targetRange, depth));
				const vertices = slots.map(first => geometry.vertex(words[first + 7]));
				const index = words[1] ? geometry.vertex(words[1]) : null;
				if (vertices.includes(undefined) || index === undefined) throw skip('missing geometry buffer');
				const usesPush = groups.some(x => x.dynamicPush) || sets.some(x => x.staged);
				const pushRange = {ptr: push, size: 128, alignment: device.limits.minUniformBufferOffsetAlignment};
				const {pass, state} = batch.begin(targetSlice ?? target, depth, colorFormat, !!(color || depthPtr), usesPush ? [pushRange] : [], () => ({
					colorAttachments:target ? [{view:target.createView({...targetRange, format: colorFormat, dimension: '2d'}),
						loadOp:color?'clear':'load',storeOp:'store',clearValue:color ?? undefined}] : [],
					depthStencilAttachment:depth ? (target ? sceneDepth(depth,depthPtr) : depthOnly.attachment(depth)) : undefined,
				}));
				state.sets ??= [];
				state.vertices ??= [];
				state.offsets ??= [];
				if (state.pipeline !== pipeline) pass.setPipeline(state.pipeline = pipeline);
				if ((!target || canvas) && !same(state.rects, rects)) {
					depthOnly.setRects(pass, rects);
					state.rects = rects.slice();
				}
				if (program.color?.blend && !same(state.blend, blendConstant)) {
					pass.setBlendConstant(blendConstant);
					state.blend = blendConstant.slice();
				}
				const pushed = usesPush ? batch.upload(pushRange) : null;
				sets.forEach((set, i) => {
					if (!pushed || !(groups[i].dynamicPush || set.staged)) {
						if (state.sets[i] === set) return;
						pass.setBindGroup(i, set.group);
					} else if (set.staged) {
						// An 'auto' layout has no dynamic offset.
						pass.setBindGroup(i, device.createBindGroup({layout: groups[i].layout,
							entries: [...set.entries, {binding: 120, resource: pushed}]}));
					} else {
						let group = set.groups.get(pushed.buffer);
						if (!group) {
							group = device.createBindGroup({layout: groups[i].layout,
								entries: [...set.entries, {binding: 120, resource: {buffer: pushed.buffer, size: 128}}]});
							set.groups.set(pushed.buffer, group);
						}
						pass.setBindGroup(i, group, [pushed.offset]);
					}
					if (state.sets[i] === set) return;
					state.sets[i] = set;
					for (const [, shared] of set.shared) shared.used = batch.epoch;
				});
				slots.forEach((first, slot) => {
					const source = vertices[slot], offset = words[first + 6];
					if (state.vertices[slot] === source && state.offsets[slot] === offset) return;
					pass.setVertexBuffer(slot, source.buffer, offset);
					source.used = batch.epoch;
					state.vertices[slot] = source;
					state.offsets[slot] = offset;
				});
				if (index) {
					if (state.index !== index || state.indexOffset !== words[2] || state.wide !== words[3]) {
						pass.setIndexBuffer(index.buffer, words[3] ? 'uint32' : 'uint16', words[2]);
						index.used = batch.epoch;
						state.index = index;
						state.indexOffset = words[2];
						state.wide = words[3];
					}
					pass.drawIndexed(words[4], words[7], words[5], words[6] | 0, words[8]);
				} else {
					pass.draw(words[4], words[7], words[5], words[8]);
				}
				return 1;
			} catch (error) {
				if (error.skip) {
					warnOnce(error.message);
					return 0;
				}
				program.failed = true;
				console.warn('WebGPU mini: unsupported translated ' + (canvas ? 'Canvas' : 'Mobile') + ' draw: ' + error.message);
				return 0;
			}
		},
	};
};
