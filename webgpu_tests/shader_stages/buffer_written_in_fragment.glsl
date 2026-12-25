#[vertex]
#version 450

layout(set = 0, binding = 0, std430) buffer OutBuf {
	uint data[4];
} out_buf;

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.0, 1.0);
}

#[fragment]
#version 450

layout(set = 0, binding = 0, std430) buffer OutBuf {
	uint data[4];
} out_buf;

layout(location = 0) out vec4 frag_color;

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	if (p.x == 0 && p.y == 0) {
		out_buf.data[0] = 0x11223344u;
		out_buf.data[1] = 0x55667788u;
		out_buf.data[2] = 0x99aabbccu;
		out_buf.data[3] = 0xdeadbeefu;
	}
	frag_color = vec4(0.0, 1.0, 0.0, 1.0);
}
