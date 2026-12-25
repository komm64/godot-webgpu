#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	float f[32];
	int si[8];
	uint ui[8];
	vec4 va;
	vec4 vb;
	vec4 vcond;
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[56];
} out_buf;

void main() {
	// mod with negative operands.
	out_buf.data[0] = floatBitsToUint(mod(inp.f[0], inp.f[1]));
	out_buf.data[1] = floatBitsToUint(mod(inp.f[2], inp.f[3]));
	out_buf.data[2] = floatBitsToUint(mod(inp.f[4], inp.f[3]));

	// fract, floor, ceil, trunc.
	out_buf.data[3] = floatBitsToUint(fract(inp.f[5]));
	out_buf.data[4] = floatBitsToUint(fract(inp.f[6]));
	out_buf.data[5] = floatBitsToUint(floor(inp.f[7]));
	out_buf.data[6] = floatBitsToUint(floor(inp.f[5]));
	out_buf.data[7] = floatBitsToUint(ceil(inp.f[6]));
	out_buf.data[8] = floatBitsToUint(ceil(inp.f[8]));
	out_buf.data[9] = floatBitsToUint(trunc(inp.f[6]));
	out_buf.data[10] = floatBitsToUint(trunc(inp.f[5]));

	// roundEven of 0.5, 1.5, 2.5, -1.5, -2.5.
	out_buf.data[11] = floatBitsToUint(roundEven(inp.f[9]));
	out_buf.data[12] = floatBitsToUint(roundEven(inp.f[10]));
	out_buf.data[13] = floatBitsToUint(roundEven(inp.f[11]));
	out_buf.data[14] = floatBitsToUint(roundEven(-inp.f[10]));
	out_buf.data[15] = floatBitsToUint(roundEven(-inp.f[11]));

	// step and smoothstep.
	out_buf.data[16] = floatBitsToUint(step(inp.f[10], inp.f[12]));
	out_buf.data[17] = floatBitsToUint(step(inp.f[10], inp.f[10]));
	out_buf.data[18] = floatBitsToUint(step(inp.f[10], inp.f[1]));
	out_buf.data[19] = floatBitsToUint(smoothstep(inp.f[12], inp.f[13], inp.f[9]));
	out_buf.data[20] = floatBitsToUint(smoothstep(inp.f[12], inp.f[13], inp.f[10]));
	out_buf.data[21] = floatBitsToUint(smoothstep(inp.f[12], inp.f[13], inp.f[1]));
	out_buf.data[22] = floatBitsToUint(smoothstep(inp.f[12], inp.f[13], inp.f[14]));

	// mix with float and with bvec.
	out_buf.data[23] = floatBitsToUint(mix(inp.f[1], inp.f[15], inp.f[16]));
	bvec4 mask = greaterThan(inp.vcond, vec4(0.0));
	vec4 mixed = mix(inp.va, inp.vb, mask);
	out_buf.data[24] = floatBitsToUint(mixed.x);
	out_buf.data[25] = floatBitsToUint(mixed.y);
	out_buf.data[26] = floatBitsToUint(mixed.z);
	out_buf.data[27] = floatBitsToUint(mixed.w);

	// fma.
	out_buf.data[28] = floatBitsToUint(fma(inp.f[11], inp.f[14], inp.f[17]));
	out_buf.data[29] = floatBitsToUint(fma(inp.f[10], inp.f[7], inp.f[18]));

	// ldexp and frexp.
	out_buf.data[30] = floatBitsToUint(ldexp(inp.f[19], inp.si[0]));
	out_buf.data[31] = floatBitsToUint(ldexp(inp.f[20], inp.si[1]));
	int e0, e1, e2;
	float s0 = frexp(inp.f[21], e0);
	float s1 = frexp(inp.f[22], e1);
	float s2 = frexp(inp.f[23], e2);
	out_buf.data[32] = floatBitsToUint(s0);
	out_buf.data[33] = uint(e0);
	out_buf.data[34] = floatBitsToUint(s1);
	out_buf.data[35] = uint(e1);
	out_buf.data[36] = floatBitsToUint(s2);
	out_buf.data[37] = uint(e2);

	// modf.
	float ip0, ip1;
	float fp0 = modf(inp.f[24], ip0);
	float fp1 = modf(inp.f[25], ip1);
	out_buf.data[38] = floatBitsToUint(fp0);
	out_buf.data[39] = floatBitsToUint(ip0);
	out_buf.data[40] = floatBitsToUint(fp1);
	out_buf.data[41] = floatBitsToUint(ip1);

	// atan(y, x) in all four quadrants.
	out_buf.data[42] = floatBitsToUint(atan(inp.f[1], inp.f[12]));
	out_buf.data[43] = floatBitsToUint(atan(inp.f[1], -inp.f[12]));
	out_buf.data[44] = floatBitsToUint(atan(-inp.f[1], -inp.f[12]));
	out_buf.data[45] = floatBitsToUint(atan(-inp.f[1], inp.f[12]));

	// inversesqrt.
	out_buf.data[46] = floatBitsToUint(inversesqrt(inp.f[14]));
	out_buf.data[47] = floatBitsToUint(inversesqrt(inp.f[16]));
	out_buf.data[48] = floatBitsToUint(inversesqrt(inp.f[1]));

	// isnan and isinf on bits loaded via uintBitsToFloat.
	float f_nan = uintBitsToFloat(inp.ui[0]);
	float f_pinf = uintBitsToFloat(inp.ui[1]);
	float f_ninf = uintBitsToFloat(inp.ui[2]);
	float f_one = uintBitsToFloat(inp.ui[3]);
	out_buf.data[49] = isnan(f_nan) ? 1u : 0u;
	out_buf.data[50] = isinf(f_nan) ? 1u : 0u;
	out_buf.data[51] = isnan(f_pinf) ? 1u : 0u;
	out_buf.data[52] = isinf(f_pinf) ? 1u : 0u;
	out_buf.data[53] = isinf(f_ninf) ? 1u : 0u;
	out_buf.data[54] = isnan(f_one) ? 1u : 0u;
	out_buf.data[55] = isinf(f_one) ? 1u : 0u;
}
