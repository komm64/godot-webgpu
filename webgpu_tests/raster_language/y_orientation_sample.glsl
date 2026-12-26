#[vertex]
#version 450

layout(location = 0) out vec2 v_uv;

void main() {
	const vec2 ndc[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	const vec2 uvs[3] = vec2[](
		vec2(0.0, 0.0),
		vec2(2.0, 0.0),
		vec2(0.0, 2.0)
	);
	gl_Position = vec4(ndc[gl_VertexIndex], 0.5, 1.0);
	v_uv = uvs[gl_VertexIndex];
}

#[fragment]
#version 450

layout(set = 0, binding = 0) uniform sampler2D u_tex;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = texture(u_tex, v_uv);
}
