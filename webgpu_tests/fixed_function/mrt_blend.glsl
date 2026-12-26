#[vertex]
#version 450

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.5, 1.0);
}

#[fragment]
#version 450

layout(push_constant, std430) uniform Params {
	int pass_id;
	int pad0;
	int pad1;
	int pad2;
} pc;

layout(location = 0) out vec4 out_target0;
layout(location = 1) out vec4 out_target1;
layout(location = 2) out ivec2 out_target2;

void main() {
	if (pc.pass_id == 0) {
		out_target0 = vec4(0.75, 0.25, 0.5, 0.5);
		out_target1 = vec4(0.125, 0.625, 0.375, 0.75);
		out_target2 = ivec2(-500, 123);
	} else {
		out_target0 = vec4(0.25, 0.75, 0.125, 0.25);
		out_target1 = vec4(0.5, 0.25, 0.75, 0.25);
		out_target2 = ivec2(77, -33);
	}
}
