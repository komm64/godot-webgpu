# Godot WebGPU Startup Lab

Compare the early komm64 .1 release (commit f36831cf), .17 (commit
254ee83f) and B54r2 (tree f64ea3c0) on one machine. .1 is not a separate
dwalter build. The original .1 single-threaded dlink template is used; .1
did not ship a non-dlink variant. Its dynamic side module is included in
the measured download and cache. This is a separate static dashboard: no changes to engine code,
regular exports, existing CI sweeps, saves or other sites' storage.

All three builds contain earlier WebGPU drivers. The driver now in
`drivers/webgpu/` is not part of the comparison. Adding a build changes the
launcher, so it needs a new pack and a new pages.sha256.

## What is timed?

- Pick 3D Platformer, Dodge the Creeps, Control Gallery or Squash the Creeps.
  The three engines share **one** content-addressed pack per demo. All use
  WebGPU Mobile at a fixed 1280 × 720 canvas and engine window via
  Godot's normal --resolution option, and no persistent Godot filesystem. Single-threaded builds avoid COOP/COEP on GitHub Pages.
- **Fresh** fetches the JS, Wasm, shared PCK and B translator
  plus the .1 dynamic module, with browser HTTP caching bypassed, verifies SHA-256 and writes this lab's
  Cache Storage. This includes the price of downloading and filling the cache.
  **Cached** requires all expected assets; a miss, hash failure or network
  response in place of a hit is not accepted as a warm trial.
- **Clear lab cache** deletes exactly one path-scoped cache. It does not purge
  browser/GPU/shader caches, DNS/TLS, CDN, the OS disk cache or other apps.
  Small HTML, controller and audio worklets are not in the comparison cache.
  The worker only controls the versioned play subtree; it rewrites no other URLs.
- Start is creation of the test iframe, after selection and service worker
  setup. End is the shared pack's one-shot main-scene post-draw signal.
  It is **not** evidence of visible pixels, shader completion, gameplay or
  native equivalence. The separate **Playable now** control is an optional
  human observation and includes reaction time. Engine exits, observed errors,
  wrong canvas sizes and runs hidden before the marker fail closed.
- **Run all six** starts with .1 fresh, .17 fresh, B fresh, B cached,
  .17 cached and .1 cached. Repeating rotates the three build positions
  to distribute order effects. If a fresh run fails, its matching cached
  run is skipped but the other builds still run. This is a convenience
  sweep, not a statistical speed claim. Test on a foreground tab, repeat under
  comparable load, and inspect the output visually. Use **Stop** for solo runs.
  Results stay in memory; **Export CSV** includes times, exact pack and engine
  IDs, mode, revision and status. Nothing is reported to a remote server.

## Reproduce the static site privately

Use Python 3.10+ and Node 22+ at the repository root, in a clone that has the
.17 commit (the builder reads its COPYRIGHT.txt with git). The input B archive
contains non-public material. **Never upload it**. Only the reviewed static
artifact can be published after authorization.

```sh
lab=webgpu_site/benchmark
python3 "$lab/build.py" --early /path/to/godot.web.template_release.wasm32.nothreads.dlink.zip \
  --early-notices /path/to/early-notices \
  --release /path/to/godot.web.template_release.wasm32.nothreads.zip \
  --candidate /path/to/godot-webgpu-b54r2-cloud-linked-private-pair.zip \
  --demos /path/to/demo-assets --output ./site
node --test "$lab/tests/cache.test.cjs"
python3 "$lab/tests/verify_site.py" ./site
python3 "$lab/stage.py" pack ./site ./godot-webgpu-lab-pages.zip
python3 -m http.server 48717 --bind 127.0.0.1 --directory ./site
```

For an already-built ZIP, compare the supplied checksum with pages.sha256,
unzip into a new empty site directory and run just the last command. Open
http://127.0.0.1:48717/ in a WebGPU-capable browser. A file:// URL is not
sufficient. The browser must support service workers, Web Locks, Cache Storage
and the required WebAssembly features.

The release templates are the single-threaded dlink build from
[.1](https://github.com/komm64/godot-webgpu/releases/tag/v4.7.2-webgpu.1) and
the single-threaded non-dlink build from
[.17](https://github.com/komm64/godot-webgpu/releases/tag/v4.7.2-webgpu.17).
The early-notices directory contains the .1 LICENSE.txt and COPYRIGHT.txt
from f36831cff77e531dbdcb2fa36038e416443a017f; the builder pins their checksums.
Godot 4.7.2 official exports the pinned demo-projects revision from Demo Check
(b761b4cd5718a7118f2c95eb55f181d0a5f004f1) once, with mobile/webgpu and
the scene marker described in bench_post_draw.gd included as an autoload.
Each input folder (dodge, squash, gallery, platformer3d) contains index.pck,
its export config.json (id, sourceDir, sourceCommit, renderer, driver, controls,
pck.size, pck.sha256, pck.benchMarker and pck.shaderBaked), LICENSE.md,
CREDITS-ASSET-NOTICES.txt and NOTICE-ATTRIBUTION.md. Use the original notices
including asset-specific licenses. 2D particles and screen-space shaders were
excluded after B runtime diagnostics, and 2D Platformer was omitted pending a
music-rights check. Neither the engine nor sample packs are committed to Git.

## Publishing

GitHub Pages now shows the [sample site](../samples) in place of this lab, so
there is no workflow for it any more. The ZIP of the last published lab stays on
its own pre-release, and `pages.sha256` still matches it.
