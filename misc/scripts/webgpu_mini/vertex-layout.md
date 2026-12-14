# Mini B7: Build WebGPU vertex layouts from RenderingDevice

## Decision

Use the Godot RenderingDevice (RD) vertex attributes as the source of truth
for the translated Mobile color and shadow pipelines. Shader reflection
selects the active locations; it does not infer storage formats or offsets
from those locations. The B2 fixed receiver/caster keeps its existing narrow
layout when translation is off.

### Alternatives considered

- **Add UV2 to the hard-coded positions, normals and UV list.** This fixes
  one scene, but fails again for vertex colors, custom channels, compressed
  formats, or layouts with different offsets. It also couples the driver to
  the current Mobile shader locations.
- **Repack every stream into a Mini-owned layout.** This makes validation
  simple but adds a copy even when the exact RD stream is already representable
  in WebGPU. It also risks decoding data that belongs to the stock shader.
- **Chosen: translate the actual layout and adapt only unrepresentable
  addresses and strides.** Retain actual format, offset, stride and input
  frequency. Coalesce exact-source aliases with the same stride and frequency,
  rather than assuming that every RD binding needs a GPU vertex buffer.
  Pipeline cache keys use the resulting WebGPU layout; per-draw buffer
  addresses are not part of that key.

## Where the APIs differ

- A missing MeshStorage attribute can be represented by a real default-value
  buffer with zero stride. Preserve that binding; do not fabricate a default.
- Stock Godot can request an overlapping normal fetch: eight bytes at stride
  four when normals have no tangent array. MeshStorage pads the final record
  specifically for this fetch. WebGPU cannot express that stride for an
  eight-byte vertex format. Copy exactly those original bytes per record into
  a legal stride, after checking the source bounds. Keep all lanes. Do not
  substitute a two-lane attribute or infer that unused components are harmless.
- Keep normalized integers, floating point and integer formats distinct.
  If a format has no supported equivalent, or a layout exceeds the target
  limits, diagnose it instead of quietly substituting.
- Validate the selected index range and signed base vertex before reading
  vertex memory. Bounds checks and the exceptional packing path currently
  cost CPU work; this is a correctness change, not a performance claim.

## Compatibility

The translated pipeline uses a versioned layout handoff. Pair the B7 Web
template with the B7 sidecar. A stale sidecar is rejected with an explicit
diagnostic rather than interpreting the new payload as the B6 fixed layout.
The shader compiler Wasm is unchanged. The B5 rectangular depth pass is
unchanged, and the no-sidecar B2 mode remains available.

Still outside this experiment: general instanced drawing, arbitrary
skinned/morphed animation, arbitrary topology, and formats with no supported
WebGPU representation. No changes to Godot's shared engine directories.
