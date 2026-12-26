#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(rgba8, set = 0, binding = 0) uniform writeonly image2D dst;

layout(push_constant, std430) uniform Params {
	vec4 color;
} params;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	imageStore(dst, pos, params.color);
}
