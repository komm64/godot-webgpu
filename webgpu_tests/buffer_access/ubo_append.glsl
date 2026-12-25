#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std140) uniform Ubo {
	uvec4 val;
	uvec4 pad0;
	uvec4 pad1;
	uvec4 pad2;
} ubo;

layout(set = 0, binding = 1, std430) buffer OutBuf {
	uint count;
	uint pad0;
	uint pad1;
	uint pad2;
	uvec4 values[3];
} out_buf;

void main() {
	uint idx = atomicAdd(out_buf.count, 1u);
	if (idx < 3u) {
		out_buf.values[idx] = ubo.val;
	}
}
