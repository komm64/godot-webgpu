## B19: preserve true local reflection probes

Local probes are separate from the sky environment: an unrendered local
atlas can still be sampled by the stock scene material and occlude a
valid sky reflection. Leave the probes enabled. Admit the stock
single-view, single-sample RGB10A2+D32 scene pass with exact 2D color
slice and unsliced depth view. The same Mobile pipeline binds the real
GPUTextureView per face and keeps the captured geometry, sky, cull and
reverse-Z state. Clearing an empty pass targets the exact face and never
invents stencil storage. Use original CubeToOctmapShaderRD:0 indexed
copy with stock bindings and then the B17 roughness filter. No atlas
suppression, per-demo shader, extra texture per face, or common renderer
change. The depth-stencil viewport path and resolve remain separate;
multisampled probe faces and multiview are not added.

The same public-synthetic PCK (SHA-256 prefix 63f8d76a) rendered six
independent D32-backed RGB10A2 capture faces and six stock
conversion/filter mip draws. Six asymmetrically colored world surfaces
were visible to the probe, but not to the viewport camera. Two metallic
spheres reflected the nearby environment at two different roughnesses.
Hiding only the probe with real input made both spheres black. Both
saved frames were byte-for-byte identical to the browser .17 comparison
(81,920 visible RGB pixels), with zero targeted or uncaptured GPU errors.

The five saved same-PCK .17 comparison frames for the earlier Mobile
tonemapping/resolve test also remain byte-for-byte identical, covering
both D24 1× and 4× configurations. One separate run of unchanged
Platformer did not reach a presented frame in cloud SwiftShader: Chrome
crashed after three swap acquisitions and a CDP capture timeout. This is
not evidence of a physical-adapter rendering failure, nor a stock pass.

### Shader-material screen depth in local captures

The shader's reflected Mobile set 1, binding 9 is the float screen-depth
descriptor, normally a color R32F copy. When Godot renders a pass without
a back-depth copy it binds its actual 4×4 D16_UNORM texture. Vulkan's
descriptor accepts it; WebGPU distinguishes a depth view from a
filterable color view. Convert native D16 samples to a regular R32F
view only at that descriptor. Preserve the stock sampler and all source
values; never recreate the default from a guessed constant. The cached
view is refreshed only after real writes. Submission preserves the
ordering of recorded reads and writes. With no float32-filterable device
feature, reject this binding before issuing a malformed GPU draw.

The real-RD depth-reading probe fixture (PCK SHA-256 prefix 61ac277d)
reproduced the original three WebGPU errors on B19 and ran without
validation or page errors with this narrow fix using one derived depth
view. Release .17 differs in the red channel intentionally driven by
the depth read; the fix does not claim color parity for that fixture.
A separate browser oracle covers 96 samples, direct and linear, across
arbitrary D16 upload values, a partial native depth render-write, and a
later upload. Error stays below 4.85e-8 with one derived texture and
exactly three refreshes across all three source versions.

### Official Platformer on a physical GPU

B19's fixed runtime ran the official Platformer probe PCK on an RTX 2060
at the same 960×540 viewport and starting camera as the controls. The
mean RGB in the robot face was [69.54, 88.85, 134.47], against
[69.71, 88.90, 134.58] in the shipped .17 and [70.34, 89.30, 134.52] in
official Windows. D movement, Space takeoff and landing passed with
145 acquired frames and zero uncaptured GPU errors or page exceptions.
The previous B19 alpha had a deterministic depth binding error; the
actual screen-depth bridge above resolved it. This is a matched visual
region and basic game path, not a claim of equality for all effects,
timing, adapters, or Windows-native physics. The tested renderer stack
for this physical run was the unoptimized B19 probe; the size/Jolt
integration is a separate check.
