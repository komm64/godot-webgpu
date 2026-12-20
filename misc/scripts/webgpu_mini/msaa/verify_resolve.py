# SPDX-License-Identifier: MIT
"""Exercise Mini's real WebGPU MSAA clear and resolve helpers in Chromium."""
import argparse
import http.server
import json
import threading
from pathlib import Path

from playwright.sync_api import sync_playwright

ROOT = Path(__file__).resolve().parents[4]

ORACLE = """async () => {
    await Module.initWebGPUMini();
    const drv = Module.wgMini;
    const d = window.testDevice;
    const width = 8, height = 4;
    // Use a sample mask to color three of four samples without depending on
    // implementation-specific sample positions at a triangle edge.
    const module = d.createShaderModule({code: `
        @vertex fn v(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
            let p = array<vec2f, 3>(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));
            return vec4f(p[i], 0.5, 1);
        }
        @fragment fn f() -> @location(0) vec4f { return vec4f(1, 0, 0, 1); }
    `});
    const pipe = await d.createRenderPipelineAsync({
        layout: 'auto', vertex: {module, entryPoint: 'v'},
        fragment: {module, entryPoint: 'f', targets: [{format: 'rgb10a2unorm'}]},
        multisample: {count: 4, mask: 0b0111},
        depthStencil: {format: 'depth24plus-stencil8', depthCompare: 'greater', depthWriteEnabled: true},
    });
    const srcId = 23, depthId = 24, dstId = 25;
    const output = d.createBuffer({size: 256 * height, usage: GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
    const cases = [];
    async function read(label, expectedLeft, expectedRight) {
        drv.resolveScene(srcId, dstId, width, height);
        const tex = drv.realize(dstId, width, height, 1, 'rgb10a2unorm');
        if (tex.sampleCount !== 1) throw Error('resolve target was multisampled');
        const enc = d.createCommandEncoder();
        enc.copyTextureToBuffer({texture: tex}, {buffer: output, bytesPerRow: 256}, [width, height]);
        drv.flushRaster();
        d.queue.submit([enc.finish()]);
        await output.mapAsync(GPUMapMode.READ);
        const pixels = new Uint32Array(output.getMappedRange());
        for (let y=0; y<height; ++y) for (let x=0; x<width; ++x) {
            const value = pixels[y * 64 + x];
            const red = value & 1023, other = value >>> 10;
            const expected = x < width / 2 ? expectedLeft : expectedRight;
            if (Math.abs(red - expected) > 1 || other !== (3 << 20)) {
                throw Error(JSON.stringify({label,x,y,red,other,expected}));
            }
        }
        output.unmap();
        cases.push({label, pixels: width*height, expectedLeft, expectedRight});
    }
    HEAPF32.set([0, 0, 0, 1], 1);
    HEAPF32[5] = 0;
    drv.clearScene(srcId, width, height, depthId, 4, 20, 4);
    await read('resolve an empty cleared pass', 0, 0);

    const color = drv.realize(srcId, width, height, 1, 'rgb10a2unorm', 1, false, 4);
    const depth = drv.realize(depthId, width, height, 1, 'depth24plus-stencil8', 1, false, 4);
    if (color.sampleCount !== 4 || depth.sampleCount !== 4) throw Error('not 4x MSAA');
    const enc = d.createCommandEncoder();
    const pass = enc.beginRenderPass({
        colorAttachments: [{view: color.createView(), loadOp: 'load', storeOp: 'store'}],
        depthStencilAttachment: {view: depth.createView(), depthLoadOp: 'load', depthStoreOp: 'store', stencilReadOnly: true},
    });
    pass.setScissorRect(0, 0, width/2, height);
    pass.setPipeline(pipe); pass.draw(3); pass.end();
    drv.flushRaster();
    d.queue.submit([enc.finish()]);
    await read('average three red samples', 767, 0);
    await read('resolve preserves the multisample source', 767, 0);
    output.destroy();
    await d.queue.onSubmittedWorkDone();
    if (window.errors.length) throw Error(window.errors.join('\\n'));
    return {adapter: window.adapterName, cases};
}"""

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--chromium", required=True)
    args = parser.parse_args()
    from functools import partial

    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *_):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), partial(Quiet, directory=str(ROOT)))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        with sync_playwright() as pw:
            browser = pw.chromium.launch(executable_path=args.chromium, args=[
                "--enable-unsafe-webgpu", "--use-angle=swiftshader",
                "--enable-features=Vulkan", "--use-vulkan=swiftshader",
            ])
            page = browser.new_page()
            page.goto(f"http://127.0.0.1:{server.server_port}")
            page.evaluate("""() => {
                window.Module = {};
                window.HEAPF32 = new Float32Array(16);
                window.errors = [];
                const get = GPUAdapter.prototype.requestDevice;
                GPUAdapter.prototype.requestDevice = async function (...args) {
                    const d = await get.apply(this, args);
                    d.addEventListener('uncapturederror', e => window.errors.push(e.error.message));
                    window.testDevice = d;
                    window.adapterName = this.info.architecture;
                    return d;
                };
            }""")
            page.add_script_tag(url="/platform/web/webgpu_mini.js")
            result = page.evaluate(ORACLE)
            print(json.dumps(result, indent=2))
            browser.close()
    finally:
        server.shutdown()
        server.server_close()

if __name__ == "__main__":
    main()
