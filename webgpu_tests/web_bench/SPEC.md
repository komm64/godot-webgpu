# Web bench — shared spec

A public page where anyone runs a short Godot benchmark in their browser, once
with WebGPU and once with WebGL2, gets a score, can share it on social media,
and can opt in to sending the results (plus debug info) to us.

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
  `res://main.tscn`, `rendering/renderer/rendering_method="mobile"`,
  `rendering/renderer/rendering_method.web="mobile"`, vsync off, `run/max_fps=0`,
  window 1280x720, stretch mode `canvas_items`, aspect `expand`.
- Two exports of the same project: our WebGPU template is built with
  `opengl3=no`, so WebGL2 uses the official Godot 4.7.2 web template.
  `export_presets.cfg` has presets `webgpu` (→ `../site/game/webgpu/index.html`)
  and `webgl2` (→ `../site/game/webgl2/index.html`), both threads off.
  The page also passes the backend as engine command-line args:
  - WebGPU: `--rendering-driver webgpu --rendering-method mobile`
  - WebGL2: `--rendering-driver opengl3 --rendering-method gl_compatibility`
- User args (after `++`, read with `OS.get_cmdline_user_args()`):
  - `--bench-scene=<id>` (required on web; on desktop default = run all scenes in order)
  - `--bench-fast` (tests only: short steps, low caps, finishes in a few seconds)
- Every scene must look good and work in both Mobile and Compatibility.

### Scenes

Each scene has one integer workload `n`, raised by the ramp until the frame
time gets too slow. Make them look attractive (this is a showcase), not test patterns.

| id | Content | Workload `n` |
|---|---|---|
| `sprites2d` | 2D: many textured sprites (procedural ImageTexture, e.g. soft glowing orbs / shapes in varied hues) moving along flow-field-like paths over a gradient background | sprite count (Sprite2D nodes) |
| `city3d` | 3D: procedural night city of boxes with emissive windows, directional + a few omni lights, fog, slowly orbiting camera | building count (individual MeshInstance3D, not MultiMesh, so draw calls scale) |
| `particles3d` | 3D: GPUParticles3D fountains / swirls with colored emissive quads, glow on | total particle amount across emitters |

### Ramp

Same algorithm for every scene and backend:

1. Build the scene at `n0` (per scene constant). Prep: wait until no frame is
   over 100 ms for 1.0 s (cold shader/pipeline compiles settle), at most 60 s.
   Send `prep`; the 20 s scene limit starts here. Prep time is not scored.
2. Measure for 1.0 s: collect frame deltas, take the median `ms`.
3. If `ms <= 33.4` (30 fps): record step as good, `n = ceil(n * 1.6)`, go to 2
   (after 0.3 s settle following the change).
   Else: record as bad, stop growing and binary-search between the last good and
   this bad `n` for 3 more steps.
4. Stop at: search done, `n >= n_max`, or 20 s elapsed in the scene.
5. Result `score_n` = largest good `n`. If even `n0` is bad,
   `score_n = n0 * 33.4 / ms` (fractional, so weak devices still get a number).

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
The runner loads `GAME_DIR + driver + "/index.js"` and `index.pck` (driver = `webgpu` | `webgl2`).
The Godot export (index.js / wasm / pck) goes in `site/game/` at deploy time
and is not committed.

### Flow

1. Landing: title, one-line explanation, "Start" button, note that it takes
   about 2-3 minutes and the screen should stay visible.
2. On Start: consent dialog — "Send benchmark results and debug info to help
   improve Godot WebGPU?" with the exact list of fields sent (section 4) and
   **Yes / No**. The choice only decides whether `report.js` sends; the
   benchmark itself, its order, iframes and settings are identical for both.
3. Detect: `navigator.gpu`, `requestAdapter()` → `adapter.info`
   (vendor/architecture/device/description), a fixed subset of limits
   (`maxTextureDimension2D`, `maxStorageBufferBindingSize`,
   `maxComputeWorkgroupStorageSize`, `maxBindGroups`), features list.
   No adapter → WebGPU runs are marked `unsupported` and skipped.
4. Runs: for each scene in `["sprites2d","city3d","particles3d"]`, run WebGPU
   then WebGL2, each in a fresh full-size iframe
   `runner.html?driver=webgpu|webgl2&scene=<id>` (remove the previous iframe
   first). The runner starts the engine with the args of section 1 and
   forwards engine messages to the parent. It also forwards
   `console.error` / `console.warn` lines (first 50, each cut to 500 chars) and
   `error` / `unhandledrejection` events as `{wgb:1, ev:"log", level, msg}`.
   Boot time = runner start to `ready`.
   A run fails if no `ready` in 60 s, or no message in 60 s after `ready`
   (`status: "hang"`), or an engine error crashes it (`status: "crash"`).
   Show live progress: current scene, backend, current `n`, fps.
5. Results: overall WebGPU score, WebGL2 score, "WebGPU is x.x× faster" (or
   slower), per-scene table, device line (GPU + browser + OS), share buttons.
   If the user said Yes, send the report now and show "Sent, thank you"
   with a link to the stats page.
   If the user leaves mid-run and said Yes, send a partial report with
   `navigator.sendBeacon` on `pagehide` (`complete: false`).

### Score (`score.js`)

