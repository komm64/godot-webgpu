#[vertex]
#version 450

layout(push_constant, std430) uniform Params {
	vec4 color;
	float depth;
	int winding;
	float slope_z;
	float pad;
} pc;

void main() {
	vec2 verts[3];
	if (pc.winding == 0) {
		// CW in framebuffer space (y down).
		verts[0] = vec2(-1.0, -1.0);
		verts[1] = vec2(3.0, -1.0);
		verts[2] = vec2(-1.0, 3.0);
	} else {
		// CCW in framebuffer space (y down).
		verts[0] = vec2(-1.0, -1.0);
		verts[1] = vec2(-1.0, 3.0);
		verts[2] = vec2(3.0, -1.0);
	}
	vec2 pos = verts[gl_VertexIndex];
	gl_Position = vec4(pos, pc.depth + pos.x * pc.slope_z, 1.0);
}

#[fragment]
#version 450

layout(push_constant, std430) uniform Params {
	vec4 color;
	float depth;
	int winding;
	float slope_z;
	float pad;
} pc;

layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = pc.color;
}
