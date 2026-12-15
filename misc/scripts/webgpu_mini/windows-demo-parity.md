# Windows demo parity: three different comparisons

Use the pinned official [demo sources](https://github.com/godotengine/godot-demo-projects/tree/b761b4cd5718a7118f2c95eb55f181d0a5f004f1):
Dodge the Creeps, Squash the Creeps, Lights and Shadows and 3D Platformer.
Keep three oracles distinct:

1. Godot 4.7.2 official Windows executable (ed1daf0bf). Prefer Vulkan Forward
   Mobile on the same GPU for rendering comparisons. Dodge additionally uses
   Compatibility/OpenGL by default; test that native path separately.
2. Published WebGPU [v4.7.2-webgpu.17](https://github.com/komm64/godot-webgpu/releases/tag/v4.7.2-webgpu.17).
   Use the shipped no-threads template, not an experimental build of the branch.
3. The experimental Mini runtime and its paired translation sidecar.

Mount the exact same stock PCK for all three. A second, separately pinned PCK
can contain an observer to record input, position and contacts, but should
not change gameplay. Test both. Keep synthetic renderer/physics oracles
separate from game and real PC outcomes. Fresh-browser navigation, completed
GPU work, rendered images, input transitions and audio PCM are distinct
observations. A boot passing is not proof of either visual or timing parity.

## Environment lighting and particles

On an RTX 2060 (Windows Forward Mobile), removing all seven local
ReflectionProbes from the temporary Platformer diagnostic left the robot's
face blue. At the same starting camera, the native and release RGB means
in the face region were approximately (70, 89, 135). Removing only the
native local probes left approximately (55, 78, 135). Disabling environment
reflected light as well, without changing the visible sky or ambient
settings, moved the native region to (0.75, 1.08, 1.52), close to B15's
(2.00, 2.37, 2.98). This isolates sky-driven specular as a major missing
contributor, but does not explain every material or floor difference.
Restore the stock radiance producer and roughness levels before tuning
lights or attempting to match the image by changing demo properties.
Local reflection probes still matter and need their own six-face/atlas
verification.

Stock Dodge shows the GPU particle trail on both Windows renderers and
on the latest WebGPU release, not in B15. The stock process passes contain
a dynamically indexed table of seven 3D textures as well as sub-emitter
atomic buffer operations. The separate instance-copy stage uses a
non-finite constant when hiding dead particles. Preserve the real
process-to-copy-to-Canvas flow; no CPU emitter, hard-coded trail, or
project-specific renderer branch is a substitute.

## Build profile and physics

Squash and Platformer request Jolt Physics. Keep GodotPhysics3D available
for projects that choose it, and enable stock Jolt in the experimental Web
template rather than substituting a different simulation. An identical
Web PCK asked for Jolt and created a BoxShape3D. Its margin read/set/read
was 0 to 0 on B15, and 0.04 to 0.125 on .17 and on the Jolt-enabled Mini
build. This tests the running implementation, not just the saved setting.
The margin oracle does not establish whole-game deterministic replay.

Use the standard SCons size profile, not an extra binary rewrite in the
release path. B15 raw WASM was 89,458,587 bytes. The B16 size-optimized
Jolt-enabled runtime is 35,624,561 bytes (template ZIP: 8,665,502 bytes).
The shipped .17 raw WASM is 48,180,405 bytes; it has a different feature
set. The engine ZIP and translation sidecar remain paired. The same B16
tone fixture matched .17 in all 122,880 RGB pixels after size optimization
and enabling Jolt.

A standalone Binaryen trial with unchanged declared features reduced B15
to 59,682,029 bytes and booted all four stock PCKs in SwiftShader. That did
not justify a separate post-link packaging stage. The variant that enabled
all Binaryen target features was discarded rather than expanding supported
browser requirements for an experimental size win.

## Two independent backend checks, not demo passes

An actual WebGPU render pass could read mip 0 and write mip 1 of the same
RGBA8 or RGB10A2 resource when the sampled view was explicitly limited to
mip 0. Each 4x4 target matched the expected format quantization. A full
sampled view of that same resource was correctly rejected. Use backing
identity and exact view ranges instead of forbidding every same-texture
read and write. This matters to sky radiance, projector atlas mipmaps and
other stock Mobile effects.

A separate proof lowered the genuine particle process descriptor array
with the existing Khronos SPIRV-Tools variable-index expansion, dead-code
elimination and descriptor-array scalar replacement passes. The real
SPIR-V was validated before WGSL translation. The stock copy shader's
function-local non-finite constant becomes a runtime bitcast; every other
compiler warning stayed fatal in that proof. On a live compute queue, the
stock process and copy shaders transferred one atomic source emission
into the expected 2D transform and RGBA, and the inactive entry had exact
negative-infinity sentinel words and zero scale. This does not connect
compute output to the Mini Canvas renderer yet. Do not count it as a
restored Dodge trail.
