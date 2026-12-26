#!/usr/bin/env python3
"""Check shader-baker renderer selection with real Web PCK exports.

Usage: python3 webgpu_tests/shader_baker/check_renderer_mismatch.py /path/to/godot
Requires this fork's editor, a working Forward+ renderer, and the Web export
platform. No export templates are required for --export-pack.
"""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def run(editor, root, *, bake, method=None):
    """Export with the given editor renderer; None is headless."""
    project = root / (method or "headless") / ("enabled" if bake else "disabled")
    project.mkdir(parents=True)
    (project / "project.godot").write_text(
        'config_version=5\n[application]\nconfig/name="Baker renderer selection"\nrun/main_scene="res://main.tscn"\n'
        '[rendering]\nrenderer/rendering_method="forward_plus"\nrenderer/rendering_method.web="mobile"\n'
        'rendering_device/driver.web="webgpu"\n',
        encoding="utf-8",
    )
    (project / "main.tscn").write_text(
        '[gd_scene load_steps=3 format=3]\n[sub_resource type="Shader" id="1"]\n'
        'code = "shader_type canvas_item; void fragment() { COLOR = vec4(0.2, 0.4, 0.6, 1.0); }"\n'
        '[sub_resource type="ShaderMaterial" id="2"]\nshader = SubResource("1")\n'
        '[node name="Main" type="ColorRect"]\nmaterial = SubResource("2")\n',
        encoding="utf-8",
    )
    (project / "export_presets.cfg").write_text(
        '[preset.0]\nname="Web"\nplatform="Web"\nexport_filter="all_resources"\ninclude_filter=""\nexclude_filter=""\n'
        f'[preset.0.options]\nshader_baker/enabled={"true" if bake else "false"}\n',
        encoding="utf-8",
    )
    pack = root / (project.parent.name + "-" + project.name + ".pck")
    args = ["--rendering-method", method] if method else ["--headless"]
    p = subprocess.run(
        [editor, *args, "--audio-driver", "Dummy", "--path", project, "--export-pack", "Web", pack],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=600,
    )
    # Stock Godot 4.7.2 on Windows sometimes crashes while quitting after a finished headless export.
    # Report that crash, but accept it only when the pack was completed.
    finished = pack.is_file() and re.search(r"\[ DONE \]\S*\s+\S*savepack", p.stdout)
    assert finished and p.returncode in (0, 0xC0000005), f"Exit code {p.returncode:#x}\n{p.stdout}"
    if p.returncode:
        print(f"NOTE: the editor crashed while quitting, after the export ({project.parent.name}, bake={bake}).")
    canvas = re.search(rb"shader_cache/CanvasShaderRD/[^\0]+\.webgpu\.cache", pack.read_bytes())
    assert bool(canvas) == (bake and method == "mobile"), f"Baked canvas shaders in the pack: {bool(canvas)}\n{p.stdout}"
    return p.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    args = parser.parse_args()
    editor = args.editor.resolve()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for method in (None, "forward_plus"):
            log = run(editor, root, bake=True, method=method)
            assert "No shaders were baked" in log and "--rendering-method mobile" in log, log
        for method, bake in (("mobile", True), ("forward_plus", False)):
            log = run(editor, root, bake=bake, method=method)
            assert "--rendering-method" not in log, log
    print("PASS: headless and mismatched exports warn, a matching one bakes quietly, disabled baking stays quiet.")


if __name__ == "__main__":
    main()
