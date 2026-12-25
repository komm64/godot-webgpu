#[vertex]
#version 450

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.375, 1.0);
}

#[fragment]
#version 450

layout(early_fragment_tests) in;

layout(set = 0, binding = 0, std430) buffer CounterBuf {
	uint count;
	uint pad0;
	uint pad1;
	uint pad2;
} counter_buf;

layout(location = 0) out vec4 frag_color;

void main() {
	atomicAdd(counter_buf.count, 1u);
	frag_color = vec4(0.0, 1.0, 0.0, 1.0);
}
