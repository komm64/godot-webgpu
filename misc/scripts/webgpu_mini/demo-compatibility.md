# Experiment B: first official demo coverage

The acceptance fixture is the Godot demo repository revision pinned by the
WebGPU CI, not a new custom scene. Export each project once for Forward Mobile
and feed the same PCK to both engines. Keep the original MSAA configuration for
the final comparison. The MSAA-off Squash copy remains a diagnostic control,
not a deployment workaround.

## Design decisions

- **Keep RD's descriptor identity.** SPIR-V combined sampled images stay a
  single sampler/texture pair in Godot. The pinned compiler separates the
  pair into two WebGPU slots and describes both in its manifest. Ordinary
  reflected bindings keep their slot, synthetic samplers use a collision-
  checked reserved range. Do not reconstruct a sampler from its texture, bind
  a dummy LTC table, or key the behavior on a demo or material name. A stale
  sidecar is rejected by the layout-ABI check.
- **Keep instance semantics.** Pass the exact instance count and first
  instance to WebGPU. Bound the per-instance streams with the last instance,
  rather than replaying N single-instance draws, which would change the
  instance index and increase work. The fixed prototype path stays narrow.
- **Resolve at the RD subpass boundary.** Use true four-sample attachments,
  keep the multisampled image while draws are in progress, then use one
  load-and-resolve pass before the next subpass samples the single-sample
  target. This also handles an empty cleared scene. Resolving after every
  draw would cost extra bandwidth; silently disabling MSAA changes the image.
  This is the existing experimental per-draw submission model, not a new
  render graph. Deliberately do not claim fractional regions, depth resolve,
  arbitrary formats, or sample counts WebGPU does not guarantee.
- **Build stock resource classes, not stubs.** GridMap, FastNoiseLite, and
  Ogg/Vorbis are enabled in the experiment's build recipe. Keep these build
  changes separate from rendering so failures loading a scene cannot be
  mistaken for failures drawing it.

No changes are needed to shared `core`, `scene`, or `servers` code for
these changes. Browser tests with SwiftShader are not a physical GPU or FPS
claim. Full Canvas, sky, and postprocessing parity are separate gates.

## B9: draw Canvas with the same translated raster backend

Canvas's stock RD variant already contains the rendering rules for rectangles,
sprite atlas regions, Control clipping, glyph atlases, 2D triangle meshes,
custom CanvasItem materials, and specialization flags. Its quad batch is one
indexed, instanced RD draw. None of that data is re-created as WebGPU UI.
The Mini driver now supplies the actual SPIR-V pair, RD layouts and buffers,
reflection bindings, and push constants to the same sidecar used for Mobile.
The shader adapter selects Canvas mode separately from Mobile so Canvas never
inherits the Mobile shadow-atlas slot lowering.

The backend distinguishes the attachment routes: a color-only Canvas pass
is not a color-plus-depth scene or a shadow map. For Canvas it forwards the
actual target view format, viewport and clipped scissor separately, color
component write mask, blend operations and factors, and dynamic blend
constant. The viewport is not cropped to the scissor. A fully clipped or
empty draw list still honors a full color load-clear; a loaded target is
not cleared just because the Canvas layer renders after the 3D scene.
A clipped clear does not silently become a full-target clear.

This keeps the engine's Canvas batching, layer order, lighting, material
layout and text logic upstream. Alternatives rejected were duplicating the
quad/text shaders, baking or drawing a special HUD overlay, moving Canvas
draws to a second WebGPU canvas, and adding a second reflection or
vertex-stream implementation. These either introduce a parallel renderer,
mis-handle application-defined materials/RD targets, or create cross-driver
maintenance and merge conflicts.

The new route is a single-color, single-view, one-sample first subpass for
triangle, triangle-strip, line, line-strip and point draws. Support for dual-source blending, arbitrary
Canvas multisampling/attachment configurations, backing-buffer copies and
effects, point-size emulation, and parity of all 2D lights/shadows is not
implied. Browser software verification alone is not hardware or FPS evidence.

Canvas glyph atlases also exposed discarded RD TextureView component
mapping. Preserve the mapping on original and shared sampled views, and
use WebGPU's optional [texture-component-swizzle](https://www.w3.org/TR/webgpu/#texture-component-swizzle)
feature when an actual nonidentity view needs it. This keeps source bytes,
copies, mip levels, and other views of the same texture intact. Expanding
font atlases on upload would change raw RD texture semantics and conflate
the storage format with a particular view. On an adapter without the
feature, affected nonidentity views are reported unsupported; there is no
silent fallback to an incorrect red rectangle around a glyph. Ordinary
views and equivalent R8/RG8 defaults do not require the feature.

