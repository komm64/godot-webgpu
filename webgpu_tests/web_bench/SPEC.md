# Web bench — shared spec

A public page where anyone runs a short Godot benchmark in their browser with
WebGPU, gets a score, can share it on social media, and can opt in to sending
the results (plus debug info) to us.

Three parts, each in its own directory:

| Dir | What | Test |
|---|---|---|
| `project/` | Godot 4.7 project: benchmark scenes + ramp controller | headless run prints results |
| `site/` | Static page: consent, runner iframes, score, share | `node --test webgpu_tests/web_bench/site/test` |
| `worker/` | Cloudflare Worker + D1: receive reports, stats, share page | `node --test webgpu_tests/web_bench/worker/test` |

No third-party assets. All visuals are generated in code (meshes, materials,
gradients, procedural textures). No new npm dependencies (Node 22 built-ins only).

## 1. Godot project (`project/`)

- `project.godot`: `config/name="[godot-webgpu] Web Bench"`, main scene
  `res://main.tscn`, `rendering/renderer/rendering_method="forward_plus"`,
  `rendering/renderer/rendering_method.web="forward_plus"`, vsync off,
  `run/max_fps=0`.
- Fixed render resolution: `window/size/viewport_width=1920`,
  `window/size/viewport_height=1080`, `window/stretch/mode="viewport"`,
  `window/stretch/aspect="keep"`. The 3D/2D image is always rendered at
  1920x1080 and scaled to the canvas, so the canvas size and devicePixelRatio
  do not change the score.
- One export, WebGPU only: `export_presets.cfg` has preset `webgpu`
  (→ `../site/game/webgpu/index.html`), threads off. The page passes the
  backend as engine command-line args: `--rendering-driver webgpu
  --rendering-method forward_plus`.
- User args (after `++`, read with `OS.get_cmdline_user_args()`):
  - `--bench-scene=<id>` (required on web; on desktop default = run all scenes in order)
  - `--bench-fast` (tests only: short steps, low workload, finishes in a few seconds)
- Every scene must look good and work in Forward+ (WebGPU on the web, desktop
  Forward+ in the headless check).

### Scenes

Each scene script owns its workload sizes with `func bench_n0() -> int`,
`func bench_n0_fast() -> int` (the start size for `--bench-fast`) and
`func set_workload(n: int)`. `main.gd` reads `bench_n0()`/`bench_n0_fast()`
from the instantiated scene; `SCENE_PATHS` is only the registry.

Make the scenes look attractive (this is a showcase), not test patterns.

| id | Content | Workload `n` | n0 | n0 fast |
|---|---|---|---|---|
| `sprites2d` | 2D: many textured sprites (procedural ImageTexture, e.g. soft glowing orbs / shapes in varied hues) moving along flow-field-like paths over a gradient background | sprite count (Sprite2D nodes) | 240 | 120 |
| `city3d` | 3D: procedural night city of boxes with emissive windows, directional + a few omni lights, fog, slowly orbiting camera | building count (individual MeshInstance3D, not MultiMesh, so draw calls scale) | 48 | 24 |
| `forest3d` | 3D: lake shore at sunset with terrain, water and instanced trees / grass / rocks | vegetation instance count | 16000 | 800 |
| `crowd3d` | 3D: plaza with procedural skinned people | people count | 64 | 6 |

### Ramp

Same algorithm for every scene:

1. Build the scene at `n0 = bench_n0()`. Prep: wait until no frame is over
   100 ms for 1.0 s (cold shader/pipeline compiles settle), at most 60 s.
   Send `prep`; the 20 s scene limit starts here. Prep time is not scored.
2. Measure for 1.0 s: collect frame deltas, take the median `ms`.
3. If `ms <= 33.4` (30 fps): record step as good, `n = ceil(n * 1.6)`, go to 2
   (after 0.3 s settle following the change). There is no per-scene workload
   cap: growth stops only at a bad step or the scene time limit.
   Else: record as bad, stop growing and binary-search between the last good and
   this bad `n` for 3 more steps.
4. Stop at: search done, `n >= N_SAFETY` (4,000,000, a single safety cap in
   main.gd), or 20 s elapsed in the scene.
5. Result `score_n` = largest good `n`. If even `n0` is bad,
   `score_n = n0 * 33.4 / ms` (fractional, so weak devices still get a number).

`--bench-fast` keeps its short behaviour: `FAST_STEPS` measurement steps per
scene with short warmup/measure/settle times, so the headless check finishes
in a few seconds.

### Messages to the page

On web, send every message with
`JavaScriptBridge.eval("window.parent.postMessage(" + JSON.stringify(msg) + ", '*')")`.
On desktop, `print("WGB|" + JSON.stringify(msg))`. All messages have
`{"wgb": 1, "ev": <event>, "scene": <id>, "t": <ms since engine start>}` plus:

