# SPDX-License-Identifier: MIT
"""Probe the Mini sidecar's SPIR-V transform and Dawn module validation separately."""
import argparse
import base64
import hashlib
import http.server
import json
import re
from pathlib import Path
from functools import partial
import shutil
import tempfile
import threading
import time
from playwright.sync_api import sync_playwright

PROBE = r"""
async ([b64, mobile]) => {
    const decoded = Uint8Array.from(atob(b64), c => c.charCodeAt(0));
    const cross = window.translator, device = window.device;
    let wgsl, messages = [];
    const ptr = cross._malloc(decoded.length);
    try {
        cross.HEAPU8.set(decoded, ptr);
        const address = (mobile ? cross._translate_mobile : cross._translate)(ptr, decoded.length / 4);
        if (!address) {
            return {compiled: false, validated: false, diagnostic: cross.UTF8ToString(cross._translation_error())};
        }
        wgsl = cross.UTF8ToString(address);
        const manifest = cross._translation_manifest
            ? JSON.parse(cross.UTF8ToString(cross._translation_manifest())) : null;
        device.pushErrorScope('validation');
        const module = device.createShaderModule({code: wgsl});
        const compilation = module.getCompilationInfo();
        const scope = await device.popErrorScope();
        messages = (await compilation).messages.map(x=>({type:x.type, line:x.lineNum, pos:x.linePos, message:x.message}));
        return {compiled:true, validated:!scope && !messages.some(m=>m.type==='error'),
                diagnostic:scope?.message, messages, wgsl, manifest};
    } finally {
        cross._free(ptr);
    }
}
"""

PIPELINE = r"""
async ([v, f]) => {
    const device = window.device;
    const allowed = {0:'float32x3', 1:'unorm16x4', 4:'float32x2'};
    // The probe checks exactly the observed uncompressed geometry layouts for
    // the ShaderMaterial color pass; location 0 relies on padding to vec4f.
    const input = v.match(/struct SPIRV_Cross_Input\s*\{([^}]+)\}/s);
    if (!input) return {valid:false, diagnostic:'No vertex input block'};
    const attrs = [...input[1].matchAll(/@location\((\d+)\)/g)].map(x=>Number(x[1]));
    if (!attrs.length || attrs.some(x=>!allowed[x])) {
        return { valid:false, diagnostic:'Outside this probe vertex scope: ' + attrs };
    }
    const stream = {float32x3:12, unorm16x4:8, float32x2:8};
    device.pushErrorScope('validation');
    try {
        const vertex = device.createShaderModule({code:v}), fragment = device.createShaderModule({code:f});
        await device.createRenderPipelineAsync({
            layout:'auto',
            vertex:{module:vertex, entryPoint:'main', buffers:attrs.map(id=>(
                {arrayStride:stream[allowed[id]], attributes:[{format:allowed[id],offset:0,shaderLocation:id}]}
            ))},
            fragment:{module:fragment, entryPoint:'main', targets:[{format:'rgb10a2unorm'}]},
            primitive:{topology:'triangle-list', cullMode:'none'},
            depthStencil:{format:'depth24plus-stencil8', depthWriteEnabled:true, depthCompare:'greater'},
        });
        const error = await device.popErrorScope();
        return {valid:!error, diagnostic:error?.message, attrs};
    } catch (error) {
        await device.popErrorScope();
        return {valid:false, diagnostic:error.message, attrs};
    }
}
"""

