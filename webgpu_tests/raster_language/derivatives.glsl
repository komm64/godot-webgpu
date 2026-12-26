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

layout(location = 0) out vec4 out_a;
layout(location = 1) out vec4 out_b;

void main() {
	float fx = 3.0 * gl_FragCoord.x - 2.0 * gl_FragCoord.y + 5.0;
	float fy = -4.0 * gl_FragCoord.x + 7.0 * gl_FragCoord.y - 1.0;

	out_a = vec4(dFdx(fx), dFdy(fx), fwidth(fx), dFdxCoarse(fx));
	out_b = vec4(dFdxFine(fx), dFdy(fy), dFdyCoarse(fy), dFdyFine(fy));
}
