#[compute]
#version 450

layout(local_size_x = 4, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) buffer OutBuf {
	uint data[16];
} out_buf;

shared uint values[4];

uint group_value(uint local) {
	return gl_WorkGroupID.x * 100u + local;
}

void main() {
	uint lid = gl_LocalInvocationID.x;
	uint slot = gl_WorkGroupID.x * 4u + lid;
	// The same for a whole workgroup, so a barrier may follow.
	if (gl_WorkGroupID.x == 1u || gl_NumWorkGroups.x < 4u) {
		return;
	}
	values[lid] = group_value(lid);
	memoryBarrierShared();
	barrier();
	out_buf.data[slot] = values[3u - lid] + 1u;
}
