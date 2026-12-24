# WebGPU browser check

Runs a small project on a WebGPU web template in headless Chrome. It checks
texture and compute readback, one picture with 2D, 3D and a shadow, and 60
frames of new meshes and textures. Any WebGPU error, engine error, exception or
lost device fails it. The project has no assets, so no editor and no export are
needed.

```bash
unzip godot.web.template_release.wasm32.nothreads.zip -d template
node check.mjs --template template --out results --method mobile        # or forward_plus
```

Needs Node 22 and Chrome with JSPI. Windows needs no GPU: Chrome then uses WARP,
Direct3D 12 on the CPU. Linux needs a Vulkan GPU that Chrome accepts. Otherwise
Chrome uses SwiftShader, whose 16 sampled textures per stage are too few for the
3D shaders, and the check fails.

`results/` gets `summary.md`, `console.log`, `chrome.log` and `page.png`. The
screenshot can be black in headless Chrome. The check reads the picture back
through the engine instead.

Pull requests to `webgpu-driver` run it on Windows through
`.github/workflows/webgpu_pr_check.yml`. It does not cover real GPUs, Vulkan or
Metal, Firefox, Safari, GDExtensions, exports from the editor, shader baking or
speed.
