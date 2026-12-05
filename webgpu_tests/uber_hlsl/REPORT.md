# Forward+ ubershader HLSL on WebGPU

The ubershaders-on `material_testers` capture contains **38 pixel shader dumps with 23 distinct HLSL texts** and **46 vertex shader dumps with 17 distinct texts**. Each of the 40 matched stage-specific WGSL sources produced one exact HLSL text. The differences tracked different inputs to Dawn's shader translator. The capture also contains compatible requests that reused a source across different vertex buffer layouts, target lists or sample counts.

The two changes that fit in the WebGPU translation path are removing unused fragment inputs and canonicalizing generated temporary names. Together they reduce the measured text groups from **23 PS / 17 VS to 20 PS / 15 VS**. The larger reduction to **16 PS / 8 VS** also models changes to sampler binding, material data layout and front-face handling.

## Attribution and counts

The ON capture is build `d0d71e937c` (`cap2`). The extractor preserves the exact HLSL between the dump header and the DXC compile-flags marker. The counter uses the shader model from the DXIL metadata to select the stage. Attribution verifies the probed WGSL source hashes, then checks entry point, interface semantics, original function and resource names, and bind groups against the HLSL. Vertex ties are narrowed using material buffer size and accessed slots, the draw-call load for the second specialization word, and generated names exclusive to a candidate where they survive translation. This relies on the capture preserving names.

All 84 uber dumps matched a single WGSL hash. `attribution.json` lists each dump, its stage and HLSL digest, its WGSL hash and all compatible request sequences and labels. Dawn's asynchronous dump messages carry no request ID. For example, the same vertex source `e445bb19` is compatible with version 19 request 26 and version 21 request 43. Fragment hashes distinguish the passes, while the vertex dump could have come from either.

| Forward+ version and pass | PS dumps | PS texts | VS dumps | VS texts |
|---|---:|---:|---:|---:|
| 9, depth uber | 14 | 4 | 14 | 5 |
| 19, color uber only | 18 | 15 | 3 | 2 |
| 21, color uber with separate specular | 6 | 4 | — | — |
| Compatible with both color versions | — | — | 29 | 10 |
| **All uber** | **38** | **23** | **46** | **17** |

The probe recorded 105 uber render requests (76 color, 29 depth), 39 specialized requests and 30 other render requests. No HLSL dump matched a specialized request. The 21 remaining dumps comprise seven other PS and seven other VS matched to non-uber render candidates, five compute dumps, and an internal depth-area clear PS/VS pair outside the SPIRV-Cross matcher. The clear pair (`00653` and `00654`) matches request 88 and WGSL `15e0fbe6` by its vertex-ID-driven position, immediate data and empty fragment entry point (`rendering_device_driver_webgpu.cpp:9014–9041`). These are counts of records and source texts. They do not measure DXC invocations, cache hits or total startup CPU time.

| Capture, all shaders | PS dumps / texts | VS dumps / texts | CS dumps / texts | Total dumps / texts |
|---|---:|---:|---:|---:|
| ON, `cap2` | 46 / 29 | 54 / 23 | 5 / 5 | 105 / 57 |
| OFF, `capture-a6877b73` | 17 / 10 | 24 / 11 | 5 / 5 | 46 / 26 |

The OFF capture is from build `9893e136e`, with symbol renaming enabled and without the request probe. Its totals are a reference from a separate run.

## Differences and their sources

Dump IDs below are filenames from indexed extraction. The counts are exact string groups after each stated edit. Each row starts from the baseline unless it names a combination. Driver line numbers refer to `drivers/webgpu/rendering_device_driver_webgpu.cpp`.

