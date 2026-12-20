# WebGPU rendering device driver: design

Status: design for review. No driver code exists yet on this branch.

The goal is that every official demo looks and behaves in a browser as it
does with the native Windows build of the same Godot version and renderer.
It is a sibling of `drivers/vulkan`, `drivers/d3d12`
and `drivers/metal`: it implements `RenderingDeviceDriver` (RDD) in full, and
what WebGPU cannot do is emulated here, not avoided in the renderer.
Base: `4.7.2-stable`.

## 1. Constraints that shape the design

| Constraint | Consequence |
|---|---|
| The browser's main thread cannot block, and promises only resolve after returning to the event loop. | No RDD call may wait for the GPU. Waiting happens between frames (section 5). |
| A `GPUDevice` and its objects belong to one JS thread. Emscripten cannot share them between pthreads. | Only the device thread touches WebGPU. Other threads record data (section 3). |
| At most 4 bind groups, no push constants in the bound header. | Push constants are a uniform buffer with a dynamic offset (section 6). |
| Layouts state sample type, view dimension and storage format. RD's do not. | Bind groups are made per WebGPU layout, on first use (section 6). |
| Invalid work is reported asynchronously and loses the whole submission. | Validate in the driver in dev builds; tests fail on any uncaptured error. |

## 2. Files and build

- `rendering_context_driver_webgpu.*`: adapter, device, the canvas surface.
- `rendering_device_driver_webgpu.*`: the RDD.
- `rendering_shader_container_webgpu.*`: container, reflection extras, WGSL.
- `spirv_to_wgsl.*`: the only file that sees the translator.
- `thirdparty/spirv-cross-wgsl`: SPIRV-Cross with a WGSL backend, in its own
  namespace, since macOS editors also link the stock copy for Metal. Built
  with exceptions on in a cloned environment, as `drivers/metal/SCsub` does.

`webgpu=yes` enables it. On web it builds the whole driver with
`--use-port=emdawnwebgpu` (compile and link). In editor builds it compiles
only the container and translator, so the shader baker works without a device.
`opengl3=yes` may be built in too; a canvas only ever gets one context type.

The C++ code uses `webgpu.h` from the port, not the older header in the
Emscripten sysroot. Features newer than the port's header are requested from
JavaScript when the device is made, and used through one small JS library.

## 3. Objects, threads and command buffers

Every RDD ID points to a C++ struct holding the RD description plus, once
made, the WebGPU handle. Creating one off the device thread fills in the
description and queues the handle's creation; the device thread drains the
queue before each submission and whenever it creates something itself.
Freeing is queued in the same way and calls `destroy()`, not only `release`,
because JS garbage collection is too late for GPU memory.

Command buffers, primary and secondary, are CPU-side command lists. They are
replayed into a `GPUCommandEncoder` in `command_queue_execute_and_present()`.
One path therefore serves the main thread, RD's transfer workers and
secondary command buffers. Replay also:

- drops redundant state changes;
- knows all push constants and staging ranges before encoding starts;
- opens a compute or render pass only when a command needs it.

A submission from another thread is moved to a queue in submission order,
together with a copy of the staging bytes it refers to, because RD may reuse
that memory as soon as its `fence_wait()` returns. Semaphores order entries in
this queue. The device thread never waits for another thread's submission.

The device thread is the browser main thread. `RENDER_SEPARATE_THREAD` and
`PROXY_TO_PTHREAD` are not supported at first; asking for them is an error
with a message, not a silent fallback.

Barriers are no-ops: `API_TRAIT_HONORS_PIPELINE_BARRIERS` is false. WebGPU
synchronises between passes and between dispatches.

## 4. Buffers and textures

**CPU-visible buffers** are plain memory plus a GPU buffer of the same size.
`buffer_map()` returns the memory, and it stays valid until unmapped.

- *Staging (upload).* At submission, the ranges named by copy commands are
  sent with `writeBuffer()` to the GPU twin, then copied by encoded commands.
  Writing straight to the destination would reorder uploads within one
  command buffer.
