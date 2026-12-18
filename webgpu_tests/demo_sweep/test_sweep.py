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

    def test_chrome_grab_waits_for_present(self):
        runner = Path(__file__).with_name("check.mjs").read_text()
        probe = runner.split("const INIT_SCRIPT = `", 1)[1].split("`;", 1)[0]
        code = """
const assert = require('node:assert/strict');
const window = globalThis, navigator = {};
let now = 0;
const performance = { now: () => now };
const GPUTextureUsage = { RENDER_ATTACHMENT: 1, COPY_SRC: 2 };
const GPUBufferUsage = { COPY_DST: 4, MAP_READ: 8 }, GPUMapMode = { READ: 1 };
const texture = { width: 8, height: 1, format: 'rgba8unorm' };
class GPUCanvasContext { configure() {} getCurrentTexture() { return texture; } }
class GPUQueue { submit() {} }
let copies = 0, destroyed = 0, complete, fail;
const device = {
    queue: new GPUQueue(),
    pushErrorScope() {}, async popErrorScope() { return null; },
    createCommandEncoder: () => ({ copyTextureToBuffer() { copies++; }, finish() {} }),
    createBuffer: () => ({
        mapAsync: () => new Promise((resolve, reject) => { complete = resolve; fail = reject; }),
        getMappedRange: () => new Uint8Array(256).fill(255, 28),
        destroy() { destroyed++; }
    })
};
class ImageData { data = new Uint8Array(32); }
const document = { createElement: () => ({
    getContext: () => ({ putImageData() {} }), toDataURL: () => 'png'
}) };
const requestAnimationFrame = () => {};
""" + probe + """
(async () => {
    const ctx = new GPUCanvasContext();
    ctx.configure({ device });
    ctx.getCurrentTexture();
    const s = window.__sweep;
    window.__godotSweepPresent();
    complete();
    await new Promise(setImmediate);
    assert.equal(s.backup.first.png, 'png'); // Static scenes may never present again.
    assert.equal(JSON.stringify(s).includes('png'), false);
    now = 210;
    window.__godotSweepPresent();
    const completeWarm = complete;
    s.grabWanted = true;
    device.queue.submit([]);
    device.queue.submit([]);
    assert.equal(copies, 2); // Mid-frame submissions are not presents.
    window.__godotSweepPresent();
    await Promise.resolve();
    for (let i = 0; i < 20; i++) window.__godotSweepPresent();
    assert.equal(copies, 3); // A slow map is still in flight.
    complete();
    await new Promise(setImmediate);
    assert.equal(s.canvas.png, 'png');
    assert.equal(s.canvas.sd, 127.5);
    completeWarm();
    await new Promise(setImmediate);
    assert.equal(s.canvas.source, 'requested'); // Late backup cannot replace it.
    assert.equal(s.backup.warm.source, 'warm');
    assert.equal(destroyed, 3);
    s.grabWanted = true;
    window.__godotSweepPresent();
    await Promise.resolve();
    fail(new Error('map failed'));
    await new Promise(setImmediate);
    assert.match(s.canvas.error, /map failed/);
    assert.equal(destroyed, 4);
})().catch(e => { console.error(e); process.exitCode = 1; });
"""
        subprocess.run(["node", "-e", code], check=True)

    def test_chrome_holds_frames_while_gpu_is_behind(self):
        runner = Path(__file__).with_name("check.mjs").read_text()
        probe = runner.split("const INIT_SCRIPT = `", 1)[1].split("`;", 1)[0]
        code = """
const assert = require('node:assert/strict');
const window = globalThis, navigator = {}, performance = { now: () => 0 };
let native = new Map(), nextNative = 1;
window.requestAnimationFrame = (cb) => { native.set(nextNative, cb); return nextNative++; };
window.cancelAnimationFrame = (id) => native.delete(id);
const vsync = () => { const due = native; native = new Map(); for (const cb of due.values()) cb(0); };
""" + probe + """
(async () => {
    const finish = [];
    const s = window.__sweep;
    s.device = { queue: { onSubmittedWorkDone: () => new Promise((resolve) => finish.push(resolve)) } };
    let frames = 0;
    const frame = () => { frames++; window.__godotSweepPresent(); window.requestAnimationFrame(frame); };
    window.requestAnimationFrame(frame);
    for (let i = 0; i < 10; i++) vsync();
    assert.equal(frames, 3);
    finish.shift()();
    await new Promise(setImmediate);
    for (let i = 0; i < 10; i++) vsync();
    assert.equal(frames, 4);
    // Cancelling still works after the callback has been held back.
    let called = false;
    const id = window.requestAnimationFrame(() => { called = true; });
    vsync();
    window.cancelAnimationFrame(id);
    while (finish.length) finish.shift()();
    await new Promise(setImmediate);
    vsync();
    assert.equal(called, false);
    assert.equal(frames, 5);
})().catch(e => { console.error(e); process.exitCode = 1; });
"""
        subprocess.run(["node", "-e", code], check=True)

    def test_shot_source_in_summary(self):
        shot = self.root / "shot.png"
        shot.touch()
        result = sweep.map_check_json({"shot": str(shot), "shot_source": "first", "frames": 1}, self.root)
        sweep.write_summary_md(self.root, [dict(result, name="still", export_ok=True)], None)
        self.assertIn("[first](shot.png)", (self.root / "summary.md").read_text())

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
