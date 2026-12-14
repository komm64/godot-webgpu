# SPDX-License-Identifier: MIT
"""Exercise the independently translated raw-depth LOD-zero fixture on WebGPU."""
import argparse
import base64
import hashlib
from functools import partial
import http.server
import json
from math import floor
from pathlib import Path
import shutil
import tempfile
import threading

from playwright.sync_api import sync_playwright

from capabilities import HTML, Handler


UV = [
    (0.0, 0.0), (1.0, 1.0), (-0.6, 1.7), (0.5, 0.5),
    (0.25, 0.75), (0.99, 0.01), (0.625, 0.375), (0.125, 0.875),
    (1.02, 0.5), (0.5, -0.03),
]


PIXELS = """
async ([b64, w, h]) => {
    const d = window.device, cross = window.translator;
    const errors = [];
    d.addEventListener('uncapturederror', ev => errors.push(ev.error.message));
    const spv = Uint8Array.from(atob(b64), c => c.charCodeAt(0));
    const ptr = cross._malloc(spv.length);
    const translated = (fn) => {
        const x = fn(ptr, spv.length / 4);
        if (!x) throw new Error(cross.UTF8ToString(cross._translation_error()));
        return {wgsl: cross.UTF8ToString(x), info: JSON.parse(cross.UTF8ToString(cross._translation_manifest()))};
    };
    let lowered, baseline;
    try {
        cross.HEAPU8.set(spv, ptr);
        lowered = translated(cross._translate_mobile);
        baseline = translated(cross._translate);
    } finally {
        cross._free(ptr);
    }
    const vertex = d.createShaderModule({code: `
        @vertex fn main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
            return vec4f(array<vec2f,3>(vec2f(-1,-1),vec2f(-1,3),vec2f(3,-1))[i],0,1);
        }`});
    const z = d.createTexture({size:[w,h], format:'depth32float',
        usage:GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING});
    const init = d.createShaderModule({code:`
        @fragment fn main(@builtin(position) p: vec4f) -> @builtin(frag_depth) f32 {
            return (floor(p.x) + 2.0 * floor(p.y) + 1.0) / 16.0;
        }`});
    const depthPipe = await d.createRenderPipelineAsync({layout:'auto',
        vertex:{module:vertex},fragment:{module:init,targets:[]},
        depthStencil:{format:z.format,depthCompare:'always',depthWriteEnabled:true}});
    const out = d.createTexture({size:[10,1], format:'rgba32float',
        usage:GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_SRC});
    const mkpipe = code=>d.createRenderPipelineAsync({layout:'auto',vertex:{module:vertex},
        fragment:{module:d.createShaderModule({code}),targets:[{format:out.format}]}});
    const pipe = await mkpipe(lowered.wgsl);
    const stockPipe = await mkpipe(baseline.wgsl);
    const cmp = d.createSampler({compare:'less-equal'});
    const linear = d.createSampler({magFilter:'linear',minFilter:'linear',lodMaxClamp:0});
    const testDepth = z.createView();
    const set0 = d.createBindGroup({layout:pipe.getBindGroupLayout(0),
        entries:[{binding:2,resource:cmp}]});
    const set1 = d.createBindGroup({layout:pipe.getBindGroupLayout(1),
        entries:[{binding:4,resource:testDepth}]});
    d.pushErrorScope('validation');
    d.createBindGroup({layout:stockPipe.getBindGroupLayout(1),
        entries:[{binding:4,resource:testDepth},{binding:14,resource:linear}]});
    const negative = (await d.popErrorScope())?.message ?? '';
    const download = d.createBuffer({size:256,usage:GPUBufferUsage.COPY_DST|GPUBufferUsage.MAP_READ});
    const enc = d.createCommandEncoder();
    let pass = enc.beginRenderPass({colorAttachments:[],depthStencilAttachment:{
        view:testDepth,depthLoadOp:'clear',depthStoreOp:'store',depthClearValue:0}});
    pass.setPipeline(depthPipe);
    pass.draw(3);
    pass.end();
    pass = enc.beginRenderPass({colorAttachments:[
        {view:out.createView(),loadOp:'clear',storeOp:'store',clearValue:[0,0,0,0]}]});
    pass.setPipeline(pipe);
    pass.setBindGroup(0,set0);
    pass.setBindGroup(1,set1);
    pass.draw(3);
    pass.end();
    enc.copyTextureToBuffer({texture:out},{buffer:download,bytesPerRow:256},[10,1]);
    d.queue.submit([enc.finish()]);
    await download.mapAsync(GPUMapMode.READ);
    const values = [...new Float32Array(download.getMappedRange(),0,40)];
    download.unmap();
    download.destroy();
    z.destroy();
    out.destroy();
    return {values, errors, negative, info:lowered.info,
        taps:(lowered.wgsl.match(/textureLoad\\(atlas,/g)||[]).length};
}
"""


