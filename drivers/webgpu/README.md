# WebGPU rendering device driver: design

Status: revised after review (section 11). No driver code exists yet on this
branch.

The goal is that every official demo looks and behaves in a browser as it
does with the native Windows build of the same Godot version and renderer.
It is a sibling of `drivers/vulkan`, `drivers/d3d12`
and `drivers/metal`: it implements `RenderingDeviceDriver` (RDD) in full, and
what WebGPU cannot do is emulated here, not avoided in the renderer.
Base: `4.7.2-stable`.

## 1. Constraints that shape the design

| Constraint | Consequence |
|---|---|
| The browser's main thread cannot block, and promises only resolve after returning to the event loop. | Waiting needs JSPI, a worker that owns the engine, or a canvas copy; prototype 0 decides (section 5). |
| A `GPUDevice` and its objects belong to one JS thread. Emscripten cannot share them between pthreads. | Only the device thread touches WebGPU. Other threads record data (section 3). |
| At most 4 bind groups, no push constants in the bound header. | Push constants are a uniform buffer with a dynamic offset; bindings are allocated after reflection (section 6). |
| Layouts state sample type, view dimension and storage format. RD's do not. | Bind groups are made per WebGPU layout, on first use (section 6). |
| Invalid work is reported asynchronously and loses the whole submission. | Validate in the driver in dev builds; tests fail on any uncaptured error. |

## 2. Files and build

- `rendering_context_driver_webgpu.*`: adapter, device, the canvas surface.
- `rendering_device_driver_webgpu.*`: the RDD.
- `rendering_shader_container_webgpu.*`: container, reflection extras, WGSL.
- `spirv_to_wgsl.*`: the only file that sees the translator.
- `wgsl_storage_images.*`: device-dependent storage image lowering in WGSL.
- `thirdparty/spirv-cross-wgsl`: SPIRV-Cross with a WGSL backend, in its own
  namespace, since macOS editors also link the stock copy for Metal. Built
  with exceptions on in a cloned environment, as `drivers/metal/SCsub` does.

`webgpu=yes` enables it. On web it builds the whole driver with
`--use-port=emdawnwebgpu` (compile and link). Editors for other platforms
always compile the container and translator, and only those, so that every
editor can bake shaders for the web export.
`opengl3=yes` may be built in too; a canvas only ever gets one context type.

The loader makes a WebGPU device only when the page's configuration has
`renderingDriver: "webgpu"`. This branch's editor writes it for Forward+ and
Mobile. An official 4.7.2 editor exports with this template too, but does not
write it (or bake): add it to `GODOT_CONFIG` in the exported page by hand.

The C++ code uses `webgpu.h` from the port, not the older header in the
Emscripten sysroot. Features newer than the port's header are requested from
JavaScript when the device is made, and used through one small JS library.

## 3. Objects, threads and command buffers

Every RDD ID points to a C++ struct holding the RD description plus, once
made, the WebGPU handle. Creating one off the device thread fills in the
description and queues the handle's creation. Creation, writes, submissions
and frees go through one ordered queue, so a main-thread call can never
overtake work another thread queued earlier.

Freeing calls `destroy()`, not only `release`, because JS garbage collection
is too late for GPU memory. It happens only after the last submission that
uses the object has completed and no CPU access (map, readback) is pending;
WebGPU rejects a submission that names a destroyed resource.

Command buffers, primary and secondary, are CPU-side command lists. They are
replayed into a `GPUCommandEncoder` in `command_queue_execute_and_present()`.
One path serves the main thread, RD's transfer workers and secondary command
buffers. Recording, copying and encoding are timed separately; a second,
direct encoding path is added only if replay shows up in profiles.

Transfer workers move their copy commands and snapshot the staging ranges
into one queued operation. The main thread drains the queue in order before
its own device work, so pool resets and staging reuse are safe immediately
and later frees cannot overtake a copy.

