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

layout(push_constant, std430) uniform Params {
	uvec4 color;
} pc;

layout(location = 0) out uvec4 frag_color;

void main() {
	frag_color = pc.color;
}
