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
class GPUCanvasContext { canvas = { isConnected: true }; configure() {} getCurrentTexture() { return texture; } }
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
    const s = window.__sweep;
    const present = async () => { ctx.getCurrentTexture(); device.queue.submit([]); await Promise.resolve(); };
    await present();
    complete();
    await new Promise(setImmediate);
    assert.equal(s.backup.first.png, 'png'); // Static scenes may never present again.
    assert.equal(JSON.stringify(s).includes('png'), false);
    now = 210;
    await present();
    const completeWarm = complete;
    s.grabWanted = true;
    ctx.getCurrentTexture();
    device.queue.submit([]);
    device.queue.submit([]);
    assert.equal(copies, 2); // Mid-frame submissions are not presents.
    await Promise.resolve();
    for (let i = 0; i < 20; i++) await present();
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
    await present();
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
const vsync = async () => {
    const due = native; native = new Map();
    for (const cb of due.values()) { cb(0); await Promise.resolve(); }
};
class GPUCanvasContext { canvas = { isConnected: true }; configure() {} getCurrentTexture() { return {}; } }
const GPUTextureUsage = {};
""" + probe + """
(async () => {
    const finish = [];
    const s = window.__sweep;
    const ctx = new GPUCanvasContext();
    // This device cannot copy the screenshots, which does not matter here.
    ctx.configure({ device: { queue: { onSubmittedWorkDone: () => new Promise((resolve) => finish.push(resolve)) } } });
    let frames = 0;
    const frame = () => { frames++; ctx.getCurrentTexture(); window.requestAnimationFrame(frame); };
    window.requestAnimationFrame(frame);
    for (let i = 0; i < 10; i++) await vsync();
    assert.equal(frames, 3);
    finish.shift()();
    await new Promise(setImmediate);
    for (let i = 0; i < 10; i++) await vsync();
    assert.equal(frames, 4);
    // Cancelling still works after the callback has been held back.
    let called = false;
    const id = window.requestAnimationFrame(() => { called = true; });
    await vsync();
    window.cancelAnimationFrame(id);
    while (finish.length) finish.shift()();
    await new Promise(setImmediate);
    await vsync();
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

    def test_check_project_detection(self):
        yes = self.root / "yes"
        yes.mkdir()
        (yes / "helper.gd").write_text('func f():\n\tprint("Thing check: passed")\n')
        no = self.root / "no"
        no.mkdir()
        (no / "main.gd").write_text('func f():\n\tprint("ok")\n')
        empty = self.root / "empty"
        empty.mkdir()
        self.assertTrue(sweep.is_check_project(yes))
        self.assertFalse(sweep.is_check_project(no))
        self.assertFalse(sweep.is_check_project(empty))

        tests_root = Path(__file__).resolve().parents[1]
        for name in ("render_state", "texture_access", "texture_array_upload", "texture_transfer", "vertex_streams"):
            self.assertTrue(sweep.is_check_project(tests_root / name), name)
        for name in ("readback_check", "gpu_churn", "depth_texture"):
            self.assertFalse(sweep.is_check_project(tests_root / name), name)

    def test_check_result_in_summary(self):
        passed = sweep.map_check_json(
            {"frames": 3, "result": "Render state check: passed", "first_errors": []}, self.root
        )
        warned = sweep.map_check_json(
            {"frames": 3, "warnings": 1, "result": "Texture transfer check: passed",
             "first_errors": ["[warn] ERROR: expected skip"]}, self.root
        )
        failed = sweep.map_check_json(
            {"frames": 3, "js_errors": 1, "result": "Render state check: FAILED (a)",
             "first_errors": ["Render state check: FAILED (a)", "FAILED: a: got 1 expected 2"]}, self.root
        )
        gpu_bad = sweep.map_check_json(
            {"frames": 3, "gpu_errors": 1, "result": "Render state check: passed",
             "first_errors": ["[gpu] validation error"]}, self.root
        )
        normal = sweep.map_check_json({"frames": 3, "first_errors": []}, self.root)
        self.assertEqual(passed["result"], "Render state check: passed")
        self.assertIsNone(normal["result"])

        rows = [
            dict(passed, name="passed", export_ok=True),
            dict(warned, name="warned", export_ok=True),
            dict(failed, name="failed", export_ok=True),
            dict(gpu_bad, name="gpu_bad", export_ok=True),
            dict(normal, name="normal", export_ok=True),
        ]
        sweep.write_summary_md(self.root, rows, None)
        md = (self.root / "summary.md").read_text()
        self.assertIn("| passed | ok | 3 (0) | - | 0 | 0 | - | Render state check: passed |", md)
        self.assertIn("| warned | ok | 3 (0) | - | 0 | 0 | - | Texture transfer check: passed; [warn] ERROR: expected skip |", md)
        self.assertIn("| failed | ok | 3 (0) | - | 0 | 1 | - | Render state check: FAILED (a); FAILED: a: got 1 expected 2 |", md)
        self.assertIn("| gpu_bad | ok | 3 (0) | - | 1 | 0 | - | [gpu] validation error |", md)
        self.assertIn("| normal | ok | 3 (0) | - | 0 | 0 | - | - |", md)

    def test_skipped_checks_in_summary(self):
        lines = ["skipped: sdfgi: no device support", "skipped part: debug_draw: wireframe: not on the web"]
        item = sweep.map_check_json(
            {"frames": 3, "result": "Scene effects check: passed", "skipped_checks": lines}, self.root
        )
        self.assertEqual(item["skipped_checks"], lines)
        self.assertEqual(sweep.map_check_json({"frames": 3}, self.root)["skipped_checks"], [])
        row = dict(item, name="scene", export_ok=True)
        self.assertFalse(sweep.is_failure(row))
        sweep.write_summary_md(self.root, [row], None)
        md = (self.root / "summary.md").read_text()
        self.assertIn("Passed: **1** | Failed: **0**", md)
        for line in lines:
            self.assertIn(f"- scene: {line}", md)

    def test_check_result_evaluation(self):
        runner = Path(__file__).with_name("check.mjs").read_text()
        code = runner[runner.index("const WARNING_RE ="):runner.index("// A leak:")] + """
const assert = require('node:assert/strict');

// Engine ERROR: before passed becomes a warning; after passed stays an error.
let out = evaluateErrors({
    jsErrors: ['ERROR: intentional skip', '   at: fn (driver.cpp:1)', 'WARNING: mild'],
    expectResult: true,
    resultLine: 'Texture transfer check: passed',
    resultErrorIdx: 2,
});
assert.equal(out.js_errors, 0);
assert.equal(out.gpu_errors, 0);
assert.equal(out.warnings, 2);
assert.equal(out.result, 'Texture transfer check: passed');

out = evaluateErrors({
    jsErrors: ['ERROR: before', 'ERROR: after'],
    expectResult: true,
    resultLine: 'Texture transfer check: passed',
    resultErrorIdx: 1,
});
assert.equal(out.js_errors, 1);
assert.equal(out.warnings, 1);
assert.deepEqual(out.first_errors, ['[js] ERROR: after', '[warn] ERROR: before']);

// Uncaught JS exceptions and uncaptured WebGPU errors stay failures even before passed.
out = evaluateErrors({
    gpuErrors: ['Validation failed'],
    uncaughtErrors: ['ERROR: uncaught boom'],
    jsErrors: ['ERROR: intentional'],
    expectResult: true,
    resultLine: 'Render state check: passed',
    resultErrorIdx: 1,
});
assert.equal(out.gpu_errors, 1);
assert.equal(out.js_errors, 1);
assert.equal(out.warnings, 1);

// FAILED puts the result line and FAILED: lines first, ahead of earlier noise.
out = evaluateErrors({
    jsErrors: ['WARNING: noisy', 'ERROR: earlier error'],
    expectResult: true,
    resultLine: 'Render state check: FAILED (a, b)',
    resultErrorIdx: 2,
    failedLines: ['FAILED: a: got 1 expected 2', 'FAILED: b: got 3 expected 4'],
});
assert.equal(out.js_errors, 2);
assert.equal(out.result, 'Render state check: FAILED (a, b)');
assert.deepEqual(out.first_errors.slice(0, 3), [
    'Render state check: FAILED (a, b)',
    'FAILED: a: got 1 expected 2',
    'FAILED: b: got 3 expected 4',
]);

// Skipped checks are listed and are no failures.
const skippedLines = ['skipped: sdfgi: no support', 'skipped part: debug_draw: wireframe: not on the web'];
for (const line of skippedLines) assert.match(line, SKIPPED_LINE_RE);
for (const line of ['ok: skipped', 'FAILED: skipped: a', 'skipped']) assert.doesNotMatch(line, SKIPPED_LINE_RE);
out = evaluateErrors({ expectResult: true, resultLine: 'Scene effects check: passed', skippedLines });
assert.equal(out.js_errors, 0);
assert.deepEqual(out.skipped_checks, skippedLines);
assert.deepEqual(out.first_errors, []);
assert.deepEqual(evaluateErrors({ skippedLines }).skipped_checks, []);

// Missing result line is a failure with the expected message first.
out = evaluateErrors({
    jsErrors: ['WARNING: noisy'],
    expectResult: true,
    resultLine: null,
});
assert.equal(out.js_errors, 1);
assert.equal(out.result, null);
assert.equal(out.first_errors[0], 'No result line from the check project');

// Without --expect-result, nothing changes and result is null.
out = evaluateErrors({
    jsErrors: ['ERROR: real error'],
    expectResult: false,
    resultLine: 'Render state check: passed',
    resultErrorIdx: 1,
});
assert.equal(out.js_errors, 1);
assert.equal(out.warnings, 0);
assert.equal(out.result, null);
"""
        subprocess.run(["node", "-e", code], check=True)

    def test_forward_plus_fallback_is_an_error(self):
        runner = Path(__file__).with_name("check.mjs").read_text()
        code = runner[runner.index("const WARNING_RE ="):runner.index("// A leak:")] + """
const assert = require('node:assert/strict');
const fallback = 'WARNING: Platform supports less than 48 textures per stage which is less than required by the '
    + 'Clustered renderer. Defaulting to Mobile renderer.';
const out = classify([fallback, '   at: RendererCompositorRD (renderer_compositor_rd.cpp:378)', 'WARNING: other',
    'WebGPU error: invalid', 'WebGPU device lost: unknown gone']);
assert.deepEqual(out, { errors: [fallback, 'WebGPU device lost: unknown gone'], warnings: ['WARNING: other'],
    env: [], gpu: ['WebGPU error: invalid'] });
"""
        subprocess.run(["node", "-e", code], check=True)

    def test_navigation_to_present(self):
        # Runs the engine's own frame loop, so that the probes keep fitting it.
        root = Path(__file__).resolve().parents[2]
        js = (root / "platform/web/js/libs/library_godot_webgpu.js").read_text()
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
const GPUTextureUsage = {};
class GPUCanvasContext {
    constructor(isConnected) { this.canvas = { isConnected }; }
    configure() {}
    getCurrentTexture() { return {}; }
}
const runtimeKeepalivePush = () => {};
""" + probe + js[js.index("const GodotWebGPU ="):js.index("autoAddDeps(GodotWebGPU")] + """
const lib = Object.assign(GodotWebGPU, GodotWebGPU.$GodotWebGPU);
const s = window.__sweep;
const canvas = new GPUCanvasContext(true), reader = new GPUCanvasContext(false);
let draw = () => {};
const tick = async () => {
    now += 16;
    callbacks.shift()?.(now);
    await new Promise(setImmediate);
};
(async () => {
    lib.getRawFunc = (frame) => frame;
    lib.godot_js_webgpu_loop_start(() => draw());
    for (let i = 0; i < 120; i++) await tick();
    draw = () => reader.getCurrentTexture(); // Reading a buffer back is no present.
    await tick();
    assert.equal(s.frames, 0);
    assert.equal(s.firstFrame, null);
    draw = () => {
        canvas.getCurrentTexture();
        canvas.getCurrentTexture();
        assert.equal(s.frames, 0); // The frame is not submitted yet.
        lib.godot_js_webgpu_hold();
    };
    await tick();
    assert.equal(s.frames, 1);
    assert.equal(s.firstFrame, now);
    // The GPU is late: the loop starts the next frame between two animation frames.
    draw = () => canvas.getCurrentTexture();
    await tick();
    assert.equal(s.frames, 1);
    now += 1100;
    lib.godot_js_webgpu_release();
    await new Promise(setImmediate);
    assert.equal(s.frames, 2);
    assert.equal(s.stableFrames, 1);
})().catch(e => { console.error(e); process.exitCode = 1; });
"""
            subprocess.run(["node", "-e", code], check=True)


if __name__ == "__main__":
    unittest.main()
