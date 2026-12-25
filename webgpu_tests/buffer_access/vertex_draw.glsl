#[vertex]
#version 450

layout(location = 0) in vec4 in_pos;
layout(location = 1) in vec4 in_color;

layout(location = 0) out vec4 v_color;

void main() {
	gl_Position = in_pos;
	v_color = in_color;
}

#[fragment]
#version 450

layout(location = 0) in vec4 v_color;
layout(location = 0) out vec4 out_color;

void main() {
	out_color = v_color;
}
