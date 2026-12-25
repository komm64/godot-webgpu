#[vertex]
#version 450

layout(location = 1) in vec4 used_a;
layout(location = 4) in vec4 used_b;

layout(push_constant, std430) uniform Params {
	int attr_select;
	int row;
	int width;
	int height;
} pc;

layout(location = 0) flat out vec4 v_out;

void main() {
	float ndc_x = ((float(gl_VertexIndex) + 0.5) / float(pc.width)) * 2.0 - 1.0;
	float ndc_y = ((float(pc.row) + 0.5) / float(pc.height)) * 2.0 - 1.0;
	gl_Position = vec4(ndc_x, ndc_y, 0.5, 1.0);
	gl_PointSize = 1.0;
	v_out = (pc.attr_select == 0) ? used_a : used_b;
}

#[fragment]
#version 450

layout(location = 0) flat in vec4 v_out;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = v_out;
}
