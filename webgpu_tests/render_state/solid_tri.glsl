#[vertex]
#version 450

layout(push_constant, std430) uniform Params {
	vec4 color;
	float depth;
	float _pad0;
	float _pad1;
	float _pad2;
} params;

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], params.depth, 1.0);
}

#[fragment]
#version 450

layout(push_constant, std430) uniform Params {
	vec4 color;
	float depth;
	float _pad0;
	float _pad1;
	float _pad2;
} params;

layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = params.color;
}
