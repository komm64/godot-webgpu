# WebGPU driver design review

**Verdict — rethink.** The driver boundary and CPU replay are sound, but the proposed waits cannot guarantee RD completion and the shader fallbacks change results. Prove synchronous visibility, binding feasibility and pass legality before building the renderer around them.

## Section 11 answers

1. Keep one replay path initially. Secondary recording, pre-submit uploads and late layout selection all benefit. Measure recording, copying and encoding separately before adding a second encoder.
2. Yes, stale reads are possible even on one thread. An immediate return alone does not deadlock, but waiting for browser callbacks on the device thread or waiting for a worker that needs that thread can. Upload reuse is safe only after complete capture and ordered submission.
3. No. Four taps cover a restricted bilinear case. Shared samplers, gather, derivatives and mip selection need separate treatment.
4. RD invalidates dependent RIDs correctly. Cached groups still need physical resource generations, layout variants and ownership through replay.
5. More than one. In particular, `buffer_set_texel_format`, direct `texture_get_data`, `command_render_set_line_width` and pipeline cache operations need explicit decisions. See the interface audit below.

Source shorthand uses RD, RDD and Graph for `servers/rendering/rendering_device.cpp`, `rendering_device_driver.h` and `rendering_device_graph.cpp` in that directory. Specification references use the W3C [WebGPU](https://www.w3.org/TR/webgpu/) and [WGSL](https://www.w3.org/TR/WGSL/) section or operation names. Confidence concerns the stated failure or gap. Proposed emulations still need tests.

## Blockers

### 1. The frame gate runs too late (high)

RD:7868–7879 ends, executes and immediately begins another frame inside a single iteration (platform/web/web_main.cpp:80–108). RD:8051–8063,8091,8214–8272 waits on the recycled slot, resets pools, consumes timestamps and maps downloads. RD:1004–1016,8301–8318 can also force those waits mid-frame. One async read followed by a synchronous flush can deliver old bytes to the callback before JavaScript gets control. A count of outstanding submissions cannot identify the slot, especially with multiple submits per frame (RD:8175).

Track exact fence generations and completion of each map, CPU copy and unmap separately. WebGPU “Buffer Mapping” excludes mapped or mapping-pending buffers from GPU use. Use private MAP_READ | COPY_DST buffers per outstanding download. Gate normal reuse before the consuming begin-frame, and provide a real completion path for forced stalls, local submit/sync, shutdown and timestamps. A lost device or rejected promise must terminate waits with an error. Never spin on the browser event loop.

### 2. Synchronous visibility is unproven (high on contract, medium on browser portability)

RD:1313–1318,2734–2739 flushes and immediately maps. RD:2691–2692 instead calls the driver directly for CPU-readable textures, bypassing that graph flush. WebGPU “Canvas Rendering” and “Buffer Mapping” give no general queue fence via a 2D canvas read. A GPUCanvasContext cannot also supply a 2D context on that canvas. A successful probe cannot guarantee future reads under privacy filtering. A failed probe leaves a required operation missing.

Prototype a separate 2D canvas with drawImage from the submitted WebGPU canvas before presentation. Verify exact bytes across chunk boundaries, color conversion, randomized data and repeated reads, including the direct texture path and its producer ordering. This still needs a solution for general sync. Prefer proving a supported suspend/resume path through the entire calling stack or an independent device owner servicing a blockable engine worker. Test dynamic linking and reentrancy first. If neither works, keep full RD support blocked.

### 3. Queue ownership must survive logical completion (high)

RD:2243–2244,7278–7306 immediately recycles the transfer pool, marks operations processed and reuses staging. RD:7359–7380 can separately signal the draw queue. Copying staging bytes alone leaves a queued list vulnerable to reset, secondary reuse (Graph:986,1059–1069), or a queued free drained before replay. WebGPU “GPUQueue.submit” rejects destroyed resources even when handles remain referenced. A worker waiting for main-thread replay while the main thread joins its task would hang.

Detach immutable commands, secondary payloads, resource references, upload bytes and semaphore generations before returning. Serialize creates, writes, submissions and retirement together. Do not let a main-thread consumer overtake an enqueued transfer. Destroy only after last dependent submit and pending CPU access. Distinguish CPU capture from GPU completion. Test worker reuse, immediate free and a delayed device drain together.

### 4. Binding allocation needs a feasibility pass (high)

Section 6 reserves (3,120) and adds 256 to sampler bindings. A user binding at either result collides. An RD shader with no set 3 still needs the push group bound. A common entry does not make two different layouts compatible. WebGPU “Limits”, “Bind Group Layout Creation” and “Pipeline Layout Creation” constrain binding numbers, dynamic counts and per-stage totals. Four is a baseline group limit. A fifth dynamic uniform on a device allowing four, including the push slot, invalidates the layout.

Allocate dense bindings across stages after reflection, synthesize empty groups and push-only sets as needed, align and bound each range, and rebind after layout or offset changes. Budget all translated resources including helper bindings. Use static ranges with cached groups when dynamic slots run out. Test a shader with no ordinary sets and one using all four.

The Mobile shader already has an array of separate textures (renderer_rd/shaders/forward_mobile/scene_forward_mobile_inc.glsl:390), as does particles.glsl:165 in the shaders directory. A texture array view cannot represent arbitrary independent views. Define expansion and dynamic index lowering, including derivative-safe sampling, and count the resulting bindings on actual shaders. RD renderer selection (renderer_rd/renderer_compositor_rd.cpp:374–381) forces Mobile below 48 sampled textures per stage. A 16-slot Forward+ test would silently exercise Mobile. Record the actual renderer and prove any virtualized capacity before advertising it.

### 5. A sampler replacement changes other bindings (high)

WebGPU “Texture Format Capabilities” permits unfilterable-float for depth-only views such as depth32float. Comparison sampling requires its own depth and comparison types. Under “Pipeline Layout” shader compatibility, a filtering sampler paired with an unfilterable-float texture fails even if the actual sampler happens to use nearest. An override branch cannot change static resource types. Replacing one shared sampler also changes filtering for a second, ordinary color map.

Build the texture/sampler use graph across sets and stages. Split incompatible pairs, preserve native legal pairs and generate matching explicit layouts. WGSL “Texture Built-in Functions” distinguishes gather (four ordered components), compare, gradients, bias and explicit LOD. A four-tap mix at one level loses trilinear blending, address modes at edges and anisotropy. Use native gather where legal, implement per-operation semantics including mip clamps, array layers and cube edges, and check derivative uniformity. Test one shared sampler on a mipmapped checkerboard and R32F together. Keep unsupported combinations as open blockers.

### 6. Storage snapshots and pass boundaries (high)

A single invocation can store a texel and then load it again without a race. Section 6 returns the old value. WebGPU “Texture Format Capabilities” specifies access per format and feature. Check WGSL language features too. Prefer legal native read_write, prove snapshot equivalence by analysis where possible, otherwise lower to coherent typed storage-buffer accesses with format conversion and synchronization back to textures. A debug warning cannot restore results.

Graph:738,759,779,1356,1736 allows barrier elision. WebGPU “Resource Usages” still treats an entire render pass as one usage scope. Binding an attachment as sampled in the same writable pass, even via an earlier set subsequently replaced, can invalidate the encoder. Defer bindings until needed, track subresources, split conflicting sequential uses with store/load and restore state. Simultaneous feedback needs a legal separate source with equivalent semantics. End compute passes for intervening copies. Validate even empty passes with load clears or resolves. Graph:959 passes rectangles, so folding a first partial clear into a whole-view load clear destroys pixels outside it. Fold only full coverage of the selected aspects.

### 7. Indirect commands can disappear or corrupt later draws (high)

RDD:695–698 and WebGPU “drawIndirect” and “drawIndexedIndirect” expose a mismatch. Without indirect-first-instance a nonzero first instance makes the draw a no-op. Zeroing excess records in the user's buffer corrupts a later draw with a larger count. Dispatching compute inside a render pass is illegal. Generate private packed arguments respecting offset, stride and maximum count after the last producer, splitting passes if necessary. Preserve base instance in shader data and account for instanced vertex fetch when rebasing. Test indexed and ordinary draws twice with changing counts.

### 8. Physical bindings and persistent storage (high)

RD:4786–4794,7606,7967 tracks shader and resource dependencies and defers set deletion. A group cached across replacement of a push ring or snapshot still points at old storage. Key by complete layout and physical view, sampler and buffer generations including static ranges. Keep offsets outside the key, in binding order. Prefer a stable ring per frame slot or submission-local groups for transient resources.

Graph:2047,2166,2180 captures offsets at recording. drivers/vulkan/rendering_device_driver_vulkan.cpp:2114–2140 rotates on advance and packs two bits per dynamic buffer. multi_uma_buffer.h:358–373 tracks repeated use in one frame. A global frame modulo selects the wrong slice after a skipped update. Capture each selected slice, align its stride, and test sparse updates and multiple passes. Byte equality with a CPU shadow is insufficient after a GPU write to a writable slice. Invalidate on writes or omit deduplication until measured.

### 9. Format and transfer fallbacks are incomplete (high)

RD:1657–1667 can reject unsupported usage outright. RD:1795,1960,2504–2522 already has a shared-format fallback. WebGPU “Texture Creation” limits viewFormats to compatible formats. Use the existing fallback for incompatible reinterpretations and specify physical substitutes and conversion for missing base formats. A listed incompatible view fails creation.

RD:2194–2207,2567–2570,2710–2717,2829–2874 uses both pitch traits and driver layouts. WebGPU “Texel Copies” also restricts block alignment, depth/stencil aspects and sample count. Test odd widths, small compressed mips, layers and 3D slices in both directions. “GPUQueue.writeBuffer” requires aligned writes even before a compute copy. Repack unaligned staging into private padded storage, preserve adjacent destination bytes with one writer per word and avoid binding MAP_READ staging as STORAGE. A compute copy cannot directly target that staging buffer.

## Improvements

### 10. Simplify pipeline creation first (high)

renderer_rd/pipeline_hash_map_rd.h:149–152,179–205 waits for CPU tasks or returns cached RIDs. A ready RID does not imply a fulfilled browser promise. A cache hit could suppress the ubershader, then trigger duplicate synchronous compilation. RD:4274–4277 and renderer_rd/renderer_canvas_render_rd.cpp:1922–1924 allow module destruction before a late variant is needed.

Start with synchronous creation and retained immutable variant inputs inside the driver. Drop gate rule 3 and defer shared readiness changes until profiling. If adding async creation, handle hits, mandatory waits, failure, late callbacks and cancellation with one publication per variant. Never block a worker on main-thread promises or omit a draw.

### 11. Make shader and acceptance claims testable (medium)

WGSL “Array Types” allows override-sized outer workgroup arrays under restrictions. Specialize structurally where necessary, retaining reflected offsets, strides and stage interfaces. WGSL “Floating Point Evaluation” does not guarantee portable NaN or infinity behavior from bitcasts. Test translated shaders for nonuniform derivatives, buffer layout, winding, screen UV and offscreen Y orientation before imposing a universal flip. A reversed asymmetric triangle can vanish under culling.

Section 8's area-light fallback is unsubstantiated. The texture limit checks in renderer_rd/storage_rd/light_storage.cpp:58–65 and renderer_rd/renderer_compositor_rd.cpp:374–381 select lightmap capacity and renderer. forward_mobile/render_forward_mobile.cpp:117–127 under renderer_rd still packs area lights. Audit the compiled resource counts and compare an area-lit scene. Do not silently drop lighting. Compare each renderer with its matching native reference, include numeric readback and callback tests, and define image tolerances and a timing baseline. Demo frames alone miss stale data.

## Interface audit

I counted 138 pure declarations in RDD including the multiline barrier and render pipeline declarations. These ranges group all of them. Routine creation, state forwarding and destruction still require implementations.

| RDD lines | Required disposition and remaining gaps |
| --- | --- |
| 151–205 | Initialize from negotiated device. Implement buffer allocation accounting, mapping and offsets as above. Gate device addresses. RD:1504–1530,4587–4604 actually calls buffer_set_texel_format and binds writable texel buffers. Lower typed fetch/store to packed storage with format conversion or creation fails. Compare drivers/d3d12/rendering_device_driver_d3d12.cpp:973. High confidence. |
| 280–308 | Include texture_create_from_extension with validated same-device handle registry, owner/view lifetime, direct reads and byte estimates. Implement sampler filtering queries and vertex format conversion for unsupported strides and formats. |
| 397–460 | Explicit barrier hook, fence and semaphore generations, logical queue families over one queue, resettable pools and primary/secondary replay. |
| 467–502 | Implement acquire, resize, format, render pass, color space, HDR queries and framebuffer lifetime. Reacquire current canvas texture each presentation cycle. Never retain an expired view (WebGPU “Canvas Rendering”). |
| 517–549 | Own shader metadata, module retirement, set creation/free, offset masks and prepare-for-use. Defer actual binding until validated use. |
| 577–603 | Cover all clear/copy/resolve directions, pipeline lifetime and push data. Decline opaque pipeline cache creation, return zero size and empty serialization with safe free, following drivers/metal/rendering_device_driver_metal.cpp:1558–1572. |
| 660–740 | Pass and subpass lifecycle, viewport/scissor, blend, vertex/index state, all draws and direct/indirect compute including compute pipeline creation. Specify lowering for triangle fans, non-unit lines and unsupported raster state. D3D12:5011–5015 in the driver cited above explicitly rejects wide lines. Silent width 1 changes geometry. Emulate when required. |
| 761–811 | Supply guarded unsupported implementations for all acceleration structure, build, instance, shader group, pipeline, bind and trace functions, even when feature reporting prevents use. |
| 826–852 | Include pool reset, resolve, readback, units and optional timestamp-query absence (Metal driver:2335–2354 returns zeros). Map labels to debug groups, breadcrumbs to markers and segments to frame bookkeeping. |
| 935–949 | Provide names, opaque native handles, memory estimates, lazy allocation accounting, limits, features, multiview and shading-rate/density capabilities, API identity/version, cache UUID, capabilities and container format. Report effective limits after reservations. |

## Verified and unverified scope

CPU secondary replay fits Graph:986,1059–1069. Ordered staging copies preserve interleaved uploads. The 256-byte encoder row pitch is sound where required. Vulkan 1.1 and SPIR-V 1.4 occur together in rendering_device_binds.cpp:201. The editor factory boundary matches editor/shader/shader_baker/shader_baker_export_plugin_platform_vulkan.cpp:35. Keep translation and emulation driver-local and any shared scheduling hook capability-neutral.

This was a static review. I did not build a template, run demos, inspect the proposed translator fork or port header, reproduce the JSPI hang, or verify browser feature availability, canvas fidelity, device loss or performance. No driver exists here to exercise those paths.
