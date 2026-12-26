#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(push_constant, std430) uniform Push {
	mat4 m;
	vec4 v4;
	ivec2 iv2;
	float f;
	uint u;
	vec2 v2;
	vec2 arr[2];
	uint dst_offset;
	uint tag;
} pc;

layout(set = 0, binding = 0, std430) writeonly buffer OutBuf {
	uint data[62];
} out_buf;

void main() {
	uint o = pc.dst_offset;
	for (int c = 0; c < 4; c++) {
		for (int r = 0; r < 4; r++) {
			out_buf.data[o++] = floatBitsToUint(pc.m[c][r]);
		}
	}
	out_buf.data[o++] = floatBitsToUint(pc.v4.x);
	out_buf.data[o++] = floatBitsToUint(pc.v4.y);
	out_buf.data[o++] = floatBitsToUint(pc.v4.z);
	out_buf.data[o++] = floatBitsToUint(pc.v4.w);
	out_buf.data[o++] = uint(pc.iv2.x);
	out_buf.data[o++] = uint(pc.iv2.y);
	out_buf.data[o++] = floatBitsToUint(pc.f);
	out_buf.data[o++] = pc.u;
	out_buf.data[o++] = floatBitsToUint(pc.v2.x);
	out_buf.data[o++] = floatBitsToUint(pc.v2.y);
	out_buf.data[o++] = floatBitsToUint(pc.arr[0].x);
	out_buf.data[o++] = floatBitsToUint(pc.arr[0].y);
	out_buf.data[o++] = floatBitsToUint(pc.arr[1].x);
	out_buf.data[o++] = floatBitsToUint(pc.arr[1].y);
	out_buf.data[o++] = pc.tag;
}
