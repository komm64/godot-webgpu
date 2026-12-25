#[vertex]
#version 450

layout(push_constant, std430) uniform Params {
	vec4 color;
} pc;

void main() {
	// Single triangle covering x <= 1.5 in a 4x4 target (ndc_x = -0.25):
	// col 0 fully inside, col 1 split through pixel center, cols 2..3 fully outside.
	const vec2 verts[3] = vec2[](
		vec2(-11.0, 0.0),
		vec2(-0.25, -11.0),
		vec2(-0.25, 11.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.5, 1.0);
}

#[fragment]
#version 450

layout(push_constant, std430) uniform Params {
	vec4 color;
} pc;

layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = pc.color;
}
