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
	vec2 base_uv = gl_FragCoord.xy / 16.0;
	if (pc.mode == 0) {
		frag_color = texture(u_tex, base_uv);
	} else if (pc.mode == 1) {
		frag_color = texture(u_tex, base_uv * 2.0);
	} else if (pc.mode == 2) {
		frag_color = texture(u_tex, base_uv * 4.0);
	} else if (pc.mode == 3) {
		frag_color = texture(u_tex, base_uv * 2.0, 2.0);
	} else if (pc.mode == 4) {
		frag_color = textureGrad(u_tex, base_uv, vec2(1.0, 0.0), vec2(0.0, 1.0));
	} else {
		// Unprojected uv has scale 4.0; dividing by q = 2.0 gives scale 2.0 (mip 1).
		frag_color = textureProj(u_tex, vec3(base_uv * 4.0, 2.0));
	}
}
