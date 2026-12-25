#[vertex]
#version 450

layout(set = 0, binding = 0) uniform texture2D depth_tex;
layout(set = 0, binding = 1) uniform sampler plain_samp;
layout(set = 0, binding = 2) uniform samplerShadow cmp_samp;

layout(location = 0) out float v_plain;

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.0, 1.0);
	v_plain = textureLod(sampler2D(depth_tex, plain_samp), vec2(0.5, 0.5), 0.0).r;
}

#[fragment]
#version 450

layout(set = 0, binding = 0) uniform texture2D depth_tex;
layout(set = 0, binding = 1) uniform sampler plain_samp;
layout(set = 0, binding = 2) uniform samplerShadow cmp_samp;

layout(location = 0) in float v_plain;
layout(location = 0) out vec4 frag_color;

void main() {
	float f_plain = textureLod(sampler2D(depth_tex, plain_samp), vec2(0.5, 0.5), 0.0).r;
	float cmp_hi = textureLod(sampler2DShadow(depth_tex, cmp_samp), vec3(0.5, 0.5, 0.5), 0.0);
	float cmp_lo = textureLod(sampler2DShadow(depth_tex, cmp_samp), vec3(0.5, 0.5, 0.1), 0.0);
	frag_color = vec4(v_plain, f_plain, cmp_hi, 1.0 - cmp_lo);
}
