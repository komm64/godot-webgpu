#[versions]

float_out = "#define OUT_TYPE vec4";
uint_out = "#define OUT_TYPE uvec4";
sint_out = "#define OUT_TYPE ivec4";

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

VERSION_DEFINES

layout(push_constant, std430) uniform Params {
	OUT_TYPE color;
} pc;

layout(location = 0) out OUT_TYPE out_color;

void main() {
	out_color = pc.color;
}
