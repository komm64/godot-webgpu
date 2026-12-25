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
	vec2 scale;
	vec2 offset;
	float bias;
	int use_bias;
	float inv_size;
	int pad;
} pc;

layout(location = 0) out vec4 frag_color;

void main() {
	vec2 uv = gl_FragCoord.xy * pc.inv_size * pc.scale + pc.offset;
	if (pc.use_bias != 0) {
		frag_color = texture(u_tex, uv, pc.bias);
	} else {
		frag_color = texture(u_tex, uv);
	}
}
