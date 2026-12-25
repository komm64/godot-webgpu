# Texture access check

Exercises `RenderingDevice` texture views, swizzles, sRGB shared views,
alpha-only swizzles on uploaded RGBA, swizzled depth-only versus combined
depth-stencil comparison samples, read-write storage images (2D, array layers,
and mip slices), depth texture
copies, partial and full texture clears, odd-sized texture updates, buffer
range operations, and set 3 bindings with push constants, comparing readback
bytes with fixed expected values.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the reference:
the Direct3D 12 driver of Godot 4.7.2 fails some of these checks. Or
export it with the WebGPU template and run it in the browser. Each check runs
in its own frame and prints `ok: <name>`, `skipped: <name>: <format>`, or
`FAILED: <name>: <got> expected <expected>`, followed by
`Texture access check: passed` or `Texture access check: FAILED (<names>)`.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
