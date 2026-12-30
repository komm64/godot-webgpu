# WebGPU rendering device driver

The web port runs Forward+ and Mobile through the WebGPU implementation of
`RenderingDeviceDriver`. RenderingDevice (RD) records work in engine terms.
The driver translates shaders to WGSL and replays commands on the browser's
GPU device. Compatibility uses WebGL 2.

## 1. Constraints

- A device and its JavaScript objects belong to one thread. Workers record
  commands in CPU memory. The browser main thread makes the WebGPU calls.
- RD can wait for a fence in the middle of a frame. Blocking the browser
  would prevent the callback that completes the wait. JavaScript Promise
  Integration (JSPI) lets the engine suspend and return to the event loop.
  Without it the loop waits between frames instead (section 5).
- WebGPU fixes texture sample types, view dimensions and storage formats in
  the pipeline layout. One RD uniform set can need several bind groups.
- A render pass fixes its attachment store operations when it starts. Replay
  looks ahead for copies that must run before the first draw.

## 2. Files and build

Paths here are relative to `drivers/webgpu/`.

- `SCsub` selects the driver and shader baker sources and sets compiler flags.
- `rendering_context_driver_webgpu.*` imports the device, gets its queue and
  manages canvas surfaces.
- `rendering_device_driver_webgpu.*` implements resources, transfers, command
  recording and replay, submission, fences, presentation and capability queries.
- `webgpu_command_list.*` stores commands and their variable-size data.
- `rendering_device_driver_webgpu_pipeline.cpp` builds pipeline variants,
  schedules compilation and implements push constants and internal passes.
- `rendering_device_driver_webgpu_shader.cpp` creates modules, layouts, uniform
  sets, bind groups and buffers for storage images.
- `rendering_shader_container_webgpu.*` assigns bindings and stores WGSL and
  its binding manifest.
- `spirv_to_wgsl.*` connects the container to the translator and collects
  resource use per stage.
- `wgsl_storage_images.*` rewrites storage texture operations for the device.

On web, `webgpu=yes` enables RD, glslang and the driver. Compilation and
linking both use `--use-port=emdawnwebgpu`, with Emscripten 6.0.1 or
later; CI builds with 6.0.12. A template can also include `opengl3=yes`. The link uses
`-sJSPI=1`, and the frame loop uses JSPI for both renderers where the browser
has it.

Editors built without the driver still build the container and translator
for the shader baker. The web export enables baking by default for Forward+
and Mobile. The editor must run the target renderer to include its shaders.
The template can translate unbaked shaders at run time.

The translator in `thirdparty/spirv-cross-wgsl/` has its own namespace so
it can link alongside the Metal translator. Only its sources and
`spirv_to_wgsl.cpp`, which catches its exceptions, get exception support
from the driver's build script. On web, `-fwasm-exceptions` also applies to
the link of the whole build.

**Startup.** The exporter sets `renderingDriver` to `webgpu` for Forward+
and Mobile. Unless the caller supplies `preinitializedWebGPUDevice`,
`startGame()` requests the device alongside the engine and pack downloads.
`Engine.requestWebGPUDevice()` asks for the default adapter, then requests
all its advertised features and numeric limits. The loader passes the device
and adapter information to the module before calling main.

Requests on the same engine share a promise. A failed request rejects startup
and clears the cached promise and device. Calling `startGame()` again retries
the request. Device loss also clears that cache. The loader logs loss and
uncaptured errors to the browser console. The driver listens to `device.lost`,
because the browser reports queue completions as successful after a loss too.
It then releases every wait and prevents further submissions.
A running engine cannot replace the device.

## 3. Objects, threads and command buffers

Driver IDs refer to C++ objects. A worker can fill in a resource description
and queue creation of the GPU handle. The main thread drains queued operations
before doing its own device work. Creation, transfer submission and freeing
therefore stay in order. The driver tracks the last submission that uses a
resource and retires handles after completion. It explicitly destroys buffers
and textures to release GPU memory without waiting for garbage collection.

Primary and secondary command buffers are CPU command lists. Commands refer to
ranges in an arena for data such as copy regions and push constants.
`command_queue_execute_and_present()` replays the lists into WebGPU encoders.
Logical queues share one device queue. Explicit pipeline barriers do nothing.
WebGPU orders the passes and RD must avoid conflicting uses within a pass.
Timestamps are commands in the lists too. Replay writes each one with an empty
compute pass, and the results of a command buffer are resolved at its end and
read back like a download (section 5).

