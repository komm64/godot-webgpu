# Texture array upload check

Run this project in a window with a native RenderingDevice renderer, or export it
with the WebGPU template and run it in the browser. Look for
`Texture array upload check: passed` in the console. The test checks the
unaligned row pitch, layer order, a single layer, multiple mip levels, and
optional storage and block-compressed formats by comparing readback bytes.
An unsupported optional format is reported as skipped, not as a pass for that
format. On devices without `texture-formats-tier1` the driver creates the R8
storage texture without storage usage.

BC1 runs in a separate batch. A validation error in a compressed copy can
invalidate an entire command buffer, so a failure in that batch must not
turn successful uncompressed checks into unrelated mismatches. The
uncompressed marker alone is **not** a pass for the complete project.

## Optional timing run

Use the same project on both builds. On native, run:

```sh
godot --path webgpu_tests/texture_array_upload -- --array-benchmark
```

On the WebGPU export, open `index.html?array-benchmark`. This separate mode
creates one 32 MiB RGBA8 array (512 × 512 × 32, single mip) and verifies the
last layer. A successful sample prints two times in microseconds:

- `create_us`: CPU-side elapsed time in `texture_create`, after input generation.
- `last_layer_callback_us`: elapsed time from the same start through the
  asynchronous readback callback, including frame scheduling and readback.

Neither value is GPU-only time or the game's full startup time. Check the
full project separately. Alternate fresh launches of the fork and the PR
on the same machine, renderer and build settings. For the native comparison,
also run upstream. Report the adapter, sample count, median and spread;
do not compare software results to hardware results. A WebGPU trace should
show the layers written to staging buffers with `GPUQueue.writeBuffer`, and
one `copyBufferToTexture` per layer.