The device thread is the browser main thread. `RENDER_SEPARATE_THREAD` and
`PROXY_TO_PTHREAD` are not supported at first; asking for them is an error
with a message. No thread ever waits for work that only the main thread can
do while the main thread is waiting for it.

Barriers are no-ops: `API_TRAIT_HONORS_PIPELINE_BARRIERS` is false. WebGPU
orders passes and dispatches itself. RenderingDevice already forbids using a
resource in conflicting ways inside one pass, so replay does not handle it.

## 4. Buffers and textures

**CPU-visible buffers** are plain memory plus a GPU buffer of the same size.
`buffer_map()` returns the memory, and it stays valid until unmapped.

- *Staging (upload).* At submission, the ranges named by copy commands are
  sent with `writeBuffer()` to the GPU twin, then copied by encoded commands.
  Synchronous replay combines ranges up to 4 KiB apart before encoding,
  except for sources also written by GPU commands. Unaligned buffer copies
  and clears use temporary storage buffers. One compute invocation updates
  each destination word, preserving neighbouring bytes.
- *Persistent (`BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT`).* RD picks the slice;
  each command records the slice and offset it used when recorded, never a
  global frame index. Mapped slices are sent before the submission, up to the
  size given to `buffer_flush()`. The instance buffers of the 2D, Mobile and
  Forward+ renderers give it, because they are far larger than what a frame
  writes.
- *Readback.* Each outstanding download has its own `MAP_READ | COPY_DST`
  buffer (section 5). Replay records the bytes a copy writes into it, and the
  next `fence_wait()` maps all of them in one JSPI suspension and copies them
  into the CPU shadow that `buffer_map()` returns.
- *Texel buffers.* `buffer_set_texel_format()` is used by RD. The translator
  lowers typed texel fetch and store to a storage buffer with format
  conversion in WGSL.