Workers can submit buffer-to-buffer and buffer-to-texture copies. They move
the lists and snapshot staging bytes into a queued operation. RD can reset
the pool and reuse staging memory. The detached fence has generation zero.
Waits on detached fences return immediately on the main thread. Workers
cannot present.

A worker that waits for a fence while more than 64 MiB of staging bytes are
queued pauses until the main thread has replayed enough of them. It asks for
that with a call proxied to the main thread, which also runs while that thread
is blocked on a lock or a task, and in a hidden tab, where no frames run. So
the worker can pause while it holds a lock that the main thread wants. A
`DeviceScope` marks the main thread's own device work, including its GPU
waits. A request that arrives inside one is refused and the worker asks again.
The pause ends after a second in any case, and then no upload pauses until the
queue is drained. A main thread that is busy with something else for longer
delays loading once but cannot stop it, and the queue has no limit until then.

The display server rejects `RENDER_SEPARATE_THREAD` for WebGPU. The web build
disables `PROXY_TO_PTHREAD` with a warning. Threads and GDExtensions
(`dlink_enabled=yes`) can be used together. Emscripten's JSPI import scan
can mark `_dlopen_js` and `fd_sync` as suspending. A pthread cannot suspend
there, and each thread loads the extensions. `library_godot_webgpu.js`
overrides both imports to load compiled libraries synchronously and return
success from file sync. The runtime calls the engine through a function
pointer to avoid a JavaScript stub on the suspending stack.

## 4. Buffers and textures

**CPU-visible buffers** have a CPU shadow and a GPU buffer. `buffer_map()`
returns the shadow.

- For staging uploads, replay sends the source ranges to the GPU with queue
  writes. It can merge ranges up to 4 KiB apart when the source is safe to
  upload ahead of the commands.
- Unaligned buffer copies and clears use temporary buffers and compute.
  One invocation updates each destination word, preserving adjacent bytes.
  A download must start on a four-byte boundary.
- Persistent buffers rotate through aligned slices. Commands record the
  selected slices. `buffer_flush()` gives the number of bytes written from
  the start of a slice, so an upload can skip the unused tail.
- Download buffers allow copy destination and map read usage, or copies and
  storage without JSPI. The driver tracks written ranges by submission. Section 5
  describes when the shadow becomes readable.
- If the same storage buffer would occupy two writable bindings in a group,
  the uniform set owns a stand-in for the later binding. This accommodates
  repeated placeholders. Writes to the stand-in do not alias the original.

**Textures.** Views and slices share their owner's texture. Only compatible
formats go in `viewFormats`. For incompatible reinterpretations RD keeps a
separate texture and copies data for reading. The JavaScript view wrapper
removes storage usage from an sRGB view of a storage-capable linear texture.

The driver reports 256-byte transfer alignment and row pitch steps.
Texture-to-texture copies of combined depth and stencil always copy both
aspects, even for a depth request. A stencil-only request is rejected.
Buffer transfers select one aspect.
Copies between different colour formats with texels of the same size go through
a buffer. Compressed, packed 16-bit, 16-bit normalised and multisampled textures
cannot take that path. The driver skips such copies, and resolves between
different sizes, because one invalid command loses the whole encoder.

Packed 16-bit colour formats and 16-bit normalised formats use wider physical
formats. Upload and readback share one compute conversion,
`_convert_texture_copy()`, with the direction selected by the caller.
Conversion requires a single-sampled 2D or 3D texture. Converted downloads
require a four-byte aligned row pitch and buffer offset.

**Swizzles.** A swizzle that restates the format's defaults is an identity.
With `texture-component-swizzle`, the driver applies other swizzles to a
sampled-only view, including the depth aspect of a depth-stencil texture.
Without the feature, supported swizzles use a sampled copy (section 6).
There is one shortcut for upload-only textures: if the only change is to
force alpha to 1, the driver assumes RGB data was expanded with opaque alpha.
This assumption does not apply when alpha is taken from another channel or
forced to zero. For BC1 the driver checks the blocks and enables the copy
when an upload contains transparent texels.

**Multisampling.** Textures and pipelines use one sample or four. Every
multisample request becomes 4x. Multisampling requires a single-layer 2D texture
with one mip level, so it cannot be combined with emulated multiview. 1D textures
require uncompressed colour formats that need no conversion on upload or
readback. They cannot be render attachments.
Renderable single-sample 2D copy destinations
can also serve as resolve targets.

