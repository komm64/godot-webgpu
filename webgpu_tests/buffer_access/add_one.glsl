#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) buffer DataBuf {
	uint data[];
} buf;

void main() {
	uint i = gl_GlobalInvocationID.x;
	buf.data[i] += 1u;
}
