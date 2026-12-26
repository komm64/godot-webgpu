#[compute]
#version 450

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D u_src;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D u_dst;

void main() {
	ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
	vec4 c = texelFetch(u_src, coord, 0);
	imageStore(u_dst, coord, c);
}
