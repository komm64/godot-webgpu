#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

const float LUT_F[6] = float[6](1.25, -2.5, 3.75, -4.0, 5.5, 6.25);
const vec2 LUT_V2[4] = vec2[4](
	vec2(1.0, -1.0),
	vec2(2.5, 3.5),
	vec2(-4.0, 0.5),
	vec2(7.0, 8.25)
);
const uint LUT_U[5] = uint[5](0x11111111u, 0x22222222u, 0x80000003u, 0xABCDEF01u, 0xFEDCBA98u);

layout(set = 0, binding = 0, std430) readonly buffer InBuf {
	vec4 v4;
	vec2 v2;
	ivec4 iv4;
	ivec3 iv3;
	uvec4 ua;
	uvec4 ub;
	uvec4 u_lo;
	uvec4 u_hi;
	int idx_r0;
	int idx_r1;
	int idx_w0;
	int idx_w1;
	float w_val0;
	float w_val1;
	int u_idx_r;
	int u_idx_w;
	uint u_wval;
	int lut_fi0;
	int lut_fi1;
	int lut_v2i;
	int lut_ui0;
	int lut_ui1;
} inp;

layout(set = 0, binding = 1, std430) writeonly buffer OutBuf {
	uint data[41];
} out_buf;

void main() {
	int o = 0;

	// 1. Swizzle writes (v.zx = ..., self-referencing v.wy = v.xz + ..., iv.bgr = ...).
	vec4 v = inp.v4;
	v.zx = inp.v2;
	v.wy = v.xz + vec2(0.5, -0.5);
	out_buf.data[o++] = floatBitsToUint(v.x);
	out_buf.data[o++] = floatBitsToUint(v.y);
	out_buf.data[o++] = floatBitsToUint(v.z);
	out_buf.data[o++] = floatBitsToUint(v.w);

	ivec4 iv = inp.iv4;
	iv.bgr = inp.iv3;
	out_buf.data[o++] = uint(iv.x);
	out_buf.data[o++] = uint(iv.y);
	out_buf.data[o++] = uint(iv.z);
	out_buf.data[o++] = uint(iv.w);

	// 2. Dynamic component indexing (read and write on vec4 and uvec4).
	out_buf.data[o++] = floatBitsToUint(v[inp.idx_r0]);
	out_buf.data[o++] = floatBitsToUint(v[inp.idx_r1]);
	vec4 vw = inp.v4;
	vw[inp.idx_w0] = inp.w_val0;
	vw[inp.idx_w1] += inp.w_val1;
	out_buf.data[o++] = floatBitsToUint(vw.x);
	out_buf.data[o++] = floatBitsToUint(vw.y);
	out_buf.data[o++] = floatBitsToUint(vw.z);
	out_buf.data[o++] = floatBitsToUint(vw.w);

	uvec4 uw = inp.ua;
	uint ur = uw[inp.u_idx_r];
	uw[inp.u_idx_w] = inp.u_wval;
	out_buf.data[o++] = ur;
	out_buf.data[o++] = uw.x;
	out_buf.data[o++] = uw.y;
	out_buf.data[o++] = uw.z;
	out_buf.data[o++] = uw.w;

	// 3. lessThan, equal, not, any, all on uvec + bvec to vec conversion.
	bvec4 lt = lessThan(inp.ua, inp.ub);
	bvec4 eq = equal(inp.ua, inp.ub);
	bvec4 nlt = not(lt);
	bvec4 all_false = lessThan(inp.u_hi, inp.u_lo);
	bvec4 all_true = equal(inp.u_lo, inp.u_lo);

	vec4 fv_lt = vec4(lt);
	vec4 fv_eq = vec4(eq);
	vec4 fv_nlt = vec4(nlt);
	out_buf.data[o++] = floatBitsToUint(fv_lt.x);
	out_buf.data[o++] = floatBitsToUint(fv_lt.y);
	out_buf.data[o++] = floatBitsToUint(fv_lt.z);
	out_buf.data[o++] = floatBitsToUint(fv_lt.w);
	out_buf.data[o++] = floatBitsToUint(fv_eq.x);
	out_buf.data[o++] = floatBitsToUint(fv_eq.y);
	out_buf.data[o++] = floatBitsToUint(fv_eq.z);
	out_buf.data[o++] = floatBitsToUint(fv_eq.w);
	out_buf.data[o++] = floatBitsToUint(fv_nlt.x);
	out_buf.data[o++] = floatBitsToUint(fv_nlt.y);
	out_buf.data[o++] = floatBitsToUint(fv_nlt.z);
	out_buf.data[o++] = floatBitsToUint(fv_nlt.w);

	out_buf.data[o++] = any(lt) ? 1u : 0u;
	out_buf.data[o++] = all(lt) ? 1u : 0u;
	out_buf.data[o++] = any(all_false) ? 1u : 0u;
	out_buf.data[o++] = all(all_true) ? 1u : 0u;

	// 4. Constant arrays indexed with buffer values.
	out_buf.data[o++] = floatBitsToUint(LUT_F[inp.lut_fi0]);
	out_buf.data[o++] = floatBitsToUint(LUT_F[inp.lut_fi1]);
	vec2 lv = LUT_V2[inp.lut_v2i];
	out_buf.data[o++] = floatBitsToUint(lv.x);
	out_buf.data[o++] = floatBitsToUint(lv.y);
	out_buf.data[o++] = LUT_U[inp.lut_ui0];
	out_buf.data[o++] = LUT_U[inp.lut_ui1];
}
