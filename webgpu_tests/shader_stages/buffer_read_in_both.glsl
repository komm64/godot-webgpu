#[vertex]
#version 450

layout(set = 0, binding = 0, std430) buffer SharedBuf {
	vec4 v_color;
	vec4 f_color;
} shared_buf;

layout(location = 0) out vec2 v_rg;

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.0, 1.0);
	v_rg = shared_buf.v_color.rg;
}

#[fragment]
#version 450

layout(set = 0, binding = 0, std430) buffer SharedBuf {
	vec4 v_color;
	vec4 f_color;
} shared_buf;

layout(location = 0) in vec2 v_rg;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = vec4(v_rg.x, v_rg.y, shared_buf.f_color.b, shared_buf.f_color.a);
}
