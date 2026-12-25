#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;
layout(set = 0, binding = 0) uniform sampler2DShadow depth_only;
layout(set = 0, binding = 1) uniform sampler2DShadow depth_stencil;
layout(r32f, set = 0, binding = 2) uniform writeonly image2D dst;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	vec3 coord = vec3((vec2(pos) + 0.5) / vec2(imageSize(dst)), 0.5);
	float a = textureLod(depth_only, coord, 0.0);
	float b = textureLod(depth_stencil, coord, 0.0);
	imageStore(dst, pos, vec4(abs(a - b)));
}
