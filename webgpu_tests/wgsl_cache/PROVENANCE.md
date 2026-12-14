# Reading WebGPU shader startup counters

Detailed WGSL timing, stage counts, and the adapter description are off by
default. The startup profiler opts in on both its priming and measured pages.
Other harnesses can set `globalThis.godotWebGPUProfileWGSL = true` before
engine startup. The `?webgpu_diag` query also enables these diagnostics, but
its extra pipeline validation changes startup cost. Do not benchmark with it.

Capture both cumulative `[PERF] create` lines at the same sample. They describe
different populations. Do **not** add their counts or durations together.

- **create.wgsl** counts stages whose WGSL was consumed at **lazy device build**.
  `res` is read from the packaged shader cache, `user` from the writable
  ShaderRD cache, `runtime` comes from newly built containers (including those
  prepared by workers), and `unspecified` is caller-supplied bytecode without a
  known source. Containers with no usable WGSL that request a lookup count as
  `fallback_requests`, not as packaged hits. A stage is not a pipeline, a whole
  shader, or a guarantee of successful GPU validation.
- **create:** reports lower-level WGSL lookup results, including workers
  preparing unused variants, fallback requests and specializations. `memory`
  is the process map, `precompiled` the embedded table and `disk` the persistent
  WGSL file cache, **not** ShaderRD's bytecode cache. `tint` gives translation
  attempts and summed translation time; `tint_failed` is a subset of attempts.
  A runtime container may have used the table rather than Tint.
  The always-on `baked` field retains its historical meaning: **all** stages
  carrying container WGSL, including runtime and writable-cache sources.
  It is not evidence of an export-time bake. For that, use `create.wgsl: res`.
  The original fields keep their order; `memory` and `tint_failed` follow `at`.
- `lookup_span_ms` runs from the earliest start through the latest finish of
  completed lookups, including gaps. `worker_sum_ms` adds individual lookup
  durations on Godot's worker pool. Overlap can make this larger than elapsed
  time. `other_sum_ms` covers other callers, including single-thread builds.
  These are not total startup time, first present or CPU time. A sample may
  include a cache decision whose lookup has not yet returned.

With a freshly rebuilt WebGPU export and the startup profiler's Playwright setup:

```sh
node webgpu_tests/profile_startup.mjs --output cold.json
node webgpu_tests/profile_startup.mjs --warm --output warm.json
python3 webgpu_tests/wgsl_cache/test_provenance.py
```

`cache_run` labels the measurement setup, not a guessed outcome. Cold starts
with a fresh browser context. Warm first primes the same origin in that context
and requires a driver sample before opening the measured page. Neither implies
a hardware-cache state or guarantees persistent hits. Other harnesses can set
`globalThis.godotWebGPUCacheState` to `cold` or `warm` before boot; otherwise
the driver reports `unknown`. The renderer comes from Godot. The adapter is
only what the selected GPU device exposes; blank or unavailable means unknown.
