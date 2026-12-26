#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer SrcBuf {
	uint val;
	uint pad0;
	uint pad1;
	uint pad2;
} src_buf;

layout(set = 0, binding = 1, std430) buffer AccumBuf {
	uint total;
	uint pad0;
	uint pad1;
	uint pad2;
} accum_buf;

void main() {
	atomicAdd(accum_buf.total, src_buf.val);
}