HTML = """<!doctype html><meta charset=utf-8>
<script src="compiler.js"></script><script>
window.started = (async () => {
    const adapter = await navigator.gpu.requestAdapter();
    window.device = await adapter.requestDevice();
    window.translator = await createMiniCross();
    return {vendor: adapter.info.vendor, architecture: adapter.info.architecture};
})();
</script>"""


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def check_manifest(manifest, wgsl, mobile):
    # A test-only text oracle. Production binding consumes typed metadata.
    if manifest is None:
        raise RuntimeError("Missing compiler manifest")
    pattern = r"@group\((\d+)\)\s+@binding\((\d+)\)\s+var(?:<([^>]+)>)?\s+\w+\s*:\s*([^;]+);"
    expected = []
    for group, binding, address, ty in re.findall(pattern, wgsl):
        key = (int(group), int(binding))
        expected.append([*key, "push" if key == (3, 120) else address or ty])
    spec = sorted(int(i) for i in re.findall(r"@id\((\d+)\)\s+override", wgsl))
    if sorted(manifest["bindings"]) != sorted(expected) or sorted(manifest["overrides"]) != spec:
        raise RuntimeError(f"Metadata differs from WGSL: {manifest}, expected {expected}/{spec}")
    if mobile and re.search(r"@vertex\s+fn\b", wgsl):
        entry = re.search(r"struct SPIRV_Cross_Input\s*\{([^}]+)\}", wgsl, re.S)
        loc = sorted(int(i) for i in re.findall(r"@location\((\d+)\)", entry[1])) if entry else []
        if manifest["vertex_locations"] != loc:
            raise RuntimeError("Vertex location metadata differs from the generated entry point")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--chrome", required=True)
    ap.add_argument("--sidecar", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--pair-manifest", type=Path, action="append", default=[],
                    help="Capture stages.jsonl for validation of linked color-pass pairs")
    ap.add_argument("--mobile", action="store_true")
    ap.add_argument("--require-manifest", action="store_true",
                    help="Cross-check explicit compiler resource metadata against emitted declarations")
    ap.add_argument("--require-color-pipelines", action="store_true",
                    help="Fail unless both color pipelines in every manifest validate")
    ap.add_argument("spirv", type=Path, nargs="+")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    paths = sorted({(f.absolute()) for p in args.spirv for f in ([p] if p.is_file() else p.rglob("*.spv"))})
    if not paths:
        raise SystemExit("No SPIR-V modules")
    rows = []
    with tempfile.TemporaryDirectory(prefix="spv-chrome-") as td:
        tmp = Path(td)
        (tmp/"index.html").write_text(HTML)
        shutil.copyfile(args.sidecar, tmp/"compiler.js")
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), partial(Handler, directory=td)) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                with sync_playwright() as pw:
                    browser = pw.chromium.launch(executable_path=args.chrome, args=[
                        "--disable-dev-shm-usage", "--disable-background-networking", "--enable-unsafe-webgpu",
                        "--use-angle=swiftshader", "--enable-features=Vulkan", "--use-vulkan=swiftshader",
                    ])
                    page = browser.new_page()
                    page.goto(f"http://127.0.0.1:{server.server_port}/index.html")
                    adapter = page.evaluate("window.started")
                    if "swiftshader" not in adapter["architecture"].lower():
                        raise SystemExit(f"Wrong adapter: {adapter}")
                    for f in paths:
                        data = f.read_bytes()
                        if len(data) < 20 or len(data) % 4 or data[:4] != b"\x03\x02\x23\x07":
                            raise SystemExit(f"Invalid SPIR-V {f}")
                        t0 = time.monotonic()
                        digest = hashlib.sha256(data).hexdigest()
                        result = page.evaluate(PROBE, [base64.b64encode(data).decode(), args.mobile])
                        ms = (time.monotonic()-t0) * 1000
                        wgsl = result.pop("wgsl", None)
                        if wgsl:
                            (args.out / (digest + ".wgsl")).write_text(wgsl)
                            if args.require_manifest:
                                check_manifest(result["manifest"], wgsl, args.mobile)
                        row = {"file":str(f), "sha256":digest, "bytes":len(data), **result,
                               "milliseconds":round(ms,2)}
                        rows.append(row)
                        print(f"{f.name}: {len(data)} bytes; translate={row['compiled']}, Dawn={row['validated']}",
                              (row.get('diagnostic') or '').splitlines()[:1], flush=True)
                    pipelines = []
                    valid = {row["sha256"] for row in rows if row["validated"]}
                    for manifest in args.pair_manifest:
                        selected = {}
                        for line in manifest.read_text().splitlines():
                            name, stage, digest, size = json.loads(line)[:4]
                            if name not in {"SceneForwardMobileShaderRD:0","SceneForwardMobileShaderRD:9"}:
                                continue
                            selected.setdefault(name, {})[stage] = digest
                        for name, stages in selected.items():
                            if set(stages) != {0,1} or not set(stages.values()) <= valid:
                                data = {"valid":False,"diagnostic":"Vertex or fragment module unvalidated"}
                            else:
                                data = page.evaluate(PIPELINE, [
                                    (args.out/(stages[i]+".wgsl")).read_text() for i in (0,1)
                                ])
                            pipelines.append({"manifest":str(manifest),"name":name,"stages":stages,**data})
                            print(manifest.parent.name, name, "linked:", data["valid"],
                                  (data.get("diagnostic") or "")[:300], flush=True)
                    (args.out/"result.json").write_text(json.dumps(
                        {"browser":browser.version, "sidecar_sha256":hashlib.sha256(args.sidecar.read_bytes()).hexdigest(),
                         "adapter":adapter,"stages":rows,"pipelines":pipelines}, indent=2)+"\n")
                    browser.close()
                    if args.require_color_pipelines and (
                        not pipelines or len(pipelines) != 2 * len(args.pair_manifest)
                        or not all(row["valid"] for row in pipelines)
                    ):
                        raise SystemExit("Not all captured color pipelines validated")
            finally:
                server.shutdown()


if __name__ == "__main__":
    main()