| ev | extra fields | when |
|---|---|---|
| `ready` | `driver` (OS rendering driver name), `method`, `adapter` (`RenderingServer.get_video_adapter_name()`), `vendor`, `api` (`get_video_adapter_api_version()`) | first frame drawn |
| `step` | `n`, `ms`, `good` (bool) | after each measurement |
| `prep` | `ms` (prep duration) | prep done, measuring starts |
| `beat` | — | every 1 s (hang detection) |
| `done` | `score_n`, `steps` (array of `{n, ms, good}`), `draw_calls` (last), `fps_at_score` | finished |
| `error` | `msg` | push_error / unexpected state |

On desktop without `--bench-scene`, run all scenes in order, then `quit()`.

## 2. Static site (`site/`)

Files: `index.html`, `style.css`, `bench.js` (orchestration, DOM), `score.js`
and `share.js` and `report.js` (pure ES modules, no DOM, unit-tested),
`runner.html` (loads the Godot export inside an iframe), `config.js`
(`REPORT_URL`, `SHARE_URL`, `GAME_DIR = "game/"`, `BUILD = "dev"`).
The runner loads `GAME_DIR + "webgpu/index.js"` and `index.pck`.
The Godot export (index.js / wasm / pck) goes in `site/game/` at deploy time
and is not committed.

### Flow

1. Landing: title, one-line explanation, "Start" button, note that it takes
   a few minutes and the screen should stay visible.
2. On Start: consent dialog — "Send benchmark results and debug info to help
   improve Godot WebGPU?" with the exact list of fields sent (section 4) and
   **Yes / No**. The choice only decides whether `report.js` sends; the
   benchmark itself, its order, iframes and settings are identical for both.
3. Detect: `navigator.gpu`, `requestAdapter()` → `adapter.info`
   (vendor/architecture/device/description), a fixed subset of limits
   (`maxTextureDimension2D`, `maxStorageBufferBindingSize`,
   `maxComputeWorkgroupStorageSize`, `maxBindGroups`), features list.
   No `navigator.gpu` / no adapter → every run is marked `unsupported` and
   skipped; the results page says "This browser has no WebGPU." and the
   consent/report flow still works (the report is sent with `complete: false`
   and the capability data, which is still useful).
4. Runs: for each scene in `["sprites2d","forest3d","crowd3d","city3d"]`, one WebGPU
   run in a fresh full-size iframe `runner.html?scene=<id>` (remove the
   previous iframe first). The runner always starts the engine with
   `--rendering-driver webgpu --rendering-method forward_plus` and forwards
   engine messages to the parent. It also forwards
   `console.error` / `console.warn` lines (first 50, each cut to 500 chars) and
   `error` / `unhandledrejection` events as `{wgb:1, ev:"log", level, msg}`.
   Boot time = runner start to `ready`.
   A run fails if no `ready` in 60 s, or no message in 60 s after `ready`
   (`status: "hang"`), or an engine error crashes it (`status: "crash"`).
   Show live progress: current scene, current `n`, fps.
5. Background detection: if `document.hidden` becomes true
   (`visibilitychange`) while a scene runs, abort that run (remove the
   iframe), show a notice in the HUD ("Keep this tab in front — paused"), wait
   until the page is visible again, then rerun that scene from scratch. At
   most 3 restarts per scene; after that the run status is `"interrupted"`.
   Every run records its restart count (`restarts`). The decision is the pure
   function `visibilityAction(hidden, restarts)` in `bench.js`
   (`"pause"` / `"resume"` / `"interrupted"`, `MAX_RESTARTS = 3`).
6. Results: the total WebGPU score, per-scene table, device line (GPU +
   browser + OS), share buttons. If the user said Yes, send the report now and
   show "Sent, thank you" with a link to the stats page.
   If the user leaves mid-run and said Yes, send a partial report with
   `navigator.sendBeacon` on `pagehide` (`complete: false`).

### Score (`score.js`)

- `SCENES = ["sprites2d", "forest3d", "crowd3d", "city3d"]` is the single scene list
  used by the plan, the score and the results table.
- `REF_N = {sprites2d: 24000, forest3d: 1400000, crowd3d: 1000, city3d: 2700}`
  (calibrated so the reference PC, RTX 2060 / Chrome, scores about 1000 per scene).
- Scene score = `round(1000 * score_n / REF_N[scene])`, failed / unsupported = 0.
- Total score = geometric mean of the scene scores (0 if any scene failed:
  report 0), rounded.
- Export `sceneScore`, `totalScore`, `summarize(results)`; `summarize` returns
  `{scenes: [{scene, status, score_n, score}], total: {score, failed}}`.

### Share (`share.js`)

- Share text (English):
  `My {device} scored {gpu} on WebGPU in Godot. Try yours:`
  When WebGPU does not work: `My {device} has no working WebGPU in Godot. Try yours:`
