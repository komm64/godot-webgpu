# Optional shader translation for WebGPU Mini

This experiment is separate from the hand-written Mobile mesh path. It accepts
anonymous shaders created with Godot's ordinary `RDShaderSource` →
`shader_compile_spirv_from_source` → `shader_create_from_spirv` API. The input
is the actual pair of SPIR-V stages unpacked from Godot's Vulkan shader
container. Nothing is matched against example shader strings, names or hashes.

The engine keeps its existing shader reflection, draw ordering, attachments,
buffer upload and asynchronous readback path. A separate, optional Emscripten
module turns SPIR-V into WGSL when a compatible shader is created. The module
has its own memory and exception handling. The engine still uses stock
glslang. No additional WGSL compiler or example shader is embedded in the
template. With no sidecar script loaded, the optional path stays off.

## Reproduce

From the repository root, build WebGPU Mini as usual. Activate Emscripten
4.0.11 for the sidecar; use an official Godot 4.7.2 binary for the export
and Python 3.12 with Playwright and a WebGPU-capable Chromium headless shell.
Use a clean temporary location for the separate upstream checkout:

```sh
tools=misc/scripts/webgpu_mini/shaders
work=$(mktemp -d)
git clone --no-checkout https://github.com/Ludicon/spirv-cross-wgsl.git "$work/cross"
bash "$tools/build.sh" "$work/cross" "$work/translator.js"
python3 "$tools/verify.py" --godot /path/to/godot --chrome /path/to/chromium-headless-shell \
  --template bin/godot.web.template_release.wasm32.nothreads.zip \
  --sidecar "$work/translator.js" --expect "$(git rev-parse --short=9 HEAD)"
```

The build uses `git archive` at the exact public Ludicon revision
`1eefa795159ab2f4a46eeb31f02ca50dae614d9f`, not a branch tip or local edits.
The WGSL backend and SPIRV-Cross core are used under their MIT option;
the build includes the copyright and license notices in the generated file.
Keep those notices if distributing it. Do not commit the output.

To run the same fixture against a full reference renderer, omit `--sidecar`
and pass the corresponding template and expected revision. To try another
project, include the generated JS as a normal script before engine startup
and serve it with the Web export. No network fetches are necessary at runtime
other than the local application files.

## Scope and checks

- One non-indexed triangle list, position at location 0 (float3, configurable
  stride/offset), one std140 uniform buffer at set 0 with its actual reflected
  binding, one RGBA8 UNORM offscreen target. Use normal writes, a full viewport
  and no depth, culling, blending, instancing, push constants or specialization.
  Only trusted shaders from your own project should be used. Other variants
  are unsupported and not all unsupported state is diagnosed.
- Four 32×24 draws change the UBO transform and color, exchange vertex axes,
  branch on interpolated UVs and move the UBO from binding 3 to 7. Each vertex
  record includes padding. The test checks all four GPU readbacks byte-for-byte
  against a CPU oracle, and checks the sidecar's compile, draw and free counts.
  A vertical inversion is observable: the quad is off center. SPIRV-Cross's
  existing `flip_vert_y` option already handles the Vulkan/WebGPU convention.
- This is not support for arbitrary `ShaderMaterial` or the full Mobile shader
  family. No performance, real-GPU, threading or device-loss claims. Translation
  is synchronous. Unrecognized layouts can still be unsupported by Mini.

The fixture has a camera to keep the ordinary empty 3D viewport active;
the four offscreen textures, not the displayed canvas, are the test outputs.
To run the negative control repeat the Mini command without `--sidecar`. It
must **fail**, with no translated draws and an incorrect image. A launch
failure or script parse error is not a valid negative control. The old path
can log an unsupported shader warning; it is not a second translator.


## Experimental ordinary ShaderMaterial path

For an exported Mobile scene, load the same generated script before engine
startup and opt in explicitly:

```html
<script>window.webgpuMiniSpatialShaders = true;</script>
<script src="translator.js"></script>
```

The named Mobile translator requires SPIR-V 1.4 or later (the stock
Mobile compiler already emits 1.4); the anonymous offscreen path is unchanged.

