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
	int pass_id;
	int pad0;
	int pad1;
	int pad2;
} pc;

layout(location = 0) out vec4 frag_color;

void main() {
	int px = int(gl_FragCoord.x);
	int py = int(gl_FragCoord.y);
	if (pc.pass_id == 0) {
		gl_FragDepth = (px < 2) ? 0.25 : 0.75;
		frag_color = vec4(1.0, 0.25, 0.0, 1.0);
	} else {
		const float row_depths[4] = float[](0.125, 0.375, 0.625, 0.875);
		gl_FragDepth = row_depths[py];
		frag_color = vec4(0.0, 0.5, 1.0, 1.0);
	}
}
