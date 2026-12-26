#[vertex]
#version 450

layout(location = 0) in uvec4 in_attr;

layout(push_constant, std430) uniform Params {
	int row;
	int width;
	int height;
	int pad;
} pc;

layout(location = 0) flat out uvec4 v_out;

void main() {
	float ndc_x = ((float(gl_VertexIndex) + 0.5) / float(pc.width)) * 2.0 - 1.0;
	float ndc_y = ((float(pc.row) + 0.5) / float(pc.height)) * 2.0 - 1.0;
	gl_Position = vec4(ndc_x, ndc_y, 0.5, 1.0);
	gl_PointSize = 1.0;
	v_out = in_attr;
}

#[fragment]
#version 450

layout(location = 0) flat in uvec4 v_out;
layout(location = 0) out uvec4 frag_color;

void main() {
	frag_color = v_out;
}