Against 4.7.2-komm64.17 in Chromium 156/SwiftShader, the identical Canvas
oracle PCK (35bc3177aa3cd44fa9feb357cba727e7dc9cad243aac2a1db8cd10df448d5fe5)
matched 13/13 color checks (opaque, blend, clip, texture/atlas, and polygon)
and all 855 yellow glyph pixels by count, with no WebGPU or page errors.
The screenshot is not byte-identical: 47 of 76,800 pixels differ, all in
one glyph region, which matches exactly after a one-pixel horizontal shift.
No difference outside that glyph was measured by this fixture.

## BC3 textures used by Lights and Shadows

Use the adapter's optional BC support and RenderingDevice's block dimensions.
Copy extents stay in texels; byte rows are in blocks, including logical edge
mips smaller than 4×4. Compressed images are never render attachments. Leave
unsupported compressed formats and 3D compressed textures out rather than
advertise generic support.

In Chromium/SwiftShader, a BC3 sRGB view of a linear native allocation
returned linear-view samples. A truly sRGB allocation produced correct
transfer-function decoding. Do not reinterpret after filtering in WGSL,
which would be wrong for bilinear samples. Lazily create a second compressed
allocation only for a requested sRGB view, copy the compatible mip blocks
on the GPU and invalidate it after uploads. Free both with the owner. This
costs one extra compressed copy when the alias is needed, not an RGBA
decompression or a copy on every draw. Bare linear views stay unchanged.

The 27 fragment-sampled probes cover linear, sRGB and updates after alias
creation across four mip levels/two layers, plus an exact packed tail-mip
buffer readback. The live RD test renders equivalent RGBA8 and BC3 quadrants:
both gray patches read RGB (123,125,123) on the candidate. Release .17
shows (123,125,123) uncompressed and (185,186,185) compressed in this test
on SwiftShader. Do not treat the latter as the color target.

## B10: record compatible translated draws together

On the same current Platformer probe PCK, B9 had made 924 submissions and
presented just three canvas frames when the first visible/input gate
timed out in Chromium/SwiftShader. The GPU still drew scene/shadow geometry.
Counted submissions and completed-game input are useful separate checks;
this result is not a timing claim about hardware.

One WebGPU render pass can encode consecutive supported draws to the same
color/depth views, even when shaders, samplers, scissor rectangles, or
blend constants change. Preserve RD's load/clear and explicit subpass and
draw-list boundaries. Ordinary nontranslated operations still use one
in-order queue. Flushing before immediate writes/submits and texture
destruction ensures a shadow atlas partial clear, 4× resolve, lazy BC3
view copy, and readback observe the already recorded draws. Resolve
sampled views before taking a batch upload span, because an sRGB alias
can kick off a copy and flush the pending pass.

A bounded mapped upload arena snapshots each draw's bytes independently
of subsequent writes to the same WASM pointer. Uniform/storage offsets
use the adapter's indicated alignment. The vertex and index offsets are
four-byte aligned, and all draws bind read-only spans of the same pages.
Unmap before submission and destroy after submission. Larger input may
force a fresh batch before the next draw; it never splits a draw or
changes its attachment clear. This does not cache mutable RD pointers
across draws or frames.

Alternatives rejected: keeping an encoder for the entire frame (too easy
to reorder explicit copies, clears and resolves), grouping by shader or
texture (breaks draw/alpha/depth order), reusing uploads by WASM pointer
(identity does not prove unchanged content), and a long-lived upload
ring requiring queue completion fences. No shared RD or scene code is
changed. Legacy nontranslated drawing retains its immediate submission.

Superseded: snapshotting every draw made the CPU cost of a frame grow with
its draws. The driver now keeps one GPU buffer per RD buffer and sends only
changed ranges. This does not rely on pointer identity: writes are tracked
per RD buffer, and mapped buffers are compared with the bytes last sent.
A write that would change data read by an already recorded draw is ordered
after that draw.

## B11: distinguish color resolve, depth resolve and fullscreen input

A WebGPU render-pass color resolve cannot write the R32F texture expected by
Godot's Mobile raster depth resolver. Consume the explicitly bound single
SAMPLER_WITH_TEXTURE pair's depth image, validate the requested four samples,
and average the actual four per-sample depth values into the R32F attachment.
Preserve RD's submission order and take a depth-only view, including when the
producer also has stencil. Only multisampled depth images acquire sampling
usage; multisampled color still follows the attachment resolve path.

