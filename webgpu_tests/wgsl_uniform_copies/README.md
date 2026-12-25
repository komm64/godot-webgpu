# WGSL uniform-copy regression

Run `python3 webgpu_tests/wgsl_uniform_copies/test_uniform_copies.py` with
a C++17 compiler (override `CXX` if necessary). This builds the actual
vendored translator in a temporary directory. No Godot binary or GPU is
needed for this check.

The four fixtures were compiled from the sources in `shaders/` using
shaderc/glslang with Vulkan 1.1 and SPIR-V 1.4, without optimization.
`fixtures.h` deliberately freezes those words; in particular the literal
fixture has a push-constant variable with ID 29, which is also the
GLSL.std.450 opcode for Exp2 in a helper that does not use uniforms.
Do not regenerate it with arbitrary ID allocation. If the fixture changes,
check the collision and validate the resulting module with SPIR-V Tools.

Every fixture is compiled **twice on the same compiler instance**.
Dynamic indexing and the barrier condition must read exactly one local
copy per reader, independent helper functions must not get a raw copy,
and a normal std140 UBO must remain on its native path.
The unmodified translator duplicated declarations on the second compile
and copied the uniform in an unrelated function.

To inspect generated code or validate it independently:

```sh
python3 webgpu_tests/wgsl_uniform_copies/test_uniform_copies.py --dump-wgsl /tmp/wgsl-uniform-check
```

An optional software-GPU validation and compute readback is available
using the separately installed Dawn Node WebGPU package. No package is
needed by the normal regression test:

```sh
npm install --prefix /tmp/wgsl-uniform-node webgpu
WEBGPU_NODE_MODULE=/tmp/wgsl-uniform-node/node_modules/webgpu/index.js \
  node webgpu_tests/wgsl_uniform_copies/validate_wgsl.mjs /tmp/wgsl-uniform-check
```

Select a working Vulkan adapter or set `VK_ICD_FILENAMES` to a software ICD
if needed. This validates all eight translated shaders and dispatches
the second barrier output with a uniform true condition, checking all
four results.