## 5. Waiting and pipelines

**Frame loop.** Emscripten wraps main for JSPI. `godot_web_main()` starts
the loop and leaves the first frame to JavaScript. The loop wraps the frame
callback with `WebAssembly.promising()` and requests the next animation
frame only after the promise resolves. Cleanup can wait for the GPU too,
so it runs through the same loop.

Only one engine stack may be suspended at a time. Suspended Wasm calls
share the C shadow stack. A second call that suspends can leave the stack
pointer in the first call's frames. JavaScript can still deliver input,
timers and other callbacks during a wait. Keep entry points safe then.
Queue rendering work for the loop and avoid entering another wait.

**Fences.** Each submission gets a generation number. A fence records the
generation it covers. A queue completion callback covers all work submitted
up to its registration. Retirement can request a callback even if drawing
stops. When a generation is outstanding, `fence_wait()` suspends through
`godot_js_webgpu_suspend()`. The completion callback resumes it through
`godot_js_webgpu_resume()`.

RD waits when reusing a frame slot and can also wait for synchronous
readback or shutdown. After GPU completion, the driver collects downloads
through the awaited generation. One JSPI call maps the ranges together,
copies them to CPU memory and unmaps the buffers. It waits for every job
to settle even if one fails, so no late copy can overwrite reused memory.

**Without JSPI** (Safari 26) nothing suspends. `fence_wait()` returns at once
and holds the loop: the next frame starts when the GPU has finished, even
between two animation frames. Pipelines that a submission needs are created
synchronously. Each submission copies its downloads into temporary buffers and
maps those, which holds the loop too. If RD maps a download buffer before that,
a shader draws it into a canvas and the driver reads that back synchronously.
Browsers can add small errors to canvas reads against fingerprinting, so a
colour channel carries only four bits. A test before the first use detects
browsers that return something else. There `buffer_map()` fails and only
asynchronous read-back works.

**Pipelines.** The browser compiles pipelines asynchronously. The driver
limits background jobs to half the logical cores less one, with a minimum
of one. Background jobs with matching shaders and constants run in sequence so the
browser can reuse compiled shaders. Jobs needed for submission start at
once outside the background limit. An empty queue submission flushes
requests to the browser.

Shader modules are created on demand. The browser gets the module and the
pipeline of a compute shader when a submission first dispatches it. Some
browsers compile one shader at a time, so shaders that nothing uses would
delay the first frame. Pipeline layouts also wait for the first pipeline that
needs them, and shaders with the same bind group layouts share one: Firefox
takes 0.1 to 0.3 s for each on Direct3D 12.

While a specialised render pipeline compiles, `render_pipeline_is_ready()`
lets the renderer use an ubershader. `render_pipeline_get_status()` also
reports a failed creation, which `PipelineHashMapRD` answers with an empty RID
until its pipelines are cleared.
Before opening the encoder, the driver scans the commands and waits for the
pipelines the submission actually uses. A late callback releases the handle
if the pipeline was freed during compilation.

## 6. Shaders and binding

**Translation.** `_set_code_from_spirv()` runs in the editor for baked shaders
and at run time otherwise. The container stores WGSL per stage and a manifest
that maps RD bindings to WebGPU bindings, including their types, dimensions,
access and stage visibility. Translation flips vertex Y to account for the
clip-space convention. Translator warnings go to verbose output.

Raise `FORMAT_VERSION` by hand whenever translation or the manifest changes.
Baked and cached shaders depend on this version. The container includes it
in the format magic so the driver rejects a different layout.

**Texture mipmap bias.** WebGPU samplers have no LOD bias. The shader compiler
puts `MATERIAL_TEXTURE_BIAS` after the arguments of `texture()` in spatial
shaders. The scene templates define it as the bias from the scene uniforms in
the fragment stage when `RENDER_DRIVER_WEBGPU` is defined, and as nothing
otherwise. The generated code is the same for all drivers because its hash is
the key of baked shaders. Passes with the default samplers have a bias of 0.
`misc/scripts/webgpu/test_texture_bias.py` checks this without a GPU.

The patch numbers below correspond to `thirdparty/spirv-cross-wgsl/patches/`.

