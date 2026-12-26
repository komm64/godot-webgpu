#[compute]
#version 450

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer SrcBuf {
	uint data[];
} src_buf;

layout(set = 0, binding = 1, std430) buffer OutBuf {
	uint data[];
} out_buf;

void main() {
	uint base = gl_GlobalInvocationID.x * 16u;
	uint partial = 0u;
	for (uint i = 0u; i < 16u; i++) {
		partial += src_buf.data[base + i];
	}
	atomicAdd(out_buf.data[0], partial);
}