Using sample 0, min/max, or a resolved color resource would change the
stock shader's result. A full WGSL compiler path for this one built-in
would need to reinterpret the stock SPIR-V sampler2DMS as a WebGPU
multisampled depth type from the view metadata (the SPIR-V declaration
does not encode the actual D16/D24 attachment format). A small explicit
average on the actual depth view avoids that format guess. The first route
covers the full, single-view four-sample draw used by the stock effect;
other shapes fail visibly.

Fullscreen sampling is not the same as a Mobile subpass input. Ordinary
tonemap and blit draw from the actual sampled resource at set 0, binding 0.
A Mobile input-attachment subpass still takes its previous color attachment
from the recorded route. Do not bind the first incidental texture (such as
exposure, glow, or a LUT), mistake its sampler for the source, or read an
attachment while writing it. Fixing source selection alone does not claim
stock color/tone algorithm parity.

Chromium/SwiftShader direct readback checked 462 pixels across D24+stencil,
D16 and D32 at two producer values. Error from the analytical mean was
at most 3.06×10⁻⁶. The previous producer batch was still pending when each
resolve was requested; wrong sample count, extent, source and target were
rejected. This is not a physical-GPU performance claim.

The standalone Mobile (normal and 1D LUT) and ordinary tone passes now
share Canvas's color-only raster path: use the original shader stages,
specialization constants, sampler bindings and push data, not a copied
AgX curve. Current translators may leave the unused sampler declaration
for textureLoad in their manifest; filter declaration-only samplers
from WebGPU bind groups without losing the original RD pair. For example,
the ordinary auto-exposure texture is R32F and loaded, not filtered.
The packed shader uniform layout is feature-gated. Neither this
translation nor the depth resolver touches shared rendering code.

True Mobile subpass input still uses the existing presentation fallback;
do not treat its result as equivalent to the stock shader. This also
does not add sky, the general compute path, or skinned vertex updates.
The browser tests distinguish character physics and visible rendering:
a responsive probe alone is insufficient if the model is not drawn.

## B12: carry stock skeletal deformation from compute into raster

Godot updates each dirty mesh-instance surface with its own SkeletonShaderRD
dispatch. The generated vertex buffer is storage binding 0:1; the other
five storage bindings are read-only source/morph/bone data. Match that
signature, the fixed 64-wide workgroup and the stock 96-byte push block.
Translate the actual 2D/3D compute stages instead of recreating their skin
weights, normal encodings or blend-shape arithmetic in C++/JavaScript.

Only the stock compute output becomes a persistent GPU storage+vertex
buffer. Keep it by the RD buffer's stable ID, submit the compute after
any pending earlier raster draws, and bind the result directly in later
translated draw lists through the same queue. Read-only arguments still
use CPU snapshots; source bytes do not masquerade as computed output.
Destroy the GPU allocation with its owner, including an allocation made
before a failed dispatch. Motion-vector surfaces may use separate buffer
IDs without reusing the wrong pose.

This narrow bridge does not claim arbitrary compute or a general GPU
buffer backend. CPU mapping/copy of GPU-owned geometry and fixed raster
fallback are refused rather than reading stale bytes. An overlapping or
unaligned GPU vertex record that cannot be bound natively is also refused.
The actual Platformer Robot's two and Enemy's three imported surfaces have
bones, normals and tangents, so their packed eight-byte normal/tangent
stride is native. Do not repack or silently drop lanes for those meshes.
For other layouts a future bounded GPU repack can preserve the real lanes.

Alternatives rejected: hand-copying the shader equations into a CPU skin
implementation, readback and re-upload per pose, and a demo-specific static
mesh. All impose synchronization or visual/maintenance drift. The direct
GPU test checks nine XYZ components (maximum error 8.59e-8), six packed
normal/tangent result words, and two translated raster draws on opposite
sides using the same GPU buffer before and after the next compute submit.
No shared renderer or scene sources are changed. Rendering was tested in
Chromium/SwiftShader; the minimal template still uses its built Godot
physics engine, so performance and exact Jolt trajectory are separate gates.

## B14: admit only representable scene attachments, then draw the viewport sky

Mini's existing Mobile scene raster uses a single rgb10a2unorm color
attachment and depth24plus-stencil8, with base, single-layer 2D views.
Its generic view code does not preserve attachment identity for a cube or
array face or a nonzero mip. Check the actual RD pass and framebuffer at
pass entry. Require the matching formats, compatible sample/resolve
topology, and views the current backend can represent. This also prevents
the empty-pass clear or a later subpass from writing to or reading from
a substituted attachment. Canvas, depth-only caster, and distinct raster
depth resolve keep their existing routes.