| Patch | Effect on WGSL or reflection |
|---|---|
| 0001 | Back 16-bit normalised storage formats with `rgba16float`. |
| 0002 | Give the sampler of a combined binding its own assigned slot. |
| 0003 | Expand arrays, switch on dynamic indices and load subpass inputs. |
| 0004 | Omit unused resources and unused elements of expanded arrays. |
| 0005 | Return a zero value on unreachable paths in value-returning functions. |
| 0006 | Treat subpass inputs as sampled textures. |
| 0007 | Give mixed-use depth textures a float alias for regular sampling. |
| 0008 | Use the pixel centre for point coordinates. |
| 0009 | Read the view index from override 65535. |
| 0010 | Take half-float derivatives in single precision and convert back. |
| 0011 | Emulate one invocation per subgroup and report helper status as false. |
| 0012 | Sample eligible read-only images and supply a missing float format. |
| 0013 | Carry 16-bit integers in 32 bits and handle wrapping and bitcasts. |
| 0014 | Use `workgroupUniformLoad` for shared loads that guard barriers. |
| 0015 | Use storage buffers for image atomics. |
| 0016 | Pass float depth aliases to functions that need them. |
| 0017 | Declare unread storage images write-only. |
| 0018 | Use buffers for selected read-write formats such as `rg16float`. |
| 0019 | Record constant bits that guard all reads of a depth alias. |
| 0020 | Give loops a literal upper bound so Tint can prove termination. |
| 0021 | Rebuild packed uniforms from vectors and pack half-float bitcasts. |
| 0022 | Fix integer extension, gradients before switches, formats and read tracking. |
| 0023 | Keep values of rebuilt uniforms uniform, so that they can guard barriers. |
| 0024 | Declare local arrays as private variables, which Firefox reads correctly on Intel. |
| 0025 | Emulate 32-bit extended arithmetic (carry, borrow and extended multiplication). |
| 0026 | Pack stage I/O variables that share a location or use `Component` into `vec4` members. |
| 0027 | Return 0 for an empty signed bit field, which Metal can return as -1. |
| 0028 | Tell fetched textures from sampled ones, also through function calls. |
| 0029 | Copy a rebuilt uniform once per function, and only where it is used. |
| 0030 | Reconstruct simple scalar-layout uniform roots and vectors crossing raw vec4 boundaries. |
| 0031 | Pass the workgroup ID and count as parameters, so that they can guard barriers. |

**Binding allocation.** The driver uses at most four groups. The container
assigns dense binding numbers within each set across stages. Push constants
occupy group 3 at the first binding after set 3's ordinary bindings, or
binding 0 when set 3 is absent. Depth aliases follow these reservations.
Empty groups fill gaps. Push data uses an aligned uniform ring and gets
priority for a dynamic uniform slot. When dynamic slots run out, the driver
binds static ranges instead.

Unused resources cost slots and can force a layout type that does not match
the supplied placeholder. A buffer bound a second time to an unused binding
would clash with its use in the same pass. Layouts therefore omit unused
bindings and expose each remaining binding only to stages that use it. The
driver checks per-stage counts against the device. Uniform sets cache bind
groups by layout, slice and resource handles. Dynamic offsets are supplied at
bind time.

Inter-stage locations have a separate limit. Each location must be below
`maxInterStageShaderVariables`. Sparse locations can exceed it even when
few varyings are live. The translator emits the SPIR-V locations directly.
Dense renumbering would have to keep the vertex outputs and fragment inputs
in agreement. `LIMIT_MAX_SHADER_VARYINGS` reports the device limit.

**Sampled copies.** A depth texture in a filterable float slot and a texture
that needs a software swizzle use the same scheme. A blit fills a sampled
copy before a pass that reads it. Further passes reuse it until the source
changes. Blitting one mip level and layer or slice at a time supports 2D,
array and cube textures, and 3D ones for swizzles. Depth copies use R32F with
`float32-filterable` and R16F otherwise. Swizzled copies use RGBA8 for 8-bit
and compressed colours, RGBA32F for 32-bit floats and RGBA16F for the rest, so
an L8 texture takes five times its memory once a shader reads it.

Devices lacking `float32-filterable` keep their original R32F, RG32F and
RGBA32F colour textures for raw loads, storage, attachment use and transfers.
Only a filterable float slot uses a lazy RGBA16F colour copy, with the view's
swizzle applied in the blit. That copy is separate from a full-float software
swizzle copy, and is updated when the source changes. Filtered reads have
half-float range and precision on these devices; a shader that both loads and
samples the same binding also reads the half-float copy.

