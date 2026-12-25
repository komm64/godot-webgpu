#[vertex]
#version 450

layout(location = 0) smooth out float v_smooth;
layout(location = 1) noperspective out float v_nopersp;
layout(location = 2) flat out int v_flat_i;
layout(location = 3) flat out uint v_flat_u;
layout(location = 4) flat out float v_flat_f;

void main() {
	const vec2 ndc[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	const float ws[3] = float[](1.0, 4.0, 2.0);
	const float vals[3] = float[](0.0, 4.0, 8.0);
	const int flat_is[3] = int[](-123456, 111, 222);
	const uint flat_us[3] = uint[](0xDEADBEEFu, 1u, 2u);
	const float flat_fs[3] = float[](-3.75, 1.0, 2.0);

	float w = ws[gl_VertexIndex];
	gl_Position = vec4(ndc[gl_VertexIndex] * w, 0.5 * w, w);
	v_smooth = vals[gl_VertexIndex];
	v_nopersp = vals[gl_VertexIndex];
	v_flat_i = flat_is[gl_VertexIndex];
	v_flat_u = flat_us[gl_VertexIndex];
	v_flat_f = flat_fs[gl_VertexIndex];
}

#[fragment]
#version 450

layout(location = 0) smooth in float v_smooth;
layout(location = 1) noperspective in float v_nopersp;
layout(location = 2) flat in int v_flat_i;
layout(location = 3) flat in uint v_flat_u;
layout(location = 4) flat in float v_flat_f;

layout(location = 0) out vec4 out_float;
layout(location = 1) out ivec4 out_int;

void main() {
	out_float = vec4(v_smooth, v_nopersp, v_flat_f, 1.0);
	out_int = ivec4(v_flat_i, int(v_flat_u), floatBitsToInt(v_flat_f), 1);
}
