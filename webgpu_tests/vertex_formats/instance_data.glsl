#[vertex]
#version 450

layout(location = 0) in vec2 v_a;
layout(location = 1) in vec2 i_a;
layout(location = 2) in vec2 v_b;
layout(location = 3) in vec2 i_b;

layout(push_constant, std430) uniform Params {
	int row_offset;
	int width;
	int height;
	int pad;
} pc;

layout(location = 0) flat out vec4 v_out0;
layout(location = 1) flat out vec4 v_out1;

void main() {
	float ndc_x = ((float(gl_VertexIndex) + 0.5) / float(pc.width)) * 2.0 - 1.0;
	float ndc_y = ((float(pc.row_offset + gl_InstanceIndex) + 0.5) / float(pc.height)) * 2.0 - 1.0;
	gl_Position = vec4(ndc_x, ndc_y, 0.5, 1.0);
	gl_PointSize = 1.0;
	v_out0 = vec4(v_a, i_a);
	v_out1 = vec4(v_b, i_b);
}

#[fragment]
#version 450

layout(location = 0) flat in vec4 v_out0;
layout(location = 1) flat in vec4 v_out1;

layout(location = 0) out vec4 frag_color0;
layout(location = 1) out vec4 frag_color1;

void main() {
	frag_color0 = v_out0;
	frag_color1 = v_out1;
}
