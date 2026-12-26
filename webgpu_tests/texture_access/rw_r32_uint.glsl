#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(r32ui, set = 0, binding = 0) uniform uimage2D img;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	uvec4 v = imageLoad(img, pos);
	v.r += 7u;
	imageStore(img, pos, v);
}
