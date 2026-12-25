# Buffer access check

Exercises `RenderingDevice` ordering of CPU buffer updates (`buffer_update`),
buffer copies and clears (`buffer_copy`, `buffer_clear`), GPU compute and draw
reads/writes, uniform/vertex/index buffer updates between passes, compute-written
vertex and indirect buffers, ranged and same-frame async readbacks
(`buffer_get_data_async`), and chunked 1 MiB uploads, comparing readback bytes
with fixed expected values.

Run the project with Vulkan (`--rendering-driver vulkan`), which is the
reference, or export it with the WebGPU template and run it in the browser. Each
check runs in its own frame (or two frames for the cross-frame check) and prints
`ok: <name>`, `skipped: <name>: <reason>`, or
`FAILED: <name>: <got> expected <expected>`, followed by
`Buffer access check: passed` or `Buffer access check: FAILED (<names>)`.

- On the desktop the project quits by itself with exit code 0 on pass or 1 on failure.
- On the web it keeps running so the console output stays readable.
