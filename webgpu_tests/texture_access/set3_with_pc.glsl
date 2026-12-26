#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 3, binding = 0, std430) buffer OutBuf {
	uint data[2];
} out_buf;

layout(push_constant, std430) uniform Params {
	uint value;
	uint pad0;
	uint pad1;
	uint pad2;
} params;

void main() {
	out_buf.data[1] = params.value;
}
