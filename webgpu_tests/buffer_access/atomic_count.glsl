#[compute]
#version 450

layout(local_size_x = 4, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) buffer OutBuf {
	uint data[];
} out_buf;

void main() {
	uint id = gl_GlobalInvocationID.x;
	atomicAdd(out_buf.data[0], 1u);
	if (id < 15u) {
		out_buf.data[1u + id] = 0x100u + id;
	}
}
