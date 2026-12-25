#[vertex]
#version 450

layout(location = 0) in vec4 a_pos;

void main() {
	gl_Position = a_pos;
}

#[fragment]
#version 450

layout(set = 0, binding = 0) uniform sampler2D u_tex;

layout(set = 0, binding = 1, std140) uniform TintUbo {
	vec4 tint;
	vec4 pad0;
	vec4 pad1;
	vec4 pad2;
} ubo;

layout(location = 0) out vec4 out_color;

void main() {
	out_color = texture(u_tex, vec2(0.5, 0.5)) * ubo.tint;
}
