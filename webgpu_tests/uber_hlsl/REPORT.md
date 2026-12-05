# Why do the WebGPU ubershader pipelines get different HLSL?

**The number of distinct ubershader texts is undetermined.** At engine revision `d0d71e937c`, Forward+ already reads its two packed specialization words from per-draw data in ubershader mode. Moving those words to uniforms again would not address the reported compile count. The renderer also chooses distinct shader versions for different passes, and it requests specialized pipelines while the fallback runs. Counting all Dawn compiles during startup therefore cannot identify ubershader compiles.

## Capture outcome

The specified `uh/tpl/godot.web.template_release.wasm32.nothreads.dlink.zip` was absent. That directory contained only the debug ZIP. The editor and `demos/3d/material_testers/project.godot` were present. The required fresh Edge profile and raw dump destination under `T:/claude-scratch/uh/` were outside this session's writable roots. Capture stopped at preflight before export or browser launch. The other release archives found under `scw/` had no verified connection to this revision.

The previous `tr/dump_uber.txt` is 532 bytes. It records a power-preference warning, an unidentified HTTP 404, the engine banner, WebGPU device selection and the Emscripten configuration. It contains no shader dump. The log does not establish what stalled. The earlier 21 pixel pipelines and 13 texts belong to the run with ubershaders disabled.

## Candidate causes and scope of fixes

These are source-level findings. There are no captured ubershader pairs from which to quote a diff. The sampler example comes from the earlier run. Driver line numbers refer to `drivers/webgpu/rendering_device_driver_webgpu.cpp` at the revision above.

| Difference to check | Source and feasibility of a driver-only change | Uber groups after normalization (PS / VS) |
|---|---|---|
| Sampler register, e.g. `s56` → `s58` | Combined sampler and texture already have deterministic WebGPU bindings `2*b` and `2*b+1` (5473–5480). Each shader gets a pipeline layout assembled from its group layouts (5752–5895), then assigned to `desc.layout` (10441). Dawn chooses the HLSL registers. Renumbering WebGPU bindings alone gives no guarantee. Compare complete layouts for an otherwise identical pair before attempting to share a layout. | Unknown / unknown |
| Fragment built-ins and inter-stage members | Forward+ ubershader fragment code reads `gl_FrontFacing` to implement per-draw culling (`scene_forward_clustered.glsl`, 3117). This is a fragment rasterizer input. Changing vertex outputs cannot remove that use. User varyings instead depend on the two WGSL entry-point interfaces. Forcing a common interface would require compatible types, interpolation and device limits across the affected pairs. | Unknown / unknown |
| Fragment outputs or sample inputs | The driver sets `frag.targets` and `targetCount` from the attachments (10322–10433), and sample count and alpha-to-coverage from multisample state (10205–10210). Check these alongside fragment WGSL for any target or sample-index diff. Padding attachments or forcing sample-frequency shading can change pass compatibility or behavior. | Unknown / unknown |
| Inlined specialization literals | Stage-specific referenced override IDs select pipeline constants (5263–5324, 10043–10083). The fallback patches SPIR-V and creates specialized modules. On the Tint path, `prepare_for_tint` conditionally invokes `freeze_spec_constant_ops` (`spirv_preprocess.cpp`, 4734). Forward+ ubershader `sc_packed_0/1` already read the draw-call block (`scene_forward_clustered_inc.glsl`, 42–73). A different literal needs its own ID and module provenance before considering a uniform. | Unknown / unknown |
| Vertex attributes and pass variants | The vertex descriptor supplies attribute location, format and buffer layout (around 10126). The selected module determines the declared shader inputs. Forward+ selects distinct depth, normal/roughness, material and color shader versions even with the uber flag (`SceneShaderForwardClustered::ShaderData::_get_shader_version`). A common attribute layout cannot unify different shader bodies, and adding required inputs would affect mesh compatibility. | Unknown / unknown |
| All categories together | No attributed PS or VS corpus. Erasing every literal or interface member could collapse shaders with different rendering behavior and give a misleading estimate. | Unknown / unknown |

## Repeating the measurement

With a verified export served under a consistent origin and Edge running with a fresh profile, remote debugging, a 480×180 window, `--enable-dawn-features=dump_shaders` and a blank tab, run:

```text
node dump.mjs CDP_HTTP_URL MATERIAL_TESTERS_URL NEW_EVENTS_JSONL 60
python extract.py NEW_EVENTS_JSONL NEW_HLSL_DIRECTORY
python group.py ATTRIBUTED_PIXEL_DIRECTORY
python group.py ATTRIBUTED_VERTEX_DIRECTORY
```

The recorder enables both CDP log channels before navigation and writes each event immediately. The extractor accepts a Dawn HLSL header followed by source in the same message. Output filenames identify the event line and string index. Inspect raw events for split messages, truncation, duplicate channels and backend errors before using a count. Group only stage texts independently matched to uber modules. Console order alone cannot match asynchronous pipeline requests. The scripts do not establish that attribution.

The grouping script hashes the original bytes and separately erases only the numeric slot in sampler register declarations. As a repeatability check, the earlier `dxc/h` directory yielded 81 files, 39 exact groups and 38 after sampler-slot normalization across the entire directory. This checks the tool on real data. It gives no estimate for ubershaders.
