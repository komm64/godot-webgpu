// SPDX-License-Identifier: MIT
// Narrow opaque Mobile color and shadow passes: use the stock stage binaries
// and RenderingDevice bindings rather than mirroring material uniforms in WGSL.
globalThis.createMiniSpatial = async (device, image, upload, _render, sceneDepth, images, samplers, depthLinearSamplers, depthOnly) => {
	const compiler = await createMiniCross();
	const programs = new Map();
	const layoutWarnings = new Set();
	let next = 1;
	const compares = ['never', 'less', 'equal', 'less-equal', 'greater', 'not-equal', 'greater-equal', 'always'];

	function translate(bytes) {
		const ptr = compiler._malloc(bytes.byteLength);
		if (!ptr) throw new Error('could not allocate the shader');
		try {
			compiler.HEAPU8.set(bytes, ptr);
			const q = compiler._translate_mobile(ptr, bytes.byteLength / 4);
			if (!q) throw new Error(compiler.UTF8ToString(compiler._translation_error()));
			return {code:compiler.UTF8ToString(q),metadata:JSON.parse(compiler.UTF8ToString(compiler._translation_manifest()))};
		} finally { compiler._free(ptr); }
	}
	function stage(stageResult, constants) {
		const used = new Set(stageResult.metadata.overrides);
		return {module: device.createShaderModule({code: stageResult.code}),
			constants: Object.fromEntries(Object.entries(constants).filter(([id]) => used.has(Number(id))))};
	}
	function entries(stages) {
		const out = new Map();
		for (const stageResult of stages) {
			for (const [group, binding, kind] of stageResult.metadata.bindings) {
				const key = group + ':' + binding;
				const prior = out.get(key);
				if (group > 3 || (prior && prior.kind !== kind)) throw new Error('inconsistent shader binding ' + key);
				if (kind.startsWith('texture_depth') && kind !== 'texture_depth_2d') {
					throw new Error('only single-layer depth textures are supported');
				}
				out.set(key, {group, binding, kind});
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
						bindings.get(group + ':' + sampler)?.kind !== 'sampler' ||
						sampler >= device.limits.maxBindingsPerBindGroup ||
						(prior !== undefined && prior !== sampler)) {
					throw new Error('inconsistent split combined sampler at ' + key);
				}
				slots.set(key, sampler);
			}
		}
		return slots;
	}
	function vertexBuffers(inputs, attributes) {
		const groups = new Map(), bindings = new Map(), locations = new Set(inputs);
		// A stock mesh often uses implicit bindings for multiple attributes in
		// the same interleaved buffer. Coalesce aliases, not merely binding IDs.
		for (const {location, binding, stride, instanced, offset, format, ptr, size, repacked} of attributes) {
			if (!locations.delete(location)) throw new Error('unexpected or repeated vertex attribute ' + location);
			const stepMode = instanced ? 'instance' : 'vertex';
			const key = [ptr, stride, stepMode].join(':');
			// Repacked streams have already been split from their RD binding.
			if (!repacked) {
				if (bindings.has(binding) && bindings.get(binding) !== key) throw new Error('inconsistent vertex binding ' + binding);
				bindings.set(binding, key);
			}
			if (!groups.has(key)) groups.set(key, {ptr, size, layout: {arrayStride: stride, stepMode, attributes: []}});
			const group = groups.get(key);
			group.size = Math.max(size, group.size);
			group.layout.attributes.push({shaderLocation: location, offset, format});
		}
		if (locations.size) throw new Error('missing vertex attributes ' + [...locations].join(','));
		if (groups.size > device.limits.maxVertexBuffers) throw new Error('too many vertex buffers for WebGPU');
		for (const {layout} of groups.values()) {
			if (layout.arrayStride > device.limits.maxVertexBufferArrayStride) throw new Error('vertex stride exceeds WebGPU limit');
		}
		return [...groups.values()];
	}
	return {
		vertexLayoutABI: 2,
		supportsDepthOnly: !!depthOnly,
		supportsColorMSAA4: true,
		compile(vert, frag, opts) {
			try {
				const v = translate(vert), f = frag.byteLength ? translate(frag) : null;
				const stages = f ? [v, f] : [v];
				const bindings = entries(stages);
				const combined = combinedSamplerSlots(stages, bindings);
				const inputs = v.metadata.vertex_locations;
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
				for (let i = 0; i < opts.length; i += 3) {
					const d = new DataView(new ArrayBuffer(4));
					d.setUint32(0, opts[i + 2], true);
					constants[opts[i]] = opts[i + 1] ? d.getFloat32(0, true) : opts[i + 2];
				}
				const id = next++;
				programs.set(id, {vert: stage(v, constants), frag: f ? stage(f, constants) : undefined, bindings, combined, depthLinear, inputs, pipeline: new Map()});
				return id;
			} catch (error) {
				console.warn('WebGPU mini: unsupported translated Mobile shader: ' + error.message);
				return 0;
			}
		},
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
		free(id) { programs.delete(id); },
		draw(id, dst, depthID, w, h, color, depthPtr, compare, write, packed, streams, push, raster, shortDepth, rects, sampleCount = 1) {
			const program = programs.get(id);
			if (program.failed) return 0;
			let vertices;
			try {
				vertices = vertexBuffers(program.inputs, streams.attributes);
			} catch (error) {
				if (!layoutWarnings.has(error.message)) {
					layoutWarnings.add(error.message);
					console.warn('WebGPU mini: unsupported translated Mobile vertex layout: ' + error.message);
				}
				return 0;
			}
			const target = dst ? image(dst, w, h, 1, 'rgb10a2unorm', 1, false, sampleCount) : null;
			const depth = target ? image(depthID, w, h, 1, 'depth24plus-stencil8', 1, false, sampleCount) : depthOnly.image(depthID, w, h, shortDepth);
			const bound=new Map();
			for(let i=0;i<packed.length;i+=5)bound.set(packed[i]+':'+packed[i+1],packed.subarray(i+2,i+5));
			const layoutSets=[[],[],[],[]], buffers=[];
			function buffer(ptr,size,usage) {
				const q=upload(ptr,size,usage);
				buffers.push(q);
				return q;
			}
			try {
				const layouts = vertices.map(v => v.layout);
				const key = JSON.stringify([target?.format, depth.format, sampleCount, compare, write, raster, layouts]);
				if (!program.pipeline.has(key)) {
					program.pipeline.set(key, device.createRenderPipeline({
						layout: 'auto',
						multisample: {count: sampleCount},
						primitive: {cullMode: ['none', 'front', 'back'][raster & 3], frontFace: raster & 4 ? 'ccw' : 'cw'},
						vertex: {...program.vert, buffers: layouts},
						// A depth-only fragment stage can still discard fragments.
						fragment: program.frag && {...program.frag, targets: target ? [{format: target.format}] : []},
						depthStencil: {format: depth.format, depthCompare: compares[compare], depthWriteEnabled: !!write},
					}));
				}
				const pipeline = program.pipeline.get(key);
				for (const key of program.depthLinear.keys()) {
					const x = bound.get(key);
					if (!x || x[0] !== 4 || !depthLinearSamplers.has(x[1])) {
						throw new Error('unsupported sampler for four-tap depth filtering at ' + key);
					}
				}
				for(const [key,b] of program.bindings){
					const x=bound.get(key);
					let resource;
					if(b.kind==='push' && key==='3:120')resource={buffer:buffer(push,128,GPUBufferUsage.UNIFORM)};
					else if (!x)throw new Error('Missing stock Mobile binding '+key+' '+b.kind);
					else if ((x[0]===1 && b.kind==='uniform') || (x[0]===2 && b.kind==='storage, read')) resource={buffer:buffer(x[1],x[2],x[0]===1?GPUBufferUsage.UNIFORM:GPUBufferUsage.STORAGE)};
					else if (x[0]===3 && b.kind.startsWith('texture_') && !b.kind.startsWith('texture_storage_')) {
						const tex=images.get(x[1]);
						if(!tex)throw new Error('Texture was not realized at '+key);
						if (program.combined.has(key) && ['r32float', 'rg32float', 'rgba32float'].includes(tex.format) &&
								!device.features.has('float32-filterable')) {
							throw new Error('filterable float32 required for combined sampler at ' + key);
						}
						const dimension=b.kind.includes('_2d_array')?'2d-array':b.kind.includes('_cube_array')?'cube-array':b.kind.includes('_cube')?'cube':b.kind.includes('_3d')?'3d':'2d';
						if (b.kind === 'texture_depth_2d') {
							if (tex.dimension !== '2d' || tex.depthOrArrayLayers !== 1 || tex.mipLevelCount !== 1 ||
									!['depth16unorm', 'depth32float'].includes(tex.format)) {
								throw new Error('unsupported sampleable depth view at ' + key);
							}
							resource = tex.createView({dimension: '2d', aspect: 'depth-only'});
						} else {
							resource=tex.createView({dimension,format:x[2] ? "rgba8unorm-srgb" : undefined});
						}
					} else if(x[0]===4 && b.kind.startsWith('sampler')) {
						resource=samplers.get(x[1]);
						if(!resource)throw new Error('Missing GPU sampler '+key);
					} else throw new Error('Unsupported translated Mobile resource '+key);
					layoutSets[b.group].push({binding:b.binding,resource});
				}
				const encoder=device.createCommandEncoder();
				const pass=encoder.beginRenderPass({
					colorAttachments:target ? [{view:target.createView({mipLevelCount:1}),loadOp:color?'clear':'load',storeOp:'store',clearValue:color ?? undefined}] : [],
					depthStencilAttachment:target ? sceneDepth(depth,depthPtr) : depthOnly.attachment(depth),
				});
				pass.setPipeline(pipeline);
				if (!target) depthOnly.setRects(pass, rects);
				for(let i=0;i<4;i++){
					const resources=layoutSets[i];
					if(resources.length)pass.setBindGroup(i,device.createBindGroup({layout:pipeline.getBindGroupLayout(i),entries:resources}));
				}
				vertices.forEach(({ptr, size}, slot) => pass.setVertexBuffer(slot, buffer(ptr, size, GPUBufferUsage.VERTEX)));
				if (streams.index) {
					const {ptr, size, wide} = streams.index;
					pass.setIndexBuffer(buffer(ptr, size, GPUBufferUsage.INDEX), wide ? 'uint32' : 'uint16');
					pass.drawIndexed(streams.count, streams.instanceCount ?? 1, streams.first, streams.base, streams.firstInstance ?? 0);
				} else {
					pass.draw(streams.count, streams.instanceCount ?? 1, streams.first, streams.firstInstance ?? 0);
				}
				pass.end();
				device.queue.submit([encoder.finish()]);
				return 1;
			} catch (error) {
				program.failed = true;
				console.warn('WebGPU mini: unsupported translated Mobile draw: ' + error.message);
				return 0;
			} finally {
				for (const q of buffers) q.destroy();
			}
		},
	};
};
