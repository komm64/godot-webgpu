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

layout(set = 0, binding = 0) uniform sampler2D u_tex;

layout(push_constant, std430) uniform Params {
	int mode;
	int pad0;
	int pad1;
	int pad2;
} pc;

layout(location = 0) out vec4 frag_color;

void main() {
	vec2 uv = gl_FragCoord.xy / 8.0;
	if (pc.mode == 0) {
		frag_color = textureOffset(u_tex, uv, ivec2(2, -1));
	} else if (pc.mode == 1) {
		frag_color = textureOffset(u_tex, uv, ivec2(-3, 2));
	} else {
		frag_color = textureOffset(u_tex, uv, ivec2(0, 3));
	}
}
