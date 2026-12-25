#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	uint u[16];
	int s[20];
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[47];
} out_buf;

void main() {
	// bitfieldExtract (unsigned, signed negative, signed positive, 0 bits, 32 bits).
	out_buf.data[0] = bitfieldExtract(inp.u[0], inp.s[0], inp.s[1]);
	out_buf.data[1] = uint(bitfieldExtract(inp.s[2], inp.s[0], inp.s[1]));
	out_buf.data[2] = uint(bitfieldExtract(inp.s[3], inp.s[0], inp.s[1]));
	out_buf.data[3] = bitfieldExtract(inp.u[1], inp.s[4], inp.s[5]);
	out_buf.data[4] = uint(bitfieldExtract(inp.s[6], inp.s[4], inp.s[5]));
	out_buf.data[5] = bitfieldExtract(inp.u[2], inp.s[5], inp.s[7]);

	// bitfieldInsert (unsigned, signed, 0 bits).
	out_buf.data[6] = bitfieldInsert(inp.u[3], inp.u[4], inp.s[1], inp.s[1]);
	out_buf.data[7] = uint(bitfieldInsert(inp.s[3], inp.s[6], inp.s[0], inp.s[8]));
	out_buf.data[8] = bitfieldInsert(inp.u[3], inp.u[1], inp.s[1], inp.s[5]);

	// bitfieldReverse.
	out_buf.data[9] = bitfieldReverse(inp.u[3]);
	out_buf.data[10] = uint(bitfieldReverse(inp.s[9]));

	// bitCount.
	out_buf.data[11] = uint(bitCount(inp.u[5]));
	out_buf.data[12] = uint(bitCount(inp.s[6]));
	out_buf.data[13] = uint(bitCount(inp.u[6]));

	// findLSB.
	out_buf.data[14] = uint(findLSB(inp.u[7]));
	out_buf.data[15] = uint(findLSB(inp.u[8]));
	out_buf.data[16] = uint(findLSB(inp.u[6]));
	out_buf.data[17] = uint(findLSB(inp.s[10]));

	// findMSB (positive, unsigned, negative, 0, -1).
	out_buf.data[18] = uint(findMSB(inp.s[11]));
	out_buf.data[19] = uint(findMSB(inp.s[12]));
	out_buf.data[20] = uint(findMSB(inp.u[8]));
	out_buf.data[21] = uint(findMSB(inp.u[6]));
	out_buf.data[22] = uint(findMSB(inp.s[5]));
	out_buf.data[23] = uint(findMSB(inp.s[6]));
	out_buf.data[24] = uint(findMSB(inp.s[13]));
	out_buf.data[25] = uint(findMSB(inp.s[14]));
	out_buf.data[26] = uint(findMSB(inp.s[15]));

	// uaddCarry (no carry, carry, boundary carry).
	uint c0, c1, c2;
	out_buf.data[27] = uaddCarry(inp.u[9], inp.u[10], c0);
	out_buf.data[28] = c0;
	out_buf.data[29] = uaddCarry(inp.u[1], inp.u[11], c1);
	out_buf.data[30] = c1;
	out_buf.data[31] = uaddCarry(inp.u[8], inp.u[8], c2);
	out_buf.data[32] = c2;

	// usubBorrow (no borrow, equal, borrow).
	uint b0, b1, b2;
	out_buf.data[33] = usubBorrow(inp.u[10], inp.u[9], b0);
	out_buf.data[34] = b0;
	out_buf.data[35] = usubBorrow(inp.u[11], inp.u[11], b1);
	out_buf.data[36] = b1;
	out_buf.data[37] = usubBorrow(inp.u[11], inp.u[12], b2);
	out_buf.data[38] = b2;

	// umulExtended.
	uint umsb0, ulsb0, umsb1, ulsb1;
	umulExtended(inp.u[13], inp.u[14], umsb0, ulsb0);
	out_buf.data[39] = umsb0;
	out_buf.data[40] = ulsb0;
	umulExtended(inp.u[1], inp.u[1], umsb1, ulsb1);
	out_buf.data[41] = umsb1;
	out_buf.data[42] = ulsb1;

	// imulExtended.
	int imsb0, ilsb0, imsb1, ilsb1;
	imulExtended(inp.s[16], inp.s[17], imsb0, ilsb0);
	out_buf.data[43] = uint(imsb0);
	out_buf.data[44] = uint(ilsb0);
	imulExtended(inp.s[18], inp.s[19], imsb1, ilsb1);
	out_buf.data[45] = uint(imsb1);
	out_buf.data[46] = uint(ilsb1);
}
