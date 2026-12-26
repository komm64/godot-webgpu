#[vertex]
#version 450

layout(location = 0, component = 0) out float v_a;
layout(location = 0, component = 1) out vec2 v_b;
layout(location = 0, component = 3) out float v_c;

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.5, 1.0);
	v_a = 0.25;
	v_b = vec2(0.5, 0.75);
	v_c = 1.0;
}

#[fragment]
#version 450

layout(location = 0) in float v_a;

layout(location = 0, component = 0) out vec3 rgb;
layout(location = 0, component = 3) out float alpha;

void main() {
	rgb = vec3(v_a, v_a * 2.0, v_a * 3.0);
	alpha = v_a + 0.625;
}
