#[vertex]
#version 450

void main() {
	vec2 positions[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(positions[gl_VertexIndex], 0.0, 1.0);
}

#[fragment]
#version 450

layout(set = 0, binding = 0, std140) uniform Ubo {
	vec4 color;
	vec4 pad0;
	vec4 pad1;
	vec4 pad2;
} ubo;

layout(location = 0) out vec4 out_color;

void main() {
	out_color = ubo.color;
}
