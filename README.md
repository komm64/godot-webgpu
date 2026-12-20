# Godot WebGPU

Godot Engine with a WebGPU rendering driver for web exports, tracking
upstream **stable** releases.

| Branch | Based on |
|---|---|
| `4.7` | Godot 4.7.2-stable |

This is a continuation of [dwalter/godotwebgpu](https://github.com/dwalter/godotwebgpu),
which built the WebGPU driver on Godot 4.6.2 and has not been updated since
May 2026. The goal is a complete WebGPU driver for current stable Godot
releases, with as small a diff from upstream as possible. No unrelated
engine changes are included.

The releases still use that driver. Its planned replacement is being
written from scratch on
[`experiments/webgpu-minimal-b`](https://github.com/komm64/godot-webgpu/tree/experiments/webgpu-minimal-b).

## Ground rules

These apply to both drivers unless a rule says otherwise.

1. **WebGPU differences live in the driver.** Workarounds go into
   the driver (`drivers/webgpu/` in the releases): the `RenderingDeviceDriver` implementation, the SPIR-V
   preprocess (`spirv_preprocess.cpp`) or the WGSL translation. Shared code
   (`servers/`, `scene/`, `core/`, the `renderer_rd` shaders) stays as in
   upstream. The exception is choosing renderer features by an RD limit,
   which upstream does too (Forward+ falls back to Mobile below 48 textures
   per stage): the Mobile renderer leaves area lights out where a stage has
   16 sampled textures, WebGPU's lowest tier.
2. **Shared changes must not change other drivers.** When the shared code has
   to change, the change works the same on Vulkan, D3D12 and Metal, or is a
   new `RenderingDeviceDriver` virtual whose default keeps the old behavior
   (for example `buffer_map_ready()`). No `#ifdef WEBGPU_ENABLED` in shared
   code, since an editor built with `webgpu=yes` also runs other drivers.
3. **Follow the Godot workflow.** Exporting, the shader baker and
   `RDShaderFile` are used as in upstream (what a WebGPU bake stores may
   differ, the steps do not). No extra steps for users and no
   WebGPU-only project settings unless upstream has a matching concept.
4. **Implement the RD contract, not a subset.** An RD feature the driver
   cannot do natively is emulated in the driver (for example
   `command_resolve_texture` through a render pass, async readback through
   `buffer_map_ready()`), rather than avoided by the renderer. What RD
   reuses (buffers, uniform sets, compute lists) the driver reuses too, as
   the native drivers do. A small diff from upstream is the goal, not a
   small driver.
5. **A correct picture comes before a fast start.** Never skip draws or show
   a broken frame while something loads or compiles. Draw an equivalent
   ubershader or wait, then make the wait shorter.
6. **The new driver is built from scratch.** It is not based on the existing
   driver. Useful changes from v4.7.2-webgpu.1 to .17 are brought over one at
   a time, after checking that each fits the new design and these rules,
   with credit where code is reused. It replaces the existing driver once it
   matches or beats .17 in correctness, speed and coverage.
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
   headless Chrome with Mesa lavapipe and a smaller set on macOS Metal.
   The full local sweep, screenshot
   review and previous-build comparison are separate from that CI job
   (see [demo_sweep](webgpu_tests/demo_sweep/)).

## Credits

- **[David Walter](https://github.com/dwalter)** created the WebGPU
  `RenderingDeviceDriver` (`drivers/webgpu/`), the SPIR-V → WGSL pipeline
  built on Tint, and the web platform integration. His 165 commits are
  merged unchanged, with their original hashes and authorship.
- **[Shane Gadsby](https://github.com/Shane-Gadsby)** adapted the driver to
  the Godot 4.7 `RenderingDeviceDriver` interface
  ([Shane-Gadsby/godotwebgpu](https://github.com/Shane-Gadsby/godotwebgpu)).
  That commit is cherry-picked with its authorship kept.
- Godot Engine is developed by the
  [Godot Engine contributors](https://github.com/godotengine/godot).

On top of that, this fork replaces Tint with `spirv-cross-wgsl` and adds
fixes and features found while shipping web apps on WebGPU, including
Forward+ support (SDFGI, FSR2, SSR, SSAO/SSIL, TAA), WGSL-only shader
baking, off-thread shader compilation and async pipeline creation, GPU
timestamps (`timestampWrites`), eager texture destruction to avoid VRAM
growth, written-range buffer flushes, storage texture shadow syncing,
threaded-rendering fixes and Windows build support.

## Maintenance

This fork is maintained for the maintainer's own projects, which ship on
it. Issues and pull requests are welcome, but they are handled on a
best-effort basis. New stable Godot releases are picked up when those
projects move to them.

## Building the web export template

Requirements:
- Emscripten 4.0.11 (tested by CI). Use 4.0.10 or later for the
  `emdawnwebgpu` port; the generic Web detection floor of 4.0.0 is not
  a WebGPU compatibility check.
- `glslangValidator`
- A host C++ compiler, used to build `bin/spirv_cross_convert_cli` (the build-time
  SPIR-V → WGSL precompiler)

```sh
scons platform=web target=template_release webgpu=yes dlink_enabled=yes threads=no opengl3=no
```

The build compiles `drivers/webgpu/wgsl_cli` first, then precompiles the
engine shaders to WGSL. On Windows it uses WSL's `bash`, or Git Bash with
LLVM `clang++`.

The `komm64 WebGPU Web Build` GitHub Actions workflow builds the template
on demand (Actions → Run workflow). A `v*-webgpu*` tag attaches four
templates (`threads=no`/`yes`, each with and without `dlink`) and the Windows
editor (`komm64 WebGPU Editor Build`) to one Release. The tag workflow
checks all five archives against the tagged commit before publishing them
with `manifest.json` (commit, build flags and SHA-256 checksums). Manual
builds only produce Actions artifacts, even when run from a tag. Run
`komm64 WebGPU Release` manually to rehearse all five builds and inspect
the verified manifest in the dry-run job. Only a tag push can publish;
an existing release is never overwritten.

The `.dlink` templates
load GDExtensions; set the export preset's `variant/extensions_support` to
match the template. Without GDExtensions, the plain ones start faster
(Surface Pro 7, Edge: 0.5–0.8 s sooner to the first frame, about 1 MB less
to download after brotli).

## Using it

Download a prebuilt web export template (and matching Windows editor) from
[Releases](https://github.com/komm64/godot-webgpu/releases), or build your
own as above. Export with either the Forward+ or Mobile renderer
(`rendering/renderer/rendering_method.web = "forward_plus"` or `"mobile"`).
Forward+ runs on adapters that support at least 48 sampled textures per
stage (most desktop GPUs) and falls back to Mobile below that.

The page needs `renderingDriver: "webgpu"` in `GODOT_CONFIG`. This fork's
export plugin sets it when you export with an editor built from this branch.
With a stock Godot 4.7 editor, add it to the exported `index.html`.

For faster loading, export with the editor from the same Release and enable
`shader_baker/enabled` in the export preset. The editor then translates the
shaders to WGSL at export time, so the browser skips runtime WGSL translation (3d/platformer:
2.5 s of shader creation down to 0.3 s). Baked shaders are keyed by the
engine commit, so an editor and a template from different commits fall back
to translating in the browser.

WebGPU shader container v4 retains SPIR-V for stages whose texture arrays
depend on the adapter's texture limit. Re-export older bakes with the matching
editor and template. On lower-limit adapters, old WGSL-only stages without a
known texture budget require recompilation, so the first load may take longer.

As in upstream, the baker bakes the shaders of exported materials (saved
material resources and the materials in exported scenes). A material built
in code, or a shader kept as a code string, is translated in the browser;
saving one material that uses the shader as a resource gets it baked.

The first export after upgrading rebuilds older cache entries that lack
per-resource shader dependencies. Later exports can reuse unchanged groups;
a change to a nested shader include also invalidates its owning materials.

Browsers without WebGPU support cannot run these exports.

## License

MIT, like Godot. See [LICENSE.txt](LICENSE.txt) and
[COPYRIGHT.txt](COPYRIGHT.txt) for the third-party components, including
spirv-cross-wgsl (Apache-2.0) and SPIRV-Tools (Apache-2.0).

The upstream Godot README is at
[godotengine/godot](https://github.com/godotengine/godot#readme).
