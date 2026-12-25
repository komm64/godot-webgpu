#!/usr/bin/env python3
"""Run six Web PCK exports using this fork's editor (Mobile renderer, no web template needed).

    python3 webgpu_tests/wgsl_cache/check_incremental_bake.py /path/to/godot

Requires a working RenderingDevice. Do not use --headless: the dummy renderer skips baking.
"""

import argparse
import os
import struct
import subprocess
import tempfile
from pathlib import Path
from urllib.parse import unquote


def read_shaders(pack):
    # Read the actual payloads from our own unencrypted v4 PCK, not just the export cache.
    data = pack.read_bytes()
    magic, version, flags, base, pos = struct.unpack_from("<4sI12xIQQ", data)
    assert (magic, version, flags) == (b"GDPC", 4, 2), "Unexpected PCK format"
    count = struct.unpack_from("<I", data, pos)[0]
    pos += 4
    shaders = {}
    for _ in range(count):
        length = struct.unpack_from("<I", data, pos)[0]
        pos += 4
        path = data[pos : pos + length].rstrip(b"\0").decode()
        pos += length
        offset, size, file_flags = struct.unpack_from("<QQ16xI", data, pos)
        pos += 36
        if path.endswith(".webgpu.cache"):
            key = path.removeprefix(".godot/shader_cache/")
            assert not file_flags and key not in shaders and size > 0 and base + offset + size <= len(data), path
            shaders[key] = data[base + offset : base + offset + size]
    assert shaders, "No baked WebGPU shaders in PCK. Check editor build and RenderingDevice."
    return shaders


def check(editor, work):
    project = work / "project"
    project.mkdir()

    def write(name, text):
        (project / name).write_bytes(text.encode())

    manifests = []

    def export(step):
        print(f"Export: {step}", flush=True)
        pack = work / f"{step}.pck"
        cmd = [editor, "--path", project, "--rendering-method", "mobile", "--audio-driver", "Dummy"]
        subprocess.run([*cmd, "--export-pack", "Web", pack], check=True, timeout=600)
        shaders = read_shaders(pack)
        (manifest,) = (project / ".godot/exported").glob("*/shader_baker/*/webgpu/file_cache")
        manifests.append((step, manifest.read_text().splitlines(), sorted(shaders)))
        for key, payload in shaders.items():
            source = (manifest.parent / key).resolve()
            assert source.is_relative_to(manifest.parent.resolve()) and source.read_bytes() == payload, key
        # Built-in shaders may differ with editor startup state. Track this fixture's canvas materials.
        return {key: blob for key, blob in shaders.items() if key.startswith("CanvasShaderRD/")}, manifest

    write(
        "project.godot",
        """\
config_version=5
[application]
config/name="Incremental shader bake"
run/main_scene="res://main.tscn"
[rendering]
renderer/rendering_method="mobile"
renderer/rendering_method.web="mobile"
rendering_device/driver.web="webgpu"
""",
    )
    write(
        "export_presets.cfg",
        """\
[preset.0]
name="Web"
platform="Web"
export_filter="all_resources"
include_filter=""
exclude_filter=""
[preset.0.options]
shader_baker/enabled=true
""",
    )
    write(
        "main.tscn",
        """\
[gd_scene load_steps=3 format=3]

[sub_resource type="Shader" id="Shader_keep"]
code = "shader_type canvas_item; void fragment() { COLOR = vec4(0.18, 0.27, 0.39, 1.0); }"

[sub_resource type="ShaderMaterial" id="Material_keep"]
shader = SubResource("Shader_keep")

[node name="Root" type="ColorRect"]
material = SubResource("Material_keep")
""",
    )
    base, manifest = export("base")
    write(
        "added.tres",
        """\
[gd_resource type="ShaderMaterial" load_steps=2 format=3]

[ext_resource type="Shader" path="res://added.gdshader" id="1"]

[resource]
shader = ExtResource("1")
""",
    )
    write(
        "added.gdshader",
        """\
shader_type canvas_item;
#include "nested.gdshaderinc"
void fragment() { COLOR = vec4(tint, 0.25, 0.50, 1.0); }
""",
    )
    write("nested.gdshaderinc", '#include "leaf.gdshaderinc"\n')
    write("leaf.gdshaderinc", "const float tint = 0.20;\n")
    added, _ = export("add")
    assert added.keys() > base.keys(), "Lost the retained material or skipped the new one"

    leaf = project / "leaf.gdshaderinc"
    before = leaf.stat()
    write(leaf.name, "const float tint = 0.70;\n")
    os.utime(leaf, ns=(before.st_atime_ns, before.st_mtime_ns))
    assert leaf.stat().st_mtime_ns == before.st_mtime_ns, "Could not preserve include mtime"
    edited, manifest = export("edit")
    assert edited.keys() > base.keys()
    assert (added.keys() - base.keys()).isdisjoint(edited), "Stale material after same-mtime nested include edit"

    rows = (manifest.parents[3] / "file_cache").read_text().splitlines()
    (scene,) = [row for row in rows if row.startswith("res://main.tscn::")]
    records = [unquote(field).splitlines() for field in scene.split("::")[4:]]
    (keep,) = [key for record in records for key in record[2:] if key in base]
    blob = manifest.parent / keep

    assert edited[keep] == added[keep] == base[keep], "Lost retained material payload"

    for name in ("added.tres", "added.gdshader", "nested.gdshaderinc", "leaf.gdshaderinc"):
        (project / name).unlink()
    deleted, _ = export("delete")
    assert deleted.keys() == base.keys() and deleted[keep] == base[keep], "Unexpected material after deletion"

    blob.unlink()
    repaired, _ = export("missing")
    assert repaired.keys() == deleted.keys() and repaired[keep] == blob.read_bytes(), "Missing blob not regenerated"
    (project / ".godot").rename(work / "previous-cache")
    clean, _ = export("clean")
    # Recompiled shader containers can have different padding; compare paths, not freshly serialized bytes.
    assert deleted.keys() == clean.keys(), "Incremental and clean canvas shader sets differ"
    for step, listed, packed in manifests:
        assert listed == packed, f"{step}: manifest and PCK differ"
    print("PASS: incremental WebGPU shader bake")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O to enable assertions")
    with tempfile.TemporaryDirectory() as directory:
        check(args.editor.resolve(), Path(directory))
