#[vertex]
#version 450

layout(location = 0) in vec2 in_pos;
layout(location = 1) in vec4 in_val;

layout(push_constant, std430) uniform Params {
	int width;
	int height;
	int pad0;
	int pad1;
} pc;

layout(location = 0) flat out vec4 v_out;

void main() {
	vec2 ndc = (in_pos / vec2(float(pc.width), float(pc.height))) * 2.0 - 1.0;
	gl_Position = vec4(ndc, 0.5, 1.0);
	v_out = in_val;
}

#[fragment]
#version 450

layout(location = 0) flat in vec4 v_out;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = v_out;
}
