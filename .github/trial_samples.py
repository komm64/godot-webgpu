"""Trial: bake samples with the released editor on a software Vulkan, then run them in Chrome."""
import json, os, shutil, sys, time
from pathlib import Path
R = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(R / "webgpu_tests" / "demo_sweep"))
import sweep
godot, template, demos, out, shard = sys.argv[1:6]
out = Path(out).resolve()
S = json.loads((R / "webgpu_site/samples/samples.json").read_text("utf-8"))[int(shard)::6]
(out / "shots").mkdir(parents=True)
(out / "web").mkdir()
sweep.start_http_server(out / "web", 8860)
bad = 0
for s in S:
    t = time.time()
    r = sweep.export_demo(s["id"], Path(demos) / s["project"], sweep.win_abs_path(godot), sweep.win_abs_path(template), out,
                          bake=True, fork_forward_plus=s["renderer"] == "forward_plus")
    web = out / "web" / s["id"]
    p = web / "index.pck"
    print("RES", s["id"], s["renderer"], "export", r["export_ok"], p.stat().st_size if p.exists() else 0, f"{time.time() - t:.0f}s", flush=True)
    if not r["export_ok"]:
        bad += 1; print("\n".join(r["export_log"]), flush=True); continue
    chrome = sweep.launch_chrome(os.environ["CHROME"], 9360, out / f"profile-{s['id']}")
    c = sweep.run_check(R / "webgpu_tests/demo_sweep/check.mjs", 9360, f"http://127.0.0.1:8860/{s['id']}/index.html", 10, 240,
                        out / "shots" / f"{s['id']}.png", out)
    sweep.stop_chrome(chrome)
    print("RES", s["id"], "run", {k: c.get(k) for k in ("first_frame_ms", "frames", "gpu_errors", "js_errors", "env_errors", "warnings", "first_errors")}, flush=True)
    k = out / "packs" / s["id"]; k.mkdir(parents=True)
    for n in ("index.pck", "index.html"): shutil.copy(web / n, k / n)
sys.exit(bad)
