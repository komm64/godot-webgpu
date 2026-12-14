# SPDX-License-Identifier: MIT
"""Check custom RD shaders through a real Godot Web export (Chromium/SwiftShader)."""

import argparse
import base64
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import tempfile
import threading
import time
from functools import partial
from pathlib import Path

from playwright.sync_api import sync_playwright


def expected(i):
    # The position-dependent branch uses the projected quad's local UVs.
    left, top = (4, 3) if i == 0 else (12, 9)
    image = bytearray()
    for y in range(24):
        for x in range(32):
            u, v = (x - left + 0.5) / 16, (y - top + 0.5) / 12
            if not (0 < u < 1 and 0 < v < 1):
                image.extend([0, 0, 0, 255])
                continue
            if i == 2:
                u, v = v, u
            normal = (int(4 * u) + int(3 * v)) % 2 == 0 if i < 2 else u < 0.25
            image.extend([255 if normal else 0, 255 if i else 0, 0 if normal else 255, 255])
    return image


def export(args, tmp):
    source = tmp / "project"
    shutil.copytree(Path(__file__).parent / "project", source, ignore=shutil.ignore_patterns(".godot"))
    web = tmp / "web"
    web.mkdir()
    page = web / "index.html"
    template = json.dumps(args.template.resolve().as_posix())
    (source / "export_presets.cfg").write_text(f"""[preset.0]
name="Web"
platform="Web"
runnable=true
export_filter="all_resources"
include_filter=""
exclude_filter=""

[preset.0.options]
custom_template/debug={template}
custom_template/release={template}
variant/thread_support=false
variant/extensions_support=false
vram_texture_compression/for_desktop=true
html/export_icon=false
""", encoding="utf-8")
    for options in [["--import"], ["--export-release", "Web", str(page)]]:
        proc = subprocess.run([args.godot, "--headless", "--path", str(source)] + options,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=90)
        if proc.returncode or re.search("SCRIPT ERROR|Parse Error|Export failed", proc.stdout):
            raise RuntimeError(proc.stdout[-3500:])
    text = page.read_text(encoding="utf-8")
    pos = re.search(r"const\s+GODOT_CONFIG\s*=\s*(\{)", text).start(1)
    config, end = json.JSONDecoder().raw_decode(text, pos)
    config["renderingDriver"] = "webgpu"
    text = text[:pos] + json.dumps(config) + text[end:]
    if args.sidecar:
        shutil.copyfile(args.sidecar, web / "translator.js")
        text = text.replace("</head>", '<script src="translator.js"></script></head>', 1)
    page.write_text(text, encoding="utf-8")
    return web


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def check(args, url):
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=args.chrome, args=[
            "--disable-dev-shm-usage", "--disable-background-networking", "--enable-unsafe-webgpu",
            "--use-angle=swiftshader", "--enable-features=Vulkan", "--use-vulkan=swiftshader",
        ])
        page = browser.new_page()
        logs, errors = [], []

        def log(m):
            logs.append(m.text)
            if not m.text.startswith("RD_PIXELS "):
                print(m.type, m.text[:250], flush=True)
            if m.type == "error" or "GPUValidationError" in m.text:
                errors.append(m.text)

        page.on("console", log)
        page.on("pageerror", lambda exc: errors.append(str(exc)))
        page.add_init_script("""
            window.stats = {stages: [], draws: 0, freed: 0, devices: []};
            const request = GPUAdapter.prototype.requestDevice;
            GPUAdapter.prototype.requestDevice = async function(...args) {
                const gpu = await request.apply(this, args);
                stats.devices.push(this.info.vendor + " " + this.info.architecture);
                return gpu;
            };
            document.addEventListener('DOMContentLoaded', () => {
                const original = window.createMiniTranslator;
                if (!original) return;
                window.createMiniTranslator = async function(...args) {
                    const translator = await original(...args);
                    return {
                        compile(vertex, fragment, binding) {
                            stats.stages.push([vertex.length, fragment.length, binding]);
                            return translator.compile(vertex, fragment, binding);
                        },
                        draw(...params) { stats.draws++; return translator.draw(...params); },
                        free(id) { stats.freed++; return translator.free(id); },
                    };
                };
            });
        """)
        page.goto(url)
        start = time.monotonic()
        while time.monotonic() - start < 120 and "RD_DONE" not in logs and not errors:
            page.wait_for_timeout(100)
        page.wait_for_timeout(500)
        stats = page.evaluate("() => stats")
        print(stats)
        if errors or logs.count("RD_DONE") != 1 or not any("WebGPU " in s and "Forward Mobile" in s for s in logs):
            raise RuntimeError(errors[:2] or "Missing complete Mobile WebGPU run")
        header = next((s for s in logs if s.startswith("Godot Engine ")), "")
        if "v4.7.2." not in header or (args.expect and "." + args.expect[:9] not in header):
            raise RuntimeError("Wrong engine: " + header)
        if not any("swiftshader" in d.lower() for d in stats["devices"]):
            raise RuntimeError("Expected SwiftShader")
        if args.sidecar and ([s[2] for s in stats["stages"]] != [3, 3, 3, 7]
                             or stats["draws"] != 4 or stats["freed"] != 4):
            raise RuntimeError("Incorrect translation count, binding or lifetime")
        rows = [s.split() for s in logs if s.startswith("RD_PIXELS ")]
        if sorted(int(row[1]) for row in rows) != list(range(4)):
            raise RuntimeError("Missing or duplicate callback")
        hashes = []
        for _, num, text in sorted(rows):
            pixels = base64.b64decode(text, validate=True)
            wanted = expected(int(num))
            if pixels != wanted:
                error = sum(a != b for a, b in zip(pixels, wanted))
                raise RuntimeError(f"Case {num}: {error} incorrect bytes, size={len(pixels)}")
            hashes.append(hashlib.sha256(pixels).hexdigest())
        if args.sidecar and any("WebGPU mini: unsupported" in s for s in logs):
            raise RuntimeError("Unexpected unsupported operation in the Mini fixture")
        print("PASS", json.dumps({
            "browser": browser.version,
            "engine": header,
            "pixels": 4 * 32 * 24,
            "rgba_sha256": hashes,
            "template_sha256": hashlib.sha256(args.template.read_bytes()).hexdigest(),
            "sidecar_sha256": hashlib.sha256(args.sidecar.read_bytes()).hexdigest() if args.sidecar else None,
            **stats,
        }))
        browser.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--godot", default="godot")
    parser.add_argument("--chrome", required=True)
    parser.add_argument("--template", type=Path, required=True)
    parser.add_argument("--expect", help="Commit prefix printed in the template's engine banner")
    parser.add_argument("--sidecar", type=Path, help="Omit for independent reference renderer")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mini-shader-") as td:
        tmp = Path(td)
        for key in ["HOME", "XDG_RUNTIME_DIR", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME"]:
            os.environ[key] = str(tmp / key)
            (tmp / key).mkdir(mode=0o700)
        web = export(args, tmp)
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), partial(Handler, directory=str(web))) as server:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                check(args, f"http://127.0.0.1:{server.server_port}/index.html")
            finally:
                server.shutdown()


if __name__ == "__main__":
    main()
