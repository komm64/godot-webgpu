#[vertex]
#version 450

void main() {
	const vec3 verts[3] = vec3[](
		vec3(-1.0, -1.0, 0.125),
		vec3(3.0, -1.0, 0.625),
		vec3(-1.0, 3.0, 0.375)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 1.0);
}

#[fragment]
#version 450

layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = gl_FragCoord;
}
