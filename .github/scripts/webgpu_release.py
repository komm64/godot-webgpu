"""Stage and verify a WebGPU release or a read-only rehearsal."""

import hashlib
import json
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path


def variants(tag, target="template_release"):
    yield "editor", f"godot-webgpu-{tag}-windows-editor.zip", ["platform=windows", "target=editor"]
    for threads in ("no", "yes"):
        for dlink in ("no", "yes"):
            suffix = (".nothreads" if threads == "no" else "") + (".dlink" if dlink == "yes" else "")
            yield f"web-{threads}-{dlink}", f"godot.web.{target}.wasm32{suffix}.zip", [
                "platform=web",
                f"target={target}",
                "webgpu=yes",
                f"threads={threads}",
                f"dlink_enabled={dlink}",
            ]


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def stage(tag, commit, variant):
    _, name, required = next(row for row in variants(tag, os.environ["BUILD_TARGET"]) if row[0] == variant)
    # These are also the platform and target passed to the SCons action.
    flags = [f"platform={os.environ['BUILD_PLATFORM']}", f"target={os.environ['BUILD_TARGET']}"]
    if flags != required[:2]:
        raise ValueError(f"Build platform or target does not match {variant}")
    out = Path("candidate")
    out.mkdir()
    archive = out / name
    if variant == "editor":
        exe = Path("bin/godot.windows.editor.x86_64.exe")
        with zipfile.ZipFile(archive, "x", zipfile.ZIP_DEFLATED) as z:
            z.write(exe, exe.name)
    else:
        shutil.copyfile(Path("bin") / name, archive)
    metadata = {
        "commit": commit,
        "file": name,
        "flags": flags + os.environ["SCONS_FLAGS"].split(),
        "sha256": digest(archive),
    }
    (out / "build.json").write_text(json.dumps(metadata), encoding="utf-8")


def collect(tag, commit):
    out = Path("release")
    out.mkdir()
    assets = []
    for variant, name, required in variants(tag):
        folder = Path("candidates") / f"webgpu-{variant}"
        archive = folder / name
        meta = json.loads((folder / "build.json").read_text(encoding="utf-8"))
        if meta["commit"] != commit or meta["file"] != name or meta["sha256"] != digest(archive):
            raise ValueError(f"Wrong commit, file or SHA-256 for {variant}")
        flags = [flag.split("=", 1)[0] for flag in meta["flags"]]
        if len(set(flags)) != len(flags) or not set(required + ["production=yes"]).issubset(meta["flags"]):
            raise ValueError(f"Unexpected build flags for {variant}")
        with zipfile.ZipFile(archive) as z:
            if variant == "editor":
                payload = ["godot.windows.editor.x86_64.exe"]
            else:
                payload = ["godot.wasm", "godot.js", "godot.html"]
                if ("godot.side.wasm" in z.namelist()) != ("dlink_enabled=yes" in required):
                    raise ValueError(f"Wrong dynamic linking variant for {variant}")
                if "dlink_enabled=yes" in required:
                    payload.append("godot.side.wasm")
            if any(not z.getinfo(item).file_size for item in payload) or z.testzip() is not None:
                raise ValueError(f"Invalid archive for {variant}")
        shutil.copyfile(archive, out / name)
        assets.append(meta)
    manifest = {"tag": tag, "commit": commit, "assets": assets}
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    sha = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    event = os.environ["GITHUB_EVENT_NAME"]
    if event in ("workflow_dispatch", "pull_request"):
        # Branch names can contain path separators. Never label a rehearsal as a release.
        tag_name = f"dry-run-{sha[:12]}"
    elif event == "push" and os.environ["GITHUB_REF_TYPE"] == "tag":
        tag_name = os.environ["GITHUB_REF_NAME"]
    else:
        sys.exit("Expected a tag push, a pull request or a manual dry run")
    if sys.argv[1:] == ["collect"]:
        if sha != os.environ["GITHUB_SHA"]:
            sys.exit("Checked-out commit differs from the workflow commit")
        collect(tag_name, sha)
    elif len(sys.argv) == 3 and sys.argv[1] == "stage":
        stage(tag_name, sha, sys.argv[2])
    else:
        sys.exit("Expected stage <variant> or collect")
