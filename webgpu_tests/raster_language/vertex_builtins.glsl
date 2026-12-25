#[vertex]
#version 450

layout(push_constant, std430) uniform Params {
	int y_offset;
	int draw_tag;
	int width;
	int height;
} pc;

layout(location = 0) flat out ivec4 v_ids;

void main() {
	int px = gl_VertexIndex;
	int py = pc.y_offset + gl_InstanceIndex;
	float ndc_x = ((float(px) + 0.5) / float(pc.width)) * 2.0 - 1.0;
	float ndc_y = ((float(py) + 0.5) / float(pc.height)) * 2.0 - 1.0;
	gl_Position = vec4(ndc_x, ndc_y, 0.5, 1.0);
	gl_PointSize = 1.0;
	v_ids = ivec4(gl_VertexIndex, gl_InstanceIndex, pc.draw_tag, 1);
}

#[fragment]
#version 450

layout(location = 0) flat in ivec4 v_ids;
layout(location = 0) out ivec4 frag_color;

void main() {
	frag_color = v_ids;
}
