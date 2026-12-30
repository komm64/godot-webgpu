# Pipeline pack (experiment)

Records the pipelines that a web export binds, so that a later visit can compile
them while the engine and the project still download. It is a separate script for
Godot 4.8 exports: nothing in the engine, the exporter or the driver uses it, and it
does nothing until a page calls it. **Whether it helps is not measured yet.**

## Use

Work on a copy of an export without the progressive web app option, whose service
worker could serve old files. Copy `pipeline_pack.js` next to `index.html`.

1. **Record.** Add this to `<head>`, before the engine's script:

   ```html
   <script src="pipeline_pack.js"></script>
   <script>
   const pipelinePack = PipelinePack.record({ build: 'BUILD', renderer: 'mobile' });
   </script>
   ```

   `build` identifies the exact files, for example the SHA-256 of `index.wasm` and
   `index.pck` together. `renderer` is the one that runs, `mobile` or `forward_plus`.
   Nothing checks these two against the engine.

2. Play the part to cover, then run `copy(pipelinePack.json())` in the browser's
   console and save the text as `pipelines.json`.

3. **Replay.** Replace the second script with:

   ```html
   <script>
   const pipelinePack = PipelinePack.replay({ build: 'BUILD', renderer: 'mobile', url: 'pipelines.json' });
   </script>
   ```

`pipelinePack.stats` counts pipelines `loaded` from the pack, `compiled` and `failed`,
and engine requests that were `reused` or `missed`. Reused requests include those that
still had to wait for the compile.

## What it does

- It follows the first device that the page requests, and the next one after a loss.
  A recording covers the current device only.
- A pack holds render and compute pipelines in the order of their first
  `setPipeline()`, with each WGSL text and layout once and without labels.
- Replay needs the same format version, build, renderer, preferred canvas format and
  device features. A missing, broken or stale pack gives one console warning and a
  normal start. Startup never waits for the pack.
- It compiles at most half the logical cores less one at a time, at least one, and
  never two pipelines with the same shaders and constants. The engine's asynchronous
  requests count towards that limit but are never held back.
- The engine gets a pipeline from the pack only if the shader text, constants, fixed
  state and all layouts are equal. WebGPU treats bind group layouts with equal entries
  as compatible. That is not true for `layout: 'auto'`, so such pipelines are neither
  recorded nor replaced. The same goes for descriptors that JSON can't hold exactly.
- If a compile from the pack fails, the engine's request goes to the browser.

**Synchronous requests** (browsers without JSPI, and a few driver helpers) can't wait
for a promise. They get a pipeline from the pack if it is ready. Otherwise the
browser creates it as usual, even if that compiles it a second time.

The pack keeps its pipelines alive until the device is lost. Pipelines that the
visit never needs cost time and memory too.

## Benchmark

Compare exports of `3d/platformer` and `3d/material_testers` from the
[demo projects](https://github.com/godotengine/godot-demo-projects), each with Mobile
and Forward+, on real hardware:

1. Record from the start to a fixed point, for example 30 s of the same input. Use the
   browser, GPU and canvas size of the test.
2. Compare the untouched export (A) with replay (B). Serve both from the same server
   with the same fixed bandwidth and without HTTP caching: the pack uses download time.
3. Start every run with a new browser profile and no extensions. Graphics drivers keep
   their own shader cache outside the profile. Clear it before every run, or report the
   result as "new profile, warm driver cache".
4. Keep the page visible and the machine cool and idle. Alternate A and B, with at least
   ten runs each.
5. Measure from navigation to the end of `startGame()`, to the first complete picture,
   and the frames over 50 ms up to the fixed point. Save `stats` and any warnings.
6. Report the median and the spread for each project and renderer, with the browser,
   GPU, driver and commit. Check that A and B draw the same picture.
7. Repeat with a used profile, where the pack may only add work.

An exporter option or driver support depends on these results.

## Tests

Node 22 or later, no packages and no GPU:

```sh
node --test misc/scripts/webgpu/pipeline_pack/*.test.js
```