- *Persistent (`BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT`).* One slice per frame in
  flight. Slices used by a submission are sent before it, whether or not
  `buffer_flush()` was called. Bytes equal to what that slice already holds
  are not sent.
- *Readback.* Section 5.

`writeBuffer()` needs offsets and sizes in multiples of 4. Sizes are rounded
up at allocation. Copy regions that are not aligned go through a compute copy.

**Textures.** A view or slice is a `GPUTextureView` on the owner. Formats used
by shared views go in `viewFormats`.

- Buffer/texture copies need 256-byte rows. The driver reports this through
  the pitch traits, so RD already lays data out correctly.
- Swizzles that only restate the format's default are identity. Others use
  `texture-component-swizzle`; without it, the swizzle is a WGSL override
  constant (section 6).
- `texture_get_usages_supported_by_format()` reports what the device can do.
  RD's existing fallbacks choose another format or path from that.
- Clears of textures that are not attachments, resolves of depth, and blits
  that copies cannot express use a few internal pipelines.

## 5. Waiting

`fence_wait()` returns at once. This is safe because WebGPU keeps resources
alive, `writeBuffer()` takes a snapshot, and uploads never reuse GPU memory
in a way the queue does not order.

The wait moves to the start of the frame: `main_loop_callback()` in
`platform/web` asks the driver whether a frame may start and returns to the
event loop if not. It may not start while:

1. as many submissions are unfinished as there are frames in flight
   (tracked by `onSubmittedWorkDone()`);
2. a readback that RD will map in the coming frame is still pending;
3. a pipeline that the last frame needed and has no substitute is compiling.

**Asynchronous readback** (`buffer_get_data_async`, `texture_get_data_async`):
`mapAsync()` starts at submission. By rule 2 the data is in CPU memory when
RD calls `buffer_map()`.

**Synchronous readback** (`buffer_get_data`, `texture_get_data`): RD flushes
and maps within one call, so the driver must return bytes without the event
loop. It draws the buffer into a canvas as opaque 8-bit pixels (3 bytes each)
and reads it with `getImageData()`, which does block. If a browser alters
canvas reads for privacy, a known test pattern detects it and the call fails
with an error instead of returning wrong data. JSPI was rejected: it made the
main module hang with dynamic linking, and not every browser has it.

**Pipelines.** `render_pipeline_create()` starts `createRenderPipelineAsync()`
and returns an ID. A new virtual, `render_pipeline_is_ready()` (default true),
lets `PipelineHashMapRD` keep drawing with the ubershader until the
specialised pipeline is ready. If a pipeline is bound before it is ready, the
driver creates it synchronously. Draws are never skipped. The number of
concurrent compilations is capped by the core count.

## 6. Shaders and binding

**Translation** happens in `_set_code_from_spirv()`, in the editor when baked
or at run time otherwise (a web template keeps glslang when the project is not
baked or compiles shaders itself). Input is Vulkan 1.1 / SPIR-V 1.4. Translator
warnings are errors. The container stores, per stage, WGSL and a manifest that
gives each RD binding its WebGPU binding(s), texture type, dimension, access
and the set of samplers it is used with. Baked output must not depend on the
device that will run it; anything that does is an override constant.

Repairs in the translator, all general rather than by shader name:

- combined image samplers become a texture and a sampler (binding + 256);
- undefined values become zero; unused vertex inputs are dropped;
- subpass inputs become textures read with `textureLoad()`;
- infinities and NaNs in constants are built from bits at run time;
- clip-space Y is flipped in the vertex stage, and front faces to match;
- specialization constants become `override`s. Where WGSL does not allow an
  override (array sizes), the module is specialised from text.

**Push constants** are at group 3, binding 120, in a per-submission ring
buffer with a dynamic offset. Every group 3 layout has this entry, so sets
stay compatible between shaders. `LIMIT_MAX_BOUND_UNIFORM_SETS` is 4.

**Uniform sets** keep their resources. The bind group is made when the set is
first bound with a given WebGPU layout and cached in the set. Two shaders with
equal RD set formats may need different layouts, and so may one shader with
different formats. Dynamic buffers use dynamic offsets.

