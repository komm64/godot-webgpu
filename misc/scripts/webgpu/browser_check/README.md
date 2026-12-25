# WebGPU browser check

Runs a small project on a WebGPU web template in headless Chrome. It checks
texture and compute readback (including filtered float32 sampling, exact loads
and readback, and update invalidation), one picture with 2D, 3D and a shadow, and 60
frames of new meshes and textures. Any WebGPU error, engine error, exception or
lost device fails it. The project has no assets, so no editor and no export are
needed.

```bash
unzip godot.web.template_release.wasm32.nothreads.zip -d template
node check.mjs --template template --out results --method mobile        # or forward_plus
```

By default Mobile requests a device without the optional `float32-filterable`
feature, even on an adapter that supports it. Forward+ retains normal feature
selection. To compare the same renderer without and with the optional feature,
pass `--float32-filterable disabled` or `--float32-filterable native` (native only
enables features reported by the adapter). The check verifies actual feature
omission on the requested device, not a simulated driver flag.

Needs Node 22 and Chrome with JSPI. Windows needs no GPU: Chrome then uses WARP,
Direct3D 12 on the CPU. Linux needs a Vulkan GPU that Chrome accepts. Otherwise
Chrome uses SwiftShader, whose 16 sampled textures per stage are too few for the
3D shaders, and the check fails.

`results/` gets `summary.md`, `console.log`, `chrome.log` and `page.png`. The
screenshot can be black in headless Chrome. The check reads the picture back
through the engine instead.

Pull requests to `4.7` run it on Windows through
`.github/workflows/webgpu_pr_check.yml`. It does not cover real GPUs, Vulkan or
Metal, Firefox, Safari, GDExtensions, exports from the editor, shader baking or
speed.
