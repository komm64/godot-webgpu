# Sample site

The official Godot demo projects, exported for WebGPU with baked shaders. The
same sources build two sites:

| Site | Engine | Why |
| --- | --- | --- |
| <https://godot-webgpu.komm64.com> | with and without threads | Cloudflare can send the COOP and COEP headers that threads need |
| <https://komm64.github.io/godot-webgpu/> | without threads | GitHub Pages cannot set headers |

`samples.json` lists the samples. Each one runs with the renderer of its own
Windows project; projects made for the Compatibility renderer run with Mobile.
Only the web renderer setting is added to the projects. `2d/platformer` is left
out because its music has no license notice.

## Build

The editor and the templates must come from the same commit.

```sh
git clone https://github.com/godotengine/godot-demo-projects demos
git -C demos checkout b761b4cd5718a7118f2c95eb55f181d0a5f004f1

python webgpu_site/samples/build.py export --godot EDITOR --template NOTHREADS.zip --demos demos --out exports

python webgpu_site/samples/build.py assemble --host cloudflare --commit HASH --exports exports --demos demos \
	--template NOTHREADS.zip --threads-template THREADS.zip --out site
python webgpu_site/samples/build.py assemble --host pages --commit HASH --exports exports --demos demos \
	--template NOTHREADS.zip --out site-pages
```

`thumbs/` holds screenshots of the samples running in a browser.

## Publish

- Cloudflare: `npx wrangler deploy --config webgpu_site/samples/cloudflare/wrangler.toml`
- GitHub Pages: put the content of `site-pages` into `godot-webgpu-samples.zip`,
  commit its hash in `pages.sha256`, attach the ZIP to a pre-release and run the
  workflow *WebGPU Samples Pages* with that tag.
