#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	int si[16];
	uint ui[18];
	float fi[8];
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[48];
} out_buf;

void main() {
	// Signed and unsigned / and % with positive operands.
	out_buf.data[0] = uint(inp.si[0] / inp.si[1]);
	out_buf.data[1] = uint(inp.si[0] % inp.si[1]);
	out_buf.data[2] = uint(inp.si[2] / inp.si[3]);
	out_buf.data[3] = uint(inp.si[2] % inp.si[3]);
	out_buf.data[4] = inp.ui[0] / inp.ui[1];
	out_buf.data[5] = inp.ui[0] % inp.ui[1];

	// << and >> on negative int (arithmetic) and uint (logical).
	out_buf.data[6] = uint(inp.si[4] << inp.si[5]);
	out_buf.data[7] = inp.ui[2] << inp.ui[3];
	out_buf.data[8] = uint(inp.si[6] >> inp.si[7]);
	out_buf.data[9] = uint(inp.si[8] >> inp.si[9]);
	out_buf.data[10] = uint(inp.si[10] >> inp.si[5]);
	out_buf.data[11] = inp.ui[4] >> inp.ui[5];
	out_buf.data[12] = inp.ui[6] >> inp.ui[7];

	// Bitwise ~ and ^.
	out_buf.data[13] = uint(~inp.si[11]);
	out_buf.data[14] = ~inp.ui[8];
	out_buf.data[15] = uint(inp.si[11] ^ inp.si[12]);
	out_buf.data[16] = inp.ui[9] ^ inp.ui[10];

	// Overflow of uint and int multiplication.
	out_buf.data[17] = inp.ui[11] * inp.ui[11];
	out_buf.data[18] = inp.ui[12] * inp.ui[1];
	out_buf.data[19] = uint(inp.si[13] * inp.si[13]);
	out_buf.data[20] = uint((-inp.si[13]) * inp.si[13]);
	out_buf.data[21] = uint(inp.si[14] * inp.si[15]);

	// abs, sign, min, max, clamp for int and uint.
	int zero_i = inp.si[6] + inp.si[0];
	out_buf.data[22] = uint(abs(inp.si[6]));
	out_buf.data[23] = uint(abs(inp.si[0]));
	out_buf.data[24] = uint(abs(zero_i));
	out_buf.data[25] = uint(sign(inp.si[6]));
	out_buf.data[26] = uint(sign(zero_i));
	out_buf.data[27] = uint(sign(inp.si[0]));

	out_buf.data[28] = uint(min(inp.si[6], inp.si[1]));
	out_buf.data[29] = uint(max(inp.si[6], inp.si[1]));
	int lo_i = inp.si[8] * 3;
	int hi_i = inp.si[9];
	out_buf.data[30] = uint(clamp(inp.si[6], lo_i, hi_i));
	out_buf.data[31] = uint(clamp(inp.si[0], lo_i, hi_i));
	out_buf.data[32] = uint(clamp(inp.si[1], lo_i, hi_i));

	out_buf.data[33] = min(inp.ui[0], inp.ui[13]);
	out_buf.data[34] = max(inp.ui[0], inp.ui[13]);
	out_buf.data[35] = clamp(inp.ui[14], inp.ui[1], inp.ui[6]);
	out_buf.data[36] = clamp(inp.ui[5], inp.ui[1], inp.ui[6]);

	// Conversions int/uint/float.
	out_buf.data[37] = uint(int(inp.fi[0]));
	out_buf.data[38] = uint(int(inp.fi[1]));
	out_buf.data[39] = uint(inp.fi[2]);
	out_buf.data[40] = floatBitsToUint(float(inp.si[6]));
	out_buf.data[41] = floatBitsToUint(float(inp.ui[6]));
	out_buf.data[42] = uint(inp.si[8]);
	out_buf.data[43] = uint(int(inp.ui[15]));

	// floatBitsToUint and uintBitsToFloat.
	out_buf.data[44] = floatBitsToUint(inp.fi[3]);
	float f_from_bits = uintBitsToFloat(inp.ui[16]);
	out_buf.data[45] = floatBitsToUint(f_from_bits);
	out_buf.data[46] = floatBitsToUint(f_from_bits + inp.fi[4]);
	out_buf.data[47] = floatBitsToUint(uintBitsToFloat(inp.ui[17]) * inp.fi[5]);
}