The single-view SkyShaderRD:0 viewport sky uses the existing translated
Mobile raster and current material, texture, and camera bindings. It
issues the stock three-vertex, no-stream geometry at reversed-Z far depth
with GREATER_OR_EQUAL and no depth writes. This also covers a frame
with no foreground. Do not draw a background quad with separate color
logic: it would lose the renderer's projection, material, and per-sample
foreground coverage. The engine can use the same shader for reflection
faces, so the pass capability check applies to those attachments too.
Keep unsupported cubemap render targets, subresource views, radiance,
half/quarter sky producers, and multiview outside the implementation;
do not disable probes in upstream code or match a project-specific name.

The browser oracle exports one Godot PCK with PanoramaSkyMaterial and a
user sky shader sampling a six-layer texture, 1×/4× MSAA, a foreground
occluder, sky rotation, and an empty foreground. It also records four
actual RenderingDevice empty draw lists. B12 silently submitted all four
with base single-layer D24-backed attachments, even for a D32 target,
array layer 1, and mip 1. B14 submitted only the representable draw list;
the public .17 control submitted all four with their genuine format and
subresource. B14 and .17 matched 345,598 of 345,600 RGB pixels over the
six visible states (maximum 1 per channel). This measures the scene sky
and the capability boundary, not completeness of the reflection or
volumetric producers or hardware performance.

## B15: preserve Mobile alpha state and default theme icons

Reuse the same conversion of RD color factors, blend operations, and
write masks for a validated Mobile scene attachment as for Canvas.
Keep the Canvas shader-lowering mode separate. A Mobile draw with
depth testing disabled uses the current depth attachment with
compare ALWAYS and no writes; a depth-tested pass keeps its actual
compare and write settings. Preserve the renderer's existing sort,
the shared color/depth pass, and the existing resolve boundary.
The paired sidecar advertises the optional scene-color capability so
an older sidecar keeps the previously supported opaque subset.
Sampling an active attachment remains unsupported. This adds no
special material, glyph shader, overlay canvas, or per-node ordering.

Enable the stock SVG module in the small build. The default theme
creates CheckButton and OptionButton artwork from SVG-backed
DPITexture resources. Without that module the renderer sees blank
icon pixels even when the UI control works. Restoring the producer is
smaller than shipping special bitmap icons or patching the theme and
consumers. Keep Jolt and optimization unchanged from B14; any Jolt
experiment must use a separate artifact.

The 1×/4× same-PCK browser oracle compared a real Label3D behind an
occluder in both depth modes, two overlapping transparent materials
with reversed render priorities, and the actual theme switch and
arrow. The targeted pixel probes match .17 in all three captured
states. Whole-frame RGB matches 248,643 of 248,832 pixels; all
remaining differences are within one Canvas text-glyph region, not
the scene labels or icon footprints. A direct paired-sidecar test
changed nonzero blend constants between deferred draws at both sample
counts, checked 256 RGB pixels exactly, and verified a later depth
test still saw the original depth. These tests do not cover arbitrary
screen/depth reads, custom render effects or particles.

## B16: translate the Mobile color input subpass

Use the same Godot TonemapMobileShaderRD stage for a single-view viewport
as for the ordinary sampled-source route. The sidecar lowers the active
color input attachment at set 0, binding 0 to a 2D texture and its direct
read to an unfiltered mip-zero load at the actual framebuffer coordinate.
Keep the stock shader's specialization constants, push constants, LUT
descriptors, exposure, debanding and color-space operations. Do not
replace the AgX or Linear curve with another implementation or approximate
an input attachment with a filterable UV sample.

Only admit a whole-view color postprocess pass whose RD input is precisely
the previous supported scene color (the single-sample attachment or its
4× resolve). Check its format, view identities, shader binding and active
attachment boundaries separately. The previous pass already flushes
and resolves through the existing code. The translated program uses the
same color-only raster path, and the paired sidecar advertises the new
capability. Other subpass shapes retain the existing fallback; there is
no new support for multiview, per-sample inputs, arbitrary user-defined
input attachments, or unsupported reflection producers.

One same-PCK scene compared the released .17 path with Linear and AgX,
1× and 4×, and a live 1D color-correction LUT. All 122,880 visible RGB
pixels in five saved states were identical. The candidate executed 86
stock translated input-attachment draws and 33 native MSAA resolves;
the previous prototype repeated the same output colors while the
application changed the tonemapping curve and LUT. This checks display
color for the supported pass, not shader startup or performance parity.

The independent Dodge particle investigation remains separate. The
stock process shader includes a dynamically indexed array of seven
3D resources and a source-emission atomic even without colliders in
the scene. The paired B15 compiler rejected that resource array; the
stock no-sort copy shader also hit its nonfinite-constant diagnostic.
Repairing those producer/consumer contracts is not equivalent to
drawing an approximation of the trail.

