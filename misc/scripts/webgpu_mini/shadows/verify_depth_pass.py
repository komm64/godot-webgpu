# SPDX-License-Identifier: MIT
"""GPU readback oracle for the actual Mini depth-clear implementation."""
import argparse
import http.server
import json
import threading
from pathlib import Path
from playwright.sync_api import sync_playwright


class Quiet(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.end_headers()
        self.wfile.write(b"<!doctype html><title>Mini depth atlas clear</title>")
    def log_message(self, *_):
        pass


SETUP = """() => {
    globalThis.Module = {};
    globalThis.HEAPU8 = new Uint8Array(1024);
    const api = navigator.gpu;
    const get = GPUAdapter.prototype.requestDevice;
    GPUAdapter.prototype.requestDevice = async function (...args) {
        const d = await get.apply(this,args);
        window.testDevice = d;
        window.adapterName = this.info.architecture;
        window.errors = [];
        window.events = [];
        d.addEventListener('uncapturederror', e=>errors.push(e.error.message));
        const make = d.createTexture.bind(d);
        d.createTexture = desc => { const t=make(desc); if(desc.size[0]===8 && desc.size[1]===6) window.lastAtlas=t; return t; };
        return d;
    };
}"""
TEST = """async () => {
    await Module.initWebGPUMini();
    const driver = Module.wgMini;
    const d = window.testDevice;
    const p = await d.createComputePipelineAsync({layout:'auto',compute:{module:d.createShaderModule({code:`
        @group(0) @binding(0) var z: texture_depth_2d;
        @group(0) @binding(1) var<storage,read_write> values: array<f32>;
        @compute @workgroup_size(8,6) fn main(@builtin(local_invocation_id) id: vec3u) {
            values[id.y*8+id.x]=textureLoad(z,vec2i(id.xy),0);
        }
    `})}});
    const observations = [];
    for (const precision16 of [false,true]) {
        const id = precision16 ? 101 : 100;
        const expected = Array(48).fill(.875);
        driver.clearAtlas(id,8,6,precision16,.875);
        const z = window.lastAtlas;
        const buf = d.createBuffer({size:192,usage:GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC});
        const dst = d.createBuffer({size:192,usage:GPUBufferUsage.COPY_DST | GPUBufferUsage.MAP_READ});
        const group = d.createBindGroup({layout:p.getBindGroupLayout(0),entries:[
            {binding:0,resource:z.createView({aspect:'depth-only'})},{binding:1,resource:{buffer:buf}}]});
        const snapshot = async label=>{
            const encoder=d.createCommandEncoder();
            const pass=encoder.beginComputePass();
            pass.setPipeline(p); pass.setBindGroup(0,group); pass.dispatchWorkgroups(1); pass.end();
            encoder.copyBufferToBuffer(buf,0,dst,0,192);
            driver.flushRaster();
            d.queue.submit([encoder.finish()]);
            await dst.mapAsync(GPUMapMode.READ);
            const actual = [...new Float32Array(dst.getMappedRange())];
            dst.unmap();
            const tolerance=precision16 ? 1/65535 : 0;
            const max=Math.max(...actual.map((value,i)=>Math.abs(value-expected[i])));
            if (actual.some(x=>!Number.isFinite(x)) || max>tolerance) {
                throw Error(JSON.stringify({precision16,label,max,actual,expected}));
            }
            observations.push({label, format:z.format, samples:actual.length,max});
        };
        const rect = async (label,value,x,y,w,h)=>{
            driver.clearAtlas(id,8,6,precision16,value,x,y,w,h);
            for(let row=y;row<y+h;row++)for(let col=x;col<x+w;col++)expected[row*8+col]=value;
            await snapshot(label);
        };
        await snapshot('full clear');
        await rect('left',.25,1,1,3,3);
        await rect('adjacent right',.5,4,1,3,3);
        await rect('change only left to reverse-Z empty',0,1,1,3,3);
        await rect('bottom-right 1px',.75,7,5,1,1);
        await rect('full clear resets scissor state',.125,0,0,8,6);
        const params = new Float32Array(HEAPU8.buffer,64,48);
        params.set([1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]);
        const basis = [1,0,0,0,0,1,0,0,0,0,1,0];
        params.set(basis,16);
        params.set(basis,28);
        const verts = new Float32Array(HEAPU8.buffer,256,9);
        const cast = (value, scissor) => {
            verts.set([-1,-1,value,3,-1,value,-1,3,value]);
            driver.cast(id,8,6,precision16,6,true,64,256,36,12,0,0,false,3,0,0,
                [2,1,4,4,...scissor],0);
        };
        cast(.75,[1,2,5,2]);
        for(let y=2;y<4;y++)for(let x=2;x<6;x++)expected[y*8+x]=.75;
        await snapshot('caster viewport intersect scissor');
        cast(.375,[1,2,5,2]);
        await snapshot('caster reverse-Z rejects smaller depth');
        cast(.875,[5,3,3,2]);
        for(let y=3;y<5;y++)expected[y*8+5]=.875;
        await snapshot('caster updates independently changed scissor');
        buf.destroy();dst.destroy();
        driver.freeTexture(id);
    }
    await d.queue.onSubmittedWorkDone();
    return {observations, errors, adapter:adapterName};
}"""


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--engine-js",type=Path,required=True)
    ap.add_argument("--chrome",required=True)
    args=ap.parse_args()
    server=http.server.ThreadingHTTPServer(("127.0.0.1",0),Quiet)
    threading.Thread(target=server.serve_forever,daemon=True).start()
    try:
        with sync_playwright() as pw:
            browser=pw.chromium.launch(executable_path=args.chrome,args=[
                "--enable-unsafe-webgpu","--use-angle=swiftshader","--enable-features=Vulkan",
                "--use-vulkan=swiftshader","--disable-background-networking"])
            page=browser.new_page()
            page.goto(f"http://127.0.0.1:{server.server_port}/")
            page.evaluate(SETUP)
            page.add_script_tag(path=args.engine_js)
            data=page.evaluate(TEST)
            if data["errors"] or "swiftshader" not in data["adapter"].lower():
                raise RuntimeError(data)
            data["browser"]=browser.version
            assert len(data["observations"])==18
            data["pixels"]=sum(x["samples"] for x in data["observations"])
            print(json.dumps(data,indent=2))
            browser.close()
    finally:
        server.shutdown()
        server.server_close()


if __name__=="__main__":
    main()
