# No speed win based on missing work

The stable reference is the exact published v4.7.2-webgpu.17 no-thread template.
Use the same exported PCK, physical adapter, browser build, output size,
and active demo state in both variants. Separate an official Windows
Mobile build, which is the behavior and visual oracle, from the WebGPU
release, which is the deployment and performance comparator.

## Gates

- Record navigation → first canvas acquisition → first completed GPU work
  and a repeatable early acquisition point. A fresh browser profile is
  not necessarily a freshly cleared OS or GPU driver cache.
- Fix camera and the activity state (playing, not waiting at a menu).
  Interleave variants and repeat under the same laptop/power/display
  conditions. Record frame interval p50/p95, completion/fence delay and
  selected render/compute GPU times. Canvas acquisition throughput from
  an uncapped browser is not display FPS, and neither it nor a lone
  queue submission is proof of completion.
- Verify unchanged PCK and intended scene work, no new uncaptured
  validation or JS errors, interaction snapshots and comparable light,
  particle, sound and physics behavior. Do not count faster missed work.
- FPS-matched ordinary display runs can mask differences below a refresh
  cap. Report ordinary and controlled uncapped runs independently.
- Treat a clear, reproducible benefit with no unexamined correctness
  regression as a candidate. Binary size alone is not a speed win; no
  claim of beating .17 while startup or steady present-day measurements
  still favor .17.

## Per-frame cost

The driver now keeps GPU buffers and bind groups between frames; see
`platform/web/webgpu_mini.md`. Check the per-frame counts of
`createBindGroup`, `writeBuffer` bytes, passes and submits as well as time:
in a steady scene they should not grow with the number of draws. The section
below is the earlier history.

## First bottlenecks

The original Mini raster path allocated mapped upload slabs on many
render boundaries. The new candidate snapshots mutable WASM inputs into
host pages, uploads before the consuming submission, and reuses up to
eight GPU pages across in-order queue submissions. It does not reuse a
GPU page within the same unsubmitted batch. Three submissions from a
mutated host address used one GPU staging allocation and yielded all
192 expected pixels in a real WebGPU fixture.

An independent candidate keeps consecutive render passes in one encoder,
but still flushes at RD command-buffer end and before immediate copy,
queue write, resource destruction, and other explicit boundaries.
Pass load/store and sample feedback validation stay the same.

For skinned geometry, the candidate snapshots the same six binding
ranges (five stock inputs and push data) into one ordered staging write.
Cache bind groups by actual pipeline, destination GPU buffer, staging
GPU buffer and ABI offsets. Earlier raster reads of the output are
flushed before reusing the buffer for another compute dispatch. No
CPU readback, reduced dispatch count or alternate animation is required.

The stage/view-cache-only trial was not adopted from its first run:
clients made fewer texture-view creations, but still hit the original
mapped-buffer bottleneck under an overlapping workload. Retest any
proposal on a clean batch, then verify the live updated texture cases.
