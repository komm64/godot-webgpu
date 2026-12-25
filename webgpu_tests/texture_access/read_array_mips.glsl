#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2DArray src;
layout(rgba8, set = 0, binding = 1) uniform writeonly image2D dst;

void main() {
	int idx = int(gl_GlobalInvocationID.x);
	int layer = int(gl_GlobalInvocationID.y);
	vec4 v = vec4(0.0);
	if (idx < 15) {
		v = texelFetch(src, ivec3(idx % 5, idx / 5, layer), 0);
	} else if (idx < 17) {
		v = texelFetch(src, ivec3(idx - 15, 0, layer), 1);
	} else if (idx == 17) {
		v = texelFetch(src, ivec3(0, 0, layer), 2);
	}
	imageStore(dst, ivec2(idx, layer), v);
}
