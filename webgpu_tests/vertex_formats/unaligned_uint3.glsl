#[vertex]
#version 450

layout(location = 0) in uvec4 a0;
layout(location = 1) in uvec4 a1;
layout(location = 2) in uvec4 a2;

layout(push_constant, std430) uniform Params {
	int attr_select;
	int row;
	int width;
	int height;
} pc;

layout(location = 0) flat out uvec4 v_out;

void main() {
	float ndc_x = ((float(gl_VertexIndex) + 0.5) / float(pc.width)) * 2.0 - 1.0;
	float ndc_y = ((float(pc.row) + 0.5) / float(pc.height)) * 2.0 - 1.0;
	gl_Position = vec4(ndc_x, ndc_y, 0.5, 1.0);
	gl_PointSize = 1.0;
	switch (pc.attr_select) {
		case 0: v_out = a0; break;
		case 1: v_out = a1; break;
		default: v_out = a2; break;
	}
}

#[fragment]
#version 450

layout(location = 0) flat in uvec4 v_out;
layout(location = 0) out uvec4 frag_color;

void main() {
	frag_color = v_out;
}
