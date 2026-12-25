#!/usr/bin/env python3
"""Check shader-baker renderer selection with real Web PCK exports.

Usage: python3 webgpu_tests/shader_baker/check_renderer_mismatch.py /path/to/godot
Requires this fork's editor, a working Forward+ renderer, and the Web export
platform. No export templates are required for --export-pack.
"""

import argparse
from pathlib import Path
import subprocess
import tempfile


def run(editor, root, *, bake, headless=False):
    project = root / ("headless" if headless else "forward") / ("enabled" if bake else "disabled")
    project.mkdir(parents=True)
    (project / "project.godot").write_text(
        'config_version=5\n[application]\nconfig/name="Baker renderer selection"\nrun/main_scene="res://main.tscn"\n'
        '[rendering]\nrenderer/rendering_method="forward_plus"\nrenderer/rendering_method.web="mobile"\n'
        'rendering_device/driver.web="webgpu"\n',
        encoding="utf-8",
    )
    (project / "main.tscn").write_text('[gd_scene format=3]\n[node name="Main" type="Node"]\n', encoding="utf-8")
    (project / "export_presets.cfg").write_text(
        '[preset.0]\nname="Web"\nplatform="Web"\nexport_filter="all_resources"\ninclude_filter=""\nexclude_filter=""\n'
        f'[preset.0.options]\nshader_baker/enabled={"true" if bake else "false"}\n',
        encoding="utf-8",
    )
    pack = root / (project.parent.name + "-" + project.name + ".pck")
    args = ["--headless"] if headless else ["--rendering-method", "forward_plus"]
    p = subprocess.run(
        [editor, *args, "--audio-driver", "Dummy", "--path", project, "--export-pack", "Web", pack],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=600,
    )
    assert p.returncode == 0 and pack.is_file(), p.stdout
    assert not any(project.glob(".godot/exported/*/shader_baker")), "A skipped bake created a shader cache"
    return p.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    args = parser.parse_args()
    editor = args.editor.resolve()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        log = run(editor, root, bake=True, headless=True)
        assert "Shader baker requires a RenderingDevice renderer" in log, log
        log = run(editor, root, bake=True)
        assert 'export uses the "mobile" renderer' in log and "--rendering-method mobile" in log, log
        log = run(editor, root, bake=False)
        assert "Shader baker skipped:" not in log and "Shader baker requires" not in log, log
    print("PASS: enabled headless and mismatched exports warn; disabled baking stays quiet.")


if __name__ == "__main__":
    main()
