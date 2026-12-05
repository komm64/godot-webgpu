"""Export one demo with a WebGPU template, serve it, run Edge with Dawn's
dump_shaders and record console events (HLSL dumps + probe lines) via dump.mjs.

python capture.py --godot EDITOR --template ZIP --demo DEMO_DIR --out NEW_DIR [--seconds 60]
"""

import argparse
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "demo_sweep"))
import sweep  # noqa: E402

EDGE = "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe"


def forward_plus(project_file: Path) -> None:
    """sweep patches the web renderer to Mobile; this capture keeps Forward+."""
    original_patch(project_file)
    text = project_file.read_text(encoding="utf-8")
    project_file.write_text(text.replace('rendering_method.web="mobile"', 'rendering_method.web="forward_plus"'), encoding="utf-8")


original_patch = sweep.patch_project_godot


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--godot", required=True)
    p.add_argument("--template", required=True)
    p.add_argument("--demo", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--browser", default=EDGE)
    p.add_argument("--seconds", type=int, default=60)
    p.add_argument("--port", type=int, default=8871)
    p.add_argument("--cdp-port", type=int, default=9371)
    p.add_argument("--features", default="dump_shaders,disable_symbol_renaming")
    p.add_argument("--no-probe", action="store_true")
    p.add_argument("--skip-export", action="store_true")
    a = p.parse_args()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    name = a.demo.name
    if not a.skip_export:
        sweep.patch_project_godot = forward_plus
        res = sweep.export_demo(name, a.demo.resolve(), sweep.win_abs_path(a.godot), sweep.win_abs_path(a.template), out)
        if not res["export_ok"]:
            print("\n".join(res.get("export_log", [])))
            raise SystemExit("export failed")
    server, _ = sweep.start_http_server(out / "web", a.port)
    profile = out / "profile"
    if profile.exists():
        shutil.rmtree(profile)
    profile.mkdir()
    cmd = [
        a.browser,
        f"--remote-debugging-port={a.cdp_port}",
        f"--user-data-dir={sweep.win_abs_path(profile)}",
        "--window-size=480,180",
        "--no-first-run",
        "--disable-extensions",
        "--disable-sync",
        "--disable-background-timer-throttling",
        "--disable-renderer-backgrounding",
        "--enable-unsafe-webgpu",
        f"--enable-dawn-features={a.features}",
        "--enable-logging=stderr",
        "--v=0",
        "about:blank",
    ]
    log = open(out / "edge.log", "wb")
    proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)
    try:
        deadline = time.monotonic() + 20
        import urllib.request
        while True:
            try:
                urllib.request.urlopen(f"http://127.0.0.1:{a.cdp_port}/json/version", timeout=1).read()
                break
            except OSError:
                if time.monotonic() > deadline:
                    raise SystemExit("CDP not ready")
                time.sleep(0.3)
        events = out / "events.jsonl"
        if events.exists():
            events.unlink()
        node = ["node", str(HERE / "dump.mjs"), f"http://127.0.0.1:{a.cdp_port}",
                f"http://127.0.0.1:{a.port}/{name}/index.html", str(events), str(a.seconds)]
        if not a.no_probe:
            node.append(str(HERE / "probe.js"))
        subprocess.run(node, check=True, timeout=a.seconds + 120)
    finally:
        sweep.stop_chrome(proc)
        log.close()
        server.shutdown()


if __name__ == "__main__":
    main()
