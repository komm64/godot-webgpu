#[compute]
#version 450

layout(local_size_x = 4) in;

layout(set = 0, binding = 0, std430) buffer Values {
	uint data[4];
}
values;

// The same buffer is bound here, but no code uses it.
layout(set = 0, binding = 1, std430) buffer Unused {
	uint data[4];
}
unused;

void main() {
	values.data[gl_LocalInvocationIndex] += 100u + gl_LocalInvocationIndex;
}
