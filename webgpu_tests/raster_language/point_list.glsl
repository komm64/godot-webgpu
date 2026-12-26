#[vertex]
#version 450

layout(location = 0) in vec2 in_pos;

layout(push_constant, std430) uniform Params {
	vec4 color;
} pc;

layout(location = 0) flat out vec4 v_color;

void main() {
	// Input positions are in pixel coordinates for an 8x8 target.
	vec2 ndc = (in_pos / 8.0) * 2.0 - 1.0;
	gl_Position = vec4(ndc, 0.5, 1.0);
	gl_PointSize = 1.0;
	v_color = pc.color;
}

#[fragment]
#version 450

layout(location = 0) flat in vec4 v_color;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = v_color;
}