- Comparison samples use the depth binding. Regular samples of the same
  texture use a float alias. If a test of specialisation or push constant
  bits rules out every alias read, the driver binds a placeholder and skips
  the copy. It tracks up to 32 conditional aliases per shader. Further
  aliases and unrecognised conditions count as always read.
  A stage that only reads the texture without comparison, while another stage
  uses it as a depth texture, is pointed at the alias after translation.
- Float textures used only for loads can use unfilterable float slots.
  Depth textures can bind directly there. For sampling a depth-stencil
  texture the driver makes a depth-only view.
- A 2D slot supplied with a 2D array view takes a view of its first layer.

**Storage images.** The baked shader is independent of the device. The driver
checks native format and access support against core rules,
`texture-formats-tier1`, `texture-formats-tier2` and
`WGPUFeatureName_BGRA8UnormStorage`.
Where native access is missing, it rewrites WGSL declarations and operations
to use the same buffer layout as the translator's buffer-backed images.

The driver copies texels into the buffer before a dispatch and back afterwards.
Draws share the copies across a render pass. An invocation can read its own
writes. Atomic operations preserve adjacent texels smaller than a word.

When a dispatch binds a different storage format, the driver can build a
compute shader and pipeline variant for the bound formats. It checks access
again and waits for the variant like any other pipeline.

## 7. Render passes and drawing

Each RD subpass becomes a WebGPU pass. Attachments that continue are stored
and loaded. Subpass inputs are textures. Replay avoids splitting a render
pass because attachments marked for discard could be lost at the split.
Before opening the pass it scans draws for sampled copies, buffer-backed
images and the sample count to use without attachments.

- Bind groups are set when a draw needs them. Compute passes end for copies.
- A full initial attachment clear can become a load clear. Partial clears
  use rectangle draws. A partial render area loads the attachment so that
  clearing one shadow atlas tile preserves its neighbours.
- Empty passes still carry load clears and resolves. A subpass without
  attachments gets an unused R8 target. Colour resolves use WebGPU.
  Depth resolves use a shader.
- `discard_primitives` suppresses the user fragment stage, depth writes and
  stencil operations. An empty fragment stage satisfies colour attachment
  requirements. Unused colour targets have their writes masked off.
- Binding a pipeline with static blend constants replaces any earlier
  dynamic value in the pass, as in Vulkan. A dynamic pipeline uses the
  current value.
- Browsers allow as few as eight vertex buffers, and Godot's meshes use one per
  attribute. Below 15, `MeshStorage` gives the attributes that lie in one buffer
  a common binding, and all missing ones a buffer with default values. A mesh
  then needs at most seven. A custom vertex format above the limit is not drawn.
- Indexed strips need pipeline variants for the two index widths. Indirect
  draws read the argument buffer directly, one WebGPU call per draw.
- Multiview replays the pass once per view with single-layer attachments.
  `MAX_EMULATED_VIEWS` is four. The per-view pipeline sets `@id(65535)`
  for shaders that read the view index.

The surface follows the canvas size. The canvas is opaque unless the project
allows per-pixel transparency. Replay acquires the current canvas
texture after pipeline waits. It also configures the canvas only then, because
that clears it. The browser handles presentation.

With HDR output the canvas is configured as `rgba16float` with the colour space
`srgb` and extended tone mapping. It takes sRGB encoded values like the SDR
canvas, and values above 1 are brighter than SDR white. When HDR is switched,
RD flushes its commands before the driver replaces the render pass and the
framebuffer of the swap chain.

## 8. Limits and features

`limit_get()` reports the smaller of `maxBindGroups` and four. Per-set
resource limits use the smaller of the binding limit and the corresponding
per-stage limit. The push constant size limit is the maximum uniform buffer
binding size. Below 48 sampled textures per stage the RD compositor selects
Mobile even when the project requests Forward+. Safari offers 44, so it always
draws with Mobile. This rule is the same as in stock Godot.

`has_feature()` exposes half precision when the device supports it and
allows fragment shaders with only side effects. Multiview has a separate
capability query. Subgroup size is one and the native operation mask is zero.

