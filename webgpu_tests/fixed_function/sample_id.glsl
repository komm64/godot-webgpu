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

layout(location = 0) out vec4 frag_color;

void main() {
	int sid = gl_SampleID;
	float r = float((sid + 1) * 40) / 255.0;
	float g = (sid == 0 || sid == 3) ? (200.0 / 255.0) : 0.0;
	float b = float(sid * sid * 20) / 255.0;
	frag_color = vec4(r, g, b, 1.0);
}
