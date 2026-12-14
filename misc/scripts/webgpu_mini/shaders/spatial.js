// SPDX-License-Identifier: MIT
// Prototype for the narrow opaque Mobile path: use the stock stage binaries
// and ResourceDevice bindings, rather than mirroring material uniforms in WGSL.
globalThis.createMiniSpatial = async (device, image, upload, _render, sceneDepth, images, samplers) => {
	const compiler = await createMiniCross();
	const programs = new Map();
	let next = 1;
	const compares = ['never', 'less', 'equal', 'less-equal', 'greater', 'not-equal', 'greater-equal', 'always'];

	function translate(bytes) {
		const ptr = compiler._malloc(bytes.byteLength);
		if (!ptr) throw new Error('could not allocate the shader');
		try {
			compiler.HEAPU8.set(bytes, ptr);
			const q = compiler._translate(ptr, bytes.byteLength / 4);
			if (!q) throw new Error(compiler.UTF8ToString(compiler._translation_error()));
			return {code:compiler.UTF8ToString(q),metadata:JSON.parse(compiler.UTF8ToString(compiler._translation_manifest()))};
		} finally { compiler._free(ptr); }
	}
	function stage(stageResult, constants) {
		const used = new Set(stageResult.metadata.overrides);
		return {module: device.createShaderModule({code: stageResult.code}),
			constants: Object.fromEntries(Object.entries(constants).filter(([id]) => used.has(Number(id))))};
	}
	function entries(vert, frag) {
		const out = new Map();
		for (const stageResult of [vert, frag]) {
			for (const [group, binding, kind] of stageResult.metadata.bindings) {
				const key = group + ':' + binding;
				const prior = out.get(key);
				if (group > 3 || (prior && prior.kind !== kind)) throw new Error('inconsistent shader binding ' + key);
				if (kind.startsWith('texture_depth') || kind === 'sampler_comparison') {
					throw new Error('sampled depth requires explicit filtering and view semantics');
				}
				out.set(key, {group, binding, kind});
			}
		}
		return out;
	}
	return {
		compile(vert, frag, opts) {
			try {
				const v = translate(vert), f = translate(frag);
				const bindings = entries(v, f);
				const constants = {};
				for (let i = 0; i < opts.length; i += 3) {
					const d = new DataView(new ArrayBuffer(4));
					d.setUint32(0, opts[i + 2], true);
					constants[opts[i]] = opts[i + 1] ? d.getFloat32(0, true) : opts[i + 2];
				}
				const id = next++;
				programs.set(id, {vert: stage(v, constants), frag: stage(f, constants), bindings, pipeline: new Map()});
				return id;
			} catch (error) {
				console.warn('WebGPU mini: unsupported translated Mobile shader: ' + error.message);
				return 0;
			}
		},
		needs(id, group, binding) {
			return programs.get(id).bindings.has(group+':'+binding);
		},
		free(id) { programs.delete(id); },
		draw(id, dst, depthID, w, h, color, depthPtr, compare, write, packed, streams, push, raster) {
			const program = programs.get(id);
			if (program.failed) return 0;
			const target = image(dst,w,h,1,'rgb10a2unorm');
			const depth = image(depthID,w,h,1,'depth24plus-stencil8');
			const stride = [streams[2], streams[5], streams[8]];
			const formats = ['float32x3','unorm16x4','float32x2'];
			const locations = [0,1,4];
			const key = [compare,write,raster,...stride].join(',');
			if (!program.pipeline.has(key)) {
				program.pipeline.set(key,device.createRenderPipeline({
					layout:'auto', primitive:{cullMode:['none','front','back'][raster & 3],frontFace:raster & 4 ? 'ccw' : 'cw'},
					vertex: {...program.vert,buffers:stride.map((arrayStride,i)=>({arrayStride,attributes:[{format:formats[i],offset:0,shaderLocation:locations[i]}]}))},
					fragment: {...program.frag,targets:[{format:target.format}]},
					depthStencil:{format:depth.format,depthCompare:compares[compare],depthWriteEnabled:!!write},
				}));
			}
			const pipeline=program.pipeline.get(key);
			const bound=new Map();
			for(let i=0;i<packed.length;i+=5)bound.set(packed[i]+':'+packed[i+1],packed.subarray(i+2,i+5));
			const layoutSets=[[],[],[],[]], buffers=[];
			function buffer(ptr,size,usage) {
				const q=upload(ptr,size,usage);
				buffers.push(q);
				return q;
			}
			try {
				for(const [key,b] of program.bindings){
					const x=bound.get(key);
					let resource;
					if(b.kind==='push' && key==='3:120')resource={buffer:buffer(push,128,GPUBufferUsage.UNIFORM)};
					else if (!x)throw new Error('Missing stock Mobile binding '+key+' '+b.kind);
					else if ((x[0]===1 && b.kind==='uniform') || (x[0]===2 && b.kind==='storage, read')) resource={buffer:buffer(x[1],x[2],x[0]===1?GPUBufferUsage.UNIFORM:GPUBufferUsage.STORAGE)};
					else if (x[0]===3 && b.kind.startsWith('texture_') && !b.kind.startsWith('texture_storage_')) {
						const tex=images.get(x[1]);
						if(!tex)throw new Error('Texture was not realized at '+key);
						const dimension=b.kind.includes('_2d_array')?'2d-array':b.kind.includes('_cube_array')?'cube-array':b.kind.includes('_cube')?'cube':b.kind.includes('_3d')?'3d':'2d';
						resource=tex.createView({dimension,format:x[2] ? "rgba8unorm-srgb" : undefined});
					} else if(x[0]===4 && b.kind.startsWith('sampler')) {
						resource=samplers.get(x[1]);
						if(!resource)throw new Error('Missing GPU sampler '+key);
					} else throw new Error('Unsupported translated Mobile resource '+key);
					layoutSets[b.group].push({binding:b.binding,resource});
				}
				const encoder=device.createCommandEncoder();
				const pass=encoder.beginRenderPass({
					colorAttachments:[{view:target.createView({mipLevelCount:1}),loadOp:color?'clear':'load',storeOp:'store',clearValue:color ?? undefined}],
					depthStencilAttachment:sceneDepth(depth,depthPtr),
				});
				pass.setPipeline(pipeline);
				for(let i=0;i<4;i++){
					const resources=layoutSets[i];
					if(resources.length)pass.setBindGroup(i,device.createBindGroup({layout:pipeline.getBindGroupLayout(i),entries:resources}));
				}
				for(let i=0;i<3;i++)pass.setVertexBuffer(i,buffer(streams[i*3],streams[i*3+1],GPUBufferUsage.VERTEX));
				if(streams[9]){
					pass.setIndexBuffer(buffer(streams[9],streams[10],GPUBufferUsage.INDEX),streams[11]?'uint32':'uint16');
					pass.drawIndexed(streams[12],1,streams[13],streams[14]|0);
				}else pass.draw(streams[12],1,streams[13]);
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
