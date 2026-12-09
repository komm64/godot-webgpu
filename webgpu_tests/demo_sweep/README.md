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
- `--strict`: Exit with 1 if any demo fails (export failure, GPU or JS errors, or no frame). Used by CI.
- `--jobs <N>`: Export up to `N` demos in parallel (default `1`).
- `--bake`: Enable `shader_baker/enabled=true` in the Web export preset and export with `--rendering-method mobile` (without `--headless`, since shader baking needs a rendering device). Requires an editor built from the same commit as the template (this fork's editor, not stock Godot).
- `--repeat <N>`: Visit each exported demo `N` times in the same browser profile to measure warm caches (default `1`). When `N > 1`, entries are named `<name>#<visit>` (`0..N-1`) and screenshots `shots/<name>_<visit>.png`.
- `--seconds <N>`: Run time per demo after its first frame, before capturing metrics and screenshot (default `15`).
- `--max-seconds <N>`: Longest wait for a demo that is still loading or compiling shaders and has not drawn a frame (default `120`). Pipeline creation is synchronous, so a demo with many materials can take about a minute to draw on a low-end GPU.
- `--chrome <path>`: Chrome executable (Windows default: `C:/Program Files/Google/Chrome/Application/chrome.exe`).
- `--browser {chrome,safari}`: Which browser runs the demos (default `chrome`).
- `--webdriver-port <port>`: Port of a running `safaridriver` for `--browser safari` (default `4444`).

## Safari

Safari exposes no DevTools protocol, so `--browser safari` behaves differently:
`check_safari.py` talks to `safaridriver` over W3C WebDriver, reads a small probe
script (`window.__sweep`) that is injected into the exported `index.html`, and
screenshots the viewport. The probe counts frames and records WebGPU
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
- `web/<name>/index.html`: Exported WebGPU build with `"renderingDriver":"webgpu"` patched into `GODOT_CONFIG`.
- `shots/<name>.png`: Screenshot captured after `--seconds` (`shots/<name>_<visit>.png` when `--repeat > 1`).
- `results.json`: Per-demo JSON records (`name`, `export_ok`, `export_rc`, `first_frame_ms`, `frames`, `gpu_errors`, `js_errors`, `env_errors`, `warnings`, `first_errors`, `shot`, `perf`, `create`, plus `export_log` on export failure). `create` holds every `[PERF] create` console line emitted by the driver.
- `summary.md`: Markdown summary table sorted with failures (and regressions) first, including `First Create (ms)` (`at=<ms>` from the first `create` line, or `-` when absent).

## Error counts

- `gpu_errors`: WebGPU uncaptured errors (validation, out of memory).
- `js_errors`: console errors and exceptions, such as Godot `ERROR:` lines.
- `env_errors`: errors from the headless page, not the engine: 404s, CDP
  timeouts while the page is busy, and
  pointer lock, media or MIDI permission errors. Not counted as failures.
- `warnings`: Godot `WARNING:` lines. Not counted as failures.

Demos that cannot run on the web on any renderer (`mono/` C# projects and
`xr/openxr_*`) are listed as skipped and not exported.

## Compare Mode

Pass `--compare <old-results.json>` to check for regressions against a previous sweep. `summary.md` gains `Compare` and `Regressions` columns flagging:
- `export ok->fail`
- `gpu_errors 0->N`
- `js_errors` increase
- `frames` dropping to `0` when previously `> 0`

Exits with code `1` if any demo regressed (or, with `--strict`, failed), or `0` otherwise.

## CI

`.github/workflows/webgpu_demo_check.yml` runs on pull requests to `4.7` that touch the renderer, the WebGPU driver, or the web platform. It builds a nothreads template without dlink, exports 10 demos with the stock Godot editor of the same version, and runs them in headless Chrome on Mesa's lavapipe (Vulkan on the CPU) with `--strict`. The summary is shown on the run page, and screenshots are uploaded as an artifact.

One more job, `demos-macos`, runs a smaller demo set in Chrome on Metal on `macos-latest`.

There is no Safari job: GitHub's macOS runners expose an "Apple Paravirtual device" GPU without the `apple7` Metal family, and Safari's `requestAdapter()` returns null there, both in macOS Safari and in the iOS Simulator. Run `--browser safari` on a Mac with a real GPU instead. `probe_webgpu_safari.py` checks whether Safari gets an adapter (`--ios-sim iPad` for a booted iPad simulator).
