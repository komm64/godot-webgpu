# WebGPU Mini — WebGPU support confined to the driver

The goal is to keep changes to Godot's shared code to a minimum and confine
WebGPU support to its `RenderingDeviceDriver`. "Mini" means a small change to
shared code, not a small or slow driver: the driver should honor the reuse
that the stock renderer asks for (buffers, uniform sets, compute lists), as
the native drivers do. It is intended to replace the current production
WebGPU backend (v4.7.2-webgpu.17), so correctness, speed and coverage are
judged against that release. It starts from
`ed1daf0bf001b61586d9930840f2f1394092c079` and is not ready yet: see "Hard
limits". Until then, do not distribute this template with real games.

The [ground rules](https://github.com/komm64/godot-webgpu/blob/4.7/README.md#ground-rules)
of this repository apply.

## Reproduce

Use a separate checkout. The tested toolchain was Linux x86-64, Python 3.12,
SCons 4.10.1 and Emscripten 4.0.11. Activate the SDK first; do not install
these scripts in a project being developed against another renderer.

```sh
# In the engine checkout, after activating emsdk:
bash misc/scripts/build_webgpu_mini.sh
ZIP="$PWD/bin/godot.web.template_release.wasm32.nothreads.zip"
REV="$(git rev-parse --short=9 HEAD)"
sha256sum "$ZIP" bin/godot.web.template_release.wasm32.nothreads.wasm
```

The script enables `webgpu_mini=yes` with the stock glslang module and
turns off threading, WebGL and dynamic linking. It optimizes for size and
links with thin LTO, as the release templates do (`production=yes`), so that
speed comparisons with them are fair. `LTO=none` links much sooner while
iterating; do not measure such a build against a release. To check whether a future stock change
breaks it, build again after integrating that change. A clean textual
merge is not a compile or runtime test.

Use the companion Mobile differential fixture (separate test bundle) with
the **official 4.7.2 editor** and Chromium. The runner exports to a temporary
directory, serves it on loopback, and instruments WebGPU before startup.

```sh
cd /path/to/mobile-fixture
python3 -m pip install Pillow==13.0.0 playwright==1.62.0
python3 bench.py --godot /path/to/godot --chrome /path/to/chromium-headless-shell \
  --template "$ZIP" --expect "$REV" --samples 120 --modes plain edges --out results/b
python3 bench.py --godot /path/to/godot --chrome /path/to/chromium-headless-shell \
  --template "$ZIP" --expect "$REV" --samples 120 --modes plain edges --transform --out results/b-transform
```

The revision is the prefix **printed by the template**, not the editor.
An uncommitted experiment reports its base SHA; a committed branch build
shows its own SHA. Record the ZIP, Wasm and project hashes too.
The stock editor can export this project with the custom release template.
Use project settings `rendering/renderer/rendering_method.web="mobile"`
and `rendering/rendering_device/driver.web="webgpu"`. The default Web export
hints are not a new editor UI. Serve from localhost or HTTPS in a WebGPU
browser, not a file URL. First startup can take tens of seconds.

A successful run requires a Mobile WebGPU engine banner, real device and
draw submissions, the requested mode, a known 5×3 RGBA8 upload and exactly
one matching 60-byte callback, no WebGPU validation errors, and a pixel check
of the submitted canvas. The transform variant changes object scale,
translation, color and camera position. Check matched pixels against a
reference as well as the fixture's interior mask. Timings obtained this way
are not a performance comparison to optimized, prebaked or hardware builds.

## What is real

* The regular Web display server installs a new rendering context and
  `RenderingDeviceDriver`, calls `RenderingDevice::initialize`, creates the
  screen, and selects `RendererCompositorRD`. The normal scene, GDScript,
  Mobile render list and RD graph run. The one engine
  hook is `render_pipeline_is_ready`, by which a driver reports a pipeline that
  still compiles. Other drivers always report ready.
* Stock glslang builds SPIR-V on startup. Godot's
  `RenderingShaderContainerFormatVulkan` provides reflection and serialization;
  there is no Vulkan device. Forward Mobile still uses **hand-written WGSL
  for a fixed subset**, not a general engine shader translator. For albedo
  the driver follows the fragment module's direct `OpLoad`/`OpSampledImage`
  pair: material set 3 binding 1 selects the actual texture, and a binding
  in pass set 1 selects the actual sampler. It does not assume all materials
  use the same filtering or address modes.
* Opaque StandardMaterial3D draws read the scene projection and view,
  instance transform, material color, UV1 scale and offset, bound float3
  position and float2 UV streams, and optional 16- or 32-bit indices. The
  unshaded subset samples RGBA8 albedo via an sRGB view and tints in linear
  space. Color and reverse-Z depth survive successive draws. The default
  Mobile path uses an RGB10A2 intermediate, the scene luminance multiplier,
  exposure and linear-to-sRGB conversion, then a canvas blit. No fixture
  geometry, transform, sampled pattern or expected color is in the driver.
* RD regions carry the upload and download offsets. The browser queue uses
  `writeTexture`, `copyTextureToBuffer` and `mapAsync`. The Wasm staging bytes
  are populated from the mapped GPU buffer, not the upload buffer. The Web
  loop yields while a mapping is pending so stock RD can drain its frame
  slot synchronously. This blocks subsequent frames until the map completes;
  it is not a general asynchronous scheduling solution.
* A texture download that RD needs at once (`texture_get_data()`, so
  `Texture2D.get_image()`) is read in `buffer_map()` through a canvas: the
  bytes are drawn as opaque pixels and fetched with `getImageData()`. This
  stalls like a native readback and needs no change to the main loop. If the
  browser alters canvas reads for privacy, the call fails with an error
  instead of returning wrong data.

## Directional lighting and shadows

The fixed Mobile lighting path handles one directional light, an opaque
StandardMaterial3D Lambert receiver (specular disabled), uncompressed
positions and octahedral normals. Use `SHADOW_ORTHOGONAL` and a single,
full-size atlas. Stock RD supplies the caster projection, instance data,
directional light buffer, first shadow matrix, and comparison sampler.
The reverse-Z atlas is cleared to zero even when no caster remains,
filled by a depth-only draw, and sampled by the receiver. Cascades,
other light types, material-specific shadow semantics, ambient or PBR
lighting, filter kernels, and layer masks are outside the fixed receiver
subset. See the opt-in translated receiver below.

With the companion test bundle:

```sh
python3 shadows/check.py --chrome "$CHROME" --template "$ZIP" --expect "$REV" \
  --out results/shadow --reference shadows/reference
```

The fixture checks the same PCK and seven GPU canvas frames. A shadow-only
caster moves, the light reverses, the caster disappears, shadows are
disabled, and the light changes energy. The validation used Chromium with
SwiftShader, not a physical GPU.

## Optional custom RD shader compilation

The [sidecar](../../misc/scripts/webgpu_mini/shaders/README.md) translates
Godot-generated SPIR-V for the existing custom offscreen RD path and an
explicitly opt-in, opaque Mobile `ShaderMaterial` experiment. The latter
executes the material's actual vertex and fragment stages. Spot and
directional cascade receivers use the stock shader logic. With the current
sidecar, shadow casters also use the actual Mobile stages. A caster may
use only a vertex stage or a fragment stage with no color targets to
preserve raster discard (e.g. alpha scissor). Mobile's raw-depth lookup
is lowered separately to four bilinearly interpolated depth reads. This
is not general material or lighting support.

The caster path follows RD's render area, viewport and independently
clipped scissor, depth format and face winding. Translated draws keep
stock vertex/discard code, material bindings and push constants; they
use the shared depth attachment, viewport and scissor operations, not a
second atlas path. Without the current sidecar, the legacy fixed opaque
caster transform (including orthographic pancake) remains available. A full-area clear
uses the native depth load clear; a subregion needs a scissored depth-only
triangle with load/store so adjacent atlas entries survive. This also
handles clears in an empty list. There is no light-specific tile index
or atlas size in the driver. Both translated paths consume RD's actual vertex layout and use the
shader's reflected active locations. The implementation and tradeoffs
are described in the [vertex layout decision record](../../misc/scripts/webgpu_mini/vertex-layout.md).
Unsupported translated draws report the limitation instead of silently
falling back to a different silhouette. Omni/dual-paraboloid passes,
instanced drawing, multiview and general RD depth state remain outside
the verified subset.

Mobile scene and caster pipelines are translated in a Worker and compiled
when Godot creates them, not at their first draw. The driver tells Godot
that a specialized pipeline is missing until the browser has compiled it, so
Godot draws the ubershader in its place. Nothing replaces an ubershader.
Those made while the engine loads are translated on the main thread, because
no Worker message arrives until then; they compile at once, and the first
frame waits for them. Later ones only go before the specialized pipelines,
since they are drawn in the frame that made them or, mostly, never. At most
half the logical CPU cores, less one, compile these pipelines at a time: more
starve the main thread and finish no sooner. No draw is skipped. If a
pipeline is still missing when it is drawn, and for Canvas, sky radiance and
copy passes, the draw compiles it synchronously. All pipelines of one shader
share its translated stages.

The WebGPU device and the optional translator need nothing from the
engine, so they are requested when the page loads the translator and when the
engine module is created, while the engine's Wasm still downloads and
compiles. The page compiles the translator once for both translated paths;
its Worker compiles its own copy.

Every buffer that the CPU writes keeps one GPU copy, and only the ranges that
changed are sent again. Godot can write to a mapped buffer without telling
the driver, so those are compared with the bytes last sent. Bind groups are
kept per RD uniform set and pipeline layout, as the native drivers do, and
made again only when the set or one of its GPU buffers is replaced. Draws
between two submissions share one encoder, and consecutive skeleton
dispatches share one compute pass.

Run the browser oracle for the exact Mini JS clear and caster helpers:

```sh
python3 misc/scripts/webgpu_mini/shadows/verify_depth_pass.py \
  --engine-js platform/web/webgpu_mini.js --chrome "$CHROME"
```

The 16-bit and 32-bit depth probes read back neighboring regions after
updates and verify separate viewport and scissor and reverse-Z ordering.
These tests use software rendering and are not a performance measurement.

## Hard limits

The material fixture uses opaque, unshaded StandardMaterial3D, separate
one-instance triangle-list draws, uncompressed attributes, unmipped RGBA8
ImageTextures, nearest/linear filtering, repeat/clamp, one full-size viewport
and default post settings. It checks crossing planes, swapped creation
order and tilt, non-indexed and indexed geometry (including indices above
65,535) and an empty frame after the objects disappear. This is not a
test of MultiMesh, compressed imports, mip selection, anisotropy, arbitrary
material features, blending, general culling, skinning, stencil, MSAA, general
subpasses, scissor/viewport transforms, HDR, other tonemappers, SMAA or
Forward+. The shader family and 128-byte material layout alone cannot
identify every unsupported variant; a variant can silently render wrong.
Review all fixed offsets and shader bindings on any change to the 4.7.2
single-precision ABI.

Most declared resources are metadata until used, and ordinary RD buffers
have a CPU backing. Only selected formats/transfers are covered. Texture
views and slices alias the base resource; swizzles, arbitrary formats,
compressed data and slice semantics are not supported.
Compute/indirect/raytracing operations and secondary command buffers are not
implemented. This driver issues work in encounter order on one queue.
Synchronization IDs and query/limit responses are compatibility scaffolding,
not GPU fence, timestamp, memory or feature guarantees. Unsupported operations
may log a warning or be ignored. Error recovery, device loss and teardown with
outstanding work are not production-ready. Passing the fixture does not
establish broad compatibility or parity with any other renderer.
