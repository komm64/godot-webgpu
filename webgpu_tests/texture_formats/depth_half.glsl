#[vertex]
#version 450

void main() {
	// Single triangle covering the right half (NDC x in [0, 1], y in [-1, 1]) at depth 0.75.
	const vec2 verts[3] = vec2[](
		vec2(0.0, -1.0),
		vec2(2.0, -1.0),
		vec2(0.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.75, 1.0);
}

#[fragment]
#version 450

void main() {
}
