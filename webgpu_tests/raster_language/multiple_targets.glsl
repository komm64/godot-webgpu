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

layout(location = 0) out vec2 out_float;
layout(location = 1) out vec4 out_unorm;
layout(location = 2) out ivec2 out_sint;
layout(location = 3) out uvec2 out_uint;

void main() {
	if (pc.pass_id == 0) {
		out_float = vec2(10.5, 99.0);
		out_unorm = vec4(60.0 / 255.0, 70.0 / 255.0, 30.0 / 255.0, 0.0);
		out_sint = ivec2(-1000, 42);
		out_uint = uvec2(0x80000001u, 0xCAFEBABEu);
	} else {
		out_float = vec2(-77.0, -88.0);
		out_unorm = vec4(10.0 / 255.0, 20.0 / 255.0, 30.0 / 255.0, 0.0);
		out_sint = ivec2(111, 222);
		out_uint = uvec2(0x12345678u, 0xFFFFFFFFu);
	}
}
