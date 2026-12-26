#[vertex]
#version 450

layout(set = 0, binding = 0, std140) uniform InputData {
	vec4 packed0;
	vec4 v2_and_v3xy;
	vec4 v3z_and_m0;
	vec4 m1_and_m2x;
	vec4 m2yz_and_a0;
	vec4 a1_and_a2;
	vec4 blk_a;
	vec4 blk_bc;
} u_in;

layout(location = 0, component = 0) out float v_f0;
layout(location = 0, component = 1) out vec2 v_c12;
layout(location = 0, component = 3) out float v_c3;
layout(location = 1) out vec2 v_v2;
layout(location = 2) out vec3 v_v3;
layout(location = 3) out mat3 v_m3;
layout(location = 6) out vec2 v_arr[3];
layout(location = 9) out Block {
	vec4 a;
	vec2 b;
	flat ivec2 c;
} v_blk;

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.5, 1.0);

	v_f0 = u_in.packed0.x;
	v_c12 = u_in.packed0.yz;
	v_c3 = u_in.packed0.w;
	v_v2 = u_in.v2_and_v3xy.xy;
	v_v3 = vec3(u_in.v2_and_v3xy.zw, u_in.v3z_and_m0.x);
	v_m3 = mat3(
		u_in.v3z_and_m0.yzw,
		u_in.m1_and_m2x.xyz,
		vec3(u_in.m1_and_m2x.w, u_in.m2yz_and_a0.xy)
	);
	v_arr[0] = u_in.m2yz_and_a0.zw;
	v_arr[1] = u_in.a1_and_a2.xy;
	v_arr[2] = u_in.a1_and_a2.zw;
	v_blk.a = u_in.blk_a;
	v_blk.b = u_in.blk_bc.xy;
	v_blk.c = ivec2(int(u_in.blk_bc.z), int(u_in.blk_bc.w));
}

#[fragment]
#version 450

layout(location = 0, component = 0) in float v_f0;
layout(location = 0, component = 1) in vec2 v_c12;
layout(location = 0, component = 3) in float v_c3;
layout(location = 1) in vec2 v_v2;
layout(location = 2) in vec3 v_v3;
layout(location = 3) in mat3 v_m3;
layout(location = 6) in vec2 v_arr[3];
layout(location = 9) in Block {
	vec4 a;
	vec2 b;
	flat ivec2 c;
} v_blk;

layout(location = 0) out vec4 frag_color;

void main() {
	int idx = int(gl_FragCoord.y) * 4 + int(gl_FragCoord.x);
	if (idx == 0) {
		frag_color = vec4(v_f0, v_c12.x, v_c12.y, v_c3);
	} else if (idx == 1) {
		frag_color = vec4(v_v2.x, v_v2.y, v_v3.x, v_v3.y);
	} else if (idx == 2) {
		frag_color = vec4(v_v3.z, v_m3[0][0], v_m3[0][1], v_m3[0][2]);
	} else if (idx == 3) {
		frag_color = vec4(v_m3[1][0], v_m3[1][1], v_m3[1][2], v_m3[2][0]);
	} else if (idx == 4) {
		frag_color = vec4(v_m3[2][1], v_m3[2][2], v_arr[0].x, v_arr[0].y);
	} else if (idx == 5) {
		frag_color = vec4(v_arr[1].x, v_arr[1].y, v_arr[2].x, v_arr[2].y);
	} else if (idx == 6) {
		frag_color = v_blk.a;
	} else if (idx == 7) {
		frag_color = vec4(v_blk.b.x, v_blk.b.y, float(v_blk.c.x), float(v_blk.c.y));
	} else {
		frag_color = vec4(0.0, 0.0, 0.0, 1.0);
	}
}
