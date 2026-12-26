# WebGPU JSPI + Side-Module Wait Probe

Proves whether C++ can block on a WebGPU readback promise via Emscripten JSPI
when called through a dynamically linked side module (`dlopen`).

## Build
```bash
OUT=./out ./build.sh
```

## Run
```bash
OUT=./out node run_probe.mjs
```
Result: `JSPI_PROBE {"ok":bool,"value":N,"expected":N,"reentered":bool,"ms":float,"jspi":bool}`