`swap_chain_get_color_space()` returns `COLOR_SPACE_REC709_NONLINEAR_SRGB`,
with HDR output too. The luminance settings do not scale the image. Their ratio
is the maximum linear value that games and tone mapping see.
`swap_chain_get_hdr_output_supported()` only checks the surface formats. The
display server also asks the browser for an HDR screen and tests with a canvas
outside the page whether extended tone mapping works.

## 9. Changes outside the driver

The table groups related files by their role relative to `4.8-stable`.

| Files or directory | Change |
|---|---|
| `SConstruct`, `drivers/SCsub`, `modules/glslang/config.py` | Build selection |
| `main/main.cpp` | Driver registration and web renderer choices |
| `editor/editor_node.cpp`, `editor/shader/shader_baker/` | WebGPU baker |
| `platform/web/export/`, `EditorExportPlatformWeb.xml` | Export and baking |
| `platform/web/detect.py`, `platform/web/SCsub` | Port, JSPI and JS library |
| `display_server_web.*` | Context, screen, resize, HDR output and teardown |
| `library_godot_display.js` | HDR screen query and listener |
| `misc/dist/html/full-size.html`, `features.js` | Renderer feature check |
| `engine.js`, `config.js` | Device request and startup errors |
| `library_godot_webgpu.js`, `godot_js.h`, `eslint.config.cjs` | JS bridge |
| `web_main.cpp`, `web_runtime.cpp`, `os_web.cpp` | Frame pacing and JSPI |
| `library_godot_audio.js` | Skip redundant gain and playback rate writes |
| `javascript_bridge_singleton.cpp`, `library_godot_javascript_singleton.js` | Pass `PackedByteArray` to JS as a `Uint8Array` |
| `core/object/worker_thread_pool.cpp` | Group cleanup without threads |
| `rendering_device.*` | Size shared copies for all mips, layers and slices |
| `rendering_device_driver.h`, `rendering_device.*` | Flush size and readiness |
| `rendering_device_driver_vulkan.*` | Accept and ignore the flush size |
| `shader_compiler.*`, `scene_shader_forward_*.cpp`, `scene_forward_*.glsl` | Mark `texture()` calls that need the mipmap bias |
| `render_scene_data_rd.*`, `scene_data_inc.glsl` | Pass the mipmap bias in former padding |
| `shader_rd.*`, `shader_baker_export_plugin.cpp` | Define the target driver, not the editor's, in baked shaders |
| `pipeline_hash_map_rd.h` | Check readiness on nonblocking cache hits |
| `renderer_canvas_render_rd.*` | Flush used bytes and initialise shadow size |
| `render_forward_clustered.cpp`, `render_forward_mobile.cpp` | Sized flushes |
| `light_storage.*` | Signal probe use to both renderers for pipeline setup |
| `effects/fsr2.cpp` | Avoid quad operations when unavailable |
| `mesh_storage.*` | Share vertex buffers on devices with few of them |
| `rendering_device_driver_d3d12.cpp` | Report the vertex buffer limit |
| `web_callback.h`, `webrtc_peer_connection_js.cpp`, `webxr_interface_js.cpp` | Defer events that arrive during a GPU wait |
| `thirdparty/README.md`, `COPYRIGHT.txt` | Translator provenance and licence |
| `misc/scripts/webgpu/` | Adapter report, binding audit, storage variant test, JSPI probe and texture bias test |
| `.github/workflows/`, `.github/scripts/webgpu_release.py` | Builds and releases |

## 10. Known limitations

- **Runtime.** Main-thread rendering is required. JSPI is used where it exists
  (Chrome and Edge 137, Firefox 153, Safari 27). Section 5 describes the
  waits without it.
  There is no live device recovery. On web, `add_frame_delay()` does nothing.
  Animation callbacks pace frames and the loop skips callbacks for the FPS cap.
- **HDR output.** The browser does not tell how bright the screen is. The display
  server assumes 203 nits for SDR white and a maximum of 1000 nits unless the
  project sets other values. HDR output is reported as unsupported in browsers
  without extended tone mapping or without `getConfiguration()` on the canvas
  context.
- **Resources.** `texture_create_from_extension()` imports a `GPUTexture` of the
  page. The page creates it on the engine's device and stores it in the `Map`
  `globalThis.GodotWebGPUExternalTextures`; the map key is the `image` argument.
  Format, layers and mipmaps must match. The page keeps ownership: freeing the
  RID does not destroy the texture. The call works on the main thread only. Direct
  CPU-readable textures are unsupported. Use buffer readback. Incompatible
  shared formats support reads through RD's copy fallback. Writes through
  that copy do not update the owner. `buffer_set_texel_format()` stores the
  format but shader translation rejects texel and image buffer uniforms.
