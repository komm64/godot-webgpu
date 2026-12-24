#!/usr/bin/env python3
"""Build the sample site: export the demos with baked shaders, then assemble it.

  build.py export   --godot EDITOR --template ZIP --demos DIR --out DIR [--only ID ...]
  build.py assemble --host pages|cloudflare --commit HASH --exports DIR --demos DIR
                    --template ZIP [--threads-template ZIP] --out DIR

The editor and the templates must come from the same commit: baked shaders are
keyed by it. `export` opens a small editor window, because the baker needs a GPU.

GitHub Pages cannot send the headers that threads need, so its site has the
single-threaded engine only. It gets gzip files that the page unpacks itself.
Cloudflare gets Brotli files, which are far smaller (needs the brotli module).
"""

import argparse
import gzip
import json
import re
import shutil
import sys
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "webgpu_tests" / "demo_sweep"))
SAMPLES = json.loads((HERE / "samples.json").read_text(encoding="utf-8"))
ENGINE_FILES = ("godot.js", "godot.wasm", "godot.audio.worklet.js", "godot.audio.position.worklet.js")
MAX_FILE = 25 * 1024 * 1024  # The limit of Cloudflare's static hosting.


def export(args: argparse.Namespace) -> None:
    import sweep

    failed = []
    for sample in SAMPLES:
        if args.only and sample["id"] not in args.only:
            continue
        result = sweep.export_demo(
            sample["id"],
            Path(args.demos) / sample["project"],
            sweep.win_abs_path(args.godot),
            sweep.win_abs_path(args.template),
            Path(args.out),
            bake=True,
            fork_forward_plus=sample["renderer"] == "forward_plus",
        )
        web = Path(args.out) / "web" / sample["id"]
        # The packs differ, the engine does not: `assemble` takes it from the template.
        for name in web.glob("index.*"):
            if name.suffix not in (".pck", ".html"):
                name.unlink()
        shutil.rmtree(Path(args.out) / "work" / sample["id"], ignore_errors=True)
        size = (web / "index.pck").stat().st_size if (web / "index.pck").exists() else 0
        print(sample["id"], "ok" if result["export_ok"] else "FAILED", size, flush=True)
        if not result["export_ok"]:
            print("\n".join(result["export_log"]), flush=True)
            failed.append(sample["id"])
    if failed:
        sys.exit("Failed: " + ", ".join(failed))


def pack(data: bytes, target: Path, host: str) -> int:
    if host == "cloudflare":
        import brotli

        data, suffix = brotli.compress(data, quality=9, lgwin=24), ".br"
    else:
        data, suffix = gzip.compress(data, 9, mtime=0), ".gz"
    if len(data) > MAX_FILE:
        sys.exit(f"{target} is larger than 25 MiB")
    target.parent.mkdir(parents=True, exist_ok=True)
    target.with_name(target.name + suffix).write_bytes(data)
    return len(data)


def credits(project: Path, root: Path) -> str:
    """The demo's own readme and every license file in it."""
    files = [project / "README.md"]
    files += sorted(f for f in project.rglob("*") if f.is_file() and "license" in f.name.lower())
    parts = [(root / "LICENSE.md").read_text(encoding="utf-8")]
    for file in files:
        text = file.read_text(encoding="utf-8", errors="replace").strip()
        parts.append(f"{'=' * 72}\n{file.relative_to(root).as_posix()}\n{'=' * 72}\n\n{text}\n")
    return "\n".join(parts)


def assemble(args: argparse.Namespace) -> None:
    out, exports, demos = Path(args.out), Path(args.exports), Path(args.demos)
    if out.exists():
        sys.exit(f"{out} exists already")
    shutil.copytree(HERE / "ui", out)

    builds = {}
    for name, template in (("single", args.template), ("threads", args.threads_template)):
        if not template:
            continue
        folder = f"engine/{args.commit[:10]}-{name}"
        with zipfile.ZipFile(template) as archive:
            script, wasm = archive.read("godot.js"), archive.read("godot.wasm")
            if args.commit.encode() not in wasm:
                sys.exit(f"{template} was not built from {args.commit}")
            if (b"PThread" in script) != (name == "threads"):
                sys.exit(f"{template} is not the {name} template")
            for file in ENGINE_FILES:
                data = archive.read(file)
                if file.endswith(".wasm"):
                    pack(data, out / folder / file, args.host)
                else:
                    (out / folder).mkdir(parents=True, exist_ok=True)
                    (out / folder / file).write_bytes(data)
        builds[name] = {"executable": f"{folder}/godot", "bytes": len(wasm)}

    samples = []
    for sample in SAMPLES:
        web = exports / "web" / sample["id"]
        html = (web / "index.html").read_text(encoding="utf-8")
        config = json.JSONDecoder().raw_decode(html, re.search(r"const GODOT_CONFIG = ", html).end())[0]
        if config.get("renderingDriver") != "webgpu":
            sys.exit(f"{sample['id']} was not exported for WebGPU")
        data = (web / "index.pck").read_bytes()
        baked = data.count(b".webgpu.cache")
        if not baked:
            sys.exit(f"{sample['id']} has no baked shaders")
        folder = f"samples/{sample['id']}"
        sent = pack(data, out / folder / "game.pck", args.host)
        shutil.copy(HERE / "thumbs" / f"{sample['id']}.jpg", out / folder / "thumb.jpg")
        notice = credits(demos / sample["project"], demos) + sample.pop("credits", "")
        (out / folder / "credits.txt").write_text(notice, encoding="utf-8", newline="\n")
        samples.append(sample | {"args": config.get("args", []), "bytes": len(data)})
        print(f"{sample['id']}: {len(data) / 1e6:.1f} MB, {sent / 1e6:.1f} MB sent, {baked} baked")

    if args.host == "cloudflare":
        shutil.copy(HERE / "cloudflare" / "_headers", out / "_headers")
    catalog = {"commit": args.commit, "gzip": args.host == "pages", "builds": builds, "samples": samples}
    (out / "catalog.js").write_text(f"globalThis.CATALOG = {json.dumps(catalog, ensure_ascii=False)};\n", encoding="utf-8", newline="\n")
    total = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    print(f"{len(samples)} samples, {total / 1e6:.0f} MB")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("export")
    for name in ("godot", "template", "demos", "out"):
        p.add_argument(f"--{name}", required=True)
    p.add_argument("--only", nargs="*")
    p = commands.add_parser("assemble")
    for name in ("exports", "demos", "template", "commit", "out"):
        p.add_argument(f"--{name}", required=True)
    p.add_argument("--threads-template")
    p.add_argument("--host", required=True, choices=("pages", "cloudflare"))
    args = parser.parse_args()
    {"export": export, "assemble": assemble}[args.command](args)


if __name__ == "__main__":
    main()
