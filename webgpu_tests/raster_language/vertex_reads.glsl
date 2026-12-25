#[vertex]
#version 450

layout(set = 0, binding = 0) uniform sampler2D u_tex;

layout(set = 0, binding = 1, std430) readonly buffer StorageInput {
	float vals[16];
} u_ssbo;

layout(set = 0, binding = 2, std140) uniform UniformInput {
	vec4 rows[4];
} u_ubo;

layout(location = 0) flat out vec4 v_out;

void main() {
	int px = gl_VertexIndex % 4;
	int py = gl_VertexIndex / 4;
	float ndc_x = ((float(px) + 0.5) / 4.0) * 2.0 - 1.0;
	float ndc_y = ((float(py) + 0.5) / 4.0) * 2.0 - 1.0;
	gl_Position = vec4(ndc_x, ndc_y, 0.5, 1.0);
	gl_PointSize = 1.0;

	float t = texelFetch(u_tex, ivec2(px, py), 0).r;
	float s = u_ssbo.vals[gl_VertexIndex];
	float u = u_ubo.rows[py][px];
	v_out = vec4(t, s, u, t + s + u);
}

#[fragment]
#version 450

layout(location = 0) flat in vec4 v_out;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = v_out;
}
