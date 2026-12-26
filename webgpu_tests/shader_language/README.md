# Shader language check

Exercises GLSL compute shader features through `RenderingDevice` (integer and
bit operations, packing, float math, std430 and std140 buffer layouts, push
constants, specialization constants, matrix operations, shared memory and
atomics, barriers after workgroup-wide branches, compute built-ins, control flow, vector swizzles/indexing, and texture
sampling/query functions), comparing buffer readback bytes against fixed
expected values derived from the GLSL specification.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser to
check SPIR-V to WGSL translation. Each check runs in its own frame and prints
`ok: <name>` or `FAILED: <name>: ...`, followed by
`Shader language check: passed` or `Shader language check: FAILED (<names>)`.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.

Arrays in function scope sized by a specialization constant are left out because WGSL cannot express them.
