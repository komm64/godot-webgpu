# Scalar-layout uniform word crossings

Run the actual vendored translator twice per fixture:

```sh
python webgpu_tests/wgsl_scalar_uniforms/test_scalar_uniforms.py --dump-wgsl /tmp/scalar-wgsl
```

The fixed SPIR-V modules in `fixtures.h` are sourced from
`shaders/*.comp` (GLSL 450, `glslangValidator --target-env vulkan1.1 --target-env
spirv1.4 -V`) and `shaders/unsupported_shared.spvasm` (SPIRV-Tools assembler to
Vulkan 1.1/SPIR-V 1.4). The scalar fixtures require validation with the Vulkan scalar
block layout feature enabled (`spirv-val --scalar-block-layout --target-env
vulkan1.1spv1.4`). The native std140 and packed std430 controls pass ordinary
validation.

The supported cases are read-only, unshared root blocks of 32-bit scalar/vector
members: a vec3 at byte 12 in a 28-byte UBO, and an ivec4 at byte 4 in both a
24-byte UBO and a 24-byte push-constant block. The raw binding covers complete
16-byte words, while the WGSL struct has logical member types. Nested scalar layouts, scalar storage blocks, and a type shared by uniform
and storage bindings still fail explicitly. Ordinary row-major
std140 arrays/matrices and the existing raw std430 push-constant array path
remain covered. `nested_loops` checks that compiling twice on one instance declares each loop
variable once and returns the same WGSL.

Optional real WebGPU validation (Node.js with a Vulkan adapter, including
SwiftShader; install the `webgpu` Node package separately):

```sh
WEBGPU_NODE_MODULE=/path/to/node_modules/webgpu/index.js \
  node webgpu_tests/wgsl_scalar_uniforms/validate_wgsl.mjs /tmp/scalar-wgsl
```

The dispatches compare every output word with the original host data, including
negative i32 and high-bit u32 values and different float bits; padding is a
distinct sentinel. Both compile passes are validated and run. The existing
`wgsl_uniform_copies` regression covers local-copy hooks and uniform control
flow. The native `[WebGPU] Scalar uniform vectors spanning raw words survive
shader baking` test additionally covers GLSL compilation, reflection and the
serialized Godot shader container.