- Share URL: `SHARE_URL + "/s?g=<total>&d=<device, max 60 chars>&b=<browser>&v=2"`
  (URL-encoded, no `l`). It works with no stored data, so people who said No
  can share too.
- Buttons: X (`https://x.com/intent/post?text=&url=`), Bluesky
  (`https://bsky.app/intent/compose?text=` with the URL inside the text),
  "Share…" via `navigator.share` when available, and "Copy".
- Export `shareText`, `shareUrl`, `intentUrls`.
- `device` = short GPU name from `adapter.info` (description, else vendor +
  architecture), trimmed.

### Report (`report.js`)

- `buildReport(state)` returns the section-4 v2 JSON (no WebGL fields; every
  run carries `prep_ms` and `restarts`). `sendReport(url, report)` POSTs JSON
  with `fetch(..., {keepalive: true})`. `beaconReport(url, report)` uses
  `navigator.sendBeacon`.

## 3. Worker (`worker/`)

Files: `src/index.js` (ES module Worker, `export default { fetch }`),
`schema.sql`, `wrangler.toml` (name `webgpu-bench`, D1 binding `DB` with a
placeholder `database_id`, vars `ALLOWED_ORIGINS`, `SITE_URL`; secret
`ADMIN_KEY` not in the file), `test/*.test.mjs` with a small in-memory fake of
the D1 API (`prepare().bind().run()/all()/first()`) — no wrangler or miniflare.

Routes:

- `OPTIONS *` / CORS: only origins in `ALLOWED_ORIGINS` (comma list).
- `POST /report`: body ≤ 64 KiB, JSON, `v === 1 || v === 2`, required fields
  present (v2 does not require `webgl`, v1 does), strings capped (UA 512, log
  lines 500, ≤ 50 logs). Store one row; never store the IP or any header
  besides what is in the body. Derive `browser` (`Chrome`/`Edge`/`Firefox`/
  `Safari`/`Other` + major version) and `os` from the UA server-side. Respond
  `{ok: true, id}`. Bad input → 400 with reason.
- `GET /stats`: JSON aggregated over complete reports: groups by `gpu_key`
  (normalized device name) × `browser` family with count and median WebGPU
  score, plus totals and WebGPU failure counts per browser. WebGL/ratio are
  no longer output. Cache 5 min (`Cache-Control`).
- `GET /s?g&d&b&v`: tiny HTML share page with OG / Twitter card meta. `v=2`
  (the current URL) is a single score: `og:title` = "WebGPU {g} — {d}";
  `v=1` keeps the old "WebGPU {g} vs WebGL2 {l} — {d}". `og:image` =
  `SITE_URL + "og.png"`, `twitter:card=summary_large_image`, plus a visible
  link + `meta refresh` to `SITE_URL`. All values HTML-escaped and
  length-capped; non-numeric scores rejected (show the generic card).
- `GET /admin/reports?key=&limit=` (≤ 200): newest raw rows, `ADMIN_KEY` checked
  in constant time; 403 otherwise.

`schema.sql`: table `reports` (`id TEXT PRIMARY KEY`, `ts INTEGER`, `build`,
`complete INTEGER`, `consent_version INTEGER`, `ua`, `browser`, `os`,
`gpu_key`, `adapter_json`, `webgpu_score INTEGER`, `webgl_score INTEGER`,
`ratio REAL`, `runs_json`, `logs_json`, `env_json`) with indexes on `ts` and
`gpu_key`. The old `webgl_score` and `ratio` columns stay (nullable) so no
migration is needed; v2 reports store NULL there. Any new column would need a
migration note in `worker/README.md`.

## 4. Report JSON (v2)

```json
{
  "v": 2, "id": "<random uuid>", "build": "<config BUILD>", "complete": true,
  "consent_version": 1,
  "ua": "...",
  "env": {"dpr": 2, "screen": [w, h], "cores": 8, "memory_gb": 8, "lang": "ja"},
  "webgpu": {"available": true, "adapter": {"vendor":"", "architecture":"", "device":"", "description":""},
             "limits": {...}, "features": ["..."]},
  "runs": [{"scene":"sprites2d","driver":"webgpu","status":"ok|hang|crash|unsupported|interrupted",
            "boot_ms": 0, "prep_ms": 0, "restarts": 0, "score_n": 0, "scene_score": 0,
            "steps": [], "engine": {"adapter":"","api":""}}],
  "scores": {"webgpu": 0},
  "logs": [{"driver":"webgpu","scene":"city3d","level":"error","msg":"..."}]
}
```

v1 (WebGPU vs WebGL2, sent by older clients) is still accepted by the worker;
it carries the `webgl` block and `scores: {webgpu, webgl, ratio}`.

The consent dialog lists: browser and OS (user agent), GPU name and
capabilities, screen size / pixel ratio / CPU cores / memory, benchmark
results, and error messages from the run. No IP, no cookies, no identifiers
beyond a random per-run id.
