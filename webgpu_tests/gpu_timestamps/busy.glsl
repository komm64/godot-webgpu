#[compute]
#version 450

layout(local_size_x = 64) in;

layout(set = 0, binding = 0, std430) restrict buffer Data {
	uint values[];
}
data;

layout(push_constant, std430) uniform Params {
	uint iterations;
	uint pad[3];
}
params;

void main() {
	uint value = data.values[gl_GlobalInvocationID.x];
	for (uint i = 0; i < params.iterations; i++) {
		value = value * 1664525u + 1013904223u + (value >> 16);
	}
	data.values[gl_GlobalInvocationID.x] = value;
}
