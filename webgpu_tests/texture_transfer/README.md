# Texture transfer check

Checks texture commands that WebGPU handles differently from Vulkan:

- copies between formats with texels of the same size, such as R32_UINT to
  R32_SFLOAT, which must keep the bits (2D, part of a 3D texture, layers);
- multisample resolves;
- clears of 4444 and 565 textures, which WebGPU stores as RGBA8.

Run the project with a native RenderingDevice renderer, or export it with the
WebGPU template and run it in the browser. The console shows one line per check
and then `Texture transfer check: passed`, or `FAILED` with the names of the
checks. On the desktop the project quits by itself, with exit code 1 on a failure.

Three checks run only in the browser, because Vulkan does not allow their
commands: two resolves between different sizes and a copy between different
texel sizes. The driver must skip the command, print an error once and still run
the clear that follows it. The two errors in the console are expected.

`Color(0.3, 0.6, 0.9, 0.4)` is very close to a tie in four bits. The script
expects the rounding of a 32-bit product. Vulkan allows both neighbours, so
another native driver can differ there by one step.