The driver now passes the named Forward Mobile vertex/fragment SPIR-V stages
that Godot compiles for ordinary opaque ShaderMaterials. The compiler adapter
prunes inactive resources, reserves one uniform binding for Vulkan push
constants, and gives a typed zero to otherwise undefined scalar numeric
returns before emitting WGSL. It exports the binding and specialization
metadata from its own code generation rather than parsing the resulting
WGSL. The active locations select the corresponding real RD vertex
attributes, including their actual format, binding, offset and stride.
A shader that does not read a location does not require that stream. The WebGPU
driver uses Vulkan-style Godot buffers and textures, not a hand-coded
replacement for the material's vertex or fragment logic.

The experimental path targets one opaque Mobile color pass, full viewport,
triangle lists, supported RD vertex formats, reverse-Z depth and stock
face culling. The current sidecar also translates the shadow
caster's actual vertex and, when present, fragment stage. The
[shared rectangle-aware depth pass](../../../../platform/web/webgpu_mini.md)
preserves zero color attachments, including coverage changes from alpha
discard. The compiler WASM is unchanged; both stage kinds use the same
SPIR-V-to-WGSL frontend. Use it only for trusted local projects. Stock
comparison samples keep their comparison sampler.
For the Mobile raw shadow-atlas reads at set 1 binding 4, with the linear
clamp sampler at set 1 binding 14, WebGPU cannot bind a regular filtering
sampler to a depth view. The adapter replaces just the supported explicit
LOD-zero sample with four clamped texel loads and bilinear interpolation.
The driver verifies the actual sampler state and binds a single-layer,
single-mip depth view. No extra float texture or nearest-sampler substitution
is used.

The four-tap GPU oracle is independent of the directional fixture, which
uses actual comparison sampling (PCF) rather than that raw-depth path.
Translated casters support deformation and alpha scissor within the
verified subset, not arbitrary materials. Use a matching B7 sidecar; a
previous sidecar cannot consume the new vertex layout payload. With the
flag absent, the fixed B2 receiver stays selected. Omni shadows, active
descriptor arrays, Vulkan input attachments, transparent materials and
arbitrary animation remain outside scope. This is not a default mode or
a performance solution: the prototype uploads bindings per draw.
See the companion verification bundle for the exact runnable fixtures.

Run the focused four-tap check with an offline glslangValidator installation:

```sh
python3 "$tools/depth_tests/verify_cases.py" --sidecar "$work/translator.js" \
  --chrome /path/to/chromium-headless-shell
```

It compares browser readbacks against a CPU bilinear oracle (including
out-of-range UVs and one-texel axes), verifies that nearest disagrees, and
checks comparison-sampler preservation and rejection of other raw-depth
shapes. It deliberately does not validate a spot-light shadow pass.

### Optional stock 2D particles compiler

The same translated sidecar can opt into the stock particle process and
unsorted instance-copy route. It runs the generated shader for each
material, not an embedded particle shader. Build the optional Khronos
normalizer from a local godot-webgpu .17 reference checkout at
254ee83f69dcc26d5614478a10261a34c16d09bb using Emscripten:

    python3 particles/build_optimizer.py /path/to/godot-webgpu-0.17 /tmp/particle-opt.js
    ./build.sh /path/to/spirv-cross-wgsl /tmp/translator-core.js
    cat /tmp/particle-opt.js /tmp/translator-core.js > translator.js

Use the resulting translator.js in the same Web export setup as above;
nothing changes in a game project or exported PCK. Without the normalizer
this opt-in path is unavailable. It lowers the generated stock collision
texture descriptor array into explicit descriptors using Khronos'
variable-index expansion, dead-code elimination and scalar replacement,
and keeps the original material bindings. The normalizer is not involved
in Canvas, Mobile material, skinning or other non-particle compilation.

The experimental copy route currently handles unsorted 2D instances.
Generated GPU storage stays authoritative from process to copy to Canvas.
CPU updates are ordered with GPU consumption, but synchronous CPU
readback (for example the explicit current-AABB query) remains
unsupported rather than returning stale coordinates. Sorted particles,
3D instances, and collision/subemitter behavior have not been fully
verified. The browser must support standard-layout uniform buffers.
