#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(constant_id = 0) const uint C = 0u;

layout(r32ui, set = 0, binding = 0) uniform writeonly uimage2D dst;

void main() {
	imageStore(dst, ivec2(gl_GlobalInvocationID.xy), uvec4(C, 0u, 0u, 0u));
}
