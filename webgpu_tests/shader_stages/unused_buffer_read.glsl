#[compute]
#version 450

layout(local_size_x = 4) in;

layout(set = 0, binding = 0, std430) readonly buffer Values {
	uint data[4];
}
values;

// The same buffer is bound here, but no code uses it.
layout(set = 0, binding = 1, std430) buffer Unused {
	uint data[4];
}
unused;

layout(set = 0, binding = 2, std430) buffer Result {
	uint data[4];
}
result;

void main() {
	result.data[gl_LocalInvocationIndex] = values.data[gl_LocalInvocationIndex] * 2u;
}
