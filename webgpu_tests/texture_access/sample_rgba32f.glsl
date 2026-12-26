#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2D src;
layout(rgba32f, set = 0, binding = 1) uniform writeonly image2D dst;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	imageStore(dst, pos, texelFetch(src, pos, 0));
}
