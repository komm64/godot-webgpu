// Optional runtime validation of the exact WGSL produced by the host regression.
// Install the Node WebGPU package separately, then pass its index.js path.
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const directory = process.argv[2];
const modulePath = process.env.WEBGPU_NODE_MODULE;
assert(directory && modulePath, "Specify the WGSL directory and WEBGPU_NODE_MODULE");
const { create, globals } = await import(pathToFileURL(modulePath).href);
Object.assign(globalThis, globals);

const gpu = create(["backend=vulkan"]);
const adapter = await gpu.requestAdapter();
assert(adapter, "No Vulkan WebGPU adapter");
const device = await adapter.requestDevice();

try {
	for (const fixture of ["dynamic", "literal", "barrier", "native"]) {
		for (const pass of [1, 2]) {
			const file = path.join(directory, fixture + "-" + pass + ".wgsl");
			const module = device.createShaderModule({ code: fs.readFileSync(file, "utf8") });
			const info = await module.getCompilationInfo();
			assert.deepEqual(info.messages.filter((message) => message.type === "error").map((message) => message.message), [], file);
			const pipeline = await device.createComputePipelineAsync({ layout: "auto", compute: { module, entryPoint: "main" } });
			console.log(file + " validated");
			if (fixture !== "barrier" || pass !== 2) {
				continue;
			}

			const out = device.createBuffer({ size: 16, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC });
			const uniform = device.createBuffer({ size: 16, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
			const readback = device.createBuffer({ size: 16, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ });
			device.queue.writeBuffer(uniform, 0, new Uint32Array([1, 0, 0, 0]));

			const entries = [[{ binding: 0, resource: { buffer: out } }], [], [], [{ binding: 0, resource: { buffer: uniform } }]];
			const groups = entries.map((group, index) => device.createBindGroup({
				layout: pipeline.getBindGroupLayout(index),
				entries: group,
			}));

			device.pushErrorScope("validation");
			const encoder = device.createCommandEncoder();
			const compute = encoder.beginComputePass();
			compute.setPipeline(pipeline);
			groups.forEach((group, index) => compute.setBindGroup(index, group));
			compute.dispatchWorkgroups(1);
			compute.end();
			encoder.copyBufferToBuffer(out, 0, readback, 0, 16);
			device.queue.submit([encoder.finish()]);
			await readback.mapAsync(GPUMapMode.READ);
			const actual = Array.from(new Uint32Array(readback.getMappedRange()));
			readback.unmap();
			assert.equal(await device.popErrorScope(), null);
			assert.deepEqual(actual, [11, 12, 13, 10]);
			console.log("Barrier readback: " + actual.join(", "));
			out.destroy();
			uniform.destroy();
			readback.destroy();
		}
	}
} finally {
	device.destroy();
}
