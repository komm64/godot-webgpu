# Texture array upload check

Run this project in a window with a native RenderingDevice renderer, or export it
with the WebGPU template and run it in the browser. Look for
`Texture array upload check: passed` in the console. The test checks the
unaligned row pitch, layer order, single-layer and multilevel fallbacks, and
optional storage and block-compressed formats by comparing readback bytes.
An unsupported optional format is reported as skipped, not as a pass for that
format. R8 storage tests the promoted format only on devices without
`texture-formats-tier1`.

This checks data and GPU validation, not transfer performance. For a timing
comparison, use the same large array on the current fork, upstream on native,
and the new build. On WebGPU the single-mip array should issue one
`GPUQueue.writeTexture` and allocate no GPU upload staging buffer.
