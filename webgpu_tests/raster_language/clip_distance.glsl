#[vertex]
#version 450

layout(location = 0) in vec3 in_ndc;

layout(push_constant, std430) uniform Params {
	vec4 color;
} pc;

out float gl_ClipDistance[1];
layout(location = 0) flat out vec4 v_color;

void main() {
	gl_Position = vec4(in_ndc, 1.0);
	// Clip where x_ndc < 0.0 (left half of the viewport).
	gl_ClipDistance[0] = in_ndc.x;
	v_color = pc.color;
}

#[fragment]
#version 450

layout(location = 0) flat in vec4 v_color;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = v_color;
}
