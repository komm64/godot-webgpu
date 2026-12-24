# WebGPU Adapter Report

Static diagnostic page that records browser capabilities needed by the WebGPU
driver: environment flags, JSPI, adapter info/features/limits (default and
high-performance), full-limit device creation, WebGPU in a Worker,
`OffscreenCanvas` WebGPU context, and WebGPU-to-2D `drawImage` readback before
and after `requestAnimationFrame`.

## Run
```bash
PROBE_PAGE=index.html node ../jspi_probe/run_probe.mjs .
```

WebGPU requires a secure context, so on a phone open `index.html` over `https`
(e.g. a static host) or `localhost`, not plain `http` on a LAN address.
