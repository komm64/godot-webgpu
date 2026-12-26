#[compute]
#version 450

layout(local_size_x = 4, local_size_y = 2, local_size_z = 3) in;

layout(set = 0, binding = 0, std430) writeonly buffer OutBuf {
	uint data[1872];
} out_buf;

void main() {
	uint slot = (gl_GlobalInvocationID.z * 6u + gl_GlobalInvocationID.y) * 8u + gl_GlobalInvocationID.x;
	uint o = slot * 13u;
	out_buf.data[o + 0u] = gl_NumWorkGroups.x;
	out_buf.data[o + 1u] = gl_NumWorkGroups.y;
	out_buf.data[o + 2u] = gl_NumWorkGroups.z;
	out_buf.data[o + 3u] = gl_WorkGroupID.x;
	out_buf.data[o + 4u] = gl_WorkGroupID.y;
	out_buf.data[o + 5u] = gl_WorkGroupID.z;
	out_buf.data[o + 6u] = gl_LocalInvocationID.x;
	out_buf.data[o + 7u] = gl_LocalInvocationID.y;
	out_buf.data[o + 8u] = gl_LocalInvocationID.z;
	out_buf.data[o + 9u] = gl_GlobalInvocationID.x;
	out_buf.data[o + 10u] = gl_GlobalInvocationID.y;
	out_buf.data[o + 11u] = gl_GlobalInvocationID.z;
	out_buf.data[o + 12u] = gl_LocalInvocationIndex;
}
