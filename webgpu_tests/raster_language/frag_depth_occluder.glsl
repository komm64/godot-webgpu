#[vertex]
#version 450

void main() {
	// Left half of 4x4 target: x in [-1, 0], y in [-1, 1], depth = 0.25.
	const vec2 verts[6] = vec2[](
		vec2(-1.0, -1.0),
		vec2(0.0, -1.0),
		vec2(-1.0, 1.0),
		vec2(0.0, -1.0),
		vec2(0.0, 1.0),
		vec2(-1.0, 1.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.25, 1.0);
}

#[fragment]
#version 450

layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = vec4(1.0, 0.0, 0.0, 1.0);
}