## B17: use Godot's raster sky-radiance path and draw into real texture slices

Do not advertise RGB10A2 as a WebGPU storage texture. Stock Mobile already
selects raster octahedral downsampling and GGX roughness filtering when
its radiance format is renderable but not storage-capable. Translate the
original depthless single-view sky seed (SkyShaderRD:3) and stock octmap
raster shaders. The seed has a nominal RD depth test, which is inert on
this verified color-only pass. No scene or material changes are needed;
the scene shader samples the produced radiance with the stock bindings.

Give an RD texture slice its own logical binding identity and retain the
backing WebGPU texture. Use exact mip and layer ranges when sampling,
rendering or clearing a color view, and compare both intervals to admit
disjoint feedback-free views. The proposal avoids an additional texture
and copy for every mip, and also avoids allowing arbitrary feedback.
Check dimensions, supported color formats, attachment scope and the
actual view extent. Scope this milestone to whole-rectangle single-view
sky/roughness effects; local probe capture faces (including D32), their
cube-to-octmap step, and auxiliary half/quarter sky inputs are still out
of scope. The viewport background remains its independent B14 pass.

One same exported PCK (SHA-256 prefix 6cba9c4a) uses a user cubemap sky,
fixed nonzero ambient color, no direct lights, and metallic spheres at
two roughness values. Switching only Environment.reflected_light_source
off made both regions exactly black, with the viewport sky unchanged.
Both 256×160 captures are pixel-identical to .17 (81,920 RGB pixels
total); the experiment exercised real RGB10A2 radiance layer/mip draws.
The previous driver could not produce those reflections. A separate
diagnostic read back nonzero RGB10A2 data across four roughness layers
and observed the same backing array bound to the scene shader. The
untouched official Platformer also passed the stock browser input and
presentation smoke on SwiftShader, but that check does not establish
image parity with its numerous local probes or physical-GPU performance.

The size-optimized Jolt build retained the exact two-frame radiance result.
On the RTX 2060, the B17 beta ran the official Platformer, but the stock
robot face remained nearly black, as in B16. The complete stock scene
remains a separate acceptance test; the new capability is proven for the
sky-only radiance path without a local probe atlas.

## B18: use the stock projector atlas copy

Translate the original single-source CopyToFbShaderRD:0 and bind the
stock indexed quad and section push constants. The destination is the
same RGBA8 texture-slice path as B17, so mip downsampling never samples
the mip being written. Do not bypass the atlas by changing the game
or baking the logo directly into a scene.

The untouched Lights and Shadows PCK (998adadd…) reached Spot Light
With Projector and rendered the projected logo, dark in B17. A fixed
two-spotlight fixture (50a5f2a2…) rendered both atlas entries and
rebuilt them after changing only the left projector. The left-region
changed-pixel footprint matched .17 (2,311 pixels above threshold);
the unchanged right region had zero changed pixels. The shapes and
live update matched, not every light color or shadow edge. The
panoramic/omni conversion is not established by these tests.
## B20: keep stock 2D particle simulation, copy and Canvas input

Compile the actual generated process stage for each material, with one
optional pinned Khronos normalizer to lower the dynamically indexed
collision texture descriptors to explicit WebGPU bindings. Run the
ordinary stock unsorted 2D instance copy, retaining the material's
userdata stride, original push data and inactive transform sentinel.
Canvas already reads these instance records; bind the GPU-owned storage
directly instead of making a CPU particle system, an extra vertex copy
or a demo-specific trail. Queue CPU uploads before actual dependent GPU
work. CPU readback remains an explicit limitation rather than a
successful-looking stale read.

Do not advertise RGB32Float texture support. Godot's image-format
negotiation already converts RGBF to RGBAF without discarding the
curve's RGB channel values. This restores the actual stock CurveTexture
sampling in Dodge without adding a competing conversion path.

One identical-PCK two-emitter fixture verified both ordinary
ParticleProcessMaterial (one userdata lane) and a distinct authored
particle shader (zero lanes), through real keyboard input and visible
movement. It recorded 94 process dispatches, 74 instance copies and 74
Canvas reads of persistent GPU buffers, without GPU or page errors.
The untouched official Dodge PCK matched .17's visible decaying ghost
trail after Start and D (49 process dispatches and 35 copy/Canvas reads;
no targeted, JavaScript or WebGPU errors). The animated captures are
not pixel-exact timing comparisons. Only tested unsorted 2D cases
are claimed; 3D, sorted modes, and CPU readback remain outside scope.
