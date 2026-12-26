#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) writeonly buffer IndirectBuf {
	uint data[];
} indirect_buf;

void main() {
	indirect_buf.data[0] = 3u;
	indirect_buf.data[1] = 1u;
	indirect_buf.data[2] = 0u;
	indirect_buf.data[3] = 0u;
}
