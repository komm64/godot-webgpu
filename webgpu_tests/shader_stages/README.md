# Shader stage check

Exercises `RenderingDevice` raster shaders whose vertex and fragment stages use
the same bindings differently: mixed plain and comparison sampling of a depth
texture across stages, a shared storage buffer written only in the fragment
stage or read in both stages without `readonly`, an unused storage image, and
buffers that are also bound to an unused binding.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser.
Each check runs in its own frame and prints `ok: <name>` or
`FAILED: <name>: <got> expected <expected>`, followed by
`Shader stage check: passed` or `Shader stage check: FAILED (<names>)`.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
