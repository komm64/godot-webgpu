#[vertex]
#version 450

void main() {
	// Bottom half of 4x4 target: x in [-1, 1], y in [0, 1], depth = 0.5.
	const vec2 verts[6] = vec2[](
		vec2(-1.0, 0.0),
		vec2(1.0, 0.0),
		vec2(-1.0, 1.0),
		vec2(1.0, 0.0),
		vec2(1.0, 1.0),
		vec2(-1.0, 1.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.5, 1.0);
}

#[fragment]
#version 450

layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = vec4(50.0 / 255.0, 200.0 / 255.0, 100.0 / 255.0, 1.0);
}
