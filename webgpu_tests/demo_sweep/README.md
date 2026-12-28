# WebGPU Demo Sweep

Self-contained regression sweep tool for exporting `godot-demo-projects` to WebGPU and verifying them in headless Chrome via CDP. Uses only Python 3 stdlib and Node.js 22+ built-ins (`WebSocket`, `fetch`).

## Usage

```bash
python webgpu_tests/demo_sweep/sweep.py \
  --godot <godot-editor-exe> \
  --template <webgpu-template.zip> \
  --demos <godot-demo-projects-dir> \
  --out <output-dir> \
  [--filter <substring>] \
  [--chrome <chrome-exe>] \
  [--port 8860] \
  [--cdp-port 9360] \
  [--seconds 15] \
  [--max-seconds 120] \
  [--jobs 1] \
  [--bake] \
  [--repeat 1] \
  [--compare <old-results.json>] \
  [--strict]
```

Key options:
- `--filter <substring>`: Run only demos whose relative path contains `<substring>`. Repeat it to run several.
- `--strict`: Exit with 1 if no runnable demo is selected, a filter has no runnable match, or any demo fails (export failure, GPU or JS errors, or no frame). Used by CI.
- `--jobs <N>`: Export up to `N` demos in parallel (default `1`).
- `--bake`: Enable `shader_baker/enabled=true` in the Web export preset and export with `--rendering-method mobile` (without `--headless`, since shader baking needs a rendering device). Requires an editor built from the same commit as the template (this fork's editor, not stock Godot).
- `--repeat <N>`: Visit each exported demo `N` times in the same browser profile to measure warm caches (default `1`). When `N > 1`, entries are named `<name>#<visit>` (`0..N-1`) and screenshots `shots/<name>_<visit>.png`.
- `--seconds <N>`: Run time per demo after its first frame, before capturing metrics and screenshot (default `15`).
- `--max-seconds <N>`: Longest wait for a demo that is still loading or compiling shaders and has not drawn a frame (default `120`). The first frame waits until every pipeline it uses is compiled, so a demo with many materials can take a while to draw on a low-end or software GPU.
- `--chrome <path>`: Chrome executable (Windows default: `C:/Program Files/Google/Chrome/Application/chrome.exe`).
- `--browser {chrome,safari}`: Which browser runs the demos (default `chrome`).
- `--webdriver-port <port>`: Port of a running `safaridriver` for `--browser safari` (default `4444`).

`SWEEP_GPU_FLAGS` (space-separated) replaces the GPU flags passed to Chrome. On Linux the default is Chrome's software GPU (SwiftShader), also on a machine with a real GPU.

## Safari

Safari exposes no DevTools protocol, so `--browser safari` behaves differently:
`check_safari.py` talks to `safaridriver` over W3C WebDriver, reads a small probe
script (`window.__sweep`) that is injected into the exported `index.html`, and
screenshots the viewport. The probe counts engine presents and records WebGPU
`uncapturederror` events and uncaught exceptions. The screenshot's pixel
standard deviation is checked the same way as Chrome's canvas grab: `sd < 0.5`
means the page is one color (blank).

Safari must already be running with automation enabled
(`sudo safaridriver --enable`) and a `safaridriver` listening on
`--webdriver-port`. If Safari has no WebGPU, the run reports it as a
failure rather than silently passing.

## Outputs

Written under `--out`:
- `work/<name>/`: Temporary patched copy of each demo (`project.godot` + `export_presets.cfg`).
- `web/<name>/index.html`: Exported WebGPU build with `"renderingDriver":"webgpu"` patched into `GODOT_CONFIG` (except in the fork smoke lane).
- `shots/<name>.png`: Screenshot captured after `--seconds` (`shots/<name>_<visit>.png` when `--repeat > 1`).
- `results.json`: Per-demo JSON records (`name`, `export_ok`, `export_rc`, `first_frame_ms`, `frames`, `stable_frames`, `gpu_errors`, `js_errors`, `env_errors`, `warnings`, `first_errors`, `result`, `skipped_checks`, `shot`, `shot_source`, `gpu_live`, plus `export_log` on export failure).
- `summary.md`: Markdown summary table sorted with failures (and regressions) first.

### Chrome screenshot sources

`shot_source` in `results.json` and the screenshot link in `summary.md` distinguish:
- `requested`: a GPU copy at an engine present after the measurement window.
- `first`: the first present, which may be the only one for an idle scene.
- `warm`: one early present at least 200 ms after the first, not a warm-cache visit.
- `compositor`: a browser screenshot when the GPU image was unavailable. This can be black on headless Linux.

The sweep holds the next animation frame back while more than two presented
frames are unfinished on the GPU, because the final readback waits behind all of
them. The engine already waits at `frame_queue_size` frames (2 by default), so
this only affects projects that raise it.

Chrome records the first-present time before the two bounded backup captures.
They can still affect throughput; this is a correctness sweep, not a benchmark.
If the final readback times out, the sweep can save a nonuniform backup and
records the missing readback as an environment error. It never substitutes a
backup for a completed blank image. Compare like sources when inspecting
screenshots manually; `--compare` checks counts and exports, not pixels.

## Capturing a frame inside a page

`capture_frame.js` is a classic script for recorders that cannot use DevTools. It keeps the first frame that is not one flat color, also when the project draws only once (`low_processor_mode`). It patches nothing: the page reports the calls. Attach it before the engine starts, so that the first draw is not missed:

```js
const { device } = await Engine.requestWebGPUDevice();
const canvas = document.getElementById('canvas');
const context = canvas.getContext('webgpu'); // The engine gets the same object.
const capture = createFrameCapture(document, 640); // Longest side of the picture.
function after(object, method, report) {
	const original = object[method];
	object[method] = function (...args) {
		const result = original.apply(this, args);
		report();
		return result;
	};
}
after(context, 'getCurrentTexture', () => capture.acquire(canvas));
after(device.queue, 'submit', () => capture.submit());

const engine = new Engine({ ...GODOT_CONFIG, canvas, preinitializedWebGPUDevice: device });
await engine.startGame();
await new Promise((resolve) => setTimeout(resolve, 5000)); // Let the project settle.
const picture = capture.picture(); // JPEG data URL, or null if every frame was flat.
```

Every submit after an acquisition replaces the copy until the next acquisition. If the page also submits work after the frame was presented, don't report those submits: the canvas may read as blank by then.

Run its tests with `node --test webgpu_tests/demo_sweep/capture_frame.test.js`.

## Error counts

- `gpu_errors`: WebGPU uncaptured errors (validation, out of memory).
- `js_errors`: console errors and exceptions, such as Godot `ERROR:` lines.
  Also the warning `Defaulting to Mobile renderer`: the page asked for Forward+,
  but the adapter offers fewer than 48 sampled textures per stage.
- `env_errors`: errors from the headless page, not the engine: 404s, CDP
  timeouts while the page is busy, and
  pointer lock, media or MIDI permission errors. Not counted as failures.
- `warnings`: Godot `WARNING:` lines. Not counted as failures.

Demos that cannot run on the web on any renderer (`mono/` C# projects and
`xr/openxr_*`) are listed as skipped and not exported.

## Check projects

A project is treated as a self-checking test if any `.gd` file in its directory contains `check: passed`. In Chrome, `sweep.py` passes `--expect-result` to `check.mjs` (`--browser safari` ignores it).

- `check.mjs` watches all console output (including `console.log`) for `/ check: (passed|FAILED)/` and ends the run about one second after that line arrives instead of waiting `--seconds`.
- Missing that line within `--max-seconds` + `--seconds`, printing `FAILED`, drawing no frames, an uncaptured WebGPU error, or an uncaught JavaScript exception all fail the project. On `FAILED`, `first_errors` starts with the result line and any `FAILED:` lines.
- Because these projects often draw nothing and provoke engine errors on purpose, a blank canvas is allowed and engine `ERROR:` lines printed before `passed` are counted as warnings.
- The matched line is stored in `result` in `results.json` and shown in the errors column of `summary.md` when the project passes.
- Lines starting with `skipped:` or `skipped part:` are stored in `skipped_checks` and listed below the table in `summary.md`. They do not fail the project.
- Check projects run with the Mobile renderer. The exceptions are listed in `FORWARD_PLUS_CHECKS` in `sweep.py` and always run with Forward+. The names in that list start with `checks_`, so they match only when the projects are in a `checks/` folder under `--demos`, as in CI. A new project that needs Forward+ must be added there.

In CI, both jobs automatically copy every check project under `webgpu_tests/` into `/tmp/demos/checks/<name>` and run `--filter checks/`.

## Compare Mode

Pass `--compare <old-results.json>` to check for regressions against a previous sweep. `summary.md` gains `Compare` and `Regressions` columns flagging:
- `export ok->fail`
- `gpu_errors 0->N`
- `js_errors` increase
- `frames` dropping to `0` when previously `> 0`

Exits with code `1` if any demo regressed (or, with `--strict`, failed), or `0` otherwise.

## CI

`.github/workflows/webgpu_demo_check.yml` runs on pull requests to `4.8` that touch the renderer, the WebGPU driver, or the web platform. It builds a nothreads template without dlink, exports a representative selection and local checks with the stock Godot editor of the same version, and runs them in headless Chrome on its bundled SwiftShader (Vulkan on the CPU) with `--strict`. Chrome does not offer Mesa's lavapipe to WebGPU, and gives SwiftShader too few textures per stage for the 3D shaders unless `--disable-dawn-features=tiered_adapter_limits` is set. The summary is shown on the run page, and screenshots are uploaded as an artifact.

One more job, `demos-macos`, runs a smaller demo set in Chrome on Metal on `macos-latest`.

There is no Safari job: GitHub's macOS runners expose an "Apple Paravirtual device" GPU without the `apple7` Metal family, and Safari's `requestAdapter()` returns null there, both in macOS Safari and in the iOS Simulator. Run `--browser safari` on a Mac with a real GPU instead. `probe_webgpu_safari.py` checks whether Safari gets an adapter (`--ios-sim iPad` for a booted iPad simulator).

## Fork-editor smoke lane (separate from the stock-editor PR check)

From the repository root, supply a **matching fork editor and template** and a display with a working RenderingDevice. The project copy selects Forward+ and enables shader baking. The exported HTML is not modified. The run rejects exports without WebGPU in the original launch config or a baked WebGPU cache in the plain PCK.

```sh
python3 webgpu_tests/demo_sweep/sweep.py --fork-forward-plus \
  --godot "$FORK_EDITOR" --template "$WEB_TEMPLATE" --demos "$DEMOS" \
  --out /tmp/forward-plus --filter 3d/squash_the_creeps --max-seconds 240
```

The probes need no hook in the template. They count a present when the engine has acquired the canvas texture and submitted the frame. `first_frame_ms` is navigation to the first such present, not compositor latency. `frames` counts these presents and `stable_frames` counts the subset at least one second after the first. Neither substitutes for image validation. Run `python3 webgpu_tests/demo_sweep/test_sweep.py` for browser-free regression probes (requires Node.js).
