#[vertex]
#version 450

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.0, 1.0);
}

#[fragment]
#version 450

layout(input_attachment_index = 0, set = 0, binding = 0) uniform subpassInput in_color;
layout(location = 0) out vec4 frag_color;

void main() {
	vec4 c = subpassLoad(in_color);
	frag_color = vec4(c.b, c.r, c.g, 1.0);
}
