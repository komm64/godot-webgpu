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
