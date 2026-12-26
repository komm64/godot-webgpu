#[vertex]
#version 450

layout(push_constant, std430) uniform Params {
	int col;
	int width;
	int height;
	int pad;
} pc;

layout(location = 0) flat out int v_tri_id;

void main() {
	// Six vertices: 0..2 = CW triangle at (col, 0), 3..5 = CCW triangle at (col, 1).
	int tri = gl_VertexIndex / 3;
	int v = gl_VertexIndex % 3;
	float bx = float(pc.col);
	float by = float(tri);

	vec2 a = vec2(bx + 0.1, by + 0.1);
	vec2 b = vec2(bx + 1.3, by + 0.1);
	vec2 c = vec2(bx + 0.1, by + 1.3);

	vec2 pos;
	if (tri == 0) {
		pos = (v == 0) ? a : ((v == 1) ? b : c);
	} else {
		pos = (v == 0) ? a : ((v == 1) ? c : b);
	}

	float ndc_x = (pos.x / float(pc.width)) * 2.0 - 1.0;
	float ndc_y = (pos.y / float(pc.height)) * 2.0 - 1.0;
	gl_Position = vec4(ndc_x, ndc_y, 0.5, 1.0);
	v_tri_id = tri + 1;
}

#[fragment]
#version 450

layout(location = 0) flat in int v_tri_id;
layout(location = 0) out ivec4 frag_color;

void main() {
	frag_color = ivec4(gl_FrontFacing ? 1 : 0, v_tri_id, 0, 1);
}
