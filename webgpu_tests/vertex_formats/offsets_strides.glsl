#[vertex]
#version 450

layout(location = 0) in vec4 a0;
layout(location = 1) in vec4 a1;
layout(location = 2) in vec4 a2;
layout(location = 3) in vec4 a3;
layout(location = 4) in vec4 a4;
layout(location = 5) in vec4 a5;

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
	switch (pc.attr_select) {
		case 0: v_out = a0; break;
		case 1: v_out = a1; break;
		case 2: v_out = a2; break;
		case 3: v_out = a3; break;
		case 4: v_out = a4; break;
		default: v_out = a5; break;
	}
}

#[fragment]
#version 450

layout(location = 0) flat in vec4 v_out;
layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = v_out;
}
