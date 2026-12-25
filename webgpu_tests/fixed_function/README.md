# Fixed function check

Exercises fixed-function raster pipeline state through `RenderingDevice`
(all non-dual-source blend factors, all blend ops including `MINIMUM`/`MAXIMUM`
with non-`ONE` factors, static and dynamic `CONSTANT_COLOR`/`CONSTANT_ALPHA`
blend factors, per-target blend state with an integer target, all depth compare
ops with and without depth write, depth clear values and cross-draw-list depth
load, stencil compare ops with compare masks, all stencil ops across
pass/fail/depth-fail with clamp/wrap boundaries and partial write masks,
two-sided stencil with equal and with distinct front/back masks and references,
culled-face stencil with distinct front/back state, constant and slope depth
bias, 4x MSAA via framebuffer resolve attachment and
`texture_resolve_multisample`, pipeline sample masks, alpha to coverage,
`gl_SampleID` with per-sample shading, and integer logic ops), comparing async
readback bytes against expected values computed in GDScript from the Vulkan
specification.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser to
verify pipeline state mapping. Each check runs in its own frame and prints
`ok: <name>`, `skipped: <name>: ...`, or `FAILED: <name>: ...` for every wrong
case, followed by `Fixed function check: passed` or
`Fixed function check: FAILED (<names>)`.

Notes on coverage:
- Dual-source blend factors (`SRC1_*`) are left out.
- `stencil_two_sided_masks` prints `skipped:` on the web because WebGPU shares
  a single reference and mask pair across front and back faces;
  `stencil_culled_front` covers distinct front/back state when one face is
  culled.
- `logic_ops` prints `skipped:` on the web because WebGPU has no logic ops.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