def oracle(w, h, u, v):
    def clamp(x, hi):
        return min(max(x, 0), hi)

    def depth(x, y):
        return (clamp(x, w - 1) + 2 * clamp(y, h - 1) + 1) / 16

    def mix(a, b, k):
        return (1 - k) * a + k * b

    x = clamp(u, 1) * w - 0.5
    y = clamp(v, 1) * h - 0.5
    xi, yi = floor(x), floor(y)
    return mix(mix(depth(xi, yi), depth(xi + 1, yi), x - xi),
               mix(depth(xi, yi + 1), depth(xi + 1, yi + 1), x - xi), y - yi)


def nearest(w, h, u, v):
    x = min(max(floor(u * w), 0), w - 1)
    y = min(max(floor(v * h), 0), h - 1)
    return (x + 2 * y + 1) / 16


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--chrome", required=True)
    p.add_argument("--sidecar", required=True, type=Path)
    p.add_argument("shader", type=Path)
    args = p.parse_args()
    raw = args.shader.read_bytes()
    dimensions = [(3, 2), (2, 3), (1, 4), (4, 1), (1, 1)]
    differs_from_nearest = 0
    with tempfile.TemporaryDirectory(prefix="raw-depth-") as td:
        tmp = Path(td)
        (tmp / "index.html").write_text(HTML)
        shutil.copyfile(args.sidecar, tmp / "compiler.js")
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), partial(Handler, directory=td)) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                with sync_playwright() as pw:
                    browser = pw.chromium.launch(executable_path=args.chrome, args=[
                        "--enable-unsafe-webgpu", "--use-angle=swiftshader", "--enable-features=Vulkan",
                        "--use-vulkan=swiftshader", "--disable-background-networking",
                    ])
                    for w, h in dimensions:
                        page = browser.new_page()
                        page.goto(f"http://127.0.0.1:{server.server_port}/index.html")
                        info = page.evaluate("window.started")
                        if 'swiftshader' not in info["architecture"].lower():
                            raise RuntimeError("Expected SwiftShader")
                        result = page.evaluate(PIXELS, [base64.b64encode(raw).decode(), w, h])
                        if result['errors'] or 'incompatible with non-filtering' not in result['negative']:
                            raise RuntimeError(result)
                        manifest = result["info"]
                        if (manifest["depth_linear_clamp"] != [[1, 4, 1, 14]] or
                            [1, 14, "sampler"] in manifest["bindings"] or
                            [0, 2, "sampler_comparison"] not in manifest["bindings"] or result["taps"] != 4):
                            raise RuntimeError(result)
                        errors = [abs(v - oracle(w, h, *uv)) for v, uv in zip(result["values"][::4], UV)]
                        compare = result["values"][1::4]
                        differs_from_nearest += sum(abs(v - nearest(w, h, *uv)) > 1e-6
                                                    for v, uv in zip(result["values"][::4], UV))
                        if compare[:2] != [0.0, float((w - 1 + 2 * (h - 1) + 1) / 16 >= 0.2)]:
                            raise RuntimeError("Comparison sampler produced wrong endpoint values")
                        if max(errors) > 1e-6 or not all(v in (0.0, 1.0) for v in compare):
                            raise RuntimeError(result)
                        print(json.dumps({"size":[w,h], "max_error":max(errors), "actual":result["values"][::4],
                                          "compare":compare, "negative":result["negative"].splitlines()[0]}))
                        page.close()
                    if not differs_from_nearest:
                        raise RuntimeError("The oracle did not distinguish bilinear from nearest")
                    print("PASS", json.dumps({"pixel_checks":len(dimensions)*len(UV),
                                               "nearest_disagreements":differs_from_nearest,
                                               "shader_sha256":hashlib.sha256(raw).hexdigest(),
                                               "sidecar_sha256":hashlib.sha256(args.sidecar.read_bytes()).hexdigest(),
                                               "browser":browser.version}))
                    browser.close()
            finally:
                server.shutdown()


if __name__ == "__main__":
    main()
