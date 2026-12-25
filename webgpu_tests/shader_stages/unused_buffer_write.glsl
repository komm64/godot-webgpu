#[compute]
#version 450

layout(local_size_x = 4) in;

// The buffer of binding 1 is bound here and to binding 2 as well, but no code uses them.
layout(set = 0, binding = 0, std430) buffer UnusedBefore {
	uint data[4];
}
unused_before;

layout(set = 0, binding = 1, std430) buffer Values {
	uint data[4];
}
values;

layout(set = 0, binding = 2, std430) buffer UnusedAfter {
	uint data[4];
}
unused_after;

void main() {
	values.data[gl_LocalInvocationIndex] += 100u + gl_LocalInvocationIndex;
}