**Unfilterable textures.** A depth, R32F, RG32F or RGBA32F texture may be bound
where the shader samples `texture_2d<f32>` with a linear sampler. WebGPU
rejects that without `float32-filterable`, and always for depth.

- A texture only read with `textureLoad()` is declared `unfilterable-float`,
  which accepts every float and depth format.
- Otherwise the default layout is `float` with a filtering sampler.
- If the bound texture does not fit, the pipeline's *unfilterable* variant is
  used: the layout changes, the sampler is replaced by its nearest twin, and
  an override switches the sampling helper to four nearest taps and a mix.

The WGSL is the same in both cases, so no translation is needed at run time.
The variant is chosen at draw time, from the sets actually bound. It is
compiled synchronously the first time, which is correct but may cause a hitch.

**Storage images.** WebGPU core allows read-write access only for 32-bit
single-channel formats. Others use the texture-format-tier features. Without
them, a read-write image is split: reads come from a copy made before the
dispatch, writes go to the image. This differs only if one dispatch reads
what it wrote itself, which is reported in dev builds.

## 7. Render passes and drawing

- One RD subpass is one WebGPU pass. Attachments that continue are stored and
  loaded. An attachment used as subpass input is bound as a texture.
- `command_render_clear_attachments()` draws a rectangle at the clear depth,
  or becomes a load operation if nothing was drawn yet.
- Colour resolves are native; depth resolves are a shader pass.
- Pipelines are keyed by what WebGPU fixes at creation but RD sets later: the
  index format for strips. All RD topologies that WebGPU has map directly.
- Indirect draws with a count read the count on the GPU, by a compute pass that
  zeroes the remaining draws, unless multi-draw-indirect is available.
- Timestamps are written at pass boundaries, using an empty pass if needed.
- Ray tracing, VRS and multiview report as unsupported, as RD allows.

The surface is configured at the canvas size, not the project resolution.
Presentation is implicit when the frame callback returns.

## 8. Limits and features

The device is requested in the JS loader, before `main()`, with every limit
raised to the adapter's and every useful feature that it has. `limit_get()` and
`has_feature()` report the real values. With 16 sampled textures per stage,
the Mobile renderer leaves area lights out (by RD limit, not by driver name).

If the device is lost, the driver reports an error through the engine's
normal path and stops submitting. Recovery is not planned.

## 9. Changes outside the driver

| File | Change |
|---|---|
| `rendering_device_driver.h`, `rendering_device.*` | `render_pipeline_is_ready()`, default true |
| `pipeline_hash_map_rd.h` | keep the ubershader until that is true; collect finished pipelines when there are no worker threads |
| `main/main.cpp` | `webgpu` in the driver list; `.web` defaults for the rendering method and driver, as other platforms have |
| `modules/glslang/config.py` | build with `webgpu=yes` |
| `editor/shader/shader_baker/`, `editor_node.cpp` | a baker platform beside Vulkan, D3D12 and Metal |
| `platform/web/` | build option, context creation, device request, frame gate |

No `#ifdef WEBGPU_ENABLED` goes into shared rendering code. No project setting
is added that upstream has no equivalent of.

## 10. Order of work and acceptance

1. 2D: clear, canvas, text, lights and shadows, glow.
2. 3D with the Mobile renderer.
3. Particles, compute, user `RenderingDevice` code, readback.
4. Threads and GDExtension; the shader baker; compressed textures.
5. Forward+.

After each step, all official demos run in a browser and are compared with
frames from the Windows build (Mobile, D3D12). A demo passes when the picture
matches and the browser reports no GPU error. The driver replaces the released
one when every demo passes and speed is at least equal.

## 11. Questions for review

1. Is replaying CPU command lists worth its cost, compared with encoding
   directly on the device thread and keeping lists for other threads only?
2. Can any RD path deadlock or read stale data because `fence_wait()` does
   not wait, especially transfer workers and buffer reuse after a frame?
3. Is the unfilterable variant correct for every sampling function, including
   shared samplers, gather, gradients and mipmaps?
4. Does the uniform-set cache hold up when RD frees textures or buffers?
5. Which RDD function has no plan here?
