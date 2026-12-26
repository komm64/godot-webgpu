# Godot WebGPU

Godot Engine with a WebGPU rendering driver for web exports, tracking
upstream **stable** releases.

| Branch | Based on | Releases |
|---|---|---|
| [`4.7`](https://github.com/komm64/godot-webgpu/tree/4.7) | Godot 4.7.2-stable | `v4.7.2-webgpu.*` |
| [`4.8`](https://github.com/komm64/godot-webgpu/tree/4.8) | Godot 4.8-stable | none yet, [open checks](https://github.com/komm64/godot-webgpu/issues/249) |

The goal is a complete WebGPU driver for current stable Godot releases, with
as small a diff from upstream as possible. The
[driver's README](drivers/webgpu/README.md) explains the design and lists the
main changes outside the driver.

**[Try the samples in your browser](https://godot-webgpu.komm64.com)**: official
Godot demo projects, with and without threads.

This fork began as a continuation of
[dwalter/godotwebgpu](https://github.com/dwalter/godotwebgpu), which built the
first WebGPU driver on Godot 4.6.2. The driver here is a new one, written from
scratch. The former driver stays available in the
[releases](https://github.com/komm64/godot-webgpu/releases) up to
`v4.7.2-webgpu.17` and on the branch
[`webgpu-17`](https://github.com/komm64/godot-webgpu/tree/webgpu-17). Releases
from `v4.7.2-webgpu.18` contain the new driver.

## Ground rules

1. **WebGPU differences live in the driver.** Workarounds go into
   `drivers/webgpu/`: the `RenderingDeviceDriver` implementation, the shader
   container or the WGSL translation (with `thirdparty/spirv-cross-wgsl/`).
   Shared code (`servers/`, `scene/`, `core/`, the `renderer_rd` shaders)
   stays as in upstream. The exception is choosing renderer features by an RD
   limit, which upstream does too (Forward+ falls back to Mobile below 48
   textures per stage): FSR 2 avoids quad operations where RD reports none.
2. **Shared changes must not change other drivers.** When the shared code has
   to change, the change works the same on Vulkan, D3D12 and Metal, or is a
   new `RenderingDeviceDriver` virtual whose default keeps the old behavior
   (for example `render_pipeline_is_ready()`). No `#ifdef WEBGPU_ENABLED` in
   shared code, since a template built with `webgpu=yes opengl3=yes` also
   runs another driver.
3. **Follow the Godot workflow.** Exporting, the shader baker and
   `RDShaderFile` are used as in upstream (what a WebGPU bake stores may
   differ, the steps do not). No extra steps for users and no
   WebGPU-only project settings unless upstream has a matching concept.
4. **Implement the RD contract, not a subset.** An RD feature the driver
   cannot do natively is emulated in the driver (for example
   `command_resolve_texture` through a render pass, or storage image formats
   without native access through a buffer), rather than avoided by the
   renderer. What RD reuses (buffers, uniform sets, compute lists) the driver
   reuses too, as the native drivers do. A small diff from upstream is the
   goal, not a small driver.
5. **A correct picture comes before a fast start.** Never skip draws or show
   a broken frame while something loads or compiles. Draw an equivalent
   ubershader or wait, then make the wait shorter.
6. **The driver is built from scratch.** It is not based on the former
   driver. Useful ideas from v4.7.2-webgpu.1 to .17 are taken one at a time,
   after checking that each fits the design and these rules, with credit.
7. **Priorities.** First what breaks in existing projects and demos, then
   shared-code changes that affect other platforms.
8. **Stock Godot is the reference.** The right picture is what the same
   Godot version and renderer draws with a native driver. An earlier WebGPU
   release is a reference for speed and coverage only.
9. **Check representative demos on pull requests.** For matching paths,
   [WebGPU Demo Check](.github/workflows/webgpu_demo_check.yml) exports a
   filtered set of [godot-demo-projects](https://github.com/godotengine/godot-demo-projects)
   plus local checks with a stock editor, a single-threaded non-dynamic
   template and a patched WebGPU launch configuration. It runs them in
   headless Chrome with SwiftShader and a smaller set on macOS Metal.
   The full local sweep, screenshot review and previous-build comparison are
   separate from that CI job (see [demo_sweep](webgpu_tests/demo_sweep/)).

## Credits

- **[David Walter](https://github.com/dwalter)** created the former WebGPU
  driver, its SPIR-V → WGSL pipeline built on Tint, and its web platform
  integration. His 165 commits are in the history unchanged, with their
  original hashes and authorship.
- **[Shane Gadsby](https://github.com/Shane-Gadsby)** adapted that driver to
  the Godot 4.7 `RenderingDeviceDriver` interface
  ([Shane-Gadsby/godotwebgpu](https://github.com/Shane-Gadsby/godotwebgpu)).
  The history keeps the authorship of this work.
- Godot Engine is developed by the
  [Godot Engine contributors](https://github.com/godotengine/godot).

The present driver is written from scratch against the
`RenderingDeviceDriver` interface. It translates SPIR-V to WGSL with
[spirv-cross-wgsl](https://github.com/Ludicon/spirv-cross-wgsl), based on
SPIRV-Cross, and [this fork's patches](thirdparty/README.md) to it. It runs
Forward+ and Mobile, with or without threads and GDExtensions.

## Maintenance

This fork is maintained for the maintainer's own projects, which ship on
it. Issues and pull requests are welcome, but they are handled on a
best-effort basis. New stable Godot releases are picked up when those
projects move to them.

## Building

You need what a normal Godot web build needs, with Emscripten 6.0.1 or later
(CI uses 6.0.12, which threads with dlink need). The build stops with an older
one.

```sh
scons platform=web target=template_release production=yes webgpu=yes opengl3=no threads=no dlink_enabled=no
```

`opengl3=yes` adds the Compatibility renderer (WebGL 2) to the template.
`threads=yes` needs a page with COOP/COEP headers. `dlink_enabled=yes` loads
GDExtensions; without it the template is smaller and starts faster.

Every editor build contains the WebGPU shader baker. Desktop editors do not
accept `webgpu=yes`. CI builds the Windows editor with:

```sh
scons platform=windows target=editor production=yes windows_subsystem=console d3d12=no accesskit=no
```

The GitHub Actions workflows `komm64 WebGPU Web Build` and
`komm64 WebGPU Editor Build` build one template or the editor on demand and
only produce Actions artifacts. A pushed `v*-webgpu*` tag builds four release
templates (`threads=no`/`yes`, each with and without `dlink`) and the Windows
editor. The workflow checks all five archives against the tagged commit, then
publishes them in one Release with `manifest.json` (commit, build flags and
SHA-256 checksums). Tags with `-alpha`, `-beta` or `-rc` become pre-releases.
A manual run of `komm64 WebGPU Release` builds and checks, but never publishes.

## Using it

1. Build a template and the editor from one commit of this branch. It has no
   release yet. The published
   [releases](https://github.com/komm64/godot-webgpu/releases) are for Godot
   4.7.2; a project saved with 4.8 needs a 4.8 template and editor.
2. Set `rendering/renderer/rendering_method.web` to `forward_plus` or
   `mobile`. The default is Compatibility, which a template built with
   `opengl3=no` does not contain.
3. Set the template in the Web export preset. `variant/thread_support` and
   `variant/extensions_support` must match it.

Forward+ needs an adapter with at least 48 sampled textures per shader stage
and falls back to Mobile below that. On devices limited to 16 sampled textures
per stage, Mobile disables area lights, supports only one lightmap (with its
shadowmask) per pass, and uses PCF instead of adaptive PCSS for local shadows
to leave room for material textures. Those Mobile scene shaders differ from the
baked ones, so such a device compiles them when it needs them. A shader that
uses more textures than the adapter allows per stage fails to load.

The page needs `renderingDriver: "webgpu"` in `GODOT_CONFIG`; this fork's
editor writes it. With a stock Godot 4.8 editor, set the renderer in
`project.godot` by hand and add `renderingDriver` to the exported
`index.html`. A stock editor cannot bake WebGPU shaders.

**Hosting.** As with stock Godot, `index.js`, `index.wasm` and `index.pck` keep
their names from one export to the next. If the server lets browsers reuse them
without asking, an old and a new file can meet after an update, and the game
does not start. Send `Cache-Control: no-cache` for these files: browsers still
cache them, but ask first whether they changed.

**Baked shaders.** `shader_baker/enabled` is on by default in the Web preset.
The editor must run with the renderer of the web export. Otherwise it warns
and bakes nothing.
A bake stores WGSL and its binding layout, so the browser skips that
translation. Bakes are keyed by the engine commit: with an editor and a
template from different commits, the browser translates the shaders again.
As in upstream, the baker covers the engine's shaders and the materials in
exported resources and scenes. The browser translates a material built in code.

## Browser support

| Browser | Behavior |
|---|---|
| WebGPU and JSPI (JavaScript Promise Integration): from Chrome and Edge 137, Firefox 153, Safari 27 | The engine can wait for the GPU inside a frame. |
| WebGPU without JSPI: Safari 26 | The engine waits between frames. Missing pipelines compile synchronously. Synchronous GPU read-back can fail; use `buffer_get_data_async()` or `texture_get_data_async()`. |
| No WebGPU | Forward+ and Mobile exports show an error message. |

## Known limitations

- MSAA is always 4x. Requests for 2x or 8x become 4x.
- Rendering runs on the main thread.
- HDR output needs a browser and a screen that support it. The browser does not
  tell how bright the screen is.
- Measured GPU times need a browser with `timestamp-query` and are zero without it.
  Browsers round them to about 0.1 ms.
- There is no wireframe mode. Points and lines are one pixel wide.
- A running game cannot recover when the browser loses the GPU device.

[Section 10 of the driver's README](drivers/webgpu/README.md#10-known-limitations) has the full list.

## License

MIT, like Godot. See [LICENSE.txt](LICENSE.txt) and
[COPYRIGHT.txt](COPYRIGHT.txt) for the third-party components, including
spirv-cross-wgsl (Apache-2.0 or MIT).

The upstream Godot README is at
[godotengine/godot](https://github.com/godotengine/godot#readme).