- `REF_N = {sprites2d: 2000, city3d: 400, particles3d: 50000}` (calibrated later).
- Scene score = `round(1000 * score_n / REF_N[scene])`, failed / unsupported = 0.
- Backend score = geometric mean of its scene scores (0 if any scene failed:
  report 0 and mark it failed), rounded.
- Ratio = WebGPU score / WebGL2 score, one decimal; null if either is 0.
- Export `sceneScore`, `backendScore`, `ratio`, `summarize(results)`.

### Share (`share.js`)

- Share text (English):
  `My {device} scored {gpu} on WebGPU vs {gl} on WebGL2 in Godot ({ratio}× faster). Try yours:`
  When WebGPU is unsupported: `... scored {gl} on WebGL2 (no WebGPU) ...`.
- Share URL: `SHARE_URL + "/s?g=<gpu>&l=<gl>&d=<device, max 60 chars>&b=<browser>&v=1"`
  (URL-encoded). It works with no stored data, so people who said No can share too.
- Buttons: X (`https://x.com/intent/post?text=&url=`), Bluesky
  (`https://bsky.app/intent/compose?text=` with the URL inside the text),
  "Share…" via `navigator.share` when available, and "Copy".
- Export `shareText`, `shareUrl`, `intentUrls`.
- `device` = short GPU name from `adapter.info` (description, else vendor +
  architecture), else the WebGL `UNMASKED_RENDERER_WEBGL` string, trimmed.

### Report (`report.js`)

- `buildReport(state)` returns the section-4 JSON. `sendReport(url, report)`
  POSTs JSON with `fetch(..., {keepalive: true})`. `beaconReport(url, report)`
  uses `navigator.sendBeacon`.

## 3. Worker (`worker/`)

Files: `src/index.js` (ES module Worker, `export default { fetch }`),
`schema.sql`, `wrangler.toml` (name `webgpu-bench`, D1 binding `DB` with a
placeholder `database_id`, vars `ALLOWED_ORIGINS`, `SITE_URL`; secret
`ADMIN_KEY` not in the file), `test/*.test.mjs` with a small in-memory fake of
the D1 API (`prepare().bind().run()/all()/first()`) — no wrangler or miniflare.

Routes:

- `OPTIONS *` / CORS: only origins in `ALLOWED_ORIGINS` (comma list).
- `POST /report`: body ≤ 64 KiB, JSON, `v === 1`, required fields present,
  strings capped (UA 512, log lines 500, ≤ 50 logs). Store one row; never store
  the IP or any header besides what is in the body. Derive `browser`
  (`Chrome`/`Edge`/`Firefox`/`Safari`/`Other` + major version) and `os` from
  the UA server-side. Respond `{ok: true, id}`. Bad input → 400 with reason.
- `GET /stats`: JSON aggregated over complete reports: groups by
  `gpu_key` (normalized device name) × `browser` family, with count and median
  WebGPU score, WebGL2 score, ratio; plus totals and failure counts per
  browser. Cache 5 min (`Cache-Control`).
- `GET /s?g&l&d&b&v`: tiny HTML share page with OG / Twitter card meta
  (`og:title` = "WebGPU {g} vs WebGL2 {l} — {d}", `og:description`,
  `og:image` = `SITE_URL + "og.png"`, `twitter:card=summary_large_image`) and a
  visible link + `meta refresh` to `SITE_URL`. All values HTML-escaped and
  length-capped; non-numeric scores rejected (show the generic card).
- `GET /admin/reports?key=&limit=` (≤ 200): newest raw rows, `ADMIN_KEY` checked
  in constant time; 403 otherwise.

`schema.sql`: table `reports` (`id TEXT PRIMARY KEY`, `ts INTEGER`, `build`,
`complete INTEGER`, `consent_version INTEGER`, `ua`, `browser`, `os`,
`gpu_key`, `adapter_json`, `webgpu_score INTEGER`, `webgl_score INTEGER`,
`ratio REAL`, `runs_json`, `logs_json`, `env_json`) with indexes on `ts` and
`gpu_key`.

## 4. Report JSON (v1)

```json
{
  "v": 1, "id": "<random uuid>", "build": "<config BUILD>", "complete": true,
  "consent_version": 1,
  "ua": "...",
  "env": {"dpr": 2, "screen": [w, h], "cores": 8, "memory_gb": 8, "lang": "ja"},
  "webgpu": {"available": true, "adapter": {"vendor":"", "architecture":"", "device":"", "description":""},
             "limits": {...}, "features": ["..."]},
  "webgl": {"renderer": "<UNMASKED_RENDERER_WEBGL or RENDERER>", "vendor": "..."},
  "runs": [{"scene":"sprites2d","driver":"webgpu","status":"ok|hang|crash|unsupported",
            "boot_ms": 0, "prep_ms": 0, "score_n": 0, "scene_score": 0, "steps": [], "engine": {"adapter":"","api":""}}],
  "scores": {"webgpu": 0, "webgl": 0, "ratio": 1.0},
  "logs": [{"driver":"webgpu","scene":"city3d","level":"error","msg":"..."}]
}
```

The consent dialog lists: browser and OS (user agent), GPU name and
capabilities, screen size / pixel ratio / CPU cores / memory, benchmark
results, and error messages from the run. No IP, no cookies, no identifiers
beyond a random per-run id.
