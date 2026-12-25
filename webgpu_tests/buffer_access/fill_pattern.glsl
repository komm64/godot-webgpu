#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) buffer OutBuf {
	uint data[];
} out_buf;

layout(push_constant, std430) uniform Params {
	uint base;
	uint stride;
	uint pad0;
	uint pad1;
} params;

void main() {
	uint i = gl_GlobalInvocationID.x;
	out_buf.data[i] = params.base + i * params.stride;
}
