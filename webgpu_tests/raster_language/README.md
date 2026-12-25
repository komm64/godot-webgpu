# Raster language check

Exercises vertex and fragment GLSL features and raster pipeline state through
`RenderingDevice` (`gl_VertexIndex`/`gl_InstanceIndex` with indexed and
instanced draws, `smooth`/`flat`/`noperspective` interpolation, packed varyings
across 12 locations, component-packed varyings and fragment outputs,
`gl_FragCoord`, `gl_FrontFacing` with winding and culling, `gl_FragDepth`,
`early_fragment_tests`, `discard` with storage side effects,
multiple render targets of mixed formats with write mask and blending, screen
derivatives, implicit LOD / `textureGrad` / `textureProj`, points/lines/strips,
viewport/scissor/clipping/`gl_ClipDistance`, vertex
stage resource reads, and Y-axis orientation across raster, sampling, and
compute), comparing async readback bytes against fixed expected values from the
Vulkan and GLSL 4.50 specification.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser to
check SPIR-V to WGSL translation and pipeline state. Each check runs in its own
frame and prints `ok: <name>` or `FAILED: <name>: ...`, followed by
`Raster language check: passed` or `Raster language check: FAILED (<names>)`.

Notes on `RenderingDevice` coverage:
- `early_fragment_tests`: skipped on the web because WGSL has no
  `early_fragment_tests` qualifier, so occluded fragments can still run side
  effects and increment the counter.
- `frag_coord`: `RenderingDevice` sets the viewport via `draw_list_begin`'s 2D
  `region` `Rect2` and fixes `minDepth = 0.0`, `maxDepth = 1.0`, so a custom
  viewport depth range is not exposed and is left out.
- `point_list`: primitive restart (`RENDER_PRIMITIVE_TRIANGLE_STRIPS_WITH_RESTART_INDEX`)
  is left out because stock Godot 4.7.2 fails `draw_list_draw` validation
  (`draw_list_bind_index_array` never propagates `supports_restart_indices`).

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
