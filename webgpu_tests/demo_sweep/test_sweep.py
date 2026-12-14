"""Regression probes for the sweep; no browser or engine required."""

from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zipfile

import sweep


class SweepTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.template = self.root / "template.nothreads.zip"
        with zipfile.ZipFile(self.template, "w") as archive:
            archive.writestr("godot.wasm", b"")

    def test_strict_requires_all_filters(self):
        demos = self.root / "demos"
        demos.mkdir()
        args = ["--godot", __file__, "--template", str(self.template), "--strict",
                "--out", str(self.root / "out"), "--demos", str(demos)]
        self.assertEqual(sweep.main(args), 1)
        for demo in ("2d/ok", "mono/skipped"):
            (demos / demo).mkdir(parents=True)
            (demos / demo / "project.godot").touch()
        for unavailable in ("3d/missing", "mono/skipped"):
            self.assertEqual(sweep.main([*args, "--filter", "2d/ok", "--filter", unavailable]), 1)

    def test_template_variant(self):
        preset = self.root / "export_presets.cfg"
        sweep.write_export_presets(preset, str(self.template))
        self.assertIn("variant/extensions_support=false", preset.read_text())
        with zipfile.ZipFile(self.template, "a") as archive:
            archive.writestr("godot.side.wasm", b"")
        sweep.write_export_presets(preset, str(self.template))
        self.assertIn("variant/extensions_support=true", preset.read_text())

    def test_original_export(self):
        index = self.root / "index.html"
        html = 'const GODOT_CONFIG = {"renderingDriver":"webgpu"};'
        index.write_text(html)
        for name in (b".godot/shader_cache/demo.webgpu.cache", b"other.txt"):
            data = b"GDSC" + bytes(20)
            header = struct.pack("<4sI12xIQQ", b"GDPC", 4, 2, 40, 40 + len(data))
            entry = struct.pack("<II", 1, len(name)) + name + struct.pack("<QQ16xI", 0, len(data), 0)
            index.with_suffix(".pck").write_bytes(header + data + entry)
            if name.endswith(b".cache"):
                sweep.verify_fork_export(index)
                self.assertEqual(index.read_text(), html)
            else:
                with self.assertRaisesRegex(ValueError, "No baked"):
                    sweep.verify_fork_export(index)
        index.write_text("const GODOT_CONFIG = {};")
        with self.assertRaisesRegex(ValueError, "unmodified"):
            sweep.verify_fork_export(index)

    def test_navigation_to_present(self):
        root = Path(__file__).resolve().parents[2]
        js = (root / "platform/web/js/libs/library_godot_os.js").read_text()
        runner = Path(__file__).with_name("check.mjs").read_text()
        chrome = runner.split("const INIT_SCRIPT = `", 1)[1].split("`;", 1)[0]
        safari = sweep.SAFARI_HOOK.split("<script>")[1].split("</script>")[0]
        for probe in (chrome, safari):
            code = """
const assert = require('node:assert/strict');
const window = globalThis, navigator = {};
const callbacks = [];
window.addEventListener = () => {};
window.requestAnimationFrame = cb => callbacks.push(cb);
let now = 10;
const performance = { now: () => now };
""" + probe + js[js.index("const GodotBootTrace ="):js.index("autoAddDeps(GodotBootTrace")] + """
const lib = GodotBootTrace;
lib.isEnabled = () => false;
lib.note = () => {};
assert.equal(lib.godot_js_boot_trace_enabled(), 1);
for (let i = 0; i < 120; i++) {
    window.requestAnimationFrame(() => {});
    callbacks.shift()(now);
    now += 16;
}
lib.godot_js_boot_trace_note(3, 0);
assert.equal(window.__sweep.frames, 0);
assert.equal(window.__sweep.firstFrame, null);
lib.godot_js_boot_trace_note(4, 0);
assert.equal(window.__sweep.firstFrame, now);
now += 1100;
lib.godot_js_boot_trace_note(4, 0);
assert.equal(window.__sweep.frames, 2);
assert.equal(window.__sweep.stableFrames, 1);
"""
            subprocess.run(["node", "-e", code], check=True)


if __name__ == "__main__":
    unittest.main()
