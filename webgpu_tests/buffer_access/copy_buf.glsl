#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer SrcBuf {
	uint data[];
} src_buf;

layout(set = 0, binding = 1, std430) writeonly buffer DstBuf {
	uint data[];
} dst_buf;

void main() {
	uint i = gl_GlobalInvocationID.x;
	dst_buf.data[i] = src_buf.data[i];
}
