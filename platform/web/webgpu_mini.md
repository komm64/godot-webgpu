# WebGPU Mini — a boundary experiment, not a replacement renderer

The question is whether **stock Godot 4.7.2** can run a small Forward Mobile
scene and an asynchronous RD texture round trip on the web without changing
the shared renderer. This opt-in experiment starts from
`ed1daf0bf001b61586d9930840f2f1394092c079`. It is **not** the production
WebGPU backend. Do not distribute this template with real games.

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
turns off threading, WebGL and dynamic linking. It uses an **unoptimized**
template to reduce build time. To check whether a future stock change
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
For an uncommitted patch over stock it is `ed1daf0bf`; a committed branch
build will show its own SHA. Record the ZIP, Wasm and project hashes too.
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
  Mobile render list and RD graph run. No private engine hooks are required
  in `core`, `scene` or `servers/rendering`.
* Stock glslang builds SPIR-V on startup. The engine's own
  `RenderingShaderContainerFormatVulkan` supplies reflection/serialization;
  no Vulkan device or imported WebGPU translator is involved. Render
  commands use **hand-written WGSL for a fixed subset** dispatched by RD
  shader family. This is **not** a GLSL/SPIR-V to WGSL compiler.
* The mesh path uploads actual position/index bytes and constructs an
  aligned uniform from the scene projection/view, instance transform and
  StandardMaterial3D albedo. Subpass color/input attachment identities
  route the offscreen render through an identity pass and a canvas blit.
  There is no frame image, test color, texture pattern or expected transform
  embedded in the driver.
* RD regions carry the upload and download offsets. The browser queue uses
  `writeTexture`, `copyTextureToBuffer` and `mapAsync`. The Wasm staging bytes
  are populated from the mapped GPU buffer, not the upload buffer. The Web
  loop yields while a mapping is pending so stock RD can drain its frame
  slot synchronously. This blocks subsequent frames until the map completes;
  it is not a general asynchronous scheduling solution.

## Hard limits

Only test one opaque, unshaded, uncompressed float3 triangle-list mesh,
one instance, a solid base color, one full-size viewport and default post
settings. Extra scene draws can clear earlier ones. GPU draw state is a
subset: no lighting, depth testing, blending, material textures, skinning,
MSAA, arbitrary subpasses, scissor/viewport transforms, custom shader
semantics, HDR, color mapping, SMAA, or Forward+. The identity pass does not
implement production tonemapping. A changed shader variant sharing a family
name can produce a wrong result instead of an error. The uniform layout is
pinned to the 4.7.2 single-precision ABI; review it on any update.

Most declared resources are metadata until used, and ordinary RD buffers
have a CPU backing. Only selected formats/transfers are covered. Texture
views and slices alias the base resource; swizzles, arbitrary formats,
compressed data, synchronous downloads and slice semantics are not supported.
Compute/indirect/raytracing operations and secondary command buffers are not
implemented. This driver issues work in encounter order on one queue.
Synchronization IDs and query/limit responses are compatibility scaffolding,
not GPU fence, timestamp, memory or feature guarantees. Unsupported operations
may log a warning or be ignored. Error recovery, device loss and teardown with
outstanding work are not production-ready. Passing the fixture does not
establish broad compatibility or parity with any other renderer.
