#[vertex]
#version 450

layout(set = 0, binding = 0) uniform texture2D depth_tex;
layout(set = 0, binding = 1) uniform sampler plain_samp;
layout(set = 0, binding = 2) uniform samplerShadow cmp_samp;

layout(location = 0) out vec2 v_cmp;

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.0, 1.0);
	float cmp_hi = textureLod(sampler2DShadow(depth_tex, cmp_samp), vec3(0.5, 0.5, 0.5), 0.0);
	float cmp_lo = textureLod(sampler2DShadow(depth_tex, cmp_samp), vec3(0.5, 0.5, 0.1), 0.0);
	v_cmp = vec2(cmp_hi, cmp_lo);
}

#[fragment]
#version 450

layout(set = 0, binding = 0) uniform texture2D depth_tex;
layout(set = 0, binding = 1) uniform sampler plain_samp;
layout(set = 0, binding = 2) uniform samplerShadow cmp_samp;

layout(location = 0) in vec2 v_cmp;
layout(location = 0) out vec4 frag_color;

void main() {
	float plain = textureLod(sampler2D(depth_tex, plain_samp), vec2(0.5, 0.5), 0.0).r;
	frag_color = vec4(plain, v_cmp.x, v_cmp.y, 1.0);
}
