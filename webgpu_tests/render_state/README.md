# Render state check

Exercises `RenderingDevice` render pass, clear ordering, specialization
constant, rasterization, multipass, dynamic blend constant, and shareable
format view behaviour, comparing readback pixels with fixed expected values.

Run the project with a native RenderingDevice renderer (Vulkan reference), or
export it with the WebGPU template and run it in the browser. Each check runs
in its own frame and prints `ok: <name>` or `FAILED: <name>: <got> expected <expected>`,
followed by `Render state check: passed` or `Render state check: FAILED (<names>)`.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
