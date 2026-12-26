#[vertex]
#version 450

layout(location = 0, component = 0) noperspective out float v_np0;
layout(location = 0, component = 1) noperspective out vec2 v_np12;
layout(location = 0, component = 3) noperspective out float v_np3;

layout(location = 1) out vec2 b[2];
layout(location = 1, component = 2) out vec2 a[2];

layout(location = 3, component = 0) flat out int v_i0;
layout(location = 3, component = 1) flat out ivec2 v_i12;
layout(location = 3, component = 3) flat out int v_i3;

layout(location = 4, component = 0) smooth out float v_sm0;
layout(location = 4, component = 2) smooth out float v_sm2;

void main() {
	const vec2 ndc[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	const float ws[3] = float[](1.0, 4.0, 2.0);
	const float np0s[3] = float[](1.0, 5.0, 9.0);
	const vec2 np12s[3] = vec2[](vec2(2.0, -4.0), vec2(6.0, 0.0), vec2(-2.0, 8.0));
	const float np3s[3] = float[](0.5, 4.5, 2.5);
	const float sm0s[3] = float[](0.0, 4.0, 8.0);
	const float sm2s[3] = float[](3.0, 7.0, -1.0);
	const int i0s[3] = int[](-17, 100, 200);
	const ivec2 i12s[3] = ivec2[](ivec2(42, -999), ivec2(1, 2), ivec2(3, 4));
	const int i3s[3] = int[](123456, 5, 6);

	float w = ws[gl_VertexIndex];
	gl_Position = vec4(ndc[gl_VertexIndex] * w, 0.5 * w, w);

	v_np0 = np0s[gl_VertexIndex];
	v_np12 = np12s[gl_VertexIndex];
	v_np3 = np3s[gl_VertexIndex];

	b[0] = vec2(11.5, -12.25);
	b[1] = vec2(13.75, -14.5);
	a[0] = vec2(21.25, -22.5);
	a[1] = vec2(23.5, -24.75);

	v_i0 = i0s[gl_VertexIndex];
	v_i12 = i12s[gl_VertexIndex];
	v_i3 = i3s[gl_VertexIndex];

	v_sm0 = sm0s[gl_VertexIndex];
	v_sm2 = sm2s[gl_VertexIndex];
}

#[fragment]
#version 450

layout(location = 0, component = 0) noperspective in float v_np0;
layout(location = 0, component = 1) noperspective in vec2 v_np12;
layout(location = 0, component = 3) noperspective in float v_np3;

layout(location = 1) in vec2 b[2];
layout(location = 1, component = 2) in vec2 a[2];

layout(location = 3, component = 0) flat in int v_i0;
layout(location = 3, component = 1) flat in ivec2 v_i12;
layout(location = 3, component = 3) flat in int v_i3;

layout(location = 4, component = 0) smooth in float v_sm0;
layout(location = 4, component = 2) smooth in float v_sm2;

layout(location = 0) out vec4 out_float;
layout(location = 1) out ivec4 out_int;

void main() {
	int py = int(gl_FragCoord.y);
	if (py == 0) {
		out_float = vec4(v_np0, v_np12.x, v_np12.y, v_np3);
	} else if (py == 1) {
		out_float = vec4(v_sm0, v_sm2, v_np0, v_np3);
	} else if (py == 2) {
		out_float = vec4(b[0].x, b[0].y, a[0].x, a[0].y);
	} else {
		out_float = vec4(b[1].x, b[1].y, a[1].x, a[1].y);
	}
	out_int = ivec4(v_i0, v_i12.x, v_i12.y, v_i3);
}