- **Formats.** D32S8 needs device support. Only without it, D24S8 is offered as
  `depth24plus-stencil8`, for sampling and depth-stencil attachments. Its depth
  encoding is up to the browser, so uploads, copies, resolves, readback and
  imports with copy usages are refused. Buffer uploads to 32-bit float depth
  are skipped. Normalised 16-bit render targets and storage images are stored
  as half floats, so results are rounded to 11 bits. Conversion and
  depth-stencil copy restrictions are in section 4. Compressed 3D textures need
  the `sliced-3d` device features, and ETC2 has none. Integer targets never
  blend, 32-bit float ones only with `float32-blendable`.
- **Sampling.** Samplers require normalised coordinates. Border clamp and
  mirror clamp fall back to edge clamp, so screen-space contact shadows can
  differ near the edges of the screen. Samplers have no LOD bias; the next
  item lists what applies the texture mipmap bias. Shaders can only
  fetch texels from integer textures, not sample them. Filtering 32-bit
  float colour textures without `float32-filterable` uses a half-float
  sampled copy (single-sampled 2D, array, cube or 3D views only).
  Depth textures in float copy slots cannot be 1D or 3D. Without
  `texture-component-swizzle`, swizzles of integer, depth, multisampled and
  1D textures are ignored with a warning. An opaque alpha swizzle does not
  affect other alpha values uploaded to an uncompressed RGBA texture.
- **Texture mipmap bias.** The viewport's bias, including the parts for 3D
  scaling, TAA, FSR 2 and FXAA, only reaches `texture()` calls in the fragment
  stage of spatial shaders, on material and global textures with a mipmap
  filter. A bias argument in the shader adds to it. Where Vulkan also applies
  the bias, these calls still ignore it: `textureProj()`, `textureLod()`,
  `textureGrad()` and their variants, `texture()` in the vertex stage, screen,
  depth and normal-roughness textures, decals and light projectors.
  `textureQueryLod()` does not include it either. A sampler that a project
  creates with an LOD bias ignores it. The driver warns once when it creates
  a sampler with a bias, even if all uses of it are covered.
- **Vertex data.** Strides and offsets must be multiples of 4, and 8-bit and
  16-bit formats with three components do not exist.
- **Shaders.** Sparse varying locations can exceed the limit in section 6.
  A storage image cannot use buffer emulation in only some stages. A storage
  image array cannot mix formats in a compute variant. Storage buffers visible
  to the vertex stage are read-only. Arrays sized by a specialization constant
  are only allowed in workgroup memory. WGSL has no `early_fragment_tests`
  qualifier, so fragment shaders with side effects can still run on
  depth-occluded fragments.
- **Rasterisation.** Only points, lines, triangles and line and triangle
  strips are supported. Points and lines are one pixel wide. Wireframe is
  unavailable. Depth bias applies only to triangles. Depth clamp requires
  `depth-clip-control`. Indexed strips always restart at the maximum index.
  MSAA is limited to 4x and multiview to four views. Colours cannot mix
  constant colour and constant alpha blend factors in one pipeline. Stencil
  uses one reference and one pair of masks for both faces: those of the face
  that is drawn when one face is culled, or else the front ones.
- **Indirect draws.** Without `indirect-first-instance` the driver warns once
  and WebGPU skips draws with a nonzero first instance. Count buffers use
  the CPU shadow clamped to the maximum draw count. GPU updates can be stale.
  Without a readable count the driver warns and issues the maximum.
- **Other features.** No ray tracing, variable rate shading, fragment
  density maps or MetalFX. Pipeline cache creation fails, size is zero and
  serialisation is empty. Command labels and breadcrumbs do nothing. Lazy
  memory usage reports zero.
- **Timestamps.** GPU times need `timestamp-query` and are zero without it.
  Browsers round them to about 100 microseconds. A frame can have 256 of them
  by default (`debug/settings/profiler/max_timestamp_query_elements`), at most
  4095. They split passes, which costs time on tile-based GPUs while profiling.
  Without JSPI a frame with timestamps also delays the next one until the GPU
  has finished it.
