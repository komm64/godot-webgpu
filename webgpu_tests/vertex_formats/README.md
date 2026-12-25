# Vertex format check

Exercises vertex attribute formats, buffer layouts, instancing, index buffers,
sparse and high attribute counts, unused attributes, and compute-to-vertex
buffer use through `RenderingDevice`, comparing async readback bytes against
expected values computed in GDScript from the Vulkan specification.

Checks covered:
- `float_formats`: 32-bit floats (`R32`, `R32G32`, `R32G32B32`, `R32G32B32A32`)
  and 16-bit floats (`R16`, `R16G16`, `R16G16B16A16`) with zero, one, largest
  finite, smallest finite, smallest positive normal, and middle values, plus
  `(0, 0, 1)` fill for missing components. Compared bit-exact.
- `norm_formats`: 8-bit and 16-bit UNORM and SNORM with 1, 2, and 4 components
  plus `B8G8R8A8_UNORM`, including SNORM `-128` / `-32768` clamping to `-1.0`
  and `(0, 0, 1)` fill for missing components. Compared within `1e-6`.
- `int_formats`: 8-bit and 16-bit UINT/SINT with 1, 2, and 4 components and
  32-bit UINT/SINT with 1 to 4 components, including zero/sign extension and
  `(0, 0, 1)` fill for missing components. Compared exact.
- `packed_formats`: `A2B10G10R10_UNORM_PACK32` across zero, one, smallest
  non-zero, largest, and middle values in each 10-bit and 2-bit channel.
  Compared within `1e-6`.
- `three_component_formats`: 3-component 8-bit (`R8G8B8_*`) and 16-bit
  (`R16G16B16_*`, including `SFLOAT`) vertex formats. Skipped on the web.
- `offsets_and_strides`: 4-byte-aligned attribute offsets out of location order,
  gaps between attributes, stride larger than the attribute data, overlapping
  attributes in one buffer, and non-zero byte offsets on vertex buffer arrays.
- `unaligned_layouts`: non-4-byte strides (3 and 6 bytes) and offsets (1, 2,
  and 5 bytes) for 8-bit and 16-bit formats. Skipped on the web.
- `instance_data`: per-vertex and per-instance attributes together across
  several instances, including a non-zero byte offset on the instance buffer.
- `index_formats`: 16-bit and 32-bit index buffers, non-zero index array
  offsets (including an odd 16-bit offset), odd 16-bit index counts, repeated
  indices, and indexed triangles with shared vertices.
- `sparse_locations`: vertex shader inputs with location gaps (`0, 3, 6, 11,
  15`) and a shader reading all 16 locations (`0..15`).
- `unused_attributes`: vertex formats containing extra attributes (including an
  entirely unused binding) that the shader does not declare or read.
- `storage_and_vertex_buffer`: a vertex buffer created with
  `BUFFER_CREATION_AS_STORAGE_BIT`, written by a compute shader and drawn as
  vertex data in the same frame across two write-then-draw phases.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check runs in its own frame and prints `ok: <name>`,
`skipped: <name>: ...`, or `FAILED: <name>: ...` for every wrong case, followed
by `Vertex format check: passed` or `Vertex format check: FAILED (<names>)`.

Notes on coverage:
- `three_component_formats` prints `skipped:` on the web because WebGPU has no
  3-component 8-bit or 16-bit vertex formats.
- `unaligned_layouts` prints `skipped:` on the web because WebGPU requires
  vertex buffer strides and buffer offsets to be multiples of 4 and the WebGPU
  driver passes them through without emulation.
- Subnormal floats, NaN, and infinity are not tested because Vulkan and WebGPU
  allow flushing subnormals to zero and canonicalising NaN payloads.
- 64-bit vertex formats (`R64*`) and `B8G8R8A8_SNORM/UINT/SINT` / `B8G8R8_*`
  are left out because they are neither mandatory vertex buffer formats in
  Vulkan nor supported by WebGPU.
- Unaligned offsets for 32-bit formats are left out because hardware alignment
  behaviour for multi-byte components at arbitrary byte offsets is outside the
  portable Vulkan subset.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