- *Aliased storage.* WebGPU rejects one buffer in two writable bindings of a
  group, which RD does with placeholders (particles' unused emission buffer).
  Every later such binding gets a stand-in buffer that the uniform set owns.

**Textures.** A view or slice is a `GPUTextureView` on the owner. Only formats
WebGPU calls view-compatible go in `viewFormats`; for other reinterpretations
the driver reports the shared format as unsupported and RD's existing
fallback (a separate texture and copies) is used. D3D12 does the same. A base
format the device lacks gets a named physical substitute and conversion, or is
reported as unsupported. The packed 16-bit colour formats and the 16-bit
normalised ones are stored in a wider format; uploads to them run a small
compute pass that expands the texels. Readback converts them back to the
original format. The low bits of 16-bit normalised values can differ from
Vulkan because they pass through half floats.

- Buffer/texture copies need 256-byte rows. The driver reports this through
  the pitch traits. Block alignment, depth/stencil aspects and sample counts
  are checked as well; tests cover odd widths, small compressed mips, layers
  and 3D slices in both directions.
- Swizzles that only restate the format's default are identity. Others use
  `texture-component-swizzle` (Chrome/Edge 143+) on a sampled-only view, so a
  render target's texture also gets one (an opaque viewport reads alpha 1).
  Without the feature the driver warns once and ignores non-default
  swizzles. The WGSL fallback is
  planned (`needs_shader_swizzle` records it). RD's L8 and LA8 images rely
  on this (R8 as RRR1, RG8 as RRRG).
- WebGPU has only 1x and 4x MSAA. Every other count becomes 4x in textures,
  passes and pipelines alike, so RD's resolve attachments stay valid.
  Single-sample 2D copy destinations in a renderable format also get
  `RENDER_ATTACHMENT`, because RD may resolve into any of them.
- `texture_get_usages_supported_by_format()` reports emulated storage formats
  as well as native ones. Render attachment support depends on device features.
- `texture_create_from_extension()` accepts only textures from the same
  device, through a handle registry that tracks owner and view lifetime.
- WebGPU fixes a binding's view dimension in the layout. Where a shader
  declares a 2D texture and gets a view of a one-layer array, as SDFGI's sky
  radiance does, the bind group takes a 2D view of that layer.
- Clears of textures that are not attachments, depth resolves, and blits that
  copies cannot express use a few internal pipelines.

## 5. Waiting

This section depends on prototype 0 (section 10). Nothing below it is built
until that prototype has decided how synchronous waits work.

**Fences.** A detached transfer clears the fence generation. Worker waits
and waits on detached fences return immediately. Each GPU submission gets a
generation number. A fenced submission's `onSubmittedWorkDone()` covers
earlier submissions too. Waits and resource retirement request a callback
when necessary, even if rendering stops. A fence knows the
generation it was last signalled with. A download is complete only when its
`mapAsync()` has resolved, the bytes are copied into CPU memory and the
buffer is unmapped; these are tracked separately from the fence.

**Frame start.** RD ends a frame, submits and begins the next one inside one
`main_loop_callback()` iteration, and beginning a frame waits on the slot it
reuses, resets its pools, reads its timestamps and maps its downloads. That
wait is an ordinary `fence_wait()`, which suspends only when the GPU is still
busy with that slot. An earlier version checked the slot before the iteration
and skipped the display frame when it was busy; that kept the CPU and the GPU
from overlapping, so it was removed.

**Other waits.** RD also waits in the middle of a frame:
`_flush_and_stall_for_all_frames()`, synchronous `buffer_get_data()` and
`texture_get_data()` (including the direct path for
`TEXTURE_USAGE_CPU_READ_BIT` textures, which skips the graph flush), local
devices, timestamps and shutdown. `fence_wait()` must therefore really wait.
Prototype 0 compares three ways to do that and keeps the first that passes:

1. **JSPI.** `fence_wait()` suspends the wasm stack and resumes when the
   promise resolves. Needs a proof that the whole calling stack, including
   dynamically linked GDExtensions and reentrant callbacks, can suspend, and
   a list of the browsers that have it.
   *Prototype 0a result* (`misc/scripts/webgpu/jspi_probe`): three waits
   from a dynamically linked side module returned correct bytes in Chrome
   158 and Firefox 162 (headed; headless Firefox on Windows has no adapter).
   The adapter report found JSPI also in Safari 27 on iPad and Chrome 159
   on Android. Requirements found:
   - Every frame runs through `WebAssembly.promising()` from a loop of our
     own that requests the next frame only after the previous one resolved.
     `emscripten_set_main_loop()` cannot suspend.
   - While a frame is suspended, other JS callbacks (input, timers) still
     enter the module. Every entry point reachable from JS must be safe
     mid-wait: it only queues work and never touches the renderer.
   - No wait while the swapchain texture of the frame is held; the texture
     is taken at submit.
   - At most one wasm stack may be suspended at a time. All stacks share one
     C shadow stack (`__stack_pointer`), so a second suspended stack that
     returns first leaves the stack pointer above the first one's frames and
     later calls overwrite them. `godot_web_main()` therefore only starts the
     loop and does not run the first frame itself (that crashed in
     `texture_create` and, earlier, in `wgpuInstanceWaitAny()`).
   - The suspending import is our own `godot_js_webgpu_queue_wait()`, which
     awaits `queue.onSubmittedWorkDone()`; it keeps no state of its own on
     the C side across the wait.
2. **Device on another thread.** The engine runs in a worker and blocks on an
   atomic; the main thread owns the device and services it. Threads builds
   only.
3. **Canvas copy.** The result is copied into the WebGPU canvas texture,
   drawn into a separate 2D canvas with `drawImage()`, and read with
   `getImageData()`. Synchronous only for readbacks, not for general waits,
   and a browser may alter the bytes for privacy, which is detected and
   reported as an error. The copy must be read in the task that drew it:
   Safari 27 on iPad returned black after the next frame.

If none gives correct synchronous waits in a given build, that build reports
the affected RD functions as failing with an error. It never returns old
bytes.

A lost device or a rejected promise ends every wait with an error.

**Pipelines.** Creation is asynchronous (`create*PipelineAsync()`), so the
browser compiles in parallel. Creations queue in the driver, at most half the
logical cores less one at a time, because background compiles compete with the
pipelines a frame waits for. Of queued pipelines with the same shaders and
constants, one compiles at a time: the browser reuses the compiled shaders of a
finished pipeline, but not of one still in progress. Those a submission uses
start at once and do not count towards the limit, because the next frame often
needs what was requested early. A compute pipeline is requested when a
submission first dispatches it: the renderer creates more than a hundred at
startup, most of them for effects a project never uses, and the browser keeps
only a few megabytes of compiled shaders for the next start. An empty submission
follows each request, because the browser may otherwise hold it back until the
current task ends, and loading can block for seconds. One callback per variant
publishes the handle, or releases it when the pipeline was freed meanwhile.
While a specialized pipeline compiles, `render_pipeline_is_ready()` makes the
renderer draw with the ubershader. Shader modules are created with the first
pipeline that needs them: more than half of the shader variants the renderer
creates never get one. A submission scans its recorded commands and, before it
opens an encoder, suspends once until every pipeline it uses is ready. It never
skips a draw because a pipeline is late.

## 6. Shaders and binding

**Translation** happens in `_set_code_from_spirv()`, in the editor when baked
or at run time otherwise (a web template keeps glslang when the project is not
baked or compiles shaders itself). Input is Vulkan 1.1 / SPIR-V 1.4. Translator
warnings are errors. The container stores, per stage, WGSL and a manifest that
gives each RD binding its WebGPU binding(s), texture type, dimension, access
and the samplers it is used with. Baked output must not depend on the device
that will run it; anything that does is an override constant, or the module
is specialised structurally from its reflection, keeping offsets, strides and
stage interfaces. Translation targets portable WGSL. If a uniform or push
constant block needs relaxed uniform layout rules, the shader reads it as
an array of `vec4<u32>` and reconstructs the private struct at entry.

Repairs in the translator, all general rather than by shader name:

- combined image samplers become a texture and a sampler;
- undefined values become zero; unused vertex inputs are dropped;
- subpass inputs become textures read with `textureLoad()`;
- infinities and NaNs are avoided where WGSL gives no portable meaning, and
  tested where they remain;
- clip-space Y and front faces are handled once, verified by tests for
  winding, screen UV, offscreen orientation and an asymmetric culled
  triangle before the rule is fixed;
- specialization constants become `override`s;
- loops become `for` loops that count an integer by one up to a literal, with
  the shader's own condition as a `break` inside. Tint adds a 64-bit counter to
  every loop it cannot prove finite, which costs compile time;
- arrays of separate textures (Mobile `lightmap_textures`, particles) are
  expanded to individual bindings with dynamic indexing lowered to a switch,
  keeping derivatives uniform.

**Binding allocation.** After reflection, all bindings of a shader, its
helpers and push constants are allocated densely, per group, across stages,
with no fixed offsets. Push constants get a slot in the last group, which is
synthesised (empty otherwise) when the shader has no such set. Every range is
aligned and bounded. The total is checked against the device's limits for
groups, bindings, dynamic buffers and per-stage counts; dynamic offsets fall
back to static ranges with cached groups when dynamic slots run out. Tests: a
shader with no ordinary sets and one using all four.

**Uniform sets** keep their resources. Bind groups are cached in the set,
keyed by the full WebGPU layout and the physical generation of every view,
sampler and buffer range they reference. Offsets are not part of the key.
Transient resources (the push ring, snapshots) use one stable buffer per
frame slot, or groups local to one submission.

**Unfilterable textures.** A depth, R32F, RG32F or RGBA32F texture may be bound
where the shader samples it with a filtering sampler.

- With `float32-filterable`, float formats are native. Depth never is.
- A depth texture bound to a float slot is read through a float copy (R32F,
  or R16F without `float32-filterable`). The copy is made and filled by a blit
  only before a pass in which a draw or dispatch reads it, and again only after
  a depth write, copy or clear. Layers are blitted one by one, so 2D, array and
  cube depth textures work; 1D and 3D ones do not.
- A depth image sampled both with and without comparison gets a float alias
  binding after its group's last binding. Non-comparison samples read the alias,
  which is bound to the float copy; comparison samples keep the depth binding.
  A function that takes such an image as a parameter takes the alias too.
- The translator records when all reads of an alias lie behind a test of bits
  of one specialization constant or push constant word, as the soft shadow
  reads of the scene shaders do. With those bits clear nothing reads the alias,
  so no copy is made and a 1x1 placeholder is bound. Any other shape of
  condition counts as always read.
- A texture only read with `textureLoad()` is declared `unfilterable-float`.
  Depth textures bind to such slots directly, multisampled ones included. A depth-stencil texture is sampled through a second, depth-only view, since WebGPU binds one aspect at a time.
- Otherwise the translator builds the texture/sampler use graph across sets
  and stages, splits shared samplers so each pair has its own, and generates
  explicit layouts. Pairs that may meet an unfilterable texture get an
  emulated path with the exact semantics of each operation (sample, bias,
  explicit LOD, gradients, gather, compare; mip clamps, array layers, cube
  edges, address modes). Native gather is used where legal.
- Combinations that cannot be emulated exactly are listed as open blockers,
  not approximated. Test: one shared sampler on a mipmapped checkerboard and
  an R32F texture together.

**Subgroups.** The compiler may place invocations in any subgroup, and WGSL
only allows subgroup operations in uniform control flow. Every invocation is
treated as its own subgroup of one, which SPIR-V permits.

**Storage images.** An image that is only read is bound as a sampled texture.
One that is never read is declared write-only, since few formats allow both.
The translator uses storage buffers for image atomics and some read-write
formats such as `rg16float` and `rg32float`.

The baked WGSL is device-independent. At module creation the driver checks
the format and access against core support, `texture-formats-tier1`,
`texture-formats-tier2` and `bgra8unorm-storage`. If native access is missing,
it rewrites the binding and its operations to use the same buffer layout.
Each emulated image costs one texture-to-buffer copy before a dispatch and
one copy back afterwards. Draws share the copies across a render pass.
An invocation can read its own writes. For texels smaller than a word,
atomic operations preserve adjacent texels.

Vulkan ignores the declared format of a storage image where it differs from
the texture's; WebGPU rejects it. When a dispatch binds a texture of another
format, the driver compiles a variant of the module and pipeline with that
format and checks native access again. The first such dispatch waits
for it like for any other pipeline.

## 7. Render passes and drawing

- One RD subpass is one WebGPU pass. Attachments that continue are stored and
  loaded. An attachment used as subpass input is bound as a texture.
- A render pass is never split. Its store operations are fixed when it begins,
  so the first half of a split pass would lose attachments that RD discards at
  the end, such as multisampled ones. Beginning a subpass therefore looks ahead
  at its recorded draws for all work that must happen before the pass: the
  float copies of depth textures they read (section 6), the images they use as
  buffers, and the sample count of a pass without attachments.
- Bindings are made only when a draw needs them. Compute passes end before
  copies.
- `command_render_clear_attachments()` becomes a load clear only when it
  covers the whole view and all selected aspects before any draw; otherwise
  it draws a rectangle.
- Empty passes still carry their load clears and resolves.
- WebGPU has no render area. A pass that covers only part of its attachments
  loads them, and a clear becomes a drawn rectangle of that area. Shadow
  atlases depend on this: each pass clears its own tile.
- A subpass without attachments gets an unused R8 target, since WebGPU needs one.
- Colour resolves are native; depth resolves are a shader pass.
- Pipelines are keyed by what WebGPU fixes at creation but RD sets later: the
  index format for strips. Strips always restart at 0xFFFF or 0xFFFFFFFF.
- Indirect draws read RD's buffer directly, one WebGPU call per draw. WebGPU
  has no count buffer: the count is taken from the CPU copy of the buffer, and
  without one the maximum count is drawn and a warning is printed. The engine
  itself does not use count buffers.
- Line width other than 1 is reported as unsupported, as D3D12 does.
- Timestamps are written at pass boundaries; without timestamp queries they
  read zero, as Metal does.
- Pipeline cache: creation is declined, size zero, serialisation empty, as
  Metal does.
- Ray tracing functions are implemented as guarded errors; ray tracing and VRS
  report as unsupported.
- Multiview is emulated. A multiview pass is replayed once per view, drawing
  into single-layer views of the attachments. `gl_ViewIndex` reads the override
  `@id(65535)`; a pipeline for a multiview pass is built once per view with it
  set.

The surface is configured at the canvas size, not the project resolution. The
current canvas texture is acquired each frame and never kept.

## 8. Limits and features

The device is requested in the JS loader, before `main()`, with every limit
raised to the adapter's and every useful feature that it has. `limit_get()`
and `has_feature()` report the real values minus the driver's own
reservations. The renderer actually selected (RD forces Mobile below 48
textures per stage) is recorded in every test. Texture limits also choose
lightmap capacity; the compiled resource counts of the real shaders are
audited, and an area-lit scene is compared, before any limit is claimed.

If the device is lost, the driver reports an error through the engine's
normal path and stops submitting. Recovery is not planned.

## 9. Changes outside the driver

| File | Change |
|---|---|
| `main/main.cpp` | `webgpu` in the driver list; `.web` defaults for the rendering method and driver, as other platforms have |
| `modules/glslang/config.py` | build with `webgpu=yes` |
| `drivers/SCsub`, `editor/shader/shader_baker/`, `editor_node.cpp` | a baker platform beside Vulkan, D3D12 and Metal |
| `renderer_rd/effects/fsr2.cpp` | the luminance pyramid uses the path without quad operations where the device has none, as FSR2 provides for |
| `rendering_device.cpp` | the buffer of the shared-texture fallback holds every layer and slice, not only the first |
| `renderer_rd/renderer_canvas_render_rd.h` | initialize `shadow_occluder_buffer_size`, read before it is first written |
| `platform/web/` | build option, context creation, device request, the "Shader Baker" export option of the PC platforms |

Asynchronous pipelines add `render_pipeline_is_ready()` (default true) to the
RDD, `RenderingDevice` and `PipelineHashMapRD` (section 5). `LightStorage`
reports that reflection probes exist, as it does for shadow types, so their
pipelines compile at load. Whatever prototype 0 chooses may add to `platform/web/`.

`buffer_flush()` takes the size written since the map, by default the whole
buffer. Vulkan ignores it.

No `#ifdef WEBGPU_ENABLED` goes into shared rendering code. No project setting
is added that upstream has no equivalent of.

## 10. Order of work and acceptance

0. Prototypes, before the renderer: synchronous waits (section 5) and
   binding allocation on the real shaders, including the expanded texture
   arrays.
1. 2D: clear, canvas, text, lights and shadows, glow.
2. 3D with the Mobile renderer.
3. Particles, compute, user `RenderingDevice` code, readback.
4. Threads and GDExtension; the shader baker; compressed textures.
5. Forward+.

After each step, all official demos run in a browser and are compared with
frames from the Windows build using the same renderer. A demo passes when the
picture matches within a stated tolerance and the browser reports no GPU
error. Frames alone miss stale data, so numeric readback and callback tests
run as well, and a timing baseline is kept. The driver replaces the released
one when every demo passes and speed is at least equal.

## 11. Review

The first version of this design was reviewed (`REVIEW.md`). All findings
were accepted; sections 3–10 above are the result. The main changes:

- `fence_wait()` must really wait; a frame gate alone cannot cover RD's
  mid-frame waits. Prototype 0 decides how (section 5).
- Submissions detach everything they use; frees wait for completion.
- Bindings are allocated densely after reflection, not at fixed numbers.
- Unfilterable sampling is emulated exactly or listed as a blocker, not
  approximated with four taps.
- Read-write storage images are not emulated by snapshots.
- Synchronous pipelines compiled one by one, 0.65 to 1.2 s each on the test
  tablet, and left the ubershader unused; hence the readiness hook.

## 12. Open concerns

From issue #142 and the binding audit of prototype 0. Each is settled by a
measurement before the step that depends on it.

- **Unbaked translation cost.** Settled: the web export bakes by default when
  the editor runs the renderer that the web export uses. On the test tablet,
  baking shows the 3D platformer's complete picture 4 to 7 s earlier on a
  cold start (18 s before) and starts a small scene in 2 s, not 7 s. It adds
  10 to 20 MB to the pack, 0.2 to 0.3 MB of that after Brotli. A project that
  is not baked draws the same picture with the same shaders.
- **Translator in the engine.** SPIRV-Cross needs exceptions. Building it into
  the template brings the exception ABI and size into the whole engine. The
  alternative is B's: a separate Wasm module, loaded only when a project is
  not baked, run in a worker and waited for with the mechanism chosen in
  section 5. Measure size, start-up and frame time of both before step 1.
- **Speed acceptance.** "Speed at least equal" (section 10) is measured as in
  B's `misc/scripts/webgpu_mini/performance-gates.md`: same PCK, adapter,
  browser and size as the release; navigation to first canvas acquisition
  and first completed GPU work; frame interval p50/p95 in a fixed scene.
- **Binding audit** (8650 Windows caches of the demos, 66 ShaderRDs; Chrome
  158 on a Turing GPU reports 48 sampled textures, 16 samplers and 16
  storage buffers per stage). Mobile's scene shader declares 18 samplers and
  up to 32 sampled textures, every binding visible to both stages. Bindings
  are therefore given only the stages whose WGSL uses them, and unused ones
  are dropped from the layout; the counts after that are checked in step 2.
  With unused bindings dropped, Forward+ fits as well: its scene shader needs
  39/10/9/3/7 and SDFGI's integration 33/2/0/5/2 (order as below).
  `misc/scripts/webgpu/adapter_report` recorded, per stage (sampled
  textures / samplers / storage buffers / storage textures / uniform
  buffers, bind groups): Chrome 158 on Turing and Edge 159 on Intel Gen 11:
  48/16/16/8/12, 4. Firefox 162 on Turing: 64 for each, 8. All three have
  JSPI, WebGPU in workers and OffscreenCanvas, a device with every limit,
  and exact bytes from the canvas copy, also after the next frame.
  Chrome 159 on Android 10 (Adreno 6xx) has the same, with 48/16/16/8/12, 4,
  but only 16 inter-stage variables (28 on desktop), no `float32-filterable`,
  `shader-f16`, `subgroups` or BC, and `rgba8unorm` as the canvas format.
  WebGPU requires every inter-stage location to be below that limit, and
  Godot's locations are sparse: the scene shaders put built-ins at 0-14 and
  user varyings from 15 (sky and particles 10, canvas 9), so at 16 a scene
  shader fits one user vec4. The translator therefore renumbers the
  locations of each vertex/fragment pair densely, in their original order.
  `LIMIT_MAX_SHADER_VARYINGS` still reports the adapter limit, so Godot's
  own check stays conservative; pipeline creation fails with an error if a
  pair still exceeds it after renumbering. Whether to report more is decided
  in step 2 from the variants of the official demos.
  Safari 27 on iPad (Apple GPU) has 44/22/44/44/44, 11 and 31 inter-stage
  variables, every feature above, JSPI, workers and OffscreenCanvas; its
  canvas copy is exact only before the next frame.
