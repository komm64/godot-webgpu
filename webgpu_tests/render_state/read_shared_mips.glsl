#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform usampler2D src;
layout(r32ui, set = 0, binding = 1) uniform writeonly uimage2D dst;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	uint val = 0u;
	if (pos.y < 16) {
		val = texelFetch(src, pos, 0).r;
	} else if (pos.x < 8) {
		val = texelFetch(src, ivec2(pos.x, pos.y - 16), 1).r;
	}
	imageStore(dst, pos, uvec4(val, 0u, 0u, 0u));
}