| Difference and representative pair | Source and feasibility | PS / VS left |
|---|---|---:|
| Numeric register slots alone | The driver maps a combined sampler and image to WebGPU bindings `2*b` and `2*b+1` (5473–5480), builds per-shader group layouts (5752–5895) and assigns `desc.layout` (10441). Erasing all numeric register slots while preserving resource identity and space merges zero groups. Stable or compact slots alone have no measured payoff. | 23 / 17 |
| Unused fragment inputs, `00433` → `00438` | The v9 WGSL declares an extra UV varying, which Tint copies into a static that the fragment body never reads. Other v9 texts carry unused color or normal inputs. Prune those inputs and their copy-only glue before WGSL emission, preserving used inputs and built-ins. Extra VS outputs are allowed. All four depth PS groups merge in the model. [WebGPU inter-stage interface validation](https://gpuweb.github.io/gpuweb/#validating-inter-stage-interfaces) | **20 / 17** |
| Sampler identity, `00450` → `00514` | The material texture filter hint selects a different sampler (`scene/resources/material.cpp:702–725`, `servers/rendering/shader_compiler.cpp:291–299`). The sampler moves from WGSL group 1 binding 42 to binding 46, and the declaration and sample-call operands change. A common logical slot would have to carry the correct filtering state for each material. This requires changing which bindings own the sampler and how they are set. The model aliases only the linear-mipmap-repeat and anisotropic-mipmap-repeat pair, and only where one of the two is used. | 21 / 17 |
| Front-facing use, `00516` → `00515` | Both declare `SV_IsFrontFace`. The added normal flip comes from `DO_SIDE_CHECK`, defined for front culling or disabled culling in `scene_shader_forward_clustered.cpp:874–875`; the GLSL flip is at 1263–1267. All uber PS use front-facing for runtime culling (3118). Unifying the flip would require expressing its condition through runtime data. Modeling that branch alone merges zero groups. Combining it with generated-name normalization leaves **21 / 15**. | 23 / 17 |
| Fragment output ABI, `00517` → `00607` | With the same VS source, v19 writes color at target 0 and v21 writes diffuse and specular at targets 0 and 1 (`MODE_SEPARATE_SPECULAR`, GLSL 1059–1066 and 3063–3083). v9 writes no color targets. These are different pass outputs reflected in WGSL and the driver target list (10322–10433). A shared output signature would require changing pass/attachment handling. No uber PS declares `SV_SampleIndex`. | 23 / 17 |
| Vertex attribute sets, `00430` → `00440` | Vertex color and UV declarations and real varying writes change with the material-generated input mask (`scene_forward_clustered.glsl:24–58`, `scene_shader_forward_clustered.cpp:540–549`). The driver sets formats and strides from the mesh at 10126–10149. Common declarations alone leave different bodies and would require attributes on meshes that can omit them. | 23 / 17 |
| Override constants | Matched uber stages have zero WGSL overrides and their compatible requests have empty stage constant maps. The packed words already come from the draw-call data (`scene_forward_clustered_inc.glsl:42–73`), e.g. `draw_call.Load((20u + tint_immediate_data[1u].y))`. The driver override/specialized-module paths (10043–10093) and the Tint SPIR-V freeze pass (`spirv_preprocess.cpp:4734–4739`) therefore offer no change to measured uber groups. | 23 / 17 |
| Generated temporary names, e.g. `00594` → `00656` | Canonicalizing SPIRV-Cross numeric identifiers with a consistent one-to-one mapping merges two VS groups. It can be done in the WebGPU translation path with collision-safe naming, preserving user identifiers and references. | **23 / 15** |
| Material UBO extent and member slots, `00568` → `00569` | The material compiler emits the uniform layout and stores its size and offsets (`scene_shader_forward_clustered.cpp:234–237`); the renderer writes the data using those offsets (599). A different material can move the UV scale and offset read by the same VS computation. Extent alone leaves **23 / 17**. The extent-and-slot model preserves the mapping of repeated accesses. A real unification needs matching data packing or a shared material ABI. With names canonicalized as well, **23 / 8** remain. | 23 / 14 |
| Material operations, `00451` → `00515` and `00604` → `00577` | The generated shader can add an emission texture sample or move vertices along the normal. The material generator emits these expressions (`scene/resources/material.cpp:944, 1429–1432, 1739–1763`). Sharing these bodies requires material features to be represented at runtime. The model retains their operations. | 23 / 17 |
| **Unused fragment inputs + temporary names** | Both edits can be made on the translation path. | **20 / 15** |
| **All measured normalizations together** | The combined count includes the hypothetical sampler, material slot and normal-flip equivalences. It keeps real attribute sets, pass outputs and material operations. | **16 / 8** |

Requests 6 and 21 have identical stage modules and different UV formats/strides (`float32x2` at offset 0 vs `unorm16x2` at offset 4). Requests compatible with PS `8867de44` also span 1x/4x MSAA and target lists with and without trailing null entries. The driver sets sample and target descriptors separately (10204–10210, 10322–10433). This capture gives no within-module HLSL split to attribute to those differences.

### Representative HLSL hunks

Depth PS `00433` → `00438`, two lines from the added input and copy glue

```diff
+  float2 SPIRV_Cross_Input_uv_interp : TEXCOORD3;
+  uv_interp = stage_input.uv_interp;
```

Color PS `00450` → `00514`, sampler declaration from a change that also replaces its sample-call operands

```diff
-SamplerState SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT : register(s56, space1);
+SamplerState SAMPLER_LINEAR_WITH_MIPMAPS_ANISOTROPIC_REPEAT : register(s58, space1);
```

Color PS `00516` → `00515`, normal flip with generated names canonicalized

```diff
+  if (!(gl_FrontFacing)) {
+    normal_highp = -(normal_highp);
+  }
```

Color PS `00517` → `00607`, attachment outputs

```diff
-  float4 SPIRV_Cross_Output_frag_color : SV_Target0;
+  float4 SPIRV_Cross_Output_diffuse_buffer : SV_Target0;
+  float4 SPIRV_Cross_Output_specular_buffer : SV_Target1;
```

Depth VS `00430` → `00440`, added attribute declarations

```diff
+  float4 SPIRV_Cross_Input_color_attrib : TEXCOORD3;
+  float2 SPIRV_Cross_Input_uv_attrib : TEXCOORD4;
```

Color VS `00568` → `00569`, selected material layout lines

```diff
-  uint4 material[11];
+  uint4 material[9];
-  uv_interp = ((uv_interp * asfloat(material[7u].xyz).xy) + asfloat(material[8u].xyz).xy);
+  uv_interp = ((uv_interp * asfloat(material[5u].xyz).xy) + asfloat(material[6u].xyz).xy);
```

Color PS `00451` → `00515`, removed material texture operation

```diff
-Texture2D<float4> m_texture_emission : register(t5, space3);
-  float3 m_emission_tex = m_texture_emission.Sample(SAMPLER_LINEAR_WITH_MIPMAPS_REPEAT, m_base_uv).xyz;
```

Color VS `00604` → `00577`, added material displacement

```diff
+  vertex = (vertex + (normal_highp * asfloat(material[1u].x)));
```

## Reproduce from the saved captures

From `webgpu_tests/uber_hlsl`, use fresh output directories outside the repository.

```text
python extract.py ON/events.jsonl INDEXED_ON --indexed
python attribute.py INDEXED_ON ON/events.jsonl.wgsl.json
python diff_pair.py INDEXED_ON --stage-counts
python diff_pair.py INDEXED_ON --counts --closest 10
python diff_pair.py INDEXED_ON --files hlsl/00433.hlsl hlsl/00438.hlsl
python diff_pair.py INDEXED_ON --module 8867de44 --stage ps
python extract.py OFF/events.jsonl INDEXED_OFF --indexed
python diff_pair.py INDEXED_OFF --stage-counts
```

`--closest` ranks pairs by changed line counts after canonicalizing generated names. Use `--files` to inspect the exact text diff.
