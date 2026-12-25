#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	vec2 h_in0;
	vec2 h_in1;
	vec4 u4_in0;
	vec4 u4_in1;
	vec4 s4_in0;
	vec2 u2_in0;
	vec2 u2_in1;
	vec2 s2_in0;
	vec2 s2_in1;
	uint packed_h;
	uint packed_u4;
	uint packed_s4;
	uint packed_u2_a;
	uint packed_u2_b;
	uint packed_s2_a;
	uint packed_s2_b;
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[27];
} out_buf;

void main() {
	// packHalf2x16 / unpackHalf2x16.
	out_buf.data[0] = packHalf2x16(inp.h_in0);
	out_buf.data[1] = packHalf2x16(inp.h_in1);
	vec2 uh = unpackHalf2x16(inp.packed_h);
	out_buf.data[2] = floatBitsToUint(uh.x);
	out_buf.data[3] = floatBitsToUint(uh.y);

	// packUnorm4x8 / unpackUnorm4x8.
	out_buf.data[4] = packUnorm4x8(inp.u4_in0);
	out_buf.data[5] = packUnorm4x8(inp.u4_in1);
	vec4 uu4 = unpackUnorm4x8(inp.packed_u4);
	out_buf.data[6] = floatBitsToUint(uu4.x);
	out_buf.data[7] = floatBitsToUint(uu4.y);
	out_buf.data[8] = floatBitsToUint(uu4.z);
	out_buf.data[9] = floatBitsToUint(uu4.w);

	// packSnorm4x8 / unpackSnorm4x8.
	out_buf.data[10] = packSnorm4x8(inp.s4_in0);
	vec4 us4 = unpackSnorm4x8(inp.packed_s4);
	out_buf.data[11] = floatBitsToUint(us4.x);
	out_buf.data[12] = floatBitsToUint(us4.y);
	out_buf.data[13] = floatBitsToUint(us4.z);
	out_buf.data[14] = floatBitsToUint(us4.w);

	// packUnorm2x16 / unpackUnorm2x16.
	out_buf.data[15] = packUnorm2x16(inp.u2_in0);
	out_buf.data[16] = packUnorm2x16(inp.u2_in1);
	vec2 uu2a = unpackUnorm2x16(inp.packed_u2_a);
	vec2 uu2b = unpackUnorm2x16(inp.packed_u2_b);
	out_buf.data[17] = floatBitsToUint(uu2a.x);
	out_buf.data[18] = floatBitsToUint(uu2a.y);
	out_buf.data[19] = floatBitsToUint(uu2b.x);
	out_buf.data[20] = floatBitsToUint(uu2b.y);

	// packSnorm2x16 / unpackSnorm2x16.
	out_buf.data[21] = packSnorm2x16(inp.s2_in0);
	out_buf.data[22] = packSnorm2x16(inp.s2_in1);
	vec2 us2a = unpackSnorm2x16(inp.packed_s2_a);
	vec2 us2b = unpackSnorm2x16(inp.packed_s2_b);
	out_buf.data[23] = floatBitsToUint(us2a.x);
	out_buf.data[24] = floatBitsToUint(us2a.y);
	out_buf.data[25] = floatBitsToUint(us2b.x);
	out_buf.data[26] = floatBitsToUint(us2b.y);
}
