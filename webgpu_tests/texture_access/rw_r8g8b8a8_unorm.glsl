#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(rgba8, set = 0, binding = 0) uniform image2D img;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	vec4 v = imageLoad(img, pos);
	v += vec4(16.0 / 255.0, 32.0 / 255.0, 48.0 / 255.0, 64.0 / 255.0);
	imageStore(img, pos, v);
}
