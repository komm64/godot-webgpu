#[vertex]
#version 450

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.5, 1.0);
}

#[fragment]
#version 450

layout(set = 0, binding = 0) uniform sampler2DArrayShadow u_tex;

layout(push_constant, std430) uniform Params {
	vec4 coord; // u, v, layer, dref
} pc;

layout(location = 0) out vec4 frag_color;

void main() {
	float v = texture(u_tex, pc.coord);
	frag_color = vec4(v, 0.0, 0.0, 1.0);
}
